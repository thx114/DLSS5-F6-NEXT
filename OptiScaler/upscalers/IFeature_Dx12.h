#pragma once
#include <d3d12.h>
#include <cstdint>
#include <optional>
#include "IFeature.h"
#include "FeatureEvaluation.h"

#include "SysUtils.h"
#include <Util.h>
#include <menu/menu_dx12.h>
#include <shaders/output_scaling/OS_Dx12.h>
#include <shaders/rcas/RCAS_Dx12.h>
#include <shaders/bias/Bias_Dx12.h>
#include <shaders/magnifier/Magnifier_Dx12.h>
#include <gpu_time/GpuTime_Dx12.h>

// Observation only: fixed thread-local counters, never consulted by admission.
// These are host elapsed spans, including driver blocking/scheduling, not GPU time.


class IFeature_Dx12 : public virtual IFeature
{
  public:
    enum class OutputPolicy { Observe, RequireCompleteChain };

  private:
    friend class IFeature_Dx11wDx12;
    struct BridgeSrRecording
    {
        std::optional<UINT> slot;
        bool resolved = false;
    };
    bool externalSrTiming = false;
    bool bridgeOwned = false;
    // Immutable, call-local context: no member/TLS slot can survive a failed
    // Evaluate, exception, early return or a nested un-slotted call.
    struct EvaluateContext
    {
        const IFeature_Dx12* feature;
        ID3D12GraphicsCommandList* commandList;
        std::optional<UINT> recordingSlot;
        bool isolatePassResources;
        ID3D12Resource** recordedOutput = nullptr;
        OutputPolicy outputPolicy = OutputPolicy::Observe;
        BridgeSrRecording* bridgeSr = nullptr;
    };
    bool EvaluateWithContext(ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters,
                             const EvaluateContext& context);
    bool EvaluateForBridgeSrTiming(ID3D12GraphicsCommandList* commandList, NVSDK_NGX_Parameter* parameters,
                                   ID3D12Resource** recordedOutput, OutputPolicy policy, BridgeSrRecording& timing);
    std::optional<double> ReadBridgeSrTime(UINT slot, UINT64 completedFence, UINT64 targetFence, UINT64 frequency);

    struct ShaderPass
    {
        // Requests the target buffer it needs to write to. Returns the buffer the PREVIOUS stage must write to
        std::function<ID3D12Resource*(ID3D12Resource* nextOutput)> Setup;

        // Runs the shader
        std::function<bool(ID3D12Resource* input, ID3D12Resource* output)> Dispatch;

        // Internal state tracked by the pipeline setup loop
        ID3D12Resource* inputBuffer = nullptr;
        ID3D12Resource* outputBuffer = nullptr;
    };

  protected:
    ID3D12Device* Device = nullptr;
    static inline std::unique_ptr<Menu_Dx12> Imgui = nullptr;
    // Imgui is shared by every feature, and a replaced feature is destroyed on another thread (Util::DelayedDestroy): its
    // destructor resetting Imgui raced the render thread drawing with it, and two features dropped together reset it at
    // once (RE2 crash on a backend switch with the old overlay). Recursive: a feature destroyed while the menu is drawn.
    static inline std::recursive_mutex ImguiMutex;
    std::unique_ptr<OS_Dx12> OutputScaler = nullptr;
    std::unique_ptr<RCAS_Dx12> RCAS = nullptr;
    std::unique_ptr<Bias_Dx12> Bias = nullptr;
    std::unique_ptr<Magnifier_Dx12> Magnifier = nullptr;

    std::unique_ptr<GpuTime_Dx12> UpscalerTime = nullptr;

    void ResourceBarrier(ID3D12GraphicsCommandList* InCommandList, ID3D12Resource* InResource,
                         D3D12_RESOURCE_STATES InBeforeState, D3D12_RESOURCE_STATES InAfterState) const;

    virtual bool InitInternal(ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters) = 0;
    virtual FeatureEvaluation EvaluateInternal(ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters) = 0;

  public:
    // A caller retaining the complete feature must honor failure before any
    // context/parameter destruction. Existing backends keep their lifecycle.
    virtual NVSDK_NGX_Result TryRelease() { return NVSDK_NGX_Result_Success; }
    void MarkBridgeOwned() { bridgeOwned = true; }
    bool Init(ID3D12Device* InDevice, ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters);
    bool Evaluate(ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters,
                  ID3D12Resource** recordedOutput = nullptr, OutputPolicy outputPolicy = OutputPolicy::Observe);
    // Internal Bridge entry; the caller retains ownership of slot/fence admission.
    // The provider result still distinguishes a rebuild from recorded output.
    bool EvaluateForRecordingSlot(ID3D12GraphicsCommandList* InCommandList, NVSDK_NGX_Parameter* InParameters,
                                  UINT recordingSlot, bool isolatePassResources = false);
    // Only the selected DLSS path without the shared inline menu is covered.
    // The Bridge separately excludes inline NR and owns the fence wait.
    bool CanIsolateRecordingResources() const;
    void FinishRecordingSlotResources(UINT recordingSlot, bool executed) noexcept;

    API Api() const override { return API::DX12; }
    std::optional<double> ReadUpscalerTime(void* commandQueue) override;
    void ReadDetailedGpuTimes(void* commandQueue, std::vector<DetailedGpuTime>& detailedGpuTimes) override;

    IFeature_Dx12(unsigned int InHandleId, NVSDK_NGX_Parameter* InParameters);

    ~IFeature_Dx12();
};
