// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <runtime/ModuleLifetime.h>

// Shutdown-safe deferred retirement queue replacing detached sleep threads.
// Objects are destroyed only on live Present/collection boundaries after their
// grace period expires, never from detached threads racing DLL unload or CRT exit.
namespace DeferredDestroy
{
namespace detail
{
struct Entry
{
    struct Box
    {
        virtual ~Box() = default;
    };

    template <typename T> struct TypedBox final : Box
    {
        std::unique_ptr<T> ptr;
        explicit TypedBox(std::unique_ptr<T> p) noexcept : ptr(std::move(p)) {}
    };

    std::unique_ptr<Box> box;
    uint64_t readyTickMs = 0;
};

struct Queue
{
    static constexpr size_t MaxQueued = 256;
    std::mutex mutex;
    std::vector<Entry> entries;
    std::atomic<size_t> pending { 0 };
};

inline Queue& Store() noexcept
{
    // Intentionally immortal: survives process teardown without static-destructor order hazards.
    static auto* const store = new Queue();
    return *store;
}
} // namespace detail

template <typename T> inline void Enqueue(std::unique_ptr<T> ptr, uint64_t delayMs = 2000) noexcept
{
    if (!ptr)
        return;

    // During process exit or DLL_PROCESS_DETACH, retain rather than destroying
    // COM/driver features against torn-down drivers.
    if (ModuleLifetime::processExitRequested.load(std::memory_order_acquire) ||
        ModuleLifetime::detaching.load(std::memory_order_acquire))
    {
        (void) ptr.release();
        return;
    }

    try
    {
        auto box = std::make_unique<detail::Entry::TypedBox<T>>(std::move(ptr));
        const uint64_t readyAt = GetTickCount64() + delayMs;
        std::vector<detail::Entry> overflow;
        {
            auto& q = detail::Store();
            std::lock_guard lock(q.mutex);
            q.entries.push_back(detail::Entry { std::move(box), readyAt });
            if (q.entries.size() > detail::Queue::MaxQueued)
            {
                const uint64_t now = GetTickCount64();
                auto it = q.entries.begin();
                while (it != q.entries.end() && q.entries.size() > detail::Queue::MaxQueued)
                {
                    if (now >= it->readyTickMs)
                    {
                        overflow.push_back(std::move(*it));
                        it = q.entries.erase(it);
                    }
                    else
                    {
                        ++it;
                    }
                }
            }
            q.pending.store(q.entries.size(), std::memory_order_release);
        }
        // Destroy any expired overflow entries outside the queue lock.
        overflow.clear();
    }
    catch (...)
    {
        // Allocation failure on retirement path: drop safely rather than throwing across hooks.
    }
}

inline size_t Collect(uint64_t nowTickMs = 0) noexcept
{
    auto& q = detail::Store();
    if (q.pending.load(std::memory_order_acquire) == 0)
        return 0;

    if (!ModuleLifetime::CleanupAllowed())
        return 0;

    const uint64_t now = nowTickMs ? nowTickMs : GetTickCount64();
    std::vector<detail::Entry> ready;
    try
    {
        std::unique_lock lock(q.mutex, std::try_to_lock);
        if (!lock)
            return 0;

        auto it = q.entries.begin();
        while (it != q.entries.end())
        {
            if (now >= it->readyTickMs)
            {
                ready.push_back(std::move(*it));
                it = q.entries.erase(it);
            }
            else
            {
                ++it;
            }
        }
        q.pending.store(q.entries.size(), std::memory_order_release);
    }
    catch (...)
    {
        return 0;
    }

    const size_t destroyed = ready.size();
    ready.clear(); // Destructors execute outside the mutex.
    return destroyed;
}

inline size_t PendingCount() noexcept
{
    return detail::Store().pending.load(std::memory_order_acquire);
}
} // namespace DeferredDestroy
