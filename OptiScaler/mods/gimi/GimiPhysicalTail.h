#pragma once

#include <cstdint>

namespace gimi
{
struct PhysicalPackageTail
{
    std::uint64_t session = 0, revision = 0, object = 0, generation = 0, streamEpoch = 0, resourceEpoch = 0;
    std::uint64_t begin = 0, end = 0;
    std::uint32_t stride = 0, rule = UINT32_MAX;
};

struct PhysicalPackageTailUse
{
    std::uint64_t session, revision, object, generation, streamEpoch, resourceEpoch, begin, end;
    std::uint32_t stride, offset;
    bool selectedCustomIndex, actualSavedIa0, explicitIa0, coverageCurrent;
};

constexpr bool AllowsPhysicalPackageTail(const PhysicalPackageTail& tail, const PhysicalPackageTailUse& use) noexcept
{
    return use.selectedCustomIndex && use.actualSavedIa0 && !use.explicitIa0 && use.coverageCurrent &&
        tail.session && tail.session == use.session && tail.revision && tail.revision == use.revision &&
        tail.object && tail.object == use.object && tail.generation && tail.generation == use.generation &&
        tail.streamEpoch == use.streamEpoch && tail.resourceEpoch == use.resourceEpoch &&
        tail.stride && tail.stride == use.stride && !use.offset && tail.rule != UINT32_MAX &&
        tail.begin && tail.begin < tail.end && tail.begin <= use.begin && use.begin < use.end && use.end <= tail.end;
}
}
