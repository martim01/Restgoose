#include "RestGoose.h"
#include "httpclient.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <string>
#include <vector>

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
    address.sin_port = 0;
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
}

int main()
{
    using namespace pml::restgoose;
    const auto port = FindAvailablePort();
    if(port == 0)
    {
        std::cerr << "Could not reserve a loopback port\n";
        return 1;
    }

    std::promise<void> ready;
    auto readyFuture = ready.get_future();
    std::atomic<bool> signalled{false};
    Server server;
    if(!server.Init(ipAddress("127.0.0.1"), port, endpoint("/api"), false))
    {
        return 1;
    }
    const auto callback = [](const query&, const std::vector<partData>&,
                             const std::vector<std::string>& segments, const userName&)
    {
        Json::Value result(Json::arrayValue);
        for(const auto& segment : segments)
        {
            result.append(segment);
        }
        return response(200, result);
    };
    if(!server.AddEndpointEx(methodpoint(kGet, endpoint("/api/foo/*/bar/**")), callback) ||
       !server.AddEndpointEx(methodpoint(kGet, endpoint("/api/thread/*/bar/**")), callback, true))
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
        std::cerr << "Server did not start\n";
        return 1;
    }

    const auto check = [port](const std::string& path, unsigned short expectedCode, const std::string& expectedBody)
    {
        HttpClient client(kGet, endpoint("http://127.0.0.1:" + std::to_string(port) + path));
        const auto& result = client.Run(std::chrono::seconds(2), std::chrono::seconds(3));
        if(result.nHttpCode != expectedCode || (expectedCode == 200 && result.data.Get() != expectedBody))
        {
            std::cerr << path << ": received " << result.nHttpCode << " " << result.data.Get() << "\n";
            return false;
        }
        return true;
    };

    const bool passed = check("/api/foo/123/bar/456", 200, "[\"123\",\"456\"]") &&
                        check("/api/foo/123/bar/456/789", 200, "[\"123\",\"456\",\"789\"]") &&
                        check("/api/thread/123/bar/456/789", 200, "[\"123\",\"456\",\"789\"]") &&
                        check("/api/foo/123/bar", 404, "") &&
                        check("/api/foo/123/other/456", 404, "");
    server.Stop();
    return passed ? 0 : 1;
}