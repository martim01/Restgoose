#ifndef PML_RESTGOOSE_MONGOOSESERVER
#define PML_RESTGOOSE_MONGOOSESERVER

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <sstream>
#include <thread>
#include <vector>

extern "C" {
#include "mongoose.h"
}

#include "concurrentqueue.h"
#include "restgoose_asyncguard.h"
#include "namedtype.h"
#include "response.h"
#include "threadsafequeue.h"



extern RG_EXPORT bool operator<(const methodpoint& e1, const methodpoint& e2);

using wsMessage = std::pair<std::set<endpoint>, Json::Value>;
using authorised = std::pair<bool, userName>;


namespace pml::restgoose
{
    
    
    struct end_less
    {
        bool operator() (endpoint e1, endpoint e2) const;
    };


    using endpointCallback = std::pair<std::function<response(const query&, const std::vector<partData>&, const endpoint&, const userName&)>, bool>;

    using endpointExCallback = std::pair<std::function<response(const query&, const std::vector<partData>&, const std::vector<std::string>&, const userName&)>, bool>;
    using endpointExCallback = std::pair<std::function<response(const query&, const std::vector<partData>&, const std::vector<std::string>&, const userName&)>, bool>;

    class Server;
    class MongooseServer
    {
        public:
            friend class Server;

            bool Init(const std::optional<std::filesystem::path>& ca, const std::optional<std::filesystem::path>& cert, const std::optional<std::filesystem::path>& key, const ipAddress& addr,  unsigned short nPort, const endpoint& apiRoot, bool bEnableWebsocket, bool bSendPings);

            void SetInterface(const ipAddress& addr, unsigned short nPort);

            void SetAuthorizationTypeBearer(const std::function<bool(const methodpoint&, const std::string&)>& callback, const std::function<response(const endpoint&, bool)>&  callbackHandleNotAuthorized,bool bAuthenticateWebsocketsViaQuery);
            void SetAuthorizationTypeBasic(const userName& aUser, const password& aPassword);
            void SetAuthorizationTypeNone();
            void SetUnprotectedEndpoints(const std::set<methodpoint>& setUnprotected);

            bool AddBAUser(const userName& aUser, const password& aPassword);
            bool DeleteBAUser(const userName& aUser);


            void SetMaxConnections(size_t nMax);

            void SetAccessControlList(std::string_view sAcl) { m_sAcl = sAcl; }
            const std::string& GetAccessControlList() const { return m_sAcl;}

            /** @brief Creates the thread that runs the webserver loop
            *   @param bThread if true will run in a separate thread, if false will run in main thread
            *   @param nTimeoutms the time in milliseconds to wait for a mongoose event to happen
            **/
            void Run(bool bThread, const std::chrono::milliseconds& timeout);


            ///< @brief Stops the server
            void Stop();


            bool AddWebsocketEndpoint(const endpoint& theEndpoint, const std::function<bool(const endpoint&, const query&, const userName&, const ipAddress&)>& funcAuthentication, const std::function<std::string(const endpoint&, const ipAddress&)>& funcOpen,
                                        const std::function<bool(const endpoint&, const Json::Value&)>& funcMessage,
                                        const std::function<void(const endpoint&, const ipAddress&)>& funcClose);

            void RemoveWebsocketEndpoint(const endpoint& theEndpoint);

            /** Adds a callback handler for an methodpoint - this method will run in the same thread as the server thread
            *   @param theMethodPoint a pair definining the HTTP method and methodpoint address
            *   @param func std::function that defines the callback function
            *   @param bUseThread if false then the callback will be called in the server thread
            *   @return bool true on success
            **/
            bool AddEndpoint(const methodpoint& theMethodPoint, const std::function<response(const query&, const std::vector<partData>&, const endpoint&, const userName&)>& func, bool bUseThread=false);

            /** Adds a callback handler for an methodpoint where the endpoint can use the following wild cards: '*' for any sequence of characters in a path segment, '?' for any single character in a path segment and '**' for any sequence of path segments.
            *   @param theMethodPoint a pair definining the HTTP method and methodpoint address
            *   @param func std::function that defines the callback function
            *   @param bUseThread if false then the callback will be called in the server thread
            *   @return bool true on success
            *   @note the vector of strings passed to the callback function represents the matched path segments for the wild cards in the endpoint address.
            *   @example
            *   If the endpoint is defined as "/foo/&#42;/bar/&#42;&#42;", and a request is made to "/foo/123/bar/456/789", the vector of strings passed to the callback function will be ["123", "456", "789"].
            **/
            bool AddEndpointEx(const methodpoint& theMethodPoint, const std::function<response(const query&, const std::vector<partData>&, const std::vector<std::string>&, const userName&)>& func, bool bUseThread=false);

