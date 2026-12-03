// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <array>
#include <utility>

namespace taa {
// Owned by a frozen PassDx11 slot. DX12 opens each texture once; the regular
// bridge fences order the compute/copy producer, SR and FG against slot reuse.
class SharedInputsDx11 final {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
public:
    enum Index { Color, Depth, Motion, Count };
    struct Pair {
        Ptr<ID3D11Texture2D> producer;
        Ptr<ID3D12Resource> consumer;
        D3D11_TEXTURE2D_DESC desc{};
    };
private:
    std::array<Pair, Count> pairs_;
    Ptr<ID3D12Device> device_;
    bool quarantined_ = false;

    static bool CreatePair(ID3D11Device* producer, ID3D12Device* consumer,
        D3D11_TEXTURE2D_DESC desc, bool nt, Pair& pair) noexcept {
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | (nt ? D3D11_RESOURCE_MISC_SHARED_NTHANDLE : 0);
        Pair result;
        Ptr<IDXGIResource1> dxgi;
        if (FAILED(producer->CreateTexture2D(&desc, nullptr, &result.producer)) ||
            FAILED(result.producer.As(&dxgi))) return false;
        HANDLE handle = nullptr;
        const auto exported = nt
            ? dxgi->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle)
            : dxgi->GetSharedHandle(&handle);
        if (FAILED(exported) || !handle || handle == INVALID_HANDLE_VALUE) return false;
        const auto opened = consumer->OpenSharedHandle(handle, IID_PPV_ARGS(&result.consumer));
        if (nt) CloseHandle(handle);
        if (FAILED(opened) || !result.consumer) return false;
        const auto actual = result.consumer->GetDesc();
        if (actual.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || actual.Width != desc.Width ||
            actual.Height != desc.Height || actual.Format != desc.Format || actual.DepthOrArraySize != 1 ||
            actual.MipLevels != 1 || actual.SampleDesc.Count != 1 || actual.SampleDesc.Quality ||
            !(actual.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) ||
            (actual.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) return false;
        result.desc = desc;
        pair = std::move(result);
        return true;
    }
public:
    bool Create(ID3D11Device* producer, ID3D12Device* consumer, const D3D11_TEXTURE2D_DESC& color,
        bool legacyOnly) noexcept {
        if (!producer || !consumer || device_ || quarantined_) return false;
        std::array<Pair, Count> pairs;
        for (unsigned i = 0; i < Count; ++i) {
            auto desc = color;
            if (i != Color) {
                desc.Format = i == Depth ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32_FLOAT;
                desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
            }
            // Some D3D11 drivers allow legacy sharing for R32G32_FLOAT only.
            // Use the identical typed surface, without reducing guide precision.
            if ((legacyOnly || !CreatePair(producer, consumer, desc, true, pairs[i])) &&
                !CreatePair(producer, consumer, desc, false, pairs[i])) return false;
        }
        pairs_ = std::move(pairs);
        device_ = consumer;
        return true;
    }
    const Pair& operator[](Index index) const noexcept { return pairs_[index]; }
    bool Matches(ID3D12Device* device) const noexcept { return device && device_.Get() == device && !quarantined_; }
    bool Quarantined() const noexcept { return quarantined_; }
    void Quarantine() noexcept { quarantined_ = true; }
};
} // namespace taa
