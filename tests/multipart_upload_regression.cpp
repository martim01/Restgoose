#include "RestGoose.h"
#include "httpclient.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <string>
#include <vector>

namespace
{

unsigned short find_available_port()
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

    const auto port = find_available_port();
    if(port == 0)
    {
        std::cerr << "Could not reserve a loopback port\n";
        return 1;
    }

    const auto sourceFile = std::filesystem::temp_directory_path() /
                            ("restgoose-multipart-source-" + std::to_string(port));
    {
        std::ofstream file(sourceFile, std::ios::binary | std::ios::trunc);
        file << "upload-payload";
        if(!file)
        {
            std::cerr << "Could not create multipart source file\n";
            return 1;
        }
    }

    std::promise<std::filesystem::path> uploadedFilePromise;
    auto uploadedFileFuture = uploadedFilePromise.get_future();
    std::promise<bool> callbackSawFilePromise;
    auto callbackSawFileFuture = callbackSawFilePromise.get_future();
    std::promise<void> serverReadyPromise;
    auto serverReadyFuture = serverReadyPromise.get_future();
    std::atomic<bool> signalled{false};

    Server server;
    if(!server.Init(ipAddress("127.0.0.1"), port, endpoint("/api"), false))
    {
        std::filesystem::remove(sourceFile);
        return 1;
    }

    const bool endpointAdded = server.AddEndpoint(
        kPost, endpoint("/api/upload"),
        [&uploadedFilePromise, &callbackSawFilePromise](
            const query&, const std::vector<partData>& data, const endpoint&, const userName&)
        {
            std::filesystem::path uploadedFile;
            bool fileExistsDuringCallback = false;
            for(const auto& part : data)
            {
                if(!part.filepath.empty())
                {
                    uploadedFile = part.filepath;
                    std::ifstream file(uploadedFile, std::ios::binary);
                    const bool fileOpened = file.is_open();
                    const std::string contents((std::istreambuf_iterator<char>(file)),
                                               std::istreambuf_iterator<char>());
                    fileExistsDuringCallback = fileOpened && contents == "upload-payload";
                    break;
                }
            }
            uploadedFilePromise.set_value(uploadedFile);
            callbackSawFilePromise.set_value(fileExistsDuringCallback);
            return response(fileExistsDuringCallback ? 200 : 500);
        });
    if(!endpointAdded)
    {
        std::filesystem::remove(sourceFile);
        return 1;
    }

    server.SetLoopCallback([&](std::chrono::milliseconds)
    {
        if(!signalled.exchange(true))
        {
            serverReadyPromise.set_value();
        }
    });
    server.Run(true, std::chrono::milliseconds(10));

    if(serverReadyFuture.wait_for(std::chrono::seconds(3)) != std::future_status::ready)
    {
        server.Stop();
        std::filesystem::remove(sourceFile);
        std::cerr << "Server did not start\n";
        return 1;
    }

    std::vector<partData> parts;
    parts.emplace_back(partName("file"), textData("upload.txt"), sourceFile);
    parts.emplace_back(partName("description"), textData("regression"));
    HttpClient client(kPost, endpoint("http://127.0.0.1:" + std::to_string(port) + "/api/upload"), parts);
    const auto& result = client.Run(std::chrono::seconds(2), std::chrono::seconds(3));
    if(uploadedFileFuture.wait_for(std::chrono::seconds(1)) != std::future_status::ready ||
       callbackSawFileFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        server.Stop();
        std::filesystem::remove(sourceFile);
        std::cerr << "Multipart callback was not invoked\n";
        return 1;
    }
    const auto uploadedFile = uploadedFileFuture.get();
    const bool callbackSawFile = callbackSawFileFuture.get();

    server.Stop();
    std::filesystem::remove(sourceFile);

    if(result.nHttpCode != 200 || uploadedFile.empty() || !callbackSawFile ||
       std::filesystem::exists(uploadedFile))
    {
        std::cerr << "Multipart cleanup regression: HTTP " << result.nHttpCode
                  << ", response '" << result.data.Get()
                  << "', callback saw file " << callbackSawFile
                  << ", temp path '" << uploadedFile.string()
                  << "', remains " << std::filesystem::exists(uploadedFile) << "\n";
        return 1;
    }

    return 0;
}
