#pragma once

#include "MiTextureCatalog.h"
#include <mods/gimi/GimiDds.h>
#include <wrl/client.h>

namespace mi::textures
{
struct Payload
{
    gimi::detail::DdsImage image;
    std::vector<std::uint8_t> bytes;
    bool png = false;
};

Payload ReadPayload(const AssetFile&);

struct Views
{
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> linear, srgb;
    DXGI_FORMAT linearFormat = DXGI_FORMAT_UNKNOWN;
    std::uint64_t bytes = 0;
    bool directStorage = false;
    unsigned storageSupport = 0;
    ID3D11ShaderResourceView* For(DXGI_FORMAT source) const noexcept;
};
bool SupportedSource(DXGI_FORMAT) noexcept;
Views CreateViews(ID3D11Device*, const Payload&);
Views MakeViews(ID3D11Device*, ID3D11Texture2D*, DXGI_FORMAT, bool dualColor, std::uint64_t bytes);
}
