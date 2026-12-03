// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <d3d11.h>
#include <array>
#include <cstdint>
#include <wrl/client.h>

namespace gimi
{
struct Action;
struct Dx11RetainedBinding;

using Dx11OriginalDraw = void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using Dx11OriginalDrawIndexed = void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using Dx11OriginalDrawIndexedInstanced = void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);

enum class Dx11RasterKind : std::uint8_t { Draw, Indexed, IndexedInstanced };
enum class Dx11RasterPurpose : std::uint8_t { Scene, Overlay };

// An operation, not a second hook ingress. The existing hook owner supplies
// authentic typed trampolines and owns TAA, final-binding observation and return.
struct Dx11RasterCommand
{
    Dx11RasterKind kind = Dx11RasterKind::Draw;
    Dx11RasterPurpose purpose = Dx11RasterPurpose::Scene;
    UINT count = 0, first = 0;
    INT base = 0;
    UINT instances = 1, firstInstance = 0;
    bool originalBoundary = false;
    Dx11OriginalDraw draw = nullptr;
    Dx11OriginalDrawIndexed indexed = nullptr;
    Dx11OriginalDrawIndexedInstanced instanced = nullptr;
    std::array<std::uint64_t, 2> explicitPixelSlots{};
    // Borrowed only for the synchronous physical draw, including the final
    // bindings installed by TAA and texture streaming.
    struct MeshRead
    {
        const Dx11RetainedBinding* binding = nullptr;
        UINT begin = 0, end = 0;
    };
    const Action* action = nullptr;
    std::array<MeshRead, 2> poseReads{}; // current vb0 and previous vb3
    void* observer = nullptr;
    void (*observeAndInvoke)(void*, ID3D11DeviceContext*, const Dx11RasterCommand&) noexcept = nullptr;
    ID3D11Buffer* guardVertex = nullptr;
    ID3D11Buffer* guardIndex = nullptr;
    UINT guardStride = 0, guardOffset = 0, guardIndexOffset = 0;
    DXGI_FORMAT guardIndexFormat = DXGI_FORMAT_UNKNOWN;

    bool CurrentPhysicalBindings(ID3D11DeviceContext* context) const noexcept
    {
        if (!guardVertex) return true;
        Microsoft::WRL::ComPtr<ID3D11Buffer> vertex, index;
        UINT stride = 0, offset = 0, indexOffset = 0;
        DXGI_FORMAT indexFormat{};
        context->IAGetVertexBuffers(0, 1, &vertex, &stride, &offset);
        context->IAGetIndexBuffer(&index, &indexFormat, &indexOffset);
        return vertex.Get() == guardVertex && stride == guardStride && offset == guardOffset &&
            index.Get() == guardIndex && indexFormat == guardIndexFormat && indexOffset == guardIndexOffset;
    }

    bool Valid() const noexcept
    {
        switch (kind)
        {
        case Dx11RasterKind::Draw: return draw && instances == 1 && !firstInstance;
        case Dx11RasterKind::Indexed: return indexed && instances == 1 && !firstInstance;
        case Dx11RasterKind::IndexedInstanced: return instanced != nullptr;
        }
        return false;
    }
    void Invoke(ID3D11DeviceContext* context) const noexcept
    {
        if (observeAndInvoke) observeAndInvoke(observer, context, *this);
        else InvokeOriginal(context);
    }

    void InvokeOriginal(ID3D11DeviceContext* context) const noexcept
    {
        switch (kind)
        {
        case Dx11RasterKind::Draw: draw(context, count, first); break;
        case Dx11RasterKind::Indexed: indexed(context, count, first, base); break;
        case Dx11RasterKind::IndexedInstanced: instanced(context, count, instances, first, base, firstInstance); break;
        }
    }
};
struct Dx11RasterResult
{
    bool called = false, completed = false, effects = false;
};
} // namespace gimi
