#include "RestGoose.h"
#include "websocketclient.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <string>
#include <thread>

namespace
{
unsigned short FindAvailablePort()
{
    const int socketFd = socket(AF_INET, SOCK_STREAM, 0);
    if(socketFd < 0)
    {
        return 0;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t addressLength = sizeof(address);
    if(bind(socketFd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
       getsockname(socketFd, reinterpret_cast<sockaddr*>(&address), &addressLength) != 0)
    {
        close(socketFd);
        return 0;
    }
    close(socketFd);
    return ntohs(address.sin_port);
}

int Connect(unsigned short port, bool upgrade)
{
    const int socketFd = socket(AF_INET, SOCK_STREAM, 0);
    if(socketFd < 0)
    {
        return -1;
    }
    timeval timeout{3, 0};
    setsockopt(socketFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    if(connect(socketFd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
    {
        close(socketFd);
        return -1;
    }
    const std::string request = upgrade ?
        "GET /api/ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
        "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n" :
        "GET /api/ws HTTP/1.1\r\nHost: localhost\r\n\r\n";
    if(send(socketFd, request.data(), request.size(), 0) != static_cast<ssize_t>(request.size()))
    {
        close(socketFd);
        return -1;
    }
    std::string response;
    char buffer[1024];
    while(response.find("\r\n\r\n") == std::string::npos)
    {
        const auto received = recv(socketFd, buffer, sizeof(buffer), 0);
        if(received <= 0)
        {
            close(socketFd);
            return -1;
        }
        response.append(buffer, static_cast<size_t>(received));
    }
    if(response.find(upgrade ? "HTTP/1.1 101" : "HTTP/1.1 426") != 0)
    {
        close(socketFd);
        return -1;
    }
    return socketFd;
}

template<typename Predicate>
bool WaitFor(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while(!predicate() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

bool check_bearer(bool viaQuery, const std::string& input, bool expectAccepted)
{
    using namespace pml::restgoose;
    const auto port = FindAvailablePort();
    std::atomic<bool> ready{false};
    std::atomic<bool> closed{false};
    int httpCalls = 0;
    int endpointCalls = 0;
    bool messageReceived = false;
    Server server;
    if(port == 0 || !server.Init(ipAddress("127.0.0.1"), port, endpoint("/api"), true, false))
    {
        return false;
    }
    server.SetAuthorizationTypeBearer([&httpCalls](const methodpoint&, const std::string&)
    {
        ++httpCalls;
        return false;
    }, {}, viaQuery);
    if(!server.AddWebsocketEndpoint(endpoint("/api/ws"),
        [&endpointCalls](const endpoint&, const query&, const userName& token, const ipAddress&)
        {
            ++endpointCalls;
            return token.Get() == "sample";
        }, {},
        [&messageReceived](const endpoint&, const Json::Value&)
        {
            messageReceived = true;
            return false;
        },
        [&closed](const endpoint&, const ipAddress&) { closed = true; }))
    {
        return false;
    }
    server.SetLoopCallback([&ready](std::chrono::milliseconds) { ready = true; });
    server.Run(true, std::chrono::milliseconds(10));

    const endpoint target("ws://127.0.0.1:" + std::to_string(port) + "/api/ws" + (viaQuery ? input : ""));
    std::atomic<bool> connected{false};
    WebSocketClient client([&connected](const endpoint&, bool open, int)
    {
        connected = open;
        return true;
    }, {}, 10);
    if(!WaitFor([&ready] { return ready.load(); }) || !client.Run() || !client.Connect(target))
    {
        return false;
    }
    // A rejected query can close the socket before the client sees the upgrade.
    if((!viaQuery || expectAccepted) && !WaitFor([&connected] { return connected.load(); }))
    {
        return false;
    }
    if((!viaQuery && !client.Send(target, input)) ||
       (expectAccepted && !client.Send(target, std::string("{}"))))
    {
        return false;
    }
    const bool serverClosed = WaitFor([&closed] { return closed.load(); });
    client.Stop();
    server.Stop();
    return serverClosed && httpCalls == 0 && endpointCalls == (expectAccepted ? 1 : 0) &&
           messageReceived == expectAccepted;
}
}

int main()
{
    using namespace pml::restgoose;
    if(!check_bearer(true, "", false) ||
       !check_bearer(true, "?access_token=", false) ||
       !check_bearer(true, "?access_token=sample", true) ||
       !check_bearer(false, R"({"action":"_authentication"})", false) ||
       !check_bearer(false, R"({"action":"_authentication","bearer":""})", false) ||
       !check_bearer(false, R"({"action":"_authentication","bearer":42})", false) ||
       !check_bearer(false, R"({"action":"_authentication","bearer":"sample"})", true))
    {
        std::cerr << "WebSocket bearer token handling failed\n";
        return 1;
    }

    const auto port = FindAvailablePort();
    if(port == 0)
    {
        return 1;
    }
    std::promise<void> ready;
    auto readyFuture = ready.get_future();
    std::atomic<bool> signalled{false};
    std::atomic<int> opened{0};
    std::atomic<int> closed{0};
    Server server;
    if(!server.Init(ipAddress("127.0.0.1"), port, endpoint("/api"), true, true) ||
       !server.AddWebsocketEndpoint(endpoint("/api/ws"),
           [](const endpoint&, const query&, const userName&, const ipAddress&) { return true; },
           [&](const endpoint&, const ipAddress&) { ++opened; return std::string(); },
           [](const endpoint&, const Json::Value&) { return true; },
           [&](const endpoint&, const ipAddress&) { ++closed; }))
    {
        return 1;
    }
    server.SetLoopCallback([&](std::chrono::milliseconds)
    {
        if(!signalled.exchange(true))
        {
            ready.set_value();
        }
    });
    server.Run(true, std::chrono::milliseconds(10));
    if(readyFuture.wait_for(std::chrono::seconds(3)) != std::future_status::ready)
    {
        return 1;
    }

    const int rejected = Connect(port, false);
    if(rejected < 0)
    {
        return 1;
    }
    close(rejected);
    if(server.GetNumberOfWebsocketConnections() != 0 || opened != 0 || closed != 0)
    {
        std::cerr << "Rejected upgrade changed connection state\n";
        return 1;
    }

    const int first = Connect(port, true);
    const int second = Connect(port, true);
    if(first < 0 || second < 0 || !WaitFor([&] { return opened == 2 && server.GetNumberOfWebsocketConnections() == 2; }))
    {
        std::cerr << "WebSocket opens were not counted\n";
        if(first >= 0) close(first);
        if(second >= 0) close(second);
        return 1;
    }
    close(first);
    if(!WaitFor([&] { return closed == 1 && server.GetNumberOfWebsocketConnections() == 1; }))
    {
        close(second);
        std::cerr << "Normal close was not counted or reported\n";
        return 1;
    }
    const unsigned char closeFrame[] = {0x88, 0x80, 0, 0, 0, 0};
    send(second, closeFrame, sizeof(closeFrame), 0);
    if(!WaitFor([&] { return closed == 2 && server.GetNumberOfWebsocketConnections() == 0; }))
    {
        close(second);
        std::cerr << "Close frame was not counted or reported\n";
        return 1;
    }
    close(second);

    const int third = Connect(port, true);
    const int fourth = Connect(port, true);
    if(third < 0 || fourth < 0 || !WaitFor([&] { return opened == 4 && server.GetNumberOfWebsocketConnections() == 2; }))
    {
        if(third >= 0) close(third);
        if(fourth >= 0) close(fourth);
        return 1;
    }
    server.CloseAllWebsockets();
    const bool allClosed = WaitFor([&] { return closed == 4 && server.GetNumberOfWebsocketConnections() == 0; });
    close(third);
    close(fourth);
    if(!allClosed)
    {
        std::cerr << "CloseAllWebsockets did not report and count each close\n";
        return 1;
    }

    const int timedOut = Connect(port, true);
    if(timedOut < 0 || !WaitFor([&] { return opened == 5 && server.GetNumberOfWebsocketConnections() == 1; }))
    {
        if(timedOut >= 0) close(timedOut);
        return 1;
    }
    const bool timeoutClosed = WaitFor([&] { return closed >= 5 && server.GetNumberOfWebsocketConnections() == 0; });
    close(timedOut);
    server.Stop();
    if(!timeoutClosed || closed != 5)
    {
        std::cerr << "Ping timeout did not report exactly one close\n";
        return 1;
    }
    return 0;
}