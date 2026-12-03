#pragma once
#include "HookOwnership.h"
#include <array>
#include <vector>

namespace HookOwnership {
// Each actual method implementation has its own detour and original. Indexed
// thunks avoid routing a proxy method through another device's trampoline.
template<class Function, size_t Capacity = 8> class MethodHooks final {
    std::array<Own::Slot, Capacity> slots;
public:
    static constexpr size_t capacity = Capacity;
    template<class Observer = void>
    class Call final {
        Own::Slot* slot = nullptr;
        Function original = nullptr;
        template<bool Entering, class Work> static void RunObserved(Work work) noexcept {
            if constexpr (requires { typename Observer::MethodReaderLockSample; }) {
                typename Observer::MethodReaderLockSample sample(Entering);
                work(sample);
            }
            else {
                struct NoSample { void Acquired() noexcept {} } sample;
                work(sample);
            }
        }
    public:
        explicit Call(Own::Slot& value) noexcept : slot(&value) {
            RunObserved<true>([&](auto& sample) noexcept {
                const auto prev = value.readers.fetch_add(1, std::memory_order_acquire);
                if ((prev & Own::Slot::BusyBit) == 0) {
                    original = reinterpret_cast<Function>(value.publishedOriginal.load(std::memory_order_acquire));
                    sample.Acquired();
                    return;
                }
                value.readers.fetch_sub(1, std::memory_order_release);
                std::lock_guard lock(Own::PublicationMutex);
                sample.Acquired();
                original = reinterpret_cast<Function>(value.publishedOriginal.load(std::memory_order_acquire));
                value.readers.fetch_add(1, std::memory_order_acquire);
            });
        }
        ~Call() {
            RunObserved<false>([&](auto& sample) noexcept {
                slot->readers.fetch_sub(1, std::memory_order_release);
                sample.Acquired();
            });
        }
        Call(const Call&) = delete;
        Call& operator=(const Call&) = delete;
        Function Get() const noexcept { return original; }
    };
    template<class Observer = void> Call<Observer> Acquire(size_t index) noexcept { return Call<Observer>(slots[index]); }
    Function Original(size_t index) noexcept {
        std::lock_guard lock(Own::PublicationMutex);
        return Own::Original<Function>(slots[index]);
    }
    size_t Find(PVOID entry) const noexcept {
        std::lock_guard lock(Own::PublicationMutex);
        const auto canonical = entry ? DetourCodeFromPointer(entry, nullptr) : nullptr;
        for (size_t i = 0; i < Capacity; ++i) {
            const auto& slot = slots[i];
            if (slot.live && slot.transaction && slot.detachReady &&
                (slot.entry == entry || slot.detachReceipt.entry == entry ||
                 slot.detachReceipt.entry == canonical || slot.hook == canonical)) return i;
        }
        return Capacity;
    }
    bool Covers(PVOID entry) const noexcept { return Find(entry) != Capacity; }
    LONG Add(Own::Batch& batch, PVOID entry, const std::array<Function, Capacity>& thunks) noexcept {
        std::lock_guard lock(Own::PublicationMutex);
        if (!entry) return batch.Fail(ERROR_INVALID_PARAMETER);
        if (Covers(entry)) return NO_ERROR;
        for (size_t i = 0; i < Capacity; ++i) if (!slots[i].live && !slots[i].executed) {
            auto& slot = slots[i];
            return batch.Add(slot, &slot.transaction, nullptr, entry, reinterpret_cast<PVOID>(thunks[i]));
        }
        return batch.Fail(ERROR_NOT_ENOUGH_MEMORY);
    }
    void AppendSlots(std::vector<Own::Slot*>& output) noexcept {
        std::lock_guard lock(Own::PublicationMutex);
        for (auto& slot : slots) if (slot.live) output.push_back(&slot);
    }
};
}
