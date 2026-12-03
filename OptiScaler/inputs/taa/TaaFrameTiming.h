// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "TaaProfile.h"
#include <chrono>

namespace taa {
// CPU cadence of accepted source inputs, never display FPS or GPU completion.
// Keep the anchor in the session so another camera/provider cannot advance it.
class FrameTiming {
public:
    using Clock = std::chrono::steady_clock;
    struct Sample {
        uint64_t source = 0;
        Profile input;
        Clock::time_point time{};
        float deltaMs = 0;
        bool reset = true;
    };

    Sample Measure(uint64_t source, const Profile& input, Clock::time_point now = Clock::now()) const noexcept {
        Sample sample{source, input, now};
        if (last_.source && now > last_.time) {
            const auto elapsed = now - last_.time;
            sample.deltaMs = std::chrono::duration<float, std::milli>(elapsed).count();
            sample.reset = source <= last_.source || source - last_.source != 1 || input != last_.input ||
                           elapsed > std::chrono::milliseconds(500);
        }
        return sample;
    }
    // Attempted Evaluate or plain NGX success without current output does not
    // establish the history used to measure the next input's interval.
    void Accept(const Sample& sample) noexcept { last_ = sample; }

private:
    Sample last_;
};
} // namespace taa
