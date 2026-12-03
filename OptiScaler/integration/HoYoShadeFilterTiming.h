#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace HoYoShade::Diagnostics
{
inline constexpr uint64_t FilterSampleIntervalMs = 250;
inline constexpr uint64_t FilterSampleMaxAgeMs = 1000;

struct FilterSource
{
    uint64_t stream = 0, generation = 0, consumerQueue = 0, settings = 0;
    bool operator==(const FilterSource&) const = default;
};

struct FilterRuntime
{
    uint64_t identity = 0, generation = 0, effectsQueue = 0, selectionRevision = 0;
    bool operator==(const FilterRuntime&) const = default;
};

struct FilterProbe
{
    uint64_t epoch, frame, recordedAt;
};

enum class FilterAttempt { Unknown, NotExecuted, EffectsSubmitted };

constexpr FilterAttempt ClassifyFilterAttempt(bool submitted, bool untouched, uint64_t techniques) noexcept
{
    if (submitted) return techniques ? FilterAttempt::EffectsSubmitted : FilterAttempt::NotExecuted;
    return untouched && !techniques ? FilterAttempt::NotExecuted : FilterAttempt::Unknown;
}

struct FilterMeasurement
{
    double milliseconds;
    uint64_t frame, ageMs;
    FilterSource source;
    FilterRuntime runtime;
};

struct FilterTimingView
{
    FilterAttempt attempt = FilterAttempt::Unknown;
    std::optional<FilterMeasurement> sample;
};

class FilterTiming
{
public:
    enum class QueueBinding { Known, CallerAtSubmit };

    void BeginSource(FilterSource source, bool continuous) noexcept
    {
        if (continuous && source == source_) return;
        source_ = source;
        runtime_ = {};
        NextEpoch();
    }

    void BindRuntime(FilterRuntime runtime) noexcept
    {
        if (runtime == runtime_) return;
        runtime_ = runtime;
        NextEpoch();
    }

    const FilterSource& Source() const noexcept { return source_; }
    const FilterRuntime& Runtime() const noexcept { return runtime_; }

    std::optional<FilterProbe> Probe(uint64_t now, uint64_t frame, QueueBinding queues = QueueBinding::Known) noexcept
    {
        const bool bound = queues == QueueBinding::Known;
        if (epoch_ == std::numeric_limits<uint64_t>::max() ||
            !source_.stream || !source_.generation || !source_.settings ||
            !runtime_.identity || !runtime_.generation || !runtime_.selectionRevision ||
            bool(source_.consumerQueue) != bound || bool(runtime_.effectsQueue) != bound ||
            (requestedAt_ && (now < *requestedAt_ || now - *requestedAt_ < FilterSampleIntervalMs)))
            return std::nullopt;
        requestedAt_ = now;
        return FilterProbe{epoch_, frame, now};
    }

    bool Complete(FilterProbe probe, double ms, uint64_t now, uint64_t callerQueue = 0) noexcept
    {
        if (probe.epoch != epoch_ || !requestedAt_ || probe.recordedAt > *requestedAt_ || !Recent(probe.recordedAt, now) ||
            bool(callerQueue) == bool(source_.consumerQueue) ||
            !std::isfinite(ms) || ms < 0.0 || ms > 5000.0 ||
            (last_ && probe.recordedAt <= last_->probe.recordedAt))
            return false;
        last_ = Completed{probe, ms, callerQueue};
        return true;
    }

    FilterTimingView Read(FilterAttempt attempt, uint64_t observedAt, uint64_t now, bool runtimeCurrent,
                          uint64_t callerQueue = 0) const noexcept
    {
        if (!Recent(observedAt, now)) return {};
        FilterTimingView view{attempt, std::nullopt};
        if (attempt == FilterAttempt::EffectsSubmitted && runtimeCurrent && last_ && last_->callerQueue == callerQueue &&
            Recent(last_->probe.recordedAt, now)) {
            view.sample = FilterMeasurement{last_->ms, last_->probe.frame, now - last_->probe.recordedAt, source_, runtime_};
            if (callerQueue) view.sample->source.consumerQueue = view.sample->runtime.effectsQueue = callerQueue;
        }
        return view;
    }

private:
    static bool Recent(uint64_t then, uint64_t now) noexcept
    { return now >= then && now - then <= FilterSampleMaxAgeMs; }

    void NextEpoch() noexcept
    {
        if (epoch_ != std::numeric_limits<uint64_t>::max()) ++epoch_;
        requestedAt_.reset();
        last_.reset();
    }

    struct Completed { FilterProbe probe; double ms; uint64_t callerQueue; };
    FilterSource source_;
    FilterRuntime runtime_;
    uint64_t epoch_ = 0;
    std::optional<uint64_t> requestedAt_;
    std::optional<Completed> last_;
};

FilterTimingView ReadFilterTiming() noexcept;
}
