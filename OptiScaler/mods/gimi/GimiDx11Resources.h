#pragma once

#include "GimiDxbcLinkage.h"
#include "GimiResources.h"
#include "GimiDrawCache.h"
#include "GimiSkinningContract.h"
#include <bit>
#include <d3d11_1.h>
#include <d3d11shader.h>
#include <wrl/client.h>

namespace gimi
{
static_assert(dxbc::PixelBindings::ResourceSlots == D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT);
static_assert(dxbc::PixelBindings::SamplerSlots == D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT);

// Game metadata may outlive an invocation. Borrowed D3D operands also need
// explicit COM owners when the metadata is attached to the object itself.
class Dx11GameLease
{
public:
    virtual ~Dx11GameLease() = default;
};

// R495's Dx11LeaseView is borrowed. Exactly one of these typed owners keeps it
// alive; neither an object ID nor view ID is ever interpreted as an address.
// Owning typed OM operand. It never grants a shader-resource read capability.
struct Dx11OutputBinding
{
    std::shared_ptr<const Dx11GameLease> owner;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11Texture2D* texture = nullptr;
    Binding binding;
    ResourceIdentity identity;
    OutputViewMetadata view;
};
class Dx11OwnedTextureLease;
struct Dx11PackageStream
{
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    UINT byteWidth = 0;
};
inline constexpr unsigned DispatchHistoryVertexSlot = 3;
struct Dx11ApmiLayoutSlots
{
    std::array<UINT, GimiVertexSlots> strides{};
    unsigned bound = 0;
    ApmiInheritedColor color;
    unsigned ReplacementOnlyHistory() const noexcept
    { return strides[DispatchHistoryVertexSlot] ? 0u : 1u << DispatchHistoryVertexSlot; }
};
inline Dx11ApmiLayoutSlots ReadDx11ApmiLayout(ID3D11DeviceContext& context, unsigned used) noexcept
{
    Dx11ApmiLayoutSlots slots;
    used &= (1u << GimiVertexSlots) - 1;
    if (!used) return slots;
    std::array<ID3D11Buffer*, GimiVertexSlots> buffers{};
    const UINT count = std::bit_width(used);
    std::array<UINT, GimiVertexSlots> offsets{};
    context.IAGetVertexBuffers(0, count, buffers.data(), slots.strides.data(), offsets.data());
    if ((used & (1u << ApmiColorSlot)) && !slots.strides[ApmiColorSlot])
        slots.color = {buffers[ApmiColorSlot] ? ApmiColorSource::Bound : ApmiColorSource::Null, offsets[ApmiColorSlot]};
    for (UINT slot = 0; slot < count; ++slot)
    {
        if (buffers[slot] && (used & (1u << slot))) slots.bound |= 1u << slot;
        else slots.strides[slot] = 0;
        if (buffers[slot]) buffers[slot]->Release();
    }
    return slots;
}
struct Dx11ApmiVertexLease
{
    std::shared_ptr<const Dx11ApmiCopyTarget> owner;
    Id resource = InvalidId, output = InvalidId;
    std::uint64_t frame = 0;
    bool previous = false;
    std::uint64_t resourceGap = 0;
};
struct Dx11RetainedBinding
{
    Dx11LeaseView value;
    std::shared_ptr<const Dx11StaticResources> statics;
    std::shared_ptr<const Dx11GameLease> game;
    bool stableReadOnly = false;
    // Separate custom texture ownership; descriptor-only aliases are not readable.
    // Never manufactures a game content hash.
    std::shared_ptr<Dx11OwnedTextureLease> ownedTexture;
    bool textureWritten = false; // packet-local real producer; published only on full submit
    Dx11OutputBinding output; // RTV/DSV alias: ownership only, never stableReadOnly/SRV
    Microsoft::WRL::ComPtr<ID3D11Resource> nativeResource;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> nativeView;
    // Bound of the latest observed SO write sequence, not the allocation or
    // proof that a variable-output GS emitted every vertex inside it.
    std::uint64_t streamWriteBegin = 0, streamWriteEnd = 0;
    UINT dispatchWriteEnd = 0;
    // Nonzero only for the actual previous-frame IA binding admitted with this current pose.
    std::uint64_t dispatchHistoryPrimary = 0;
    std::shared_ptr<const Dx11PackageStream> packageStream, dispatchStream;
    std::uint64_t packageWriteBegin = 0, packageWriteEnd = 0;
    Dx11ApmiVertexLease apmiVertex;
    const Dx11PackageStream* PackageVertexStream() const noexcept
    { return dispatchStream ? dispatchStream.get() : packageStream.get(); }
};

// Own the creation-time qualified input layout and shader COM objects together
// with the relevant identity revisions. The executor compares their actual
// current bindings, not a previous draw's pointer-only classification.
class Dx11PixelReplacement;
class Dx11VertexReplacement;
class Dx11PipelineOwner
{
public:
    virtual ~Dx11PipelineOwner() = default;
};
// Creation-reflected original VS contract. Never authorizes replacement shader
// ABI or content identity; these slots are preserved, not exposed to commands.
enum class Dx11VertexReadKind : std::uint8_t { None, TypedBuffer, StructuredBuffer, Texture2D, TextureBuffer };
struct Dx11VertexReadShape
{
    Dx11VertexReadKind kind = Dx11VertexReadKind::None;
    D3D_RESOURCE_RETURN_TYPE returns = D3D_RETURN_TYPE_MIXED;
};
struct Dx11VertexInputs
{
    bool qualified = false;
    std::array<UINT, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> constantBytes{};
    std::array<Dx11VertexReadShape, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> resources{};
    std::uint32_t samplers = 0;
};
// The provider must authenticate exact creation-time COM ownership/generation,
// current unmapped state and complete serial write coverage. No hash/CPU image
// is needed or invented for a game VS input (original or typed added CB).
// A new reader must separately prove its executable range. Never used by aliases.
struct Dx11VertexReadLease
{
    std::shared_ptr<const Dx11GameLease> owner;
    ID3D11Resource* resource = nullptr;
    ID3D11Buffer* buffer = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11Texture2D* texture = nullptr;
    D3D11_BUFFER_DESC bufferDesc{};
    D3D11_TEXTURE2D_DESC textureDesc{};
    std::uint64_t object = 0, generation = 0;
    bool gpuOrdered = false;
    Microsoft::WRL::ComPtr<ID3D11Resource> nativeResource;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> nativeView;
};
struct Dx11PipelineBinding
{
    std::shared_ptr<const Dx11PipelineOwner> owner;
    std::shared_ptr<const LayoutContract> layout;
    ID3D11InputLayout* inputLayout = nullptr;
    ID3D11VertexShader* vertexShader = nullptr;
    ID3D11PixelShader* pixelShader = nullptr;
    QualifiedLayout qualified;
    ShaderIdentity vertexIdentity, pixelIdentity;
    DrawEpochs epochs;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    const Dx11VertexInputs* vertexInputs = nullptr; // retained by owner
    ID3D11DeviceContext1* vertexRangeContext = nullptr; // same context, retained by owner
    ID3D11GeometryShader* geometryShader = nullptr;
    ShaderIdentity geometryIdentity;
    const Dx11VertexInputs* geometryInputs = nullptr;
    const Dx11StreamOutputContract* streamContract = nullptr; // retained by owner
    // Always the ORIGINAL creation-reflected VS/PS fact, never overwritten by
    // a replacement capability. Shape/name alone grants no consumer authority.
    bool iniParameterSlotUnused = false;
    // Created/qualified off-draw. The packet copies this owning capability,
    // retaining source/original/replacement/device through real GPU retirement.
    std::shared_ptr<const Dx11PixelReplacement> pixelReplacement;
    std::shared_ptr<const Dx11VertexReplacement> vertexReplacement;
    const dxbc::PixelBindings* pixelInputs = nullptr; // executable declarations from the original creation bytes
};

inline bool OutputSubresources(const D3D11_TEXTURE2D_DESC& t, OutputViewMetadata& o) noexcept
{
    if (!t.MipLevels || !t.ArraySize || !o.sliceCount || o.mip >= t.MipLevels ||
        o.firstSlice >= t.ArraySize || o.sliceCount > t.ArraySize - o.firstSlice ||
        o.format == DXGI_FORMAT_UNKNOWN) return false;
    const auto first = std::uint64_t(o.firstSlice) * t.MipLevels + o.mip;
    if (first > UINT32_MAX) return false;
    o.firstSubresource = static_cast<UINT>(first); return true;
}
inline bool DescribeOutputView(const D3D11_TEXTURE2D_DESC& t, const D3D11_RENDER_TARGET_VIEW_DESC& d,
                              OutputViewMetadata& o) noexcept
{
    o.depth = false; o.dimension = d.ViewDimension; o.format = d.Format;
    o.mip = o.firstSlice = o.flags = 0; o.sliceCount = 1;
    bool multisample = false;
    switch (d.ViewDimension)
    {
    case D3D11_RTV_DIMENSION_TEXTURE2D: o.mip = d.Texture2D.MipSlice; break;
    case D3D11_RTV_DIMENSION_TEXTURE2DARRAY:
        o.mip = d.Texture2DArray.MipSlice; o.firstSlice = d.Texture2DArray.FirstArraySlice; o.sliceCount = d.Texture2DArray.ArraySize; break;
    case D3D11_RTV_DIMENSION_TEXTURE2DMS: multisample = true; break;
    case D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY:
        multisample = true; o.firstSlice = d.Texture2DMSArray.FirstArraySlice; o.sliceCount = d.Texture2DMSArray.ArraySize; break;
    default: return false;
    }
    return (multisample ? t.SampleDesc.Count > 1 : t.SampleDesc.Count == 1) && OutputSubresources(t, o);
}
inline bool DescribeOutputView(const D3D11_TEXTURE2D_DESC& t, const D3D11_DEPTH_STENCIL_VIEW_DESC& d,
                              OutputViewMetadata& o) noexcept
{
    o.depth = true; o.dimension = d.ViewDimension; o.format = d.Format; o.flags = d.Flags;
    o.mip = o.firstSlice = 0; o.sliceCount = 1;
    bool multisample = false;
    switch (d.ViewDimension)
    {
    case D3D11_DSV_DIMENSION_TEXTURE2D: o.mip = d.Texture2D.MipSlice; break;
    case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
        o.mip = d.Texture2DArray.MipSlice; o.firstSlice = d.Texture2DArray.FirstArraySlice; o.sliceCount = d.Texture2DArray.ArraySize; break;
    case D3D11_DSV_DIMENSION_TEXTURE2DMS: multisample = true; break;
    case D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY:
        multisample = true; o.firstSlice = d.Texture2DMSArray.FirstArraySlice; o.sliceCount = d.Texture2DMSArray.ArraySize; break;
    default: return false;
    }
    return (multisample ? t.SampleDesc.Count > 1 : t.SampleDesc.Count == 1) && OutputSubresources(t, o);
}

// Exact full-resource copy shape for the original Texture2D<float4> t22
// reader. Array/MSAA/non-base mip require a different reader ABI and stay closed.
inline bool DepthCopyShape(const Dx11OutputBinding& source, D3D11_TEXTURE2D_DESC& out,
                           D3D11_SHADER_RESOURCE_VIEW_DESC& srv, UINT& texelBytes) noexcept
{
    const auto& t = source.identity.texture;
    const auto& v = source.view;
    if (!source.owner || !source.dsv || source.rtv || !source.texture ||
        source.identity.knowledge != Knowledge::Known || source.identity.kind != IdentityKind::Texture2D ||
        !v.depth || v.dimension != D3D11_DSV_DIMENSION_TEXTURE2D || v.mip || v.firstSlice ||
        v.sliceCount != 1 || v.firstSubresource || (v.flags & ~(D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL)) ||
        !t.Width || !t.Height || t.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        t.Height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || t.MipLevels != 1 || t.ArraySize != 1 ||
        t.SampleDesc.Count != 1 || t.SampleDesc.Quality || t.Usage != D3D11_USAGE_DEFAULT ||
        t.CPUAccessFlags || t.MiscFlags || !(t.BindFlags & D3D11_BIND_DEPTH_STENCIL) ||
        (t.BindFlags & ~(D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE))) return false;
    out = t; out.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    srv = {}; srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; srv.Texture2D.MipLevels = 1;
    switch (v.format)
    {
    case DXGI_FORMAT_D16_UNORM:
        if (t.Format != DXGI_FORMAT_D16_UNORM && t.Format != DXGI_FORMAT_R16_TYPELESS) return false;
        out.Format = DXGI_FORMAT_R16_TYPELESS; srv.Format = DXGI_FORMAT_R16_UNORM; texelBytes = 2; break;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        if (t.Format != DXGI_FORMAT_D24_UNORM_S8_UINT && t.Format != DXGI_FORMAT_R24G8_TYPELESS) return false;
        out.Format = DXGI_FORMAT_R24G8_TYPELESS; srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; texelBytes = 4; break;
    case DXGI_FORMAT_D32_FLOAT:
        if (t.Format != DXGI_FORMAT_D32_FLOAT && t.Format != DXGI_FORMAT_R32_TYPELESS) return false;
        out.Format = DXGI_FORMAT_R32_TYPELESS; srv.Format = DXGI_FORMAT_R32_FLOAT; texelBytes = 4; break;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        if (t.Format != DXGI_FORMAT_D32_FLOAT_S8X24_UINT && t.Format != DXGI_FORMAT_R32G8X24_TYPELESS) return false;
        out.Format = DXGI_FORMAT_R32G8X24_TYPELESS; srv.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; texelBytes = 8; break;
    default: return false;
    }
    return true;
}
// A new slot owner requires retirement of all existing packet/alias owners.
// Repeated writes to the same destination use immediate-context ordering;
// real fences still release owners, and quarantine still retains them.
enum class OwnedTexturePurpose : std::uint8_t { DepthCopy, OutputDescription };
inline bool TextureDescriptor(const D3D11_TEXTURE2D_DESC& left, const D3D11_TEXTURE2D_DESC& right) noexcept
{
    return left.Width == right.Width && left.Height == right.Height && left.MipLevels == right.MipLevels &&
        left.ArraySize == right.ArraySize && left.Format == right.Format && left.SampleDesc.Count == right.SampleDesc.Count &&
        left.SampleDesc.Quality == right.SampleDesc.Quality && left.Usage == right.Usage && left.BindFlags == right.BindFlags &&
        left.CPUAccessFlags == right.CPUAccessFlags && left.MiscFlags == right.MiscFlags;
}
struct PrivateTextureShape
{
    D3D11_TEXTURE2D_DESC texture{};
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    D3D11_RENDER_TARGET_VIEW_DESC rtv{};
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
    UINT texelBytes = 0;

