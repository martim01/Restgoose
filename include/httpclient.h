#ifndef PML_RESTGOOSE_HTTPCLIENT
#define PML_RESTGOOSE_HTTPCLIENT

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <vector>

#include "response.h"


namespace pml::restgoose
{
    class HttpClientImpl;

    /** @brief Class to connect to HTTP server
    **/
    class RG_EXPORT HttpClient
    {
        public:


            /** @brief Constructor - creates an HttpClient object that does not send any data to the server. Usually used for GET, DELETE or OPTIONS
            *   @param[in] method the HTTP action - one of GET, POST, PUT, PATCH, DELETE, OPTIONS
            *   @param[in] target the absolute url to connect to
            *   @param[in] mExtraHeaders map of extra headers to send.
            *   @param[in] eResponse one of clientResponse::enumResponse::TEXT, FILE or AUTO, decides whether the response data should be saved to a file or stored in the clientResponse data variable. If set to AUTO then the content-type header is looked at.
            **/
            HttpClient(const httpMethod& method, const endpoint& target, const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto);

            /** @brief Constructor - creates an HttpClient object that sends JSON formatted data to the server
            *   @param[in] method the HTTP action - one of POST, PUT, PATCH
            *   @param[in] target the absolute url to connect to
            *   @param[in] jsData the data to send to the server in JSON format
            *   @param[in] mExtraHeaders map of extra headers to send.
            *   @param[in] eResponse one of clientResponse::enumResponse::TEXT, FILE or AUTO, decides whether the response data should be saved to a file or stored in the clientResponse data variable. If set to AUTO then the content-type header is looked at.
            **/
            HttpClient(const httpMethod& method, const endpoint& target, const Json::Value& jsData, const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto);

            /** @brief Constructor - creates an HttpClient object that sends arbitrary formatted data to the server
            *   @param[in] method the HTTP action - one of POST, PUT, PATCh
            *   @param[in] target the absolute url to connect to
            *   @param[in] data the data to send to the server
            *   @param[in] contentType the media type of the data being sent to the server
            *   @param[in] mExtraHeaders map of extra headers to send.
            *   @param[in] eResponse one of clientResponse::enumResponse::TEXT, FILE or AUTO, decides whether the response data should be saved to a file or stored in the clientResponse data variable. If set to AUTO then the content-type header is looked at.
            **/
            HttpClient(const httpMethod& method, const endpoint& target, const textData& data, const headerValue& contentType = headerValue("text/plain"), const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto);

            /** @brief Constructor - creates an HttpClient object that will upload a file to the server
            *   @param[in] method the HTTP action - one of POST, PUT, PATCH
            *   @param[in] target the absolute url to connect to
            *   @param[in] filename the name of the file being sent to the server
            *   @param[in] filepath the location of the file
            *   @param[in] contentType the media type of the data being sent to the server
            *   @param[in] mExtraHeaders map of extra headers to send.
            *   @param[in] eResponse one of clientResponse::enumResponse::TEXT, FILE or AUTO, decides whether the response data should be saved to a file or stored in the clientResponse data variable. If set to AUTO then the content-type header is looked at.
            **/
            HttpClient(const httpMethod& method, const endpoint& target, const textData& filename, const std::filesystem::path& filepath, const headerValue& contentType = headerValue("application/octet-stream"), const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto);

            /** @brief Constructor - creates an HttpClient object that sends multipart/form data to the server
            *   @param[in] method the HTTP action - one of POST, PUT, PATCH
            *   @param[in] target the absolute url to connect to
            *   @param[in] vData vector of partData objects that define the multipart data
            *   @param[in] contentType the media type of the data being sent to the server
            *   @param[in] mExtraHeaders map of extra headers to send.
            *   @param[in] eResponse one of clientResponse::enumResponse::TEXT, FILE or AUTO, decides whether the response data should be saved to a file or stored in the clientResponse data variable. If set to AUTO then the content-type header is looked at.
            **/
            HttpClient(const httpMethod& method, const endpoint& target, const std::vector<partData>& vData, const headers& mExtraHeaders = {}, clientResponse::enumResponse eResponse=clientResponse::enumResponse::kAuto); //multipart
            ~HttpClient();

