#ifndef PML_RESTGOOSE_HTTPCLIENTIMPL
#define PML_RESTGOOSE_HTTPCLIENTIMPL


#include <atomic>
#include <filesystem>
#include <fstream>
#include <functional>
#include <queue>
#include <set>
#include <string>
#include <thread>

#include "json/json.h"

#include "response.h"

struct mg_mgr;
struct mg_connection;
struct mg_http_message;


namespace pml::restgoose
{
    
    class HttpClientImpl
    {
        friend class HttpClient;

        public:
            ~HttpClientImpl();

            const clientResponse& Run(const std::chrono::milliseconds& connectionTimeout = std::chrono::milliseconds(5000), const std::chrono::milliseconds& processTimeout = std::chrono::milliseconds(0), clientResponse* pSnapshot = nullptr);
            void RunAsync(const std::function<void(const clientResponse&, unsigned int, const std::string&)>& pCallback, unsigned int nRunId, const std::string& sUserData, const std::chrono::milliseconds& connectionTimeout = std::chrono::milliseconds(5000), const std::chrono::milliseconds& processTimeout = std::chrono::milliseconds(0));

            void RunAsync(const std::function<void(const clientResponse&, unsigned int)>& pCallback, unsigned int nRunId, const std::chrono::milliseconds& connectionTimeout, const std::chrono::milliseconds& processTimeout);

            void SetUploadProgressCallback(const std::function<void(unsigned long, unsigned long)>& pCallback);
            void SetDownloadProgressCallback(const std::function<void(unsigned long, unsigned long)>& pCallback);

            void Cancel();


            void HandleConnectEvent(mg_connection* pConnection);
            void HandleConnectEventDirect(mg_connection* pConnection);
            void HandleConnectEventToProxy(mg_connection* pConnection);
            void HandleTlsHandshakeEvent(mg_connection* pConnection);
            void HandleHttpHeaders(mg_connection* pConnection, mg_http_message* pReply);
            void HandleWroteEvent(mg_connection* pConnection, int nBytes);
            void HandleMessageEvent(mg_http_message* pReply);
            void HandleErrorEvent(const char* error);
            void CompleteRedirectWithoutFollowing();

            bool SetBasicAuthentication(const userName& user, const password& pass);
            bool SetBearerAuthentication(const std::string& sToken);

            void UseProxy(const endpoint& proxy, const std::set<endpoint>& excludedEndpoints = {});

            void SetDNS(const std::string& sDnsServer);

            void SetDebugLogLevel(unsigned int nLevel);

            bool IgnoreSSLErrors(bool bIgnore);

        private:
            enum class ProxyState { kNone, kAwaitingConnect, kAwaitingTls, kReady };
            enum class Status{kIdle, kQueued, kConnecting, kConnected, kSending, kReceiving, kComplete, kRedirecting, kCancelled};
            bool SetStatusUnlessCancelled(Status status);

            HttpClientImpl();
            HttpClientImpl(const httpMethod& method, const endpoint& target, const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto);
            HttpClientImpl(const httpMethod& method, const endpoint& target, const Json::Value& jsData, const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto);
            HttpClientImpl(const httpMethod& method, const endpoint& target, const textData& data, const headerValue& contentType = headerValue("text/plain"), const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto);
            HttpClientImpl(const httpMethod& method, const endpoint& target, const textData& filename, const std::filesystem::path& filepath, const headerValue& contentType = headerValue("application/octet-stream"), const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto);
            HttpClientImpl(const httpMethod& method, const endpoint& target, const std::vector<partData>& vData, const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto); //multipart

            bool SetCertificateAuthority(const std::filesystem::path& ca);
            bool SetClientCertificate(const std::filesystem::path& cert, const std::filesystem::path& key);

            bool SetMethod(const httpMethod& method);
            bool SetEndpoint(const endpoint& target);
            bool SetData(const Json::Value& jsData);
            bool SetData(const textData& data);
            bool SetFile(const textData& filename, const std::filesystem::path& filepath);
            bool SetPartData(const std::vector<partData>& vData);
            bool AddHeaders(const headers& mHeaders);
            bool SetExpectedResponse(const clientResponse::enumResponse eResponse);
            bool SetRedirectPolicy(RedirectPolicy policy);

            bool Queue()
            {
                auto expected = Status::kIdle;
                return m_eStatus.compare_exchange_strong(expected, Status::kQueued, std::memory_order_acq_rel, std::memory_order_acquire);
            }
            void Unqueue() { m_eStatus = Status::kIdle; }
            
            const clientResponse& GetResponse() const { return m_response; }
            
            void GetContentHeaders(mg_http_message* pReply);
            void GetResponseCode(mg_http_message* pReply);

            void DoLoop(mg_mgr& mgr) const;
            void ResetRunState();
            void ResetConnectionState();
            void InitTls(mg_connection* pConnection, const endpoint& target, bool bUseClientCertificate = true);

            void HandleSimpleWroteEvent(mg_connection* pConnection);
            void HandleMultipartWroteEvent(mg_connection* pConnection);

            bool SendFile(mg_connection* pConnection, const std::filesystem::path& filename, bool bOpen);

            unsigned long ComputeAndCacheContentLength();
            unsigned long WorkoutFileSize(const std::filesystem::path& filename);
            void SendRequestHeaders(mg_connection* pConnection, bool bAbsoluteUri);
            bool SetupRedirect();


            methodpoint m_point = methodpoint(kGet, endpoint("127.0.0.1"));
            headerValue m_contentType = headerValue("text/plain");

            std::vector<partData> m_vPostData;
            headers m_mHeaders;
            clientResponse::enumResponse m_eResponse = clientResponse::enumResponse::kAuto;
            RedirectPolicy m_redirectPolicy = RedirectPolicy::kSameOrigin;
            std::string m_sRedirectLocation;
            std::string m_sRedirectBody;
            bool m_bRedirectBodyBinary{false};
            bool m_bUseClientCertificate{true};

            unsigned long m_nContentLength = 0;
            unsigned long m_nBytesSent = 0;

            
            std::atomic<Status> m_eStatus{Status::kIdle};
            std::chrono::milliseconds m_connectionTimeout;
            std::chrono::milliseconds m_processTimeout;

            clientResponse m_response;

            size_t m_nPostPart = 0;

            std::ofstream m_ofs;
            std::ifstream m_ifs;
            std::filesystem::path m_ca;
            std::filesystem::path m_cert;
            std::filesystem::path m_key;

            std::string m_sCA;
            std::string m_sCert;
            std::string m_sKey;

            std::function<void(unsigned long, unsigned long)> m_pUploadProgressCallback = nullptr;
            std::function<void(unsigned long, unsigned long)> m_pDownloadProgressCallback = nullptr;
            endpoint m_proxy;
            std::set<endpoint> m_setExcludedEndpoints;
            bool m_bUseProxy{false};

            
            ProxyState m_proxyState{ProxyState::kNone};
            void (*m_pHttpHandler)(mg_connection*, int, void*) = nullptr;

            std::string m_sDnsServer;

            uint16_t m_nRedirects = 0;
            static constexpr uint16_t kMaxRedirects = 5;

            bool m_bIgnoreSSLErrors{false};


            unsigned int m_nLogLevel{0};


    };
}

#endif
