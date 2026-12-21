#include "websocketclientimpl.h"

#include "mongoose.h"

#include "log.h"

#include "mongooseserver.h"
#include "threadpool.h"
#include "rgutils.h"

static void callback(struct mg_connection* pConnection, int nEvent, void* pEventData)
{
    reinterpret_cast<pml::restgoose::WebSocketClientImpl*>(pConnection->fn_data)->Callback(pConnection, nEvent, pEventData);
}

namespace pml::restgoose
{

WebSocketClientImpl::WebSocketClientImpl(const std::function<bool(const endpoint& theEndpoint, bool, int)>& pConnectCallback, 
                                         const std::function<bool(const endpoint& theEndpoint, const std::string&)>& pMessageCallback, unsigned int nTimeout, bool bPingPong) :
    m_pConnectCallback(pConnectCallback),
    m_pMessageCallback(pMessageCallback),
    m_nTimeout(nTimeout),
    m_bPingPong(bPingPong)
{
    mg_mgr_init(&m_mgr);        // Initialise event manager
    mg_wakeup_init(&m_mgr);

}

WebSocketClientImpl::~WebSocketClientImpl()
{
    Stop();

    mg_mgr_free(&m_mgr);
}


bool WebSocketClientImpl::Run()
{
    if(m_pThread == nullptr)
    {
        m_bRun = true;
        m_pThread = std::make_unique<std::thread>(&WebSocketClientImpl::Loop, this);
        return true;
    }
    return false;
}

void WebSocketClientImpl::Loop()
{
    while (m_bRun)
    {
        mg_mgr_poll(&m_mgr, m_nTimeout);

        if(m_bRun)
        {
            DoConnect();
            CheckConnections();
        }
    }
    pml::log::debug( "pml::restgoose") << "WebsocketClient loop exited";

}

void WebSocketClientImpl::CheckConnections()
{
    //check for any connections that have timed out
    auto now = std::chrono::system_clock::now();
    std::scoped_lock lg(m_mutex);

    for(auto itConnection = m_mConnection.begin(); itConnection != m_mConnection.end(); )
    {
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now-itConnection->second.tp);

        if(!CheckToClose(itConnection))
        {
            CheckTimeout(itConnection, elapsed);
            CheckPingPong(itConnection, elapsed);
        
            ++itConnection;
        }
    }
}

bool WebSocketClientImpl::CheckToClose(std::map<endpoint, connection>::iterator& itConnection)
{
    auto bHandled = false;
    if(itConnection->second.bToClose == true)
    {
        if(itConnection->second.bConnected)
        {
            mg_ws_send(itConnection->second.pConnection, nullptr, 0, WEBSOCKET_OP_CLOSE);
        }
        
        itConnection->second.pConnection->is_closing = 1;
        //itConnection = m_mConnection.erase(itConnection);
		++itConnection; //we let the close event erase the connection
        bHandled = true;
    }
    return bHandled;

}

bool WebSocketClientImpl::CheckTimeout(std::map<endpoint, connection>::iterator& itConnection, const std::chrono::milliseconds& elapsed)
{
    if(itConnection->second.bConnected == false && elapsed.count() > 3000 && itConnection->second.pConnection->is_closing == 0)
    {
        pml::log::log(pml::log::Level::kDebug, "pml::restgoose") << "WebsocketClient Websocket connection timeout ";
        m_mConnectionError[itConnection->second.pConnection->id] = enumError::kTimeout;
        itConnection->second.pConnection->is_closing = 1;
    }
    return false; // we are not ++itConnection
}

bool WebSocketClientImpl::CheckPingPong(std::map<endpoint, connection>::iterator& itConnection, const std::chrono::milliseconds& elapsed)
{
    if(m_bPingPong&& itConnection->second.bConnected && elapsed.count() > 4000 && itConnection->second.pConnection->is_closing == 0)
    {
        itConnection->second.tp = std::chrono::system_clock::now();
        if(itConnection->second.bPonged == false)    //not replied within the last 4 seconds
        {
            pml::log::warning( "pml::restgoose") << "WebsocketClient Websocket has not responded to PING. Close " << itConnection->second.pConnection->id;
            itConnection->second.pConnection->is_closing = 1;
            m_mConnectionError[itConnection->second.pConnection->id] = enumError::kPing;
        }
        else
        {
            mg_ws_send(itConnection->second.pConnection, "hi", 2, WEBSOCKET_OP_PING);
            itConnection->second.bPonged = false;
        }
    }
    
    return false; // we are not ++itConnection
}