            /** @brief Adds a callback handler that is called if no handler is found for the endpoint
            **/
            void AddNotFoundCallback(const std::function<response(const httpMethod&, const query&, const std::vector<partData>&, const endpoint&, const userName&)>& func);

            /** Removes a callback handler for an methodpoint
            *   @param theMethodPoint a pair definining the HTTP method and methodpoint address
            *   @return bool true on success
            **/
            bool DeleteEndpoint(const methodpoint& theMethodPoint);


            /** Removes a callback handler for an methodpoint
            *   @param theMethodPoint a pair definining the HTTP method and methodpoint address
            *   @return bool true on success
            **/
            bool DeleteEndpointEx(const methodpoint& theMethodPoint);

            /** Sets the function that will be called every time the poll function times out or an event happens
            *   @param func the function to call. It will be passed one argument, the number of milliseconds since it was last called
            **/
            void SetLoopCallback(const std::function<void(std::chrono::milliseconds)>& func);

            void SendWebsocketMessage(const std::set<endpoint>& setEndpoints, const Json::Value& jsMessage);

            void CloseAllWebsockets();
            
            void AddHeaders(const std::map<headerName, headerValue>& mHeaders);
            void RemoveHeaders(const std::set<headerName>& setHeaders);
            void SetHeaders(const std::map<headerName, headerValue>& mHeaders);

            std::set<methodpoint> GetEndpoints() const;


            void SetStaticDirectory(std::string_view sDir);
            const std::string& GetStaticDirectory() const {return m_sStaticRootDir;}

            unsigned long GetPort() const;

            void SetPlaceholders(const std::map<std::string, std::string, std::less<>>& mPlaceholders);
            void RemovePlaceholders(const std::set<std::string>& setPlaceholders);
            void ClearPlaceholders();
            void SetPlaceholder(const std::string& sKey, const std::string& sValue);

            void Wait();
            void PrimeWait();
            //bool IsOk();
            void Signal(const response& resp);
            const response& GetSignalResponse() const;


            /** Handles an event
            *   @param pConnection the mg_connection that caused the event
            *   @param nEvent the event type
            *   @param pData any associated data
            **/
            void HandleEvent(mg_connection *pConnection, int nEvent, void* pData);

            
            uint32_t GetNumberOfWebsocketConnections() const { return m_nWebsocketConnections.load(); }

            const ipAddress& GetCurrentPeer(bool bIncludePort = true) const;

            ~MongooseServer();


            void OverallRedirect(redirectType type, const endpoint& theEndpoint);

        protected:

            MongooseServer();

            void SendWSQueue();


        private:
            struct EndpointEx
            {
                std::vector<std::string> vPathSegments;
                std::map<httpMethod, endpointExCallback> mCallbacks;

                std::vector<std::string> vMatchedWildSegments;
            };
            
            bool LoadTls(const std::optional<std::filesystem::path>& ca, const std::optional<std::filesystem::path>& cert, const std::optional<std::filesystem::path>& key);

            void CloseWebsocket(mg_connection* pConnection);

            ///< @brief the main mongoose loop. Called in a separate thread by Run()
            void Loop();

            /** @brief Handles all Mongoose websocket events
            *   @param pConnection the mg_connection that caused the event
            *   @param nEvent the event type
            *   @param pData any associated data
            **/
            void EventWebsocketOpen(mg_connection const* pConnection, int nEvent, void* pData);

            void EventWebsocketMessage(mg_connection* pConnection, int nEvent, void* pData);
            void EventWebsocketCtl(mg_connection* pConnection, int nEvent, void* pData);


            /** @brief Handles all Mongoose http request events
            *   @param pConnection the mg_connection that caused the event
            *   @param nEvent the event type
            *   @param pData any associated data
            **/
            void EventHttp(mg_connection *pConnection, int nEvent, void* pData);
            void EventWrite(mg_connection* pConnection);
            void EventHttpWebsocket(mg_connection *pConnection, mg_http_message* pMessage, const endpoint& uri);
            void EventHttpApi(mg_connection *pConnection, mg_http_message* pMessage, const methodpoint& thePoint);
            void EventHttpApiMultipart(mg_connection *pConnection, mg_http_message* pMessage, const methodpoint& thePoint);

