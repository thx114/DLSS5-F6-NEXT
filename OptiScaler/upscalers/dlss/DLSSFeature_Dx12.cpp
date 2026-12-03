#include <pch.h>
#include "DLSSFeature_Dx12.h"
#include <dxgi1_4.h>
#include <Config.h>
#include <upscalers/CallerCpuTrace.h>
#include <upscalers/FeatureLifecycleTrace.h>

bool DLSSFeatureDx12::InitInternal(ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters)
{
    if (IsInited())
        return true;

    return InitDLSS(InCommandList, InParameters);
}

bool DLSSFeatureDx12::InitDLSS(ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters)
{
    if (_routedRelease && _nativeRelease.HoldsOutput())
        return false; // no overwrite of a live/uncertain native owner on Init retry
    if (NVNGXProxy::NVNGXModule() == nullptr)
    {
        LOG_ERROR("nvngx.dll not loaded!");
        return false;
    }

    if (!_dlssInitedDx12)
    {
        _dlssInitedDx12 = NVNGXProxy::InitDx12(Device);

        if (!_dlssInitedDx12)
            return false;

        _moduleLoaded =
            (NVNGXProxy::D3D12_Init_ProjectID() != nullptr || NVNGXProxy::D3D12_Init_Ext() != nullptr) &&
            NVNGXProxy::HasD3D12Shutdown() &&
            (NVNGXProxy::D3D12_GetParameters() != nullptr || NVNGXProxy::D3D12_AllocateParameters() != nullptr) &&
            NVNGXProxy::D3D12_DestroyParameters() != nullptr && NVNGXProxy::D3D12_CreateFeature() != nullptr &&
            NVNGXProxy::D3D12_ReleaseFeature() != nullptr && NVNGXProxy::D3D12_EvaluateFeature() != nullptr;

        // delay between init and create feature
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    LOG_INFO("Creating DLSS feature");

    if (NVNGXProxy::D3D12_CreateFeature() != nullptr)
    {
        ProcessInitParams(InParameters);

        // Routed acquisition starts empty. The legacy inline placeholder is
        // not evidence that native Create ever acquired a feature.
        _p_dlssHandle = _routedRelease ? nullptr : &_dlssHandle;

        NVSDK_NGX_Result nvResult;
        {
            ScopedSkipHeapCapture skipHeapCapture {};

            FeatureLifecycleTrace providerCreate("provider D3D12 CreateFeature");
            nvResult = NVNGXProxy::D3D12_CreateFeature()(InCommandList, NVSDK_NGX_Feature_SuperSampling, InParameters,
                                                         &_p_dlssHandle);
        }

        if (_routedRelease)
            nvResult = _nativeRelease.ObserveCreate(nvResult, _p_dlssHandle);

        if (nvResult != NVSDK_NGX_Result_Success)
        {
            LOG_ERROR("_CreateFeature result: {0:X}", (unsigned int) nvResult);
            return false;
        }
        else
        {
            LOG_INFO("_CreateFeature result: NVSDK_NGX_Result_Success");
        }
    }
    else
    {
        LOG_ERROR("_CreateFeature is nullptr");
        return false;
    }

    ReadVersion();

    _calledProvider = false;
    SetInit(true);
    return true;
}

FeatureEvaluation DLSSFeatureDx12::EvaluateInternal(ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters)
{
    if (_routedRelease && !_nativeRelease.Acquired())
        return FeatureEvaluation::Failed;
    if (!_moduleLoaded)
    {
        LOG_ERROR("nvngx.dll or _nvngx.dll is not loaded!");
        return FeatureEvaluation::Failed;
    }

    NVSDK_NGX_Result nvResult;

    if (const auto evaluate = NVNGXProxy::D3D12_EvaluateFeature())
    {
        ProcessEvaluateParams(InParameters);

        const auto op = _calledProvider ? CallerCpuTrace::Op::SrVendorEvaluate : CallerCpuTrace::Op::SrFirstVendorEvaluate;
        _calledProvider = true;
        CallerCpuTrace::Scope vendorCpu(op, this, Handle() ? Handle()->Id : 0, _frameCount);
        nvResult = evaluate(InCommandList, _p_dlssHandle, InParameters, nullptr);
        vendorCpu.Finish(nvResult, true);

        if (nvResult != NVSDK_NGX_Result_Success)
        {
            LOG_ERROR("_EvaluateFeature result: {0:X}", (unsigned int) nvResult);
            return FeatureEvaluation::Failed;
        }
    }
    else
    {
        LOG_ERROR("_EvaluateFeature is nullptr");
        return FeatureEvaluation::Failed;
    }

    _frameCount++;

    return FeatureEvaluation::OutputRecorded;
}

void DLSSFeatureDx12::Shutdown(ID3D12Device* InDevice)
{
    if (_dlssInitedDx12)
    {
        if (NVNGXProxy::D3D12_Shutdown() != nullptr)
            NVNGXProxy::D3D12_Shutdown()();
        else if (NVNGXProxy::D3D12_Shutdown1() != nullptr)
            NVNGXProxy::D3D12_Shutdown1()(InDevice);
    }

    DLSSFeature::Shutdown();
}

DLSSFeatureDx12::DLSSFeatureDx12(unsigned int InHandleId, NVSDK_NGX_Parameter* InParameters)
    : IFeature(InHandleId, InParameters), IFeature_Dx12(InHandleId, InParameters), DLSSFeature(InHandleId, InParameters)
{
    // Capture actual selected ingress, not mutable EnableDlssInputs. Unrelated
    // virtual/bridge features and other games retain their legacy lifecycle.
    _routedRelease = NgxInput::SelectedInputCall();
    if (NVNGXProxy::NVNGXModule() == nullptr)
    {
        LOG_INFO("nvngx.dll not loaded, now loading");
        NVNGXProxy::InitNVNGX();
    }

    LOG_INFO("binding complete!");
}

NVSDK_NGX_Result DLSSFeatureDx12::TryRelease()
{
    if (!_routedRelease)
        return NVSDK_NGX_Result_Success;
    const auto result = _nativeRelease.TryRelease(_p_dlssHandle, NVNGXProxy::D3D12_ReleaseFeature());
    if (result == NVSDK_NGX_Result_Success)
        SetInit(false);
    return result;
}

DLSSFeatureDx12::~DLSSFeatureDx12()
{
    if (State::Instance().isShuttingDown)
        return;

    if (_routedRelease)
    {
        // Input Release and the sole ChangeFeature caller preflight while the
        // complete object is still owned. An already-released state is a no-op.
        const auto result = TryRelease();
        if (result != NVSDK_NGX_Result_Success)
            LOG_ERROR("Routed DLSS destructor reached without successful release preflight: {:X}", (unsigned) result);
        return;
    }

    if (NVNGXProxy::D3D12_ReleaseFeature() != nullptr && _p_dlssHandle != nullptr)
    {
        FeatureLifecycleTrace providerRelease("provider D3D12 ReleaseFeature", _p_dlssHandle->Id);
        NVNGXProxy::D3D12_ReleaseFeature()(_p_dlssHandle);
    }
}