void WebSocketClientImpl::SendMessages()
{
    std::scoped_lock lg(m_mutex);
    for(auto& [theEndpoint, theConnection] : m_mConnection)
    {
        if(!theConnection.bConnected || theConnection.pConnection->is_closing)
        {
            continue;
        }
        while(theConnection.q.empty() == false)
        {
            mg_ws_send(theConnection.pConnection, theConnection.q.front().c_str(), theConnection.q.front().size(), WEBSOCKET_OP_TEXT);
            theConnection.q.pop();
        }
    }
}


void WebSocketClientImpl::Callback(mg_connection* pConnection, int nEvent, void * pEventData)
{
    if(nEvent == MG_EV_POLL)
    {
        return;
    }

        
    char buffer[256];
    mg_snprintf(buffer, sizeof(buffer), "%M", mg_print_ip, &pConnection->rem);

    switch(nEvent)
    {

        case MG_EV_OPEN:
            pml::log::debug( "pml::restgoose") << "WebsocketClient Websocket connection created" << " connection=" << pConnection->id << " " << buffer;           
            break;
        case MG_EV_RESOLVE:
            pml::log::debug( "pml::restgoose") << "WebsocketClient Websocket hostname resolved" << " connection=" << pConnection->id << " " << buffer;
            break;
        case MG_EV_ACCEPT:
            pml::log::debug( "pml::restgoose") << "WebsocketClient Websocket connection accepted" << " connection=" << pConnection->id << " " << buffer;
            break;
        case MG_EV_HTTP_MSG:
            pml::log::debug( "pml::restgoose") << "WebsocketClient Websocket http message!";
            break;
        case MG_EV_CONNECT:
            HandleInitialConnection(pConnection);
            break;
        case MG_EV_READ:
            HandleProxyRead(pConnection);
            break;
        case MG_EV_TLS_HS:
            HandleTlsHandshake(pConnection);
            break;
        case MG_EV_ERROR:
            {
                
                m_mConnectionError[pConnection->id] = enumError::kInitFail;
            }
            if(pEventData)
            {
                pml::log::error( "pml::restgoose") << "WebsocketClient Websocket error: "  << " connection=" << pConnection->id << " " << std::string((char*)pEventData) << " errno says " << errno << " " << buffer;
            }
            else
            {
                pml::log::error( "pml::restgoose") << "WebsocketClient Websocket error: "  << " connection=" << pConnection->id << " errno says " << errno << " " << buffer;
            }

        
            MarkConnectionConnected(pConnection, false, errno);
            break;
        case MG_EV_WS_OPEN:
            pml::log::debug( "pml::restgoose") << "WebsocketClient Websocket connected ";
            MarkConnectionConnected(pConnection);
            break;
        case MG_EV_WS_MSG:
            {
                auto pMessage = reinterpret_cast<mg_ws_message*>(pEventData);

                if(m_pMessageCallback && m_bRun)
                {
                    std::string sMessage(pMessage->data.buf, pMessage->data.len);
                    if(m_pMessageCallback(FindUrl(pConnection), sMessage) == false)
                    {
                        CloseConnection(pConnection, true);
                    }
                }
            }
            break;
        case MG_EV_WS_CTL:
            CtlEvent(pConnection, pEventData);
            break;
        case MG_EV_CLOSE:
            CloseEvent(pConnection);
            break;
        case MG_EV_WAKEUP:
            SendMessages();
            break;
    }
}

void WebSocketClientImpl::CtlEvent(mg_connection* pConnection, void* pEventData)
{
    auto* pMessage = reinterpret_cast<mg_ws_message*>(pEventData);

    if((pMessage->flags & 15) == WEBSOCKET_OP_CLOSE)
    {
        pml::log::warning( "pml::restgoose") << "WebsocketClient Websocket closed by server";
        // Don't notify or erase here — MG_EV_CLOSE will follow immediately and
        // CloseEvent handles the single callback consistently for all close paths.
        pConnection->is_closing = 1;
    }
    else
    {
        CheckPong(pConnection, pMessage);
    }
}