    bool operator==(const PrivateTextureShape& other) const noexcept
    {
        return TextureDescriptor(texture, other.texture) && texelBytes == other.texelBytes &&
            srv.Format == other.srv.Format && srv.ViewDimension == other.srv.ViewDimension &&
            srv.Texture2D.MostDetailedMip == other.srv.Texture2D.MostDetailedMip && srv.Texture2D.MipLevels == other.srv.Texture2D.MipLevels &&
            rtv.Format == other.rtv.Format && rtv.ViewDimension == other.rtv.ViewDimension &&
            (rtv.Format == DXGI_FORMAT_UNKNOWN || rtv.Texture2D.MipSlice == other.rtv.Texture2D.MipSlice) &&
            dsv.Format == other.dsv.Format && dsv.ViewDimension == other.dsv.ViewDimension && dsv.Flags == other.dsv.Flags &&
            (dsv.Format == DXGI_FORMAT_UNKNOWN || dsv.Texture2D.MipSlice == other.dsv.Texture2D.MipSlice);
    }
};
// Same single-mip/slice/sample ABI as the existing float Texture2D reader.
// The resource family becomes typeless (XXMI MakeTypeless), the actual source
// view selects the typed view. No resize, format conversion or pixel copy.
inline bool DescribePrivateTexture(const Dx11OutputBinding& source, OwnedTexturePurpose purpose,
                                   PrivateTextureShape& shape) noexcept
{
    shape = {};
    if (purpose == OwnedTexturePurpose::DepthCopy || source.view.depth)
    {
        if (!DepthCopyShape(source, shape.texture, shape.srv, shape.texelBytes)) return false;
        if (purpose == OwnedTexturePurpose::OutputDescription)
        {
            shape.texture.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
            shape.dsv.Format = source.view.format; shape.dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            // Fixed XXMI FillOutTex2DDesc creates a new writable DSV (Flags=0).
        }
        return true;
    }
    const auto& t = source.identity.texture; const auto& v = source.view;
    if (!source.owner || !source.rtv || source.dsv || !source.texture ||
        source.identity.knowledge != Knowledge::Known || source.identity.kind != IdentityKind::Texture2D ||
        v.depth || v.dimension != D3D11_RTV_DIMENSION_TEXTURE2D || v.flags || v.mip || v.firstSlice ||
        v.sliceCount != 1 || v.firstSubresource || !t.Width || !t.Height ||
        t.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || t.Height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        t.MipLevels != 1 || t.ArraySize != 1 || t.SampleDesc.Count != 1 || t.SampleDesc.Quality ||
        t.Usage != D3D11_USAGE_DEFAULT || t.CPUAccessFlags || t.MiscFlags ||
        !(t.BindFlags & D3D11_BIND_RENDER_TARGET) ||
        (t.BindFlags & ~(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE))) return false;
    DXGI_FORMAT family = DXGI_FORMAT_UNKNOWN;
    switch (v.format)
    {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: family = DXGI_FORMAT_R32G32B32A32_TYPELESS; shape.texelBytes = 16; break;
    case DXGI_FORMAT_R32G32_FLOAT: family = DXGI_FORMAT_R32G32_TYPELESS; shape.texelBytes = 8; break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_SNORM:
        family = DXGI_FORMAT_R16G16B16A16_TYPELESS; shape.texelBytes = 8; break;
    case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16G16_SNORM:
        family = DXGI_FORMAT_R16G16_TYPELESS; shape.texelBytes = 4; break;
    case DXGI_FORMAT_R32_FLOAT: family = DXGI_FORMAT_R32_TYPELESS; shape.texelBytes = 4; break;
    case DXGI_FORMAT_R10G10B10A2_UNORM: family = DXGI_FORMAT_R10G10B10A2_TYPELESS; shape.texelBytes = 4; break;
    case DXGI_FORMAT_R11G11B10_FLOAT: family = DXGI_FORMAT_R11G11B10_FLOAT; shape.texelBytes = 4; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_SNORM:
        family = DXGI_FORMAT_R8G8B8A8_TYPELESS; shape.texelBytes = 4; break;
    case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R8G8_SNORM:
        family = DXGI_FORMAT_R8G8_TYPELESS; shape.texelBytes = 2; break;
    case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_SNORM:
        family = DXGI_FORMAT_R16_TYPELESS; shape.texelBytes = 2; break;
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_SNORM:
        family = DXGI_FORMAT_R8_TYPELESS; shape.texelBytes = 1; break;
    // MakeTypeless leaves the linear BGRA formats as-is in this fixed XXMI.
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM: family = v.format; shape.texelBytes = 4; break;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: family = DXGI_FORMAT_B8G8R8A8_TYPELESS; shape.texelBytes = 4; break;
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: family = DXGI_FORMAT_B8G8R8X8_TYPELESS; shape.texelBytes = 4; break;
    default: return false; // integer/BC/planar/unknown reader ABI stays closed
    }
    if (t.Format != v.format && t.Format != family) return false;
    shape.texture = t; shape.texture.Format = family;
    shape.texture.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    shape.srv.Format = v.format; shape.srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; shape.srv.Texture2D.MipLevels = 1;
    shape.rtv.Format = v.format; shape.rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    return true;
}
class Dx11OwnedTextureLease final : public Dx11GameLease
{
public:
    PrivateTextureShape shape;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    Binding binding; // SRV lease
    Binding outputBinding; // distinct real RTV/DSV lease, same texture object
    ResourceIdentity identity;
    OwnedTexturePurpose purpose = OwnedTexturePurpose::DepthCopy;
    Id alias = InvalidId; // destination identity; Fakeo1 and Fakeo6 must never share storage
    std::uint64_t bytes = 0;
    bool ordered = false; // initialized by real Copy/Clear, not descriptor creation

