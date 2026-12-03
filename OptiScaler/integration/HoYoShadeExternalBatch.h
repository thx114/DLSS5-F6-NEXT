#pragma once
#include "HoYoShadeExternalIdentity.h"
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>

namespace HoYoShade::ExternalBatch
{
enum class Progress { Pending, Complete, Lost };
struct CpuFenceWait
{
    unsigned calls = 0;
    double wallMs = 0.0;

    static DWORD Wait(HANDLE event, DWORD timeoutMs, CpuFenceWait* sample) noexcept
    {
        if (!sample || !timeoutMs) return WaitForSingleObject(event, timeoutMs);
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const auto result = WaitForSingleObject(event, timeoutMs);
        sample->wallMs += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        ++sample->calls;
        return result;
    }
};
// A Reset closes the executable generation. Execute can return on another
// thread after Reset, so reserve the generation before entering the driver.
class Recording final
{
    using Fence = Microsoft::WRL::ComPtr<ID3D12Fence>;
    struct Tail
    {
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
        Fence fence;
        UINT64 value = 0;
    };
    std::array<Tail, 4> tails_{};
    std::array<std::shared_ptr<void>, 4> keepAlives_{};
    mutable std::mutex mutex_;
    // Serialize standalone Recording::Begin/Submitted when used directly outside Monitor.
    std::mutex submitOrder_;
    Fence prepared_;
    UINT64 preparedValue_ = 0;
    unsigned submitting_ = 0;
    std::atomic<bool> closed_{};
    bool lost_ = false;
    bool timingAmbiguous_ = false;
    ID3D12CommandList *const list_; // The list-owned state observer closes this generation on destruction.
    const void *const writableDomain_;

