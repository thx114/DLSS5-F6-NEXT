#pragma once

#include "MiTexturePayload.h"
#include <memory>

namespace mi::textures
{
class TextureStorage
{
public:
    virtual ~TextureStorage() = default;
    virtual Views TryLoad(const AssetFile&, ID3D11Device*) noexcept = 0;
};

std::shared_ptr<TextureStorage> NewTextureStorage();
void PackTexture(const std::filesystem::path& runtime, const std::filesystem::path& dds,
                 const std::filesystem::path& destination);
}
