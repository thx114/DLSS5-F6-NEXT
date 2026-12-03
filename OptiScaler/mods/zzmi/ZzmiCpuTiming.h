#pragma once

#include <runtime/HookCpuTiming.h>
#include <cstddef>
#include <mutex>
#include <optional>

namespace zzmi
{
enum class CpuStage { Recording, Draw, Dispatch, Barriers, Copies, Descriptors, PrepareSubmit, PlaybackLock, Execute, Retirement, SourcePresent, Overlay, Count };
enum class PrivateLookup { Record, Source, Other, Count };

struct DescriptorWork
{
    std::uint64_t createCalls = 0, copyCalls = 0, mirrorWrites = 0, mirrorDescriptors = 0, lockWaitTicks = 0;
    std::uint64_t lockHoldTicks = 0, mirrorPageTicks = 0;
    std::uint64_t copyMirrorRequested = 0, copyMirrorSkipped = 0, copyMirrorFallback = 0;
};

struct SkinPageWork
{
    std::uint64_t materialHits = 0, argumentHits = 0, materialCreates = 0, argumentCreates = 0, argumentMaps = 0;
    std::uint64_t returned = 0, discarded = 0, materialTicks = 0, argumentTicks = 0, collectTicks = 0;
};

inline constexpr auto CpuStageCount = static_cast<std::size_t>(CpuStage::Count);
inline constexpr auto PrivateLookupCount = static_cast<std::size_t>(PrivateLookup::Count);
struct PrivateLookupWork { std::uint64_t calls, hits; };

struct CpuTimingReport
{
    std::uint64_t frame = 0, observedAt = 0, scopes = 0;
    std::array<double, CpuStageCount> milliseconds{};
    std::array<std::uint64_t, CpuStageCount> entries{}, useful{};
    DescriptorWork descriptors{};
    SkinPageWork skinPages{};
    std::array<PrivateLookupWork, PrivateLookupCount> privateLookups{};
    std::uint64_t recordCacheHits = 0;
    std::uint64_t routeEntries = 0, routePeakThreadEntries = 0, routeDroppedThreads = 0, routeLockSamples = 0;
    std::uint32_t routeThreads = 0, routePeakThread = 0;
    double descriptorLockWaitMs = 0, descriptorLockHoldMs = 0, mirrorPageMs = 0;
    double skinMaterialCreateMs = 0, skinArgumentCreateMapMs = 0, skinCollectMs = 0;
    double routeLockSampleMs = 0, routeLockMaxMs = 0;