    bool RecordTailLocked(ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value) noexcept
    {
        if (!queue || !fence) return false;
        Tail *tail = nullptr;
        for (auto &entry : tails_)
        {
            if (entry.queue.Get() == queue) { tail = &entry; break; }
            if (!entry.queue && !tail) tail = &entry;
        }
        if (!tail) return false;
        tail->queue = queue;
        tail->fence = fence;
        tail->value = value;
        return true;
    }
  public:
    explicit Recording(ID3D12CommandList *list, const void *writableDomain = nullptr)
        : list_(list), writableDomain_(writableDomain)
    {
    }
    ID3D12CommandList *List() const noexcept { return list_; }
    const void *WritableDomain() const noexcept { return writableDomain_; }
    struct FenceObservation
    {
        uintptr_t queue = 0, fence = 0;
        UINT64 target = 0, completed = 0;
    };
    struct Observation
    {
        uintptr_t list = 0;
        unsigned submitting = 0;
        bool closed = false, lost = false;
        FenceObservation preparation;
        std::array<FenceObservation, 4> tails{};
    };
    bool TryObserve(Observation &out) const noexcept
    {
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return false;
        out = {};
        out.list = reinterpret_cast<uintptr_t>(list_);
        out.submitting = submitting_;
        out.closed = closed_.load(std::memory_order_relaxed);
        out.lost = lost_;
        if (prepared_) out.preparation = {0, reinterpret_cast<uintptr_t>(prepared_.Get()), preparedValue_, prepared_->GetCompletedValue()};
        for (size_t index = 0; index < tails_.size(); ++index)
        {
            const auto &tail = tails_[index];
            if (tail.fence) out.tails[index] = {reinterpret_cast<uintptr_t>(tail.queue.Get()), reinterpret_cast<uintptr_t>(tail.fence.Get()), tail.value, tail.fence->GetCompletedValue()};
        }
        return true;
    }
    void Quarantine() noexcept
    {
        std::lock_guard lock(mutex_);
        lost_ = true;
    }
    void Prepared(ID3D12Fence *fence, UINT64 value) noexcept
    {
        std::lock_guard lock(mutex_);
        prepared_ = fence;
        preparedValue_ = value;
    }
    bool BeginManaged(ID3D12CommandQueue *queue, unsigned matches, Fence &outPrepared, UINT64 &outPreparedValue) noexcept
    {
        outPrepared.Reset();
        outPreparedValue = 0;
        if (!matches) return false;
        std::lock_guard lock(mutex_);
        if (closed_.load(std::memory_order_relaxed))
            return false;
        timingAmbiguous_ |= matches > 1 || bool(tails_.front().queue);
        if (!queue || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
            !prepared_ || prepared_->GetCompletedValue() == UINT64_MAX)
        {
            lost_ = true;
        }
        else
        {
            const auto done = prepared_->GetCompletedValue();
            if (done < preparedValue_)
            {
                outPrepared = prepared_;
                outPreparedValue = preparedValue_;
            }
        }
        ++submitting_;
        return true;
    }
    void RecordSubmittedManaged(ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value) noexcept
    {
        std::lock_guard lock(mutex_);
        if (!submitting_)
        {
            lost_ = true;
            return;
        }
        --submitting_;
        if (!RecordTailLocked(queue, fence, value))
            lost_ = true;
    }
    void AbortManaged() noexcept
    {
        std::lock_guard lock(mutex_);
        if (submitting_) --submitting_;
        lost_ = true;
    }
    bool Begin(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists) noexcept
    {
        if (!lists || closed_.load(std::memory_order_acquire))
            return false;
        unsigned matches = 0;
        for (UINT i = 0; i < count; ++i)
            if ((lists[i] == list_ || ExternalIdentity::Resolve<ID3D12GraphicsCommandList>(lists[i]).Get() == list_) &&
                ++matches == 2)
                break;
        if (!matches) return false;
        submitOrder_.lock();
        std::lock_guard lock(mutex_);
        if (closed_.load(std::memory_order_relaxed))
        {
            submitOrder_.unlock();
            return false;
        }
        timingAmbiguous_ |= matches > 1 || bool(tails_.front().queue);
        if (!prepared_ || prepared_->GetCompletedValue() == UINT64_MAX)
            lost_ = true;
        if (prepared_ && prepared_->GetCompletedValue() < preparedValue_ &&
            (!queue || FAILED(queue->Wait(prepared_.Get(), preparedValue_))))
            lost_ = true;
        ++submitting_;
        return true;
    }
    void Submitted(ID3D12CommandQueue *queue) noexcept
    {
        std::lock_guard lock(mutex_);
        if (!submitting_)
        {
            lost_ = true;
            return;
        }
        std::lock_guard order(submitOrder_, std::adopt_lock);
        --submitting_;
        if (!queue || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
        {
            lost_ = true;
            return;
        }
        Tail *tail = nullptr;
        for (auto &entry : tails_)
        {
            if (entry.queue.Get() == queue)
            {
                tail = &entry;
                break;
            }
            if (!entry.queue && !tail)
                tail = &entry;
        }
        if (!tail)
        {
            lost_ = true;
            return;
        }
        if (!tail->queue)
        {
            Microsoft::WRL::ComPtr<ID3D12Device> device;
            if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) ||
                FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&tail->fence))))
            {
                lost_ = true;
                return;
            }
            tail->queue = queue;
        }
        if (tail->value == UINT64_MAX - 1 || FAILED(queue->Signal(tail->fence.Get(), ++tail->value)))
            lost_ = true;
    }
    void Reset(ID3D12CommandList *list) noexcept
    {
        if (list != list_)
            return;
        std::lock_guard lock(mutex_);
        closed_.store(true, std::memory_order_release);
    }
    bool Executed() const noexcept
    {
        std::lock_guard lock(mutex_);
        return !lost_ && bool(tails_[0].queue);
    }
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> TimingQueue(bool requireRetired, bool *pending = nullptr) const noexcept
    {
        if (pending) *pending = false;
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock.owns_lock() || submitting_) {
            if (pending) *pending = true;
            return {};
        }
        const auto &tail = tails_.front();
        if (lost_ || timingAmbiguous_) return {};
        if (requireRetired && !closed_.load(std::memory_order_relaxed)) {
            if (pending) *pending = true;
            return {};
        }
        if (!tail.queue) return {};
        const auto completed = tail.fence->GetCompletedValue();
        if (completed == UINT64_MAX) return {};
        if (requireRetired && completed < tail.value) {
            if (pending) *pending = true;
            return {};
        }
        return tail.queue;
    }
    bool KeepAlive(const std::shared_ptr<void> &owner) noexcept
    {
        if (!owner) return false;
        try
        {
            std::lock_guard lock(mutex_);
            for (auto &slot : keepAlives_)
                if (!slot)
                {
                    slot = owner;
                    return true;
                }
            return false;
        }
        catch (...)
        {
            return false;
        }
    }
    Progress GpuState() const noexcept
    {
        std::lock_guard lock(mutex_);
        if (lost_) return Progress::Lost;
        if (submitting_) return Progress::Pending;
        if (!closed_.load(std::memory_order_relaxed) && !tails_.front().queue)
            return Progress::Pending;
        if (prepared_)
        {
            const auto done = prepared_->GetCompletedValue();
            if (done == UINT64_MAX) return Progress::Lost;
            if (done < preparedValue_) return Progress::Pending;
        }
        for (const auto &tail : tails_)
            if (tail.queue)
            {
                const auto done = tail.fence ? tail.fence->GetCompletedValue() : UINT64_MAX;
                if (done == UINT64_MAX) return Progress::Lost;
                if (done < tail.value) return Progress::Pending;
            }
        return Progress::Complete;
    }
    bool GpuIdle() const noexcept { return GpuState() == Progress::Complete; }
    bool WaitForGpuIdle(DWORD timeoutMs, CpuFenceWait* wait = nullptr) noexcept
    {
        struct WaitTarget { Fence fence; UINT64 value = 0; };
        std::array<WaitTarget, 5> pending{};
        size_t count = 0;
        {
            std::lock_guard lock(mutex_);
            if (lost_ || submitting_ || !tails_.front().queue)
                return false;
            if (prepared_)
            {
                const auto done = prepared_->GetCompletedValue();
                if (done == UINT64_MAX) return false;
                if (done < preparedValue_) pending[count++] = {prepared_, preparedValue_};
            }
            for (const auto &tail : tails_)
                if (tail.queue)
                {
                    const auto done = tail.fence ? tail.fence->GetCompletedValue() : UINT64_MAX;
                    if (done == UINT64_MAX) return false;
                    if (done < tail.value && count < pending.size()) pending[count++] = {tail.fence, tail.value};
                }
        }
        if (!count) return true;
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ev) return false;
        const auto start = GetTickCount64();
        bool ok = true;
        for (size_t i = 0; i < count; ++i)
        {
            const auto elapsed = GetTickCount64() - start;
            const DWORD remain = elapsed >= timeoutMs ? 0 : static_cast<DWORD>(timeoutMs - elapsed);
            ResetEvent(ev);
            if (FAILED(pending[i].fence->SetEventOnCompletion(pending[i].value, ev)) ||
                CpuFenceWait::Wait(ev, remain, wait) != WAIT_OBJECT_0)
            {
                ok = false;
                break;
            }
        }
        CloseHandle(ev);
        return ok && GpuIdle();
    }
    Progress State(bool *noMoreSubmissions = nullptr) const noexcept
    {
        std::lock_guard lock(mutex_);
        const bool sealed = closed_.load(std::memory_order_relaxed) && !submitting_;
        if (noMoreSubmissions) *noMoreSubmissions = sealed;
        if (lost_) return Progress::Lost;
        bool pending = !sealed;
        if (prepared_)
        {
            const auto done = prepared_->GetCompletedValue();
            if (done == UINT64_MAX) return Progress::Lost;
            pending |= done < preparedValue_;
        }
        for (const auto &tail : tails_)
            if (tail.queue)
            {
                const auto done = tail.fence->GetCompletedValue();
                if (done == UINT64_MAX) return Progress::Lost;
                pending |= done < tail.value;
            }
        return pending ? Progress::Pending : Progress::Complete;
    }
    bool Complete() const noexcept { return State() == Progress::Complete; }
    bool Closed() const noexcept { return closed_.load(std::memory_order_acquire); }
};

