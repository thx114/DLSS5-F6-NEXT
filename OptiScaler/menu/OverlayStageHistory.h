#pragma once

#include <runtime/PipelineTiming.h>

namespace menu
{
template <size_t Capacity> class OverlayStageHistory
{
    static_assert(Capacity > 0);
    std::array<float, Capacity> values {};
    size_t size = 0;
    size_t next = 0;
    uint64_t lastSequence = 0;
    uint64_t lastTick = 0;
    uint64_t lastOwner = 0;

  public:
    void Observe(uint64_t owner, const PipelineTiming::StageSample& sample) noexcept
    {
        if (owner != lastOwner || !owner || !sample.fresh || sample.updatedTickMs < lastTick ||
            sample.updatedTickMs - lastTick > PipelineTiming::BridgeSrFreshnessMs ||
            sample.samples < lastSequence)
        {
            next = size = 0;
            lastTick = lastSequence = 0;
        }
        lastOwner = owner;
        if (!owner || !sample.fresh || sample.samples == lastSequence) return;
        values[next] = static_cast<float>(sample.lastMs);
        next = (next + 1) % Capacity;
        if (size < Capacity) ++size;
        lastTick = sample.updatedTickMs;
        lastSequence = sample.samples;
    }

    int Count() const noexcept { return static_cast<int>(size); }
    float At(size_t index) const noexcept { return values[(next + Capacity - size + index) % Capacity]; }
};
}
