#pragma once

#include "GimiIdentity.h"

namespace gimi
{
// Only this UAV-capable shape receives a CPU mirror from the covered
// CreateBuffer path. The runtime revokes it before the first writable binding
// or direct write, so matching and execution must also require contentKnown.
inline bool IsObservedIndexUav(const D3D11_BUFFER_DESC& desc) noexcept
{
    constexpr UINT required = D3D11_BIND_INDEX_BUFFER | D3D11_BIND_UNORDERED_ACCESS;
    constexpr UINT allowed = required | D3D11_BIND_SHADER_RESOURCE;
    return desc.ByteWidth && desc.Usage == D3D11_USAGE_DEFAULT &&
        (desc.BindFlags & required) == required && !(desc.BindFlags & ~allowed) &&
        !desc.CPUAccessFlags && !desc.MiscFlags && !desc.StructureByteStride;
}
inline bool HasObservedIndexContent(const ResourceIdentity& identity, UINT format) noexcept
{
    return identity.origin == ResourceOrigin::Game && identity.kind == IdentityKind::Buffer &&
        identity.hashKnown && identity.contentKnown &&
        (format == DXGI_FORMAT_R16_UINT || format == DXGI_FORMAT_R32_UINT) &&
        IsObservedIndexUav(identity.buffer);
}
}
