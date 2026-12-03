#pragma once

#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>
#include <mods/gimi/GimiDds.h>

namespace zzmi
{
inline constexpr unsigned PixelSlots = 16;
struct MaterialLayout
{
    unsigned slots = 0;
    std::uint64_t textures = 0, samplers = 0;
    std::array<unsigned char, 64> first{}, count{};
};
struct VolatileMaterialLayout
{
    struct Table { UINT first = 0, count = 0; };
    static constexpr UINT MaxDescriptors = 256;
    std::array<Table, 64> tables{};
    std::uint64_t views = 0, samplers = 0;
    // Offset plus one, so zero denotes an unavailable PS register.
    std::array<UINT, PixelSlots> pixel{};
    UINT slots = 0, size = 0;
};
bool DescribeMaterial(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC&, MaterialLayout&) noexcept;
bool DescribeVolatileMaterial(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC&, VolatileMaterialLayout&) noexcept;
unsigned ReflectPixelTextures(D3D12_SHADER_BYTECODE) noexcept;

class MaterialUpload
{
    struct Flight;
    std::unique_ptr<Flight> flight_;
    struct Tracker;
    static Tracker& Uploads();
public:
    MaterialUpload();
    ~MaterialUpload();
    Microsoft::WRL::ComPtr<ID3D12Resource> Add(ID3D12Device*, const gimi::detail::DdsImage&, const std::vector<std::uint8_t>&);
    Microsoft::WRL::ComPtr<ID3D12Fence> Submit();
    static bool Pending() noexcept;
    static void Collect() noexcept;
};
}
