#pragma once

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <span>

namespace zzmi
{
// File layout used by the native mesh producer. Both streams are indexed by the package IB.
struct SkinInfluence { float weights[4]; uint32_t bones[4]; };
static_assert(sizeof(SkinInfluence) == 32);
struct SkinPalette
{
    D3D12_GPU_VIRTUAL_ADDRESS address = 0;
    uint32_t matrices = 0;
};

class SkinningPipeline
{
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_, copyPalette_;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> originalDraw_, posedDraw_, motionDraw_;
public:
    explicit SkinningPipeline(ID3D12Device* device);
    static uint32_t RequiredBones(std::span<const unsigned char> influences);
    ID3D12CommandSignature* OriginalDraw() const noexcept { return originalDraw_.Get(); }
    ID3D12CommandSignature* PosedDraw(bool motion) const noexcept { return motion ? motionDraw_.Get() : posedDraw_.Get(); }
    void Snapshot(ID3D12GraphicsCommandList*, SkinPalette, D3D12_GPU_VIRTUAL_ADDRESS) const;
    // Record on a compute/direct list owned by the caller. Inputs must be readable by CS,
    // output must be in UAV state. The caller owns barriers, list state and GPU retirement.
    void Record(ID3D12GraphicsCommandList* list, const D3D12_VERTEX_BUFFER_VIEW& rest,
                const D3D12_VERTEX_BUFFER_VIEW& influences, SkinPalette palette,
                uint32_t requiredBones, const D3D12_VERTEX_BUFFER_VIEW& output) const;
};
}
