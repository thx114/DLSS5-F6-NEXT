#pragma once
#include <cstdint>

namespace source_colour
{
struct BridgeSourceBindings
{
    const void* provider{};
    uint64_t feature{}, generation{}, ordinal{};
    const void* list{};
    const void* queue{};
    const void* output{};
    const void* depth{};
    const void* motion{};

    constexpr bool Matches(const BridgeSourceBindings& current) const noexcept
    {
        return provider && feature && generation && generation != UINT64_MAX && ordinal && ordinal != UINT64_MAX &&
            list && queue && output && depth && motion && output != depth && output != motion && depth != motion &&
            provider == current.provider && feature == current.feature && generation == current.generation &&
            ordinal == current.ordinal && list == current.list && queue == current.queue && output == current.output &&
            depth == current.depth && motion == current.motion;
    }
};
}
