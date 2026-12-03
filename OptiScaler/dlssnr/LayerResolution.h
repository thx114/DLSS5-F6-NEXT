#pragma once
#include "PassLimits.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <optional>

namespace DlssNr::LayerResolution
{
inline constexpr unsigned MinPercent = 25, MaxPercent = 200;

class Percent
{
    std::atomic<unsigned> percent {};
    static unsigned Encode(std::optional<unsigned> value)
    {
        return value.value_or(0) ? std::clamp(*value, MinPercent, MaxPercent) : 0;
    }
public:
    unsigned value_or(unsigned fallback) const
    {
        const auto current = percent.load(std::memory_order_relaxed);
        return current ? current : fallback;
    }
    std::optional<unsigned> Read() const
    {
        const auto current = value_or(0);
        return current ? std::optional<unsigned>(current) : std::nullopt;
    }
    void Store(std::optional<unsigned> value) { percent.store(Encode(value), std::memory_order_relaxed); }
    void LoadIfAbsent(std::optional<unsigned> value)
    {
        unsigned absent = 0;
        percent.compare_exchange_strong(absent, Encode(value), std::memory_order_relaxed);
    }
};

struct Scales
{
    float shared;
    unsigned count;
    std::array<float, MaxPassCount> layer {};
};

template<class Options>
Scales Resolve(float core, unsigned count, const Options& overrides)
{
    core = std::isfinite(core) ? std::clamp(core, .25f, 2.f) : 1.f;
    Scales scales {core, ClampPassCount(count)};
    scales.layer.fill(core);
    if (scales.count == 1) return scales;
    for (unsigned pass = 0; pass < scales.count; ++pass)
        if (const auto percent = overrides[pass].value_or(0u); percent)
            scales.layer[pass] = std::clamp(percent, MinPercent, MaxPercent) / 100.f;
    scales.shared = *std::max_element(scales.layer.begin(), scales.layer.begin() + scales.count);
    return scales;
}

struct Extent
{
    unsigned width {}, height {};
    bool operator==(const Extent&) const = default;
};

struct Plan
{
    std::array<Extent, MaxPassCount> custom {};
    std::array<unsigned, MaxPassCount> owner {};
    unsigned conversions {};
    Extent For(unsigned pass, Extent shared) const { return custom[pass].width ? custom[pass] : shared; }
};

template<class Round>
Plan Layout(const Scales& scales, Extent native, Extent shared, bool packed, Round round)
{
    Plan plan {};
    for (unsigned pass = 0; pass < scales.count; ++pass)
    {
        if (scales.layer[pass] == scales.shared) continue;
        const auto axis = [&](unsigned frame, unsigned base) {
            const float pixels = packed ? base * (scales.layer[pass] / scales.shared) : frame * scales.layer[pass];
            return round(std::max(1u, static_cast<unsigned>(pixels + .5f)), packed ? base : frame);
        };
        const Extent extent {axis(native.width, shared.width), axis(native.height, shared.height)};
        if (extent == shared) continue;
        const auto found = std::find(plan.custom.begin(), plan.custom.begin() + pass, extent);
        plan.owner[pass] = static_cast<unsigned>(found - plan.custom.begin());
        plan.custom[pass] = extent;
        plan.conversions += 2;
    }
    return plan;
}
}
