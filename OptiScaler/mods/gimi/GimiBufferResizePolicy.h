#pragma once

#include "GimiResourceTypes.h"
#include <span>

namespace gimi
{
inline const BufferResizeRule* RocketBufferCapacity(std::span<const BufferResizeRule> rules,
    std::uint32_t hash, bool indexBuffer = false, ResourceUsage usage = ResourceUsage::Default) noexcept
{
    const BufferResizeRule* owner = nullptr;
    const BufferResizeRule* fuzzy = nullptr;
    for (const auto& rule : rules)
    {
        if (!rule.descriptor && rule.hash == hash && (!owner || rule.byteWidth > owner->byteWidth)) owner = &rule;
        if (rule.descriptor && indexBuffer && (!rule.matchUsage || rule.usage == usage) &&
            (!fuzzy || rule.byteWidth > fuzzy->byteWidth)) fuzzy = &rule;
    }
    const auto* match = owner ? owner : fuzzy;
    return match && match->byteWidth ? match : nullptr;
}

inline std::uint32_t RocketUnorderedElements(std::span<const BufferResizeRule> rules,
    std::uint32_t hash, std::uint32_t first, std::uint32_t original) noexcept
{
    std::int64_t count = -1;
    for (const auto& rule : rules)
    {
        if (rule.descriptor || rule.hash != hash || !rule.vertexCount) continue;
        const auto requested = rule.uavStride ? rule.byteWidth / rule.uavStride : rule.vertexCount;
        if (requested > count) count = std::int64_t(requested) - first;
    }
    return count > original ? static_cast<std::uint32_t>(count) : original;
}
}
