#pragma once
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>

namespace DlssNr::VkNrRecordings
{
struct Entry { VkCommandBuffer command; uint64_t serial; VkCommandPool pool; bool oneTime, scratch, submitted; };
inline std::array<Entry, 64> entries {};
inline unsigned count {};
inline uint64_t sequence {};
inline std::mutex mutex;
inline std::atomic<uint64_t> pending {};
inline std::atomic<bool> observing {};

inline uint64_t Track(VkCommandBuffer command, VkCommandPool pool, bool oneTime, bool scratch)
{
    std::lock_guard lock(mutex);
    const auto end = entries.begin() + count;
    const auto found = std::find_if(entries.begin(), end, [&](Entry entry) { return entry.command == command; });
    if (found != end) { found->scratch |= scratch; return found->serial; }
    if (count == entries.size()) return 0;
    entries[count++] = {command, ++sequence, pool, oneTime, scratch, false};
    pending.store(sequence, std::memory_order_release);
    return sequence;
}

inline void DropLocked(VkCommandBuffer command, uint64_t through, bool submission = false)
{
    for (unsigned index = 0; index < count; ++index)
        if (entries[index].command == command && entries[index].serial <= through)
        {
            if (submission)
            {
                entries[index].submitted = true;
                if (!entries[index].oneTime || entries[index].scratch) return;
            }
            entries[index] = entries[--count];
            if (!count) pending.store(0, std::memory_order_release);
            return;
        }
}

inline void DiscardPool(VkCommandPool pool, uint64_t through)
{
    if (!through || !pool) return;
    std::lock_guard lock(mutex);
    for (unsigned index = count; index > 0; --index)
        if (entries[index - 1].pool == pool) DropLocked(entries[index - 1].command, through);
}

inline bool Closed(uint64_t serial)
{
    std::lock_guard lock(mutex);
    return std::none_of(entries.begin(), entries.begin() + count, [&](Entry entry) { return entry.serial == serial; });
}

inline void Discard(uint32_t size, const VkCommandBuffer* commands, uint64_t through)
{
    if (!through || !commands) return;
    std::lock_guard lock(mutex);
    for (uint32_t index = 0; index < size; ++index) DropLocked(commands[index], through);
}

template<class Submit> VkResult Submitted(VkResult result, uint64_t through, uint32_t size, const Submit* batches)
{
    if (through && result == VK_SUCCESS && batches)
    {
        std::lock_guard lock(mutex);
        for (uint32_t index = 0; count && index < size; ++index)
        {
            const auto& batch = batches[index];
            if constexpr (requires { batch.pCommandBuffers; })
            {
                for (uint32_t item = 0; count && item < batch.commandBufferCount; ++item) DropLocked(batch.pCommandBuffers[item], through, true);
            }
            else
            {
                for (uint32_t item = 0; count && item < batch.commandBufferInfoCount; ++item) DropLocked(batch.pCommandBufferInfos[item].commandBuffer, through, true);
            }
        }
    }
    return result;
}

inline uint64_t Cutoff() { return pending.load(std::memory_order_acquire); }
inline bool CanDrain()
{
    std::lock_guard lock(mutex);
    return std::all_of(entries.begin(), entries.begin() + count, [](Entry entry) { return entry.submitted && entry.oneTime; });
}
inline void ForgetDevice()
{
    std::lock_guard lock(mutex);
    count = 0;
    pending.store(0, std::memory_order_release);
}
}
