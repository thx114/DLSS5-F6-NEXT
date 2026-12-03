#pragma once

#include <cmath>

namespace NrCaptureCountdown
{
class OneShot
{
    static constexpr double DelayMs = 3000.0;
    bool armed_ = false;
    double deadline_ = 0.0;

public:
    bool Armed() const noexcept { return armed_; }
    bool CountingDown() const noexcept { return armed_ && deadline_ != 0.0; }
    void Arm() noexcept { armed_ = true; deadline_ = 0.0; }
    void Cancel() noexcept { armed_ = false; deadline_ = 0.0; }

    bool Tick(double now, bool menuOpen) noexcept
    {
        if (!armed_) return false;
        if (menuOpen) deadline_ = 0.0;
        else if (!CountingDown()) deadline_ = now + DelayMs;
        else if (now >= deadline_)
        {
            Cancel();
            return true;
        }
        return false;
    }

    int SecondsLeft(double now) const noexcept
    {
        if (!CountingDown() || now >= deadline_) return 0;
        return static_cast<int>(std::ceil((deadline_ - now) / 1000.0));
    }
};
}