            /** @brief The function that attempts to connect to the server, send any data and retrieve any response. This is a synchronous function
            *   @param[in] connectionTimeout the amount of time to wait for a connection to the server to be accepted before giving up
            *   @param[in] processTimeout the amount of time to wait for the whole connect, send, receive procedure to take place. If set to 0 then the timeout is ignored
            *   @return A response reference. A successful run's response is owned by the client and may be changed by a subsequent run; copy it before reusing the client. A busy client returns kErrorSetup.
            **/
            const clientResponse& Run(const std::chrono::milliseconds& connectionTimeout = std::chrono::milliseconds(5000), const std::chrono::milliseconds& processTimeout = std::chrono::milliseconds(5000)) const;

            /** @brief The function that attempts to connect to the server, send any data and retrieve any response. This is an asynchronous function
            *   @param[in] pCallback a function to call when the procedure is complete, its arguments are a clientResponse object containing the repsonse from the server, an unsigned int containing the value passed in nRunId and a string containing sUserData
            *   @param[in] nRunId a user defined identifier that will be passed to pCallback when it is called
            *   @param[in] sUserData user defined string data
            *   @param[in] connectionTimeout the amount of time to wait for a connection to the server to be accepted before giving up
            *   @param[in] processTimeout the amount of time to wait for the whole connect, send, receive procedure to take place. If set to 0 then the timeout is ignored
            *   @param[in] delay the amount of time to wait before running the function. This wait time may be longer depending on thread allocation.
            *   @return bool true if the task was successfully scheduled, false otherwise
            **/
            bool Run(const std::function<void(const clientResponse&, unsigned int, const std::string& )>& pCallback, unsigned int nRunId, const std::string& sUserData, const std::chrono::milliseconds& connectionTimeout = std::chrono::milliseconds(5000), const std::chrono::milliseconds& processTimeout = std::chrono::milliseconds(5000), const std::chrono::milliseconds& delay = std::chrono::milliseconds(0)) const;


            /** @brief The function that attempts to connect to the server, send any data and retrieve any response. This is an asynchronous function
            *   @param[in] pCallback a function to call when the procedure is complete, its arguments are a clientResponse object containing the repsonse from the server and an unsigned int containing the value passed in nRunId
            *   @param[in] nRunId a user defined identifier that will be passed to pCallback when it is called
            *   @param[in] connectionTimeout the amount of time to wait for a connection to the server to be accepted before giving up
            *   @param[in] processTimeout the amount of time to wait for the whole connect, send, receive procedure to take place. If set to 0 then the timeout is ignored
            *   @param[in] delay the amount of time to wait before running the function. This wait time may be longer depending on thread allocation.
            *   @return bool true if the task was successfully scheduled, false otherwise
            **/
            bool Run(const std::function<void(const clientResponse&, unsigned int)>& pCallback, unsigned int nRunId, const std::chrono::milliseconds& connectionTimeout = std::chrono::milliseconds(5000), const std::chrono::milliseconds& processTimeout = std::chrono::milliseconds(5000), const std::chrono::milliseconds& delay = std::chrono::milliseconds(0)) const;

            /** @brief Sets a callback function that is called every time a "chunk" of data is sent to the server. This is useful for showing the progress of large uploads
            *   @param[in] pCallback the callback function. It is passed two values: the first is the number of bytes uploaded and the second the total number of bytes that will be uploaded
            **/
            void SetUploadProgressCallback(const std::function<void(unsigned long, unsigned long)>& pCallback)  const;

            /** @brief Sets a callback function that is called every time a "chunk" of data is sent from the server. This is useful for showing the progress of large downloads
            *   @param[in] pCallback the callback function. It is passed two values: the first is the number of bytes downloaded and the second the total number of bytes that will be downloaded
            **/
            void SetDownloadProgressCallback(const std::function<void(unsigned long, unsigned long)>& pCallback) const;

            /** @brief Cancels a running procedure
            **/
            void Cancel() const;

            /**
             * @brief Set the url of a proxy to use for the connection
             * 
             * @param proxy the url/ip address of the proxy
             * @param setExcludedEndpoints hostname or full-URL wildcard patterns that bypass the proxy
             * HTTPS destinations require an HTTP proxy; nested TLS through an HTTPS proxy is unsupported.
             * Supply Proxy-Authorization as an extra header for proxy authentication.
             */
            void UseProxy(const endpoint& proxy, const std::set<endpoint>& setExcludedEndpoints = {}) const;

