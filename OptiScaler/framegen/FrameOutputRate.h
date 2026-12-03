#pragma once
#include <runtime/FrameRateWindow.h>
#include <cstdint>

namespace framegen
{
// The provider supplies the number of outputs over each observed interval.
// This is not a scanout counter or a generated-frame identity.
struct OutputRate
{
    uintptr_t api = 0;
    uint32_t viewport = 0;
    uint64_t firstNs = 0, lastNs = 0, frames = 0, sequence = 0;
    double hz = 0;
    bool known = false;
};

class OutputRateWindow
{
    static constexpr uint64_t minWindowNs = 250'000'000;
    FrameTiming::FrameRateWindow window_;
    uint64_t previousSequence_ = 0, previousEndNs_ = 0;
    uintptr_t previousApi_ = 0;
    uint32_t previousViewport_ = 0;

public:
    void Reset() noexcept { *this = {}; }
    void Observe(uintptr_t api, uint32_t viewport, uint64_t sequence, uint64_t previousSequence,
                 uint64_t beginNs, uint64_t endNs, uint32_t frames, bool valid) noexcept
    {
        if (!valid || !api || !sequence || !beginNs || endNs <= beginNs ||
            !FrameTiming::RateIsFresh(beginNs, endNs))
        {
            Reset();
            return;
        }
        if (previousSequence_ && (api != previousApi_ || viewport != previousViewport_ ||
            previousSequence != previousSequence_ || sequence != previousSequence_ + 1 || beginNs != previousEndNs_))
            Reset();
        window_.Push(beginNs, endNs, frames);
        previousApi_ = api;
        previousViewport_ = viewport;
        previousSequence_ = sequence;
        previousEndNs_ = endNs;
    }
    OutputRate Read(uint64_t nowNs) const noexcept
    {
        const auto measured = window_.Read();
        if (measured.Duration() < minWindowNs || !FrameTiming::RateIsFresh(measured.lastNs, nowNs)) return {};
        return { previousApi_, previousViewport_, measured.firstNs, measured.lastNs, measured.count,
                 previousSequence_, measured.Hz(), true };
    }
};
}
