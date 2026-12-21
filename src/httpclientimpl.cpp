#include "httpclientimpl.h"

#include <chrono>

#include "log.h"
#include "mongoose.h"
#include "threadpool.h"
#include "rgutils.h"

namespace pml::restgoose
{

namespace
{

bool same_origin(const std::string& first, const std::string& second)
{
    const auto firstSchemeEnd = first.find("://");
    const auto secondSchemeEnd = second.find("://");
    if(firstSchemeEnd == std::string::npos || secondSchemeEnd == std::string::npos ||
       mg_strcasecmp(mg_str_n(first.c_str(), firstSchemeEnd),
                     mg_str_n(second.c_str(), secondSchemeEnd)) != 0)
    {
        return false;
    }

    const auto firstHost = mg_url_host(first.c_str());
    const auto secondHost = mg_url_host(second.c_str());
    const auto firstPort = mg_url_port(first.c_str());
    const auto secondPort = mg_url_port(second.c_str());
    return firstHost.len > 0 && firstHost.len == secondHost.len &&
           mg_strcasecmp(firstHost, secondHost) == 0 &&
           firstPort > 0 && firstPort == secondPort;
}

bool valid_http_url(const std::string& url)
{
    const auto schemeEnd = url.find("://");
    if(schemeEnd == std::string::npos)
    {
        return false;
    }

    const auto scheme = url.substr(0, schemeEnd);
    if(mg_casecmp(scheme.c_str(), "http") != 0 &&
       mg_casecmp(scheme.c_str(), "https") != 0)
    {
        return false;
    }
    return mg_url_host(url.c_str()).len > 0 && mg_url_port(url.c_str()) > 0;
}

bool has_request_body(const std::vector<partData>& postData)
{
    if(postData.size() > 1)
    {
        return true;
    }
    return !postData.empty() &&
           (!postData.front().filepath.empty() || !postData.front().data.Get().empty());
}

}


const std::string kBoundary = "--------44E4975E-3D60";
const std::string kCrLf = "\r\n";
const std::string kBoundaryDivider = "--"+kBoundary+kCrLf;
const std::string kBoundaryLast = "--"+kBoundary+"--"+kCrLf;
const std::string kContentDisposition = "Content-Disposition: form-data; name=\"";
const std::string kCloseQuote = "\"";
const std::string kFilename = "; filename=\"";
const headerValue kMultipart = headerValue("multipart/form-data; boundary="+kBoundary);



HttpClientImpl::HttpClientImpl()=default;

HttpClientImpl::HttpClientImpl(const httpMethod& method, const endpoint& target, const headers& mExtraHeaders, clientResponse::enumResponse eResponse) :
    m_point(method, target),
    m_mHeaders(mExtraHeaders),
    m_eResponse(eResponse)
{

}

HttpClientImpl::HttpClientImpl(const httpMethod& method, const endpoint& target, const textData& data, const headerValue& contentType, const headers& mExtraHeaders, clientResponse::enumResponse eResponse) :
    m_point(method, target),
    m_contentType(contentType),
    m_mHeaders(mExtraHeaders),
    m_eResponse(eResponse)
{
    m_vPostData.emplace_back(partName(""), data);
}

HttpClientImpl::HttpClientImpl(const httpMethod& method, const endpoint& target, const Json::Value& jsData, const headers& mExtraHeaders, clientResponse::enumResponse eResponse) :
    m_point(method, target),
    m_contentType(headerValue("application/json")),
    m_mHeaders(mExtraHeaders),
    m_eResponse(eResponse)
{
    auto sData = convert_from_json(jsData);
    pml::log::trace("pml::restgoose") << "HttpClient: convert from json to '" << sData << "'";
    m_vPostData.emplace_back(partName(""), textData(sData));
}

HttpClientImpl::HttpClientImpl(const httpMethod& method, const endpoint& target, const textData& filename, const std::filesystem::path& filepath, const headerValue& contentType, const headers& mExtraHeaders, clientResponse::enumResponse eResponse) :
    m_point(method, target),
    m_contentType(contentType),
    m_mHeaders(mExtraHeaders),
    m_eResponse(eResponse)
{
    m_vPostData.emplace_back(partName(""), filename, filepath);
}

HttpClientImpl::HttpClientImpl(const httpMethod& method, const endpoint& target, const std::vector<partData>& vData, const headers& mExtraHeaders, clientResponse::enumResponse eResponse) :
    m_point(method, target),
    m_contentType(kMultipart),
    m_vPostData(vData),
    m_mHeaders(mExtraHeaders),
    m_eResponse(eResponse)
{

}

void HttpClientImpl::SendRequestHeaders(mg_connection* pConnection, bool bAbsoluteUri)
{
    auto host = mg_url_host(m_point.second.Get().c_str());
    auto sEndpoint = bAbsoluteUri ? m_point.second.Get() : std::string(mg_url_uri(m_point.second.Get().c_str()));
    const auto nPort = mg_url_port(m_point.second.Get().c_str());
    const bool bSsl = mg_url_is_ssl(m_point.second.Get().c_str());

    std::stringstream ss;
    ss << m_point.first.Get() << " " << sEndpoint << " HTTP/1.1" << kCrLf
       << "Host: " << std::string(host.buf, host.len);
    if(nPort != (bSsl ? 443 : 80))
    {
        ss << ":" << nPort;
    }
    ss << kCrLf << "Content-Length: " << ComputeAndCacheContentLength() << kCrLf;
    if(m_contentType.Get().empty() == false)
    {
        ss << "Content-Type: " << m_contentType.Get() << kCrLf;
    }
    for(const auto& [name, value] : m_mHeaders)
    {
        const bool bProxyHeader = mg_casecmp(name.Get().c_str(), "Proxy-Authorization") == 0 ||
                                  mg_casecmp(name.Get().c_str(), "Proxy-Connection") == 0;
        if(bProxyHeader && !bAbsoluteUri)
        {
            continue;
        }
        ss << name.Get() << ": " << value.Get() << kCrLf;
    }
    ss << kCrLf;

    auto str = ss.str();
    mg_send(pConnection, str.c_str(), str.length());
}

void HttpClientImpl::HandleConnectEvent(mg_connection* pConnection)
{
    if(!SetStatusUnlessCancelled(Status::kConnected))
    {
        return;
    }
    if(m_bUseProxy == false)
    {
        HandleConnectEventDirect(pConnection);
    }
    else
    {
        HandleConnectEventToProxy(pConnection);
    }
}

void HttpClientImpl::HandleConnectEventDirect(mg_connection* pConnection)
{
    pml::log::trace("pml::restgoose") << "Direct Connection";

    //if https then do so
    if(mg_url_is_ssl(m_point.second.Get().c_str()))
    {
        InitTls(pConnection, m_point.second);
    }

    if(!pConnection->is_closing)
    {
        SendRequestHeaders(pConnection, false);
    }
}

void HttpClientImpl::InitTls(mg_connection* pConnection, const endpoint& target, bool bUseClientCertificate)
{
    mg_tls_opts opts{};
    opts.skip_verification = m_bIgnoreSSLErrors;
    if(!m_bIgnoreSSLErrors)
    {
        opts.name = mg_url_host(target.Get().c_str());
        if(!m_sCA.empty())
        {
            opts.ca = mg_str(m_sCA.c_str());
        }
    }
    if(bUseClientCertificate && m_bUseClientCertificate &&
       !m_sCert.empty() && !m_sKey.empty())
    {
        opts.cert = mg_str(m_sCert.c_str());
        opts.key = mg_str(m_sKey.c_str());
    }
    mg_tls_init(pConnection, &opts);
}
bool HttpClientImpl::SetStatusUnlessCancelled(Status status)
{
    auto current = m_eStatus.load(std::memory_order_acquire);
    while(current != Status::kCancelled)
    {
        if(m_eStatus.compare_exchange_weak(current, status, std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return true;
        }
    }
    return false;
}

void HttpClientImpl::HandleConnectEventToProxy(mg_connection* pConnection)
{
    pml::log::trace("pml::restgoose") << "Connected to Proxy";

    if(mg_url_is_ssl(m_proxy.Get().c_str()))
    {
        InitTls(pConnection, m_proxy, false);
        if(pConnection->is_closing)
        {
            return;
        }
    }

    auto host = mg_url_host(m_point.second.Get().c_str());

    if(mg_url_is_ssl(m_point.second.Get().c_str()) == false)
    {
        m_proxyState = ProxyState::kReady;
        SendRequestHeaders(pConnection, true);
        return;
    }

    std::stringstream ss;
    m_proxyState = ProxyState::kAwaitingConnect;
    ss << "CONNECT " << std::string(host.buf, host.len) << ":" << mg_url_port(m_point.second.Get().c_str()) << " HTTP/1.1" << kCrLf
       << "Host: " << std::string(host.buf, host.len) << ":" << mg_url_port(m_point.second.Get().c_str()) << kCrLf
       << "Accept: */*" << kCrLf;

    for(const auto& [name, value] : m_mHeaders)
    {
        if(mg_casecmp(name.Get().c_str(), "Proxy-Authorization") == 0 ||
           mg_casecmp(name.Get().c_str(), "Proxy-Connection") == 0)
        {
            ss << name.Get() << ": " << value.Get() << kCrLf;
        }
    }
    ss << kCrLf;
    auto str = ss.str();

    pml::log::trace("pml::restgoose") << "HttpClient:SendHeader: " << str;
    mg_send(pConnection, str.c_str(), str.length());
}

void HttpClientImpl::HandleHttpHeaders(mg_connection* pConnection, mg_http_message* pReply)
{
    const int nHttpCode = mg_http_status(pReply);
    if(nHttpCode >= 100 && nHttpCode < 200)
    {
        pReply->body.len = 0;
        pReply->message.len = pReply->head.len;
        return;
    }
    if(m_proxyState != ProxyState::kAwaitingConnect || nHttpCode < 200 || nHttpCode >= 300)
    {
        return;
    }

    // Changing recv in HTTP_HDRS detaches Mongoose's HTTP parser. Restore it
    // only after the tunnel's TLS handshake has completed.
    m_pHttpHandler = pConnection->pfn;
    const auto nConsumed = static_cast<size_t>(
        pReply->head.buf - reinterpret_cast<char*>(pConnection->recv.buf)) + pReply->head.len;
    mg_iobuf_del(&pConnection->recv, 0, nConsumed);
    m_proxyState = ProxyState::kAwaitingTls;
    InitTls(pConnection, m_point.second);
    if(!pConnection->is_closing && pConnection->is_tls_hs)
    {
        mg_tls_handshake(pConnection);
    }
}

void HttpClientImpl::HandleTlsHandshakeEvent(mg_connection* pConnection)
{
    if(m_proxyState != ProxyState::kAwaitingTls)
    {
        return;
    }

    pConnection->pfn = m_pHttpHandler;
    m_proxyState = ProxyState::kReady;
    SendRequestHeaders(pConnection, false);
}

void HttpClientImpl::GetContentHeaders(mg_http_message* pReply)
{
    auto nMax = sizeof(pReply->headers) / sizeof(pReply->headers[0]);
    for (size_t i = 0; i < nMax && pReply->headers[i].name.len > 0; i++)
    {
        m_response.mHeaders.try_emplace(headerName(std::string(pReply->headers[i].name.buf, pReply->headers[i].name.len)),
                                        std::string(pReply->headers[i].value.buf, pReply->headers[i].value.len));
    }

    auto itType = m_response.mHeaders.find(headerName("Content-Type"));
    auto itLen = m_response.mHeaders.find(headerName("Content-Length"));

    if(itType != m_response.mHeaders.end())
    {
        m_response.contentType = itType->second;

        if(auto nPos = m_response.contentType.Get().find(';'); nPos != std::string::npos)
        {
            m_response.contentType = headerValue(m_response.contentType.Get().substr(0, nPos));
        }

        pml::log::trace("pml::restgoose") << "HttpClient::Content-Type: " << m_response.contentType;


        //if not text or application/json or sdp then treat as a file for now
        //@todo we need to work out how to decide if binary or text...
        switch(m_eResponse)
        {
            case clientResponse::enumResponse::kFile:
                m_response.bBinary = true;
                break;
            case clientResponse::enumResponse::kText:
                m_response.bBinary = false;
                break;
            default:
                m_response.bBinary = (m_response.contentType.Get().find("text/") == std::string::npos &&
                              m_response.contentType.Get().find("application/json") == std::string::npos &&
                              m_response.contentType.Get().find("application/sdp") == std::string::npos &&
                              m_response.contentType.Get().find("application/xml") == std::string::npos);
        }

        if(m_response.bBinary)
        {   //if binary data then we save it to a file and pass back the filename
            m_response.data.Get() = create_tmp_file_name("/tmp").string();
            m_ofs.open(m_response.data.Get());
        }

    }
    if(itLen != m_response.mHeaders.end())
    {
        try
        {
            m_response.nContentLength = std::stoul(itLen->second.Get());

            pml::log::trace("pml::restgoose") << "HttpClient::Content-Length: " << m_response.nContentLength;

        }
        catch(const std::invalid_argument& e)
        {
            pml::log::trace("pml::restgoose") << "HttpClient - Failed to get content length: " << e.what() << " " << itLen->second.Get();
        }
        catch(const std::out_of_range& e)
        {
            pml::log::trace("pml::restgoose") << "HttpClient - Failed to get content length: " << e.what() << " " << itLen->second.Get();
        }
    }

}

void HttpClientImpl::GetResponseCode(mg_http_message* pReply)
{
    try
    {
        m_response.nHttpCode = static_cast<unsigned short>(std::stoul(std::string(pReply->uri.buf, pReply->uri.len)));
        pml::log::trace("pml::restgoose") << "HttpClient::Response code: " << m_response.nHttpCode;
    }
    catch(const std::invalid_argument& e)
    {
        m_response.nHttpCode = clientResponse::enumError::kErrorReply;
        SetStatusUnlessCancelled(Status::kComplete);
    }
    catch(const std::out_of_range& e)
    {
        m_response.nHttpCode = clientResponse::enumError::kErrorReply;
        SetStatusUnlessCancelled(Status::kComplete);
    }
}

void HttpClientImpl::HandleMessageEvent(mg_http_message* pReply)
{
    pml::log::trace("pml::restgoose") << "HttpClient - RawReply: " << std::string(pReply->message.buf, pReply->message.len);

    //Check the response code for relocation...
    GetResponseCode(pReply);
    GetContentHeaders(pReply);

    if(m_proxyState == ProxyState::kAwaitingConnect)
    {
        m_response.data.Get().assign(pReply->body.buf, pReply->body.len);
        SetStatusUnlessCancelled(Status::kComplete);
        return;
    }

    if(m_response.nHttpCode == 300 || m_response.nHttpCode == 301 ||
       m_response.nHttpCode == 302 || m_response.nHttpCode == 303)
    {
        if(auto location = mg_http_get_header(pReply, "Location"); location && location->len > 0)
        {
            pml::log::trace("pml::restgoose") << "HttpClient - Reply: Redirect";
            m_sRedirectLocation.assign(location->buf, location->len);
            m_sRedirectBody.assign(pReply->body.buf, pReply->body.len);
            m_bRedirectBodyBinary = m_response.bBinary;
            m_response.nBytesReceived = static_cast<unsigned long>(pReply->body.len);
            SetStatusUnlessCancelled(Status::kRedirecting);
            return;
        }
    }

    m_response.nBytesReceived = static_cast<unsigned long>(pReply->body.len);

    if(m_response.bBinary == false)
    {
        m_response.data.Get().append(pReply->body.buf, pReply->body.len);

        pml::log::trace("pml::restgoose") << "HttpClient - Reply: " << m_response.data;
    }
    else if(m_ofs.is_open())
    {
        m_ofs.write(pReply->body.buf, pReply->body.len);
        m_ofs.close();
    }
    else
    {
        pml::log::trace("pml::restgoose") << "HttpClient - Sent binary data but could not open a file to write it to";
    }
    SetStatusUnlessCancelled(Status::kComplete);
}



bool HttpClientImpl::SetupRedirect()
{
    const auto current = m_point.second.Get();
    const auto& location = m_sRedirectLocation;
    if(location.empty())
    {
        return false;
    }

    std::string targetUrl;
    if(location.find("://") != std::string::npos)
    {
        targetUrl = location;
    }
    else if(location.rfind("//", 0) == 0)
    {
        const auto schemeEnd = current.find("://");
        if(schemeEnd == std::string::npos)
        {
            m_response.nHttpCode = clientResponse::enumError::kErrorReply;
            SetStatusUnlessCancelled(Status::kComplete);
            return false;
        }
        targetUrl = current.substr(0, schemeEnd) + ":" + location;
    }
    else
    {
        const bool bSsl = mg_url_is_ssl(current.c_str());
        const auto host = mg_url_host(current.c_str());
        const int nPort = mg_url_port(current.c_str());

        std::string origin = bSsl ? "https://" : "http://";
        origin.append(host.buf, host.len);

        const bool bDefaultPort = (bSsl && nPort == 443) || (!bSsl && nPort == 80);
        if(nPort > 0 && bDefaultPort == false)
        {
            origin += ":" + std::to_string(nPort);
        }

        if(location.empty() == false && location.front() == '/')
        {
            targetUrl = origin + location;
        }
        else
        {
            std::string path = mg_url_uri(current.c_str());
            const auto nPos = path.rfind('/');
            if(nPos == std::string::npos)
            {
                path = "/";
            }
            else
            {
                path = path.substr(0, nPos + 1);
            }

            targetUrl = origin + path + location;
        }
    }

    if(!valid_http_url(targetUrl))
    {
        CompleteRedirectWithoutFollowing();
        return false;
    }

    const bool bSameOrigin = same_origin(current, targetUrl);
    const bool bCrossOriginSafeRequest =
        (m_point.first.Get() == "GET" || m_point.first.Get() == "HEAD") &&
        !has_request_body(m_vPostData);
    const bool bFollow = m_redirectPolicy == RedirectPolicy::kCrossOriginSafe ||
                         (m_redirectPolicy == RedirectPolicy::kSameOrigin && bSameOrigin);

    if(!bFollow || (!bSameOrigin && !bCrossOriginSafeRequest &&
                    m_redirectPolicy == RedirectPolicy::kCrossOriginSafe))
    {
        CompleteRedirectWithoutFollowing();
        return false;
    }

    auto expected = Status::kRedirecting;
    if(!m_eStatus.compare_exchange_strong(expected, Status::kConnecting, std::memory_order_acq_rel, std::memory_order_acquire))
    {
        return false;
    }

    if(!bSameOrigin && m_redirectPolicy == RedirectPolicy::kCrossOriginSafe)
    {
        for(auto it = m_mHeaders.begin(); it != m_mHeaders.end();)
        {
            if(mg_casecmp(it->first.Get().c_str(), "Proxy-Authorization") == 0 ||
               mg_casecmp(it->first.Get().c_str(), "Proxy-Connection") == 0)
            {
                ++it;
            }
            else
            {
                it = m_mHeaders.erase(it);
            }
        }
        m_bUseClientCertificate = false;
    }

    if(m_bRedirectBodyBinary && m_ofs.is_open())
    {
        m_ofs.close();
        std::error_code error;
        std::filesystem::remove(m_response.data.Get(), error);
        if(error)
        {
            pml::log::error("pml::restgoose") << "HttpClient - Could not remove temporary redirect body file: " << error.message();
        }
    }

    m_point.second = endpoint(targetUrl);
    return true;
}

void HttpClientImpl::CompleteRedirectWithoutFollowing()
{
    if(!SetStatusUnlessCancelled(Status::kComplete))
    {
        return;
    }

    if(m_bRedirectBodyBinary)
    {
        if(!m_ofs.is_open())
        {
            m_response.nHttpCode = clientResponse::enumError::kErrorFileWrite;
            m_response.data.Get() = "Could not open a file for the redirect response body";
            return;
        }
        m_ofs.write(m_sRedirectBody.data(), static_cast<std::streamsize>(m_sRedirectBody.size()));
        m_ofs.close();
        if(!m_ofs)
        {
            m_response.nHttpCode = clientResponse::enumError::kErrorFileWrite;
            m_response.data.Get() = "Could not write the redirect response body";
        }
    }
    else
    {
        m_response.data.Get() = m_sRedirectBody;
    }
}

void HttpClientImpl::HandleErrorEvent(const char* error)
{
    m_response.nHttpCode = clientResponse::enumError::kErrorConnection;
    m_response.data.Get() = error;
    SetStatusUnlessCancelled(Status::kComplete);

    pml::log::trace("pml::restgoose") << "HttpClient - Error event: " << m_response.data.Get();
}

void log_event(int nEvent)
{
    switch(nEvent)
    {      
        case MG_EV_ERROR:
            pml::log::trace("pml::restgoose") << "MG_EV_ERROR";
            break;
        case MG_EV_OPEN:
            pml::log::trace("pml::restgoose") << "MG_EV_OPEN";
            break;  
        case MG_EV_RESOLVE:
            pml::log::trace("pml::restgoose") << "MG_EV_RESOLVE";
            break;
        case MG_EV_CONNECT:
            pml::log::trace("pml::restgoose") << "MG_EV_CONNECT";
            break;
        case MG_EV_ACCEPT:
            pml::log::trace("pml::restgoose") << "MG_EV_ACCEPT";
            break;
        case MG_EV_TLS_HS:
            pml::log::trace("pml::restgoose") << "MG_EV_TLS_HS";
            break;
        case MG_EV_READ:
            pml::log::trace("pml::restgoose") << "MG_EV_READ";
            break;
        case MG_EV_WRITE:
            pml::log::trace("pml::restgoose") << "MG_EV_WRITE";
            break;
        case MG_EV_CLOSE:
            pml::log::trace("pml::restgoose") << "MG_EV_CLOSE";
            break;
        case MG_EV_HTTP_HDRS:
            pml::log::trace("pml::restgoose") << "MG_EV_HTTP_HDRS";
            break;
        case MG_EV_HTTP_MSG:
            pml::log::trace("pml::restgoose") << "MG_EV_HTTP_MSG";
            break;
        case MG_EV_WS_OPEN:
            pml::log::trace("pml::restgoose") << "MG_EV_WS_OPEN";
            break;
        case MG_EV_WS_MSG:
            pml::log::trace("pml::restgoose") << "MG_EV_WS_MSG";
            break;
        case MG_EV_WS_CTL:
            pml::log::trace("pml::restgoose") << "MG_EV_WS_CTL";
            break;
        case MG_EV_MQTT_CMD:
            pml::log::trace("pml::restgoose") << "MG_EV_MQTT_CMD";
            break;
        case MG_EV_MQTT_MSG:
            pml::log::trace("pml::restgoose") << "MG_EV_MQTT_MSG";
            break;
        case MG_EV_MQTT_OPEN:
            pml::log::trace("pml::restgoose") << "MG_EV_MQTT_OPEN";
            break;
        case MG_EV_SNTP_TIME:
            pml::log::trace("pml::restgoose") << "MG_EV_SNTP_TIME";
            break;
        case MG_EV_WAKEUP:
            pml::log::trace("pml::restgoose") << "MG_EV_WAKEUP";
            break;
        case MG_EV_MDNS_REQ:
            pml::log::trace("pml::restgoose") << "MG_EV_MDNS_REQ";
            break;
        case MG_EV_MDNS_RESP:
            pml::log::trace("pml::restgoose") << "MG_EV_MDNS_RESP";
            break;
//        case MG_EV_MODBUS_REQ:
//            pml::log::trace("pml::restgoose") << "MG_EV_MODBUS_REQ";
//            break;
        case MG_EV_USER:
            pml::log::trace("pml::restgoose") << "MG_EV_USER";
            break;
    }
}

static void evt_handler(mg_connection* pConnection, int nEvent, void* pEventData)
{
    auto pMessage = reinterpret_cast<HttpClientImpl*>(pConnection->fn_data);

//    log_event(nEvent);

    if(nEvent == MG_EV_CONNECT)
    {
        pMessage->HandleConnectEvent(pConnection);
    }
    else if(nEvent == MG_EV_HTTP_HDRS)
    {
        pMessage->HandleHttpHeaders(pConnection, reinterpret_cast<mg_http_message*>(pEventData));
    }
    else if(nEvent == MG_EV_TLS_HS)
    {
        auto pOk = reinterpret_cast<int*>(pEventData);
        if(pOk)
        {
            pml::log::trace("pml::restgoose") << "MG_EV_TLS_HS result=" << *pOk;
        }
        pMessage->HandleTlsHandshakeEvent(pConnection);
    }
    else if(nEvent == MG_EV_WRITE)
    {
        pMessage->HandleWroteEvent(pConnection, *(reinterpret_cast<int*>(pEventData)));
    }
    else if(nEvent == MG_EV_HTTP_MSG)
    {
        auto pReply = reinterpret_cast<mg_http_message*>(pEventData);

        if(mg_http_status(pReply) >= 100 && mg_http_status(pReply) < 200)
        {
            return;
        }

        pMessage->HandleMessageEvent(pReply);
        pConnection->is_closing = 1;
    }
    else if(nEvent == MG_EV_ERROR)
    {
        pMessage->HandleErrorEvent(reinterpret_cast<const char*>(pEventData));
    }
}

void HttpClientImpl::RunAsync(const std::function<void(const clientResponse&, unsigned int, const std::string& )>& pCallback, unsigned int nRunId, const std::string& sUserData, const std::chrono::milliseconds& connectionTimeout, const std::chrono::milliseconds& processTimeout)
{
    if(m_eStatus != Status::kQueued && m_eStatus != Status::kCancelled)
        return;

    pml::log::trace("pml::restgoose") << "RestGoose:HttpClient::RunAsync: nRunId = " << nRunId << " Endpoint: " << m_point.second;
    
    clientResponse response;
    Run(connectionTimeout, processTimeout, &response);
    if(pCallback)
    {
        pCallback(response, nRunId, sUserData);
    }
}

void HttpClientImpl::RunAsync(const std::function<void(const clientResponse&, unsigned int)>& pCallback, unsigned int nRunId, const std::chrono::milliseconds& connectionTimeout, const std::chrono::milliseconds& processTimeout)
{
    if(m_eStatus != Status::kQueued && m_eStatus != Status::kCancelled)
        return;

    pml::log::trace("pml::restgoose") << "RestGoose:HttpClient::RunAsync: nRunId = " << nRunId << " Endpoint: " << m_point.second;
    clientResponse response;
    Run(connectionTimeout, processTimeout, &response);
    if(pCallback)
    {
        pCallback(response, nRunId);
    }
}

void HttpClientImpl::SetDebugLogLevel(unsigned int nLevel)
{
    if(nLevel <= MG_LL_VERBOSE)
    {
        m_nLogLevel = nLevel;
    }
}

void HttpClientImpl::ResetRunState()
{
    m_nRedirects = 0;
    m_bUseClientCertificate = true;
    ResetConnectionState();
}

void HttpClientImpl::ResetConnectionState()
{
    m_response = clientResponse{};
    m_nContentLength = 0;
    m_nBytesSent = 0;
    m_nPostPart = 0;
    m_proxyState = ProxyState::kNone;
    m_pHttpHandler = nullptr;
    m_sRedirectLocation.clear();
    m_sRedirectBody.clear();
    m_bRedirectBodyBinary = false;

    if(m_ofs.is_open())
    {
        m_ofs.close();
    }
    if(m_ifs.is_open())
    {
        m_ifs.close();
    }
}

const clientResponse& HttpClientImpl::Run(const std::chrono::milliseconds& connectionTimeout, const std::chrono::milliseconds& processTimeout, clientResponse* pSnapshot)
{
    mg_log_set(m_nLogLevel);

    ResetRunState();

    auto expected = Status::kQueued;
    if(!m_eStatus.compare_exchange_strong(expected, Status::kConnecting, std::memory_order_acq_rel, std::memory_order_acquire))
    {
        if(expected == Status::kCancelled)
        {
            m_response.nHttpCode = clientResponse::enumError::kUserCancelled;
            if(pSnapshot)
            {
                *pSnapshot = m_response;
            }
            m_eStatus = Status::kIdle;
        }
        return m_response;
    }

    m_connectionTimeout = connectionTimeout;
    m_processTimeout = processTimeout;

    bool bRetry = true;
    while(bRetry)
    {
        if(m_eStatus == Status::kCancelled)
        {
            m_response.nHttpCode = clientResponse::enumError::kUserCancelled;
            break;
        }

        ResetConnectionState();
        pml::log::trace("pml::restgoose") << "RestGoose:HttpClient::Run - connect to " << m_point.second;

        mg_mgr mgr;
        mg_mgr_init(&mgr);

        if(m_sDnsServer.empty() == false)
        {
            pml::log::trace("pml::restgoose") << "RestGoose:HttpClient::Run - Using custom DNS: " << m_sDnsServer;
            mgr.dns4.url = m_sDnsServer.c_str();
        }

        m_bUseProxy = is_proxy_needed(m_point.second, m_proxy, m_setExcludedEndpoints);

        if(m_bUseProxy && mg_url_is_ssl(m_proxy.Get().c_str()) &&
           mg_url_is_ssl(m_point.second.Get().c_str()))
        {
            pml::log::error("pml::restgoose") << "HTTPS destinations through HTTPS proxies are not supported";
            HandleErrorEvent("HTTPS destinations through HTTPS proxies are not supported");
            mg_mgr_free(&mgr);
            break;
        }

        auto theEndpoint = m_bUseProxy ? m_proxy.Get().c_str() : m_point.second.Get().c_str();

        if(auto pConnection = mg_http_connect(&mgr, theEndpoint, evt_handler, (void*)this); pConnection == nullptr)
        {
            pml::log::error("pml::restgoose") << "HttpClient - Could not create connection";
            m_response.nHttpCode = clientResponse::enumError::kErrorSetup;
            bRetry = false;
        }
        else
        {
            if(!m_bUseProxy)
            {
                pml::log::trace("pml::restgoose") << "RestGoose:HttpClient::Run - connecting " << m_point.second;
            }
            else
            {
                pml::log::trace("pml::restgoose") << "RestGoose:HttpClient::Run - connecting " << m_point.second << " via proxy " << m_proxy;
            }

            DoLoop(mgr);
            
            if(m_eStatus == Status::kRedirecting)
            {
                if(m_nRedirects >= kMaxRedirects)
                {
                    pml::log::trace("pml::restgoose") << "HttpClient - Too many redirects";
                    if(SetStatusUnlessCancelled(Status::kComplete))
                    {
                        m_response.nHttpCode = clientResponse::enumError::kErrorReply;
                    }
                    else
                    {
                        m_response.nHttpCode = clientResponse::enumError::kUserCancelled;
                    }
                    bRetry = false;
                }
                else
                {
                    m_nRedirects++;
                    pml::log::trace("pml::restgoose") << "HttpClient - Redirecting to " << m_sRedirectLocation;
                    bRetry = SetupRedirect();
                    if(!bRetry && m_eStatus == Status::kCancelled)
                    {
                        m_response.nHttpCode = clientResponse::enumError::kUserCancelled;
                    }
                }
            }
            else if(m_eStatus == Status::kComplete)
            {
                bRetry = false;
                pml::log::trace("pml::restgoose") << "HttpClient - Complete";
            }
            else if(m_eStatus == Status::kCancelled)
            {
                bRetry = false;
                m_response.nHttpCode = clientResponse::enumError::kUserCancelled;
                pml::log::trace("pml::restgoose") << "HttpClient - Cancelled";
            }
            else
            {
                bRetry = false;
                pml::log::trace("pml::restgoose") << "HttpClient - Timed out";
                //timed out
                m_response.nHttpCode = clientResponse::enumError::kErrorTime;
            }
        }

        mg_mgr_free(&mgr);
    }

    if(pSnapshot)
    {
        *pSnapshot = m_response;
    }
    m_eStatus = Status::kIdle;
    return m_response;
}

void HttpClientImpl::DoLoop(mg_mgr& mgr) const
{
    auto start = std::chrono::system_clock::now();
    while(m_eStatus != Status::kRedirecting && m_eStatus != Status::kComplete && m_eStatus != Status::kCancelled)
    {
        mg_mgr_poll(&mgr, 100);

        auto now = std::chrono::system_clock::now();

        if((m_eStatus == Status::kConnecting && std::chrono::duration_cast<std::chrono::milliseconds>(now-start) > m_connectionTimeout) ||
           (m_eStatus != Status::kConnecting && m_processTimeout.count() != 0 && std::chrono::duration_cast<std::chrono::milliseconds>(now-start) > m_processTimeout))
        {
            pml::log::trace("pml::restgoose") << "HttpClientImpl\tTimeout";
            break;
        }
    }
}

unsigned long HttpClientImpl::WorkoutFileSize(const std::filesystem::path& filename)
{
    unsigned long nLength = 0;
    m_ifs.open(filename.string(), std::ifstream::ate | std::ifstream::binary);
    if(m_ifs.is_open() == false)
    {
        m_response.nHttpCode = clientResponse::enumError::kErrorFileRead;
        SetStatusUnlessCancelled(Status::kComplete);
    }
    else
    {
        nLength = m_ifs.tellg();
        m_ifs.close();
    }
    return nLength;
}

unsigned long HttpClientImpl::ComputeAndCacheContentLength()
{
    if(m_vPostData.empty())
    {
        m_nContentLength = 0;
    }
    else if(m_vPostData.size() == 1)
    {
        if(m_vPostData.back().filepath.string().empty())
        {
            m_nContentLength =  m_vPostData.back().data.Get().length();
        }
        else
        {
            m_nContentLength = WorkoutFileSize(m_vPostData.back().filepath);
        }
    }
    else
    {
        m_nContentLength = 0;
        for(auto& part : m_vPostData)
        {
            if(part.filepath.string().empty())
            {
                part.sHeader = kBoundaryDivider;
                part.sHeader += kContentDisposition+part.name.Get()+kCloseQuote+kCrLf;
                part.sHeader += kCrLf;

                m_nContentLength += part.sHeader.length();
                m_nContentLength += part.data.Get().length();
                m_nContentLength += kCrLf.length();
            }
            else
            {
                part.sHeader = kBoundaryDivider;
                part.sHeader += kContentDisposition+part.name.Get()+kCloseQuote+kFilename+part.filepath.string()+kCloseQuote+kCrLf;
                part.sHeader += "Content-Type: application/octet-stream\r\n";
                part.sHeader += "Content-Transfer-Encoding: binary\r\n";
                part.sHeader += kCrLf;

                m_nContentLength += part.sHeader.length();
                m_nContentLength += WorkoutFileSize(part.filepath);
                m_nContentLength += kCrLf.length();
            }
        }
        //last boundary
        m_nContentLength += kBoundaryLast.length();

    }
    return m_nContentLength;
}


void HttpClientImpl::HandleWroteEvent(mg_connection* pConnection, int nBytes)
{
    if(pConnection->is_tls_hs || pConnection->is_closing || m_eStatus == Status::kComplete || m_eStatus == Status::kCancelled || m_proxyState == ProxyState::kAwaitingConnect || m_proxyState == ProxyState::kAwaitingTls)
    {
        return;
    }

    if(m_eStatus != Status::kConnected)
    {
        m_nBytesSent += nBytes;
    }

    if(m_pUploadProgressCallback)
    {
        m_pUploadProgressCallback(m_nBytesSent, m_nContentLength);
    }


    if(m_vPostData.size() == 1)
    {
        HandleSimpleWroteEvent(pConnection);
    }
    else
    {
        HandleMultipartWroteEvent(pConnection);
    }


}

void HttpClientImpl::HandleSimpleWroteEvent(mg_connection* pConnection)
{
    if(m_vPostData.back().filepath.string().empty())    //no filepath so sending the text
    {
        if(m_eStatus == Status::kConnected)
        {
            mg_send(pConnection, m_vPostData.back().data.Get().c_str(), m_vPostData.back().data.Get().length());
            SetStatusUnlessCancelled(Status::kSending);
        }
    }
    else
    {
        SendFile(pConnection, m_vPostData.back().filepath, (m_eStatus == Status::kConnected));
        if(m_eStatus != Status::kComplete)
        {
            SetStatusUnlessCancelled(Status::kSending);
        }
    }
}

bool HttpClientImpl::SendFile(mg_connection* pConnection, const std::filesystem::path& filepath, bool bOpen)
{
    if(bOpen)
    {
        m_ifs.open(filepath.string(), std::ifstream::binary);
        if(m_ifs.is_open() == false)
        {
            pml::log::trace("pml::restgoose") << "HttpClient: Unable to open file " << filepath << " to upload.";
            m_response.nHttpCode = clientResponse::enumError::kErrorFileRead;
            SetStatusUnlessCancelled(Status::kComplete);
        }
    }
    if(m_ifs.is_open())
    {
        std::array<char, 61440> buffer;
        if(m_ifs.read(buffer.data(), 61440) || m_ifs.eof())
        {
            mg_send(pConnection, buffer.data(), m_ifs.gcount());

            if(m_ifs.eof()) //finished sending
            {
                m_ifs.close();
                return true;
            }
        }
        else if(m_ifs.bad())
        {
            pml::log::trace("pml::restgoose") << "HttpClient: Unable to read file " << filepath << " to upload.";
            m_response.nHttpCode = clientResponse::enumError::kErrorFileRead;
            SetStatusUnlessCancelled(Status::kComplete);
        }
    }
    return false;
}

void HttpClientImpl::SetUploadProgressCallback(const std::function<void(unsigned long, unsigned long)>& pCallback)
{
    m_pUploadProgressCallback = pCallback;
}

void HttpClientImpl::SetDownloadProgressCallback(const std::function<void(unsigned long, unsigned long)>& pCallback)
{
    m_pDownloadProgressCallback = pCallback;
}

void HttpClientImpl::HandleMultipartWroteEvent(mg_connection* pConnection)
{

    //if connected then deal with first part
    if(m_eStatus == Status::kConnected && m_proxyState == ProxyState::kNone)
    {
        m_nPostPart = 0;
        SetStatusUnlessCancelled(Status::kSending);
    }
    if(m_nPostPart < m_vPostData.size())
    {
        if(m_ifs.is_open() == false)    //not currently sending a file
        {
            mg_send(pConnection, m_vPostData[m_nPostPart].sHeader.c_str(), m_vPostData[m_nPostPart].sHeader.length());

            if(m_vPostData[m_nPostPart].filepath.string().empty())
            {
                mg_send(pConnection, m_vPostData[m_nPostPart].data.Get().c_str(), m_vPostData[m_nPostPart].data.Get().length());
                mg_send(pConnection, kCrLf.c_str(), kCrLf.length());

                ++m_nPostPart;
            }
            else if(SendFile(pConnection, m_vPostData[m_nPostPart].filepath, true) == true)
            {   //opened and sent in one fell swoop
                mg_send(pConnection, kCrLf.c_str(), kCrLf.length());
                ++m_nPostPart;
            }
        }
        else
        {

            if(SendFile(pConnection, m_vPostData[m_nPostPart].filepath, false) == true)
            {   //all sent
                mg_send(pConnection, kCrLf.c_str(), kCrLf.length());
                ++m_nPostPart;
            }
        }
        if(m_nPostPart == m_vPostData.size())
        {
            mg_send(pConnection, kBoundaryLast.c_str(), kBoundaryLast.length());
        }
    }
}

HttpClientImpl::~HttpClientImpl()=default;


void HttpClientImpl::Cancel()
{
    auto status = m_eStatus.load(std::memory_order_acquire);
    while(status == Status::kQueued || status == Status::kConnecting ||
          status == Status::kConnected || status == Status::kSending ||
          status == Status::kReceiving || status == Status::kRedirecting)
    {
        if(m_eStatus.compare_exchange_weak(status, Status::kCancelled, std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return;
        }
    }
}


bool HttpClientImpl::IgnoreSSLErrors(bool bIgnore)
{
    if(m_eStatus == Status::kIdle)
    {
        m_bIgnoreSSLErrors = bIgnore;
        return true;
    }
    return false;
}


bool HttpClientImpl::SetBasicAuthentication(const userName& user, const password& pass)
{
    if(m_eStatus == Status::kIdle)
    {
        std::string str = user.Get()+":"+pass.Get();
        std::string buff(((str.length() + 2) / 3) * 4 + 1, '\0');
        mg_base64_encode((const unsigned char*)str.c_str(), str.length(), buff.data(), buff.size());
        m_mHeaders[headerName("Authorization")] =  headerValue("Basic "+std::string(buff.c_str()));
        return true;
    }
    return false;
}

bool HttpClientImpl::SetBearerAuthentication(const std::string& sToken)
{
    if(m_eStatus == Status::kIdle)
    {
        m_mHeaders[headerName("Authorization")] =  headerValue("Bearer "+sToken);
        return true;
    }
    return false;
}

bool HttpClientImpl::SetMethod(const httpMethod& method)
{
    if(m_eStatus == Status::kIdle)
    {
        m_point = methodpoint(method, m_point.second);
        return true;
    }
    return false;
}

bool HttpClientImpl::SetEndpoint(const endpoint& target)
{
    if(m_eStatus == Status::kIdle)
    {
        m_point = methodpoint(m_point.first, target);
        return true;
    }
    return false;
}

bool HttpClientImpl::SetData(const Json::Value& jsData)
{
    if(m_eStatus == Status::kIdle)
    {
        m_vPostData.clear();
        m_vPostData.emplace_back(partName(""), textData(convert_from_json(jsData)));
        return true;
    }
    return false;
}

bool HttpClientImpl::SetData(const textData& data)
{
    if(m_eStatus == Status::kIdle)
    {
        m_vPostData.clear();
        m_vPostData.emplace_back(partName(""), data);
        return true;
    }
    return false;
}

bool HttpClientImpl::SetFile(const textData& filename, const std::filesystem::path& filepath)
{
    if(m_eStatus == Status::kIdle)
    {
        m_vPostData.clear();
        m_vPostData.emplace_back(partName(""), filename, filepath);
        return true;
    }
    return false;
}

bool HttpClientImpl::SetPartData(const std::vector<partData>& vData)
{
    if(m_eStatus == Status::kIdle)
    {
        m_vPostData = vData;
        return true;
    }
    return false;
}

bool HttpClientImpl::AddHeaders(const headers& mHeaders)
{
    if(m_eStatus == Status::kIdle)
    {
        m_mHeaders.insert(mHeaders.begin(), mHeaders.end());
        return true;
    }
    return false;
}

bool HttpClientImpl::SetExpectedResponse(const clientResponse::enumResponse eResponse)
{
    if(m_eStatus == Status::kIdle)
    {
        m_eResponse = eResponse;
        return true;
    }
    return false;
}

bool HttpClientImpl::SetRedirectPolicy(RedirectPolicy policy)
{
    if(policy != RedirectPolicy::kNever &&
       policy != RedirectPolicy::kSameOrigin &&
       policy != RedirectPolicy::kCrossOriginSafe)
    {
        return false;
    }

    if(m_eStatus == Status::kIdle)
    {
        m_redirectPolicy = policy;
        return true;
    }
    return false;
}

bool HttpClientImpl::SetCertificateAuthority(const std::filesystem::path& ca)
{
    if(m_eStatus == Status::kIdle)
    {
        m_ca = ca;
        auto data = load_tls(m_ca);
        if(!data.has_value())
        {
            return false;   
        }
        m_sCA = data.value();
        return true;
    }
    return false;
}

bool HttpClientImpl::SetClientCertificate(const std::filesystem::path& cert, const std::filesystem::path& key)
{
    if(m_eStatus == Status::kIdle)
    {
        m_cert = cert;
        m_key = key;

        auto certData = load_tls(m_cert);
        auto keyData = load_tls(m_key);
        if(!certData.has_value() || !keyData.has_value())
        {
            return false;   
        }
        m_sCert = certData.value();
        m_sKey = keyData.value();
        return true;
    }
    return false;
}

void HttpClientImpl::UseProxy(const endpoint& proxy, const std::set<endpoint>& excludedEndpoints)
{
    m_proxy = proxy;
    m_setExcludedEndpoints = excludedEndpoints;
}

void HttpClientImpl::SetDNS(const std::string& sDnsServer)
{
    m_sDnsServer = sDnsServer;
    if(m_sDnsServer.empty() == false)
    {
        if(m_sDnsServer.substr(0, 6) != "udp://")
        {
            m_sDnsServer = "udp://"+m_sDnsServer;
        }
        if(m_sDnsServer.find(':', 6) == std::string::npos)
        {
            m_sDnsServer += ":53";
        }
    }
}   


}