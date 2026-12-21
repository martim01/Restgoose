#ifndef PML_RESTGOOSE_ASYNCGUARD_H
#define PML_RESTGOOSE_ASYNCGUARD_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>


namespace pml::restgoose
{
    class AsyncGuard;
    class AsyncCallbackGuard
    {
    private:
        AsyncGuard* m_pOwner;
        bool m_bOwnsRelease{true};

    public:
        explicit AsyncCallbackGuard(AsyncGuard* pOwner) noexcept;
        ~AsyncCallbackGuard() noexcept;
        
        AsyncCallbackGuard(const AsyncCallbackGuard&) = delete;
        AsyncCallbackGuard& operator=(const AsyncCallbackGuard&) = delete;

        AsyncCallbackGuard(AsyncCallbackGuard&& other) noexcept;

        AsyncCallbackGuard& operator=(AsyncCallbackGuard&& other) noexcept;

    };

    class AsyncGuard
    {
        public:
            AsyncGuard()=default;
            ~AsyncGuard();
            
            void BeginShutdown();
            void Wait();
            void Release();
            bool IsShuttingDown() const;

            void SetTimeout(const std::chrono::milliseconds& timeout) { m_timeout = timeout; }

            std::shared_ptr<AsyncCallbackGuard>Acquire();

        private:

            std::mutex m_mutexAsync;
            std::condition_variable m_cvAsync;
            std::atomic_bool m_bShuttingDown{false};
            size_t m_nActiveAsyncCallbacks{0};

            std::chrono::milliseconds m_timeout{35000};
    };
}


#endif // PML_RESTGOOSE_ASYNCGUARD_H