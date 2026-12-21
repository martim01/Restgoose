#include "restgoose_asyncguard.h"

#include "log.h"
namespace pml::restgoose
{
    AsyncCallbackGuard::AsyncCallbackGuard(AsyncGuard* pOwner) noexcept
            : m_pOwner(pOwner) 
    {

    }

    AsyncCallbackGuard::~AsyncCallbackGuard() noexcept
    {
        if(m_bOwnsRelease && m_pOwner)
        {
            m_pOwner->Release();
        }
    }
    // Allow moving
    AsyncCallbackGuard::AsyncCallbackGuard(AsyncCallbackGuard&& other) noexcept
            : m_pOwner(other.m_pOwner), m_bOwnsRelease(other.m_bOwnsRelease)
    {
        other.m_bOwnsRelease = false;
    }

    AsyncCallbackGuard& AsyncCallbackGuard::operator=(AsyncCallbackGuard&& other) noexcept
    {
        if (this != &other)
        {
            if (m_bOwnsRelease && m_pOwner)
            {
                m_pOwner->Release();
            }
            m_pOwner = other.m_pOwner;
            m_bOwnsRelease = other.m_bOwnsRelease;
            other.m_bOwnsRelease = false;
        }
        return *this;
    }

    AsyncGuard::~AsyncGuard()
    {
        BeginShutdown();
        Wait();
    }

    void AsyncGuard::Wait()
    {
        std::unique_lock lk(m_mutexAsync);
        if(!m_cvAsync.wait_for(lk, m_timeout, [this]() { return m_nActiveAsyncCallbacks == 0; }))
        {
            pml::log::critical("AsyncGuard") << "Restgoose shutdown timed out with "
                << m_nActiveAsyncCallbacks << " queued or running operations; terminating to prevent unsafe destruction";
            std::terminate();
        }
    }
        
    void AsyncGuard::BeginShutdown()
    {
        std::unique_lock lk(m_mutexAsync);
        m_bShuttingDown = true;
        m_cvAsync.notify_all();
    }

    void AsyncGuard::Release()
    {
        std::scoped_lock lk(m_mutexAsync);
        if(m_nActiveAsyncCallbacks > 0)
        {
            --m_nActiveAsyncCallbacks;
        }

        if(IsShuttingDown() && m_nActiveAsyncCallbacks == 0)
        {
            m_cvAsync.notify_all();
        }
    }

    bool AsyncGuard::IsShuttingDown() const
    {
        return m_bShuttingDown.load();
    }

    
    std::shared_ptr<AsyncCallbackGuard> AsyncGuard::Acquire()
    {
        std::scoped_lock lk(m_mutexAsync);
        if(IsShuttingDown())
        {
            return {};
        }

        auto ticket = std::make_shared<AsyncCallbackGuard>(this);
        ++m_nActiveAsyncCallbacks;
        return ticket;
    }
}