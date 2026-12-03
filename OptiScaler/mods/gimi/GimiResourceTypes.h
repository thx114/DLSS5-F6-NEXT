#pragma once

#include <cstdint>

namespace gimi
{
inline constexpr unsigned ConstantBufferSlots = 14;
inline constexpr unsigned GimiVertexSlots = 8;

enum class ResourceUsage : std::uint8_t { Default, Immutable, Dynamic, Staging };
enum class ResourceFormat : std::uint8_t { Unknown, R8Typeless };
enum class ResourceBind : std::uint8_t { None = 0, IndexBuffer = 1, ShaderResource = 2, RenderTarget = 4 };

constexpr ResourceBind operator|(ResourceBind first, ResourceBind second) noexcept
{
    return static_cast<ResourceBind>(static_cast<unsigned>(first) | static_cast<unsigned>(second));
}
constexpr ResourceBind operator&(ResourceBind first, ResourceBind second) noexcept
{
    return static_cast<ResourceBind>(static_cast<unsigned>(first) & static_cast<unsigned>(second));
}

struct BufferResizeRule
{
    std::uint32_t hash = 0, byteWidth = 0, vertexCount = 0, byteStride = 0, uavStride = 0;
    ResourceUsage usage = ResourceUsage::Default;
    bool descriptor = false, matchUsage = false;
};
}