void WebSocketClientImpl::CloseEvent(mg_connection* pConnection)
{
    int nCode = enumError::kNone;

    if(auto itError = m_mConnectionError.find(pConnection->id); itError != m_mConnectionError.end())
    {
        nCode = itError->second;
        m_mConnectionError.erase(itError);

        pml::log::warning( "pml::restgoose") << "WebsocketClient Websocket receieved a close event:" << " connection=" << pConnection->id << " " << "Error code found = " << nCode;
    }
    else
    {
        pml::log::debug( "pml::restgoose") << "WebsocketClient Websocket receieved a close event: " << " connection=" << pConnection->id;
    }
    
    auto theEndpoint = FindUrl(pConnection);
    EraseConnection(pConnection);

    if(m_pConnectCallback)
    {
        m_pConnectCallback(theEndpoint, false, nCode);    
    }
}

void WebSocketClientImpl::InitTls(mg_connection* pc, const endpoint& target, const connection& state)
{
    mg_tls_opts opts{};
    opts.skip_verification = state.ignoreSslErrors;
    if(!state.ignoreSslErrors)
    {
        opts.name = mg_url_host(target.Get().c_str());
        opts.ca = mg_str(state.ca.c_str());
    }
    opts.cert = mg_str(state.cert.c_str());
    opts.key = mg_str(state.key.c_str());
    mg_tls_init(pc, &opts);
}

void WebSocketClientImpl::SendUpgrade(mg_connection* pc, const endpoint& target, connection& state)
{
    auto host = mg_url_host(target.Get().c_str());
    const auto port = mg_url_port(target.Get().c_str());
    const bool ssl = mg_url_is_ssl(target.Get().c_str());
    std::string authority(host.buf, host.len);
    if(port != (ssl ? 443 : 80))
    {
        authority += ":" + std::to_string(port);
    }
    std::string uri = mg_url_uri(target.Get().c_str());
    const bool forward = !state.proxy.Get().empty() && !ssl;
    if(forward)
    {
        uri = "http://" + authority + uri;
    }
    char nonce[16], key[30];
    mg_random(nonce, sizeof(nonce));
    mg_base64_encode(reinterpret_cast<unsigned char*>(nonce), sizeof(nonce), key, sizeof(key));
    pc->pfn = state.wsHandler;
    pc->pfn_data = nullptr;
    mg_printf(pc, "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
                  "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                  "Sec-WebSocket-Key: %s\r\n%s\r\n",
              uri.c_str(), authority.c_str(), key, forward ? state.proxyHeaders.c_str() : "");
}

void WebSocketClientImpl::HandleInitialConnection(mg_connection* pc)
{
    std::unique_lock lg(m_mutex);
    for(auto& [target, state] : m_mConnection)
    {
        if(state.pConnection != pc) continue;
        const bool ssl = mg_url_is_ssl(target.Get().c_str());
        if(!state.proxy.Get().empty() && ssl)
        {
            auto host = mg_url_host(target.Get().c_str());
            std::string authority(host.buf, host.len);
            authority += ":" + std::to_string(mg_url_port(target.Get().c_str()));
            state.state = connection::State::awaitingConnect;
            const auto headers = state.proxyHeaders;
            lg.unlock();
            mg_printf(pc, "CONNECT %s HTTP/1.1\r\nHost: %s\r\n%s\r\n",
                      authority.c_str(), authority.c_str(), headers.c_str());
            return;
        }
        const auto tlsTarget = state.proxy.Get().empty() ? target : state.proxy;
        if(mg_url_is_ssl(tlsTarget.Get().c_str()))
        {
            state.state = connection::State::awaitingTls;
            auto tlsState = state;
            lg.unlock();
            InitTls(pc, tlsTarget, tlsState);
        }
        else
        {
            state.state = connection::State::upgrading;
            auto upgradeState = state;
            auto upgradeTarget = target;
            lg.unlock();
            SendUpgrade(pc, upgradeTarget, upgradeState);
        }
        return;
    }
}

