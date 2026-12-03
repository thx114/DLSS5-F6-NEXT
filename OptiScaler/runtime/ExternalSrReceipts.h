#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

struct ID3D12CommandList;

namespace ExternalSrTiming
{
struct Stamp { ID3D12CommandList* list{}; uint64_t generation{}; };
using Batch = std::array<Stamp, 8>;

class Published final
{
    Batch slots_{};
    std::mutex mutex_;
    std::atomic<bool> active_{};
public:
    void Set(unsigned slot, Stamp stamp)
    {
        std::lock_guard lock(mutex_);
        slots_[slot] = stamp;
        active_.store(true, std::memory_order_release);
    }
    void Reset(ID3D12CommandList* list = nullptr)
    {
        if (!active_.load(std::memory_order_acquire)) return;
        std::lock_guard lock(mutex_);
        bool any = false;
        for (auto& stamp : slots_)
        {
            if (!list || stamp.list == list) stamp = {};
            any |= stamp.list != nullptr;
        }
        active_.store(any, std::memory_order_release);
    }
    void Capture(ID3D12CommandList* const* lists, unsigned count, Batch& batch)
    {
        if (!active_.load(std::memory_order_acquire)) return;
        std::lock_guard lock(mutex_);
        for (size_t slot = 0; slot < slots_.size(); ++slot)
            if (slots_[slot].list)
                for (unsigned index = 0; index < count; ++index)
                    if (slots_[slot].list == lists[index]) { batch[slot] = slots_[slot]; break; }
    }
};
}
