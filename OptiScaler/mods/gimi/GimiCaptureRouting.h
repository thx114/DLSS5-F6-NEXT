#pragma once

#include <atomic>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>
#include <algorithm>

namespace gimi::runtime
{
enum class CaptureLoss : std::uint8_t
{
    None,
    ExecuteCommandList,
    FinishCommandList,
    SwapDeviceContextState,
    TrackingDisabled,
    ContextHooks,
    CreationHooks,
    StreamOutputHooks,
    StreamBindingContention,
    StreamDrawContention,
    StreamClearContention,
    StreamOwner,
    StreamBinding,
    StreamPartialOwner,
    MapContention,
    MapOwnership,
    WriteContention,
    WriteOwnership,
    RasterThread,
    InputException,
    DeviceException,
    CreationException,
    PresentException,
    RasterException,
    ApmiDispatchGap,
};

constexpr const char* CaptureLossName(CaptureLoss loss) noexcept
{
    switch (loss)
    {
    case CaptureLoss::None: return "none";
    case CaptureLoss::ExecuteCommandList: return "ExecuteCommandList";
    case CaptureLoss::FinishCommandList: return "FinishCommandList";
    case CaptureLoss::SwapDeviceContextState: return "SwapDeviceContextState";
    case CaptureLoss::TrackingDisabled: return "tracking-disabled";
    case CaptureLoss::ContextHooks: return "context-hooks";
    case CaptureLoss::CreationHooks: return "creation-hooks";
    case CaptureLoss::StreamOutputHooks: return "SOSetTargets-hook";
    case CaptureLoss::StreamBindingContention: return "stream-binding-contention";
    case CaptureLoss::StreamDrawContention: return "stream-draw-contention";
    case CaptureLoss::StreamClearContention: return "stream-clear-contention";
    case CaptureLoss::StreamOwner: return "stream-context-or-thread";
    case CaptureLoss::StreamBinding: return "stream-binding-not-observed";
    case CaptureLoss::StreamPartialOwner: return "partial-stream-submission-owner";
    case CaptureLoss::MapContention: return "map-tracking-contention";
    case CaptureLoss::MapOwnership: return "map-context-thread-or-state";
    case CaptureLoss::WriteContention: return "resource-write-contention";
    case CaptureLoss::WriteOwnership: return "resource-write-context-or-thread";
    case CaptureLoss::RasterThread: return "raster-thread-changed";
    case CaptureLoss::InputException: return "input-exception";
    case CaptureLoss::DeviceException: return "device-capture-exception";
    case CaptureLoss::CreationException: return "creation-observer-exception";
    case CaptureLoss::PresentException: return "present-exception";
    case CaptureLoss::RasterException: return "raster-exception";
    case CaptureLoss::ApmiDispatchGap: return "unobserved-apmi-dispatch";
    }
    return "unknown";
}

// Non-owning ingress identity. Only compare these keys; the owner mutex and
// retained Capture still authorize every registry/GPU access. Generations are
// unique, increasing IDs, including when a device/context pointer is reused.
struct CaptureRoute
{
    std::uintptr_t device = 0, context = 0;
    std::uint64_t generation = 0;
    unsigned slot = 0;
    explicit operator bool() const noexcept { return generation != 0; }
    bool operator==(const CaptureRoute&) const = default;
};

// Arming, consuming and clearing are serialized by the interpreter owner.
// The outer Draw hook can publish its exact return even when that owner is busy.
class RasterReturnReceipt final
{
    static constexpr std::uint64_t Returned = std::uint64_t{1} << 63;
    static constexpr std::uint64_t Cancelled = std::uint64_t{1} << 62;
    static constexpr std::uint64_t Outcome = Returned | Cancelled;
    std::atomic<std::uint64_t> state_{0};
    std::uint64_t serial_ = 0, invocation_ = 0;
public:
    struct Completion { std::uint64_t ticket = 0; bool returned = false; };
    explicit operator bool() const noexcept { return state_.load(std::memory_order_acquire) != 0; }
    std::uint64_t Arm(std::uint64_t invocation) noexcept
    {
        if (!invocation || state_.load(std::memory_order_relaxed) || serial_ == ~Outcome) return 0;
        invocation_ = invocation;
        state_.store(++serial_, std::memory_order_release);
        return serial_;
    }
    void Publish(std::uint64_t ticket, bool returned) noexcept
    {
        const auto completed = ticket | (returned ? Returned : Cancelled);
        state_.compare_exchange_strong(ticket, completed, std::memory_order_release, std::memory_order_relaxed);
    }
    Completion Take() noexcept
    {
        const auto completed = state_.load(std::memory_order_acquire);
        if (!(completed & Outcome)) return {};
        Clear();
        return {invocation_, bool(completed & Returned)};
    }
    void Clear() noexcept { state_.store(0, std::memory_order_release); }
};

class CaptureRouting final
{
public:
    struct ApmiDispatchRules
    {
        std::uint64_t capture = 0, session = 0;
        std::vector<std::uint64_t> hashes;
        mutable std::atomic_bool reportedMiss{false};
    };
    struct ApmiProducer
    {
        std::uint64_t frame = 0, gap = 0;
        bool operator==(const ApmiProducer&) const noexcept = default;
        template<class Binding> bool MatchesMorph(ApmiProducer current, std::uint64_t capture, bool morph,
            const Binding& published, const Binding& requested) const noexcept
        { return current.frame && morph && *this == current && requested.object && requested.generation == capture && published == requested; }
    };
    class ApmiDispatchWindow final
    {
        std::uint64_t frame_ = 0, epoch_ = 0;
        bool opened_ = false;
    public:
        void Begin(std::uint64_t frame, std::uint64_t previous, std::uint64_t epoch) noexcept
        { frame_ = frame != previous ? frame : 0; epoch_ = epoch; opened_ = false; }
        void Finish(bool presentedAndPosted) noexcept { opened_ = presentedAndPosted; }
        bool Current(std::uint64_t frame, std::uint64_t epoch) const noexcept
        { return opened_ && frame && frame == frame_ && epoch == epoch_; }
        bool BlocksSelection(bool hasCandidate, std::uint64_t frame, std::uint64_t epoch) const noexcept
        { return hasCandidate && !Current(frame,epoch); }
    };
    template<class BoneMask> struct ApmiCoverage
    {
        ApmiProducer producer;
        BoneMask bones;
        void Publish(ApmiProducer next, const BoneMask& written) noexcept
        {
            if (producer != next) { producer = next; bones.reset(); }
            bones |= written;
        }
        void ApplyWrite(ApmiProducer next, const BoneMask& proven) noexcept
        {
            if (proven.any()) Publish(next, proven);
            else *this = {};
        }
    };
    // Creation observations are provisional until the selected native Present
    // confirms a device. This is a CPU capture budget, not a GPU packet pool.
    static constexpr unsigned Capacity = 4;
    // One word publishes the lost generation and its first cause together.
    static constexpr std::uint64_t MaxGeneration = UINT64_MAX >> 8;
private:
    static constexpr unsigned ReasonBits = 8;
    struct Slot
    {
        std::atomic<std::uint64_t> generation{0}, lost{0};
        std::atomic<std::uintptr_t> device{0}, context{0};
        std::atomic<std::uint64_t> resourceGaps{0}, streamGaps{0};
        std::atomic<std::uint64_t> apmiInputGaps{0}, apmiDispatchGaps{0};
        std::atomic<std::uint32_t> immediateThread{0};
    };
    std::array<Slot, Capacity> slots_{};
    std::atomic<unsigned> selected_{0};
    std::atomic<std::shared_ptr<const ApmiDispatchRules>> apmiRules_{};
    std::atomic<std::uint64_t> apmiSession_{0};
    void NoteGap(CaptureRoute route, std::atomic<std::uint64_t>& epoch, CaptureLoss reason) noexcept
    {
        if (!Current(route)) return;
        auto previous = epoch.load(std::memory_order_relaxed);
        while (previous != UINT64_MAX && !epoch.compare_exchange_weak(previous, previous + 1,
            std::memory_order_release, std::memory_order_relaxed)) {}
        if (previous >= UINT64_MAX - 1) Lose(route, reason);
    }
public:
    // Publication/clear have one writer under the existing owner mutex. Zero
    // closes the short publication interval. Acquire pointer loads ensure that
    // observing a new key also observes that preceding zero generation; the
    // second generation load therefore cannot certify a mixed snapshot.
    void Publish(CaptureRoute route) noexcept
    {
        auto& slot = slots_[route.slot];
        slot.generation.store(0, std::memory_order_release);
        slot.device.store(route.device, std::memory_order_release);
        slot.context.store(route.context, std::memory_order_release);
        slot.immediateThread.store(0, std::memory_order_release);
        slot.generation.store(route.generation, std::memory_order_release);
    }
    void Clear() noexcept
    {
        for (unsigned index = 0; index < Capacity; ++index) slots_[index].generation.store(0, std::memory_order_release);
    }
    void Select(CaptureRoute route) noexcept
    {
        Nominate(route);
        for (unsigned index = 0; index < Capacity; ++index)
            if (index != route.slot) slots_[index].generation.store(0, std::memory_order_release);
    }
    void Nominate(CaptureRoute route) noexcept { selected_.store(route.slot, std::memory_order_release); }
    CaptureRoute Read(unsigned index) const noexcept
    {
        const auto& slot = slots_[index];
        const auto generation = slot.generation.load(std::memory_order_acquire);
        if (!generation) return {};
        CaptureRoute route{slot.device.load(std::memory_order_acquire),
                           slot.context.load(std::memory_order_acquire), generation, index};
        return slot.generation.load(std::memory_order_acquire) == generation ? route : CaptureRoute{};
    }
    CaptureRoute Read() const noexcept { return Read(selected_.load(std::memory_order_acquire)); }
    CaptureRoute Device(std::uintptr_t key) const noexcept
    {
        const auto selected = Read();
        if (selected && selected.device == key) return selected;
        for (unsigned index = 0; index < Capacity; ++index)
            if (const auto route = Read(index); route && route.device == key) return route;
        return {};
    }
    CaptureRoute Context(std::uintptr_t key) const noexcept
    {
        const auto selected = Read();
        if (selected && selected.context == key) return selected;
        for (unsigned index = 0; index < Capacity; ++index)
            if (const auto route = Read(index); route && route.context == key) return route;
        return {};
    }
    bool Current(CaptureRoute route) const noexcept { return route && Read(route.slot) == route; }
    // An exact resource gap invalidates already prepared raster work without
    // revoking other resources in the capture. Never reset a reused slot.
    void NoteResourceGap(CaptureRoute route, CaptureLoss reason) noexcept
    {
        NoteGap(route, slots_[route.slot].apmiInputGaps, reason);
        NoteGap(route, slots_[route.slot].resourceGaps, reason);
    }
    void NoteConstantOnlyGap(CaptureRoute route, CaptureLoss reason) noexcept
    { NoteGap(route, slots_[route.slot].resourceGaps, reason); }
    std::uint64_t ApmiInputEpoch(unsigned slot) const noexcept
    { return slots_[slot].apmiInputGaps.load(std::memory_order_acquire); }
    ApmiProducer PrivateProducer(unsigned slot, std::uint64_t frame) const noexcept
    { return {frame, ApmiInputEpoch(slot)}; }
    std::uint64_t ApmiDispatchEpoch(unsigned slot) const noexcept
    { return slots_[slot].apmiDispatchGaps.load(std::memory_order_acquire); }
    void SetApmiRules(std::shared_ptr<const ApmiDispatchRules> rules) noexcept
    {
        const auto session = rules ? rules->session : 0;
        apmiRules_.store(std::move(rules), std::memory_order_release);
        apmiSession_.store(session, std::memory_order_release);
    }
    struct DispatchMiss { bool potential = false, first = false; };
    DispatchMiss UncheckedDispatch(CaptureRoute route, std::uint64_t hash, std::uint64_t checkedSession) noexcept
    {
        const auto session = apmiSession_.load(std::memory_order_acquire);
        if (!session || checkedSession == session) return {};
        const auto rules = apmiRules_.load(std::memory_order_acquire);
        if (!rules || rules->capture != route.generation || checkedSession == rules->session) return {};
        if (hash && !std::binary_search(rules->hashes.begin(), rules->hashes.end(), hash)) return {};
        NoteGap(route, slots_[route.slot].apmiDispatchGaps, CaptureLoss::ApmiDispatchGap);
        NoteResourceGap(route, CaptureLoss::ApmiDispatchGap);
        return {true, !rules->reportedMiss.exchange(true,std::memory_order_relaxed)};
    }
    std::uint64_t ResourceGapEpoch(unsigned slot) const noexcept
    { return slots_[slot].resourceGaps.load(std::memory_order_acquire); }
    void SetImmediateThread(CaptureRoute route, std::uint32_t thread) noexcept
    { if (Current(route)) slots_[route.slot].immediateThread.store(thread, std::memory_order_release); }
    std::uint32_t BoundImmediateThread(CaptureRoute route) const noexcept
    { return slots_[route.slot].immediateThread.load(std::memory_order_acquire); }
    bool ImmediateOwner(CaptureRoute route, std::uintptr_t context, std::uint32_t thread) const noexcept
    {
        const auto owner = BoundImmediateThread(route);
        return route.context == context && (!owner || owner == thread);
    }
    void NoteStreamGap(CaptureRoute route, std::uintptr_t context, std::uint32_t thread, CaptureLoss reason) noexcept
    {
        if (!ImmediateOwner(route, context, thread)) Lose(route, CaptureLoss::StreamOwner);
        else NoteGap(route, slots_[route.slot].streamGaps, reason);
    }
    std::uint64_t StreamGapEpoch(unsigned slot) const noexcept
    { return slots_[slot].streamGaps.load(std::memory_order_acquire); }
    // First writer wins within a generation. A delayed writer from a
    // superseded generation can never overwrite a newer failure.
    void Lose(std::uint64_t generation, unsigned index, CaptureLoss reason) noexcept
    {
        if (!generation || reason == CaptureLoss::None) return;
        auto& slot = slots_[index];
        const auto failure = (generation << ReasonBits) | static_cast<std::uint8_t>(reason);
        auto lost = slot.lost.load(std::memory_order_relaxed);
        while ((lost >> ReasonBits) < generation && !slot.lost.compare_exchange_weak(
            lost, failure, std::memory_order_release, std::memory_order_relaxed)) {}
    }
    void Lose(CaptureRoute route, CaptureLoss reason) noexcept { Lose(route.generation, route.slot, reason); }
    void LoseAll(CaptureLoss reason) noexcept
    {
        for (unsigned index = 0; index < Capacity; ++index) Lose(Read(index), reason);
    }
    CaptureLoss FirstLoss(CaptureRoute route) const noexcept
    {
        if (!route) return CaptureLoss::None;
        const auto lost = slots_[route.slot].lost.load(std::memory_order_acquire);
        return (lost >> ReasonBits) == route.generation ? static_cast<CaptureLoss>(static_cast<std::uint8_t>(lost))
                                                        : CaptureLoss::None;
    }
    // Callers already holding a Capture use its immutable generation. In the
    // raster/constant-reader path this is one atomic load, with no COM query.
    bool Lost(std::uint64_t generation, unsigned index) const noexcept
    { return generation && (slots_[index].lost.load(std::memory_order_acquire) >> ReasonBits) >= generation; }
    bool Lost(CaptureRoute route) const noexcept { return Lost(route.generation, route.slot); }
    bool Lost() const noexcept
    {
        const auto route = Read();
        return Lost(route);
    }
};
} // namespace gimi::runtime
