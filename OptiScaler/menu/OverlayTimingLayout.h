#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>

namespace OverlayTimingLayout
{
struct ReportSpan
{
    double startFraction;
    double lengthFraction;
};

struct Sample
{
    std::optional<ReportSpan> sameReport;
    std::optional<double> durationMs;
};

struct IntervalRow
{
    std::size_t index;
    double beginMs;
    double endMs;
    bool estimated = false;
};

struct DurationRow
{
    std::size_t index;
    double milliseconds;
};

template<std::size_t Count>
struct Layout
{
    std::array<IntervalRow, Count> intervals {};
    std::array<DurationRow, Count> durations {};
    std::size_t intervalCount = 0;
    std::size_t durationCount = 0;
};

template<std::size_t Count>
Layout<Count> Build(double reportMs, const std::array<Sample, Count>& samples)
{
    Layout<Count> layout;
    const bool hasReport = std::isfinite(reportMs) && reportMs > 0.0;
    constexpr double normalizedLimit = 1.0 + 8.0 * std::numeric_limits<double>::epsilon();

    for (std::size_t index = 0; index < Count; ++index)
    {
        const auto& sample = samples[index];
        if (hasReport && sample.sameReport)
        {
            const auto [start, length] = *sample.sameReport;
            const double end = start + length;
            if (start >= 0.0 && length >= 0.0 && end <= normalizedLimit)
            {
                layout.intervals[layout.intervalCount++] = {
                    index, (std::min)(start, 1.0) * reportMs, (std::min)(end, 1.0) * reportMs
                };
                continue;
            }
        }
        if (sample.durationMs && std::isfinite(*sample.durationMs) && *sample.durationMs >= 0.0)
            layout.durations[layout.durationCount++] = { index, *sample.durationMs };
    }

    std::sort(layout.intervals.begin(), layout.intervals.begin() + layout.intervalCount,
        [](const IntervalRow& lhs, const IntervalRow& rhs) {
            if (lhs.beginMs != rhs.beginMs)
                return lhs.beginMs < rhs.beginMs;
            return lhs.index < rhs.index;
        });
    return layout;
}

template<std::size_t Count, std::size_t Stages>
double PlaceEstimates(Layout<Count>& layout, double frameMs, std::size_t gpuStage,
                      const std::array<std::size_t, Stages>& sequence, std::size_t simulationStage)
{
    double range = std::isfinite(frameMs) && frameMs > 0.0 ? frameMs : 0.0;
    double cursor = 0.0;
    std::array<const IntervalRow*, Count> measured {};
    for (std::size_t index = 0; index < layout.intervalCount; ++index)
    {
        const auto& row = layout.intervals[index];
        measured[row.index] = &row;
    }
    std::array<std::optional<double>, Count> durations {};
    for (std::size_t index = 0; index < layout.durationCount; ++index)
        durations[layout.durations[index].index] = layout.durations[index].milliseconds;

    if (durations[simulationStage])
    {
        const double end = *durations[simulationStage];
        layout.intervals[layout.intervalCount++] = { simulationStage, 0.0, end, true };
        range = (std::max)(range, end);
        cursor = end;
    }
    if (measured[simulationStage])
        cursor = measured[simulationStage]->endMs;
    if (measured[gpuStage])
        cursor = measured[gpuStage]->beginMs;
    for (std::size_t index = 0; index < Stages;)
    {
        if (const auto* row = measured[sequence[index]])
        {
            cursor = row->endMs;
            ++index;
            continue;
        }
        const auto first = index;
        double sum = 0.0;
        while (index < Stages && !measured[sequence[index]])
            sum += durations[sequence[index++]].value_or(0.0);
        const double anchor = index < Stages ? measured[sequence[index]]->beginMs :
            measured[gpuStage] ? measured[gpuStage]->endMs : range;
        cursor = (std::max)(cursor, anchor - sum);
        for (auto pos = first; pos < index; ++pos)
        {
            const auto stage = sequence[pos];
            if (!durations[stage]) continue;
            const double end = cursor + *durations[stage];
            layout.intervals[layout.intervalCount++] = {stage, cursor, end, true};
            cursor = end;
            range = (std::max)(range, end);
        }
    }
    std::sort(layout.intervals.begin(), layout.intervals.begin() + layout.intervalCount,
        [](const auto& left, const auto& right) {
            return left.beginMs == right.beginMs ? left.index < right.index : left.beginMs < right.beginMs;
        });
    return range;
}

template<std::size_t Count>
struct DisplayIntervals
{
    const IntervalRow* first = nullptr;
    const IntervalRow* last = nullptr;
    std::array<const IntervalRow*, Count> middle {};
    std::size_t middleCount = 0;
};

template<std::size_t Count>
DisplayIntervals<Count> PinDisplayIntervals(const Layout<Count>& layout, std::size_t first, std::size_t last)
{
    DisplayIntervals<Count> display;
    for (std::size_t index = 0; index < layout.intervalCount; ++index)
    {
        const auto& row = layout.intervals[index];
        if (row.index == first)
            display.first = &row;
        else if (row.index == last)
            display.last = &row;
        else
            display.middle[display.middleCount++] = &row;
    }
    return display;
}
}
