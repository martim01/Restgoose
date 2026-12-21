#ifndef PML_RESTGOOSE_WEBSOCKETCLIENTIMPL
#define PML_RESTGOOSE_WEBSOCKETCLIENTIMPL

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <queue>
#include <set>
#include <string>
#include <thread>

#include "mongooseserver.h"
#include "response.h"
#include "namedtype.h"





namespace pml::restgoose
{

    class WebSocketClientImpl
    {
        public:
            friend class WebSocketClient;

            ~WebSocketClientImpl();

            bool Run();
            void Stop();

            bool Connect(const endpoint& theEndpoint);

            bool SendMessage(const endpoint& theEndpoint, const std::string& sMessage);

            void CloseConnection(const endpoint& theEndpoint);

            void Callback(mg_connection* pConnection, int nEvent, void * pEventData);

            void SendMessages();

            void RemoveCallbacks();

            void SetDNS(const std::string& sDNS);

            void UseProxy(const endpoint& proxy, const std::set<endpoint>& setExcludedEndpoints,
                          const std::map<headerName, headerValue>& proxyHeaders);
            void IgnoreSSLErrors(bool bIgnore);
            bool SetCertificateAuthority(const std::filesystem::path& ca);
            bool SetClientCertificate(const std::filesystem::path& cert, const std::filesystem::path& key);

        private:
            enum enumError {kNone=0, kInitFail=-1, kTimeout=-2, kPing=-3};

            WebSocketClientImpl(const std::function<bool(const endpoint& theEndpoint, bool, int)>& pConnectCallback, const std::function<bool(const endpoint& theEndpoint, const std::string&)>& pMessageCallback, unsigned int nTimeout=250, bool bPingPong = true);

            void Loop();

            void HandleInitialConnection(mg_connection* pConnection);
            void HandleProxyRead(mg_connection* pConnection);
            void HandleTlsHandshake(mg_connection* pConnection);
            void MarkConnectionConnected(mg_connection* pConnection, bool bConnected = true, int code=0);

            void CloseConnection(mg_connection* pConnection, bool bTellServer);

            void CheckPong(mg_connection* pConnection, mg_ws_message* pMessage);

            void CheckConnections();

            void CloseEvent(mg_connection* pConnection);
            void CtlEvent(mg_connection* pConnection, void* pEventData);

            endpoint FindUrl(mg_connection* pConnection) const;
            void EraseConnection(mg_connection* pConnection);

            bool DoConnect();

            mg_mgr m_mgr;

            std::function<bool(const endpoint& theEndpoint, bool, int)> m_pConnectCallback;
            std::function<bool(const endpoint& theEndpoint, const std::string&)> m_pMessageCallback;
            unsigned int m_nTimeout;

            std::unique_ptr<std::thread> m_pThread{nullptr};
            std::atomic<bool> m_bRun{true};

            mutable std::mutex m_mutex;

            struct connection
            {
                explicit connection(mg_connection* pc) : pConnection(pc){}
                mg_connection* pConnection;
                bool bConnected = false;
                bool bPonged = true;
                bool bToClose = false;
                std::chrono::time_point<std::chrono::system_clock> tp = std::chrono::system_clock::now();
                std::queue<std::string> q;
                endpoint proxy;
                std::string proxyHeaders;
                std::string ca, cert, key;
                bool ignoreSslErrors = false;
                enum class State { connecting, awaitingConnect, awaitingTls, upgrading, ready };
                State state = State::connecting;
                void (*wsHandler)(mg_connection*, int, void*) = nullptr;
            };
            void InitTls(mg_connection* pc, const endpoint& target, const connection& state);
            void SendUpgrade(mg_connection* pc, const endpoint& target, connection& state);

            bool CheckToClose(std::map<endpoint, connection>::iterator& itConnection);
            bool CheckTimeout(std::map<endpoint, connection>::iterator& itConnection, const std::chrono::milliseconds& elapsed);
            bool CheckPingPong(std::map<endpoint, connection>::iterator& itConnection, const std::chrono::milliseconds& elapsed);


            std::map<endpoint, connection> m_mConnection;


            std::map<unsigned long, int> m_mConnectionError;

            std::queue<endpoint> m_qConnection;
            std::set<endpoint> m_setQueued;
            std::atomic_uint64_t m_nQueued{0};

            int m_nPipe{1};
            bool m_bPingPong{false};

            std::string m_sDNS;
            std::string m_sActiveDNS = "udp://8.8.8.8:53";

            endpoint m_proxy;
            std::set<endpoint> m_setExcludedEndpoints;
            std::string m_sProxyHeaders;
            std::string m_sCA, m_sCert, m_sKey;
            bool m_bIgnoreSSLErrors = false;
    };
}

#endif