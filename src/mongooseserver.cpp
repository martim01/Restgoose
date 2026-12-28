#include "mongooseserver.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <system_error>
#include <thread>

#include "json/json.h"
#include "log.h"

#include "threadpool.h"
#include "rgutils.h"


bool case_ins_less(std::string_view s1, std::string_view s2)
{
    return std::lexicographical_compare(s1.begin(), s1.end(), s2.begin(), s2.end(), [](unsigned char a, unsigned char b){ return toupper(a) < toupper(b); });
}




static void mgpml_log(char ch, void*)
{
    static pml::log::Stream ls;
    ls.SetLevel(pml::log::Level::kDebug);
    if(ch != '\n')
    {
        ls << ch;
    }
    else
    {
        ls << std::endl;
    }
}



bool operator<(const methodpoint& e1, const methodpoint& e2)
{
    return (e1.first.Get() < e2.first.Get() || (e1.first.Get() == e2.first.Get() && case_ins_less(e1.second.Get(), e2.second.Get())));
}



using namespace std::placeholders;
namespace pml::restgoose
{

const std::string kDisposition = "Content-Disposition: ";
const std::string kName = " name=";
const std::string kFilename = " filename=";

const std::string kLogPrefix = "pml::restgoose";

static struct mg_http_serve_opts s_ServerOpts;

bool end_less::operator() (endpoint e1, endpoint e2) const
{
    return std::lexicographical_compare(e1.Get().begin(), e1.Get().end(), e2.Get().begin(), e2.Get().end(), [](unsigned char a, unsigned char b){
                                        return toupper(a) < toupper(b);
                                        });
}



size_t get_number_of_connections(const mg_mgr& mgr)
{
    size_t nCount = 0;
    if(mg_connection* pTmp = mgr.conns; pTmp)
    {
        nCount++;
        while((pTmp = pTmp->next) != nullptr)
        {
            ++nCount;
        }
    }
    return nCount;
}

/*
size_t do_get_number_of_websocket_connections(const mg_mgr& mgr)
{
    size_t nCount = 0;
    if(mg_connection* pTmp = mgr.conns; pTmp)
    {
        do
        {
            if(pTmp->is_websocket)
            {
                nCount++;
            }
        }while((pTmp = pTmp->next) != nullptr);
    }
    return nCount;
}
    */

headerValue get_header(struct mg_http_message* pMessage, const headerName& name)
{
    headerValue value("");
    if(mg_str const* pStr = mg_http_get_header(pMessage, name.Get().c_str()); pStr && pStr->len > 0)
    {
        value = headerValue(std::string(pStr->buf, pStr->len));
    }
    return value;
}



std::vector<partData> create_part_data(const mg_str& str, const headerValue& contentType)
{
    pml::log::trace("pml::restgoose") << "CreatePartData " << contentType;
    if(contentType.Get() != "application/x-www-form-urlencoded")
    {
        return {partData(partName(""), textData(std::string(str.buf, str.buf+str.len)))};
    }
    else
    {
        auto vSplit = split_string(std::string(str.buf, str.buf+str.len), '&');
        std::vector<partData> vData;
        vData.reserve(vSplit.size());

        for(const auto& sEntry : vSplit)
        {
            auto nPos = sEntry.find('=');
            if(nPos == std::string::npos)
            {
                vData.emplace_back(partName(""), textData(sEntry));
            }
            else
            {
                vData.emplace_back(partName(sEntry.substr(0,nPos)), textData(sEntry.substr(nPos+1)));
            }
        }
        return vData;
    }
}

partData create_part_data(const mg_http_part& mgpart, const headerValue& )
{
    const std::string name(mgpart.name.buf, mgpart.name.len);
    const std::string filename(mgpart.filename.buf, mgpart.filename.len);
    const std::string body(mgpart.body.buf, mgpart.body.len);
    partData part{partName(name), textData(filename)};

    if(filename.empty())
    {
        part.data = textData(body);
        return part;
    }

    part.filepath = create_tmp_file_name(std::filesystem::temp_directory_path());
    if(part.filepath.empty())
    {
        pml::log::error("pml::restgoose") << "Could not create a temporary file for multipart upload";
        part.data = textData(body);
        return part;
    }

    std::ofstream file(part.filepath, std::ios::binary | std::ios::trunc);
    if(file)
    {
        file.write(body.data(), static_cast<std::streamsize>(body.size()));
        file.close();
    }
    if(!file)
    {
        std::error_code errorCode;
        std::filesystem::remove(part.filepath, errorCode);
        part.filepath.clear();
        part.data = textData(body);
        pml::log::error("pml::restgoose") << "Could not write temporary multipart file";
    }
    return part;
}

class TemporaryPartFiles
{
    public:
        explicit TemporaryPartFiles(const std::vector<partData>& parts)
        {
            for(const auto& part : parts)
            {
                if(part.filepath.empty() == false)
                {
                    m_paths.push_back(part.filepath);
                }
            }
        }

        ~TemporaryPartFiles()
        {
            for(const auto& path : m_paths)
            {
                std::error_code errorCode;
                std::filesystem::remove(path, errorCode);
                if(errorCode)
                {
                    pml::log::error("pml::restgoose") << "Could not remove temporary multipart file " << path << ": " << errorCode.message();
                }
            }
        }

