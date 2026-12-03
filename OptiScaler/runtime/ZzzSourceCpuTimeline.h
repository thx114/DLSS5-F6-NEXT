#pragma once

#include <Config.h>
#include <Util.h>
#include <framegen/FgSourceCpuLatency.h>
#include <runtime/GameIdentity.h>
#include <runtime/PipelineTiming.h>

namespace ZzzSourceCpuTimeline
{
using namespace framegen::sourcecpu;

inline thread_local RenderTracker tracker;
inline thread_local bool presenting = false;
inline thread_local Interval* filterWithinEvaluate = nullptr;
inline std::atomic_flag busy;
inline const void* publishedChain = nullptr;
inline RenderSample published;

inline bool Requested() noexcept
{
    const auto& config = *Config::Instance();
    if (!config.HookCpuTimingEnabled() &&
        !(config.ShowFps.value_or_default() && config.FpsOverlayCpuLatency.value_or_default())) return false;
    static const bool zzz = []() noexcept {
        try { return GameRouting::IdentifyExecutable(Util::ExePath().native()) == GameRouting::Identity::ZenlessZoneZero; }
        catch (...) { return false; }
    }();
    return zzz;
}

class SourceReturn final
{
    const void* chain_ = nullptr;
    uint64_t begin_ = 0;

public:
    explicit SourceReturn(const void* chain) noexcept
    {
        if (!chain || presenting) return;
        if (!Requested()) { tracker.Reset(); return; }
        chain_ = chain;
        presenting = true;
        begin_ = PipelineTiming::QpcNow();
    }
    SourceReturn(const SourceReturn&) = delete;
    SourceReturn& operator=(const SourceReturn&) = delete;
    ~SourceReturn()
    {
        if (!chain_) return;
        tracker.Reset();
        presenting = false;
    }
    void Complete(bool presented) noexcept
    {
        if (!chain_ || !presented) return;
        const auto end = PipelineTiming::QpcNow();
        const auto now = GetTickCount64();
        if (!busy.test_and_set(std::memory_order_acquire))
        {
            if (publishedChain != chain_ || Due(now, published.capturedMs))
            {
                published = tracker.Complete(chain_, {begin_, end}, now, GetCurrentThreadId());
                publishedChain = chain_;
            }
            busy.clear(std::memory_order_release);
        }
        tracker.Reset(chain_, end);
        presenting = false;
        chain_ = nullptr;
    }
};

class Evaluate final
{
    uint64_t begin_ = 0;
    Interval filter_{};
    bool success_ = false;

public:
    explicit Evaluate(bool sourceCandidate) noexcept
    {
        if (!sourceCandidate || !tracker.previousReturn || presenting) return;
        if (filterWithinEvaluate)
        {
            tracker.ambiguous = true;
            return;
        }
        begin_ = PipelineTiming::QpcNow();
        if (begin_) filterWithinEvaluate = &filter_;
        else tracker.ambiguous = true;
    }
    Evaluate(const Evaluate&) = delete;
    Evaluate& operator=(const Evaluate&) = delete;
    ~Evaluate()
    {
        if (!begin_) return;
        tracker.AddEvaluate({begin_, PipelineTiming::QpcNow()}, filter_, success_);
        filterWithinEvaluate = nullptr;
    }
    void Result(bool success) noexcept { success_ = success; }
};

class BeforeSr final
{
    Interval* filter_ = filterWithinEvaluate;

public:
    BeforeSr() noexcept
    {
        if (!filter_) return;
        if (filter_->begin)
        {
            tracker.ambiguous = true;
            filter_ = nullptr;
            return;
        }
        filter_->begin = PipelineTiming::QpcNow();
        if (!filter_->begin) tracker.ambiguous = true;
    }
    BeforeSr(const BeforeSr&) = delete;
    BeforeSr& operator=(const BeforeSr&) = delete;
    ~BeforeSr() { if (filter_) filter_->end = PipelineTiming::QpcNow(); }
};

inline RenderSample Read(const void* chain, uint64_t now) noexcept
{
    if (!chain || busy.test_and_set(std::memory_order_acquire)) return {};
    const auto sample = publishedChain == chain && Fresh(now, published.capturedMs) ? published : RenderSample{};
    busy.clear(std::memory_order_release);
    return sample;
}
}