            /** @brief Send a JSON encoded error message to the provided connection containing the provided error
            *   @param pConnection the mg_connection to send the data to
            *   @param sError the error message
            *   @param nCode the error code
            **/
            void SendError(mg_connection* pConnection, const std::string& sError, int nCode=-1);


            std::string CreateHeaders(const response& theResponse, size_t nLength) const;

            void DoReply(mg_connection* pConnection, const response& theResponse);
            void DoReplyText(mg_connection* pConnection, const response& theResponse) const;
            void DoReplyFile(mg_connection* pConnection, const response& theResponse);
            void DoReplyThreaded(mg_connection* pConnection, const query& theQuery, const std::vector<partData>& theData, const methodpoint& thePoint, const userName& theUser);

            void DoReplyExThreaded(mg_connection* pConnection, const query& theQuery, const std::vector<partData>& theData, const methodpoint& thePoint, const userName& theUser);
            
            void SendAuthenticationRequest(mg_connection* pConnection, const methodpoint& thePoint, bool bApi);

            void SendOptions(mg_connection* pConnection, const endpoint& thEndpoint);
            void SendOptions(mg_connection* pConnection, std::multimap<endpoint, httpMethod, end_less>::iterator itOption);

            void SendOptions(mg_connection* pConnection, const EndpointEx& ex);
            void SendOptions(mg_connection* pConnection);

            std::optional<EndpointEx> FindEndpointEx(const endpoint& thePoint, std::optional<httpMethod> theMethod = std::nullopt) const;

            //void ClearMultipartData();

            authorised CheckAuthorization(struct mg_http_message* pMessage);
            authorised CheckAuthorizationBasic(struct mg_http_message* pMessage);
            authorised CheckAuthorizationBearer(const methodpoint& thePoint, struct mg_http_message* pMessage);

            void HandleThreadedMessage(mg_connection* pConnection);


            struct subscriber
            {
                subscriber(const endpoint& anEndpoint, const ipAddress& Ip, const query& q) : theEndpoint(anEndpoint), peer(Ip), queryParams(q){}
                endpoint theEndpoint;
                ipAddress peer;
                query queryParams;
                bool bAuthenticated = false;
                bool bPonged = true;
                bool bCounted = false;
                std::set<endpoint> setEndpoints;
            };

            bool WebsocketSubscribedToEndpoint(const subscriber& sub, const endpoint& anEndpoint) const;

            void HandleInternalWebsocketMessage(mg_connection* pConnection, subscriber& sub, const Json::Value& jsData);
            void HandleExternalWebsocketMessage(mg_connection* pConnection, const subscriber& sub, const Json::Value& jsData);

            void AddWebsocketSubscriptions(subscriber& sub, const Json::Value& jsData) const;
            void RemoveWebsocketSubscriptions(subscriber& sub, const Json::Value& jsData) const;


            void DoWebsocketAuthentication(mg_connection* pConnection, subscriber& sub, const Json::Value& jsData);
            bool AuthenticateWebsocket(const subscriber& sub, const Json::Value& jsData);
            bool AuthenticateWebsocketBasic(const subscriber& sub, const Json::Value& jsData);
            bool AuthenticateWebsocketBearer(const subscriber& sub, const Json::Value& jsData);
            bool MethodPointUnprotected(const methodpoint& thePoint);

            void HandleAccept(mg_connection* pConnection) const;
            void HandleOpen(mg_connection* pConnection);


            methodpoint GetMethodPoint(mg_http_message* pMessage) const;

            bool InApiTree(const endpoint& theEndpoint);

            void SendAndCheckPings(const std::chrono::milliseconds& elapsed);

            void SendRedirect(mg_connection* pConnection, const endpoint& theEndpoint) const;

            void DoCloseWebsockets();

            bool FindAndTriggerEndpointCallback(mg_connection* pConnection,const methodpoint& thePoint, mg_http_message* pMessage, const userName& theUser);
            bool FindAndTriggerEndpointExCallback(mg_connection* pConnection,const methodpoint& thePoint, mg_http_message* pMessage, const userName& theUser);


            void SendPage(mg_connection* pConnection, const std::filesystem::path& filePath);

            void DeleteOption(const methodpoint& theMethodPoint);

            mg_connection* m_pConnection = nullptr;
            int m_nPipe =0;
            std::string m_sIniPath;
            std::string m_sServerName;

            std::string m_sCert;
            std::string m_sKey;
            std::string m_sCa;

            std::string m_sStaticRootDir;
            endpoint m_ApiRoot;

