// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <wrl/client.h>

#include <climits>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace framegen
{
template <typename ResourceT>
struct RetiredCopyEntry
{
    Microsoft::WRL::ComPtr<ResourceT> resource;
    unsigned int slot = UINT_MAX;
    uint64_t fenceValue = 0;
    bool submitted = false;
};

// Holds replaced FG staging copies until the exact owning UI command list slot
// executes and signals its real fence value, or until full teardown / device exit.
// Container capacity is reserved before taking COM ownership so OOM retains
// the raw pointer instead of releasing an unretired GPU resource.
template <typename ResourceT, size_t MaxSlots = 4, typename AllocT = std::allocator<RetiredCopyEntry<ResourceT>>>
class RetiredCopyQueue
{
  public:
    using Entry = RetiredCopyEntry<ResourceT>;
    using EntryAllocator = typename std::allocator_traits<AllocT>::template rebind_alloc<Entry>;

    RetiredCopyQueue() = default;
    explicit RetiredCopyQueue(const AllocT& alloc) : _entries(EntryAllocator(alloc)) {}

    void Retire(ResourceT* oldResource, unsigned int ownerSlot, bool slotOpen, uint64_t lastSignaledFence,
                uint64_t slotFence) noexcept
    {
        if (oldResource == nullptr)
            return;

        try
        {
            _entries.reserve(_entries.size() + 1);
        }
        catch (...)
        {
            // Keep raw COM reference intact on OOM rather than releasing an unretired GPU resource.
            return;
        }

        auto& entry = _entries.emplace_back();
        entry.resource.Attach(oldResource);
        if (ownerSlot < MaxSlots)
        {
            entry.slot = ownerSlot;
            if (slotOpen)
            {
                entry.submitted = false;
                entry.fenceValue = 0;
            }
            else if (lastSignaledFence != 0 && lastSignaledFence != UINT64_MAX && lastSignaledFence == slotFence)
            {
                entry.submitted = true;
                entry.fenceValue = lastSignaledFence;
            }
            else
            {
                entry.submitted = false;
                entry.fenceValue = 0;
            }
        }
        else
        {
            entry.slot = UINT_MAX;
            entry.submitted = false;
            entry.fenceValue = 0;
        }
    }

    void ObserveSlotSubmitted(unsigned int slot, uint64_t signaledFenceValue) noexcept
    {
        if (slot >= MaxSlots || signaledFenceValue == 0 || signaledFenceValue == UINT64_MAX)
            return;

        for (auto& entry : _entries)
        {
            if (!entry.submitted && entry.slot == slot)
            {
                entry.submitted = true;
                entry.fenceValue = signaledFenceValue;
            }
        }
    }

    void Collect(uint64_t completedFenceValue) noexcept
    {
        if (_entries.empty() || completedFenceValue == UINT64_MAX)
            return;

        for (auto it = _entries.begin(); it != _entries.end();)
        {
            if (it->submitted && it->fenceValue != 0 && completedFenceValue >= it->fenceValue)
                it = _entries.erase(it);
            else
                ++it;
        }
    }

    void QuarantineDetachAll() noexcept
    {
        for (auto& entry : _entries)
            entry.resource.Detach();
        _entries.clear();
    }

    void Clear() noexcept { _entries.clear(); }
    size_t Size() const noexcept { return _entries.size(); }
    bool Empty() const noexcept { return _entries.empty(); }

  private:
    std::vector<Entry, EntryAllocator> _entries;
};
} // namespace framegen