void WebSocketClientImpl::HandleProxyRead(mg_connection* pc)
{
    // The WebSocket protocol handler is detached until CONNECT and TLS finish.
    if(pc->pfn != nullptr) return;
    std::unique_lock lg(m_mutex);
    for(auto& [target, state] : m_mConnection)
    {
        if(state.pConnection != pc || state.state != connection::State::awaitingConnect) continue;
        while(pc->recv.len > 0)
        {
            mg_http_message reply{};
            const int parsed = mg_http_parse(reinterpret_cast<char*>(pc->recv.buf), pc->recv.len, &reply);
            if(parsed == 0) return;
            if(parsed < 0)
            {
                lg.unlock();
                mg_error(pc, "Invalid proxy CONNECT response");
                return;
            }
            const int status = mg_http_status(&reply);
            mg_iobuf_del(&pc->recv, 0, static_cast<size_t>(parsed));
            if(status >= 100 && status < 200) continue;
            if(status < 200 || status >= 300)
            {
                m_mConnectionError[pc->id] = status;
                pc->is_closing = 1;
                pml::log::error("pml::restgoose") << "WebSocket proxy CONNECT failed: " << status;
                return;
            }
            state.state = connection::State::awaitingTls;
            // TLS errors synchronously invoke the user event handler.
            auto tlsState = state;
            lg.unlock();
            InitTls(pc, target, tlsState);
            if(!pc->is_closing && pc->is_tls_hs) mg_tls_handshake(pc);
            return;
        }
        return;
    }
}

void WebSocketClientImpl::HandleTlsHandshake(mg_connection* pc)
{
    std::unique_lock lg(m_mutex);
    for(auto& [target, state] : m_mConnection)
    {
        if(state.pConnection == pc && state.state == connection::State::awaitingTls)
        {
            state.state = connection::State::upgrading;
            auto upgradeState = state;
            auto upgradeTarget = target;
            lg.unlock();
            SendUpgrade(pc, upgradeTarget, upgradeState);
            return;
        }
    }
}

void WebSocketClientImpl::CheckPong(mg_connection* pConnection, mg_ws_message* pMessage)
{
    if((pMessage->flags & 15) == WEBSOCKET_OP_PONG)
    {
        std::scoped_lock lg(m_mutex);
        for(auto& [theEndpoint, theConnection] : m_mConnection)
        {
            if(theConnection.pConnection == pConnection)
            {
                theConnection.bPonged  = true;
                break;
            }
        }
    }
}

void WebSocketClientImpl::Stop()
{
    pml::log::debug( "pml::restgoose") << "WebsocketClient Stop";
    m_bRun = false;
    if(m_pThread)
    {
        pml::log::debug( "pml::restgoose") << "WebsocketClient Wait on thread";
        m_pThread->join();
        m_pThread = nullptr;
        pml::log::debug( "pml::restgoose") << "WebsocketClient finished";
    }
}

bool WebSocketClientImpl::SendMessage(const endpoint& theEndpoint, const std::string& sMessage)
{
    std::unique_lock<std::mutex> lg(m_mutex);

    if(auto itConnection = m_mConnection.find(theEndpoint); itConnection != m_mConnection.end())
    {
        itConnection->second.q.push(sMessage);
        const auto connectionId = itConnection->second.pConnection->id;
        lg.unlock();  //need to unlock before waking up the thread to avoid a deadlock
        mg_wakeup(&m_mgr, connectionId, nullptr, 0);
        return true;
    }
    lg.unlock();
    return false;
}