    double At(CpuStage stage) const noexcept { return milliseconds[static_cast<std::size_t>(stage)]; }
    std::uint64_t Entries(CpuStage stage) const noexcept { return entries[static_cast<std::size_t>(stage)]; }
    std::uint64_t Useful(CpuStage stage) const noexcept { return useful[static_cast<std::size_t>(stage)]; }
    PrivateLookupWork Lookups(PrivateLookup kind) const noexcept { return privateLookups[static_cast<std::size_t>(kind)]; }
    double RecordingMilliseconds() const noexcept
    {
        return At(CpuStage::Recording) + At(CpuStage::Draw) + At(CpuStage::Dispatch) + At(CpuStage::Barriers) + At(CpuStage::Copies);
    }
    double ModMilliseconds() const noexcept
    {
        return RecordingMilliseconds() + At(CpuStage::Descriptors) + At(CpuStage::PrepareSubmit) +
            At(CpuStage::PlaybackLock) + At(CpuStage::Retirement) + At(CpuStage::SourcePresent) + At(CpuStage::Overlay);
    }
};

class CpuTiming
{
    static constexpr std::uint64_t Writers = UINT32_MAX;
    static constexpr unsigned SamplePeriod = 32;
    // The high word identifies the armed source interval. Closing the gate
    // stops new contributions while any in-progress atomic writes finish.
    std::atomic<std::uint64_t> gate_{0};
    struct StageTotals
    {
        std::atomic<std::uint64_t> ticks{0}, entries{0}, useful{0};
    };
    std::array<StageTotals, CpuStageCount> stages_{};
    static constexpr std::array DescriptorFields{&DescriptorWork::createCalls, &DescriptorWork::copyCalls,
        &DescriptorWork::mirrorWrites, &DescriptorWork::mirrorDescriptors, &DescriptorWork::lockWaitTicks,
        &DescriptorWork::lockHoldTicks, &DescriptorWork::mirrorPageTicks, &DescriptorWork::copyMirrorRequested,
        &DescriptorWork::copyMirrorSkipped, &DescriptorWork::copyMirrorFallback};
    std::array<std::atomic<std::uint64_t>, DescriptorFields.size()> descriptorTotals_{};
    static constexpr std::array SkinPageFields{&SkinPageWork::materialHits, &SkinPageWork::argumentHits,
        &SkinPageWork::materialCreates, &SkinPageWork::argumentCreates, &SkinPageWork::argumentMaps,
        &SkinPageWork::returned, &SkinPageWork::discarded, &SkinPageWork::materialTicks, &SkinPageWork::argumentTicks,
        &SkinPageWork::collectTicks};
    std::array<std::atomic<std::uint64_t>, SkinPageFields.size()> skinPageTotals_{};
    std::atomic<std::uint64_t> recordCacheHits_{0};
    struct LookupTotals { std::atomic<std::uint64_t> calls{0}, hits{0}; };
    std::array<LookupTotals, PrivateLookupCount> lookupTotals_{};
    struct alignas(64) RouteThread
    {
        std::atomic<std::uint64_t> entries{0};
        std::uint32_t tid = 0;
        std::byte padding[64 - sizeof(entries) - sizeof(tid)]{};
    };
    static_assert(sizeof(RouteThread) == 64);
    static constexpr unsigned RouteThreadLimit = 128;
    inline static std::atomic<std::uint64_t> nextOwner_{0};
    const std::uint64_t routeOwner_ = nextOwner_.fetch_add(1, std::memory_order_relaxed) + 1;
    std::array<RouteThread, RouteThreadLimit> routeThreads_{};
    std::atomic<unsigned> routeThreadCount_{0};
    std::atomic<std::uint64_t> routeLockSamples_{0}, routeLockTicks_{0}, routeLockMaxTicks_{0};
    std::mutex boundary_;
    const void* source_ = nullptr;
    std::uint32_t generation_ = 0;
    std::uint64_t frame_ = 0, sampling_ = 0;
    CpuTimingReport report_;

    void CountRouteEntry(std::uint64_t generation) noexcept
    {
        struct Local
        {
            std::uint64_t owner = 0, generation = 0;
            std::uint32_t entries = 0;
            RouteThread* thread = nullptr;
        };
        static thread_local Local local;
        if (local.owner != routeOwner_)
        {
            local = {};
            local.owner = routeOwner_;
            const auto index = routeThreadCount_.fetch_add(1, std::memory_order_relaxed);
            if (index < routeThreads_.size())
            {
                local.thread = &routeThreads_[index];
                local.thread->tid = GetCurrentThreadId();
            }
        }
        if (!local.thread) return;
        if (local.generation != generation)
        {
            local.generation = generation;
            local.entries = 0;
        }
        local.thread->entries.store((generation << 32) | ++local.entries, std::memory_order_release);
    }

    void ReadRouteEntries(CpuTimingReport& sample, std::uint64_t generation) const noexcept
    {
        const auto claimed = routeThreadCount_.load(std::memory_order_relaxed);
        if (claimed > RouteThreadLimit) sample.routeDroppedThreads = claimed - RouteThreadLimit;
        for (const auto& thread : routeThreads_)
        {
            const auto packed = thread.entries.load(std::memory_order_acquire);
            if ((packed >> 32) != generation) continue;
            const auto entries = static_cast<std::uint32_t>(packed);
            sample.routeEntries += entries;
            ++sample.routeThreads;
            if (entries > sample.routePeakThreadEntries)
            {
                sample.routePeakThreadEntries = entries;
                sample.routePeakThread = thread.tid;
            }
        }
    }

    template<class Work> void Publish(std::uint64_t generation, Work work) noexcept
    {
        auto gate = gate_.load(std::memory_order_relaxed);
        while (gate >> 32 == generation)
        {
            if (!gate_.compare_exchange_weak(gate, gate + 1, std::memory_order_acquire, std::memory_order_relaxed)) continue;
            work();
            gate_.fetch_sub(1, std::memory_order_acq_rel);
            return;
        }
    }

public:
    static constexpr unsigned RouteLockStride = 63;
    struct RouteLockSample { std::uint64_t generation = 0; std::int64_t started = 0; };

    RouteLockSample BeginRouteLockSample(bool entering) noexcept
    {
        const auto generation = gate_.load(std::memory_order_relaxed) >> 32;
        if (!generation) return {};
        if (entering) CountRouteEntry(generation);
        static thread_local unsigned sequence = 0;
        if (++sequence < RouteLockStride) return {};
        sequence = 0;
        return {generation, HookCpuTiming::Tick()};
    }

