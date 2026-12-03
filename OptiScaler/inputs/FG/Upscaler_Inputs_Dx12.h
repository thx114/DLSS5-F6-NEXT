#pragma once
#include "SysUtils.h"
#include <NVNGX_Parameter.h>
#include <upscalers/IFeature_Dx12.h>
#include <framegen/dlssg/DlssgInputContinuity.h>
#include <framegen/dlssg/DLSSG_Dx12.h>

class UpscalerInputsDx12
{
  private:
    inline static ID3D12Device* _device = nullptr;

  public:
    struct FrameInputs
    {
        IFGFeature_Dx12* owner = nullptr;
        dlssg::NativeSource nativeSource {};
        DLSSG_Dx12::UpscalerColourSourcePtr colourSource;
    };

    static void Init(ID3D12Device* device);
    static void Reset();
    static FrameInputs UpscaleStart(ID3D12GraphicsCommandList* InCmdList, NVSDK_NGX_Parameter* InParameters,
                                     IFeature_Dx12* feature, long sourceFrame);
    static void UpscaleEnd(ID3D12GraphicsCommandList* InCmdList, NVSDK_NGX_Parameter* InParameters,
                           IFeature_Dx12* feature, ID3D12Resource* recordedOutput,
                           const FrameInputs& inputs);
};
