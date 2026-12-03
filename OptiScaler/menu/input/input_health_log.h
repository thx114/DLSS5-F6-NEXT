#pragma once

#include <cstdint>
#include <utility>

namespace OptiInput
{
struct HealthLogDecision
{
    bool emit = false;
    std::uint64_t foldedModePollChanges = 0;
};

class HealthLogLimiter
{
public:
    HealthLogDecision Observe(bool debugEnabled, std::uint64_t nowMs, bool importantChanged,
                              bool modeOrPollChanged, bool heartbeat) noexcept
    {
        if (!debugEnabled)
        {
            started_ = false;
            folded_ = 0;
            return {};
        }

        const bool modeReportDue = nowMs - lastLogMs_ >= 1000 && (modeOrPollChanged || folded_ != 0);
        if (!started_ || importantChanged || heartbeat || modeReportDue)
        {
            started_ = true;
            lastLogMs_ = nowMs;
            return { true, std::exchange(folded_, 0) };
        }

        folded_ += modeOrPollChanged;
        return {};
    }

private:
    bool started_ = false;
    std::uint64_t lastLogMs_ = 0;
    std::uint64_t folded_ = 0;
};
}
