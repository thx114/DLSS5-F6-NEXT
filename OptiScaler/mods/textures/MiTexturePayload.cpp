#include "MiTexturePayload.h"
#include <mods/gimi/GimiPng.h>
#include <array>
#include <fstream>
#include <stdexcept>
#include <algorithm>

namespace mi::textures
{
namespace
{
enum class Samples { Unsupported, ColorLinear, ColorSrgb, Scalar, Pair };

Samples Type(DXGI_FORMAT format) noexcept
{
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC7_UNORM:
        return Samples::ColorLinear;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_BC1_UNORM_SRGB: case DXGI_FORMAT_BC2_UNORM_SRGB: case DXGI_FORMAT_BC3_UNORM_SRGB: case DXGI_FORMAT_BC7_UNORM_SRGB:
        return Samples::ColorSrgb;
    case DXGI_FORMAT_BC4_UNORM: return Samples::Scalar;
    case DXGI_FORMAT_BC5_UNORM: return Samples::Pair;
    default: return Samples::Unsupported;
    }
}

std::uint64_t GpuCharge(const D3D11_TEXTURE2D_DESC& desc) noexcept
{
    std::uint64_t size = 0;
    for (unsigned mip = 0; mip < desc.MipLevels; ++mip)
    {
        gimi::SurfaceLayout footprint{};
        if (!gimi::FormatSurface(desc.Format, (std::max)(1u, desc.Width >> mip), (std::max)(1u, desc.Height >> mip), footprint)) return 0;
        size += (footprint.bytes + 511u) & ~511ull;
    }
    return (size + 65535u) & ~65535ull;
}

}

Payload ReadPayload(const AssetFile& file)
{
    const auto current = std::filesystem::canonical(file.path);
    if (current != file.path) throw std::runtime_error("Texture target changed; reload texture packs");
    std::ifstream stream(current, std::ios::binary | std::ios::ate);
    if (!stream || stream.tellg() != static_cast<std::streamoff>(file.fileBytes) || !file.fileBytes || file.fileBytes > MaxPayloadBytes)
        throw std::runtime_error("Texture file changed, exceeded budget or could not be opened");
    stream.seekg(0);
    Payload data;
    data.bytes.resize(static_cast<std::size_t>(file.fileBytes));
    if (!stream.read(reinterpret_cast<char*>(data.bytes.data()), static_cast<std::streamsize>(data.bytes.size())))
        throw std::runtime_error("Texture file read failed");
    const auto extension = file.path.extension().wstring();
    data.png = CompareStringOrdinal(extension.c_str(), -1, L".png", -1, TRUE) == CSTR_EQUAL;
    std::string error;
    if (!(data.png ? gimi::detail::DecodePng(data.bytes, data.image, MaxPayloadBytes, error)
                   : gimi::detail::DecodeDds(data.bytes, data.image, error))) throw std::runtime_error(error);
    if (!SupportedSource(data.image.descriptor.Format)) throw std::runtime_error("Unsupported sampled texture format");
    return data;
}

bool SupportedSource(DXGI_FORMAT format) noexcept { return Type(format) != Samples::Unsupported; }

ID3D11ShaderResourceView* Views::For(DXGI_FORMAT source) const noexcept
{
    const auto expected = Type(source);
    if (expected == Samples::Unsupported) return nullptr;
    const auto& view = expected == Samples::ColorSrgb ? srgb : linear;
    if (!view) return nullptr;
    if (expected != Samples::ColorSrgb && Type(linearFormat) != expected) return nullptr;
    return view.Get();
}

Views MakeViews(ID3D11Device* device, ID3D11Texture2D* texture, DXGI_FORMAT format, bool dualColor, std::uint64_t bytes)
{
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    Views views;
    const auto create = [&](DXGI_FORMAT interpreted) {
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = interpreted;
        view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view.Texture2D = {0, desc.MipLevels};
        const auto kind = Type(interpreted);
        auto& slot = kind == Samples::ColorSrgb ? views.srgb : views.linear;
        if (FAILED(device->CreateShaderResourceView(texture, &view, &slot)))
            throw std::runtime_error("DX11 texture view creation failed");
        if (kind != Samples::ColorSrgb) views.linearFormat = interpreted;
    };
    create(format);
    if (dualColor) create(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    views.bytes = (bytes + 65535u) & ~65535ull;
    return views;
}

Views CreateViews(ID3D11Device* device, const Payload& data)
{
    using Microsoft::WRL::ComPtr;
    auto desc = data.image.descriptor;
    const bool untagged = data.png && desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
    if (untagged) desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    std::array<D3D11_SUBRESOURCE_DATA, D3D11_REQ_MIP_LEVELS> initial{};
    if (!desc.MipLevels || desc.MipLevels > initial.size() || data.image.mips.size() != desc.MipLevels)
        throw std::runtime_error("Unexpected sampled texture subresources");
    std::uint64_t bytes = 0;
    for (unsigned mip = 0; mip < desc.MipLevels; ++mip)
    {
        const auto& part = data.image.mips[mip];
        initial[mip] = {data.bytes.data() + part.offset, part.rowPitch, part.slicePitch};
        bytes += part.slicePitch;
    }
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, initial.data(), &texture))) throw std::runtime_error("DX11 texture creation failed");
    return MakeViews(device, texture.Get(), data.image.descriptor.Format, untagged,
        (std::max)(bytes, GpuCharge(data.image.descriptor)));
}
}