    private:
        std::vector<std::filesystem::path> m_paths;
};


std::string decode_query_string(mg_http_message const* pMessage)
{
    if(pMessage->query.len > 0)
    {
        char decode[6000];
        if(mg_url_decode(pMessage->query.buf, pMessage->query.len, decode, 6000, 0) < 0)
        {
            return std::string("");
        }
        return std::string(decode);
    }
    return std::string("");
}

query extract_query(mg_http_message const* pMessage)
{
    query mDecode;

    auto sQuery = decode_query_string(pMessage);

    auto vQuery = split_string(sQuery, '&');
    for(const auto& sParam : vQuery)
    {
        auto vValue = split_string(sParam, '=');
        if(vValue.size() == 2 && vValue[0].empty() == false)
        {
            mDecode.try_emplace(queryKey(vValue[0]), vValue[1]);
        }
        else if(vValue.size() == 1 && vValue[0].empty() == false)
        {
            mDecode.try_emplace(queryKey(vValue[0]), "");
        }
    }
    return mDecode;
}


static int is_websocket(const struct mg_connection* nc)
{
    return nc->is_websocket;
}



void ev_handler(mg_connection *pConnection, int nEvent, void* pData)
{
    if(nEvent == 0 || pConnection->fn_data == nullptr)
    {
        return;
    }

    auto pThread = reinterpret_cast<MongooseServer*>(pConnection->fn_data);

    pThread->HandleEvent(pConnection, nEvent, pData);
}


void MongooseServer::EventWebsocketOpen(mg_connection const* pConnection, int , void* )
{
    pml::log::trace("pml::restgoose") << "EventWebsocketOpen";
    std::scoped_lock lock(m_mutexSubscribers);
    if(auto itSub = m_mSubscribers.find(const_cast<mg_connection*>(pConnection));
       itSub != m_mSubscribers.end() && !itSub->second.bCounted)
    {
        itSub->second.bCounted = true;
        ++m_nWebsocketConnections;
    }
}

bool MongooseServer::AuthenticateWebsocket(const subscriber& sub, const Json::Value& jsData)
{
    std::scoped_lock lg(m_mutex);

    pml::log::trace("pml::restgoose") << "AuthenticateWebsocket";
    if(m_tokenCallback)
    {
        return AuthenticateWebsocketBearer(sub, jsData);
    }
    else if(m_mUsers.empty() == false)
    {
        return AuthenticateWebsocketBasic(sub,jsData);
    }
    else
    {
        return true;
    }
}

bool MongooseServer::AuthenticateWebsocketBasic(const subscriber& sub, const Json::Value& jsData)
{
    if(jsData.isMember("user") && jsData["user"].isString() && jsData.isMember("password") && jsData["password"].isString())
    {
        userName authenticatedUser("");
        if(auto itUser = m_mUsers.find(userName(jsData["user"].asString()));itUser != m_mUsers.end() && itUser->second.Get() == jsData["password"].asString())
        {
            authenticatedUser = itUser->first;
        }
    

        if(authenticatedUser.Get().empty() == false)
        {
            std::function<bool(const endpoint&, const query&, const userName&, const ipAddress&)> fnAuth;
            {
                std::scoped_lock lgWs(m_mutexWebsocketEndpoints);
                if(auto itEndpoint = m_mWebsocketAuthenticationEndpoints.find(sub.theEndpoint); itEndpoint != m_mWebsocketAuthenticationEndpoints.end())
                {
                    fnAuth = itEndpoint->second;
                }
            }

            if(fnAuth)
            {
                if(fnAuth(sub.theEndpoint, sub.queryParams, authenticatedUser, sub.peer))
                {
                    pml::log::info("pml::restgoose") << "Websocket subscriber: " << sub.peer << " authorized";

                    return true;
                }
                else
                {
                    pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " not authorized";
                    return false;
                }
            }
            else
            {
                pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " endpoint: " << sub.theEndpoint << " has not authorization function";
                return false;
            }
        }
        else
        {
            pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " User not found or password not correct";
            return false;
        }
    }
    else
    {
        pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " No user or password sent";
        return false;
    }
}

bool MongooseServer::AuthenticateWebsocketBearer(const subscriber& sub, const Json::Value& jsData)
{
    std::string sToken;
    if(m_bAuthenticateWSViaQuery)
    {
        if(auto itToken = sub.queryParams.find(queryKey("access_token")); itToken != sub.queryParams.end())
        {
            sToken = itToken->second.Get();
        }
    }
    else if(jsData["bearer"].isString())
    {
        sToken = jsData["bearer"].asString();
    }

    std::function<bool(const endpoint&, const query&, const userName&, const ipAddress&)> fnAuth;
    {
        std::scoped_lock lgWs(m_mutexWebsocketEndpoints);
        if(auto itEndpoint = m_mWebsocketAuthenticationEndpoints.find(sub.theEndpoint); itEndpoint != m_mWebsocketAuthenticationEndpoints.end())
        {
            fnAuth = itEndpoint->second;
        }
    }

    if(fnAuth)
    {
        if(fnAuth(sub.theEndpoint, sub.queryParams, userName(sToken), sub.peer))
        {
            pml::log::info("pml::restgoose") << "Websocket subscriber: " << sub.peer << " authorized";
            return true;
        }
        else
        {
            pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " not authorized";
            return false;
        }
    }
    else
    {
        pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " endpoint: " << sub.theEndpoint << " has not authorization function";
        return false;
    }


}



void MongooseServer::EventWebsocketMessage(mg_connection* pConnection, int, void* pData )
{
    pml::log::trace("pml::restgoose") << "RestGoose::Server\tEventWebsocketMessage";

    auto pMessage = reinterpret_cast<mg_ws_message*>(pData);
    std::string sMessage(pMessage->data.buf, pMessage->data.len);

    Json::Value jsData;
    try
    {
        std::stringstream ss;
        ss.str(sMessage);
        ss >> jsData;

        if(jsData["action"].isString() && jsData["action"].asString().substr(0,1) == "_")
        {
            std::scoped_lock lgSubscribers(m_mutexSubscribers);
            if(auto itSubscriber = m_mSubscribers.find(pConnection); itSubscriber != m_mSubscribers.end())
            {
                HandleInternalWebsocketMessage(pConnection, itSubscriber->second, jsData);
            }
        }
        else
        {
            std::unique_ptr<subscriber> pSub;
            {
                std::scoped_lock lgSubscribers(m_mutexSubscribers);
                if(auto itSubscriber = m_mSubscribers.find(pConnection); itSubscriber != m_mSubscribers.end())
                {
                    pSub = std::make_unique<subscriber>(itSubscriber->second);
                }
            }

            if(pSub)
            {
                HandleExternalWebsocketMessage(pConnection, *pSub, jsData);
            }
        }
    }
    catch(const Json::RuntimeError& e)
    {
        pml::log::error("pml::restgoose") << "Unable to convert '" << sMessage << "' to JSON: " << e.what();
    }

}

void MongooseServer::DoWebsocketAuthentication(mg_connection* pConnection, subscriber& sub, const Json::Value& jsData)
{
    if(sub.bAuthenticated = AuthenticateWebsocket(sub, jsData); sub.bAuthenticated)
    {
        pml::log::trace("pml::restgoose") << "RestGoose::Server\tHandleInternalWebsocketMessage: Authenticated";
        AddWebsocketSubscriptions(sub, jsData);
    }
    else
    {
        pml::log::log(pml::log::Level::kDebug) << "Websocket subscriber not authenticated: close";
        pConnection->is_closing = 1;
    }
}

void MongooseServer::HandleInternalWebsocketMessage(mg_connection* pConnection, subscriber& sub, const Json::Value& jsData)
{
    if(jsData["action"].asString() == "_authentication")
    {
        DoWebsocketAuthentication(pConnection, sub, jsData);
    }
    else
    {
        if(sub.bAuthenticated)
        {
            if(jsData["action"].asString() == "_add")
            {
                AddWebsocketSubscriptions(sub, jsData);
            }
            else if(jsData["action"].asString() == "_remove")
            {
                RemoveWebsocketSubscriptions(sub, jsData);
            }
        }
        else
        {
            pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " attempted to send data before authenticating. " << " Close the connection";
            pConnection->is_closing = 1;
        }
    }

}

void MongooseServer::HandleExternalWebsocketMessage(mg_connection* pConnection, const subscriber& sub, const Json::Value& jsData)
{
    pml::log::trace("pml::restgoose") << "RestGoose::Server\tHandleExternalWebsocketMessage";
    if(sub.bAuthenticated)
    {
        std::function<bool(const endpoint&, const Json::Value&)> fnMessage;
        {
            std::scoped_lock lgWs(m_mutexWebsocketEndpoints);
            if(auto itEndpoint = m_mWebsocketMessageEndpoints.find(sub.theEndpoint); itEndpoint != m_mWebsocketMessageEndpoints.end())
            {
                fnMessage = itEndpoint->second;
            }
        }

        if(fnMessage)
        {
            if(fnMessage(sub.theEndpoint, jsData) == false)
            {
                //a false return means close the websocket
                pConnection->is_closing = 1;
            }
        }
        else
        {
            pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " has no message methodpoint!";
        }
    }
    else
    {
        pml::log::warning("pml::restgoose") << "Websocket subscriber: " << sub.peer << " attempted to send data before authenticating. " <<  " Close the connection";
        pConnection->is_closing = 1;
    }
}

void MongooseServer::AddWebsocketSubscriptions(subscriber& sub, const Json::Value& jsData) const
{
    pml::log::debug("pml::restgoose") << "Websocket subscriber: " << sub.peer << " adding subscriptions " << jsData;

    if(jsData["endpoints"].isArray())
    {
        for(const auto& jsEndpoint : jsData["endpoints"])
        {
            pml::log::debug("pml::restgoose") << "Websocket subscriber: " << sub.peer << " adding subscription " << jsEndpoint.asString();
            sub.setEndpoints.emplace(jsEndpoint.asString());
        }
    }
}

void MongooseServer::RemoveWebsocketSubscriptions(subscriber& sub, const Json::Value& jsData) const
{
    pml::log::debug("pml::restgoose") << "Websocket subscriber: " << sub.peer << " removing subscriptions " << jsData;

    if(jsData["endpoints"].isArray())
    {
        for(const auto& jsEndpoint : jsData["endpoints"])
        {
            sub.setEndpoints.erase(endpoint(jsEndpoint.asString()));
        }
    }
}

void MongooseServer::EventWebsocketCtl(mg_connection *pConnection, int , void* pData)
{
    auto pMessage = reinterpret_cast<mg_ws_message*>(pData);
    switch((pMessage->flags&15))
    {
        case WEBSOCKET_OP_PONG:
            {
                std::scoped_lock lgSubscribers(m_mutexSubscribers);
                auto itSub = m_mSubscribers.find(pConnection);
                if(itSub != m_mSubscribers.end())
                {
                    itSub->second.bPonged = true;
                }
            }
            break;
        case WEBSOCKET_OP_TEXT:
            {
                std::string sData;
                sData.assign(pMessage->data.buf, pMessage->data.len);

                pml::log::debug("pml::restgoose") << "Websocket ctl: [" << (int)pMessage->flags << "] " << sData;
            }
            break;
        case WEBSOCKET_OP_CLOSE:
            {
                pml::log::debug("pml::restgoose") << "WebsocketCtl - close";
                CloseWebsocket(pConnection);
            }
            break;
    }
}

void MongooseServer::CloseWebsocket(mg_connection* pConnection)
{
    endpoint theEndpoint("");
    ipAddress peer("");
    bool bHasSubData = false;
    bool bWasCounted = false;
    {
        std::scoped_lock lgSubscribers(m_mutexSubscribers);
        if(auto itSub = m_mSubscribers.find(pConnection); itSub != m_mSubscribers.end())
        {
            theEndpoint = itSub->second.theEndpoint;
            peer = itSub->second.peer;
            bWasCounted = itSub->second.bCounted;
            bHasSubData = true;
            m_mSubscribers.erase(itSub);
        }
    }

    if(bWasCounted)
    {
        --m_nWebsocketConnections;
    }

    if(bHasSubData && bWasCounted)
    {
        std::function<void(const endpoint&, const ipAddress&)> fnClose;
        {
            std::scoped_lock lgWs(m_mutexWebsocketEndpoints);
            if(auto itEndpoint = m_mWebsocketCloseEndpoints.find(theEndpoint); itEndpoint != m_mWebsocketCloseEndpoints.end())
            {
                fnClose = itEndpoint->second;
            }
        }

        if(fnClose)
        {
            fnClose(theEndpoint, peer);
        }
    }
}


authorised MongooseServer::CheckAuthorization(mg_http_message* pMessage)
{
    //check if the endpoint is one we've unprotected
    if(auto thePoint = GetMethodPoint(pMessage); MethodPointUnprotected(thePoint))
    {
        return std::make_pair(true, userName(""));
    }
    else if(m_tokenCallback)
    {
        return CheckAuthorizationBearer(thePoint, pMessage);
    }
    else if(m_mUsers.empty() == false)
    {
        return CheckAuthorizationBasic(pMessage);
    }
    else
    {
        return std::make_pair(true, userName(""));
    }
}

authorised MongooseServer::CheckAuthorizationBasic(mg_http_message* pMessage)
{
    std::scoped_lock lg(m_mutex);

    char sUser[255];
    char sPass[255];
    mg_http_creds(pMessage, sUser, 255, sPass, 255);

    if(auto itUser = m_mUsers.find(userName(sUser)); itUser != m_mUsers.end() && itUser->second.Get() == std::string(sPass))
    {
        return std::make_pair(true, itUser->first);
    }
    else
    {
        pml::log::info("pml::restgoose") << "CheckAuthorization: user '" << sUser <<" with given password not found";
        return std::make_pair(false, userName(""));
    }
}

authorised MongooseServer::CheckAuthorizationBearer(const methodpoint& thePoint, mg_http_message* pMessage)
{
    std::scoped_lock lg(m_mutex);

    char sBearer[65535];
    char sPass[65535];
    mg_http_creds(pMessage, sBearer, 65535, sPass, 65535);
    
    if(m_tokenCallback(thePoint, sPass))
    {
        return std::make_pair(true, userName(sPass));
    }
    else
    {
        return std::make_pair(false, userName(""));
    }

}

methodpoint MongooseServer::GetMethodPoint(mg_http_message* pMessage) const
{
    char decode[6000];
    if(mg_url_decode(pMessage->uri.buf, pMessage->uri.len, decode, 6000, 0) < 0)
    {
        return methodpoint(httpMethod(""), endpoint(""));
    }

    std::string sUri(decode);
    pml::log::trace("pml::restgoose") << "GetMethodPoint: '" << sUri    << "'";

    if(sUri[sUri.length()-1] == '/' && sUri.length() > 1)    //get rid of trailling / if it's not the root endpoint
    {
        sUri = sUri.substr(0, sUri.length()-1);
    }

    //@todo possibly allow user to decide if should be case insensitive or not
    //transform(sUri.begin(), sUri.end(), sUri.begin(), ::tolower);

    //remove any double /
    std::string sPath;
    char c(0);
    for(const auto& ch : sUri)
    {
        if(ch != c || c != '/')
        {
            sPath += ch;
        }
        c = ch;
    }
    sUri = sPath;

    std::string sMethod(pMessage->method.buf);
    size_t nSpace = sMethod.find(' ');
    sMethod = sMethod.substr(0, nSpace);

    return methodpoint(httpMethod(sMethod), endpoint(sUri));

}

void MongooseServer::EventHttp(mg_connection *pConnection, int, void* pData)
{
    auto pMessage = reinterpret_cast<mg_http_message*>(pData);

    auto thePoint = GetMethodPoint(pMessage);
    auto content = mg_http_get_header(pMessage, "Content-Type");

    if(m_redirectType != redirectType::none)
    {
        SendRedirect(pConnection, thePoint.second);
        return;
    }

    std::string sContents;
    if(content && content->len > 0)
    {
        sContents = std::string(content->buf, content->len);
    }

    if(cmp_no_case(thePoint.first.Get(), "OPTIONS"))
    {
        SendOptions(pConnection, thePoint.second);
    }
    else if(InApiTree(thePoint.second))
    {

        pml::log::trace("pml::restgoose") << "'" << thePoint.second << "' in Api tree";
        bool bIsWsEndpoint = false;
        {
            std::scoped_lock lgWs(m_mutexWebsocketEndpoints);
            bIsWsEndpoint = (m_mWebsocketAuthenticationEndpoints.find(thePoint.second) != m_mWebsocketAuthenticationEndpoints.end()) || (m_mWebsocketOpenEndpoints.find(thePoint.second) != m_mWebsocketOpenEndpoints.end()) || (m_mWebsocketMessageEndpoints.find(thePoint.second) != m_mWebsocketMessageEndpoints.end()) || (m_mWebsocketCloseEndpoints.find(thePoint.second) != m_mWebsocketCloseEndpoints.end());
        }

        if(bIsWsEndpoint)
        {
            EventHttpWebsocket(pConnection, pMessage, thePoint.second);
        }
        else if(sContents.find("multipart") != std::string::npos)
        {
            EventHttpApiMultipart(pConnection, pMessage, thePoint);
        }
        else
        {
            EventHttpApi(pConnection, pMessage, thePoint);
        }
    }
    else
    {
        pml::log::trace("pml::restgoose") << "'" << thePoint.second << "' not in Api tree";
        auto [bAuth, user] = CheckAuthorization(pMessage);
        if(bAuth == false)
        {
            SendAuthenticationRequest(pConnection, thePoint, false);
            return;
        }
        if(m_sStaticRootDir.empty())
        {
            mg_printf(pConnection, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
            pConnection->is_draining = 1;
            return;
        }

        std::error_code errorCode;
        const auto rootPath = std::filesystem::canonical(m_sStaticRootDir, errorCode);
        auto filePath = rootPath / std::filesystem::path(thePoint.second.Get()).relative_path();
        const auto isWithinRoot = [&rootPath](const std::filesystem::path& candidate)
        {
            return std::mismatch(rootPath.begin(), rootPath.end(), candidate.begin(), candidate.end()).first == rootPath.end();
        };
        if(!errorCode)
        {
            filePath = std::filesystem::canonical(filePath, errorCode);
        }
        if(!errorCode && std::filesystem::is_directory(filePath, errorCode) && !errorCode)
        {
            if(!isWithinRoot(filePath))
            {
                errorCode = std::make_error_code(std::errc::permission_denied);
            }
            else if(pMessage->uri.len == 0 || pMessage->uri.buf[pMessage->uri.len - 1] != '/')
            {
                std::string location(pMessage->uri.buf, pMessage->uri.len);
                location += '/';
                if(pMessage->query.len > 0)
                {
                    location += '?';
                    location.append(pMessage->query.buf, pMessage->query.len);
                }
                mg_printf(pConnection, "HTTP/1.1 301 Moved Permanently\r\nLocation: %s\r\nContent-Length: 0\r\n\r\n", location.c_str());
                pConnection->is_draining = 1;
                return;
            }

            filePath /= "index.html";
            filePath = std::filesystem::canonical(filePath, errorCode);
        }

        if(!errorCode && isWithinRoot(filePath))
        {
            if(std::filesystem::is_regular_file(filePath, errorCode) && !errorCode)
            {
                SendPage(pConnection, filePath);
                return;
            }
        }

        pml::log::warning("pml::restgoose") << "File not found: " << filePath;
        mg_printf(pConnection, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
        pConnection->is_draining = 1;
    }
}

void MongooseServer::SendPage(mg_connection* pConnection, const std::filesystem::path& filePath)
{
    auto sExtension = filePath.extension().string();
    std::transform(sExtension.begin(), sExtension.end(), sExtension.begin(), [](unsigned char ch)
    {
        return static_cast<char>(std::tolower(ch));
    });
    

    static const std::map<std::string, std::string, std::less<>> mimeTypes =
    {
        {".css", "text/css; charset=utf-8"},
        {".gif", "image/gif"},
        {".htm", "text/html; charset=utf-8"},
        {".html", "text/html; charset=utf-8"},
        {".ico", "image/x-icon"},
        {".jpeg", "image/jpeg"},
        {".jpg", "image/jpeg"},
        {".js", "text/javascript; charset=utf-8"},
        {".json", "application/json"},
        {".mjs", "text/javascript; charset=utf-8"},
        {".png", "image/png"},
        {".svg", "image/svg+xml"},
        {".ttf", "font/ttf"},
        {".txt", "text/plain; charset=utf-8"},
        {".wasm", "application/wasm"},
        {".webp", "image/webp"},
        {".woff", "font/woff"},
        {".woff2", "font/woff2"}
    };
    std::string sContentType;
    if(auto itMimeType = mimeTypes.find(sExtension); itMimeType != mimeTypes.end())
    {
        sContentType = itMimeType->second;
    }
    else
    {
        sContentType = "application/octet-stream";
    }

    std::ifstream file(filePath, std::ios::binary);
    if(!file)
    {
        pml::log::warning("pml::restgoose") << "Failed to open file: " << filePath;
        //send 404 not found
        mg_printf(pConnection, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
        return;
    }

    std::string page((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string sData;
    if(sContentType.rfind("text/html", 0) == 0)
    {
        
        sData.reserve(page.size());
        size_t pos = 0;
        while(pos < page.size())
        {
            const auto start = page.find("{{", pos);
            if(start == std::string_view::npos)
            {
                sData.append(page.substr(pos));
                break;
            }

            sData.append(page.substr(pos, start - pos));
            const auto end = page.find("}}", start + 2);
            if(end == std::string_view::npos)
            {
                sData.append(page.substr(start));
                break;
            }

            const auto key = page.substr(start + 2, end - start - 2);
            if(const auto it = m_mPlaceholders.find(key); it != m_mPlaceholders.end())
            {
                sData.append(it->second);
            }
            else
            {
                sData.append(page.substr(start, end + 2 - start));
            }
            pos = end + 2;
        }
    }
    else
    {
        sData = std::move(page);
    }

    mg_printf(pConnection, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\nX-Content-Type-Options: nosniff\r\n\r\n",
              sContentType.c_str(), sData.size());
    mg_send(pConnection, sData.data(), sData.size());
    mg_send(pConnection, "", 0);
    pConnection->is_draining = 1;
}

void MongooseServer::EventHttpWebsocket(mg_connection *pConnection, mg_http_message* pMessage, const endpoint& uri)
{
    pml::log::trace("pml::restgoose") << "RestGoose::Server\tEventHttpWebsocket";

    //create the peer address
    char buffer[256];
    mg_snprintf(buffer, sizeof(buffer), "%M", mg_print_ip, &pConnection->rem);

    std::stringstream ssPeer;
    ssPeer << buffer << ":" << pConnection->rem.port;

    ipAddress peerAddress("");
    bool bAuthenticated = false;
    {
        std::scoped_lock lgSubscribers(m_mutexSubscribers);
        auto itSub = m_mSubscribers.try_emplace(pConnection, uri, ipAddress(ssPeer.str()), extract_query(pMessage)).first;
        itSub->second.setEndpoints.insert(uri);
    }

    mg_ws_upgrade(pConnection, pMessage, nullptr);
    if(!pConnection->is_websocket)
    {
        std::scoped_lock lgSubscribers(m_mutexSubscribers);
        m_mSubscribers.erase(pConnection);
        return;
    }

    {
        std::scoped_lock lgSubscribers(m_mutexSubscribers);
        auto itSub = m_mSubscribers.find(pConnection);
        if(itSub == m_mSubscribers.end())
        {
            return;
        }
        if(m_mUsers.empty() && m_tokenCallback == nullptr)
        {   //if we have not set up any users then we are not using authentication so we don't need to authenticate the websocket
            itSub->second.bAuthenticated = true;
            pml::log::trace("pml::restgoose") << "RestGoose::Server\tEventHttpWebsocket: Authenticated";
        }
        else if(m_tokenCallback && m_bAuthenticateWSViaQuery)
        {   //we are using bearer token and passing it to the websocket via the query string
            DoWebsocketAuthentication(pConnection, itSub->second, Json::Value(Json::nullValue));
        }

        bAuthenticated = itSub->second.bAuthenticated;
        peerAddress = itSub->second.peer;
    }

    if(bAuthenticated)
    {
        std::function<std::string(const endpoint&, const ipAddress&)> fnOpen;
        {
            std::scoped_lock lgWs(m_mutexWebsocketEndpoints);
            if(auto itEndpoint = m_mWebsocketOpenEndpoints.find(uri); itEndpoint != m_mWebsocketOpenEndpoints.end())
            {
                fnOpen = itEndpoint->second;
            }
        }

        if(fnOpen)
        {
            auto sSend = fnOpen(uri, peerAddress);
            if(sSend.empty() == false)
            {
                mg_ws_send(pConnection, sSend.c_str(), sSend.length(), WEBSOCKET_OP_TEXT);
            }
        }
        pml::log::info("pml::restgoose") << "Websocket subscriber: " << peerAddress << " connected to endpoint: " << uri;
    }
}

const ipAddress& MongooseServer::GetCurrentPeer(bool bIncludePort) const
{
    return bIncludePort ? m_lastPeerAndPort : m_lastPeer;

}

void MongooseServer::EventHttpApi(mg_connection *pConnection, mg_http_message* pMessage, const methodpoint& thePoint)
{
    auto [bAuth, user] = CheckAuthorization(pMessage);
    if(bAuth == false)
    {
        SendAuthenticationRequest(pConnection, thePoint, true);
    }
    else
    {
        char buffer[256];
        mg_snprintf(buffer, sizeof(buffer), "%M", mg_print_ip, &pConnection->rem);
        std::stringstream ssPeer;
        ssPeer << buffer;
        m_lastPeer = ipAddress(ssPeer.str());
        ssPeer << ":" << pConnection->rem.port;

        m_lastPeerAndPort = ipAddress(ssPeer.str());

        if(FindAndTriggerEndpointCallback(pConnection, thePoint, pMessage, user))
        {
            return;
        }

        if(FindAndTriggerEndpointExCallback(pConnection, thePoint, pMessage, user))
        {
            return;
        }
        
        
        if(m_callbackNotFound)
        {
            DoReply(pConnection, m_callbackNotFound(thePoint.first, extract_query(pMessage), {}, thePoint.second, user));
        }
        else
        {
            SendError(pConnection, "Not Found", 404);
        }
    }
}

bool MongooseServer::FindAndTriggerEndpointCallback(mg_connection* pConnection,const methodpoint& thePoint, mg_http_message* pMessage, const userName& user)
{
    //find the callback function assigned to the method and endpoint
    endpointCallback callback{nullptr, false};
    {
        std::scoped_lock lgEndpoints(m_mutexEndpoints);
        if(auto itCallback = m_mEndpoints.find(thePoint); itCallback != m_mEndpoints.end())
        {
            callback = itCallback->second;
        }
    }

    if(callback.first)
    {
        if(callback.second == false)
        {
            auto data = create_part_data(pMessage->body, get_header(pMessage, headerName("Content-Type")));
            TemporaryPartFiles temporaryFiles(data);
            DoReply(pConnection, callback.first(extract_query(pMessage), data, thePoint.second, user));
        }
        else
        {
            auto data = create_part_data(pMessage->body, get_header(pMessage, headerName("Content-Type")));
            DoReplyThreaded(pConnection, extract_query(pMessage), data, thePoint, user);
        }
    }

    return callback.first != nullptr;
}

bool MongooseServer::FindAndTriggerEndpointExCallback(mg_connection* pConnection,const methodpoint& thePoint, mg_http_message* pMessage, const userName& user)
{
    endpointExCallback callback{nullptr, false};
    std::vector<std::string> pathSegments;
    {
        std::scoped_lock lgEndpoints(m_mutexEndpoints);

        if(auto endpointEx = FindEndpointEx(thePoint.second); endpointEx.has_value())
        {
            if(auto itCallback = endpointEx->mCallbacks.find(thePoint.first); itCallback != endpointEx->mCallbacks.end())
            {
                callback = itCallback->second;
                pathSegments = endpointEx->vMatchedWildSegments;
            }
        }
    }

    if(callback.first)
    {
        if(callback.second == false)
        {
            auto data = create_part_data(pMessage->body, get_header(pMessage, headerName("Content-Type")));
            TemporaryPartFiles temporaryFiles(data);
            DoReply(pConnection, callback.first(extract_query(pMessage), data, pathSegments, user));
        }
        else
        {
            auto data = create_part_data(pMessage->body, get_header(pMessage, headerName("Content-Type")));
            DoReplyExThreaded(pConnection, extract_query(pMessage), data, thePoint, user);
        }
    }

    return callback.first != nullptr;
}


void MongooseServer::DoReplyThreaded(mg_connection* pConnection,const query& theQuery, const std::vector<partData>& theData, const methodpoint& thePoint, const userName& theUser)
{
    auto ticket = m_asyncGuard.Acquire();
    if(!ticket)
    {
        SendError(pConnection, "Server is shutting down", 503);
        return;
    }

    const auto connectionId = pConnection->id;
    auto temporaryFiles = std::make_shared<TemporaryPartFiles>(theData);
    {
        std::scoped_lock lgQueue(m_mutexConnectionQueue);
        if(m_bManagerStopped)
        {
            SendError(pConnection, "Server is shutting down", 503);
            return;
        }
        m_mConnectionQueue.try_emplace(connectionId);
    }

    const bool submitted = ThreadPool::Get().Submit([this, connectionId, ticket, temporaryFiles, theQuery, theData, thePoint, theUser]()
    {
        std::function<response(const query&, const std::vector<partData>&, const endpoint&, const userName&)> fnCallback;
        {
            std::scoped_lock lgEndpoints(m_mutexEndpoints);
            if(auto itCallback = m_mEndpoints.find(thePoint); itCallback != m_mEndpoints.end())
            {
                fnCallback = itCallback->second.first;
            }
            else
            {
                return;
            }
        }

        auto theResponse = fnCallback(theQuery, theData, thePoint.second, theUser);

        {
            std::scoped_lock lgQueue(m_mutexConnectionQueue);
            auto itQueue = m_mConnectionQueue.find(connectionId);
            if(!m_bManagerStopped && itQueue != m_mConnectionQueue.end())
            {
                itQueue->second.push(theResponse);
                mg_wakeup(&m_mgr, connectionId, nullptr, 0 /* No data */);
            }
        }
    });
    if(!submitted)
    {
        {
            std::scoped_lock lock(m_mutexConnectionQueue);
            m_mConnectionQueue.erase(connectionId);
        }
        SendError(pConnection, "Server is shutting down", 503);
    }
}

void MongooseServer::DoReplyExThreaded(mg_connection* pConnection, const query& theQuery, const std::vector<partData>& theData, const methodpoint& thePoint, const userName& theUser)
{
    auto ticket = m_asyncGuard.Acquire();
    if(!ticket)
    {
        SendError(pConnection, "Server is shutting down", 503);
        return;
    }

    const auto connectionId = pConnection->id;
    auto temporaryFiles = std::make_shared<TemporaryPartFiles>(theData);
    {
        std::scoped_lock lgQueue(m_mutexConnectionQueue);
        if(m_bManagerStopped)
        {
            SendError(pConnection, "Server is shutting down", 503);
            return;
        }
        m_mConnectionQueue.try_emplace(connectionId);
    }

    const bool submitted = ThreadPool::Get().Submit([this, connectionId, ticket, temporaryFiles, theQuery, theData, thePoint, theUser]()
    {
        std::function<response(const query&, const std::vector<partData>&, const std::vector<std::string>&, const userName&)> fnCallback;
        std::vector<std::string> vMatchedWildSegments;
        {
            std::scoped_lock lgEndpoints(m_mutexEndpoints);
            if(auto ex = FindEndpointEx(thePoint.second); ex.has_value())
            {
                if(auto itFn = ex->mCallbacks.find(thePoint.first); itFn != ex->mCallbacks.end())
                {
                    fnCallback = itFn->second.first;
                    vMatchedWildSegments = ex->vMatchedWildSegments;
                }
            }
        }
        if(!fnCallback)
        {
            return;
        }

        auto theResponse = fnCallback(theQuery, theData, vMatchedWildSegments, theUser);

        {
            std::scoped_lock lgQueue(m_mutexConnectionQueue);
            auto itQueue = m_mConnectionQueue.find(connectionId);
            if(!m_bManagerStopped && itQueue != m_mConnectionQueue.end())
            {
                itQueue->second.push(theResponse);
                mg_wakeup(&m_mgr, connectionId, nullptr, 0 /* No data */);
            }
        }
    });
    if(!submitted)
    {
        {
            std::scoped_lock lock(m_mutexConnectionQueue);
            m_mConnectionQueue.erase(connectionId);
        }
        SendError(pConnection, "Server is shutting down", 503);
    }
}

void MongooseServer::EventHttpApiMultipart(mg_connection *pConnection, mg_http_message* pMessage, const methodpoint& thePoint)
{
    auto [bAuth, user]= CheckAuthorization(pMessage);
    if(bAuth == false)
    {
        SendAuthenticationRequest(pConnection, thePoint, true);
    }
    else
    {
        endpointCallback callback;
        bool bHasCallback = false;
        {
            std::scoped_lock lgEndpoints(m_mutexEndpoints);
            if(auto itCallback = m_mEndpoints.find(thePoint); itCallback != m_mEndpoints.end())
            {
                callback = itCallback->second;
                bHasCallback = true;
            }
        }

        if(bHasCallback)
        {
            std::vector<partData> vData;
            struct mg_http_part part;
            size_t nOffset=0;
            while((nOffset = mg_http_next_multipart(pMessage->body, nOffset, &part)) > 0)
            {
                vData.push_back(create_part_data(part, get_header(pMessage, headerName("Content-Type"))));
            }
            
            if(callback.second == false)
            {
                TemporaryPartFiles temporaryFiles(vData);
                DoReply(pConnection, callback.first(extract_query(pMessage), vData, thePoint.second, user));
            }
            else
            {
                DoReplyThreaded(pConnection, extract_query(pMessage), vData, thePoint, user);
            }
        }
        else if(m_callbackNotFound)
        {
            DoReply(pConnection, m_callbackNotFound(thePoint.first, extract_query(pMessage), {}, thePoint.second, user));
        }
        else
        {
            SendError(pConnection, "Not Found", 404);
        }
    }
}


void MongooseServer::HandleEvent(mg_connection *pConnection, int nEvent, void* pData)
{
    switch (nEvent)
    {
        case MG_EV_ERROR:
            {
                pml::log::error("pml::restgoose") << reinterpret_cast<char*>(pData);
            }
            break;
        case MG_EV_OPEN:
            pml::log::trace("pml::restgoose") << "HandleOpen";
            HandleOpen(pConnection);
            break;
        case MG_EV_ACCEPT:
            pml::log::trace("pml::restgoose") << "HandleAccept";
            HandleAccept(pConnection);
            break;
        case MG_EV_WS_OPEN:
            pml::log::trace("pml::restgoose") << "HandleWebsocketOpen";
            EventWebsocketOpen(pConnection, nEvent, pData);
            break;
        case MG_EV_WS_CTL:
            pml::log::trace("pml::restgoose") << "HandleWebsocketCtl";
            EventWebsocketCtl(pConnection, nEvent, pData);
            break;
        case MG_EV_WS_MSG:
            pml::log::trace("pml::restgoose") << "HandleWebsocketMsg";
            EventWebsocketMessage(pConnection, nEvent, pData);
            break;
        case MG_EV_HTTP_MSG:
            pml::log::trace("pml::restgoose") << "HandleHTTPMsg";
            pml::log::trace("pml::restgoose") << "HTTP_MSG: " << pConnection;
            EventHttp(pConnection, nEvent, pData);
            break;
        case MG_EV_WRITE:
            EventWrite(pConnection);
            break;
        case MG_EV_CLOSE:
            pml::log::trace("pml::restgoose") << "HandleClose";
            if (is_websocket(pConnection))
            {
                pConnection->fn_data = nullptr;
                CloseWebsocket(pConnection);
            }
            else
            {
                m_mFileDownloads.erase(pConnection);
                std::scoped_lock lgQueue(m_mutexConnectionQueue);
                m_mConnectionQueue.erase(pConnection->id);
            }
            break;
        case MG_EV_WAKEUP:    //this gets called each loop
                HandleThreadedMessage(pConnection);
            break;
        default:
            break;
    }
}
void MongooseServer::HandleThreadedMessage(mg_connection* pConnection)
{
    std::scoped_lock lgQueue(m_mutexConnectionQueue);
    auto itQueue = m_mConnectionQueue.find(pConnection->id);
    if(itQueue != m_mConnectionQueue.end())
    {
        response theResponse;
        if(itQueue->second.try_pop(theResponse))
        {
            DoReply(pConnection, theResponse);
        }
    }
}
void MongooseServer::HandleOpen(mg_connection* pConnection)
{
    if(pConnection)
    {
        if(m_sAcl.empty() == false && mg_check_ip_acl(mg_str(m_sAcl.c_str()), &pConnection->rem) != 1)
        {
            pml::log::debug("pml::restgoose") << "HandleOpen: Not allowed due to ACL";
            pConnection->is_closing = 1;
        }
        else if(get_number_of_connections(m_mgr) > m_nMaxConnections)
        {
            pml::log::debug("pml::restgoose") << "HandleOpen: REACHED MAXIMUM";
            pConnection->is_closing = 1;
        }
    }
}

void MongooseServer::HandleAccept(mg_connection* pConnection) const
{
    if(mg_url_is_ssl(m_sServerName.c_str()))
    {
        pml::log::trace("pml::restgoose") << "Accept connection: Turn on TLS";
        struct mg_tls_opts tls_opts;
        if(m_sCa.empty())
        {
            tls_opts.ca.buf = nullptr;
            tls_opts.ca.len = 0;

        }
        else
        {
            pml::log::trace("pml::restgoose") << "TLS We have a CA";
            tls_opts.ca = mg_str(m_sCa.c_str());
        }
        pml::log::trace("pml::restgoose") << "TLS Hostname: " << m_sHostname;

        tls_opts.name = mg_str(m_sHostname.c_str());
        
        tls_opts.skip_verification = 0;
        tls_opts.cert = mg_str(m_sCert.c_str());
        tls_opts.key = mg_str(m_sKey.c_str());

        
        mg_tls_init(pConnection, &tls_opts);
        if(pConnection->is_closing == 1)
        {
            pml::log::error("pml::restgoose") << "Could not implement TLS";
        }
    }
}


MongooseServer::MongooseServer()
{
  
    mg_log_set(2);  //info and worse
    //mg_log_set_fn(mgpml_log, nullptr);
}

MongooseServer::~MongooseServer()
{
    Stop();
    if(m_bManagerInitialized)
    {
        mg_mgr_free(&m_mgr);
        m_bManagerInitialized = false;
    }
}

bool MongooseServer::LoadTls(const std::optional<std::filesystem::path>& ca, const std::optional<std::filesystem::path>& cert, const std::optional<std::filesystem::path>& key)
{
    if(cert.has_value() || key.has_value())
    {
        if(cert.has_value() == false)
        {
            pml::log::critical("pml::restgoose") << "Certificate is required when key is provided";
            return false;
        }
        if(key.has_value() == false)
        {
            pml::log::critical("pml::restgoose") << "Key is required when certificate is provided";
            return false;
        }

        auto contents = load_tls(cert.value());
        if(!contents.has_value())
        {
            pml::log::critical("pml::restgoose") << "Could not load certificate";
            return false;
        }
        m_sCert = contents.value();
        

        contents = load_tls(key.value());
        if(!contents.has_value())
        {
            pml::log::critical("pml::restgoose") << "Could not load key";
            return false;
        }
        m_sKey = contents.value();
    }

    if(ca.has_value())
    {
        auto contents = load_tls(ca.value());
        if(!contents.has_value())
        {
            pml::log::critical("pml::restgoose") << "Could not load CA";
            return false;
        }
        m_sCa = contents.value();
    }
    return true;
}

bool MongooseServer::Init(const std::optional<std::filesystem::path>& ca, const std::optional<std::filesystem::path>& cert, const std::optional<std::filesystem::path>& key, const ipAddress& addr, unsigned short nPort, const endpoint& apiRoot, bool bEnableWebsocket, bool bSendPings)
{
    if(!LoadTls(ca, cert, key))
    {
        return false;
    }
    
    if(m_sCert.empty() == false)
    {
       m_mHeaders.try_emplace(headerName("Strict-Transport-Security"), headerValue("max-age=31536010; includeSubDomains"));
    }

    m_ApiRoot = apiRoot;

    char hostname[255];
    gethostname(hostname, 255);
    
    m_sHostname = hostname;

    std::stringstream ssRewrite;
    ssRewrite << "%80=https://" << m_sHostname;


    m_bWebsocket = bEnableWebsocket;
    m_bSendPings = bSendPings;

    pml::log::trace("pml::restgoose") << "Websockets=" << m_bWebsocket;

    s_ServerOpts.root_dir = ".";

    mg_mgr_init(&m_mgr);
    m_bManagerInitialized = true;
    
    mg_wakeup_init(&m_mgr); //init multithreaded wakeup

    SetInterface(addr, nPort);

    return true;
}

void MongooseServer::SetInterface(const ipAddress& addr, unsigned short nPort)
{
    m_nPort = nPort;

    m_sServerName = (m_sCert.empty() ? "http://" : "https://");
    
    m_sProtocol = m_sServerName;

    m_sServerName += addr.Get();
    m_sServerName += (nPort == 0 ? "" : ":"+std::to_string(nPort));
}

unsigned long MongooseServer::GetPort() const
{
    if(m_nPort == 0)
    {
        if(m_sProtocol == "http://")
        {
            return 80;
        }
        else if(m_sProtocol == "https://")
        {
            return 443;
        }
    }
    return m_nPort;
}

void MongooseServer::Run(bool bThread, const std::chrono::milliseconds& timeout)
{
    m_bLoop = true;
    m_PollTimeout = timeout;

    if(bThread)
    {
        m_pThread = std::make_unique<std::thread>(&MongooseServer::Loop, this);
    }
    else
    {
        Loop();
    }

}

void MongooseServer::Loop()
{
    m_pConnection = mg_http_listen(&m_mgr, m_sServerName.c_str(), ev_handler, nullptr);

    if(m_pConnection)
    {
        m_pConnection->fn_data = reinterpret_cast<void*>(this);

        pml::log::debug("pml::restgoose") << "Started: " << m_sServerName;

        auto now = std::chrono::high_resolution_clock::now();
        while (m_bLoop)
        {
            mg_mgr_poll(&m_mgr, static_cast<int>(m_PollTimeout.count()));

            auto diff = (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now().time_since_epoch()-now.time_since_epoch()));
           
            if(m_loopCallback)
            {   //call the loopback functoin saying how long it is since we last called the loopback function
                m_loopCallback(diff);
            }

            if(m_bCloseWebsockets)
            {
                DoCloseWebsockets();
            }
            else if(m_bWebsocket)
            {
                if(m_bSendPings)
                {
                    SendAndCheckPings(diff);
                }
                now = std::chrono::high_resolution_clock::now();
                SendWSQueue();
            }
        }
    }
    else
    {
        pml::log::error("pml::restgoose") << "Could not start webserver";
    }

    {
        std::scoped_lock lock(m_mutexConnectionQueue);
        m_bManagerStopped = true;
    }
    if(m_bManagerInitialized)
    {
        mg_mgr_free(&m_mgr);
        m_bManagerInitialized = false;
    }

}

void MongooseServer::Stop()
{
    m_asyncGuard.BeginShutdown();
    m_bLoop = false;
    if(m_pThread)
    {
        m_pThread->join();
        m_pThread = nullptr;
    }
}

bool MongooseServer::AddWebsocketEndpoint(const endpoint& theEndpoint, const std::function<bool(const endpoint&, const query&, const userName&, const ipAddress& )>& funcAuthentication, const std::function<std::string(const endpoint&, const ipAddress&)>& funcOpen, const std::function<bool(const endpoint&, const Json::Value&)>& funcMessage, const std::function<void(const endpoint&, const ipAddress&)>& funcClose)
{
    pml::log::Stream lg(pml::log::Level::kInfo, kLogPrefix);
    lg << "AddWebsocketEndpoint <" << theEndpoint.Get() << "> ";

    if(!m_bWebsocket)
    {
        lg.SetLevel(pml::log::Level::kWarning);
        lg << "failed as websockets not enabled";
        return false;
    }

    if(!funcAuthentication && !funcOpen && !funcMessage && !funcClose)
    {
        lg.SetLevel(pml::log::Level::kWarning);
        lg << "failed as no valid websocket callbacks provided";
        return false;
    }

    std::scoped_lock lgWs(m_mutexWebsocketEndpoints);
    if(funcAuthentication && m_mWebsocketAuthenticationEndpoints.try_emplace(theEndpoint, funcAuthentication).second == false)
    {
        return false;
    }
    if(funcOpen && m_mWebsocketOpenEndpoints.try_emplace(theEndpoint, funcOpen).second == false)
    {
        return false;
    }
    if(funcMessage && m_mWebsocketMessageEndpoints.try_emplace(theEndpoint, funcMessage).second == false)
    {
        return false;
    }
    if(funcClose && m_mWebsocketCloseEndpoints.try_emplace(theEndpoint, funcClose).second == false)
    {        
        return false;
    }
    return true;
}

void MongooseServer::RemoveWebsocketEndpoint(const endpoint& theEndpoint)
{
    std::scoped_lock lgWs(m_mutexWebsocketEndpoints);
    m_mWebsocketAuthenticationEndpoints.erase(theEndpoint);
    m_mWebsocketOpenEndpoints.erase(theEndpoint);
    m_mWebsocketMessageEndpoints.erase(theEndpoint);
    m_mWebsocketCloseEndpoints.erase(theEndpoint);
}

bool MongooseServer::AddEndpoint(const methodpoint& theMethodPoint, const std::function<response(const query&, const std::vector<partData>&, const endpoint&, const userName& )>& func, bool bUseThread)
{
    pml::log::Stream lg(pml::log::Level::kInfo, kLogPrefix);
    lg << "AddEndpoint <" << theMethodPoint.first.Get() << ", " << theMethodPoint.second.Get() << "> ";
    
    std::scoped_lock lgEndpoints(m_mutexEndpoints);
    if(m_mEndpoints.find(theMethodPoint) != m_mEndpoints.end())
    {
        lg(pml::log::Level::kTrace) << "failed as methodpoint already exists";
        return false;
    }

    m_mEndpoints.try_emplace(theMethodPoint, func, bUseThread);
    
    m_mmOptions.insert(std::make_pair(theMethodPoint.second, theMethodPoint.first));
    lg.SetLevel(pml::log::Level::kDebug);
    lg << "success";
    return true;
}

bool MongooseServer::AddEndpointEx(const methodpoint& theMethodPoint, const std::function<response(const query&, const std::vector<partData>&, const std::vector<std::string>&, const userName&)>& func, bool bUseThread)
{
    pml::log::Stream lg(pml::log::Level::kDebug, kLogPrefix);
    lg << "AddEndpoint <" << theMethodPoint.first.Get() << ", " << theMethodPoint.second.Get() << "> ";

    if(auto nPos = theMethodPoint.second.Get().find("**"); nPos != std::string::npos && nPos != theMethodPoint.second.Get().size() - 2)
    {
        lg(pml::log::Level::kWarning) << " failed as endpoint contains '**' not at the end";
        return false;
    }

    std::scoped_lock lgEndpoints(m_mutexEndpoints);

    auto itEndpoint = m_mEndpointExs.find(theMethodPoint.second);
    if(itEndpoint == m_mEndpointExs.end())
    {   //no endpoint yet so add
        EndpointEx ex;
        ex.vPathSegments = split_string(theMethodPoint.second.Get(), '/');
        endpointExCallback callback{func, bUseThread};

        if(ex.vPathSegments.empty())
        {
            lg(pml::log::Level::kWarning) << " failed as endpoint path is empty";
            return false;
        }
        else
        {
            ex.mCallbacks.try_emplace(theMethodPoint.first, callback);
            m_mEndpointExs.try_emplace(theMethodPoint.second, std::move(ex));
        }
    }
    else if(itEndpoint->second.mCallbacks.find(theMethodPoint.first) == itEndpoint->second.mCallbacks.end())
    {   //endpoint already exists but method not yet added
        endpointExCallback callback{func, bUseThread};
        itEndpoint->second.mCallbacks.try_emplace(theMethodPoint.first, callback);
    }
    else
    {   //endpoint and method both already exist, do nothing
        lg(pml::log::Level::kWarning) << " failed as method already exists";
        return false;
    }   

    m_mmOptions.insert(std::make_pair(theMethodPoint.second, theMethodPoint.first));
    
    return true;
}

bool MongooseServer::DeleteEndpointEx(const methodpoint& theMethodPoint)
{
    std::scoped_lock lgEndpoints(m_mutexEndpoints);
    auto itEndpoint = m_mEndpointExs.find(theMethodPoint.second);
    if(itEndpoint != m_mEndpointExs.end())
    {
        auto itMethod = itEndpoint->second.mCallbacks.find(theMethodPoint.first);
        if(itMethod != itEndpoint->second.mCallbacks.end())
        {
            itEndpoint->second.mCallbacks.erase(itMethod);
            if(itEndpoint->second.mCallbacks.empty())
            {
                m_mEndpointExs.erase(itEndpoint);
            }
            DeleteOption(theMethodPoint);
            
            return true;
        }
    }
    return false;
}


bool MongooseServer::DeleteEndpoint(const methodpoint& theMethodPoint)
{
    std::scoped_lock lgEndpoints(m_mutexEndpoints);
    DeleteOption(theMethodPoint);
    return (m_mEndpoints.erase(theMethodPoint) != 0);
}

void MongooseServer::DeleteOption(const methodpoint& theMethodPoint)
{
    for(auto it = m_mmOptions.lower_bound(theMethodPoint.second); it != m_mmOptions.upper_bound(theMethodPoint.second); )
    {
        if(it->second == theMethodPoint.first)
        {
            it = m_mmOptions.erase(it);
        }
        else
        {
            ++it;
        }
    }
}


void MongooseServer::SendError(mg_connection* pConnection, const std::string& sError, int nCode)
{
    DoReply(pConnection, response(static_cast<unsigned short>(nCode), sError));
}

void MongooseServer::DoReply(mg_connection* pConnection,const response& theResponse)
{
    if(theResponse.bFile == false)
    {
        DoReplyText(pConnection, theResponse);
    }
    else
    {
        DoReplyFile(pConnection, theResponse);
    }
}


std::string MongooseServer::CreateHeaders(const response& theResponse, size_t nLength) const
{
    std::stringstream ssHeaders;
    ssHeaders << "HTTP/1.1 " << theResponse.nHttpCode << " \r\n";
    if(nLength > 0)
    {
        ssHeaders << "Content-Type: " << theResponse.contentType.Get() << "\r\n";
    }
    ssHeaders << "Content-Length: " << nLength << "\r\n";

    for(const auto& [name, value]  : theResponse.mHeaders)
    {
        ssHeaders << name << ":" << value << "\r\n";
    }
    if(theResponse.mHeaders.empty())
    {
        for(const auto& [name, value] : m_mHeaders)
        {
            ssHeaders << name << ":" << value << "\r\n";
        }
    }

    for(const auto& [name, value] : theResponse.mExtraHeaders)
    {
        ssHeaders << name << ":" << value << "\r\n";
    }

    ssHeaders << "\r\n";
    return ssHeaders.str();
}

void MongooseServer::DoReplyText(mg_connection* pConnection, const response& theResponse) const
{
    std::string sReply;
    if(theResponse.contentType.Get() == "application/json")
    {
        sReply = convert_from_json(theResponse.jsonData);
    }
    else
    {
        sReply = theResponse.data.Get();
    }

    std::string sHeaders = CreateHeaders(theResponse, sReply.length());

    mg_send(pConnection, sHeaders.c_str(), sHeaders.length());
    mg_send(pConnection, sReply.c_str(), sReply.length());
    pConnection->is_draining = 1;
}

void MongooseServer::DoReplyFile(mg_connection* pConnection, const response& theResponse)
{
    auto itIfs = m_mFileDownloads.insert(std::make_pair(pConnection, std::make_unique<std::ifstream>())).first;
    itIfs->second->open(theResponse.data.Get(), std::ifstream::ate | std::ifstream::binary);
    if(itIfs->second->is_open())
    {
        itIfs->second->seekg(0, itIfs->second->end);
        auto nLength = itIfs->second->tellg();
        itIfs->second->seekg(0, itIfs->second->beg);

        std::string sHeaders = CreateHeaders(theResponse, nLength);

        mg_send(pConnection, sHeaders.c_str(), sHeaders.length());
        EventWrite(pConnection);
        pConnection->is_draining = 1;

    }
    else
    {
        //send a 404 response
        mg_send(pConnection, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n", 39);
        m_mFileDownloads.erase(pConnection);
    }
}

void MongooseServer::EventWrite(mg_connection* pConnection)
{
    auto itFile = m_mFileDownloads.find(pConnection);
    if(itFile != m_mFileDownloads.end())
    {
        char buffer[65535];
        itFile->second->read(buffer, 65535);
        mg_send(pConnection, reinterpret_cast<void*>(buffer), itFile->second->gcount());
        if(itFile->second->gcount() < 65535)
        {
            m_mFileDownloads.erase(pConnection);
        }
    }
}

void MongooseServer::SendOptions(mg_connection* pConnection)
{
    std::stringstream ssHeaders;
    ssHeaders << "HTTP/1.1 404\r\n"
            << "X-Frame-Options: sameorigin\r\nCache-Control: no-cache\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\nServer: unknown\r\n"
            << "Access-Control-Allow-Origin: *\r\n"
            << "Access-Control-Allow-Methods: OPTIONS";

    if(m_sCert.empty() == false)
    {
        ssHeaders << "\r\nStrict-Transport-Security: max-age=31536000; includeSubDomains";
    }

    ssHeaders << "\r\nContent-Length: 0 \r\n"
            << "Access-Control-Allow-Headers: Content-Type, Accept, Authorization\r\n"
            << "Access-Control-Max-Age: 3600\r\n\r\n";

    mg_send(pConnection, ssHeaders.str().c_str(), ssHeaders.str().length());
    pConnection->is_draining = 1;
}

void MongooseServer::SendOptions(mg_connection* pConnection, const endpoint& theEndpoint)
{
    std::scoped_lock lgEndpoints(m_mutexEndpoints);
    if(auto itOption = m_mmOptions.lower_bound(theEndpoint); itOption != m_mmOptions.upper_bound(theEndpoint))
    {
        SendOptions(pConnection, itOption);
    }
    else if(auto endpointEx = FindEndpointEx(theEndpoint); endpointEx.has_value())
    {
        SendOptions(pConnection, endpointEx.value());
    }
    else
    {
        SendOptions(pConnection);
    }
}

void MongooseServer::SendOptions(mg_connection* pConnection, std::multimap<endpoint, httpMethod, end_less>::iterator itOption)
{
    const auto &theEndpoint = itOption->first;

    std::stringstream ssHeaders;
    ssHeaders << "HTTP/1.1 200\r\n"
                << "X-Frame-Options: sameorigin\r\nCache-Control: no-cache\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\nServer: unknown\r\n"
                  << "Access-Control-Allow-Origin: *\r\n"
                  << "Access-Control-Allow-Methods: OPTIONS";
    for(; itOption != m_mmOptions.upper_bound(theEndpoint); ++itOption)
    {
        ssHeaders << ", " << itOption->second.Get();
    }
    if(m_sCert.empty() == false)
    {
        ssHeaders << "\r\nStrict-Transport-Security: max-age=31536000; includeSubDomains";
    }

    ssHeaders << "\r\nContent-Length: 0 \r\n"
                << "Access-Control-Allow-Headers: Content-Type, Accept, Authorization\r\n"
                << "Access-Control-Max-Age: 3600\r\n\r\n";

    mg_send(pConnection, ssHeaders.str().c_str(), ssHeaders.str().length());
    pConnection->is_draining = 1;
}

void MongooseServer::SendOptions(mg_connection* pConnection, const EndpointEx& ex)
{
    std::stringstream ssHeaders;
    ssHeaders << "HTTP/1.1 200\r\n"
                << "X-Frame-Options: sameorigin\r\nCache-Control: no-cache\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\nServer: unknown\r\n"
                  << "Access-Control-Allow-Origin: *\r\n"
                  << "Access-Control-Allow-Methods: OPTIONS";
    for(const auto& [method, callback] : ex.mCallbacks)
    {
        ssHeaders << ", " << method.Get();
    }
    if(m_sCert.empty() == false)
    {
        ssHeaders << "\r\nStrict-Transport-Security: max-age=31536000; includeSubDomains";
    }

    ssHeaders << "\r\nContent-Length: 0 \r\n"
                << "Access-Control-Allow-Headers: Content-Type, Accept, Authorization\r\n"
                << "Access-Control-Max-Age: 3600\r\n\r\n";

    mg_send(pConnection, ssHeaders.str().c_str(), ssHeaders.str().length());
    pConnection->is_draining = 1;
}


void MongooseServer::SendAuthenticationRequest(mg_connection* pConnection, const methodpoint& thePoint, bool bApi)
{
     if(m_tokenCallback == nullptr)
    {
        std::stringstream ssHeaders;
        ssHeaders << "HTTP/1.1 401\r\n"
                << "WWW-Authenticate: Basic realm=\"User Visible Realm\"\r\n";

        if(m_sCert.empty() == false)
        {
            ssHeaders << "Strict-Transport-Security: max-age=31536000; includeSubDomains\r\n";
        }
	    ssHeaders << "\r\n";

        mg_send(pConnection, ssHeaders.str().c_str(), ssHeaders.str().length());
        pConnection->is_draining = 1;
    }
    else if(m_tokenCallbackHandleNotAuthorized)
    {   //let the application decide what to send back
        DoReply(pConnection, m_tokenCallbackHandleNotAuthorized(thePoint.second, bApi));
    }
    else
    {
        DoReply(pConnection, response(401, std::string("Not authenticated")));
    }
}



void MongooseServer::SendWSQueue()
{
    //std::scoped_lock lg(m_mutex);

    if(m_pConnection)
    {
        wsMessage message;

        while(true)
        {
            #ifdef USE_CONCURRENT_QUEUE
            if(m_qWsMessages.try_dequeue(message) == false)
            {
                break;
            }
            #else

            {
                std::scoped_lock lg(m_mutexWsMessages);
                if(m_qWsMessages.empty())
                {
                    break;
                }
                message = m_qWsMessages.front();
                m_qWsMessages.pop();
            }
            #endif
        
            auto sMessage = convert_from_json(message.second);

            std::vector<mg_connection*> vConnections;
            {
                std::scoped_lock lgSubscribers(m_mutexSubscribers);
                for (auto pConnection = m_pConnection->mgr->conns; pConnection != nullptr; pConnection = pConnection->next)
                {
                    if(is_websocket(pConnection))
                    {
                        auto itSubscriber = m_mSubscribers.find(pConnection);
                        if(itSubscriber != m_mSubscribers.end())
                        {
                            if(itSubscriber->second.bAuthenticated) //authenticated
                            {
                                for(const auto& anEndpoint : message.first)
                                {
                                    if(WebsocketSubscribedToEndpoint(itSubscriber->second, anEndpoint))
                                    {
                                        vConnections.push_back(pConnection);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            for(auto* pConnection : vConnections)
            {
                mg_ws_send(pConnection, sMessage.c_str(), sMessage.length(), WEBSOCKET_OP_TEXT);
            }
        }
    }
}

bool MongooseServer::WebsocketSubscribedToEndpoint(const subscriber& sub, const endpoint& anEndpoint) const
{
    
    auto vEndpoint = split_string(anEndpoint.Get() , '/');
    for(auto endp : sub.setEndpoints)
    {
        pml::log::trace("pml::restgoose") << "WebsocketSubscribedToEndpoint: " << endp;
        auto vSub = split_string(endp.Get(), '/');
        if(vSub.size() <= vEndpoint.size() && vSub == std::vector<std::string>(vEndpoint.begin(), vEndpoint.begin()+vSub.size()))
        {
            return true;
        }
    }
    return false;
}


void MongooseServer::SendWebsocketMessage(const std::set<endpoint>& setEndpoints, const Json::Value& jsMessage)
{
    #ifdef USE_CONCURRENT_QUEUE
        m_qWsMessages.enqueue({setEndpoints, jsMessage});
    #else
    {
        std::scoped_lock lg(m_mutexWsMessages);
        m_qWsMessages.push({setEndpoints, jsMessage});
    }
    #endif
}

void MongooseServer::SetLoopCallback(const std::function<void(std::chrono::milliseconds)>& func)
{
    std::scoped_lock lg(m_mutex);
    m_loopCallback = func;
}


bool MongooseServer::AddBAUser(const userName& aUser, const password& aPassword)
{
    if(m_tokenCallback) return false;

    std::scoped_lock lg(m_mutex);

    if(auto [it, bIns] = m_mUsers.try_emplace(aUser, aPassword); bIns == false)
    {
        pml::log::trace("pml::restgoose") << "Updating password for user: " << aUser.Get();
        it->second = aPassword;
    }
    return true;
}

bool MongooseServer::DeleteBAUser(const userName& aUser)
{
    if(m_tokenCallback) return false;

    std::scoped_lock lg(m_mutex);
    m_mUsers.erase(aUser);
    return true;
}

std::set<methodpoint> MongooseServer::GetEndpoints() const
{
    std::scoped_lock lgEndpoints(m_mutexEndpoints);
    std::set<methodpoint> setEndpoints;
    for(const auto& [thePoint, fn] : m_mEndpoints)
    {
        setEndpoints.insert(thePoint);
    }
    return setEndpoints;
}


bool MongooseServer::InApiTree(const endpoint& theEndpoint)
{
    return (theEndpoint.Get().length() >= m_ApiRoot.Get().length() && theEndpoint.Get().substr(0, m_ApiRoot.Get().length()) == m_ApiRoot.Get());
}


void MongooseServer::PrimeWait()
{
    std::scoped_lock lock(m_mutex);
    m_signal.nHttpCode = 0;
}

void MongooseServer::Wait()
{
    std::unique_lock lk(m_mutex);
    m_cvSync.wait(lk, [this](){return m_signal.nHttpCode != 0;});
    
}

const response& MongooseServer::GetSignalResponse() const
{
    return m_signal;
}

void MongooseServer::Signal(const response& resp)
{
    std::scoped_lock lock(m_mutex);
    m_signal = resp;
    m_cvSync.notify_one();
}


void MongooseServer::AddNotFoundCallback(const std::function<response(const httpMethod&, const query&, const std::vector<partData>&, const endpoint&, const userName&)>& func)
{
    m_callbackNotFound = func;
}

void MongooseServer::SetAuthorizationTypeBearer(const std::function<bool(const methodpoint&, const std::string&)>& callback, const std::function<response(const endpoint&, bool)>& callbackHandleNotAuthorized, bool bAuthenticateWebsocketsViaQuery)
{
    if(callback)
    {
        m_mUsers.clear();
        m_tokenCallback = callback;
        m_tokenCallbackHandleNotAuthorized = callbackHandleNotAuthorized;
        m_bAuthenticateWSViaQuery = bAuthenticateWebsocketsViaQuery;
    }
}

void MongooseServer::SetAuthorizationTypeBasic(const userName& aUser, const password& aPassword)
{
    m_tokenCallback = nullptr;
    AddBAUser(aUser, aPassword);
}

void MongooseServer::SetAuthorizationTypeNone()
{
    m_tokenCallback = nullptr;
    m_mUsers.clear();
}


void MongooseServer::SetMaxConnections(size_t nMax)
{
    m_nMaxConnections = nMax;
}

void MongooseServer::SendAndCheckPings(const std::chrono::milliseconds& elapsed)
{
    m_timeSinceLastPingSent += elapsed;
    if(m_timeSinceLastPingSent > std::chrono::milliseconds(1000))
    {
        m_timeSinceLastPingSent = std::chrono::milliseconds(0);
        if(m_pConnection)
        {
            std::vector<mg_connection*> vPing;
            std::vector<mg_connection*> vCloseConnections;

            {
                std::scoped_lock lgSubscribers(m_mutexSubscribers);
                for (mg_connection* pConnection = m_pConnection->mgr->conns; pConnection != nullptr; pConnection = pConnection->next)
                {
                    if(is_websocket(pConnection))
                    {
                        auto itSub = m_mSubscribers.find(pConnection);
                        if(itSub != m_mSubscribers.end())
                        {
                                //check PONG timeout
                            if(!itSub->second.bPonged)    //not replied within the last second
                            {
                                pml::log::warning("pml::restgoose") << "Websocket subscriber: " << itSub->second.peer << " has not responded to PING. Close";
                                pConnection->is_closing = true;
                                vCloseConnections.push_back(pConnection);
                            }
                            else
                            {
                                itSub->second.bPonged = false;
                                vPing.push_back(pConnection);
                            }
                        }
                    }
                }
            }

            for(auto* pConnection : vPing)
            {
                mg_ws_send(pConnection, "hi", 2, WEBSOCKET_OP_PING);
            }

            for(auto* pConnection : vCloseConnections)
            {
                CloseWebsocket(pConnection);
            }
        }
    }
}


void MongooseServer::SetUnprotectedEndpoints(const std::set<methodpoint>& setUnprotected)
{
    m_setUnprotected = setUnprotected;
}

bool MongooseServer::MethodPointUnprotected(const methodpoint& thePoint)
{
    if(m_setUnprotected.find(thePoint) != m_setUnprotected.end())
    {
        return true;
    }

    auto vEndpoint = split_string(thePoint.second.Get() , '/');

    for(const auto& [method, endp] : m_setUnprotected)
    {
        if(method == thePoint.first)
        {
            auto vSub = split_string(endp.Get(), '/');

            if(vSub.empty() == false && vSub.back() == "*" && vSub.size() <= vEndpoint.size())
            {
                bool bOk = true;
                for(size_t i = 0; i < vSub.size()-1; i++)
                {
                    if(vSub[i] != vEndpoint[i])
                    {
                        bOk = false;
                        break;
                    }
                }
                if(bOk)
                {
                    return true;
                }
            }
        }
    }
    return false;
}

void MongooseServer::AddHeaders(const std::map<headerName, headerValue>& mHeaders)
{
    for(const auto& [name, value] : mHeaders)
    {
        m_mHeaders[name] = value;
    }
}

void MongooseServer::RemoveHeaders(const std::set<headerName>& setHeaders)
{
    for(const auto& header : setHeaders)
    {
        m_mHeaders.erase(header);
    }
}

void MongooseServer::SetHeaders(const std::map<headerName, headerValue>& mHeaders)
{
    m_mHeaders = mHeaders;
}

void MongooseServer::SetStaticDirectory(std::string_view sDir)
{
    pml::log::info("pml::restgoose") << "MongooseServer::SetStaticDirectory " << sDir;
     m_sStaticRootDir = sDir;
}

void MongooseServer::OverallRedirect(redirectType type, const endpoint& theEndpoint)
{
 
    m_redirectType = type;
    m_redirectEndpoint = theEndpoint;
}


void MongooseServer::SendRedirect(mg_connection* pConnection, const endpoint& theEndpoint) const
{
    if(m_redirectType == redirectType::none)
    {
        return;
    }
    else if(m_redirectType == redirectType::permanent || m_redirectType == redirectType::temporary)
    {
        std::stringstream ssHeaders;
        ssHeaders << "HTTP/1.1 " << (m_redirectType == redirectType::permanent ? "301" : "307") << "\r\n"
                    << "Location: " << m_sProtocol << m_redirectEndpoint.Get() << theEndpoint.Get() << "\r\n"
                    << "\r\n";

        mg_send(pConnection, ssHeaders.str().c_str(), ssHeaders.str().length());
        pConnection->is_draining = 1;
    }
    else
    {
        std::stringstream ssHeaders;
        ssHeaders << "HTTP/1.1 503\r\n"
                    << "\r\n";
        mg_send(pConnection, ssHeaders.str().c_str(), ssHeaders.str().length());
        pConnection->is_draining = 1;
    }
}

void MongooseServer::CloseAllWebsockets()
{
    pml::log::info("pml::restgoose") << "CloseAllWebsockets called...";
    m_bCloseWebsockets = true;
}

void MongooseServer::DoCloseWebsockets()
{
    pml::log::info("pml::restgoose") << "Closing all websockets...";

    m_bCloseWebsockets = false;
    std::vector<mg_connection*> vConnections;
    {
        std::scoped_lock lgSubscribers(m_mutexSubscribers);
        for(auto& [pConnection, subscriber] : m_mSubscribers)
        {
            subscriber.bAuthenticated = false;
            subscriber.setEndpoints.clear();
            mg_ws_send(pConnection, nullptr, 0, WEBSOCKET_OP_CLOSE);
            pConnection->is_draining = 1;
            pConnection->is_closing = 1;
            vConnections.push_back(pConnection);
        }
    }

    for(auto* pConnection : vConnections)
    {
        CloseWebsocket(pConnection);
    }
}

std::optional<MongooseServer::EndpointEx> MongooseServer::FindEndpointEx(const endpoint& thePoint, std::optional<httpMethod> theMethod = std::nullopt) const
{
    auto vPathSegments = split_string(thePoint.Get(), '/');
    

    for(const auto& [endpoint, endpointEx] : m_mEndpointExs)
    {
        //start by checking if the endpointEx matches the requested HTTP method
        if(!theMethod.has_value() && endpointEx.mCallbacks.find(theMethod.value()) != endpointEx.mCallbacks.end())
        {
            //start by checking the length. Unless we have a ** the paths must be the same length
            bool bNoMatch = false;
            if(endpointEx.vPathSegments.back() != "**")
            {
                if(vPathSegments.size() != endpointEx.vPathSegments.size())
                {
                    bNoMatch = true;
                }
            }
            else if(vPathSegments.size() < endpointEx.vPathSegments.size())
            {
                bNoMatch = true;
            }


            if(!bNoMatch)
            {
                std::vector<std::string> vMatchedWildSegments;
                bool bMatch = true;
                for(size_t i = 0; i < endpointEx.vPathSegments.size(); ++i)
                {
                    if(endpointEx.vPathSegments[i] == "**")
                    {
                        bMatch = true;
                        while(i < vPathSegments.size()) 
                        {
                            vMatchedWildSegments.push_back(vPathSegments[i]);
                            ++i;
                        }
                        break;
                    }
                    else if(endpointEx.vPathSegments[i] == "*")
                    {
                        bMatch = true;
                        vMatchedWildSegments.push_back(vPathSegments[i]);
                    }
                    else
                    {
                        if(vPathSegments[i] != endpointEx.vPathSegments[i])
                        {
                            bMatch = false;
                            break;
                        }
                    }
                }
                if(bMatch)
                {
                    auto matchedEndpointEx = endpointEx;
                    matchedEndpointEx.vMatchedWildSegments = vMatchedWildSegments;
                    return matchedEndpointEx;
                }
            }
        }
    }
    
    return std::nullopt;
}

void MongooseServer::SetPlaceholders(const std::map<std::string, std::string, std::less<>>& mPlaceholders)
{
    m_mPlaceholders.clear();
    for(const auto& [sKey, sValue] : mPlaceholders)
    {
        m_mPlaceholders[sKey] = html_escape(sValue);
    }
}

void MongooseServer::RemovePlaceholders(const std::set<std::string>& setPlaceholders)
{
    for(const auto& sKey : setPlaceholders)
    {
        m_mPlaceholders.erase(sKey);
    }
}

void MongooseServer::ClearPlaceholders()
{
    m_mPlaceholders.clear();
}

void MongooseServer::SetPlaceholder(const std::string& sKey, const std::string& sValue)

{
    m_mPlaceholders[sKey] = html_escape(sValue); 
}

}   //namespace pml::restgoose