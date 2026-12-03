#pragma once

#include <array>
#include <cstdint>

namespace framegen::sourcecpu
{
enum class Stage : unsigned
{
    Simulation, SdkPresent, PostSdk, PresentEndMarker, Cleanup, Unlock, ReflexSleep, FrameLimiter, Count
};

enum class Observation { Unknown, Measured, NotCalled };

struct Interval
{
    uint64_t begin = 0, end = 0;

    constexpr bool Valid() const noexcept { return begin && end >= begin; }
    constexpr bool Contains(Interval other) const noexcept
    {
        return Valid() && other.Valid() && begin <= other.begin && end >= other.end;
    }
};

struct Row
{
    Observation observation = Observation::Unknown;
    Interval interval {};
};

struct Sample
{
    uint64_t sequence = 0, capturedMs = 0;
    uint32_t thread = 0, result = 0;
    bool sdkCalled = false;
    std::array<Row, static_cast<unsigned>(Stage::Count)> rows {};

    constexpr Row At(Stage stage) const noexcept { return rows[static_cast<unsigned>(stage)]; }
};

struct Present
{
    uint64_t sequence = 0, capturedMs = 0;
    uint32_t thread = 0, result = 0;
    bool sdkCalled = false, markerCalled = false, reflexCalled = false, limiterCalled = false;
    Interval simulation {}, sdk {}, marker {}, reflex {}, limiter {};
    uint64_t markerEnd = 0, cleanupEnd = 0, unlockEnd = 0, tailEnd = 0;
};

inline constexpr uint64_t SamplePeriodMs = 250, FreshnessMs = 1500;

constexpr bool Fresh(uint64_t now, uint64_t then) noexcept
{
    return then && now >= then && now - then <= FreshnessMs;
}

constexpr bool Due(uint64_t now, uint64_t last) noexcept
{
    return now && (!last || now < last || now - last >= SamplePeriodMs);
}

constexpr Sample Build(const Present& present) noexcept
{
    if (!present.sequence || !present.capturedMs || !present.thread) return {};
    Sample sample { present.sequence, present.capturedMs, present.thread, present.result, present.sdkCalled };
    const auto row = [&](Stage stage) -> Row& { return sample.rows[static_cast<unsigned>(stage)]; };
    const auto measure = [&](Stage stage, Interval interval) {
        if (interval.Valid()) row(stage) = { Observation::Measured, interval };
    };
    const auto skip = [&](Stage stage) { row(stage).observation = Observation::NotCalled; };
    if (!present.sdkCalled) skip(Stage::SdkPresent);
    else if (present.sdk.Valid() && present.tailEnd >= present.sdk.end)
    {
        measure(Stage::SdkPresent, present.sdk);
        if (present.simulation.end <= present.sdk.begin) measure(Stage::Simulation, present.simulation);
        if (present.markerEnd <= present.tailEnd)
        {
            const Interval postSdk { present.sdk.end, present.markerEnd };
            measure(Stage::PostSdk, postSdk);
            if (present.markerCalled && postSdk.Contains(present.marker)) measure(Stage::PresentEndMarker, present.marker);
        }
    }
    if (!present.markerCalled) skip(Stage::PresentEndMarker);
    if (present.markerEnd && present.markerEnd <= present.cleanupEnd && present.cleanupEnd <= present.unlockEnd &&
        present.unlockEnd <= present.tailEnd && (!present.sdkCalled || !present.sdk.Valid() || present.sdk.end <= present.markerEnd))
    {
        measure(Stage::Cleanup, { present.markerEnd, present.cleanupEnd });
        measure(Stage::Unlock, { present.cleanupEnd, present.unlockEnd });
    }
    const Interval afterUnlock { present.unlockEnd, present.tailEnd };
    if (!present.reflexCalled) skip(Stage::ReflexSleep);
    else if (afterUnlock.Contains(present.reflex)) measure(Stage::ReflexSleep, present.reflex);
    if (!present.limiterCalled) skip(Stage::FrameLimiter);
    else if (afterUnlock.Contains(present.limiter) &&
        (!present.reflexCalled || (present.reflex.Valid() && present.reflex.end <= present.limiter.begin)))
        measure(Stage::FrameLimiter, present.limiter);
    return sample;
}

enum class RenderStage : unsigned
{
    ReturnToEvaluate, EvaluateToBeforeSr, BeforeSr, EvaluateTail,
    EvaluateToPresent, SourcePresent, ReturnToReturn, Count
};

struct RenderSample
{
    uint64_t capturedMs = 0;
    uint32_t thread = 0;
    std::array<Row, static_cast<unsigned>(RenderStage::Count)> rows{};

    constexpr Row At(RenderStage stage) const noexcept { return rows[static_cast<unsigned>(stage)]; }
};

struct RenderTracker
{
    const void* chain = nullptr;
    uint64_t previousReturn = 0;
    Interval evaluate{}, beforeSr{};
    bool ambiguous = false;

    constexpr void Reset(const void* source = nullptr, uint64_t returned = 0) noexcept
    {
        *this = {};
        chain = source;
        previousReturn = returned;
    }

    constexpr void AddEvaluate(Interval call, Interval filter, bool success) noexcept
    {
        if (ambiguous || !success || evaluate.begin || !call.Valid() || call.begin < previousReturn ||
            (filter.begin && !call.Contains(filter)))
        {
            ambiguous = true;
            return;
        }
        evaluate = call;
        beforeSr = filter;
    }

    constexpr RenderSample Complete(const void* source, Interval present, uint64_t captured, uint32_t thread) const noexcept
    {
        if (!source || !present.Valid() || !captured || !thread) return {};
        RenderSample sample{captured, thread};
        const auto add = [&](RenderStage stage, Interval interval) {
            if (interval.Valid()) sample.rows[static_cast<unsigned>(stage)] = { Observation::Measured, interval };
        };
        add(RenderStage::SourcePresent, present);
        if (source != chain || !previousReturn || previousReturn > present.begin) return sample;
        add(RenderStage::ReturnToReturn, { previousReturn, present.end });
        if (ambiguous || !evaluate.Valid() || evaluate.end > present.begin) return sample;
        add(RenderStage::ReturnToEvaluate, { previousReturn, evaluate.begin });
        add(RenderStage::EvaluateToPresent, { evaluate.end, present.begin });
        if (beforeSr.Valid())
        {
            add(RenderStage::EvaluateToBeforeSr, { evaluate.begin, beforeSr.begin });
            add(RenderStage::BeforeSr, beforeSr);
            add(RenderStage::EvaluateTail, { beforeSr.end, evaluate.end });
        }
        else
        {
            sample.rows[static_cast<unsigned>(RenderStage::BeforeSr)].observation = Observation::NotCalled;
            add(RenderStage::EvaluateTail, evaluate);
        }
        return sample;
    }
};
}
