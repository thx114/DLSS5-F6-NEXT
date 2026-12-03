#pragma once

#include <mods/gimi/GimiCommands.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <memory>
#include <mutex>
#include <span>

namespace zzmi
{
struct MeshPackage;
class OverlayShaders;
std::shared_ptr<OverlayShaders> PrepareOverlayShaders(std::span<const gimi::BackbufferShaderSpec>);

class OverlayRenderer
{
    struct State;
    std::unique_ptr<State> state_;

public:
    OverlayRenderer();
    ~OverlayRenderer();
    bool Pending() const noexcept;
    void Collect() noexcept;
    bool Draw(ID3D12Device*, ID3D12CommandQueue*, IDXGISwapChain3*, const std::shared_ptr<const MeshPackage>&,
              const gimi::BatchView&, const gimi::IniParameterImage&);

    HRESULT BeginResize(IDXGISwapChain*, std::unique_lock<std::recursive_mutex>&) noexcept;
};
}