bool WebSocketClientImpl::DoConnect()
{
    if(m_nQueued == 0)
    {
        return true;
    }

    auto bError = false;
    endpoint theEndpoint("");
    endpoint proxy;
    connection settings(nullptr);
    {
        std::scoped_lock lg(m_mutex);
        m_sActiveDNS = m_sDNS.empty() ? "udp://8.8.8.8:53" : m_sDNS;
        m_mgr.dns4.url = m_sActiveDNS.c_str();
        settings.ca = m_sCA;
        settings.cert = m_sCert;
        settings.key = m_sKey;
        settings.ignoreSslErrors = m_bIgnoreSSLErrors;
        if(m_qConnection.empty() == false)
        {
            theEndpoint = m_qConnection.front();
            
            m_qConnection.pop();
            --m_nQueued;
            m_setQueued.erase(theEndpoint);
        }
        if(is_proxy_needed(theEndpoint, m_proxy, m_setExcludedEndpoints))
        {
            proxy = m_proxy;
            settings.proxy = proxy;
            settings.proxyHeaders = m_sProxyHeaders;
        }
    }

    if(theEndpoint.Get().empty() == false)
    {
        pml::log::debug( "pml::restgoose") << "WebsocketClient " << "Try to connect to " << theEndpoint;

        if(!proxy.Get().empty() && mg_url_is_ssl(proxy.Get().c_str()) &&
           mg_url_is_ssl(theEndpoint.Get().c_str()))
        {
            pml::log::error("pml::restgoose") << "WSS destinations through HTTPS proxies are not supported";
            if(m_pConnectCallback && m_bRun) m_pConnectCallback(theEndpoint, false, enumError::kInitFail);
            return false;
        }
        m_mgr.dns4.url = m_sActiveDNS.c_str();

        const auto& connectTo = proxy.Get().empty() ? theEndpoint : proxy;
        if(auto pConnection = mg_ws_connect(&m_mgr, connectTo.Get().c_str(), callback, reinterpret_cast<void*>(this), nullptr); pConnection)
        {
            pml::log::debug( "pml::restgoose") << "WebsocketClient " << " Connection created " << pConnection->id << " to " << theEndpoint;
            std::scoped_lock lg(m_mutex);
            settings.pConnection = pConnection;
            settings.wsHandler = pConnection->pfn;
            pConnection->pfn = nullptr;
            // mg_ws_connect creates an upgrade for connectTo, not the origin.
            mg_iobuf_del(&pConnection->send, 0, pConnection->send.len);
            m_mConnection.try_emplace(theEndpoint, std::move(settings));
            return true;
        }
        bError = true;
    }

    if(bError)
    {
        pml::log::debug( "pml::restgoose") << "WebsocketClient Failed to create connection  ";
        if(m_pConnectCallback && m_bRun)
        {
            m_pConnectCallback(theEndpoint, false, enumError::kInitFail);
        }
        return false;
    }
    return true;
}

bool WebSocketClientImpl::Connect(const endpoint& theEndpoint)
{
    std::scoped_lock lg(m_mutex);
    if(m_mConnection.find(theEndpoint) == m_mConnection.end() && m_setQueued.insert(theEndpoint).second)
    {
        m_qConnection.push(theEndpoint);
        ++m_nQueued;
    }
    else
    {
        pml::log::debug( "pml::restgoose") << "WebsocketClient " << "Already connected to " << theEndpoint;
        
    }
    return true;
}


void WebSocketClientImpl::CloseConnection(mg_connection* pConnection, bool bTellServer)
{
    if(bTellServer)
    {
        mg_ws_send(pConnection, nullptr, 0, WEBSOCKET_OP_CLOSE);
    }
    pml::log::debug( "pml::restgoose") << "WebsocketClient CloseConnection called by client";
    pConnection->is_closing = 1;    //let mongoose know to get rid of the connection
}

void WebSocketClientImpl::CloseConnection(const endpoint& theEndpoint)
{
    auto bWakeup = false;
    {
        std::scoped_lock lg(m_mutex);
        if(auto itConnection = m_mConnection.find(theEndpoint); itConnection != m_mConnection.end())
        {
            itConnection->second.bToClose = true;
            bWakeup = true;
        }
    }
    if(bWakeup)
    {
        mg_wakeup(&m_mgr, m_nPipe, nullptr, 0);
    }
}


endpoint WebSocketClientImpl::FindUrl(mg_connection* pConnection) const
{
    std::scoped_lock lg(m_mutex);
    for(const auto& [theEndpoint, theConnection] : m_mConnection)
    {
        if(theConnection.pConnection == pConnection)
        {
            return theEndpoint;
        }
    }
    return endpoint("");
}

