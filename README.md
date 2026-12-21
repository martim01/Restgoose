# Introduction
Restgoose is a C++ libary built on top of the Cesanta Mongoose webserver library. It contains the following 
- A RESTful/Websocket Server
- An HTTP client
- A Websocket client

The library should run on Linux and Windows.

# Dependencies
The following libraries are required from GitHub. CMake can fetch missing dependencies into the configured external source directory.
- [log](https://github.com/martim01/log) - a simple logging library
- [JsonCPP](https://github.com/open-source-parsers/jsoncpp) - a JSON library for C++
- [mongoose](https://github.com/cesanta/mongoose) - the embedded web server from Cesanta
- [concurrentqueue](https://github.com/cameron314/concurrentqueue) - the queue used by the thread pool

Other libraries required
- openssl for secure connections

On a Debian Linux build
```
sudo apt install libssl-dev
```

# Building
There is a CMakeLists.txt file which can be used to build the library on Linux (Windows etc still to come). To use this:
```
cd build
cmake ..
cmake --build .
```
Note: The library needs at least a C++17 compatible compiler.

Set `RESTGOOSE_BUILD_TESTS=ON` when configuring to build the test clients and
enable the proxy regression tests. Those tests also require Python 3 and the
OpenSSL command-line tool.

# Usage

Build the library as above and link to the compiled library.

- [Server](#Server)
- [HTTP Client](#HttpClient)
- [Websocket Client](#WebsocketClient)



## Server

- [Creation](#Creation)
- [Setup](#Setup)
- [Callback](#Callbacks)
- [Run](#Run)
- [Websockets](#Websockets)
- [Authentication](#Authentication)
- [Thread Mode](#ThreadMode)

### Creation
Create a Server instance
```c++
auto server = pml::restgoose::Server();
```

### Setup
Before running the server you need to Initialize it by calling the `Init` function with the following arguments
```c++
bool Init(const std::filesystem::path& ca, //the path to a TLS authority certificate. (Optional - there is an Init function without ca)
          const std::filesystem::path& cert, //the path to a TLS certificate file. (Optional - there is an init function without ca, cert and key)
          const std::filesystem::path& key, //the path to a TL key file. (Optional - there is an init function without ca, cert and key)
          const ipAddress& addr, //the ip address of the network interface to listen on
          unsigned short nPort, //the port number that you want the Server to listen on
          onst endpoint& apiRoot, //the relative URL that is the "root" node for all the RESTful endpoints. 
          bool bEnableWebsocket, //set true if you want the Server to act as a websocket server as well as an HTTP server
          bool bSendPings //set true if you want the websocket server to send PINGs to the client
          );
)
```
e.g.
```c++
server.Init(pathToCaFile, pathToCertFile, pathToKeyFile, tcpPort, "/api", false);
```

If you want the Server to serve static HTTP web pages as well as be a RESTful interface then you need to tell the server the location of the pages
```c++
server.SetStaticDirectory(pathToWebPages);
```


### Callbacks
You need to provide a callback function for each HTTP method and "endpoint" that you want the Server to handle.
You can also add a callback function to handle any request that does not "hit" and endpoint and a callback to be called every time the server loops.

#### RESTful Endpoints
 Add the RESTful endpoints that you want the server to handle passing 
- the HTTP method to handle
- the relative url of the endpoint
- a callback function that handles the endpoint

```c++
server.AddEndpoint(pml::restgoose::GET, endpoint("/api"), rootCallbackfunction) 
server.AddEndpoint(pml::restgoose::GET, endpoint("/api/versions"), versionCallbackfunction)
```
##### The Callback Function
The callback function has the following format
```c++
pml::restgoose::response callback(const query& theQuery, const std::vector<partData>& data, const endpoint& theEndpoint, const userName& user);
```
###### theQuery
A string containing any query data in the url (the part of the URL after a ?)
###### vData 
A vector containing any data sent to the server (via a POST, PATCH or PUT request). 
The data is wrapped in a pml::restgoose::partData structure which has the following variables
```c++
partName name;        // in a multipart/form upload contains the name of the form object.
textData data;        // contains any non-binary data that has been sent (or in a multipart/form upload contains the filename if a file is being sent)
std::filesystem::path filepath; // temporary location of an uploaded file, if any
```
Multipart text fields are kept in `data`. Uploaded files are stored in the
system temporary directory and cleaned up after the endpoint callback. Do not
rely on a temporary file remaining available after the callback; copy it during
the callback if it needs to be retained. If the temporary
file cannot be created or written, `filepath` is empty and `data` contains the
part's bytes instead.
###### theEndpoint
A string containing the relative URL of this endpoint.
###### user
* If Basic Authentication is being used contains the name of the user passed in the Basic Authentication header. 
* If Bearer Authentication is being used contains the token
###### bUseThread
Pass `bUseThread` to `AddEndpoint`, not to the callback. If it is **true**,
the callback runs on a worker thread; otherwise it runs on the server thread.
###### Return: pml::restgoose::response
The callback function should return a `pml::restgoose::response` object to instruct the Server what to send back to the client. This has the following data members
```c++
unsigned short nHttpCode;     // the HTTP response code (e.g. 200, 404 etc)
Json::Value jsonData;         // any data to send back to the client in JSON format if the content-type is "application/json"
headerValue contentType;     // a string containing the content-type of the response (e.g. "text/plain"). This defaults to "application/json"
textData data;                // any data to send back if the content-type is not "application/json"
bool bFile;                   // set to true if the response is sending a file back
headers mExtraHeaders;        // extra headers to send as well as the default headers
headers mHeaders;             // overrides the default headers sent by the server
```
The `headers` alias is a map with case-insensitive header-name comparison.
Use it instead of `std::map<headerName, headerValue>` when passing headers to
Restgoose APIs. This changes public API types; rebuild dependent applications
and libraries against the updated headers and library.

#### Wildcard Endpoints
`AddEndpointEx` registers a method and path pattern. Its callback receives the
query, request parts, matched wildcard path segments, and user name. A `*`
that occupies an entire path segment matches one segment; matches are passed
to the callback in path order.

```c++
server.AddEndpointEx(
  methodpoint(pml::restgoose::kGet, endpoint("/api/items/*/versions/*")),
  [](const query&, const std::vector<pml::restgoose::partData>&,
     const std::vector<std::string>& segments, const userName&)
  {
    Json::Value result;
    result["item"] = segments.at(0);
    result["version"] = segments.at(1);
    return pml::restgoose::response(200, result);
  });
```

For `/api/items/123/versions/2`, `segments` is `["123", "2"]`.
The optional third argument, `bUseThread`, defaults to `false`; set it to
`true` to run the callback on a worker. `AddEndpointEx` returns `false` for
an empty path, a duplicate method and pattern, or `**` outside the end of
the pattern. Remove a registration with `DeleteEndpointEx(methodpoint)`.
Exact `AddEndpoint` registrations are checked before wildcard registrations.

The current matcher treats `?` and partial-segment wildcards as literals. A
trailing `**` matches one or more complete path segments, each of which is
included in the callback's matched segments in path order.

#### NotFound Callback
This callback function will be called whenever a client attempts to connect to an endpoint within the "api tree" that has no EndpointCallback assigned.
It allows the user to send a bespoke "not-found" message back to the client.
The format is the same as the Endpoint callback above. 
If no callback is set then the Server will return a 404 response.

#### Loop Callback
The server runs a "polling" function with a timeout value. If a LoopCallback function is set then it will be called each time the polling function is complete. 
The function is passed the number of milliseconds since the last time it was called.

### Run
To start the Server call the `Run` method. You can run the server in its own thread by passing __true__ as the first argument and choose the poll timeout time 
```c++
 server.Run(true, std::chrono::milliseconds(1000));
```

To stop the server call the `Stop` method. Stopping prevents new threaded
endpoint work from being accepted on that server instance. `Stop()` joins the
server loop thread but does not itself wait for every endpoint callback.
During destruction, the server waits up to 35 seconds for queued or running
guarded callbacks; if they do not finish, the process terminates. Callbacks
should therefore finish promptly and must not depend on resources destroyed
before the server.

### Websockets
The Server supports Websocket connections. It currently expects any data sent to the Server to be valid JSON.

To enable WebSocket support, set `bEnableWebsocket` to `true` in `Init`.

Register each endpoint and its callbacks with `AddWebsocketEndpoint`:

- funcAuthentication - called when a websocket client attempts to authenticate itself
- funcOpen - called when the connection is already authenticated at upgrade time
- funcMessage - called when a websocket client sends the server a message
- funcClose - called when a websocket client disconnects.

#### funcAuthentication
`AddWebsocketEndpoint` passes the endpoint, query parameters, a `userName`
and the client's IP address to `funcAuthentication`. Return `true` to allow
the connection or `false` to close it.

**Bearer authentication:** The `userName` argument contains the raw token,
not a verified identity. **The endpoint callback must validate the token.**
Restgoose does not call the HTTP token validator for WebSockets.

The `bAuthenticateWebsocketsViaQuery` argument to `SetAuthorizationTypeBearer`
selects where the client supplies the token:

- `true`: include `access_token` in the WebSocket URL query.
- `false`: send the token as a string in the first WebSocket message:

```json
{"action": "_authentication", "bearer": "<token>"}
```

Restgoose closes the connection without calling `funcAuthentication` if the
token is missing or empty, or if the message's `bearer` field is not a string.

**Basic authentication:** The client sends the following first message.
Restgoose verifies the credentials before passing the username to the callback.

```json
{
  "action" : "_authentication",
  "user" : "<username>",
  "password" : "<password>"
}
```

#### funcMessage
Every time (an authenticated) client websocket sends the Server a message the __funcMessage__ callback is run. It is passed
- the relative url the client websocket connected to
- the sent data as a Json::Value object
The callback should return __true__ to allow the connection to continue and __false__ to terminate it.

#### funcClose
Should a client websocket terminate the connection then the __funcClose__ callback is run. It is passed
- the relative url the client websocket connected to
- the ip address of the client.


### Sending Websocket Messages To A Client
To send a websocket message from the server use the `SendWebsocketMessage` function. This has the following arguments
- set<endpoint> - the message will be sent to any client that has connected to an endpoint in this set, or an endpoint directly relative to one in this set. _So a message sent to __/api/ws1__ would be sent to a client connected to __/api/ws1__ and also one connected to __/api/ws1/sub__ but not one connected to __/api/ws2__._
- Json::Value - the message to send in JSON format.

#### Adding extra subscriptions to a client
By default a client websocket will receive messages directed to the endpoint it is connected to. It is also possible for the client websocket to subscribe to additional endpoints.
To do this it must send a JSON message in the following format
```json
{
    "action" : "_add",
    "endpoints" : [ array of relative URL endpoints ]
}
```
It can also remove subscription by sending
```json
{
    "action" : "_remove",
    "endpoints" : [ array of relative URL endpoints ]
}
```
### Authentication
The server supports both Basic and Bearer authentication

#### Basic Authentication
It only makes sense to use this if you are also using TLS.
To enable Basic Authentication simply add a user with their password
```c++
server.AddBAUser(theUserName, thePassword);
```

#### BearerAuthentication
To enable Bearer Authentication call `SetAuthorizationTypeBearer`

For HTTP requests, `callback` validates the token from the `Authorization`
header. For WebSockets, [funcAuthentication](#funcauthentication) validates
the token instead.

```c++
void SetAuthorizationTypeBearer(const std::function<bool(const methodpoint&, const std::string&)>& callback,
                                const std::function<response(const endpoint&, bool)>& callbackHandleNotAuthorized,
                                bool bAuthenticateWebsocketsViaQuery);
```

### ThreadMode
The server can either be run in the same thread as the main program or in a separate thread. You set this in the `Run` function.
If running as a separate thread it may be necessary to freeze the Server thread whilst the main thread gets some data for the Server thread to send back. There are a number of functions to facilitate this.

In the same thread as the Server (e.g. in an Endpoint Callback function). Call `PrimeWait` and `Wait`. This will freeze the Server thread at the point that `Wait` is called.

Once you want the thread to continue call `Signal` passing a pml::restgoose::response object back.

Eg. In an endpoint callback
```c++
 ...
server.PrimeWait();
//Signal to main thread that we need some data
 ...
//Wait for the main thread to reply
server.Wait();
//Do something with the data
return server.GetSignalResponse();
```
and in the main thread
```c++
//Get some data
response resp;
resp.nHttpCode = 200;
resp.jsonData["result"] = "sucess";
server.Signal(resp);
```

## HTTPClient
The library provides an easy to use HTTP client.

### Usage
* Create an HttpClient object
* Call `Run`

There a number of HttpClient constructors depending on what you are trying to achieve. They all have the following parameters in common

```c++
httpMethod method;  // the HTTP action - one of GET, POST, PUT, PATCH, DELETE, OPTIONS
endpoint target     //target the absolute url to connect to
const headers& mExtraHeaders; // Any extra headers to send with the request
clientResponse::enumResponse; // the type of response expected from the server
```
The synchronous `Run` executes on the calling thread:
```c++
const clientResponse& Run(const std::chrono::milliseconds& connectionTimeout = std::chrono::milliseconds(5000),
                          const std::chrono::milliseconds& processTimeout = std::chrono::milliseconds(5000)) const;
```
The asynchronous overloads schedule work on the thread pool:
```c++
bool Run(const std::function<void(const clientResponse&, unsigned int)>& callback,
         unsigned int runId,
         const std::chrono::milliseconds& connectionTimeout = std::chrono::milliseconds(5000),
         const std::chrono::milliseconds& processTimeout = std::chrono::milliseconds(5000),
         const std::chrono::milliseconds& delay = std::chrono::milliseconds(0)) const;
```
Another overload accepts a callback with an additional `const std::string&`
argument and a user-data string after `runId`. Both asynchronous overloads
return `true` when scheduled, or `false` if the client is busy or submission
fails; a rejected request does not invoke its callback. The delay precedes
the connection attempt and may be longer depending on worker availability.

The connection timeout limits the connection attempt. The process timeout
applies to each connection attempt, including redirected attempts; set it to
zero to disable it. Only one request may be
queued or running per client. A synchronous call on a busy client returns a
separate response with `clientResponse::kErrorSetup`.

A synchronous response is owned by the client: copy it before the client is
reused or destroyed, and coordinate reuse with other threads. The response
passed to an asynchronous callback is a snapshot valid for the duration of
that callback; copy it to retain it. `Cancel()` requests cancellation of a
queued or active request, which reports `clientResponse::kUserCancelled` when
cancellation takes effect.

Redirect handling is configured with `HttpClient::SetRedirectPolicy()` and
defaults to `RedirectPolicy::kSameOrigin`. Same-origin redirects preserve the
request headers and body. Cross-origin redirects are returned to the caller
without being followed by default. `RedirectPolicy::kNever` disables automatic
redirects entirely.

`RedirectPolicy::kCrossOriginSafe` also follows cross-origin redirects, but
only for bodyless GET and HEAD requests. On the first cross-origin hop, the
client removes all custom request headers other than proxy authentication from
its configuration, and does not send its client TLS certificate on subsequent
connections in that run. Removed headers remain removed for later redirects
and runs. Use this policy only when that behavior is acceptable.

#### clientResponse
A struct containing the data retrieved from an HTTP request. It has the following data members
```c++
unsigned short nHttpCode;     // HTTP status or clientResponse::enumError
headerValue contentType;      // The HTTP body content type
unsigned long nContentLength; // The length in bytes of the response body
unsigned long nBytesReceived; // The number of bytes received
bool bBinary;                 // True if the received body is binary data rather than text of some sort
textData data;                // If bBinary=false the text data else the location of the file that the binary data has been save to. If the connection failed then contains any error messages
headers mHeaders;             // The headers returned by the server, keyed case-insensitively
```
The error values are `kErrorSetup`, `kErrorTime`, `kErrorConnection`,
`kErrorReply`, `kErrorFileRead`, `kErrorFileWrite`, and `kUserCancelled`.

#### Advanced
There are a number of functions that can be called between the constructor and `Run` to set authentication, HTTPS client certificates etc.

### HTTP client proxies

`HttpClient::UseProxy(proxy, exclusions)` supports HTTP and HTTPS proxy URLs
for HTTP destinations, and HTTP CONNECT tunnels for HTTPS destinations.
HTTPS destinations through HTTPS proxies require nested TLS, which is not
supported: `Run()` returns a connection error with an explanatory message
before connecting. No insecure fallback is attempted.

Exclusions accept hostname patterns (for example `localhost` or `*.example.com`)
and existing full-URL patterns. Matching uses Mongoose wildcard syntax
(`*`, `?`, and `#`) and is case-sensitive. Proxy selection is evaluated again
after each redirect.

Set the `Proxy-Authorization` extra header for proxy authentication.
CONNECT requests contain proxy headers, not the origin's `Authorization`.
Proxy credentials are not sent inside the tunnel or on direct/bypassed
requests. Forward-proxy HTTP requests carry both origin and proxy headers.
Credentials embedded in proxy URLs are not converted to authentication headers.

TLS options, including the configured CA, client certificate, and
`IgnoreSSLErrors()`, apply to destination TLS through an HTTP CONNECT tunnel
as well as direct connections. Disabling verification is intended only for
controlled testing.

With `RESTGOOSE_BUILD_TESTS=ON`, build `restgoose_proxy_client`, then run:

```
ctest --test-dir <build>/external/restgoose/tests -R restgoose_proxy_regression --output-on-failure
```

For standalone Restgoose builds, use `<build>/tests` instead. The tests require
Python 3 and the OpenSSL command-line tool and use only ephemeral loopback
listeners and temporary certificates.


## WebsocketClient
### Usage
* Create a `WebsocketClient` with callback functions for connection and messages
* Call `Run` to start the `WebsocketClient`
* Call `Connect` to attempt to connect to a websocket server
* Handle any connection messages in the connection callback
* Call `Send` to send messages to the server
* Handle any messages sent from the server in the message callback
  
  You can connect to as many endpoints as you wish - all the messages from the server will be sent to the same callback function.

### WebSocket client proxies

`WebSocketClient` uses the same hostname/full-URL exclusion patterns as the
HTTP client. Proxy and TLS settings are captured separately for each new
connection; one client can maintain both direct and proxied endpoints.

```c++
client.UseProxy(endpoint("http://proxy.example.com:3128"),
                {endpoint("localhost"), endpoint("*.internal.example.com")},
                {{headerName("Proxy-Authorization"), headerValue("Basic ...")}});
client.SetCertificateAuthority("/path/to/ca.pem");
client.Connect(endpoint("wss://service.example.com:8443/api"));
client.Run();
```

Supported combinations:

| Destination | HTTP proxy | HTTPS proxy |
|-------------|------------|-------------|
| `ws://` | Absolute-form HTTP WebSocket upgrade | TLS to proxy, then absolute-form upgrade |
| `wss://` | CONNECT, destination TLS, then WebSocket upgrade | Unsupported; failure callback |

The optional third `UseProxy()` argument accepts `Proxy-Authorization` and
`Proxy-Connection` headers only; invalid entries are logged and ignored.
Proxy headers are never included in direct requests or inside a CONNECT
tunnel. `SetCertificateAuthority()`, `SetClientCertificate()`, and
`IgnoreSSLErrors()` configure TLS for subsequent connections; disabling
verification is intended only for controlled testing.

Queued messages are held until the WebSocket upgrade completes. Proxy
failures, TLS errors, and connection timeouts use the normal disconnect
callback. A rejected CONNECT reports its HTTP status as the error code.
As before, WebSocket upgrade redirects are not followed automatically.

Build `restgoose_websocket_proxy_client` with `RESTGOOSE_BUILD_TESTS=ON` and
run the `restgoose_websocket_proxy_regression` CTest alongside the HTTP proxy
regression test. Both tests use temporary loopback listeners only.