using Use = std::shared_ptr<Recording>;
class Monitor;

class Submission final
{
    friend class Monitor;
    static constexpr size_t Capacity = 8;
    Monitor *monitor_ = nullptr;
    std::unique_lock<std::mutex> orderLock_;
    std::array<Use, Capacity> recordings_{};
    size_t count_ = 0;
  public:
    Submission() = default;
    Submission(Submission &&other) noexcept
        : monitor_(std::exchange(other.monitor_, nullptr)),
          orderLock_(std::move(other.orderLock_)),
          recordings_(std::move(other.recordings_)),
          count_(std::exchange(other.count_, 0))
    {
    }
    Submission &operator=(Submission &&other) noexcept
    {
        if (this != &other)
        {
            if (monitor_ && count_) Submitted(nullptr);
            monitor_ = std::exchange(other.monitor_, nullptr);
            orderLock_ = std::move(other.orderLock_);
            recordings_ = std::move(other.recordings_);
            count_ = std::exchange(other.count_, 0);
        }
        return *this;
    }
    Submission(const Submission &) = delete;
    Submission &operator=(const Submission &) = delete;
    ~Submission()
    {
        if (monitor_ && count_)
            Submitted(nullptr);
    }
    explicit operator bool() const noexcept { return count_ != 0; }
    size_t Count() const noexcept { return count_; }
    bool Contains(const Use &use) const noexcept
    {
        for (size_t i = 0; i < count_; ++i)
            if (recordings_[i] == use) return true;
        return false;
    }
    bool Complete() const noexcept
    {
        if (!count_) return false;
        for (size_t i = 0; i < count_; ++i)
            if (!recordings_[i] || !recordings_[i]->Complete()) return false;
        return true;
    }
    bool GpuIdle() const noexcept
    {
        if (!count_) return false;
        for (size_t i = 0; i < count_; ++i)
            if (!recordings_[i] || !recordings_[i]->GpuIdle()) return false;
        return true;
    }
    inline void Submitted(ID3D12CommandQueue *queue) noexcept;
};