    bool SupportsOverlayInput(unsigned input) const noexcept
    {
        if (input == 2) return purpose == OwnedTexturePurpose::DepthCopy;
        return purpose == OwnedTexturePurpose::OutputDescription && (input < 2 ? bool(rtv) : input == 3 && bool(dsv));
    }
};
inline bool MatchesOutputDescription(const Dx11OwnedTextureLease& target, const Dx11OutputBinding& source, Id alias) noexcept
{
    PrivateTextureShape requested;
    return target.purpose == OwnedTexturePurpose::OutputDescription && target.alias == alias &&
        target.texture.Get() != source.texture && DescribePrivateTexture(source, target.purpose, requested) && target.shape == requested;
}
inline bool MatchesDepthCopy(const Dx11OwnedTextureLease& target, const Dx11OutputBinding& source, Id alias) noexcept
{
    PrivateTextureShape requested;
    return target.purpose == OwnedTexturePurpose::DepthCopy && target.alias == alias &&
        target.texture.Get() != source.texture && DescribePrivateTexture(source, target.purpose, requested) && target.shape == requested;
}
// Validate the owned resource AND every cached view, independently of game
// metadata. Shared by raster and native POST preflight; no GPU side effects.
inline bool ValidatePrivateTexture(const Dx11OwnedTextureLease& target, ID3D11Device* device) noexcept
{
    const auto& shape = target.shape;
    if (!target.texture || !target.srv) return false;
    D3D11_TEXTURE2D_DESC desc{}; target.texture->GetDesc(&desc);
    if (!TextureDescriptor(desc, shape.texture)) return false;
    Microsoft::WRL::ComPtr<ID3D11Device> actualDevice; target.texture->GetDevice(&actualDevice);
    if (actualDevice.Get() != device) return false;
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    target.srv->GetResource(&resource);
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{}; target.srv->GetDesc(&srv);
    if (resource.Get() != target.texture.Get() || srv.Format != shape.srv.Format || srv.ViewDimension != shape.srv.ViewDimension ||
        srv.Texture2D.MostDetailedMip || srv.Texture2D.MipLevels != 1) return false;
    if (shape.rtv.Format != DXGI_FORMAT_UNKNOWN)
    {
        if (!target.rtv || target.dsv) return false;
        D3D11_RENDER_TARGET_VIEW_DESC v{}; target.rtv->GetDesc(&v); resource.Reset(); target.rtv->GetResource(&resource);
        if (resource.Get() != target.texture.Get() || v.Format != shape.rtv.Format ||
            v.ViewDimension != shape.rtv.ViewDimension || v.Texture2D.MipSlice) return false;
    }
    else if (shape.dsv.Format != DXGI_FORMAT_UNKNOWN)
    {
        if (!target.dsv || target.rtv) return false;
        D3D11_DEPTH_STENCIL_VIEW_DESC v{}; target.dsv->GetDesc(&v); resource.Reset(); target.dsv->GetResource(&resource);
        if (resource.Get() != target.texture.Get() || v.Format != shape.dsv.Format || v.Flags ||
            v.ViewDimension != shape.dsv.ViewDimension || v.Texture2D.MipSlice) return false;
    }
    else if (target.rtv || target.dsv) return false;
    if (target.rtv || target.dsv)
    {
        const auto& output = target.outputBinding;
        const auto format = target.rtv ? shape.rtv.Format : shape.dsv.Format;
        if (output.object != target.binding.object || !output.view || output.view == target.binding.view ||
            output.generation != target.binding.generation || output.format != static_cast<UINT>(format) ||
            output.stride || output.offset || output.byteSize) return false;
    }
    else if (target.outputBinding.object || target.outputBinding.view) return false;
    return target.binding.object && target.binding.view && target.binding.format == srv.Format &&
        target.binding.generation == target.identity.deviceGeneration && target.identity.object == target.binding.object &&
        target.identity.origin == ResourceOrigin::Custom && !target.identity.contentKnown && !target.identity.hashKnown;
}
inline void ClearPrivateTexture(ID3D11DeviceContext* context, const Dx11OwnedTextureLease& target) noexcept
{
    // Caller preflighted the complete tape and reserved its actual GPU owner.
    if (target.rtv) { const FLOAT zero[4]{}; context->ClearRenderTargetView(target.rtv.Get(), zero); }
    else
    {
        const auto format = static_cast<DXGI_FORMAT>(target.outputBinding.format);
        const bool stencil = format == DXGI_FORMAT_D24_UNORM_S8_UINT || format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        context->ClearDepthStencilView(target.dsv.Get(), stencil ? D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL : D3D11_CLEAR_DEPTH, 0.0f, 0);
    }
}

inline bool ReadDx11RasterConstant(ID3D11DeviceContext* context, Target target,
                                  Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer) noexcept
{
    if (!context || !IsRasterConstant(target) || target.index >= ConstantBufferSlots) return false;
    if (target.kind == TargetKind::VertexConstant) context->VSGetConstantBuffers(target.index, 1, buffer.ReleaseAndGetAddressOf());
    else context->PSGetConstantBuffers(target.index, 1, buffer.ReleaseAndGetAddressOf());
    return true;
}

// Adapter over R495 + the existing serial runtime's retained game registry.
// No registry/hash/decoder is implemented here. Callbacks are bounded and
// noexcept, with no file IO, upload, readback or GPU side effects.
class Dx11ResourceProvider
{
public:
    virtual ~Dx11ResourceProvider() = default;
    // Certifies ALL inputs queried by PrepareDraw remain stable across PRE,
    // physical raster and POST, not only the resources eventually rebound.
    // Requires the current authenticated immediate owner/thread/epochs and a
    // complete write/opaque-boundary observation. Unknown is false.
    virtual bool StableForInvocation(const Dx11PipelineBinding&) const noexcept = 0;
    // Actual getter-derived COM pointers, NOT opaque Binding IDs. Fixed-table
    // lookup only; false for missed creation, pending Map or unknown writes.
    virtual bool RetainVertexRead(ID3D11Resource*, ID3D11ShaderResourceView*,
                                  Dx11VertexReadLease&) const noexcept = 0;
    virtual bool RetainStreamOutput(Dx11StreamOutputBinding&) const noexcept { return false; }
    virtual bool CurrentBinding(Target target, Binding& out) const noexcept = 0;
    virtual bool CurrentMetadataBinding(Target target, Binding& out) const noexcept { return CurrentBinding(target,out); }
    virtual bool CurrentConstantIdentity(Target, std::uint64_t&) const noexcept { return false; }
    virtual bool CurrentCheckBinding(Target target, Binding& out, bool& noCandidates) const noexcept
    { noCandidates = false; return CurrentMetadataBinding(target, out); }
    virtual bool DescribeProperty(Target, Binding, ResourceProperty, float&) const noexcept { return false; }
    virtual bool ReadBufferScalar(Binding, Id, float&) noexcept { return false; }
    virtual bool PrepareBufferClear(Binding, Dx11LeaseView&) const noexcept { return false; }
    virtual std::shared_ptr<class Dx11BufferCompute> BufferComputeOwner() const noexcept { return {}; }
    // Called only if the static resource set did not resolve this exact key.
    // Must supply R495 identity, an owning game lease and current read-only
    // stability. A stale generation/descriptor/view must return false.
    virtual bool ResolveGame(Binding binding, Dx11RetainedBinding& out) const noexcept = 0;
    // Native restoration/reference only: descriptor + real COM owner, no
    // content/hash/sample capability. A new shader reader must qualify separately.
    virtual bool RetainNativeReference(Binding, Dx11RetainedBinding&) const noexcept { return false; }
    virtual bool RetainNativeAlias(Id, Binding, Dx11RetainedBinding&) const noexcept { return false; }
    // Exact retained buffer descriptor for the current IA IB query only.
    // stableReadOnly remains false: this capability cannot bind, alias-read,
    // validate indices, or authorize a raster. Missing owner/epoch is unknown.
    virtual bool DescribeGameIndex(Binding, Dx11RetainedBinding&) const noexcept { return false; }
    virtual bool DescribeGameOutput(Target, Binding, Dx11OutputBinding&) const noexcept { return false; }
    virtual bool ResolveOutputOperand(Binding, Dx11OutputBinding&) const noexcept { return false; }
    virtual bool AcquireDepthCopy(const Dx11OutputBinding&, Id, Dx11RetainedBinding&) noexcept { return false; }
    virtual bool AcquireOutputDescription(const Dx11OutputBinding&, Id, Dx11RetainedBinding&) noexcept { return false; }
    // Descriptor ownership only. The caller must separately prove initialization
    // at the exact reader position or preflight a real private-target clear.
    virtual bool ResolvePrivateTexture(Binding, Dx11RetainedBinding&) const noexcept { return false; }
    // Return an exact window from the immutable block table or game cache.
    // Never scan a whole game index range or hash its bytes on this path.
    virtual bool Indices(const Dx11LeaseView& index, DXGI_FORMAT format,
                         std::uint32_t offset, std::uint32_t first,
                         std::uint32_t count, IndexWindow& out) const noexcept = 0;
    // An original VS constant binding kept in place by a replacement raster.
    // Unlike a new reader, it may register a previously unseen pure CB for
    // write observation after the caller checks the actual device and range.
    virtual bool RetainRasterConstant(ID3D11Buffer* buffer, Dx11VertexReadLease& out) const noexcept
    { return RetainVertexRead(buffer, nullptr, out); }
};

struct Dx11AliasChange
{
    Id resource = InvalidId;
    // Both remain owned during the transaction and real GPU retirement. The
    // runtime also retains committed aliases beyond this invocation. Changes
    // occur in tape order; repeated assignments are not collapsed/reinterpreted.
    Dx11RetainedBinding previous, next;
};
} // namespace gimi
