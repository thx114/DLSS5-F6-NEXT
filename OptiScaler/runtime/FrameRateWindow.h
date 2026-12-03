// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace FrameTiming
{
inline constexpr uint64_t RateHorizonNs = 400'000'000;
inline constexpr uint64_t RateMaxAgeNs = 3'000'000'000;

inline bool RateIsFresh(uint64_t lastNs, uint64_t nowNs) noexcept
{
    return lastNs && nowNs >= lastNs && nowNs - lastNs <= RateMaxAgeNs;
}

// Retain whole intervals so the rate is always an actual count divided by its
// observed time. Coalescing adjacent short intervals bounds memory at any FPS.
class FrameRateWindow
{
    struct Bucket { uint64_t firstNs, lastNs, count; };
    static constexpr uint64_t BucketNs = 25'000'000;
    static constexpr std::size_t Capacity = RateHorizonNs / BucketNs + 2;
    std::array<Bucket, Capacity> buckets_ {};
    std::size_t front_ = 0, size_ = 0;
    uint64_t count_ = 0;

public:
    struct Sample
    {
        uint64_t firstNs = 0, lastNs = 0, count = 0;
        uint64_t Duration() const noexcept { return lastNs - firstNs; }
        double Hz() const noexcept
        {
            return Duration() ? static_cast<double>(count) * 1e9 / static_cast<double>(Duration()) : 0.0;
        }
    };

    void Reset() noexcept { front_ = size_ = 0; count_ = 0; }

    // Callers authenticate identities and add only positive, consecutive intervals.
    void Push(uint64_t firstNs, uint64_t lastNs, uint64_t count) noexcept
    {
        while (size_ && lastNs - buckets_[front_].lastNs >= RateHorizonNs)
        {
            count_ -= buckets_[front_].count;
            front_ = (front_ + 1) % Capacity;
            --size_;
        }

        count_ += count;
        if (size_)
        {
            auto& last = buckets_[(front_ + size_ - 1) % Capacity];
            if (last.lastNs - last.firstNs < BucketNs)
            {
                last.lastNs = lastNs;
                last.count += count;
                return;
            }
        }
        buckets_[(front_ + size_) % Capacity] = { firstNs, lastNs, count };
        ++size_;
    }

    Sample Read() const noexcept
    {
        if (!size_) return {};
        return { buckets_[front_].firstNs, buckets_[(front_ + size_ - 1) % Capacity].lastNs, count_ };
    }
};
}
