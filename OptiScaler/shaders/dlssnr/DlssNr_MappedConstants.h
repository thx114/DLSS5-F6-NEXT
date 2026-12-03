#pragma once

#include <d3d12.h>
#include <d3dx/d3dx12.h>
#include <wrl/client.h>
#include <cstring>
#include <type_traits>

template <size_t Capacity>
class DlssNrMappedConstants
{
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    void* mapped = nullptr;

  public:
    DlssNrMappedConstants() = default;
    DlssNrMappedConstants(const DlssNrMappedConstants&) = delete;
    DlssNrMappedConstants& operator=(const DlssNrMappedConstants&) = delete;

    ~DlssNrMappedConstants()
    {
        if (mapped) resource->Unmap(0, nullptr);
    }

    HRESULT Init(ID3D12Device* device)
    {
        if (!device || resource) return E_UNEXPECTED;
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(Capacity);
        auto result = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(resource.GetAddressOf()));
        if (FAILED(result)) return result;
        const D3D12_RANGE noRead {};
        return resource->Map(0, &noRead, &mapped);
    }

    ID3D12Resource* Get() const { return resource.Get(); }

    template <typename Constants>
    void Write(const Constants& constants)
    {
        static_assert(sizeof(Constants) <= Capacity && std::is_trivially_copyable_v<Constants>);
        std::memcpy(mapped, &constants, sizeof(constants));
    }
};
