#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mi::textures
{
inline constexpr std::size_t MaxPacks = 16;
inline constexpr std::uint64_t MaxPayloadBytes = 96ull << 20;
inline constexpr std::uint32_t InvalidAsset = UINT32_MAX;

struct AssetFile
{
    std::filesystem::path path;
    std::uint64_t fileBytes = 0;
};

struct Catalog
{
    std::vector<AssetFile> assets;
    std::unordered_map<std::uint32_t, std::uint32_t> matches;
    std::uint32_t missing = 0, shadowed = 0;
    std::uint32_t Find(std::uint32_t hash) const noexcept
    {
        const auto entry = matches.find(hash);
        return entry == matches.end() ? InvalidAsset : entry->second;
    }
};

std::vector<std::filesystem::path> ParsePackList(std::string_view list);
Catalog LoadCatalog(const std::vector<std::filesystem::path>& order);
}