    void CompleteRouteLockSample(RouteLockSample sample, std::int64_t acquired) noexcept
    {
        if (sample.started <= 0 || acquired < sample.started) return;
        const auto elapsed = std::uint64_t(acquired - sample.started);
        Publish(sample.generation, [&] {
            routeLockSamples_.fetch_add(1, std::memory_order_relaxed);
            routeLockTicks_.fetch_add(elapsed, std::memory_order_relaxed);
            auto maximum = routeLockMaxTicks_.load(std::memory_order_relaxed);
            while (maximum < elapsed && !routeLockMaxTicks_.compare_exchange_weak(maximum, elapsed, std::memory_order_relaxed)) {}
        });
    }

    class Scope
    {
        inline static thread_local Scope* current_ = nullptr;
        CpuTiming& owner_;
        CpuStage stage_;
        std::uint64_t generation_ = 0;
        std::int64_t start_ = 0;
        bool useful_ = false;
        std::optional<DescriptorWork> descriptors_;
        std::optional<SkinPageWork> skinPages_;
        std::uint64_t recordCacheHits_ = 0;
        std::array<PrivateLookupWork, PrivateLookupCount> lookups_;

    public:
        Scope(CpuTiming& owner, CpuStage stage) noexcept : owner_(owner), stage_(stage)
        {
            if (current_) return;
            generation_ = owner_.gate_.load(std::memory_order_relaxed) >> 32;
            if (generation_)
            {
                lookups_ = {};
                current_ = this;
                start_ = HookCpuTiming::Tick();
            }
        }
        ~Scope() { Finish(); }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        void MarkUseful() noexcept { if (generation_) useful_ = true; }
        static void ObservePrivateLookup(PrivateLookup kind, bool hit) noexcept
        {
            if (!current_) return;
            auto& lookup = current_->lookups_[static_cast<std::size_t>(kind)];
            ++lookup.calls;
            lookup.hits += hit;
        }
        static void ObserveRecordCacheHit() noexcept { if (current_) ++current_->recordCacheHits_; }
        static SkinPageWork* SkinPageStats() noexcept
        {
            if (!current_) return nullptr;
            if (!current_->skinPages_) current_->skinPages_.emplace();
            return &*current_->skinPages_;
        }
        DescriptorWork* DescriptorStats() noexcept
        {
            if (!generation_ || stage_ != CpuStage::Descriptors) return nullptr;
            if (!descriptors_) descriptors_.emplace();
            return &*descriptors_;
        }
        void Finish() noexcept
        {
            if (!generation_) return;
            const auto end = HookCpuTiming::Tick();
            if (start_ > 0 && end >= start_)
            {
                owner_.Publish(generation_, [&] {
                    auto& total = owner_.stages_[static_cast<std::size_t>(stage_)];
                    total.ticks.fetch_add(static_cast<std::uint64_t>(end - start_), std::memory_order_relaxed);
                    total.entries.fetch_add(1, std::memory_order_relaxed);
                    if (useful_) total.useful.fetch_add(1, std::memory_order_relaxed);
                    if (descriptors_)
                        for (std::size_t index = 0; index < DescriptorFields.size(); ++index)
                            if (const auto amount = (*descriptors_).*DescriptorFields[index])
                                owner_.descriptorTotals_[index].fetch_add(amount, std::memory_order_relaxed);
                    if (skinPages_)
                        for (std::size_t index = 0; index < SkinPageFields.size(); ++index)
                            if (const auto amount = (*skinPages_).*SkinPageFields[index])
                                owner_.skinPageTotals_[index].fetch_add(amount, std::memory_order_relaxed);
                    if (recordCacheHits_) owner_.recordCacheHits_.fetch_add(recordCacheHits_, std::memory_order_relaxed);
                    for (std::size_t index = 0; index < lookups_.size(); ++index)
                    {
                        const auto [calls, hits] = lookups_[index];
                        if (!calls) continue;
                        owner_.lookupTotals_[index].calls.fetch_add(calls, std::memory_order_relaxed);
                        if (hits) owner_.lookupTotals_[index].hits.fetch_add(hits, std::memory_order_relaxed);
                    }
                });
            }
            generation_ = 0;
            current_ = nullptr;
        }
    };

