#pragma once
#include <d3d12.h>

namespace DlssNr::Nvfp4
{
// Each private weight upload signals its own fresh fence to 1. UINT64_MAX is
// D3D12's device-removed result; the NR recording fence cannot cover this queue.
inline bool UploadRetired(ID3D12Fence* fence)
{
    return fence == nullptr || fence->GetCompletedValue() >= 1;
}
}