class Monitor final
{
    friend class Submission;
    static constexpr size_t Capacity = 8;
    struct SharedTail
    {
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        UINT64 value = 0;
    };
    // Lock order: submitOrder_ -> mutex_ -> recording.mutex_.
    // Never acquire submitOrder_ inside Arm or Reset.
    std::mutex submitOrder_;
    mutable std::mutex mutex_;
    std::array<Use, Capacity> active_{};
    std::array<SharedTail, Capacity> sharedTails_{};
    std::atomic<bool> watching_{};
    bool poisoned_ = false;

    static unsigned MatchCount(ID3D12CommandList *target, UINT count, ID3D12CommandList *const *lists,
                               std::array<ID3D12GraphicsCommandList *, 64> &resolved,
                               std::array<bool, 64> &hasResolved) noexcept
    {
        unsigned matches = 0;
        for (UINT j = 0; j < count; ++j)
        {
            ID3D12CommandList *item = lists[j];
            if (item == target)
            {
                if (++matches == 2) break;
                continue;
            }
            ID3D12GraphicsCommandList *canon = nullptr;
            if (j < resolved.size())
            {
                if (!hasResolved[j])
                {
                    resolved[j] = ExternalIdentity::Resolve<ID3D12GraphicsCommandList>(item).Get();
                    hasResolved[j] = true;
                }
                canon = resolved[j];
            }
            else
            {
                canon = ExternalIdentity::Resolve<ID3D12GraphicsCommandList>(item).Get();
            }
            if (canon == target && ++matches == 2)
                break;
        }
        return matches;
    }

    void Refresh()
    {
        bool any = false;
        for (auto &slot : active_)
        {
            if (!slot) continue;
            if (slot->Closed())
            {
                bool sealed = false;
                const auto progress = slot->State(&sealed);
                if (sealed && progress != Progress::Pending)
                {
                    poisoned_ |= progress == Progress::Lost;
                    slot.reset();
                    continue;
                }
            }
            any = true;
        }
        watching_.store(any, std::memory_order_release);
    }

