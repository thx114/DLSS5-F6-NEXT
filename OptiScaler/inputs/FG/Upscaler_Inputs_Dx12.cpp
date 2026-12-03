#include "pch.h"
#include <native/OpticalFgNrPolicy.h>
#include "Upscaler_Inputs_Dx12.h"
#include <hudfix/Hudfix_Dx12.h>
#include <resource_tracking/ResTrack_dx12.h>
#include "shaders/depth_scale/DS_Dx12.h"
#include "UpscalerFrameParameters.h"
#include "GameHudlessInput.h"
#include <framegen/dlssg/FgDepthContract.h>
#include <framegen/dlssg/DLSSG_Dx12.h>
#include <inputs/taa/TaaSourceOutput.h>

static DS_Dx12* DepthScale = nullptr;

void UpscalerInputsDx12::Init(ID3D12Device* device)
{
    if (State::Instance().activeFgInput != FGInput::Upscaler)
        return;

    _device = device;
}

void UpscalerInputsDx12::Reset()
{
    if (State::Instance().currentFG == nullptr || State::Instance().activeFgInput != FGInput::Upscaler ||
        _device == nullptr)
        return;

    if (Config::Instance()->FGHUDFix.value_or_default())
        Hudfix_Dx12::ResetCounters();
}

UpscalerInputsDx12::FrameInputs UpscalerInputsDx12::UpscaleStart(ID3D12GraphicsCommandList* InCmdList,
    NVSDK_NGX_Parameter* InParameters, IFeature_Dx12* feature, long sourceFrame)
{
    if (!InCmdList || !InParameters || !feature) return {};
    if (native::OpticalFgNrEnabled() && feature->GetUpscalerType() != Upscaler::Optical) return {};

    Hudfix_Dx12::SetSkipStatus(true);

    auto& state = State::Instance();
    auto& cfg = *Config::Instance();
    const auto frame = fg_inputs::ReadFrameParameters(
        *InParameters, *feature, cfg, state.lastFGFrameTime,
        { OptiKeys::FSR_NearPlane, OptiKeys::FSR_FarPlane, OptiKeys::FSR_CameraFovVertical,
          OptiKeys::FSR_ViewSpaceToMetersFactor });
    state.lastFsrCameraFar = frame.cameraFar.value;
    state.lastFsrCameraNear = frame.cameraNear.value;

    auto fg = State::Instance().currentFG;

    if (fg == nullptr || State::Instance().activeFgInput != FGInput::Upscaler || _device == nullptr)
        return {};

    FrameInputs inputs { fg };
    const bool preparedRaster=feature->Handle() &&
        taa::source_output::PreparedRasterGuides(feature->Handle()->Id);
    auto fgConstants = fg_inputs::MakeFgConstants<FG_Constants, FG_Flags>(frame);

    // Source admission remains an edge contract. A common scalar request does
    // not replace the native game's selected, synchronous source scope.
    auto* own=dynamic_cast<DLSSG_Dx12*>(fg);
    const bool nativeZzz=own && own->OwnsNativeZzzSource();
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> selectedList;
    Microsoft::WRL::ComPtr<IUnknown> selectedIdentity;
    if (nativeZzz)
    {
        selectedList=dlssg::depth_contract::NativeObject(InCmdList);
        if (selectedList) selectedList.As(&selectedIdentity);
    }
    const auto selectedFeatureId=dlssg::zzz::SelectedFeatureIdentity<IFeature>(feature);
    dlssg::zzz::Selection selectedEntry(
        dlssg::zzz::gameApi.load(std::memory_order_acquire),static_cast<uint32_t>(sl::kFeatureDLSS),
        nativeZzz?own->NativeZzzViewport():0,reinterpret_cast<uintptr_t>(selectedIdentity.Get()),
        selectedFeatureId,reinterpret_cast<uintptr_t>(own));
    if (nativeZzz && !dlssg::zzz::Selection::Current(reinterpret_cast<uintptr_t>(selectedIdentity.Get()),
        selectedFeatureId,own->NativeZzzViewport(),reinterpret_cast<uintptr_t>(own)))
    {
        static std::atomic<unsigned> rows { 0 };
        if (rows.fetch_add(1,std::memory_order_relaxed)<8)
            LOG_WARN("F6 ZZZ selected frame refused: reason=no-matching-synchronous-game-DLSS-scope list={} feature={} viewport={} thread={} async_cross_thread=unsupported",
                reinterpret_cast<uintptr_t>(selectedIdentity.Get()),selectedFeatureId,
                own->NativeZzzViewport(),GetCurrentThreadId());
        own->RejectUpscalerGuideSource("native-frame-scope-missing-or-mismatched");
        return {};
    }
    if (!nativeZzz) fg->EvaluateState(_device, fgConstants);

    const bool checkedSource=own && own->OwnsUpscalerDepthContract();
    if (checkedSource && !nativeZzz && fg->Mutex.getOwner()==2)
    {
        fg->Mutex.lock(4);
        fg->Mutex.unlockThis(4);
    }
    auto inputExecution=nativeZzz ? own->BeginNativeUpscalerInputs(_device,fgConstants) :
        checkedSource ? fg->GuardExecution(FGExecutionScope::Inputs) : FGExecutionGuard{};
    if (checkedSource && (!fg->CanSubmitInputs() || (nativeZzz && !own->OwnsNativeZzzSource()))) return {};
    fg->ObserveGuideProducer(preparedRaster);
    const auto previousFrame=fg->FrameCount();
    const auto startedFrame=fg->StartNewFrame();
    if (checkedSource && (!fg->CanSubmitInputs() || startedFrame==previousFrame)) return {};

    fg_inputs::ApplyFrameParameters(*fg, frame);
    if (checkedSource)
    {
        // The caller samples the ordinal before Evaluate, even when it stages guides after it.
        own->ObserveUpscalerGuideSource(static_cast<IFeature*>(feature),InParameters,
            sourceFrame>0?static_cast<UINT64>(sourceFrame):0);
    }

    Hudfix_Dx12::UpscaleStart();

    // FG Prepare
    UINT frameIndex;
    if (!State::Instance().isShuttingDown && fg->IsActive() && Config::Instance()->FGEnabled.value_or_default() &&
        State::Instance().currentSwapchain != nullptr)
    {
        // Wait for present
        if (!checkedSource && fg->Mutex.getOwner() == 2)
        {
            LOG_TRACE("Waiting for present!");
            fg->Mutex.lock(4);
            fg->Mutex.unlockThis(4);
        }

        bool allocatorReset = false;
        frameIndex = fg->GetIndex();

        ID3D12GraphicsCommandList* commandList = nullptr;
        commandList = InCmdList;

        LOG_DEBUG("(FG) copy buffers for fgUpscaledImage[{}], frame: {}", frameIndex, fg->FrameCount());

        auto* paramVelocity = fg_inputs::ReadResource<ID3D12Resource>(*InParameters, NVSDK_NGX_Parameter_MotionVectors);

        if (checkedSource)
        {
            auto* realDepth = fg_inputs::ReadResource<ID3D12Resource>(*InParameters, NVSDK_NGX_Parameter_Depth);
            const bool published=own->SetUpscalerGuidePair(static_cast<IFeature*>(feature),commandList,InParameters,realDepth,paramVelocity,
                feature->RenderWidth(),feature->RenderHeight(),
                feature->LowResMV()?feature->RenderWidth():feature->TargetWidth(),
                feature->LowResMV()?feature->RenderHeight():feature->TargetHeight(),
                (D3D12_RESOURCE_STATES)cfg.DepthResourceBarrier.value_or(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                (D3D12_RESOURCE_STATES)cfg.MVResourceBarrier.value_or(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            if (published)
            {
                if (nativeZzz) inputs.nativeSource = own->NativeGuideSource(InCmdList);
                inputs.colourSource = own->CurrentUpscalerColourSource();
            }
            return inputs;
        }

        if (paramVelocity != nullptr)
        {
            Dx12Resource setResource {};
            setResource.type = FG_ResourceType::Velocity;
        setResource.preparedRasterGuides = preparedRaster;
            setResource.cmdList = commandList;
            setResource.resource = paramVelocity;
            setResource.state = feature->GetUpscalerType() == Upscaler::Optical ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE :
                    (D3D12_RESOURCE_STATES) Config::Instance()->MVResourceBarrier.value_or(
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            setResource.validity = feature->GetUpscalerType() == Upscaler::Optical ?
                    FG_ResourceValidity::ValidButMakeCopy : FG_ResourceValidity::ValidNow;

            if (feature->LowResMV())
            {
                setResource.width = feature->RenderWidth();
                setResource.height = feature->RenderHeight();
            }
            else
            {
                setResource.width = feature->TargetWidth();
                setResource.height = feature->TargetHeight();
            }

            fg->SetResource(&setResource);
        }

        auto* paramDepth = fg_inputs::ReadResource<ID3D12Resource>(*InParameters, NVSDK_NGX_Parameter_Depth);

        if (paramDepth != nullptr)
        {
            auto done = false;

            if (feature->GetUpscalerType() != Upscaler::Optical && Config::Instance()->FGEnableDepthScale.value_or_default())
            {
                if (DepthScale == nullptr)
                    DepthScale = new DS_Dx12("Depth Scale", _device);

                if (DepthScale->CreateBufferResource(_device, paramDepth, feature->DisplayWidth(),
                                                     feature->DisplayHeight(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS) &&
                    DepthScale->Buffer() != nullptr)
                {
                    DepthScale->SetBufferState(InCmdList, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

                    if (DepthScale->Dispatch(InCmdList, paramDepth, DepthScale->Buffer()))
                    {
                        Dx12Resource setResource {};
                        setResource.type = FG_ResourceType::Depth;
        setResource.preparedRasterGuides = preparedRaster;
                        setResource.cmdList = commandList;
                        setResource.resource = DepthScale->Buffer();
                        setResource.width = feature->RenderWidth();
                        setResource.height = feature->RenderHeight();
                        setResource.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        setResource.validity = FG_ResourceValidity::UntilPresent;

                        fg->SetResource(&setResource);

                        done = true;
                    }
                }
            }

            if (!done)
            {
                Dx12Resource setResource {};
                setResource.type = FG_ResourceType::Depth;
        setResource.preparedRasterGuides = preparedRaster;
                setResource.cmdList = commandList;
                setResource.resource = paramDepth;
                setResource.width = feature->RenderWidth();
                setResource.height = feature->RenderHeight();
                setResource.state = feature->GetUpscalerType() == Upscaler::Optical ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE :
                    (D3D12_RESOURCE_STATES) Config::Instance()->DepthResourceBarrier.value_or(
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                setResource.validity = feature->GetUpscalerType() == Upscaler::Optical ?
                    FG_ResourceValidity::ValidButMakeCopy : FG_ResourceValidity::ValidNow;

                fg->SetResource(&setResource);
            }
        }

        LOG_DEBUG("(FG) copy buffers done, frame: {0}", fg->FrameCount());
    }
    return inputs;
}

void UpscalerInputsDx12::UpscaleEnd(ID3D12GraphicsCommandList* InCmdList, NVSDK_NGX_Parameter* InParameters,
                                    IFeature_Dx12* feature, ID3D12Resource* recordedOutput,
                                    const FrameInputs& inputs)
{
    if (native::OpticalFgNrEnabled() && feature->GetUpscalerType() != Upscaler::Optical) return;

    Hudfix_Dx12::SetSkipStatus(false);
    auto fg = State::Instance().currentFG;

    if (fg == nullptr || fg != inputs.owner || State::Instance().activeFgInput != FGInput::Upscaler || _device == nullptr)
        return;
    auto* own = dynamic_cast<DLSSG_Dx12*>(fg);
    if (own && inputs.nativeSource)
        own->CompleteNativeGuideSource(InCmdList, inputs.nativeSource, recordedOutput, recordedOutput != nullptr);
    if (!recordedOutput || feature->GetUpscalerType() == Upscaler::Optical) return;

    // FG Dispatch
    if (fg->IsActive() && Config::Instance()->FGEnabled.value_or_default() &&
        State::Instance().currentSwapchain != nullptr)
    {
        // Explicit game input is independent of the automatic HUDfix heuristic.
        if(own && own->OwnsUpscalerDepthContract())
            if(const auto hudless=fg_inputs::ReadGameHudless<ID3D12Resource>(*InParameters,true)) {
                own->StageGameHudless(inputs.colourSource,hudless->resource.Get(),
                    static_cast<D3D12_RESOURCE_STATES>(hudless->state),hudless->flip);
                return;
            }
        if (Config::Instance()->FGHUDFix.value_or_default())
        {
            // For signal after mv & depth copies
            Hudfix_Dx12::UpscaleEnd();

            if (own && own->OwnsUpscalerDepthContract())
            {
                own->CaptureUpscalerHudless(inputs.colourSource,InCmdList,recordedOutput,
                    (D3D12_RESOURCE_STATES)Config::Instance()->OutputResourceBarrier.value_or(
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
                return;
            }

            ResourceInfo info {};
            auto desc = recordedOutput->GetDesc();
            info.buffer = recordedOutput;
            info.width = desc.Width;
            info.height = desc.Height;
            info.format = desc.Format;
            info.flags = desc.Flags;
            info.type = UAV;
            info.captureInfo = CaptureInfo::Upscaler;

            Hudfix_Dx12::CheckForHudless(InCmdList, &info,
                                         (D3D12_RESOURCE_STATES) Config::Instance()->OutputResourceBarrier.value_or(
                                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                                         true);
        }
        else
        {
            LOG_DEBUG("(FG) running, frame: {0}", feature->FrameCount());
        }
    }
}
