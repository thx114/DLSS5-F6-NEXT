#pragma once

#include "GimiPlan.h"
#include <d3d11_1.h>

namespace gimi
{
static_assert(ConstantBufferSlots == D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT);

constexpr bool MatchesDx11Usage(ResourceUsage expected, D3D11_USAGE actual) noexcept
{
    switch (expected)
    {
    case ResourceUsage::Default: return actual == D3D11_USAGE_DEFAULT;
    case ResourceUsage::Immutable: return actual == D3D11_USAGE_IMMUTABLE;
    case ResourceUsage::Dynamic: return actual == D3D11_USAGE_DYNAMIC;
    case ResourceUsage::Staging: return actual == D3D11_USAGE_STAGING;
    }
    return false;
}

constexpr bool MatchesDx11Bindings(ResourceBind expected, UINT actual) noexcept
{
    constexpr UINT supported = D3D11_BIND_INDEX_BUFFER | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (actual & ~supported) return false;
    auto logical = ResourceBind::None;
    if (actual & D3D11_BIND_INDEX_BUFFER) logical = logical | ResourceBind::IndexBuffer;
    if (actual & D3D11_BIND_SHADER_RESOURCE) logical = logical | ResourceBind::ShaderResource;
    if (actual & D3D11_BIND_RENDER_TARGET) logical = logical | ResourceBind::RenderTarget;
    return logical == expected;
}

constexpr bool MatchesDx11Format(ResourceFormat expected, DXGI_FORMAT actual) noexcept
{
    switch (expected)
    {
    case ResourceFormat::Unknown: return actual == DXGI_FORMAT_UNKNOWN;
    case ResourceFormat::R8Typeless: return actual == DXGI_FORMAT_R8_TYPELESS;
    }
    return false;
}

constexpr bool MatchesDx11Descriptor(const OverrideSpec& rule, const D3D11_BUFFER_DESC& actual) noexcept
{
    return rule.matchKind == OverrideMatchKind::BufferDescriptor &&
        MatchesDx11Usage(rule.usage, actual.Usage) && MatchesDx11Bindings(rule.bindFlags, actual.BindFlags);
}

constexpr bool MatchesDx11Descriptor(const OverrideSpec& rule, const D3D11_TEXTURE2D_DESC& actual) noexcept
{
    return rule.matchKind == OverrideMatchKind::Texture2DDescriptor &&
        MatchesDx11Usage(rule.usage, actual.Usage) && MatchesDx11Bindings(rule.bindFlags, actual.BindFlags) &&
        MatchesDx11Format(rule.resourceFormat, actual.Format);
}
}