    void EndSubmission(Submission &sub, ID3D12CommandQueue *queue) noexcept
    {
        if (!sub.count_)
        {
            sub.monitor_ = nullptr;
            if (sub.orderLock_.owns_lock()) sub.orderLock_.unlock();
            return;
        }
        Microsoft::WRL::ComPtr<ID3D12Fence> signalFence;
        UINT64 signalValue = 0;
        bool signaled = false;
        if (queue && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT)
        {
            std::lock_guard lock(mutex_);
            SharedTail *tail = nullptr;
            for (auto &entry : sharedTails_)
            {
                if (entry.queue.Get() == queue) { tail = &entry; break; }
                if (!entry.queue && !tail) tail = &entry;
            }
            if (!tail)
            {
                for (auto &entry : sharedTails_)
                {
                    if (entry.queue && entry.fence)
                    {
                        const auto done = entry.fence->GetCompletedValue();
                        if (done != UINT64_MAX && done >= entry.value)
                        {
                            entry = {};
                            tail = &entry;
                            break;
                        }
                    }
                }
            }
            if (tail)
            {
                if (!tail->queue)
                {
                    Microsoft::WRL::ComPtr<ID3D12Device> device;
                    if (SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device))) &&
                        SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&tail->fence))))
                    {
                        tail->queue = queue;
                        tail->value = 0;
                    }
                }
                if (tail->queue && tail->fence && tail->value < UINT64_MAX - 1 &&
                    SUCCEEDED(queue->Signal(tail->fence.Get(), ++tail->value)))
                {
                    signalFence = tail->fence;
                    signalValue = tail->value;
                    signaled = true;
                }
                else
                {
                    poisoned_ = true;
                }
            }
            else
            {
                poisoned_ = true;
            }
        }
        for (size_t i = 0; i < sub.count_; ++i)
        {
            const auto &rec = sub.recordings_[i];
            if (!rec) continue;
            if (signaled)
                rec->RecordSubmittedManaged(queue, signalFence.Get(), signalValue);
            else
                rec->AbortManaged();
        }
        {
            std::lock_guard lock(mutex_);
            if (!signaled) poisoned_ = true;
            Refresh();
        }
        sub.monitor_ = nullptr;
        if (sub.orderLock_.owns_lock())
            sub.orderLock_.unlock();
    }

  public:
    bool Arm(const Use &use)
    {
        std::lock_guard lock(mutex_);
        Refresh();
        if (poisoned_ || !use)
            return false;
        for (const auto &slot : active_)
            if (slot && (slot->WritableDomain() == use->WritableDomain() || slot->List() == use->List()))
                return false;
        for (auto &slot : active_)
        {
            if (!slot)
            {
                slot = use;
                watching_.store(true, std::memory_order_release);
                return true;
            }
        }
        return false;
    }
    Submission Begin(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists)
    {
        if (!watching_.load(std::memory_order_acquire) || !lists || !count)
            return {};
        {
            std::array<Use, Capacity> snapshot{};
            size_t n = 0;
            {
                std::lock_guard lock(mutex_);
                Refresh();
                if (!watching_.load(std::memory_order_relaxed)) return {};
                for (const auto &slot : active_)
                    if (slot && !slot->Closed()) snapshot[n++] = slot;
            }
            if (!n) return {};
            std::array<ID3D12GraphicsCommandList *, 64> resolved{};
            std::array<bool, 64> hasResolved{};
            bool anyMatch = false;
            for (size_t i = 0; i < n; ++i)
                if (MatchCount(snapshot[i]->List(), count, lists, resolved, hasResolved))
                {
                    anyMatch = true;
                    break;
                }
            if (!anyMatch) return {};
        }

        std::unique_lock<std::mutex> orderLock(submitOrder_);
        struct WaitTarget { Microsoft::WRL::ComPtr<ID3D12Fence> fence; UINT64 value = 0; };
        std::array<WaitTarget, Capacity * 2> waits{};
        size_t waitCount = 0;
        const auto addWait = [&](const Microsoft::WRL::ComPtr<ID3D12Fence> &fence, UINT64 value) {
            if (!fence || !value) return;
            for (size_t w = 0; w < waitCount; ++w)
                if (waits[w].fence.Get() == fence.Get())
                {
                    if (value > waits[w].value) waits[w].value = value;
                    return;
                }
            if (waitCount < waits.size())
                waits[waitCount++] = {fence, value};
        };

        std::array<Use, Capacity> matched{};
        size_t matchedCount = 0;
        bool lost = false;
        {
            std::lock_guard lock(mutex_);
            Refresh();
            if (!watching_.load(std::memory_order_relaxed)) return {};
            std::array<ID3D12GraphicsCommandList *, 64> resolved{};
            std::array<bool, 64> hasResolved{};
            for (const auto &slot : active_)
            {
                if (!slot || slot->Closed()) continue;
                const unsigned matches = MatchCount(slot->List(), count, lists, resolved, hasResolved);
                if (!matches) continue;
                Microsoft::WRL::ComPtr<ID3D12Fence> prepFence;
                UINT64 prepVal = 0;
                if (slot->BeginManaged(queue, matches, prepFence, prepVal))
                {
                    matched[matchedCount++] = slot;
                    if (prepFence) addWait(prepFence, prepVal);
                }
            }
            if (!matchedCount) return {};
            if (poisoned_) lost = true;
        }

        for (size_t w = 0; w < waitCount && !lost; ++w)
            if (!queue || FAILED(queue->Wait(waits[w].fence.Get(), waits[w].value)))
                lost = true;
        if (lost)
        {
            std::lock_guard lock(mutex_);
            poisoned_ = true;
            for (size_t i = 0; i < matchedCount; ++i)
                if (matched[i]) matched[i]->Quarantine();
        }

        Submission result;
        result.monitor_ = this;
        result.orderLock_ = std::move(orderLock);
        result.recordings_ = std::move(matched);
        result.count_ = matchedCount;
        return result;
    }
    void Reset(ID3D12CommandList *list)
    {
        if (!watching_.load(std::memory_order_acquire))
            return;
        std::lock_guard lock(mutex_);
        for (auto &slot : active_)
            if (slot) slot->Reset(list);
        Refresh();
    }
};

inline void Submission::Submitted(ID3D12CommandQueue *queue) noexcept
{
    if (monitor_)
        monitor_->EndSubmission(*this, queue);
    else
    {
        count_ = 0;
        if (orderLock_.owns_lock()) orderLock_.unlock();
    }
}
inline Monitor &Submissions()
{
    static auto *monitor = new Monitor;
    return *monitor;
}
} // namespace HoYoShade::ExternalBatch