    CpuTimingReport Advance(const void* source, bool enabled) noexcept
    {
        std::lock_guard lock(boundary_);
        gate_.fetch_and(Writers, std::memory_order_acq_rel);
        if (!enabled || source_ != source)
        {
            source_ = enabled ? source : nullptr;
            frame_ = sampling_ = 0;
            report_ = {};
        }
        if (!enabled) return {};
        ++frame_;
        if (gate_.load(std::memory_order_acquire)) return {};

        CpuTimingReport sample;
        if (sampling_)
        {
            static const double millisecondsPerTick = [] {
                LARGE_INTEGER frequency{};
                return QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0 ? 1000.0 / double(frequency.QuadPart) : 0.0;
            }();
            for (std::size_t index = 0; index < stages_.size(); ++index)
            {
                const auto& stage = stages_[index];
                sample.entries[index] = stage.entries.load(std::memory_order_relaxed);
                sample.scopes += sample.entries[index];
                sample.useful[index] = stage.useful.load(std::memory_order_relaxed);
                sample.milliseconds[index] = double(stage.ticks.load(std::memory_order_relaxed)) * millisecondsPerTick;
            }
            ReadRouteEntries(sample, generation_);
            sample.routeLockSamples = routeLockSamples_.load(std::memory_order_relaxed);
            if ((sample.scopes || sample.routeEntries || sample.routeLockSamples) && millisecondsPerTick > 0.0)
            {
                sample.frame = sampling_;
                sample.observedAt = GetTickCount64();
                for (std::size_t index = 0; index < DescriptorFields.size(); ++index)
                    sample.descriptors.*DescriptorFields[index] = descriptorTotals_[index].load(std::memory_order_relaxed);
                for (std::size_t index = 0; index < SkinPageFields.size(); ++index)
                    sample.skinPages.*SkinPageFields[index] = skinPageTotals_[index].load(std::memory_order_relaxed);
                sample.recordCacheHits = recordCacheHits_.load(std::memory_order_relaxed);
                for (std::size_t index = 0; index < lookupTotals_.size(); ++index)
                    sample.privateLookups[index] = {lookupTotals_[index].calls.load(std::memory_order_relaxed),
                        lookupTotals_[index].hits.load(std::memory_order_relaxed)};
                sample.descriptorLockWaitMs = double(sample.descriptors.lockWaitTicks) * millisecondsPerTick;
                sample.descriptorLockHoldMs = double(sample.descriptors.lockHoldTicks) * millisecondsPerTick;
                sample.mirrorPageMs = double(sample.descriptors.mirrorPageTicks) * millisecondsPerTick;
                sample.skinMaterialCreateMs = double(sample.skinPages.materialTicks) * millisecondsPerTick;
                sample.skinArgumentCreateMapMs = double(sample.skinPages.argumentTicks) * millisecondsPerTick;
                sample.skinCollectMs = double(sample.skinPages.collectTicks) * millisecondsPerTick;
                sample.routeLockSampleMs = double(routeLockTicks_.load(std::memory_order_relaxed)) * millisecondsPerTick;
                sample.routeLockMaxMs = double(routeLockMaxTicks_.load(std::memory_order_relaxed)) * millisecondsPerTick;
                report_ = sample;
            }
            sampling_ = 0;
        }
        if ((frame_ - 1) % SamplePeriod == 0)
        {
            for (auto& total : stages_)
            {
                total.ticks.store(0, std::memory_order_relaxed);
                total.entries.store(0, std::memory_order_relaxed);
                total.useful.store(0, std::memory_order_relaxed);
            }
            for (auto& total : descriptorTotals_) total.store(0, std::memory_order_relaxed);
            for (auto& total : skinPageTotals_) total.store(0, std::memory_order_relaxed);
            recordCacheHits_.store(0, std::memory_order_relaxed);
            for (auto& total : lookupTotals_)
            {
                total.calls.store(0, std::memory_order_relaxed);
                total.hits.store(0, std::memory_order_relaxed);
            }
            routeLockSamples_.store(0, std::memory_order_relaxed);
            routeLockTicks_.store(0, std::memory_order_relaxed);
            routeLockMaxTicks_.store(0, std::memory_order_relaxed);
            sampling_ = frame_ + 1;
            if (!++generation_) ++generation_;
            gate_.store(std::uint64_t(generation_) << 32, std::memory_order_release);
        }
        return sample;
    }

    CpuTimingReport Latest() noexcept
    {
        std::lock_guard lock(boundary_);
        return GetTickCount64() - report_.observedAt < 5000 ? report_ : CpuTimingReport{};
    }
};
}
