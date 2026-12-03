#pragma once

#include <hooks/Reflex_Hooks.h>
#include <cmath>

namespace ReflexMonitor
{
inline std::optional<double> DriverLatencyMs(const ReflexHooks::TimingReportSnapshot& sample)
{
    const auto& latency = sample.simulationLatencyMs;
    return !sample.markerOnly && latency && std::isfinite(*latency) && *latency > 0.0 ? latency : std::nullopt;
}

inline const ReflexHooks::TimingReportSnapshot& Read()
{
    static ReflexHooks::TimingReportSnapshot sample {};
    static ULONGLONG polled = 0;
    const auto now = GetTickCount64();
    if (!polled || now - polled >= 100)
    {
        if (!ReflexHooks::updateTimingData(sample)) sample = {};
        polled = now;
    }
    return sample;
}
}
