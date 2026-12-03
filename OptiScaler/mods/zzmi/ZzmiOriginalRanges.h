#pragma once

#include <cstdint>
#include <vector>

namespace zzmi
{
struct OriginalRange { std::uint32_t first, count; };

inline bool AppendTriangles(std::vector<OriginalRange>& ranges, std::uint32_t limit, std::uint32_t first, std::uint32_t count)
{
    if (!count || first % 3 || count % 3 || first > limit || count > limit - first) return false;
    if (!ranges.empty())
    {
        auto& prior = ranges.back();
        const auto end = prior.first + prior.count;
        if (first < end) return false;
        if (first == end) { prior.count += count; return true; }
    }
    ranges.push_back({first, count});
    return true;
}
}
