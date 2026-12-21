#include "httpclient.h"
#include "rgutils.h"

#include <atomic>
#include <future>
#include <iostream>
#include <thread>
#include <vector>

int main(int argc, char** argv)
{
    using namespace pml::restgoose;
    if(argc != 6 && argc != 7)
    {
        std::cerr << "Usage: proxy_client target proxy exclusion ca body\n";
        return 2;
    }
    const endpoint proxy(argv[2]);
    const endpoint testProxy("http://127.0.0.1:1");
    if(is_proxy_needed(endpoint("https://example.com/api"), testProxy, {endpoint("example.com")}) ||
       is_proxy_needed(endpoint("https://example.com/api"), testProxy, {endpoint("https://example.com/#")}) ||
       is_proxy_needed(endpoint("https://sub.example.com/api"), testProxy, {endpoint("*.example.com")}) ||
       is_proxy_needed(endpoint("https://example.com/api"), endpoint(""), {}) ||
       !is_proxy_needed(endpoint("https://other.example/api"), testProxy, {endpoint("example.com")}))
    {
        std::cerr << "Proxy exclusion matching failed\n";
        return 3;
    }
    const std::string body(argv[5]);
    const std::string mode = argc == 7 ? argv[6] : "";
    const httpMethod method = mode == "head" ? httpMethod("HEAD") :
                              (body.empty() ? kGet : kPost);
    HttpClient client(method, endpoint(argv[1]), textData(body),
                      headerValue("text/plain"),
                      {{headerName("aUtHoRiZaTiOn"), headerValue("Bearer origin-only")},
                       {headerName("cOoKiE"), headerValue("session=origin-only")},
                       {headerName("Cookie2"), headerValue("legacy=origin-only")},
                       {headerName("X-Trace"), headerValue("custom-origin-only")},
                       {headerName("pRoXy-AuThOrIzAtIoN"), headerValue("Basic proxy-only")}});
    if(mode == "never")
    {
        client.SetRedirectPolicy(RedirectPolicy::kNever);
    }
    else if(mode == "safe" || mode == "repeat" || mode == "head")
    {
        client.SetRedirectPolicy(RedirectPolicy::kCrossOriginSafe);
    }
    client.UseProxy(proxy, std::string(argv[3]).empty() ? std::set<endpoint>{} :
                    std::set<endpoint>{endpoint(argv[3])});
    if(std::string(argv[4]) == "ignore")
    {
        client.IgnoreSSLErrors(true);
    }
    else if(std::string(argv[4]).empty() == false && !client.SetCertificateAuthority(argv[4]))
    {
        std::cerr << "Could not load test CA\n";
        return 4;
    }
    if(argc == 7 && std::string(argv[6]) == "busy")
    {
        const auto* previousResponse = &client.Run(std::chrono::milliseconds(2000), std::chrono::milliseconds(4000));
        if(previousResponse->nHttpCode != 200)
        {
            return 6;
        }

        std::promise<void> requestActive;
        std::promise<void> releaseRequest;
        auto releaseFuture = releaseRequest.get_future().share();
        std::atomic<bool> signalled{false};
        client.SetUploadProgressCallback([&](unsigned long, unsigned long)
        {
            if(!signalled.exchange(true))
            {
                requestActive.set_value();
                releaseFuture.wait();
            }
        });
        std::promise<clientResponse> completed;
        auto completedFuture = completed.get_future();
        if(!client.Run([&](const clientResponse& response, unsigned int) { completed.set_value(response); }, 1,
                       std::chrono::milliseconds(2000), std::chrono::milliseconds(4000)))
        {
            return 7;
        }
        if(requestActive.get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        {
            releaseRequest.set_value();
            completedFuture.wait();
            return 8;
        }

        std::atomic<bool> busyCorrect{true};
        std::vector<std::thread> callers;
        for(unsigned int index = 0; index < 4; ++index)
        {
            callers.emplace_back([&]
            {
                for(unsigned int attempt = 0; attempt < 100; ++attempt)
                {
                    const auto& busyResponse = client.Run();
                    if(&busyResponse == previousResponse || busyResponse.nHttpCode != clientResponse::kErrorSetup)
                    {
                        busyCorrect = false;
                    }
                }
            });
        }
        for(auto& caller : callers)
        {
            caller.join();
        }
        releaseRequest.set_value();
        auto response = completedFuture.get();
        if(!busyCorrect || response.nHttpCode != 200 || response.data.Get() != "ok")
        {
            return 9;
        }

        std::promise<clientResponse> cancelled;
        auto cancelledFuture = cancelled.get_future();
        if(!client.Run([&](const clientResponse& result, unsigned int, const std::string&) { cancelled.set_value(result); },
                       2, "cancelled", std::chrono::milliseconds(2000), std::chrono::milliseconds(4000), std::chrono::milliseconds(200)))
        {
            return 10;
        }
        client.Cancel();
        if(cancelledFuture.get().nHttpCode != clientResponse::kUserCancelled)
        {
            return 11;
        }
        std::cout << "busy regression passed\n";
        return 0;
    }
    const auto& response = client.Run(std::chrono::milliseconds(2000), std::chrono::milliseconds(4000));
    if(mode == "repeat" && response.nHttpCode == 200)
    {
        client.Run(std::chrono::milliseconds(2000), std::chrono::milliseconds(4000));
    }
    if(response.mHeaders.count(headerName("X-Old")) != 0)
    {
        std::cerr << "Response headers leaked across redirects\n";
        return 5;
    }
    std::cout << response.nHttpCode << "\n" << response.data.Get() << "\n";
}
