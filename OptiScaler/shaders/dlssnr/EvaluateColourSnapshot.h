#pragma once
#include <d3d12.h>
#include <wrl/client.h>

namespace DlssNr::EvaluateColour
{
constexpr DXGI_FORMAT View(DXGI_FORMAT storage)
{
    switch (storage)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM: return storage;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}
inline bool Prepare(ID3D12Device* device, const D3D12_RESOURCE_DESC& source,
                    Microsoft::WRL::ComPtr<ID3D12Resource>& target)
{
    auto want = source;
    want.Format = View(source.Format); want.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (!device || want.Format == DXGI_FORMAT_UNKNOWN || want.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        want.MipLevels != 1 || want.DepthOrArraySize != 1 || want.SampleDesc.Count != 1) return false;
    if (target)
    {
        const auto have = target->GetDesc();
        if (have.Format == want.Format && have.Width == want.Width && have.Height == want.Height) return true;
    }
    Microsoft::WRL::ComPtr<ID3D12Resource> replacement;
    D3D12_HEAP_PROPERTIES heap {}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &want,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&replacement)))) return false;
    target.Swap(replacement);
    return true;
}
inline void Record(ID3D12GraphicsCommandList* list, ID3D12Resource* output, ID3D12Resource* snapshot,
                   D3D12_RESOURCE_STATES arrival)
{
    D3D12_RESOURCE_BARRIER transition {};
    transition.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    transition.Transition = {output, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, arrival, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &transition);
    list->CopyResource(snapshot, output);
    transition.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    transition.Transition.StateAfter = arrival;
    list->ResourceBarrier(1, &transition);
}
}
