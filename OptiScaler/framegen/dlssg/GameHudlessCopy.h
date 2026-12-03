// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <d3d12.h>
namespace dlssg::hudless {
inline bool RowColour(DXGI_FORMAT format) {
    switch(format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:case DXGI_FORMAT_R11G11B10_FLOAT:return true;
    default:return false;
    }
}
inline bool Record(ID3D12GraphicsCommandList* list,ID3D12Resource* source,ID3D12Resource* target,
                   D3D12_RESOURCE_STATES sourceState,bool flip) {
    if(!list||!source||!target||source==target)return false;
    const auto s=source->GetDesc(),t=target->GetDesc();
    if(s.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D||s.DepthOrArraySize!=1||s.MipLevels!=1||
       s.SampleDesc.Count!=1||s.Width!=t.Width||s.Height!=t.Height||s.Format!=t.Format||
       (flip&&!RowColour(s.Format)))return false;
    const auto transition=[&](D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to){
        if(from==to)return;
        D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition={source,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};list->ResourceBarrier(1,&b);
    };
    transition(sourceState,D3D12_RESOURCE_STATE_COPY_SOURCE);
    if(!flip)list->CopyResource(target,source);
    else {
        D3D12_TEXTURE_COPY_LOCATION from{},to{};from.pResource=source;to.pResource=target;
        from.Type=to.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        for(UINT y=0;y<s.Height;++y) {
            const D3D12_BOX row{0,s.Height-1-y,0,static_cast<UINT>(s.Width),s.Height-y,1};
            list->CopyTextureRegion(&to,0,y,0,&from,&row);
        }
    }
    transition(D3D12_RESOURCE_STATE_COPY_SOURCE,sourceState);
    return true; // target remains COPY_DEST; the SDK sees this exact state
}
}