            /**
             * @brief Set the url of a DNS server to use for the connection
             * 
             * @param sDnsServer the url/ip address of the DNS server
             */
            void SetDNS(const std::string& sDnsServer) const;

            /**
             * @brief Use basic authenitication for the connection
             * 
             * @param[in] user  the usnername to use
             * @param[in] pass  the password to use
             * @retval true succesfully set basic authentication
             * @retval false if already called Run with a callback function
             */
            bool SetBasicAuthentication(const userName& user, const password& pass) const;

            /**
             * @brief User Bearer Authentication for the connetion
             * 
             * @param[in] sToken the token to use
             * @retval true succesfully set basic authentication
             * @retval false if already called Run with a callback function
             */
            bool SetBearerAuthentication(const std::string& sToken) const;

            /** @brief Set the file location of the certificate authority file to use (if any)
            *   @param[in] ca the file location
            *   @return bool false if already called Run with a callback function
            **/
            bool SetCertificateAuthority(const std::filesystem::path& ca) const;

            /** @brief Sets the client certificate to use if server requires authentication
            *   @param[in] cert the path to the certificate file
            *   @param[in] key the path to the private key file
            *   @return bool false if already called Run with a callback function
            **/
            bool SetClientCertificate(const std::filesystem::path& cert, const std::filesystem::path& key) const;


            /** @brief Set the HTTP method to use
            *   @param[in] method the HTTP method (e.g. restgoose::GET)
            *   @return bool false if already called Run with a callback function
            **/
            bool SetMethod(const httpMethod& method) const;

            /** @brief Set the URL to connect to
            *   @param[in] target the URL endpoint to connect to
            *   @return bool false if already called Run with a callback function
            **/
            bool SetEndpoint(const endpoint& target) const;

            /** @brief Set the data to send (if a POST/PULL/PUT request) in JSON format
            *   @param[in] jsData the data to send
            *   @return bool false if already called Run with a callback function
            **/
            bool SetData(const Json::Value& jsData) const;

            /** @brief Set the data to send (if a POST/PULL/PUT request) in plain/text format
            *   @param[in] data the data to send
            *   @return bool false if already called Run with a callback function
            **/
            bool SetData(const textData& data) const;

            /** @brief Set the file to upload (if a POST/PULL/PUT request)
            *   @param[in] filename the name of the file
            *   @param[in] filepath the location of the file
            *   @return bool false if already called Run with a callback function
            **/
            bool SetFile(const textData& filename, const std::filesystem::path& filepath) const;

            /** @brief Set the multipart data to send (if a POST/PULL/PUT request)
            *   @param[in] vData the data to send
            *   @return bool false if already called Run with a callback funtion
            **/
            bool SetPartData(const std::vector<partData>& vData) const;

            /** @brief Add HTTP headers to send
            *   @param[in] mHeaders a map of header name, header value
            *   @return bool false if already called Run with a callback funtion
            **/
            bool AddHeaders(const headers& mHeaders) const;

            /** @brief Set the expected format of the response from the server
            *   @param[in] eResponse the expected format
            *   @return bool false if already called Run with a callback funtion
            **/
            bool SetExpectedResponse(const clientResponse::enumResponse eResponse) const;

            /**
             * @brief Set which HTTP redirects the client follows automatically
             * @param policy kNever disables redirects; kSameOrigin follows same-origin redirects (the default);
             *        kCrossOriginSafe also allows cross-origin redirects for bodyless GET/HEAD requests,
             *        without forwarding custom headers or client certificates
             * @return false if the client is queued or running
             */
            bool SetRedirectPolicy(RedirectPolicy policy) const;

            /**
             * @brief Set whether to ignore SSL errors (e.g. self signed certificate). This is not recommended for production use but can be useful for testing against development servers
             * @param bIgnore true to ignore SSL errors, false to not ignore
             */
            bool IgnoreSSLErrors(bool bIgnore) const;

            /**
             * @brief Set the log level for the underlying Mongoose library. This is useful for debugging connection issues. The levels are as follows:
             * MG_LL_NONE = 0, MG_LL_ERROR = 1, MG_LL_WARN = 2, MG_LL_INFO = 3, MG_LL_DEBUG = 4, MG_LL_VERBOSE = 5
             * @param nLevel the log level to set
             */
            void SetDebugLogLevel(unsigned int nLevel) const;

        private:
            std::shared_ptr<HttpClientImpl> m_pImpl;
            
    };
}

#endif