void WebSocketClientImpl::MarkConnectionConnected(mg_connection* pConnection, bool bConnected, int nCode)
{
    endpoint foundEndpoint("");
    auto bFound = false;

    {
        std::scoped_lock lg(m_mutex);
        for(auto& [theEndpoint, theConnection] : m_mConnection)
        {
            if(theConnection.pConnection == pConnection)
            {
                foundEndpoint = theEndpoint;
                bFound = true;
                pml::log::debug( "pml::restgoose") << "WebsocketClient Endpoint found " << foundEndpoint;

                theConnection.bConnected = bConnected;
                if(bConnected)
                {
                    theConnection.state = connection::State::ready;
                    theConnection.tp = std::chrono::system_clock::now();    //mark first time connected for future ping/ponging
                }
                else
                {
                    theConnection.pConnection->is_closing = 1;
                }
                break;
            }
        }
    }

    if(bFound && bConnected && m_pConnectCallback && m_bRun)
    {
        pml::log::debug( "pml::restgoose") << "WebsocketClient Tell Callback  " << bConnected << " code = " << nCode;
        if(m_pConnectCallback(foundEndpoint, bConnected, nCode) == false)
        {
            CloseConnection(pConnection, true);
        }
    }

    DoConnect();
    if(bConnected) SendMessages();
    
}

void WebSocketClientImpl::RemoveCallbacks()
{
    m_pConnectCallback = nullptr;
    m_pMessageCallback = nullptr;
}


void WebSocketClientImpl::EraseConnection(mg_connection* pConnection)
{
    std::scoped_lock lg(m_mutex);
    for(auto it = m_mConnection.begin(); it != m_mConnection.end(); ++it)
    {
        if(it->second.pConnection == pConnection)
        {
            m_mConnection.erase(it);
            break;
        }
    }
}

void WebSocketClientImpl::SetDNS(const std::string& sDNS)
{
    std::scoped_lock lg(m_mutex);
    if(sDNS.empty() == false)
    {
        m_sDNS = sDNS.substr(0, 6) == "udp://" ? sDNS : "udp://" + sDNS;
        if(m_sDNS.find(':', 6) == std::string::npos)
        {
            m_sDNS += ":53";
        }
    }
    else
    {
        m_sDNS = "udp://8.8.8.8:53";
    }

    pml::log::debug("pml::restgoose") << "WebsocketClient - DNS set to: " << m_sDNS;
}

void WebSocketClientImpl::UseProxy(const endpoint& proxy, const std::set<endpoint>& setExcludedEndpoints,
                                 const std::map<headerName, headerValue>& proxyHeaders)
{
    std::scoped_lock lg(m_mutex);
    m_proxy = proxy;
    m_setExcludedEndpoints = setExcludedEndpoints;
    m_sProxyHeaders.clear();
    for(const auto& [name, value] : proxyHeaders)
    {
        if((mg_casecmp(name.Get().c_str(), "Proxy-Authorization") != 0 &&
            mg_casecmp(name.Get().c_str(), "Proxy-Connection") != 0) ||
           value.Get().find_first_of("\r\n") != std::string::npos)
        {
            pml::log::error("pml::restgoose") << "Invalid WebSocket proxy header: " << name.Get();
            continue;
        }
        m_sProxyHeaders += name.Get() + ": " + value.Get() + "\r\n";
    }
}

void WebSocketClientImpl::IgnoreSSLErrors(bool bIgnore)
{
    std::scoped_lock lg(m_mutex);
    m_bIgnoreSSLErrors = bIgnore;
}

bool WebSocketClientImpl::SetCertificateAuthority(const std::filesystem::path& ca)
{
    auto data = load_tls(ca);
    if(!data.has_value())
    {
        pml::log::error("pml::restgoose") << "Could not load WebSocket CA: " << ca;
        return false;
    }
    std::scoped_lock lg(m_mutex);
    m_sCA = data.value();
    return true;
}

bool WebSocketClientImpl::SetClientCertificate(const std::filesystem::path& cert, const std::filesystem::path& key)
{
    auto certData = load_tls(cert);
    auto keyData = load_tls(key);
    if(!certData.has_value() || !keyData.has_value())
    {
        pml::log::error("pml::restgoose") << "Could not load WebSocket client certificate/key";
        return false;
    }
    std::scoped_lock lg(m_mutex);
    m_sCert = certData.value();
    m_sKey = keyData.value();
    return true;
}

} // namespace pml::restgoose