            bool m_bWebsocket = false;
            bool m_bSendPings = false;
            bool m_bAuthenticateWSViaQuery = false;
            mg_mgr m_mgr;
            unsigned long m_nPort = 80;
            size_t m_nMaxConnections = std::numeric_limits<size_t>::max();

            std::chrono::milliseconds m_PollTimeout = std::chrono::milliseconds(100);

            std::function<void(std::chrono::milliseconds)> m_loopCallback = nullptr;

            std::map<methodpoint, endpointCallback> m_mEndpoints;
            std::map<endpoint, EndpointEx, end_less> m_mEndpointExs;
            

            std::map<endpoint, std::function<bool(const endpoint&, const query&, const userName&, const ipAddress& peer)>, end_less> m_mWebsocketAuthenticationEndpoints;
            std::map<endpoint, std::function<bool(const endpoint&, const Json::Value&)>, end_less> m_mWebsocketMessageEndpoints;
            std::map<endpoint, std::function<std::string(const endpoint&, const ipAddress& peer)>, end_less> m_mWebsocketOpenEndpoints;
            std::map<endpoint, std::function<void(const endpoint&, const ipAddress& peer)>, end_less> m_mWebsocketCloseEndpoints;
            std::multimap<endpoint, httpMethod, end_less> m_mmOptions;


            std::function<bool(const methodpoint&, const std::string&)> m_tokenCallback = nullptr;
            std::function<response(const endpoint&, bool)> m_tokenCallbackHandleNotAuthorized = nullptr;

            std::map<mg_connection*, subscriber > m_mSubscribers;

            #ifdef USE_CONCURRENT_QUEUE
            moodycamel::ConcurrentQueue<wsMessage> m_qWsMessages;
            #else
            std::queue<wsMessage> m_qWsMessages;
            std::mutex m_mutexWsMessages;
            #endif
            
            std::map<unsigned long, threadsafe_queue<response>> m_mConnectionQueue;

            mutable std::mutex m_mutexConnectionQueue;
            mutable std::mutex m_mutexSubscribers;
            mutable std::mutex m_mutexEndpoints;
            mutable std::mutex m_mutexWebsocketEndpoints;

            std::mutex m_mutex;
            bool m_bThreaded = true;
            std::condition_variable m_cvSync;

            response m_signal;

            std::atomic_bool m_bLoop = ATOMIC_VAR_INIT(true);
            std::unique_ptr<std::thread> m_pThread = nullptr;
            std::function<response(const httpMethod&, const query&, const std::vector<partData>&, const endpoint&, const userName&)> m_callbackNotFound = nullptr;

            std::map<userName, password> m_mUsers;

            std::set<methodpoint> m_setUnprotected;

            std::chrono::milliseconds m_timeSinceLastPingSent = std::chrono::milliseconds(0);

            ipAddress m_lastPeer;
            ipAddress m_lastPeerAndPort;

            std::string m_sAcl;

            std::map<mg_connection*, std::unique_ptr<std::ifstream> > m_mFileDownloads;

            std::map<headerName, headerValue> m_mHeaders{{headerName("X-Frame-Options"), headerValue("sameorigin")},
                                                            {headerName("Cache-Control"), headerValue("no-cache")},
                                                            {headerName("X-Content-Type-Options"), headerValue("nosniff")},
                                                            {headerName("Referrer-Policy"), headerValue("no-referrer")},
                                                            {headerName("Server"), headerValue("unknown")},
                                                            {headerName("Access-Control-Allow-Origin"), headerValue("*")},
                                                            {headerName("Access-Control-Allow-Credentials"), headerValue("true")},
                                                            {headerName("Access-Control-Allow-Methods"), headerValue("GET, PUT, PATCH, POST, HEAD, OPTIONS, DELETE")},
                                                            {headerName("Access-Control-Allow-Headers"), headerValue("Content-Type, Accept, Authorization")},
                                                            {headerName("Access-Control-Max-Age"), headerValue("3600")}};

            std::string m_sHostname;


            std::atomic_bool m_bCloseWebsockets{false};
            std::atomic_uint32_t m_nWebsocketConnections{0};

            std::string m_sProtocol;
            redirectType m_redirectType = redirectType::none;
            endpoint m_redirectEndpoint;

            std::map<std::string, std::string, std::less<>> m_mPlaceholders;

                bool m_bManagerInitialized{false};
                bool m_bManagerStopped{false};
                AsyncGuard m_asyncGuard;
    };
}
#endif