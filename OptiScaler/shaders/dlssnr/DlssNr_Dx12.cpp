#include "pch.h"
#include <hooks/Reflex_Hooks.h>
#include <native/OpticalFgNrPolicy.h>
#include <inputs/taa/TaaSourceOutput.h>
#include <native/NrInputObservation.h>
#include <dlssnr/PassProfiles.h>
#include <dlssnr/HistoryThresholds.h>
#include <dlssnr/NrNvfp4.h>
#include <dlssnr/NrFp8Dx12.h>
#include <misc/IdentifyGpu.h>
#include <dlssnr/ModelScalarPolicy.h>
#include <runtime/NrPresentationOutput.h>
#include <runtime/F6InputPolicy.h>
#include <runtime/D3D12DeviceIdentity.h>
#include "DlssNr_HistoryDebug.h"
#include <upscalers/GameRoutePolicy.h>

#include <set>
#include <wrl/client.h>
#include <resource_tracking/ResTrack_Dx12.h>

#include <dlssnr/DlssNr.h>
#include <dlssnr/DlssNrFgTrace.h>
#include <dlssnr/DlssNrNative.h>
#include <dlssnr/DlssNrDetailReuse.h>
#include <dlssnr/DlssNrDetailReuseHost.h>
#include <dlssnr/DlssNrCadenceLedger.h>
#include <dlssnr/DlssNrStageTiming.h>
#include <dlssnr/DlssNr_SettingsQueue.h>
#include <dlssnr/DlssNrSceneCut.h>
#include <motion/SceneCut_Dx12.h>
#include <motion/OpticalFlow_Dx12.h>
#include <motion/TrustMask_Dx12.h>
#include <DirectXMath.h>


#include <dlssnr/DlssNr_Capture.h>
#include <dlssnr/DlssNrCurrentOutputCapture.h>
#include <menu/input/input_system.h>
#include <dlssnr/DlssNr_Proxy.h>
#include <dlssnr/DlssNr_ExposureScan.h>

#include "DlssNr_Dx12.h"
#include <shaders/dlssnr/DlssNr_Look.h>
#include "DlssNr_EvaluateGuides.h"
#include <ui_mask/DrawUiMask.h>
#include "DlssNr_SurfaceFormats.h"
#include "DlssNr_ActiveColor.h"
#include "DlssNr_Guides.h"
#include "DlssNr_GuideCoordinates.h"
#include "DlssNr_MotionJitterCancellation.h"
#include "SceneGuideContract.h"
#include "EvaluateColourSnapshot.h"
#include "DlssNr_NativeGuidePhase.h"
#include "DlssNr_NativeSpatialPack.h"
#include "DlssNr_GuideObservation.h"
#include "DlssNr_SeamClock.h"
#include "DlssNr_GameScale.h"
#include "DlssNr_TrimAnchors.h"
#include "DlssNr_AutoTrimDefault.h"
#include "DlssNr_ExeMatch.h"
#include "DlssNr_ColourEncoding.h"
#include "DlssNr_HistoryExposure.h"
#include <dlssnr/DlssNr_ColourEncodingStatus.h>
#include <dlssnr/DlssNr_LutPack.h>
#include <dlssnr/DlssNr_LutStatus.h>
#include "DlssNr_FollowGame.h"
#include "DlssNr_ExposureCalibrate.h"
#include "DlssNr_ExposureCalibrate_Run.h"
#include "DlssNr_ProxyCurve.h"
#include "DlssNr_ExposureAdapt.h"
#include "DlssNr_ExposureMeter.h"
#include "DlssNr_FinishedReady.h"
#include "DlssNr_BridgeOrdering.h"
#include "DlssNr_PresentSubmission.h"
#include <dlssnr/DlssNr_GameDefaults.h>
#include <dlssnr/LayerResolution.h>
#include "precompile/dlssnr_layer_resolution_cso.h"
#include <dlssnr/NrCaptureTrigger.h>
#include <dlssnr/NrCpuJob.h>
#include <runtime/ModuleLifetime.h>
#include <runtime/PrivateGraphicsScope.h>

#include <Config.h>
#include <State.h>
#include <Util.h>

#include <proxies/NVNGX_Proxy.h>
#include <hooks/D3D12_Hooks.h>
#include <gpu_time/GpuTime_Dx12.h>
#include "DlssNr_WatchedLists.h"
#include "DlssNr_GpuTime.h"
#include "NrGpuExecutionLifetime.h"
#include <runtime/PipelineTiming.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <algorithm>
#include <cstring>
#include "precompile/DlssNr_Shader.h"
#include "precompile/dlssnr_scene_history_Shader.h"
#include "precompile/dlssnr_camera_fit_Shader.h"
#include "precompile/dlssnr_scene_history_in_place_Shader.h"
#if !defined(DLSSNR_LOOK_SHADER_ABI) || DLSSNR_LOOK_SHADER_ABI != 20261018
#error Regenerate the NR Look DXIL and SPIR-V headers with the R5 recipe before building.
#endif
#include "precompile/dlssnr_finished_color_Shader.h"
#include "FinishedColourConstants.h"
#include "precompile/dlssnr_detail_stats_Shader.h"
#include "precompile/dlssnr_detail_reuse_Shader.h"
#include "precompile/dlssnr_reconstruction_Shader.h"
#include "precompile/dlssnr_genshin_b0_scene_Shader.h"
#include "precompile/dlssnr_finished_residual_Shader.h"
#include "precompile/dlssnr_finished_residual_inspect_Shader.h"
#include "DlssNr_ZzzFinishedResidual.h"
#include "DlssNr_PresentFb16.h"
#include "DlssNr_Reconstruct.h"
#include <runtime/GameIdentity.h>
#include "precompile/dlssnr_spatial_Shader.h"
#include "precompile/dlssnr_spatial_guides_Shader.h"
#include "precompile/dlssnr_exposure_adapt_Shader.h"
#include "precompile/dlssnr_lut_Shader.h"
#include "../output_scaling/OS_Dx12.h"
#include "../sgsr1/SGSR1_Dx12.h"

namespace
{
const std::filesystem::path& CustomModelAssetRoot()
{
    static const auto root = Util::DllPath().parent_path() / L"OptiScaler" / L"nvfp4";
    return root;
}

uint64_t zzzFinishedLookRevision = 0;
// The legacy Look ABI also describes payloads without mode 14. Only a regenerated,
// reviewed payload declaring the layer-consumer ABI may run independent Look.
#if defined(DLSSNR_LAYER_LOOK_SHADER_ABI) && DLSSNR_LAYER_LOOK_SHADER_ABI == 20261020
constexpr bool kLayerLookShaderReady = true;
#else
constexpr bool kLayerLookShaderReady = false;
#endif
// Publish this only from matching regenerated DXIL. Existing mode-14 payloads
// have no UI-mask reader and must never silently accept a protection request.
#if defined(DLSSNR_LAYER_UI_MASK_SHADER_ABI) && DLSSNR_LAYER_UI_MASK_SHADER_ABI == 20261104
constexpr bool kLayerLookUiMaskShaderReady = true;
#else
constexpr bool kLayerLookUiMaskShaderReady = false;
#endif

// NGX result codes, by name.
//
// A user's log recently read "init 0x-452FFFFF", which is an int formatted as hex and is
// undiagnosable by anyone. It was 0xBAD00001, FeatureNotSupported -- a complete answer, printed as
// noise. Names cost nothing and turn a bug report into a diagnosis.
const char* NgxResultName(unsigned int r)
{
    switch (r)
    {
    case 0x1: return "Success";
    case 0xBAD00001: return "FAIL_FeatureNotSupported";
    case 0xBAD00002: return "FAIL_PlatformError";
    case 0xBAD00003: return "FAIL_FeatureAlreadyExists";
    case 0xBAD00004: return "FAIL_FeatureNotFound";
    case 0xBAD00005: return "FAIL_InvalidParameter";
    case 0xBAD00006: return "FAIL_ScratchBufferTooSmall";
    case 0xBAD00007: return "FAIL_NotInitialized";
    case 0xBAD00008: return "FAIL_UnsupportedInputFormat";
    case 0xBAD00009: return "FAIL_RWFlagMissing";
    case 0xBAD0000A: return "FAIL_MissingInput";
    case 0xBAD0000B: return "FAIL_UnableToInitializeFeature";
    case 0xBAD0000C: return "FAIL_OutOfDate";
    case 0xBAD0000D: return "FAIL_OutOfGPUMemory";
    case 0xBAD0000E: return "FAIL_UnsupportedFormat";
    case 0xBAD0000F: return "FAIL_UnableToWriteToAppDataPath";
    case 0xBAD00010: return "FAIL_UnsupportedParameter";
    case 0xBAD00011: return "FAIL_Denied";
    case 0xBAD00012: return "FAIL_NotImplemented";
    default: return "unknown";
    }
}

// Does the driver's own nvngx.dll dispatch Neural Rendering?
//
// The trick is that correct parameters are not needed to find out, because the KIND of failure is
// the answer. A dispatcher that has never heard of feature 18 rejects it before looking at anything:
//
//   FeatureNotFound / FeatureNotSupported / NotImplemented -- the driver does not route it, and the
//       forwarder is necessary rather than merely tolerated.
//   MissingInput / InvalidParameter / UnsupportedParameter -- the driver DOES route it. It reached
//       the feature, which then complained about the arguments. That is the win: it means the whole
//       forwarder, and the per-game copy of the model, can go.
//   Success -- better still, though not expected from an empty parameter block.
//
// Once per session, and only when asked for.
void ProbeProxyDispatch(ID3D12GraphicsCommandList* cmdList)
{
    static bool done = false;

    if (done)
        return;

    done = true;

    if (!NVNGXProxy::IsDx12Inited())
    {
        LOG_INFO("DLSS-NR proxy probe: the driver's nvngx is not initialised here, nothing to ask");
        return;
    }

    const auto allocate = NVNGXProxy::D3D12_AllocateParameters();
    const auto destroy = NVNGXProxy::D3D12_DestroyParameters();
    const auto create = NVNGXProxy::D3D12_CreateFeature();
    const auto release = NVNGXProxy::D3D12_ReleaseFeature();

    if (allocate == nullptr || create == nullptr)
    {
        LOG_INFO("DLSS-NR proxy probe: the driver's nvngx does not export what the probe needs");
        return;
    }

    NVSDK_NGX_Parameter* params = nullptr;

    if (allocate(&params) != NVSDK_NGX_Result_Success || params == nullptr)
    {
        LOG_INFO("DLSS-NR proxy probe: could not allocate a parameter block");
        return;
    }

    // Feature 18, and a feature that certainly does not exist, asked the same way.
    //
    // A single result cannot answer this. "UnableToInitializeFeature" for 18 looks like the
    // dispatcher having found the feature and failed to start it on an empty parameter block -- but
    // it might equally be what this dispatcher says about anything it cannot set up. The control
    // settles it: if a nonsense id comes back differently, the difference is knowledge of feature
    // 18. If both come back the same, the first result meant nothing.
    NVSDK_NGX_Handle* handle = nullptr;
    const auto result = (unsigned int) create(cmdList, (NVSDK_NGX_Feature) 18, params, &handle);

    if (handle != nullptr && release != nullptr)
        release(handle);

    NVSDK_NGX_Handle* controlHandle = nullptr;
    const auto control =
        (unsigned int) create(cmdList, (NVSDK_NGX_Feature) 200, params, &controlHandle);

    if (controlHandle != nullptr && release != nullptr)
        release(controlHandle);

    LOG_INFO("DLSS-NR proxy probe: feature 18 -> 0x{:X} ({}), control feature 200 -> 0x{:X} ({})",
             result, NgxResultName(result), control, NgxResultName(control));

    const bool rejectedOutright =
        result == 0xBAD00004 || result == 0xBAD00001 || result == 0xBAD00012;

    if (result == control)
        LOG_INFO("DLSS-NR proxy probe: both answers identical, so this says nothing about feature 18 "
                 "-- the driver treats it exactly as it treats a feature that does not exist");
    else if (rejectedOutright)
        LOG_INFO("DLSS-NR proxy probe: feature 18 is rejected outright -- the driver does not route "
                 "it and the forwarder is required");
    else
        LOG_INFO("DLSS-NR proxy probe: feature 18 answers differently from a nonexistent one, so the "
                 "driver knows it -- the forwarder and the per-game model copy could both go");

    if (destroy != nullptr)
        destroy(params);
}

// Everything the model is reached through. The snippet refuses callers whose module path does not
// contain "nvngx.dll", so the calls are made from a small library named for exactly that reason and
// shipped beside OptiScaler; see nvngx.dll_dlssnr.dll.
using PFN_NrCreate = void*(__cdecl*) (const wchar_t*, const wchar_t*, ID3D12Device*,
                                      ID3D12GraphicsCommandList*, void*, unsigned int, unsigned int, int,
                                      float, int, float, float, float, int, int);
using PFN_NrEvaluate = int(__cdecl*) (ID3D12GraphicsCommandList*, void*, void*, ID3D12Resource*,
                                      ID3D12Resource*, ID3D12Resource*, ID3D12Resource*, unsigned int,
                                      unsigned int, unsigned int, unsigned int, unsigned int, unsigned int,
                                      unsigned int, unsigned int, unsigned int, unsigned int, int, int, float,
                                      int, float, float, float, int, float, float);
using PFN_NrRelease = void(__cdecl*) (void*);
using PFN_NrSetExtras = void(__cdecl*) (void*, float, ID3D12Resource*, ID3D12Resource*, ID3D12Resource*,
                                        unsigned int, unsigned int, unsigned int, unsigned int);
using PFN_NrSetFloatSlot = void(__cdecl*) (int);
using PFN_NrProbeFloat = void(__cdecl*) (void*, const char*, float, int);

// One per back buffer, so an allocator is never reset while its frame is still in flight.

using DlssNr::Profiles::NrPassTuning;
using DlssNr::Profiles::PassPreset;
using DlssNr::Profiles::PassStyle;
using DlssNr::Profiles::PassTuning;

struct NrState
{
    unsigned long long successfulDispatches = 0;
    HMODULE forwarder = nullptr;
    PFN_NrCreate create = nullptr;
    PFN_NrEvaluate evaluate = nullptr;
    PFN_NrRelease release = nullptr;
    PFN_NrSetExtras setExtras = nullptr;
    PFN_NrSetFloatSlot setFloatSlot = nullptr;
    PFN_NrProbeFloat probeFloat = nullptr;
    bool floatSlotKnown = false;

    // The scaling-ratio probe, resolved alongside the other forwarder entry points.
    int (*queryRatio)(const wchar_t*, void*, unsigned int, float*) = nullptr;
    const int* lastRatioStage = nullptr;
    int* lastInit = nullptr;
    int* lastCreate = nullptr;
    const char* (*lastModelError)() = nullptr;
    std::string modelError;

    NVSDK_NGX_Parameter* capabilityParams = nullptr;
    // The loaded nvngx.dll_dlssnr.dll is the vendor-neutral port (it exports dlssnr_backend_id): it runs the
    // model itself on any GPU and never reads the capability block, so no NVIDIA NGX core is needed.
    bool isPort = false;
    void* feature = nullptr;
    bool featurePendingSubmission = false;
    DlssNrGpuLifetime::Use featureCreateUse;
    unsigned long long featureCreateEpoch = 0;

    // A feature per extra pass, each with its own temporal history.
    //
    // One feature run three times in a frame is told three frames passed with nothing moving between
    // them, so its history fights every pass after the first -- which is what "loses detail on later
    // passes" was. Separate features each see one frame per frame, which is the contract they were
    // built for.
    //
    // It is also the only reading that fits the one clue we have about how this is done elsewhere:
    // that implementation's memory grows with the pass count, and reusing a single feature cannot do
    // that. A feature apiece can, because each carries its own history.
    //
    // Indexed by pass, so [0] is unused and the first extra pass is [1]. Wasting one pointer keeps
    // every index here equal to the pass number it belongs to. Extra features are created on a
    // build-only invocation and first evaluated on a later command list.
    void* passFeature[DlssNr::MaxPassCount] = {};
    bool passNeedsReset[DlssNr::MaxPassCount] = {};
    bool passCreateFailed[DlssNr::MaxPassCount] = {};
    bool passPendingSubmission[DlssNr::MaxPassCount] = {};
    DlssNrGpuLifetime::Use passCreateUse[DlssNr::MaxPassCount];
    unsigned long long passCreateEpoch[DlssNr::MaxPassCount] = {};
    // Diagnostic only: guarantee one model-input identity after each successful creation,
    // even when the existing depth reporter has exhausted its transition burst.
    bool firstModelIdentityPending[DlssNr::MaxPassCount] = {};
    bool firstLayerPhasePending[DlssNr::MaxPassCount] = {};
    Microsoft::WRL::ComPtr<ID3D12Device> fp8PreparationDevice;

    // The model cannot read and write one resource, so the frame is staged through these.
    ID3D12Resource* colorCopy = nullptr;
    ID3D12Resource* output = nullptr;
    DXGI_FORMAT sourceColourFormat = DXGI_FORMAT_UNKNOWN;

    // The second half of the model-output ping-pong. The base proxy stays immutable: pass 0 writes
    // output (A), pass 1 writes this (B), and pass 2 writes A again. Only the final answer is composed.
    ID3D12Resource* passScratch = nullptr;
    ID3D12Resource* historyDebug = nullptr;
    ID3D12Device* historyDebugDevice = nullptr; // identity held by the resource
    ID3D12CommandQueue* historyDebugQueue = nullptr; // identity, never completion proof
    bool passScratchFailed = false;

    // A pass's raw answer, saturated back into the proxy's valid range, before it becomes the next
    // pass's input. Two of these ping-pong (mirroring output/passScratch above), not one: the clamp
    // step reads the previous boundary's clamped proxy as gModel (to rescale the edit against, see the
    // interpass clamp's own comment) while writing the new one as gTarget -- with only one buffer,
    // the second boundary in a 3-pass chain would bind the same resource as both, an SRV/UAV alias on
    // the same dispatch (found in review; the original always-on clamp never read a second resource,
    // so this collision didn't exist before CubeScaleResidual needed the proxy too).
    ID3D12Resource* layerLookScratch = nullptr;
    bool layerLookScratchFailed = false;
    uint64_t layerLookRevision[DlssNr::MaxPassCount] {};
    ID3D12Resource* passClampScratch = nullptr;
    ID3D12Resource* passClampScratch2 = nullptr;
    DlssNr::LayerResolution::Plan layerPlan {};
    struct LayerPair { ID3D12Resource* input {}; ID3D12Resource* answer {}; };
    struct LayerSlot
    {
        std::array<LayerPair, DlssNr::MaxPassCount> surfaces {};
        DlssNrGpuLifetime::Use use;
        bool failed {};
    };
    std::array<LayerSlot, 4> layerSlots {};
    bool passClampScratchFailed = false;
    bool passClampScratch2Failed = false;

    // The frame as the upscaler wrote it. The resolve adds the model's edit to this rather than
    // reconstructing it by inverting the tone curve, which is what turned every light in the frame into
    // a string of coloured cells.
    ID3D12Resource* hdrCopy = nullptr;

    // Compact origin-zero pre-SR image, only needed when Color has allocation padding. All codec,
    // hold and capture paths then see the real raster. UAV at rest, retired with the scratch set.
    ID3D12Resource* activeColor = nullptr;

    // LUT-apply epic (dlssnr-lut-apply), Story 2: the LUT pass's graded copy of
    // `target`, same size/format, only allocated while a LUT is actually loaded. UAV at rest, like
    // activeColor -- the graded result is copied back onto `target` itself (DlssNr_Dx12::DispatchLut's
    // caller), so every later stage reads the same resource it always did with no extra indirection.
    ID3D12Resource* lutScratch = nullptr;
    bool lutScratchFailed = false;
    DXGI_FORMAT lutScratchAttemptFormat = DXGI_FORMAT_UNKNOWN;

    // The frame shrunk for the model, when it is working below full resolution.
    ID3D12Resource* colorSmall = nullptr;

    // Supersampling (working scale > 1): the Output Scaling upsampler used to enlarge the proxy to the
    // model's larger-than-native working size with a real filter instead of the box minifier. Created
    // lazily on the first super-native frame, released in Shutdown; sizes from the resources each call,
    // so a resolution change needs no rebuild.
    OS_Dx12* superUp = nullptr;

    // Supersampling down-leg: the native-sized buffer the Nx model answer is averaged into, and the
    // downscaler that does it. With superUp this lands the super-native answer at native for a 1:1
    // composite (no aliased minify). nrScaler is the filter both were built with, so a changed
    // DlssNrScalingDownscaler rebuilds them.
    //
    // Reduced up-leg (working scale < 1): outputNative doubles as the SGSR1-enlarged answer here too
    // -- the two cases are mutually exclusive per frame (workScale is a single scalar) and both
    // dispatches fully overwrite the buffer, so sharing it needs no extra lifecycle handling.
    ID3D12Resource* outputNative = nullptr;
    OS_Dx12* superDown = nullptr;

    // Reduced up-leg. DlssNrReducedUpscaleMethod == 1 enlarges the answer with SGSR1's
    // edge-directed upscale; the model's own work-resolution source still correctly reads via
    // the resolve's own implicit bilinear tap (dlssnr.hlsl:931-932) -- that is not the old
    // colorCopy-vs-modelInput bug ("the low res image got combined with the final image"), which
    // was comparing against the wrong buffer entirely, not merely a softer-filtered one.
    //
    // Built for one Dispatch() call per frame, like superUp/superDown: a single
    // non-double-buffered _constantBuffer and a 2-slot FrameDescriptorHeap meant to alternate
    // *across frames*. No filter choice (one fixed shader), so it isn't tied to nrScaler and is
    // built once.
    SGSR1_Dx12* sgsr1UpAnswer = nullptr;
    Scaler nrScaler = Scaler::Count;

    // Frame hold (design/frame-hold.md): a persistent copy of the output taken on hold-on and restored
    // over the live output before the encode reads it while held, so a setting change re-renders the
    // same frame. heldWhitePoint is the snapshot used while held -- measurement is suspended.
    ID3D12Resource* heldColor = nullptr;
    bool heldActive = false;
    // Where NR runs without a Tune moving it (EvaluateInternal): before SR, for the run's wait (CalibrationSituation).
    bool beforeSrPlacement = false;
    unsigned int heldWidth = 0;
    unsigned int heldHeight = 0;
    DXGI_FORMAT heldFormat = DXGI_FORMAT_UNKNOWN;
    float heldWhitePoint = 1.0f;


    unsigned int workWidth = 0;
    unsigned int workHeight = 0;

    // The working scale actually used last frame -- manual, or RR + Auto's derived ratio. Read back by
    // CurrentModelResolutionPercent() so the menu can show the live value instead of the stale manual
    // one while Auto is in effect.
    std::atomic<float> appliedWorkScale{1.0f};

    // The white point meter.
    //
    // A 64x64 grid of tile luminances, copied to a readback buffer and looked at a few frames later.
    // Four buffers deep rather than one: the copy is recorded into the game's own command list and
    // there is no fence here to wait on, so the only thing making a read safe is that the frame it
    // came from is long retired. Three frames of distance is what the meter this replaces used.
    //
    // A stale read costs a slightly wrong float that the average below absorbs. A read of a buffer
    // still being written would cost the same, which is why the value is smoothed rather than used
    // raw.
    ID3D12Resource* meter = nullptr;
    ID3D12Resource* meterReadback[4] = {};

    // Automatic exposure (white point source 3): the 64x64 meter's tile means reduced on the GPU to a
    // 1x1 exposure texture the encode and resolve read the same frame. Its value also rides home on
    // the meter's readback ring, but only for the menu and for capturing Trim anchors; the picture
    // never waits on it. `autoExposureReadable` is whether the texture is currently in the
    // shader-resource state rather than the UAV state it is created in.
    ID3D12Resource* autoExposure = nullptr;
    bool autoExposureReadable = false;
    float autoExposureValue = 0.0f;

    // Eye adaptation (DlssNr_ExposureAdapt.h): the meter's own reading lands in autoExposureRaw (kept in the UAV state
    // between evaluations) and a one-texel pass eases autoExposure toward it, so autoExposure above is the eased value
    // and everything downstream reads that. autoExposureRawValue is the reading's readback, for the log.
    ID3D12Resource* autoExposureRaw = nullptr;
    float autoExposureRawValue = 0.0f;
    bool autoExposureAdapting = false;
    bool autoExposureRawFailed = false;
    DlssNrExposureAdapt::Adapter autoExposureAdapter;
    float autoExposurePreExposure = 1.0f;
    unsigned long long autoExposureFrames = 0;

    // The game's exposure, read back beside Automatic's from the same frame: what the follow-game calibration learns
    // from, and the host's white point while following (DlssNr_FollowGame.h). `followingGame` is this frame's decision.
    float autoPairGameExposure = 0.0f;
    float autoPairPreExposure = 1.0f;
    bool followingGame = false;

    // Which white point source last fed the readback ring. A source change invalidates the ring, so
    // one source's numbers are never read as another's.
    uint32_t exposureReadbackSource = 0;

    // Whether the frame that filled each readback slot actually had an exposure texture bound.
    //
    // The meter writes tile 0 from whatever sits in the exposure slot, and DispatchPass substitutes
    // the source picture when nothing is bound -- so without this the "exposure" read back is the red
    // channel of the frame's top-left pixel. In Cyberpunk, which supplies no exposure texture, that
    // pixel is scene content: it moved by up to 272x between consecutive frames and drove the white
    // point from 0.18 to 74. That is the whole frame flashing in luminance.
    //
    // The grid is read three frames after it is written, so the flag has to travel with the slot
    // rather than being asked of the current frame.
    //
    // What the slot holds: 0 nothing believable, 1 the game's exposure, 2 the automatic exposure. The
    // pre-exposure it was measured against travels with it for the same reason.
    uint32_t meterExposureKind[4] = {};
    float meterExposurePreExposure[4] = {};
    bool meterPairHasGame[4] = {}; // the slot also carries the game's exposure in texel 1
    bool meterHasRaw[4] = {};      // ... and Automatic's reading before eye adaptation in texel 2
    unsigned int meterSlot = 0;
    unsigned long long meterFrames = 0;

    // Frame statistics diagnostic (ini [DlssNr] FrameStats). One sample is queued every 120 frames and
    // read eight frames later, so a single readback pair is enough: the grid of tile luminances, and the
    // game's exposure texture couriered into tile 0 of the same meter. diagQueuedAt is the frame the
    // sample was queued on, 0 when none is pending. The rest describe that frame.
    ID3D12Resource* diagGridReadback = nullptr;
    ID3D12Resource* diagExposureReadback = nullptr;
    // The proxy itself (what the encode wrote and the model is shown), metered the same way after the encode.
    ID3D12Resource* diagProxyReadback = nullptr;
    bool diagProxyQueued = false;
    bool diagPassthrough = false;
    unsigned long long diagQueuedAt = 0;
    DXGI_FORMAT diagFormat = DXGI_FORMAT_UNKNOWN;
    unsigned int diagWidth = 0;
    unsigned int diagHeight = 0;
    float diagPreExposure = 1.0f;
    bool diagExposureSupplied = false;

    // Whether the setting was on last frame, so the off->on edge can be caught.
    //
    // Deliberately the SETTING and not `wantExposure`: the texture itself comes and goes between
    // frames and holding the last good value across those gaps is the whole point of the field below.
    // Only the user turning the option back on means "anything held is from an unknown time ago".
    bool exposureSettingWasOn = false;

    // The game's exposure, as last read back, and the pre-exposure that goes with it. Held rather
    // than defaulted: the texture comes and goes between frames and a fallback to 1.0 on the gaps
    // would be a flicker source.
    float gameExposure = 0.0f;
    float gamePreExposure = 1.0f;

    // What the game OFFERS, as opposed to what has been read. Recorded from the parameter block every
    // frame whether or not the setting is on, and deliberately so: the menu has to be able to answer
    // "would this do anything here?" before the user turns it on, and reading a pointer for null costs
    // nothing. Whether it was ever offered is kept separately from whether it was offered this frame,
    // because games drop it on transitions -- GTA V dropped it three times in one session -- and one
    // absent frame is not the same answer as never.
    bool exposureOfferedNow = false;
    bool exposureEverOffered = false;
    unsigned long long exposureFrames = 0;

    // Cloned unconditionally when running at present, and only for typeless formats otherwise.
    ID3D12Resource* depthClone = nullptr;
    ID3D12Resource* motionClone = nullptr;
    // Optional rect extraction/row flip. At rest UAV; retired through the same completion tokens as other NR scratch.
    ID3D12Resource* coordinateDepth = nullptr;
    ID3D12Resource* coordinateMotion = nullptr;
    ID3D12Resource* sceneGuideMotion = nullptr; // RG32 model XY, or RGBA32 XY / far-zero scene Z / conditional support
    ID3D12Resource* sceneGuideDepth = nullptr; // R32: canonical real scene DeviceZ, model only
    std::array<uint64_t, 23> sceneModelContract {};
    bool nativeSceneSpatialPack = false;
    unsigned guideCoordinateKey = ~0u;
    DlssNr::MotionJitterCancellation::State mvJitterState {};
    bool mvJitterCancelLogged = false;
    uint32_t lastJitterCancelMode = 0;
    uint32_t lastModelMvScaleMode = 0;

    // The constant-depth probe's surface. Separate from depthClone on purpose: it is defined by
    // never having been written, and sharing a surface with a mode that writes would destroy that.
    ID3D12Resource* depthConstant = nullptr;

    unsigned int width = 0;
    unsigned int height = 0;
    bool beforeUpscale = false;
    bool rayReconstruction = false;
    bool reset = true;

    // Dimensions of the guides as the upscaler handed them over, kept for the present path, which runs
    // long after that call has returned.
    unsigned int guideWidth = 0;
    unsigned int guideHeight = 0;

    // How the game encodes its guides, as the game itself reports it. Captured with the guides, since
    // the finished-frame path runs long after the upscaler's call has returned.
    bool guideDepthInverted = false;
    float guideMvScaleX = 1.0f;
    float guideMvScaleY = 1.0f;

    // The values each live feature was created with. Preset and style may differ per layer; the
    // remaining strengths are intentionally shared by the stack.
    unsigned int builtPreset[DlssNr::MaxPassCount] = {};
    float builtIntensity = 0.0f;
    NrPassTuning builtPassTuning[DlssNr::MaxPassCount] {};
    unsigned int builtStyle[DlssNr::MaxPassCount] = {};
    float builtLocalStructure = 0.0f;
    float builtLocalTone = 0.0f;
    unsigned long long settledAt = 0;

    // Once something fails there is no recovering it mid-session, and retrying every frame turns a
    // failure into a crash. It stays off and says why.
    bool failed = false;
    const char* reason = "";
};

NrState g_nr;

// Automatic's own base white point (PreExposure / its metered exposure, never the followed game's), from the CPU
// readbacks a few frames behind the shader's live value. 0 when there is no reading yet.
float AutoOwnBaseWhitePoint()
{
    return g_nr.autoExposureValue > 1e-8f ? g_nr.autoExposurePreExposure / g_nr.autoExposureValue : 0.0f;
}

// Automatic exposure's base white point, the value its Trim multiplies: the game's base white point times the
// learned calibration while following the game (DlssNr_FollowGame.h), else Automatic's own.
float AutoBaseWhitePoint()
{
    if (g_nr.followingGame && g_nr.autoPairGameExposure > 1e-8f)
        return g_nr.autoPairPreExposure / g_nr.autoPairGameExposure * DlssNrFollowGame::Instance().Scale();

    return AutoOwnBaseWhitePoint();
}

// While following the game: how far the followed base sits from Automatic's own, in EV; 0 otherwise.
float FollowDisagreementEv()
{
    return g_nr.followingGame ? DlssNrExposureCalibrate::BaseDisagreementEv(AutoBaseWhitePoint(), AutoOwnBaseWhitePoint())
                              : 0.0f;
}
std::unique_ptr<DlssNr_Dx12> g_compose;

// What the pass costs on the GPU, for the breakdown in the overlay.
std::unique_ptr<DlssNrGpuTime> g_gpuTime;
std::unique_ptr<DlssNrGpuTime> g_externalSrTime;
Microsoft::WRL::ComPtr<ID3D12Device> g_externalSrDevice;
std::mutex g_externalSrMutex;
ExternalSrTiming::Published g_externalSrPublished;

// A second timer, around the model's evaluate and nothing else.
//
// The first one brackets the whole pass, which is the number the menu shows and the right one for
// "what does this feature cost". It is the wrong number for deciding what to optimise: the 4.10 ms at
// full model resolution and 2.24 ms at half were both whole-pass, and both included this pass's own
// encode and resolve at DISPLAY resolution plus the guide copies, none of which move when the model's
// resolution does. Fitting a fixed term to those two points therefore attributes our own unchanging
// work to NGX overhead.
//
// Splitting them says how much of the pass is the model and how much is ours -- and ours is the half
// we can actually do something about.
std::unique_ptr<DlssNrGpuTime> g_ngxTime;
// Per-layer GPU intervals include that layer's barriers and interpass clamp.
// They are sampled only with the existing opt-in KernelProfile option.
std::array<std::unique_ptr<DlssNrGpuTime>, DlssNr::MaxPassCount> g_layerTime;
struct NrLayerGpuScope
{
    DlssNrGpuTime* timer;
    ID3D12GraphicsCommandList* commands;
    ~NrLayerGpuScope() { if (timer) timer->End(commands); }
};
std::optional<double> g_lastNgxTime;
std::optional<double> g_lastGpuTime;
struct PublishedNrGpuTiming
{
    std::atomic<UINT64> version { 0 }, stamp { 0 }, dispatch { 0 };
    std::atomic<double> milliseconds { 0.0 };

    static constexpr UINT64 MaxAgeMs = 5000;

    void Store(std::optional<double> ms, UINT64 sampleDispatch = 0)
    {
        version.fetch_add(1);
        milliseconds.store(ms.value_or(0.0));
        dispatch.store(sampleDispatch);
        stamp.store(ms.has_value() ? GetTickCount64() : 0);
        version.fetch_add(1);
    }

    DlssNr::GpuTimingSample Read() const
    {
        for (unsigned attempt = 0; attempt < 3; ++attempt)
        {
            const auto before = version.load();
            if (before & 1u) continue;
            const DlssNr::GpuTimingSample sample { milliseconds.load(), stamp.load(), dispatch.load() };
            if (before != version.load()) continue;
            const auto now = GetTickCount64();
            if (sample.publishedMs && now >= sample.publishedMs && now - sample.publishedMs <= MaxAgeMs &&
                std::isfinite(sample.milliseconds) && sample.milliseconds >= 0.0)
                return sample;
            break;
        }
        return {};
    }
};
PublishedNrGpuTiming g_nrGpuTiming;
PublishedNrGpuTiming g_reconstructGpuTiming;
DlssNr::ReconstructV2::Engine g_reconstructV2;
DlssNrGpuLifetime::Use g_reconstructSlotUses[DlssNr::ReconstructV2::Engine::kRingSlots] {};
bool g_reconstructWasActive = false;
std::mutex g_reconstructStatusMutex;
DlssNr::ReconstructV2StatusInfo g_reconstructStatus {};

void PublishReconstructStatus(const DlssNr::ReconstructV2::StatusSnapshot& snap)
{
    std::lock_guard<std::mutex> lock(g_reconstructStatusMutex);
    g_reconstructStatus.active = snap.active;
    g_reconstructStatus.historyValid = snap.historyValid;
    g_reconstructStatus.hasDepth = snap.hasDepth;
    g_reconstructStatus.workWidth = snap.workWidth;
    g_reconstructStatus.workHeight = snap.workHeight;
    g_reconstructStatus.spatialPasses = snap.spatialPasses;
    g_reconstructStatus.reason = snap.reason;
}
// Existing g_nrMutex serializes publishers; all fields remain atomic for UI readers.
void PublishNrGpuTiming(std::optional<double> ms, UINT64 dispatch = 0)
{
    g_nrGpuTiming.Store(ms, dispatch);
}

// Writes matched before/after frames on request, so comparisons stop depending on video.
capture::FrameCapture g_capture;

// Cleared once per run, so a session's captures are its own and nothing accumulates across launches.
void ClearCaptureDirectory()
{
    static bool cleared = false;

    if (cleared)
        return;

    cleared = true;

    std::error_code ec;
    const auto dir = Util::DllPath().remove_filename() / "dlssnr-capture";

    if (std::filesystem::exists(dir, ec))
    {
        std::filesystem::remove_all(dir, ec);

        if (ec)
            LOG_WARN("DLSS-NR could not clear {}: {}", dir.string(), ec.message());
    }
}

unsigned long long g_frames = 0;

#include "DlssNr_ExposureCalibrate_Dx12.inl"

// Logical frame identity for deferred pairing; feature readiness keeps the raw submission counter.
DlssNrSeamClock g_nrSeamClock;

// A capture requested from outside the game: when the render path has no fence of its own, the write
// waits until this frame count, by which point the GPU is certainly past the copies.
unsigned long long g_captureWriteAtFrame = 0;

// Dropping a file named dlssnr-capture.trigger beside OptiScaler requests a capture, so a session can
// be asked for one from outside the game -- no alt-tab, no menu. Checked once a second, effectively.
DlssNr::CaptureTrigger captureTrigger;

void CheckCaptureTrigger()
{
    if (captureTrigger.Tick(g_frames, [](auto run) {
        if (!ModuleLifetime::CleanupAllowed()) return false;
        static const auto path = Util::DllPath().parent_path() / L"dlssnr-capture.trigger";
        return DlssNr::CpuJobs::Submit([run, trigger = path]() noexcept {
            run([&] { return DeleteFileW(trigger.c_str()) != FALSE; });
        });
    }))
    {
        DlssNr::RequestCapture(capture::kMaxFrames);
        LOG_INFO("DLSS-NR capture requested by trigger file");
    }
}

std::filesystem::path g_dllDir;

const char* SelectedModelFile()
{
    return "nvngx_dlssnr.dll";
}

std::optional<std::filesystem::path> FindSelectedModel()
{
    auto path = Util::FindFilePath(g_dllDir, SelectedModelFile());
    if (!path.has_value())
        path = Util::FindFilePath(Util::ExePath().remove_filename(), SelectedModelFile());
    return path;
}

// Loads the forwarder that owns the calls into the snippet.
bool EnsureForwarder()
{
    if (g_nr.forwarder != nullptr)
        return g_nr.create != nullptr && g_nr.evaluate != nullptr;

    if (g_dllDir.empty())
        g_dllDir = Util::DllPath().remove_filename();

    // Beside OptiScaler first, then beside the executable: someone dropping this into a game folder may
    // reasonably put it in either place.
    auto found = Util::FindFilePath(g_dllDir, "nvngx.dll_dlssnr.dll");

    if (!found.has_value())
        found = Util::FindFilePath(Util::ExePath().remove_filename(), "nvngx.dll_dlssnr.dll");

    if (!found.has_value())
    {
        LOG_ERROR("nvngx.dll_dlssnr.dll not found beside OptiScaler ({}) or the game executable",
                  g_dllDir.string());
        g_nr.reason = "nvngx.dll_dlssnr.dll is missing";
        return false;
    }

    // FindFilePath hands back the file itself, not the directory holding it.
    const auto path = found.value();
    DlssNr::ModelScalars::Invalidate(DlssNr::ModelScalars::Consumer::Dx12);
    g_nr.forwarder = LoadLibraryW(path.wstring().c_str());

    if (g_nr.forwarder == nullptr)
    {
        LOG_ERROR("nvngx.dll_dlssnr.dll found at {} but would not load, error {}", path.string(),
                  GetLastError());
        g_nr.reason = "nvngx.dll_dlssnr.dll would not load";
        return false;
    }

    g_nr.queryRatio = (int (*)(const wchar_t*, void*, unsigned int, float*)) GetProcAddress(
        g_nr.forwarder, "dlssnr_query_scaling_ratio");
    g_nr.lastRatioStage = (const int*) GetProcAddress(g_nr.forwarder, "dlssnr_last_ratio_stage");

    // Only the vendor-neutral port exports this; the NGX forwarder does not.
    g_nr.isPort = GetProcAddress(g_nr.forwarder, "dlssnr_backend_id") != nullptr;

    g_nr.create = (PFN_NrCreate) GetProcAddress(g_nr.forwarder, "dlssnr_call_create");
    g_nr.evaluate = (PFN_NrEvaluate) GetProcAddress(g_nr.forwarder, "dlssnr_call_evaluate_v2");
    g_nr.release = (PFN_NrRelease) GetProcAddress(g_nr.forwarder, "dlssnr_call_release");
    // Optional: an older forwarder simply lacks it, and the model runs as before.
    g_nr.setExtras = (PFN_NrSetExtras) GetProcAddress(g_nr.forwarder, "dlssnr_call_set_extras");
    g_nr.setFloatSlot = (PFN_NrSetFloatSlot) GetProcAddress(g_nr.forwarder, "dlssnr_call_set_float_slot");
    g_nr.probeFloat = (PFN_NrProbeFloat) GetProcAddress(g_nr.forwarder, "dlssnr_call_probe_float");
    g_nr.lastInit = (int*) GetProcAddress(g_nr.forwarder, "dlssnr_call_last_init");
    g_nr.lastCreate = (int*) GetProcAddress(g_nr.forwarder, "dlssnr_call_last_create");
    g_nr.lastModelError = (const char*(*)()) GetProcAddress(g_nr.forwarder, "dlssnr_call_error");

    if (g_nr.create == nullptr || g_nr.evaluate == nullptr)
    {
        g_nr.reason = "Update nvngx.dll_dlssnr.dll from the complete release (NR v2 exports required)";
        return false;
    }

    LOG_INFO("DLSS-NR forwarder loaded from {} ({})", path.string(),
             g_nr.isPort ? "vendor-neutral port, no NGX core needed" : "NVIDIA NGX");
    return true;
}

// The model needs the driver core's own capability block: it carries the snippet and preset callbacks a
// feature expects at create time, which a freshly allocated block does not have.
void DiscoverFloatSlot(NVSDK_NGX_Parameter* params);
void ReportScalingRatios();

bool EnsureCapabilityParams(ID3D12Device* device)
{
    if (g_nr.capabilityParams != nullptr)
        return true;

    if (!NVNGXProxy::IsDx12Inited() && !NVNGXProxy::InitDx12(device))
    {
        g_nr.reason = "the NGX core would not initialise";
        return false;
    }

    if (NVNGXProxy::D3D12_GetCapabilityParameters() == nullptr)
    {
        g_nr.reason = "the NGX core has no capability parameters";
        return false;
    }

    if (NVNGXProxy::D3D12_GetCapabilityParameters()(&g_nr.capabilityParams) != NVSDK_NGX_Result_Success ||
        g_nr.capabilityParams == nullptr)
    {
        g_nr.capabilityParams = nullptr;
        g_nr.reason = "the NGX core refused its capability parameters";
        return false;
    }

    // Before anything is written to it, work out where this block keeps floats.
    DiscoverFloatSlot(g_nr.capabilityParams);

    // Ask the model what scaling ratio it wants, once, for every quality level it might accept.
    //
    // Read-only and answered before any feature exists. The point is to find out whether NVIDIA's own
    // performance mode for this model is reachable: the snippet has ComputeScalingRatioCommon and the
    // kernel table has _ds, _upsample and _upsample_tilesync variants of every fused Swin block, which
    // together suggest the model can run its interior below display resolution natively -- rather than
    // being handed a picture we shrank ourselves, which costs an extra resample of the edit on the way
    // back and quantises the Swin grid to a lattice we chose rather than the one it was trained on.
    ReportScalingRatios();
    return true;
}

// What the model says it wants to run at, per quality level. Logged once, used for nothing yet.
//
// Answered by the snippet's own callback rather than chosen by us. If it answers, NVIDIA ships a
// performance mode for Neural Rendering and the resolution slider is a worse hand-rolled version of
// it. If it does not, the slider is all there is and that is worth knowing too.
void ReportScalingRatios()
{
    if (g_nr.queryRatio == nullptr || g_nr.capabilityParams == nullptr)
        return;

    auto snippet = Util::FindFilePath(g_dllDir, "nvngx_dlssnr.dll");

    if (!snippet.has_value())
        snippet = Util::FindFilePath(Util::ExePath().remove_filename(), "nvngx_dlssnr.dll");

    if (!snippet.has_value())
        return;

    static const char* kNames[] = { "MaxPerf",         "Balanced",    "MaxQuality",
                                    "UltraPerformance", "UltraQuality", "DLAA" };

    char line[512] = {};
    size_t used = 0;
    bool any = false;

    for (unsigned int q = 0; q < 6; ++q)
    {
        float ratio = -1.0f;
        const int rc = g_nr.queryRatio(snippet->wstring().c_str(), g_nr.capabilityParams, q, &ratio);
        int written = 0;

        if (rc == 1)
        {
            any = true;
            written = snprintf(line + used, sizeof(line) - used, "%s=%.4f ", kNames[q], ratio);
        }
        else if (rc == -1)
        {
            written = snprintf(line + used, sizeof(line) - used, "%s=refused ", kNames[q]);
        }

        if (written > 0)
            used += (size_t) written;
    }

    if (any)
        LOG_INFO("DLSS-NR the model's own scaling ratios: {}", line);
    else
        LOG_INFO("DLSS-NR scaling ratio callback not published by this snippet (stage {})",
                 g_nr.lastRatioStage != nullptr ? *g_nr.lastRatioStage : -1);
}

// Works out which vtable slot this parameter block keeps floats in, by writing a known value through
// each candidate and asking for it back through the header's typed getter. Only a slot that returns the
// value it was given is accepted.
//
// Slot 1 is where the public header declares the float overload, so it is tried first and wins wherever
// that assumption holds. It does not hold for the driver's own block: every float written there reads
// back as FAIL_UnsupportedParameter while every uint lands, which is why intensity, local structure,
// local tone and skin structure never did anything.
void DiscoverFloatSlot(NVSDK_NGX_Parameter* params)
{
    if (g_nr.floatSlotKnown || params == nullptr || g_nr.probeFloat == nullptr ||
        g_nr.setFloatSlot == nullptr)
        return;

    g_nr.floatSlotKnown = true;

    static const char* kProbeKey = "DLSSNR.OptiScalerFloatProbe";
    static const int kCandidates[] = { 1, 2, 5, 6, 7, 4, 3, 0 };
    const float expected = 0.375f; // exact in binary, so the round trip is exact or it is wrong

    for (int slot : kCandidates)
    {
        float readBack = 0.0f;
        g_nr.probeFloat(params, kProbeKey, expected, slot);

        if (params->Get(kProbeKey, &readBack) == NVSDK_NGX_Result_Success && readBack == expected)
        {
            g_nr.setFloatSlot(slot);
            LOG_INFO("DLSS-NR float parameters go through vtable slot {}", slot);
            return;
        }
    }

    LOG_ERROR("DLSS-NR could not find the float setter: intensity, local structure, local tone and skin "
              "structure will have no effect. The uint parameters still apply.");
}

// Switching inject points changes the surface format underneath the scratch set: the finished frame
// works in the swapchain's format, the pre-frame-generation path in the upscaler's. A stale set either
// clamps linear HDR into an 8-bit texture -- wrong brightness until something forces a rebuild -- or
// hands CopyResource mismatched formats, which fails silently and makes the whole pass appear to do
// nothing. So the set is torn down whenever the format it was built for is not the format needed now.
// Retired model features and surfaces are freed only after their recorded GPU work completes.
// Releasing them immediately was the device hang: with frame generation the GPU runs several frames
// behind, this work rides the game's own queue that no module fence covers, and an NGX feature or
// scratch texture freed under in-flight work kills the device.
NrGpuExecutionLifetime g_nrGpuWork;
DlssNrGpuLifetime::Use g_exclusiveModelRecording;
DlssNrGpuLifetime::Uses g_modelRecordings;

DlssNrGpuLifetime::Use NrRecording(ID3D12Device* device, ID3D12CommandList* list)
{
    ID3D12CommandList* real = nullptr;
    if (list && Util::CheckForRealObject(__FUNCTION__, list, (IUnknown**) &real)) list = real;
    auto token = g_nrGpuWork.Recording(device, list);
    if (token) DlssNrWatchedLists::Add(list);
    return token;
}

// Requires the caller-held g_nrMutex (all calls are inside Dispatch). The same
// mutex guards FinishedPictureSubmittedReal / FinishedPictureResetCommandList
// and token retirement via Registry::Collect, AcquireSlot and TickNrRetired.
// shared_ptr alone is not synchronization for executions/submitted/listOwner.
// Read the existing token; never poll, retain, unwrap or infer a submit queue.
// Native generation belongs to the producer input, not the feature or list object.
std::string NrRecordingLogIdentity(const DlssNrGpuLifetime::Use& use,
                                   const native::NrInputObservation::Dispatch* input,
                                   void* feature, unsigned long long buildEpoch)
{
    const auto address = [](const void* value) -> std::string {
        return value ? std::format("0x{:X}", reinterpret_cast<uintptr_t>(value)) : "UNKNOWN";
    };
    std::string submissions;
    if (use)
        for (const auto& execution : use->executions)
        {
            if (!execution.queue) continue;
            if (!submissions.empty()) submissions += ";";
            submissions += std::format("queue={},fence={},target={}", address(execution.queue.Get()),
                                       address(execution.fence.Get()), execution.target);
        }
    // A completed token may have already retired listOwner. Its generation still
    // joins this ready event to the exact list logged at creation; do not use the
    // current dispatch's (potentially reset/reused) list as the creation list.
    return std::format(
        "pid={} feature={} feature_build_epoch={} feature_generation=UNKNOWN "
        "recording_token={} recording_generation={} recording_list={} list_object_generation=UNKNOWN "
        "submitted={} actual_submissions=[{}] native_model_generation={} native_input_epoch={} "
        "native_input_list={} native_input_queue={} queue_scope=input_provenance_not_submit model_gpu_complete=UNKNOWN",
        GetCurrentProcessId(), address(feature), buildEpoch, address(use.get()),
        use ? std::to_string(use->generation) : "UNKNOWN", address(use ? use->listOwner.Get() : nullptr),
        use ? (use->submitted ? "true" : "false") : "UNKNOWN",
        submissions.empty() ? "UNKNOWN" : submissions,
        input ? std::to_string(input->generation) : "UNKNOWN",
        input ? std::to_string(input->epoch) : "UNKNOWN", address(input ? input->list : nullptr),
        address(input ? input->queue : nullptr));
}

void ParkNrFeature(void*& feature, void (*releaseFn)(void*) = nullptr,
                  NVSDK_NGX_Parameter** parameters = nullptr)
{
    g_nrGpuWork.ParkFeature(feature,releaseFn,parameters);
}
void ParkNrResource(ID3D12Resource*& resource) { g_nrGpuWork.ParkResource(resource); }

void ParkLayerSurfaces()
{
    for (auto& slot : g_nr.layerSlots)
    {
        for (auto& pair : slot.surfaces)
        {
            ParkNrResource(pair.input);
            ParkNrResource(pair.answer);
        }
        slot = {};
    }
    g_nr.layerPlan = {};
}
void CollectRetiredNrAllocations()
{
    g_nrGpuWork.CollectCompleted(g_nr.release,+[](NVSDK_NGX_Parameter* parameters) {
        if (auto destroy=NVNGXProxy::D3D12_DestroyParameters()) destroy(parameters);
    });
}
void TickNrRetired()
{
    DlssNrGuideObservation::Poll();
    CollectRetiredNrAllocations();
}

// The inject point decides which buffer is being measured -- the upscaler's linear output or the
// finished frame in swapchain format -- so a reading taken before a change describes a different
// picture to one taken after. Everything else that depends on the format is invalidated here.
// Model and proxy formats describe actual internal allocations (R11 sources use RGBA16F).
// colorCopy, colorSmall and outputNative share the proxy format. Both are checked because a real
// colour-family change must invalidate the set even when the packed model remains RGBA16F.
// Game-copy surfaces check their exact format at their own use sites; an RGBA8/BGRA8 swap replaces only those,
// through the same GPU retirement path, without forgetting calibration or parking the model features.
void ReleaseSurfacesIfFormatChanged(DXGI_FORMAT modelFormat, DXGI_FORMAT colourFormat)
{
    const DXGI_FORMAT haveModel = g_nr.output != nullptr ? g_nr.output->GetDesc().Format : DXGI_FORMAT_UNKNOWN;
    const DXGI_FORMAT haveColour = g_nr.colorCopy != nullptr ? g_nr.colorCopy->GetDesc().Format : DXGI_FORMAT_UNKNOWN;

    if (!DlssNr::SurfacesStale((int) haveModel, (int) modelFormat, (int) haveColour, (int) colourFormat))
        return;

    LOG_INFO("DLSS-NR rebuilding surfaces: model format {} -> {}, colour format {} -> {} (inject point or Compress "
             "screen edges changed) pid={} dispatch={} retiredEntries={} trackedRecordings={} registryHalted={} "
             "watchedOverflow={} watchedOverflowPeak={}",
             (int) haveModel, (int) modelFormat, (int) haveColour, (int) colourFormat,
             GetCurrentProcessId(), g_frames, g_nrGpuWork.RetiredCount(), g_nrGpuWork.Tracked(), g_nrGpuWork.Halted(),
             DlssNrWatchedLists::g_overflowCount.load(std::memory_order_acquire),
             DlssNrWatchedLists::g_overflowPeak.load(std::memory_order_relaxed));


    ParkNrFeature(g_nr.feature);
    g_nr.featurePendingSubmission = false;
    g_nr.featureCreateUse.reset();

    // The extras go with it: they were built for this raster and this tuning too.
    for (unsigned int i = 1; i < DlssNr::MaxPassCount; ++i)
    {
        ParkNrFeature(g_nr.passFeature[i]);
        g_nr.passNeedsReset[i] = false;
        g_nr.passCreateFailed[i] = false;
        g_nr.passPendingSubmission[i] = false;
        g_nr.passCreateUse[i].reset();
    }

    for (ID3D12Resource** r :
         { &g_nr.output, &g_nr.passScratch, &g_nr.layerLookScratch, &g_nr.passClampScratch, &g_nr.passClampScratch2, &g_nr.colorCopy,
           &g_nr.hdrCopy, &g_nr.colorSmall, &g_nr.outputNative, &g_nr.activeColor, &g_nr.lutScratch,
           &g_nr.sceneGuideMotion, &g_nr.sceneGuideDepth, &g_nr.historyDebug })
        ParkNrResource(*r);

    g_nr.sceneModelContract = {};
    ParkLayerSurfaces();
    g_nr.historyDebugDevice=nullptr;g_nr.historyDebugQueue=nullptr;
    g_nr.passScratchFailed = false;
    g_nr.layerLookScratchFailed = false;
    g_nr.passClampScratchFailed = false;
    g_nr.passClampScratch2Failed = false;
    g_nr.lutScratchFailed = false;

    g_nr.reset = true;
}

void Barrier(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res, D3D12_RESOURCE_STATES from,
             D3D12_RESOURCE_STATES to);

// The meter's grid is R32_FLOAT, which makes a row exactly 64 * 4 = 256 bytes -- the alignment a
// texture-to-buffer copy demands, met without padding, so the readback is a flat array of floats.
constexpr unsigned int kMeterRowBytes = kDlssNrMeterGrid * sizeof(float);
constexpr unsigned int kMeterBytes = kMeterRowBytes * kDlssNrMeterGrid;

// Records the copy of this frame's grid into whichever readback buffer is furthest from being read.
// Same shape as the meter's copy, against the calibration surface and its own ring.
void CopyMeterToReadback(ID3D12GraphicsCommandList* cmdList, ID3D12Device* device,
                         bool exposureBound)
{
    const unsigned int slot = (unsigned int) (g_nr.meterFrames % 4);

    if (g_nr.meterReadback[slot] == nullptr)
        return;

    // Travels with the grid: read back three frames from now, alongside the tiles it describes.
    g_nr.meterExposureKind[slot] = exposureBound ? 1u : 0u;
    g_nr.meterPairHasGame[slot] = false;
    g_nr.meterExposurePreExposure[slot] = g_nr.gamePreExposure;

    D3D12_TEXTURE_COPY_LOCATION src {};
    src.pResource = g_nr.meter;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION dst {};
    dst.pResource = g_nr.meterReadback[slot];
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Offset = 0;
    dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_FLOAT;
    dst.PlacedFootprint.Footprint.Width = kDlssNrMeterGrid;
    dst.PlacedFootprint.Footprint.Height = kDlssNrMeterGrid;
    dst.PlacedFootprint.Footprint.Depth = 1;
    dst.PlacedFootprint.Footprint.RowPitch = kMeterRowBytes;

    Barrier(cmdList, g_nr.meter, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Barrier(cmdList, g_nr.meter, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    g_nr.meterFrames++;
}

// Queues the automatic exposure's 1x1 value for readback, into the same ring the game's exposure uses.
// Only the menu and anchor capture read it; the picture uses the texture itself.
//
// With `withGameExposure`, the courier has just put the game's exposure in the meter's tile (0,0), and it rides in texel 1
// of the same slot: a pair from one frame, for the follow-game calibration.
//
// With `raw` (in the copy-source state), Automatic's reading before eye adaptation rides in texel 2, for the log.
void CopyAutoExposureToReadback(ID3D12GraphicsCommandList* cmdList, float preExposure, bool withGameExposure,
                                ID3D12Resource* raw)
{
    if (g_nr.autoExposure == nullptr)
        return;

    const unsigned int slot = (unsigned int) (g_nr.meterFrames % 4);
    ID3D12Resource* buffer = g_nr.meterReadback[slot];

    if (buffer == nullptr)
        return;

    g_nr.meterExposureKind[slot] = 2u;
    g_nr.meterExposurePreExposure[slot] = std::isfinite(preExposure) && preExposure > 1e-6f ? preExposure : 1.0f;

    D3D12_TEXTURE_COPY_LOCATION src {};
    src.pResource = g_nr.autoExposure;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION dst {};
    dst.pResource = buffer;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Offset = 0;
    dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_FLOAT;
    dst.PlacedFootprint.Footprint.Width = 1;
    dst.PlacedFootprint.Footprint.Height = 1;
    dst.PlacedFootprint.Footprint.Depth = 1;
    dst.PlacedFootprint.Footprint.RowPitch = kMeterRowBytes;

    Barrier(cmdList, g_nr.autoExposure, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Barrier(cmdList, g_nr.autoExposure, D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    g_nr.meterPairHasGame[slot] = false;
    g_nr.meterHasRaw[slot] = raw != nullptr;

    if (raw != nullptr)
    {
        D3D12_TEXTURE_COPY_LOCATION rawSrc = src;
        rawSrc.pResource = raw;
        D3D12_TEXTURE_COPY_LOCATION rawDst = dst;
        rawDst.PlacedFootprint.Footprint.Width = kDlssNrMeterGrid;
        cmdList->CopyTextureRegion(&rawDst, 2, 0, 0, &rawSrc, nullptr);
    }

    if (withGameExposure && g_nr.meter != nullptr)
    {
        D3D12_TEXTURE_COPY_LOCATION meterSrc {};
        meterSrc.pResource = g_nr.meter;
        meterSrc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        meterSrc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION pairDst = dst;
        pairDst.PlacedFootprint.Footprint.Width = kDlssNrMeterGrid;

        const D3D12_BOX tile0 { 0, 0, 0, 1, 1, 1 };

        Barrier(cmdList, g_nr.meter, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmdList->CopyTextureRegion(&pairDst, 1, 0, 0, &meterSrc, &tile0);
        Barrier(cmdList, g_nr.meter, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        g_nr.meterPairHasGame[slot] = true;
    }

    g_nr.meterFrames++;
    g_nr.autoExposureFrames++;
}

// Copies the meter's whole grid into `buffer`, leaving the meter as it found it (a UAV). Unlike
// CopyMeterToReadback this is not part of the exposure ring: it advances nothing and nothing reads
// it but the frame statistics diagnostic below.
void CopyMeterGridTo(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* buffer)
{
    D3D12_TEXTURE_COPY_LOCATION src {};
    src.pResource = g_nr.meter;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION dst {};
    dst.pResource = buffer;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Offset = 0;
    dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_FLOAT;
    dst.PlacedFootprint.Footprint.Width = kDlssNrMeterGrid;
    dst.PlacedFootprint.Footprint.Height = kDlssNrMeterGrid;
    dst.PlacedFootprint.Footprint.Depth = 1;
    dst.PlacedFootprint.Footprint.RowPitch = kMeterRowBytes;

    Barrier(cmdList, g_nr.meter, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Barrier(cmdList, g_nr.meter, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

const char* DiagFormatName(DXGI_FORMAT format)
{
    switch (format)
    {
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return "R32G32B32A32_FLOAT";
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return "R16G16B16A16_FLOAT";
        case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10_FLOAT";
        case DXGI_FORMAT_R10G10B10A2_UNORM: return "R10G10B10A2_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "R8G8B8A8_UNORM_SRGB";
        case DXGI_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "B8G8R8A8_UNORM_SRGB";
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return "R16G16B16A16_TYPELESS";
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return "R8G8B8A8_TYPELESS";
        default: return "other";
    }
}

float DiagSrgbEncode(float linear)
{
    linear = std::clamp(linear, 0.0f, 1.0f);
    return linear <= 0.0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
}

// Reads the sample queued by the FrameStats block in Dispatch and writes one log line.
//
// The grid is the meter's own: the mean luminance of each of 64x64 screen tiles of the frame NR was
// handed, before this pass wrote anything. Divided by the pre-exposure that is scene units. A tile is
// an average of a few hundred pixels, so a sun disc is diluted and "max" here is the brightest tile,
// not the brightest pixel; what it does show reliably is whether the frame lives near 1 (display
// scaled) or far above it (scene referred).
//
// "proxy sRGB" is the brightness the model would see at that luminance under the white point in force,
// before the soft knee: sRGB(value / white point). Compare it with what the same part of the picture
// looks like on screen.
void ReportFrameStats(float whitePoint, uint32_t source)
{
    ID3D12Resource* gridBuffer = g_nr.diagGridReadback;
    ID3D12Resource* exposureBuffer = g_nr.diagExposureReadback;
    g_nr.diagQueuedAt = 0;

    if (gridBuffer == nullptr || exposureBuffer == nullptr)
        return;

    void* gridMapped = nullptr;
    void* exposureMapped = nullptr;
    D3D12_RANGE range { 0, kMeterBytes };
    std::string proxyText = "not measured";

    if (g_nr.diagProxyQueued && g_nr.diagProxyReadback != nullptr)
    {
        void* proxyMapped = nullptr;

        if (SUCCEEDED(g_nr.diagProxyReadback->Map(0, &range, &proxyMapped)) && proxyMapped != nullptr)
        {
            std::vector<float> encoded;
            const float* p = (const float*) proxyMapped;

            for (unsigned int i = 0; i < kDlssNrMeterGrid * kDlssNrMeterGrid; ++i)
            {
                if (std::isfinite(p[i]) && p[i] >= 0.0f)
                    encoded.push_back(p[i]);
            }

            D3D12_RANGE none { 0, 0 };
            g_nr.diagProxyReadback->Unmap(0, &none);

            if (encoded.size() >= 64)
            {
                std::sort(encoded.begin(), encoded.end());
                double total = 0.0;
                size_t bright = 0;

                for (float v : encoded)
                {
                    total += v;
                    bright += v > 0.9f;
                }

                const auto at = [&](float q) { return encoded[(size_t) ((float) (encoded.size() - 1) * q)]; };
                proxyText = std::format("tile luma p05 {:.2f} p25 {:.2f} p50 {:.2f} p75 {:.2f} p95 {:.2f} max {:.2f}, mean {:.2f}, tiles above 0.9: {:.0f}%",
                                        at(0.05f), at(0.25f), at(0.5f), at(0.75f), at(0.95f), encoded.back(),
                                        (float) (total / (double) encoded.size()),
                                        100.0f * (float) bright / (float) encoded.size());
            }
        }
    }

    if (FAILED(gridBuffer->Map(0, &range, &gridMapped)) || gridMapped == nullptr)
        return;

    if (FAILED(exposureBuffer->Map(0, &range, &exposureMapped)) || exposureMapped == nullptr)
    {
        D3D12_RANGE nothingWritten { 0, 0 };
        gridBuffer->Unmap(0, &nothingWritten);
        return;
    }

    const float preExposure = std::isfinite(g_nr.diagPreExposure) && g_nr.diagPreExposure > 1e-6f
                                  ? g_nr.diagPreExposure
                                  : 1.0f;
    const float* grid = (const float*) gridMapped;
    const float gameExposure = ((const float*) exposureMapped)[0];

    std::vector<float> scene;
    scene.reserve(kDlssNrMeterGrid * kDlssNrMeterGrid);

    for (unsigned int i = 0; i < kDlssNrMeterGrid * kDlssNrMeterGrid; ++i)
    {
        if (std::isfinite(grid[i]) && grid[i] >= 0.0f)
            scene.push_back(grid[i] / preExposure);
    }

    const bool haveExposure = g_nr.diagExposureSupplied && std::isfinite(gameExposure) && gameExposure > 0.0f;
    D3D12_RANGE nothingWritten { 0, 0 };
    gridBuffer->Unmap(0, &nothingWritten);
    exposureBuffer->Unmap(0, &nothingWritten);

    if (scene.size() < 64)
        return;

    std::sort(scene.begin(), scene.end());

    const auto percentile = [&](float p) { return scene[(size_t) ((float) (scene.size() - 1) * p)]; };

    double sum = 0.0;
    double logSum = 0.0;
    size_t above1 = 0, above10 = 0, above100 = 0;

    for (float v : scene)
    {
        sum += v;
        logSum += std::log(std::max(v, 1e-8f));
        above1 += v > 1.0f;
        above10 += v > 10.0f;
        above100 += v > 100.0f;
    }

    const float count = (float) scene.size();
    const float mean = (float) (sum / count);
    const float logAverage = (float) std::exp(logSum / count);

    // The Automatic meter's black-tile rule (dlssnr.hlsl, gMode 13): 12 stops below the mean of the tiles at or
    // below 16x the plain mean (the sun and lamps left out of the reference), or the plain mean when none are.
    double coreSum = 0.0;
    size_t coreCount = 0;

    for (float v : scene)
        if (v <= mean * 16.0f)
            coreSum += v, ++coreCount;

    const float blackLevel = (coreCount > 0 ? (float) (coreSum / (double) coreCount) : mean) * std::exp2(-12.0f);
    const float blackShare =
        100.0f * (float) std::count_if(scene.begin(), scene.end(), [&](float v) { return v <= blackLevel; }) / count;
    const float p50 = percentile(0.50f);
    const float p95 = percentile(0.95f);
    const float safeWhite = std::max(whitePoint, 1e-6f);

    std::string exposureText = "none supplied";

    if (haveExposure)
        exposureText = std::format("{:.5g} (white point it would give: {:.4g})", gameExposure, preExposure / gameExposure);

    std::string autoText = "n/a";

    if (source == 3 && g_nr.autoExposureValue > 1e-8f)
        autoText = std::format("{:.5g} (white point it gives: {:.4g}){}{}", g_nr.autoExposureValue,
                               g_nr.autoExposurePreExposure / g_nr.autoExposureValue,
                               g_nr.autoExposureAdapting
                                   ? std::format(", eye adaptation {:.1f} s brighter / {:.1f} s darker, meter reading {:.5g}",
                                                 DlssNrExposureAdapt::Seconds(
                                                     Config::Instance()->DlssNrAutoExposureAdaptBrighterSeconds.value_or_default(),
                                                     DlssNrExposureAdapt::kDefaultBrighterSeconds),
                                                 DlssNrExposureAdapt::Seconds(
                                                     Config::Instance()->DlssNrAutoExposureAdaptDarkerSeconds.value_or_default()),
                                                 g_nr.autoExposureRawValue)
                                   : std::string(),
                               g_nr.followingGame
                                   ? std::format(", following the game's exposure (calibration {:+.2f} EV)",
                                                 DlssNrFollowGame::Instance().OffsetEv())
                               : DlssNrFollowGame::Instance().Locked()
                                   ? std::format(", not following (calibration {:+.2f} EV)",
                                                 DlssNrFollowGame::Instance().OffsetEv())
                                   : std::string());

    LOG_INFO("DLSS-NR frame stats: {} ({}) {}x{}, source {}, pre-exposure {:.5g}, game exposure {}, "
             "auto exposure {}, white point {:.4g}; tile luma in scene units: min {:.3g} p05 {:.3g} p25 {:.3g} "
             "p50 {:.3g} p75 {:.3g} p95 {:.3g} p99 {:.3g} max {:.3g}, mean {:.3g}, log-average {:.3g}; tiles "
             "above 1: {:.0f}%, above 10: {:.0f}%, above 100: {:.0f}%, black (left out of Automatic): {:.0f}%; proxy sRGB at p50 {:.2f}, at "
             "log-average {:.2f}, at mean {:.2f}, at p95 {:.2f}; MEASURED PROXY (sRGB-encoded, what the model is shown{}): {}",
             DiagFormatName(g_nr.diagFormat), (int) g_nr.diagFormat, g_nr.diagWidth, g_nr.diagHeight, source,
             preExposure, exposureText, autoText, whitePoint, scene.front(), percentile(0.05f),
             percentile(0.25f), p50, percentile(0.75f), p95, percentile(0.99f), scene.back(), mean,
             logAverage, 100.0f * (float) above1 / count, 100.0f * (float) above10 / count,
             100.0f * (float) above100 / count, blackShare, DiagSrgbEncode(p50 / safeWhite),
             DiagSrgbEncode(logAverage / safeWhite), DiagSrgbEncode(mean / safeWhite),
             DiagSrgbEncode(p95 / safeWhite), g_nr.diagPassthrough ? ", passthrough: frame handed over untouched" : "", proxyText);

    if (const Config* config = Config::Instance())
    {
        const unsigned int passes = std::clamp(config->DlssNrPasses.value_or_default(), 1u, DlssNr::MaxPassCount);
        for (unsigned int pass = 0; pass < passes; ++pass)
        {
            const auto profile = DlssNr::Profiles::EffectivePassProfile(*config, pass);
            LOG_INFO("DLSS-NR per-layer profile evidence: pass={} source={} preset={} style={} intensity={:.3f} "
                     "structure={:.3f} tone={:.3f} skin={:.3f} autoMask={}",
                     pass + 1, DlssNr::Profiles::SourceName(profile.source), profile.preset, profile.style,
                     profile.tuning.intensity, profile.tuning.structure, profile.tuning.tone,
                     profile.tuning.skin, profile.tuning.autoMask);
        }
    }
}

// Takes the game's exposure out of tile 0 of the grid recorded three frames ago.
//
// Only tile 0 is written now. The frame-statistics meter this served was removed: a divisor measured
// off a frame this pass writes is a feedback loop rather than a measurement. What is left is a
// courier -- the game's exposure is a 1x1 texture in a resource state this pass did not set and must
// not transition, so the shader reads it as an SRV and it rides home on a readback that exists.
// Reads the calibration grid written four frames ago and turns it into one number.
//
// A high percentile of tile peaks, not the maximum: the maximum is a sun or a specular hit and would
// normalise the whole picture into the dark. The 90th percentile is high enough to sit at the top of
// the real range and common enough that no single highlight decides it.
void ConsumeMeterReadback()
{
    if (g_nr.meterFrames < 4)
        return;

    const unsigned int slot = (unsigned int) (g_nr.meterFrames % 4);
    ID3D12Resource* buffer = g_nr.meterReadback[slot];

    if (buffer == nullptr)
        return;

    void* mapped = nullptr;
    D3D12_RANGE range { 0, 3 * sizeof(float) };

    if (FAILED(buffer->Map(0, &range, &mapped)) || mapped == nullptr)
        return;

    const float* src = (const float*) mapped;

    // Only believed when the frame that wrote this grid actually had an exposure texture bound. With
    // nothing bound DispatchPass substitutes the source picture, and tile 0 is then a scene pixel
    // rather than an exposure -- believing it made the white point follow the top-left corner of the
    // screen, which in Cyberpunk moved by up to 272x between frames and flashed the whole picture.
    //
    // When it is not believed gameExposure keeps its last good value, or stays 0 and lets
    // ResolveWhitePoint fall back to the slider, which is what a game supplying none should get.
    if (g_nr.meterExposureKind[slot] == 1u && std::isfinite(src[0]) && src[0] > 0.0f)
    {
        g_nr.gameExposure = src[0];
    }
    else if (g_nr.meterExposureKind[slot] == 2u && std::isfinite(src[0]) && src[0] > 0.0f)
    {
        g_nr.autoExposureValue = src[0];
        g_nr.autoExposurePreExposure = g_nr.meterExposurePreExposure[slot];
        g_nr.autoExposureRawValue = g_nr.meterHasRaw[slot] && std::isfinite(src[2]) ? src[2] : src[0];

        DlssNr::ReportAutoExposureDefaults();

        // The game's exposure from the same frame, when it supplied one. Learned against only while following the
        // game's exposure (DlssNr_GameDefaults.h).
        if (g_nr.meterPairHasGame[slot] && std::isfinite(src[1]) && src[1] > 0.0f)
        {
            g_nr.autoPairGameExposure = src[1];
            g_nr.autoPairPreExposure = g_nr.meterExposurePreExposure[slot];

            // Against the meter's own reading of that frame, not eye adaptation's eased value: the pair is one frame.
            const float autoReading = g_nr.meterHasRaw[slot] && std::isfinite(src[2]) && src[2] > 0.0f
                                          ? src[2]
                                          : g_nr.autoExposureValue;

            if (DlssNr::FollowGameOn(*Config::Instance()) &&
                DlssNrFollowGame::Instance().Feed(g_nr.autoExposurePreExposure / autoReading,
                                                  g_nr.autoPairPreExposure / g_nr.autoPairGameExposure))
                LOG_INFO("DLSS-NR automatic exposure: calibrated against the game's own exposure: {:+.2f} EV "
                         "(Automatic's base white point is {:.3g}x the game's); follows the game's exposure from here "
                         "while AutoExposureFollowGame is on",
                         DlssNrFollowGame::Instance().OffsetEv(), DlssNrFollowGame::Instance().Scale());
            else if (DlssNr::FollowGameOn(*Config::Instance()))
                DlssNr::SayFollowTrack(DlssNrFollowGame::Instance().Track(
                    g_nr.autoExposurePreExposure / autoReading, g_nr.autoPairPreExposure / g_nr.autoPairGameExposure,
                    GetTickCount64(), DlssNrExposureCalibrate::HoldsFollow(DlssNrExposureCalibrate::TheRun(), GetTickCount64())));
        }
    }

    D3D12_RANGE nothingWritten { 0, 0 };
    buffer->Unmap(0, &nothingWritten);
}

// Forget everything the meter knows, so nothing read before this moment can be believed after it.
//
// The exposure is written only inside the block that dispatches the meter, and that block does not
// run while the option is off. Nothing used to clear any of this when it stopped, so the reading
// simply froze: switching the option back on returned the value from whenever it was switched off,
// and ResolveWhitePoint took it as current because a held value is exactly what it expects to see.
// GTA V's exposure spans 0.127 to 0.511 in one session, so re-enabling in different light handed the
// encode a white point up to 4x wrong -- which trips the soft knee, scales the model's answer away
// and leaves its hue behind. That is the colour cast, and it looked random because it depends on the
// light at the moment of the PREVIOUS switch-off, which nothing on screen shows.
//
// The readback ring made it worse. `meterFrames` also only advances inside that block, so the four
// slots kept their contents and their valid flags across the gap, and the first frames after
// re-enabling consumed buffers written before it as though they had just arrived.
//
// Zero is not a fallback value here, it is the absence of one: ResolveWhitePoint's `> 1e-6f` guard
// fails and the manual slider is used, which is what a game supplying no exposure already gets.
void InvalidateExposureMeter()
{
    g_nr.gameExposure = 0.0f;
    g_nr.autoExposureValue = 0.0f;
    g_nr.autoExposurePreExposure = 1.0f;
    g_nr.autoExposureRawValue = 0.0f;
    g_nr.autoExposureAdapter.Invalidate();
    g_nr.autoPairGameExposure = 0.0f;
    g_nr.autoPairPreExposure = 1.0f;

    for (uint32_t& kind : g_nr.meterExposureKind)
        kind = 0u;

    for (bool& pair : g_nr.meterPairHasGame)
        pair = false;

    // Re-arms the `< 4` guard in ConsumeMeterReadback, so nothing is read back until four frames
    // have genuinely been queued since this point.
    g_nr.meterFrames = 0;
}

// Turns what the meter saw into the divisor the encode uses, or falls back to the slider.
//
// `cut` says the exposure may jump rather than drift, and it is the difference between this working
// and not. GTA V's character switch pulls the camera up through the sky: a linear HDR buffer's sky is
// tens of times brighter than the ground, the proxy clips to flat white, and the frame blows out until
// the camera comes back down. Easing across that at two percent a frame takes three and a half
// seconds, which is longer than the transition -- so a meter that only eases would lag through the
// whole thing and fix nothing.
//
// So a cut snaps and a drift eases. Walking out of a cave is a drift; a camera cut is not, and
// pretending otherwise to avoid pumping just moves the failure somewhere more visible.
float ResolveWhitePoint(const Config& cfg, bool isHdrBuffer)
{
    const float slider = cfg.DlssNrWhitePointScale.value_or_default();

    // A frame the game already tone mapped is display-referred: white is at 1 by definition and there
    // is nothing to measure. The slider stays available as a manual exposure on that path.
    if (!isHdrBuffer)
        return slider;

    // The game's own exposure, where it supplies one.
    //
    // Exposure is the step that makes a cave and a field comparable: the renderer works in arbitrary
    // scene-referred units and multiplies by this before tone mapping, which is precisely why one
    // fixed paper white cannot serve both. FSR spells the relationship out -- frame / preExposure *
    // exposure -- so undoing it gives the divisor this pass wants, and paper white becomes a constant
    // on top rather than a value chasing the scene.
    //
    // Unlike anything measured off the frame this cannot be moved by what the pass writes, which is
    // what killed the statistical meter. It is the game's number, decided upstream.
    //
    // Held across the frames where the texture is absent -- GTA V dropped it three times in one
    // session -- because falling back to a default on those frames is a flicker, not a fallback.
    // The scan's anchor, where the game supplies no exposure of its own.
    //
    // Only ratios are used, so the units of the buffer never have to be known -- which is the whole
    // reason this is anchored rather than absolute. The anchor is the user's own white point at the
    // moment they pressed the button; everything after that is the scan moving it.
    //
    // Deliberately below the exposure texture in priority and mutually exclusive with it in the
    // menu. A game that hands over a real exposure has no business being driven by a buffer found by
    // its shape, and two sources fighting over one number is the class of bug worth making
    // unreachable rather than merely unlikely.
    if (cfg.DlssNrWhitePointSource.value_or_default() == 2)
    {
        // Multi-point: one or more calibration points the user placed, interpolated in log space by
        // the current scan value. One point is the original ratio law; more fit the buffer's actual
        // relationship so the white point holds across the whole range, not only near one anchor.
        const float w = DlssNr::ExposureScan::AnchoredWhitePoint(
            DlssNr::ExposureScan::BestValue(), cfg.DlssNrScanInverted.value_or_default(),
            cfg.DlssNrScanTrim.value_or_default());

        if (w > 0.0f)
            return w;
    }

    if (cfg.DlssNrWhitePointSource.value_or_default() == 1 && g_nr.gameExposure > 1e-6f)
    {
        // Its own setting, not the manual divisor. See Config: they are different quantities with
        // different units and different sensible ranges, and sharing one value meant adjusting the
        // trim destroyed the divisor somebody had found by hand.
        //
        // Still bounded at the point of use rather than only in the menu that draws it.
        //
        // Bounding it at the slider would have been cosmetic: someone who found 64 by hand on the
        // manual path and then switched the exposure source on keeps that 64 in their ini, and the
        // composition would go on reading it until they happened to touch the control. The picture
        // would be wrong for a reason the menu was no longer showing.
        //
        // Their value is left in the config untouched, so switching back to manual restores the
        // number they arrived at. It is only what this path consumes that is limited.
        //
        // The Trim is the slider, or interpolated from the Trim anchors at this base white point when
        // there are any. See DlssNr_TrimAnchors.h.
        //
        // What the Trim multiplies follows the scale (DlssNr_GameScale.h), but the points stay keyed by the game's
        // exposure, the scene's brightness, in both scales.
        const float baseWhitePoint = DlssNrGameScale::WhiteBase(cfg.DlssNrGameExposureScale.value_or_default(),
                                                                g_nr.gamePreExposure, g_nr.gameExposure);
        const float anchorKey = DlssNrGameScale::AnchorKey(g_nr.gamePreExposure, g_nr.gameExposure);
        const auto anchors = DlssNrTrim::Parse(cfg.DlssNrGameExposureTrimAnchors.value_or_default());
        const float trim = DlssNrTrim::TrimForKey(anchorKey, cfg.DlssNrWhitePointTrim.value_or_default(), anchors,
                                                  cfg.DlssNrGameExposureTrimPreview.value_or_default());

        return std::clamp(baseWhitePoint * trim, 0.01f, 4096.0f);
    }

    // Automatic exposure. The shader recomputes this from the live 1x1 texture every frame; this is the
    // value it falls back to, and what the menu shows, from the readback three frames behind.
    //
    // Measured off the frame the encode is about to read -- the upscaler's fresh output -- and never
    // off anything this pass has written. That is the difference from the statistical meter removed
    // below, which read its own output and chased it.
    if (cfg.DlssNrWhitePointSource.value_or_default() == 3 && g_nr.autoExposureValue > 1e-8f)
    {
        // Following the game (DlssNr_FollowGame.h): the game's base white point times the learned calibration, which
        // is where Automatic's own would sit. The shader does the same from the game's live texture.
        const float baseWhitePoint = AutoBaseWhitePoint();
        const auto anchors = DlssNrTrim::Parse(cfg.DlssNrAutoExposureTrimAnchors.value_or_default());
        const float trim = DlssNrTrim::TrimForKey(baseWhitePoint, DlssNr::AutoTrimEffective(cfg),
                                                  anchors, cfg.DlssNrAutoExposureTrimPreview.value_or_default());

        return std::clamp(baseWhitePoint * trim, 0.01f, 4096.0f);
    }

    // Otherwise the slider, and only the slider.
    //
    // Measuring white from the frame was tried and removed. It could not be made to work because the
    // pass writes the frame it measures: in Enshrouded one session walked the divisor from 0.010 to
    // 97.910, and toggling NR at a fixed spot read 41.31 off and 0.46 on. Two attempts to damp it --
    // a relative lit threshold, then a rate limit with a cut snap -- both treated a coupled system as
    // a noisy one and neither held. A constant cannot do that, which is the whole argument for it,
    // and is what RenoDX has always done.
    return slider;
}

// The exposure fields of an encode or resolve dispatch, for the source in force. The shader uses them
// when it recomputes the white point from a live exposure texture, and ignores them otherwise.
void FillExposureConstants(DlssNrConstants& params, const Config& cfg, uint32_t source, float preExposure)
{
    const bool automatic = source == 3;
    const auto anchors = DlssNrTrim::Parse(automatic ? cfg.DlssNrAutoExposureTrimAnchors.value_or_default()
                                                     : cfg.DlssNrGameExposureTrimAnchors.value_or_default());

    params.PreExposure = preExposure;
    DlssNrTrim::FillConstants(params,
                              automatic ? DlssNr::AutoTrimEffective(cfg)
                                        : cfg.DlssNrWhitePointTrim.value_or_default(),
                              anchors,
                              automatic ? cfg.DlssNrAutoExposureTrimPreview.value_or_default()
                                        : cfg.DlssNrGameExposureTrimPreview.value_or_default(),
                              cfg.DlssNrAutoExposureShadowProtection.value_or_default());
}

ID3D12Resource* CreateScratch(ID3D12Device* device, DXGI_FORMAT format, unsigned int width,
                              unsigned int height)
{
    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    // The model writes its result, so the destination has to be a UAV.
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    ID3D12Resource* res = nullptr;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&res));
    return res;
}

void Barrier(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* res, D3D12_RESOURCE_STATES from,
             D3D12_RESOURCE_STATES to)
{
    if (from == to)
        return;

    D3D12_RESOURCE_BARRIER b {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    cmdList->ResourceBarrier(1, &b);
}

// A typeless resource cannot be viewed, and NGX builds its own views with nothing to tell it which
// format to use. Depth is very often declared typeless, so the typed member of the same family is
// substituted; CopyResource accepts that as a destination for the typeless original.
DXGI_FORMAT TypedGuideFormat(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R32_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS:
        return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R24G8_TYPELESS:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R32G32_TYPELESS:
        return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:
        return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return f;
    }
}

bool IsTypeless(DXGI_FORMAT f) { return TypedGuideFormat(f) != f; }

// Facts about a view the existing scene-guide consumer can actually read. This
// classifies formats only; the Late slot and recorded descriptor keep ownership.
DlssNr::SceneGuides::Texture SceneGuideView(const D3D12_RESOURCE_DESC& d, bool present,
                                          bool motion)
{
    using namespace DlssNr::SceneGuides;
    Texture t;
    t.present = present;
    t.texture2D = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    t.shaderReadable = (d.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0;
    t.width = d.Width; t.height = d.Height;
    t.layers = d.DepthOrArraySize; t.samples = d.SampleDesc.Count; t.mipLevels = d.MipLevels;
    t.format = static_cast<uint32_t>(d.Format);
    if (motion)
    {
        switch (d.Format)
        {
        case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R32G32_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R8G8_SNORM: case DXGI_FORMAT_R16G16_SNORM:
        case DXGI_FORMAT_R8G8B8A8_SNORM: case DXGI_FORMAT_R16G16B16A16_SNORM:
            t.encoding = Samples::SignedMotion;
            break;
        default: break;
        }
    }
    else
    {
        switch (d.Format)
        {
        case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_D24_UNORM_S8_UINT:
            t.encoding = Samples::DeviceDepth;
            break;
        default: break;
        }
    }
    return t;
}

// Creates a typed twin of a guide buffer, matching everything but the format.
ID3D12Resource* CreateGuideClone(ID3D12Device* device, ID3D12Resource* source)
{
    D3D12_RESOURCE_DESC desc = source->GetDesc();
    desc.Format = TypedGuideFormat(desc.Format);
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;

    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;

    ID3D12Resource* res = nullptr;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                    nullptr, IID_PPV_ARGS(&res));
    return res;
}

// Hands back something the model can actually read: the guide itself when it is typed, or a typed copy
// of it when it is not. NGX requires its inputs in NON_PIXEL_SHADER_RESOURCE at evaluate time, which is
// a documented contract rather than a guess about any one game's frame graph, so that is the state
// transitioned away from and back to here.
// Freezing is a diagnostic, and it reuses this function because the clone it already keeps is
// exactly the thing a frozen guide is: a private copy the model reads instead of the live resource.
// Freezing is then not a new mechanism but the absence of one -- stop refreshing the copy.
//
// A frozen guide is valid data that is wrong for this frame, which is a far better probe than a
// constant would be. A constant is degenerate and a model may special-case it; stale depth is
// ordinary depth that simply disagrees with the picture, and anything reading it has to notice.
// Hands back something the model can actually read: the guide itself when it is typed, or a typed
// copy of it when it is not. NGX requires its inputs in NON_PIXEL_SHADER_RESOURCE at evaluate time,
// which is a documented contract rather than a guess about any one game's frame graph, so that is
// the state transitioned away from and back to here.
ID3D12Resource* ReadableGuide(ID3D12Device* device, ID3D12GraphicsCommandList* cmdList,
                              ID3D12Resource* source, ID3D12Resource** clone)
{
    if (source == nullptr || !IsTypeless(source->GetDesc().Format))
        return source;

    // A dynamic-resolution game reallocates its depth and motion vectors as the render size moves, so
    // the clone made for the old size no longer matches -- and CopyResource demands identical
    // dimensions. Copying a 1970x1108 source into a 984x554 clone is undefined and removes the device,
    // which is the DRS crash. Rebuild the clone whenever the source's shape has changed under it.
    if (*clone != nullptr)
    {
        const D3D12_RESOURCE_DESC have = (*clone)->GetDesc();
        const D3D12_RESOURCE_DESC want = source->GetDesc();

        if (have.Width != want.Width || have.Height != want.Height ||
            have.Format != TypedGuideFormat(want.Format))
        {
            // Retired, not released: the previous copy may still be in flight on the game's queue.
            ParkNrResource(*clone);
        }
    }

    if (*clone == nullptr)
    {
        *clone = CreateGuideClone(device, source);

        if (*clone == nullptr)
            return nullptr;

        LOG_DEBUG("DLSS-NR cloned a typeless guide as format {}",
                  (int) TypedGuideFormat(source->GetDesc().Format));
    }

    Barrier(cmdList, source, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmdList->CopyResource(*clone, source);
    Barrier(cmdList, source, D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Barrier(cmdList, *clone, D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return *clone;
}

// The upscaler's own names differ between super resolution and ray reconstruction, and only one set is
// present on any given block.
// Whether a surface can physically hold linear HDR.
//
// Only a float format can: linear light is open-ended and runs far past 1.0, which a normalised
// integer surface cannot represent. An 8-bit UNORM frame is finished, display-referred output, and
// so is a 10-bit one -- HDR10 is PQ-encoded, which is display-referred too.
//
// The game's IsHDR flag is a statement of intent that is not always true, and believing it over a
// format that cannot hold linear light means encoding an already-encoded frame a second time.
bool FormatCanHoldLinearHdr(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
        return true;
    default:
        return false;
    }
}

// The frame's colour encoding, from [DlssNr] ColourEncoding (DlssNr_ColourEncoding.h), for the evaluate and deferred-SR
// paths; Finished Picture decides from the screen instead. format is the colour authority's (the output's), the same
// buffer Auto has always judged. report is false where another path owns the menu line.
void ApplyColourEncoding(DlssNrFrameInfo& frame, uint32_t setting, bool gameSaysHdr, bool flagKnown, DXGI_FORMAT format, bool report)
{
    const auto choice = DlssNrColourEncoding::Resolve(setting, gameSaysHdr, FormatCanHoldLinearHdr(format), flagKnown);
    frame.ColourIsLinearHdr = choice.LinearHdr();
    frame.InputEncoding = DlssNrColourEncoding::ShaderConversion(choice.encoding);
    frame.ColourEncoding = (uint32_t) choice.encoding;
    frame.ColourEncodingForced = !choice.automatic;
    frame.ColourEncodingFlagKnown = choice.flagKnown;
    // Forced PQ is display light: the decode put its reference white at 1.0, and that is the white point, not the
    // game's exposure (which describes the scene) or Automatic's meter.
    if (choice.encoding == DlssNrColourEncoding::Encoding::Pq)
        frame.WhitePointOverride = 1.0f;
    if (report)
        DlssNr::ReportColourEncoding(choice, DiagFormatName(format), "");
}

ID3D12Resource* GetResource(NVSDK_NGX_Parameter* params, const char* a, const char* b)
{
    ID3D12Resource* res = nullptr;

    if (params->Get(a, &res) == NVSDK_NGX_Result_Success && res != nullptr)
        return res;

    res = nullptr;

    if (params->Get(b, &res) == NVSDK_NGX_Result_Success && res != nullptr)
        return res;

    // The same key again, as a plain pointer.
    //
    // NVSDK_NGX_Parameter has a typed setter per resource kind and an untyped one, and on a real NGX
    // parameter block those are separate slots: what goes in through Set(name, void*) does not come
    // back out of Get(name, ID3D12Resource**). A game running its own D3D12 upscaler sets these
    // typed, so the typed read above is enough and always was.
    //
    // Both of OptiScaler's bridges write them untyped. IFeature_Dx11wDx12 and IFeature_VkwDx12 turn
    // the game's D3D11 textures or Vulkan images into D3D12 resources and hand them over with
    // Set(name, (void*) resource) -- so the typed read came back null a few lines after the resource
    // had been written, and the pass quietly did nothing. That is the whole reason this never ran in
    // a DirectX 11 or Vulkan game.
    void* untyped = nullptr;

    if (params->Get(a, &untyped) == NVSDK_NGX_Result_Success && untyped != nullptr)
        return static_cast<ID3D12Resource*>(untyped);

    untyped = nullptr;

    if (params->Get(b, &untyped) == NVSDK_NGX_Result_Success && untyped != nullptr)
        return static_cast<ID3D12Resource*>(untyped);

    return nullptr;
}

// A change has to hold still before it is acted on: a slider being dragged reports a new value every
// frame, and each one would otherwise mean a new model.
constexpr unsigned long long kSettleFrames = 30;

// The network pools its input 2x2 and runs its 8x8 attention windows on the result, so its grid is 16
// input pixels per window. A size that is not a multiple of 16 leaves a ragged last window that is
// zero-padded (the model copes, it is just wasted work at the border), and, more usefully here, every
// distinct size is a different feature: Auto's continuous render:output ratio moved the size by a pixel
// or two under dynamic resolution and each move rebuilt the model. Rounding to 16 lets the size hold.
//
// Only a size we are already resampling to is rounded. A native-size pass (WorkingScale 1.0, or a scale
// that rounds back to native) is left alone: rounding 1080 to 1088 would turn a 1:1 pass into a
// resample of the frame, which is worse than a ragged border window.
//
// The rule lives in DlssNr_Spatial.h, which Compress screen edges sizes its packed picture by too.
unsigned int AlignWorkSize(unsigned int size, unsigned int native)
{
    return DlssNr::Spatial::AlignedExtent(size, native);
}

// The extras the official integration sets: global tone (read at create) and the interface inputs.
// Written before every create and evaluate, nulls included, so nothing stale ever sits in the block.
void SetExtras(const Config& cfg, ID3D12Resource* ui, ID3D12Resource* backbuffer, unsigned int uiWidth,
               unsigned int uiHeight, unsigned int bbWidth, unsigned int bbHeight)
{
    if (g_nr.setExtras == nullptr || g_nr.capabilityParams == nullptr)
        return;

    // Global tone is written at the model's own default: the control that exposed it changed nothing
    // that could be seen, and the block persists, so a value still has to be put there.
    g_nr.setExtras(g_nr.capabilityParams, 1.0f, ui, ui, backbuffer,
                   uiWidth, uiHeight, bbWidth, bbHeight);
}


// The existing authenticated Present-NR ticket supplies this source. An absent
// ticket stays UNKNOWN; never substitute the global frame or newest SR snapshot.


bool TuningMatchesFeature(const Config& cfg, unsigned int requestedPasses)
{
    for (unsigned int pass = 0; pass < requestedPasses; ++pass)
    {
        // A profile cannot be stale until its feature exists. This lets a user prepare pass 2 or 3
        // while running fewer layers without needlessly rebuilding pass 1.
        if (pass > 0 && g_nr.passFeature[pass] == nullptr)
            continue;

        if ((!DlssNr::ModelScalars::Live(DlssNr::ModelScalars::Consumer::Dx12) &&
             g_nr.builtPassTuning[pass] != PassTuning(cfg, pass)) ||
            g_nr.builtPreset[pass] != PassPreset(cfg, pass) ||
            g_nr.builtStyle[pass] != PassStyle(cfg, pass))
            return false;
    }

    return true;
}

void RecordBuiltPrimaryTuning(const Config& cfg)
{
    g_nr.builtPassTuning[0] = PassTuning(cfg, 0);
    g_nr.builtPreset[0] = PassPreset(cfg, 0);
    g_nr.builtIntensity = cfg.DlssNrIntensity.value_or_default();
    g_nr.builtStyle[0] = PassStyle(cfg, 0);
    g_nr.builtLocalStructure = cfg.DlssNrLocalStructure.value_or_default();
    g_nr.builtLocalTone = cfg.DlssNrLocalTone.value_or_default();
}

// Guards the module's state. Every caller is now on the game's render thread, so this is no longer
// holding two threads apart -- but the D3D11-on-D3D12 bridge enters from its own call site, and the
// cost is a CPU-side lock on a path that already records command lists.
std::recursive_mutex g_nrMutex;

// Runs the pass inside the same state envelope every other OptiScaler compute pass runs in.
//
// The upscaler's own evaluate is wrapped like this by TryEvaluateOptiFeature: root-signature tracking
// off so the hooks do not record the pass's binds as the game's, heap capture skipped, and RestoreRoot
// afterwards to put the game's compute state back. Neural Rendering ran outside that envelope -- after
// the upscaler had already restored and re-armed -- so it left its own root signature and descriptor
// heaps bound and captured. On an ordinary engine the game rebinds and never notices. On a bindless
// engine (007 First Light, Monster Hunter Wilds, and the rest of the RestoreComputeSig* quirks) the
// game resumes off the pass's bindings and the device is removed.
//
// As RAII so every early return from the pass is covered. RestoreRoot is gated internally on the
// RestoreComputeSignature / RestoreGraphicSignature config, so this is a no-op on games that do not
// ask for it and only acts where it is needed.
struct ScopedNrStateEnvelope
{
    ID3D12GraphicsCommandList* cmd;
    ScopedSkipHeapCapture skipHeap;

    explicit ScopedNrStateEnvelope(ID3D12GraphicsCommandList* c) : cmd(c)
    {
        D3D12Hooks::SetRootSignatureTracking(false);
    }

    ~ScopedNrStateEnvelope()
    {
        D3D12Hooks::RestoreRoot(cmd);
        D3D12Hooks::SetRootSignatureTracking(true);
    }
};

// Every way out of the pass before it does anything is silent on purpose -- an evaluate that carries
// no depth is normal and would otherwise print every frame forever. That silence is fine until the
// pass does nothing at all and the log has no opinion about why.
//
// So each distinct reason is reported once. Once, not once per frame.
void ReportSkipOnce(const char* reason)
{
    static std::set<std::string> seen;

    if (seen.insert(reason).second)
        LOG_INFO("DLSS-NR did not run: {}", reason);
}

thread_local bool zzzFinishedHistoryPreview = false;
#include "DlssNr_DetailReuse.inl"
#include "DlssNr_DetailHistory.inl"
namespace DetailReuse { void LogNativeRecordingEvidence(); }

constexpr unsigned ZzzFinishedHistoryInspectMode = 102u;

void CaptureHistoryColour(const DetailReuse::Frame& frame, ID3D12Resource* colour, unsigned view,
                          unsigned width, unsigned height)
{
    if(zzzFinishedHistoryPreview)return;
    if(GuideCapture::HistoryDebugView()!=view)return;
    if(!frame.info||!frame.info->CanRecordPreview()){
        GuideCapture::PreviewUnavailable("Selected NR stage requires its caller-owned preview recording");return;
    }
    GuideCapture::SampleToken token;
    if(!GuideCapture::TryBeginSample(GuideCapture::Stream::History,token))return;
    struct Cancel {GuideCapture::SampleToken& token;~Cancel(){GuideCapture::CancelSample(token);}} cancel{token};
    if(token.historyView!=view||!colour)return;
    GuideCapture::Inputs input;
    input.independentRecording=true;input.historyDiagnostic=true;input.historyView=view;
    input.colour=colour;input.colourRect={0,0,width,height};
    auto stamp=DlssNrGuideObservation::Source(*frame.info);
    stamp.owner=frame.owner;stamp.configuration=frame.revision;
    stamp.feature=reinterpret_cast<uintptr_t>(g_nr.feature);
    stamp.accepted=true;stamp.stage=GuideDiagnostics::Stage::Recorded;
    stamp.reason=view==4?"complete current model answer before temporal filtering":"actual final temporal answer";
    if(GuideCapture::TryRecord(token,static_cast<ID3D12GraphicsCommandList*>(DetailHistory::RealList(frame.cmdList)),input,stamp))
        DlssNrWatchedLists::Add(frame.cmdList);
}

template <typename Dispatch>
void CaptureHistoryImage(const DetailReuse::Frame& f, const DetailHistory::Recording& recording,
                         unsigned view, unsigned width, unsigned height, bool historyAvailable, Dispatch dispatch)
{
    auto*& scratch=g_nr.historyDebug;
    auto*& queue=g_nr.historyDebugQueue;
    auto*& device=g_nr.historyDebugDevice;
    if(!view)
    {
        if(scratch)ParkNrResource(scratch);
        queue=nullptr;device=nullptr;
        return;
    }
    GuideCapture::SampleToken token;
    if(!GuideCapture::TryBeginSample(GuideCapture::Stream::History,token))return;
    struct Cancel {GuideCapture::SampleToken& token;~Cancel(){GuideCapture::CancelSample(token);}} cancel{token};
    if(token.historyView!=view)return;
    if(!f.info||!f.info->CanRecordPreview())
    {GuideCapture::PreviewUnavailable("History inspector requires an independently owned recording");return;}
    const auto desc=DetailHistory::ScratchDesc(DXGI_FORMAT_R16G16B16A16_FLOAT,width,height);
    if(DetailHistory::AllocationBytes(f.device,desc)>64ull*1024*1024)
    {GuideCapture::PreviewUnavailable("History inspector exceeds its 64 MiB scratch budget");return;}
    if(scratch&&(device!=f.device||queue!=f.temporalQueue||
        scratch->GetDesc().Width!=width||scratch->GetDesc().Height!=height))ParkNrResource(scratch);
    if(!scratch)scratch=CreateScratch(f.device,desc.Format,width,height);
    if(!scratch||!DlssNrGpuLifetime::Retain(recording.resourceUse,{scratch}))
    {GuideCapture::PreviewUnavailable("History inspector allocation/recording owner unavailable");return;}
    device=f.device;queue=f.temporalQueue;
    if(!dispatch(scratch))
    {GuideCapture::PreviewUnavailable("History inspector shader dispatch unavailable");return;}
    Barrier(f.cmdList,scratch,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    GuideCapture::Inputs input;input.independentRecording=true;input.historyDiagnostic=true;input.historyView=view;
    input.colour=scratch;input.colourRect={0,0,width,height};
    auto stamp=DlssNrGuideObservation::Source(*f.info);
    stamp.configuration=f.revision;stamp.owner=f.owner;stamp.feature=reinterpret_cast<uintptr_t>(g_nr.feature);
    stamp.historySource=historyAvailable?DetailHistory::publishedKey.sample.ordinal:0;
    stamp.historyAvailable=historyAvailable;
    stamp.accepted=true;stamp.fusionRecorded=true;stamp.stage=GuideDiagnostics::Stage::Recorded;
    stamp.reason="same-source independent history inspector; completion pending";
    if(GuideCapture::TryRecord(token,static_cast<ID3D12GraphicsCommandList*>(DetailHistory::RealList(f.cmdList)),input,stamp))
        DlssNrWatchedLists::Add(f.cmdList);
    Barrier(f.cmdList,scratch,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}
void CaptureHistoryDebug(const DetailReuse::Frame& f, const DlssNrDetailReuseConstants& params,
                         const DetailHistory::Recording& recording, ID3D12Resource* fresh,
                         ID3D12Resource* oldResidual, ID3D12Resource* oldContext, DlssNrDetailStabilitySample oldStability, ID3D12Resource* oldLighting)
{
    if(zzzFinishedHistoryPreview)return;
    const auto view=GuideCapture::HistoryDebugView();
    if(view==4||view==5||((view==1||view==6)&&params.Reconstruction==3u&&params.FeedbackHistoryValid))return;
    CaptureHistoryImage(f,recording,view,f.workWidth,f.workHeight,params.FeedbackHistoryValid!=0,
        [&](ID3D12Resource* scratch) {
            auto inspect=params;inspect.Mode=DlssNrDetailReuse_FeedbackInspect;inspect.DebugView=view;
            return f.pass->DispatchDetailReuse(f.cmdList,inspect,f.workWidth,f.workHeight,
                f.modelInput,fresh,oldResidual,oldContext,f.motion,scratch,nullptr,f.depth,nullptr,oldStability,{},oldLighting,
                nullptr,f.legacyGenshinScene);
        });
}
void CaptureSceneHistoryDebug(const DetailReuse::Frame& f, const DlssNrConstants& params,
                              const DetailHistory::Recording& recording, ID3D12Resource* context,
                              ID3D12Resource* light, ID3D12Resource* previous, ID3D12Resource* motionChange)
{
    if (!f.legacyGenshinScene && f.info && f.info->CanRecordPreview() &&
        f.info->GateSource() &&
        GuideCapture::SceneGatePairDue(f.device))
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> atlas;
        atlas.Attach(CreateScratch(f.device,DXGI_FORMAT_R32G32B32A32_FLOAT,160,96));
        auto probe=params; probe.Mode=DlssNrMode_LightVisibilityInspect; probe.LookMode=previous?7:8;
        if (atlas && DlssNrGpuLifetime::Retain(recording.resourceUse,{atlas.Get()}) &&
            f.pass->DispatchPass(f.cmdList,probe,context,light,nullptr,f.depth,f.modelInput,
                                         atlas.Get(),nullptr,previous,f.motion,motionChange,(params.LayerLookFlags & 512u) ? DetailHistory::cameraFit : nullptr))
        {
            GuideCapture::Inputs input;input.colour=atlas.Get();input.independentRecording=true;
            input.colourState=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            auto stamp=DlssNrGuideObservation::Source(*f.info);
            if (!stamp.rawSource)
            {
                stamp.rawSource=f.info->GateSource();
                stamp.colourChoice="owned ZZZ NGX wrapper Evaluate attempt";
            }
            stamp.configuration=f.revision;stamp.owner=f.owner;stamp.feature=reinterpret_cast<uintptr_t>(g_nr.feature);
            stamp.historySource=previous?DetailHistory::publishedKey.sample.ordinal:0;stamp.historyAvailable=previous!=nullptr;
            stamp.fusionRecorded=true;stamp.colour=DlssNrGuideObservation::Resource(f.sceneOutput,{0,0,params.Width,params.Height});
            input.sceneGateFlipY=GuideCapture::GetPreviewDemand().flipY;
            auto* list=static_cast<ID3D12GraphicsCommandList*>(DetailHistory::RealList(f.cmdList));
            if(GuideCapture::RecordOffline(GuideCapture::Stream::SceneGates,list,input,stamp))DlssNrWatchedLists::Add(list);
        }
    }
    if(!previous)return;
    const unsigned view=GuideCapture::HistoryDebugView();
    if(view!=1&&view!=6)return;
    CaptureHistoryImage(f,recording,view,params.Width,params.Height,true,[&](ID3D12Resource* scratch) {
        auto inspect=params;inspect.Mode=DlssNrMode_LightVisibilityInspect;inspect.LookMode=view;
        return f.pass->DispatchPass(f.cmdList,inspect,context,light,nullptr,f.depth,f.modelInput,
                                   scratch,nullptr,previous,f.motion,motionChange,
                                   (params.LayerLookFlags & 512u) ? DetailHistory::cameraFit : nullptr,f.legacyGenshinScene);
    });
}
#include "DlssNr_SceneCut.inl"
#include "DlssNr_Spatial.inl"

} // namespace

// ---------------------------------------------------------------------------------------------
// The pass itself. Everything above is what it is made of; everything below is the shape the rest
// of OptiScaler sees.
// ---------------------------------------------------------------------------------------------

DlssNr_Dx12::DlssNr_Dx12(std::string InName, ID3D12Device* InDevice)
    : Shader_Dx12(InName, InDevice)
{
    if (InDevice == nullptr)
    {
        LOG_ERROR("InDevice is nullptr!");
        return;
    }

    LOG_DEBUG("{0} start!", _name);

    // Six inputs (the sixth is read by the detail reuse pass only), three outputs, one constant buffer, and a clamped
    // linear sampler.
    //
    // The sampler exists because the model may be run below full resolution, in which case its answer
    // has to be read back at a different size from the frame it is being transferred onto.
    D3D12_STATIC_SAMPLER_DESC sampler {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    if (!SetupRootSignature(InDevice, kSrvCount, kUavCount, 1, 0, 0, 1, &sampler))
    {
        LOG_ERROR("[{0}] Failed to setup root signature", _name);
        return;
    }

    for (auto& buffer : _constantBuffers)
    {
        const auto result = buffer.Init(InDevice);
        if (FAILED(result))
        {
            if (result == DXGI_ERROR_DEVICE_REMOVED) Util::GetDeviceRemovedReason(InDevice);
            LOG_ERROR("[{0}] NR constant ring initialization failed: {1:x}", _name, (unsigned int) result);
            return;
        }
    }

    // Precompiled, with no source fallback. The shader used to be compiled at runtime from a string,
    // which would have meant no shader at all for anyone leaving UsePrecompiledShaders at its
    // default.
    if (!CreateComputePipeline(InDevice, &_pipelineState, DlssNr_cso, sizeof(DlssNr_cso), nullptr))
    {
        LOG_ERROR("[{0}] Failed to create the compute pipeline", _name);
        return;
    }

    if (!InitHeaps(InDevice, _frameHeaps, DLSSNR_NUM_OF_HEAPS))
        return;

    // Match the original helper's sizeof rule and the exact upload allocation;
    // do not silently round a view beyond that allocation.
    static_assert(sizeof(DlssNrConstants) % D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT == 0,
                  "NR fixed CBV requires an aligned constant-buffer allocation");
    for (uint32_t i = 0; i < DLSSNR_NUM_OF_HEAPS; ++i)
    {
        D3D12_CONSTANT_BUFFER_VIEW_DESC cbvDesc {};
        cbvDesc.BufferLocation = _constantBuffers[i].Get()->GetGPUVirtualAddress();
        cbvDesc.SizeInBytes = sizeof(DlssNrConstants);
        InDevice->CreateConstantBufferView(&cbvDesc, _frameHeaps[i].GetCbvCPU(0));
    }
    _init = true;
}

bool DlssNr_Dx12::PrepareSceneComposeInPlace(const D3D12_RESOURCE_DESC& output, bool legacyGenshinScene)
{
    auto& pipeline = _sceneComposeInPlacePipelineState[legacyGenshinScene];
    auto& failed = _sceneComposeInPlacePipelineFailed[legacyGenshinScene];
    if (!_init || failed ||
        !(output.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) return false;

    // Colour SRV and UAV creation use this same typed view. Limit the direct
    // path to the floating-point scene formats covered by pixel tests.
    const auto view = TranslateTypelessFormats(output.Format);
    if (view != DXGI_FORMAT_R16G16B16A16_FLOAT && view != DXGI_FORMAT_R32G32B32A32_FLOAT) return false;
    if (view != _sceneComposeViewFormat)
    {
        _sceneComposeViewFormat = view;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support { view, {}, {} };
        constexpr auto readWrite = D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
        _sceneComposeTypedLoad = SUCCEEDED(_device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,
                                                                         &support, sizeof(support))) &&
                                 (support.Support2 & readWrite) == readWrite;
    }
    if (!_sceneComposeTypedLoad) return false;
    if (!pipeline)
        failed = !CreateComputePipeline(_device, &pipeline,
            legacyGenshinScene ? b0_dlssnr_scene_history_in_place_cso : dlssnr_scene_history_in_place_cso,
            legacyGenshinScene ? sizeof(b0_dlssnr_scene_history_in_place_cso) : sizeof(dlssnr_scene_history_in_place_cso), nullptr);
    return !failed;
}

bool DlssNr_Dx12::DispatchPass(ID3D12GraphicsCommandList* InCmdList, const DlssNrConstants& InConstants,
                                  ID3D12Resource* InSource, ID3D12Resource* InModel,
                                  ID3D12Resource* InOriginal, ID3D12Resource* InMotion,
                                  ID3D12Resource* InPrevEdit, ID3D12Resource* OutTarget,
                                  ID3D12Resource* OutKeep, ID3D12Resource* previousVisibility, ID3D12Resource* sceneMotion,
                                  ID3D12Resource* sceneMotionChange, ID3D12Resource* cameraFit, bool legacyGenshinScene)
{
    if (!_init || InCmdList == nullptr || _device == nullptr || InSource == nullptr || OutTarget == nullptr)
        return false;
    if (InConstants.Mode == DlssNrMode_LayerLook && (InConstants.LayerLookFlags & DlssNrLayerLook_ProtectUi) &&
        (!kLayerLookUiMaskShaderReady || InPrevEdit == nullptr))
        return false;

    const bool sceneHistory = InConstants.Mode == DlssNrMode_HistoryScene ||
                              InConstants.Mode == DlssNrMode_HistoryCompose || InConstants.Mode == DlssNrMode_LightCompose ||
                              InConstants.Mode == DlssNrMode_LightVisibilitySeed || InConstants.Mode == DlssNrMode_LightVisibilityInspect;
    const bool inPlace = InConstants.Mode == DlssNrMode_HistoryComposeInPlace || InConstants.Mode == DlssNrMode_LightComposeInPlace;
    if (legacyGenshinScene && !sceneHistory && !inPlace) return false;
    auto& scenePipeline = _sceneHistoryPipelineState[legacyGenshinScene];
    auto& sceneFailed = _sceneHistoryPipelineFailed[legacyGenshinScene];
    if (sceneHistory && !scenePipeline)
    {
        if (sceneFailed) return false;
        sceneFailed = !CreateComputePipeline(_device, &scenePipeline,
            legacyGenshinScene ? b0_dlssnr_scene_history_cso : dlssnr_scene_history_cso,
            legacyGenshinScene ? sizeof(b0_dlssnr_scene_history_cso) : sizeof(dlssnr_scene_history_cso), nullptr);
        if (sceneFailed) return false;
    }
    const bool layerTransfer = InConstants.Mode == DlssNrMode_LayerInput || InConstants.Mode == DlssNrMode_LayerReturn;
    if (layerTransfer && !_layerTransferPipeline && !_layerTransferFailed)
        _layerTransferFailed = !CreateComputePipeline(_device, &_layerTransferPipeline, dlssnr_layer_resolution_cso,
                                                      sizeof(dlssnr_layer_resolution_cso), nullptr);
    auto* const pipeline = layerTransfer ? _layerTransferPipeline : inPlace ? _sceneComposeInPlacePipelineState[legacyGenshinScene] :
                           sceneHistory ? scenePipeline : _pipelineState;
    if (!pipeline) return false;

    const int acquiredSlot = DlssNrGpuLifetime::AcquireSlot(_heapUses, _heapIndex, NrRecording(_device, InCmdList));
    if (acquiredSlot < 0) return false;
    const uint32_t slot = static_cast<uint32_t>(acquiredSlot);

    FrameDescriptorHeap& currentHeap = _frameHeaps[slot];

    // Every slot in the table gets a view, whether the mode reads it or not. An unbound descriptor is
    // not an empty read; it is a read from nothing, and the source stands in wherever a mode has
    // nothing of its own to put there.
    ID3D12Resource* const srvs[kSrvCount] = {
        InSource,
        InModel != nullptr ? InModel : InSource,
        InOriginal != nullptr ? InOriginal : InSource,
        InMotion != nullptr ? InMotion : InSource,
        InPrevEdit != nullptr ? InPrevEdit : InSource,
        previousVisibility ? previousVisibility : InSource,
        sceneMotion ? sceneMotion : InSource,
        sceneMotionChange ? sceneMotionChange : InSource,
        cameraFit ? cameraFit : InSource,
    };

    for (uint32_t i = 0; i < kSrvCount; ++i)
        CreateShaderResourceView(_device, srvs[i] ? srvs[i] : srvs[0], currentHeap.GetSrvCPU(i));

    ID3D12Resource* const uavs[kUavCount] = {
        OutTarget,
        OutKeep != nullptr ? OutKeep : OutTarget,
        OutTarget,
    };

    for (uint32_t i = 0; i < kUavCount; ++i)
        CreateUnorderedAccessView(_device, uavs[i] ? uavs[i] : uavs[0], currentHeap.GetUavCPU(i), 0);

    _constantBuffers[slot].Write(InConstants);

    if (!DlssNrGpuLifetime::Retain(_heapUses[slot], { currentHeap.GetHeapCSU(), _constantBuffers[slot].Get(),
            _rootSignature, pipeline, InSource, InModel, InOriginal, InMotion, InPrevEdit, OutTarget, OutKeep,
            previousVisibility, sceneMotion, sceneMotionChange, cameraFit })) return false;

    ID3D12DescriptorHeap* heaps[] = { currentHeap.GetHeapCSU() };
    InCmdList->SetDescriptorHeaps(_countof(heaps), heaps);
    InCmdList->SetComputeRootSignature(_rootSignature);
    InCmdList->SetPipelineState(pipeline);
    InCmdList->SetComputeRootDescriptorTable(0, currentHeap.GetTableGPUStart());

    // Sized from the constants rather than from a resource, because the pass that shrinks the proxy
    // writes fewer pixels than its source has. Automatic exposure's meter is the one exception: its
    // shader spends a whole 8x8 thread group on each tile, so it dispatches one group per tile.
    const bool parallelExposureMeter =
        InConstants.Mode == DlssNrMode_Meter && InConstants.MeterCopiesExposure == 0;
    const UINT dispatchWidth =
        parallelExposureMeter ? InConstants.Width : (InConstants.Width + _numThreadsX - 1) / _numThreadsX;
    const UINT dispatchHeight =
        parallelExposureMeter ? InConstants.Height : (InConstants.Height + _numThreadsY - 1) / _numThreadsY;
    const bool gateAtlas=InConstants.Mode==DlssNrMode_LightVisibilityInspect && (InConstants.LookMode==7u || InConstants.LookMode==8u);
    InCmdList->Dispatch(gateAtlas?2u:dispatchWidth, gateAtlas?12u:dispatchHeight, 1);

    if (InConstants.Mode == DlssNrMode_Resolve)
    {
        // Record only after this slot's updated constants and descriptors have
        // been bound and the dispatch recorded. This is not GPU completion.
        static thread_local bool haveLookRevision = false;
        static thread_local uint64_t lastLookRevision = 0;
        const uint64_t revision = DlssNrLook::Revision(InConstants);
        if (!haveLookRevision || lastLookRevision != revision)
        {
            LOG_INFO("NR look resolve: backend=D3D12 pid={} frame={} revision={:016X} "
                     "slot={} cbGpu={:X} commands={:X} original={:X} output={:X} "
                     "mode={} strength={} brighten={} darken={} colour={} hue={} "
                     "shadows={} midtones={} highlights={} maxBrighten={} maxDarken={} "
                     "maxColour={} tone={} detail={} radius={} halo={} haloBrightSide={} "
                     "transfer={} colourStrength={} skinProtection={} skinDetail={} skinColour={} "
                     "environmentDetail={} environmentColour={} replaceDetail={} "
                     "applyModel={} debugView={} showSkinMask={} compareMode={} "
                     "constantsUploaded=true commandRecorded=true displayed=UNKNOWN",
                     GetCurrentProcessId(), g_frames, revision, slot,
                     _constantBuffers[slot].Get()->GetGPUVirtualAddress(), (uintptr_t) InCmdList,
                     (uintptr_t) InOriginal, (uintptr_t) OutTarget,
                     InConstants.LookMode, InConstants.LookStrength, InConstants.LookBrighten,
                     InConstants.LookDarken, InConstants.LookColour, InConstants.LookHue,
                     InConstants.LookShadows, InConstants.LookMidtones, InConstants.LookHighlights,
                     InConstants.LookMaxBrighten, InConstants.LookMaxDarken, InConstants.LookMaxColour,
                     InConstants.LookTone, InConstants.LookDetail, InConstants.LookDetailRadius,
                     InConstants.LookHalo, InConstants.LookHaloBrightSide,
                     InConstants.TransferStrength, InConstants.ColourStrength, InConstants.SkinProtection,
                     InConstants.SkinDetail, InConstants.SkinColour, InConstants.EnvironmentDetail,
                     InConstants.EnvironmentColour, InConstants.ReplaceDetailStrength,
                     InConstants.ApplyModel, InConstants.DebugView, InConstants.ShowSkinMask,
                     InConstants.CompareMode);
            lastLookRevision = revision;
            haveLookRevision = true;
        }
    }

    return true;
}

DlssNr_Dx12::~DlssNr_Dx12()
{
    for (auto* pipeline : _sceneComposeInPlacePipelineState) if (pipeline) pipeline->Release();
    for (auto* pipeline : _sceneHistoryPipelineState) if (pipeline) pipeline->Release();
    if (_finishedColorPipelineState)
        _finishedColorPipelineState->Release();
    if (_detailStatsPipelineState)
        _detailStatsPipelineState->Release();
    if (_exposureAdaptPipelineState)
        _exposureAdaptPipelineState->Release();
    if (_detailReusePipelineState)
        _detailReusePipelineState->Release();
    for (auto* pipeline : _reconstructionPipelineState) if (pipeline) pipeline->Release();
    if (_cameraFitPipelineState) _cameraFitPipelineState->Release();
    if (_layerTransferPipeline) _layerTransferPipeline->Release();
    if (_spatialPipelineState)
        _spatialPipelineState->Release();
    if (_spatialGuidesPipelineState)
        _spatialGuidesPipelineState->Release();
    if (_lutPipelineState)
        _lutPipelineState->Release();
    if (_lutRootSignature)
        _lutRootSignature->Release();
    if (_lutTexture)
        _lutTexture->Release();
    for (auto& buffer : _lutConstantBuffers)
    {
        if (buffer != nullptr)
        {
            buffer->Release();
            buffer = nullptr;
        }
    }
}

bool DlssNr_Dx12::LutPipelineReady()
{
    if (_lutPipelineState != nullptr || _lutPipelineFailed || !_init)
        return _lutPipelineState != nullptr;

    // Its own root signature: t0 input, t1 the LUT as a 3D texture, u0 output, b0 constants, plus a static
    // linear-clamp sampler at s0 (the same filter/address choice as this class's own sampler, just not that
    // root signature: this is the first pass here to sample a 3D texture, and folding it into the shared
    // table would mean touching every other Dispatch* call site's stand-in array for a slot only this
    // shader reads).
    D3D12_STATIC_SAMPLER_DESC sampler {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 0;
    sampler.RegisterSpace = 0;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    CD3DX12_DESCRIPTOR_RANGE1 ranges[3] = {
        CD3DX12_DESCRIPTOR_RANGE1(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0), // t0, t1
        CD3DX12_DESCRIPTOR_RANGE1(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0), // u0
        CD3DX12_DESCRIPTOR_RANGE1(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0), // b0
    };

    CD3DX12_ROOT_PARAMETER1 rootParameter {};
    rootParameter.InitAsDescriptorTable(_countof(ranges), ranges);

    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC rootSigDesc {};
    rootSigDesc.Init_1_1(1, &rootParameter, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE);

    Microsoft::WRL::ComPtr<ID3DBlob> signatureBlob;
    Microsoft::WRL::ComPtr<ID3DBlob> errorBlob;
    HRESULT hr = D3D12SerializeVersionedRootSignature(&rootSigDesc, &signatureBlob, &errorBlob);
    if (SUCCEEDED(hr))
        hr = _device->CreateRootSignature(0, signatureBlob->GetBufferPointer(), signatureBlob->GetBufferSize(),
                                          IID_PPV_ARGS(&_lutRootSignature));

    if (FAILED(hr) || _lutRootSignature == nullptr)
    {
        _lutPipelineFailed = true;
        LOG_WARN("DLSS-NR: the LUT pass's root signature could not be built; LutFile is ignored");
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc {};
    psoDesc.pRootSignature = _lutRootSignature;
    psoDesc.CS = CD3DX12_SHADER_BYTECODE(dlssnr_lut_cso, sizeof(dlssnr_lut_cso));
    hr = _device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&_lutPipelineState));

    if (FAILED(hr) || _lutPipelineState == nullptr)
    {
        _lutPipelineFailed = true;
        LOG_WARN("DLSS-NR: the LUT pass could not be built; LutFile is ignored");
        return false;
    }

    for (uint32_t i = 0; i < kLutHeapCount; ++i)
    {
        if (!_lutHeaps[i].Initialize(_device, 2, 1, 1)) // 2 SRV (t0, t1), 1 UAV (u0), 1 CBV (b0)
        {
            _lutPipelineFailed = true;
            LOG_WARN("DLSS-NR: the LUT pass's descriptor heaps could not be built; LutFile is ignored");
            return false;
        }

        const D3D12_RESOURCE_DESC cbDesc = CD3DX12_RESOURCE_DESC::Buffer(sizeof(DlssNrLutConstants));
        const auto cbHeapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        if (FAILED(_device->CreateCommittedResource(&cbHeapProps, D3D12_HEAP_FLAG_NONE, &cbDesc,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                    IID_PPV_ARGS(&_lutConstantBuffers[i]))))
        {
            _lutPipelineFailed = true;
            LOG_WARN("DLSS-NR: the LUT pass's constant buffers could not be built; LutFile is ignored");
            return false;
        }
    }

    return true;
}

void DlssNr_Dx12::ReleaseLutTexture()
{
    if (_lutTexture != nullptr)
        ParkNrResource(_lutTexture);
    _lutTextureSize = 0;
    _lutTextureSourcePath.clear();
}

bool DlssNr_Dx12::EnsureLutTexture(ID3D12GraphicsCommandList* InCmdList)
{
    if (!_lutState.Loaded() || InCmdList == nullptr || _device == nullptr)
        return false;

    const int size = _lutState.lut.size;

    // Keyed on the loaded path, not the lattice size: two different .cube files sharing a size (17/33/65
    // are near-universal) must not read as "nothing changed" just because neither resized the texture --
    // that was the bug (Review Pass, 2026-10-04): switching between two same-size LUTs silently kept
    // sampling whichever uploaded first.
    if (_lutTexture != nullptr && _lutTextureSize == size && _lutTextureSourcePath == _lutState.loadedPath)
        return true; // already uploaded, and it is still this exact file

    if (_lutTexture != nullptr)
        ParkNrResource(_lutTexture);
    _lutTextureSize = 0;
    _lutTextureSourcePath.clear();

    D3D12_HEAP_PROPERTIES heapProps {};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC texDesc {};
    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    texDesc.Width = (UINT64) size;
    texDesc.Height = (UINT) size;
    texDesc.DepthOrArraySize = (UINT16) size;
    texDesc.MipLevels = 1;
    texDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    texDesc.SampleDesc.Count = 1;
    texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    HRESULT hr = _device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&_lutTexture));
    if (FAILED(hr) || _lutTexture == nullptr)
    {
        LOG_ERROR("DLSS-NR: the LUT texture could not be allocated ({0}x{0}x{0})", size);
        return false;
    }

    // Pack the parsed lattice (red-fastest, matching .cube's own order, which is already x-fastest-then-y-
    // then-z -- exactly a 3D texture's own row-major layout) into half4, honouring the destination's row
    // pitch -- GetCopyableFootprints is the only correct source for it, rather than assuming size*8 bytes is
    // already 256-byte aligned.
    UINT64 totalBytes = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint {};
    _device->GetCopyableFootprints(&texDesc, 0, 1, 0, &footprint, nullptr, nullptr, &totalBytes);

    D3D12_HEAP_PROPERTIES uploadHeapProps {};
    uploadHeapProps.Type = D3D12_HEAP_TYPE_UPLOAD;
    const D3D12_RESOURCE_DESC uploadDesc = CD3DX12_RESOURCE_DESC::Buffer(totalBytes);

    ID3D12Resource* uploadBuffer = nullptr;
    hr = _device->CreateCommittedResource(&uploadHeapProps, D3D12_HEAP_FLAG_NONE, &uploadDesc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploadBuffer));
    if (FAILED(hr) || uploadBuffer == nullptr)
    {
        LOG_ERROR("DLSS-NR: the LUT texture's upload buffer could not be allocated");
        ParkNrResource(_lutTexture);
        return false;
    }

    uint8_t* mapped = nullptr;
    const CD3DX12_RANGE readRange(0, 0);
    if (FAILED(uploadBuffer->Map(0, &readRange, reinterpret_cast<void**>(&mapped))))
    {
        LOG_ERROR("DLSS-NR: the LUT texture's upload buffer could not be mapped");
        uploadBuffer->Release();
        ParkNrResource(_lutTexture);
        return false;
    }

    DlssNrLutPack::PackHalf4(_lutState.lut.rgb.data(), size, mapped, (size_t) footprint.Footprint.RowPitch,
                             (size_t) footprint.Footprint.RowPitch * (size_t) size);

    uploadBuffer->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION dst {};
    dst.pResource = _lutTexture;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION src {};
    src.pResource = uploadBuffer;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = footprint;

    InCmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Barrier(InCmdList, _lutTexture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // The copy above is only recorded, not yet executed -- the upload buffer must outlive it, which
    // ParkNrResource's deferred release (rather than an immediate one here) already guarantees for every
    // other scratch resource in this file.
    ParkNrResource(uploadBuffer);

    _lutTextureSize = size;
    _lutTextureSourcePath = _lutState.loadedPath;
    return true;
}

bool DlssNr_Dx12::DispatchLut(ID3D12GraphicsCommandList* InCmdList, ID3D12Resource* InSource, ID3D12Resource* OutTarget,
                              unsigned int Width, unsigned int Height, float Strength, uint32_t InputEncoding,
                              bool ColourIsLinearHdr, float Trim, const std::string& LutPath)
{
    DlssNr_LutEnsureParsed(&_lutState, LutPath);

    if (!_lutState.Loaded())
        return false;

    if (InCmdList == nullptr || _device == nullptr || InSource == nullptr || OutTarget == nullptr || Width == 0 ||
        Height == 0)
        return false;

    if (!LutPipelineReady())
        return false;

    if (!EnsureLutTexture(InCmdList))
        return false;

    const int acquiredSlot = DlssNrGpuLifetime::AcquireSlot(_lutHeapUses, _lutHeapIndex, NrRecording(_device, InCmdList));
    if (acquiredSlot < 0) return false;
    const uint32_t slot = static_cast<uint32_t>(acquiredSlot);

    FrameDescriptorHeap& heap = _lutHeaps[slot];

    CreateShaderResourceView(_device, InSource, heap.GetSrvCPU(0));
    CreateShaderResourceView(_device, _lutTexture, heap.GetSrvCPU(1));
    CreateUnorderedAccessView(_device, OutTarget, heap.GetUavCPU(0), 0);

    DlssNrLutConstants constants {};
    constants.Width = Width;
    constants.Height = Height;
    constants.Strength = Strength;
    constants.DomainMinR = _lutState.lut.domainMin[0];
    constants.DomainMinG = _lutState.lut.domainMin[1];
    constants.DomainMinB = _lutState.lut.domainMin[2];
    constants.DomainMaxR = _lutState.lut.domainMax[0];
    constants.DomainMaxG = _lutState.lut.domainMax[1];
    constants.DomainMaxB = _lutState.lut.domainMax[2];
    constants.LutSize = (uint32_t) _lutState.lut.size;
    constants.InputEncoding = InputEncoding;
    constants.ColourIsLinearHdr = ColourIsLinearHdr ? 1u : 0u;
    constants.Trim = Trim;

    if (!CreateConstantsBuffer(_device, _lutConstantBuffers[slot], constants, heap.GetCbvCPU(0)))
    {
        LOG_ERROR("[{0}] Failed to create the LUT pass's constants buffer", _name);
        return false;
    }

    if (!DlssNrGpuLifetime::Retain(_lutHeapUses[slot], { heap.GetHeapCSU(), _lutConstantBuffers[slot],
            _lutRootSignature, _lutPipelineState, InSource, _lutTexture, OutTarget })) return false;

    ID3D12DescriptorHeap* heaps[] = { heap.GetHeapCSU() };
    InCmdList->SetDescriptorHeaps(_countof(heaps), heaps);
    InCmdList->SetComputeRootSignature(_lutRootSignature);
    InCmdList->SetPipelineState(_lutPipelineState);
    InCmdList->SetComputeRootDescriptorTable(0, heap.GetTableGPUStart());
    InCmdList->Dispatch((Width + 7) / 8, (Height + 7) / 8, 1);

    return true;
}

bool DlssNr_Dx12::DispatchDetailStats(ID3D12GraphicsCommandList* InCmdList, const DlssNrConstants& InConstants,
                                      ID3D12Resource* InOutput, ID3D12Resource* InPrevOutput, ID3D12Resource* InInput,
                                      ID3D12Resource* InPrevInput, ID3D12Resource* InProxy, ID3D12Resource* OutGrid)
{
    if (!_detailStatsPipelineState && _init)
        CreateComputePipeline(_device, &_detailStatsPipelineState, dlssnr_detail_stats_cso,
                              sizeof(dlssnr_detail_stats_cso), nullptr);

    if (!_init || _detailStatsPipelineState == nullptr || InCmdList == nullptr || _device == nullptr ||
        InOutput == nullptr || InPrevOutput == nullptr || InInput == nullptr || InPrevInput == nullptr ||
        InProxy == nullptr || OutGrid == nullptr)
        return false;

    const int acquiredSlot = DlssNrGpuLifetime::AcquireSlot(_heapUses, _heapIndex, NrRecording(_device, InCmdList));
    if (acquiredSlot < 0) return false;
    const uint32_t slot = static_cast<uint32_t>(acquiredSlot);

    FrameDescriptorHeap& currentHeap = _frameHeaps[slot];

    ID3D12Resource* const srvs[kSrvCount] = { InOutput, InPrevOutput, InInput, InPrevInput, InProxy, InOutput };

    for (uint32_t i = 0; i < kSrvCount; ++i)
        CreateShaderResourceView(_device, srvs[i] ? srvs[i] : srvs[0], currentHeap.GetSrvCPU(i));

    ID3D12Resource* const uavs[kUavCount] = { OutGrid, OutGrid, OutGrid };

    for (uint32_t i = 0; i < kUavCount; ++i)
        CreateUnorderedAccessView(_device, uavs[i] ? uavs[i] : uavs[0], currentHeap.GetUavCPU(i), 0);

    _constantBuffers[slot].Write(InConstants);

    if (!DlssNrGpuLifetime::Retain(_heapUses[slot], { currentHeap.GetHeapCSU(), _constantBuffers[slot].Get(),
            _rootSignature, _detailStatsPipelineState, InOutput, InPrevOutput, InInput, InPrevInput, InProxy, OutGrid })) return false;

    ID3D12DescriptorHeap* heaps[] = { currentHeap.GetHeapCSU() };
    InCmdList->SetDescriptorHeaps(_countof(heaps), heaps);
    InCmdList->SetComputeRootSignature(_rootSignature);
    InCmdList->SetPipelineState(_detailStatsPipelineState);
    InCmdList->SetComputeRootDescriptorTable(0, currentHeap.GetTableGPUStart());

    // One 8x8 group per tile of the 64x64 grid, whatever the frame size.
    InCmdList->Dispatch(64, 64, 1);

    return true;
}

bool DlssNr_Dx12::ExposureAdaptReady()
{
    if (!_exposureAdaptPipelineState && !_exposureAdaptPipelineFailed && _init)
    {
        CreateComputePipeline(_device, &_exposureAdaptPipelineState, dlssnr_exposure_adapt_cso,
                              sizeof(dlssnr_exposure_adapt_cso), nullptr);

        if (_exposureAdaptPipelineState == nullptr)
        {
            _exposureAdaptPipelineFailed = true;
            LOG_WARN("DLSS-NR: the eye adaptation pass could not be built; Automatic follows every frame at once");
        }
    }

    return _init && _exposureAdaptPipelineState != nullptr;
}

bool DlssNr_Dx12::DispatchExposureAdapt(ID3D12GraphicsCommandList* InCmdList, const DlssNrConstants& InConstants,
                                        ID3D12Resource* InReading, ID3D12Resource* OutEased)
{
    if (!ExposureAdaptReady() || InCmdList == nullptr || _device == nullptr || InReading == nullptr ||
        OutEased == nullptr)
        return false;

    const int acquiredSlot = DlssNrGpuLifetime::AcquireSlot(_heapUses, _heapIndex, NrRecording(_device, InCmdList));
    if (acquiredSlot < 0) return false;
    const uint32_t slot = static_cast<uint32_t>(acquiredSlot);

    FrameDescriptorHeap& currentHeap = _frameHeaps[slot];

    // The shader reads t0 and writes u0; the rest of the table gets the same resources so nothing is left unbound.
    for (uint32_t i = 0; i < kSrvCount; ++i)
        CreateShaderResourceView(_device, InReading, currentHeap.GetSrvCPU(i));

    for (uint32_t i = 0; i < kUavCount; ++i)
        CreateUnorderedAccessView(_device, OutEased, currentHeap.GetUavCPU(i), 0);

    _constantBuffers[slot].Write(InConstants);

    if (!DlssNrGpuLifetime::Retain(_heapUses[slot], { currentHeap.GetHeapCSU(), _constantBuffers[slot].Get(),
            _rootSignature, _exposureAdaptPipelineState, InReading, OutEased })) return false;

    ID3D12DescriptorHeap* heaps[] = { currentHeap.GetHeapCSU() };
    InCmdList->SetDescriptorHeaps(_countof(heaps), heaps);
    InCmdList->SetComputeRootSignature(_rootSignature);
    InCmdList->SetPipelineState(_exposureAdaptPipelineState);
    InCmdList->SetComputeRootDescriptorTable(0, currentHeap.GetTableGPUStart());
    InCmdList->Dispatch(1, 1, 1);

    return true;
}

bool DlssNr_Dx12::DetailReuseReady()
{
    if (!_detailReusePipelineState && !_detailReusePipelineFailed && _init)
    {
        CreateComputePipeline(_device, &_detailReusePipelineState, dlssnr_detail_reuse_cso,
                              sizeof(dlssnr_detail_reuse_cso), nullptr);

        if (_detailReusePipelineState == nullptr)
        {
            _detailReusePipelineFailed = true;
            LOG_WARN("DLSS-NR: the detail reuse pass could not be built; every frame runs the model");
        }
    }

    return _init && _detailReusePipelineState != nullptr;
}

bool DlssNr_Dx12::HistoryInspectReady()
{
    if (_historyInspectReady || _historyInspectFailed || !_init)
        return _historyInspectReady;
    _historyInspectFailed = true; // no per-source allocation retry after failure
    if (!InitHeaps(_device, _historyInspectHeaps, kHistoryInspectHeapCount)) return false;
    for (unsigned i = 0; i < kHistoryInspectHeapCount; ++i)
    {
        if (FAILED(_historyInspectConstants[i].Init(_device))) return false;
        D3D12_CONSTANT_BUFFER_VIEW_DESC cbv {};
        cbv.BufferLocation = _historyInspectConstants[i].Get()->GetGPUVirtualAddress();
        cbv.SizeInBytes = sizeof(DlssNrConstants);
        _device->CreateConstantBufferView(&cbv, _historyInspectHeaps[i].GetCbvCPU(0));
    }
    _historyInspectReady = true;
    return true;
}

bool DlssNr_Dx12::DispatchDetailReuse(ID3D12GraphicsCommandList* InCmdList,
                                      const DlssNrDetailReuseConstants& InConstants, unsigned int Width,
                                      unsigned int Height, ID3D12Resource* In0, ID3D12Resource* In1,
                                      ID3D12Resource* In2, ID3D12Resource* In3, ID3D12Resource* In4,
                                      ID3D12Resource* OutTarget, ID3D12Resource* OutSecond,
                                      ID3D12Resource* InHistoryDistrust, ID3D12Resource* OutContext,
                                      DlssNrDetailStabilitySample InStability, DlssNrDetailStabilitySample OutStability,
                                      ID3D12Resource* InLighting, ID3D12Resource* OutLighting, bool legacyGenshinScene)
{
    if (!DetailReuseReady() || InCmdList == nullptr || _device == nullptr || In0 == nullptr ||
        OutTarget == nullptr || Width == 0 || Height == 0)
        return false;
    if (InConstants.Mode == DlssNrDetailReuse_FeedbackResolve &&
        (!OutSecond || !OutContext || OutTarget == OutSecond || OutTarget == OutContext || OutSecond == OutContext))
        return false;

    const bool finishedInspect = InConstants.Mode == ZzzFinishedHistoryInspectMode;
    const bool inspect = InConstants.Mode == DlssNrDetailReuse_FeedbackInspect;
    const bool useInspectHeap = finishedInspect || inspect;
    const bool resolve = InConstants.Mode == DlssNrDetailReuse_FeedbackResolve;
    const bool reconstruct = (inspect || resolve) && InConstants.Reconstruction != 0;
    if (legacyGenshinScene && (!reconstruct || InConstants.Reconstruction != 3u)) return false;
    if (resolve && InConstants.Reconstruction == 3u && !OutLighting) return false;
    if ((inspect || resolve) && InConstants.FeedbackStabilitySeconds > 0 && InConstants.Reconstruction == 0)
    {
        if (!InStability || InStability.residual == InStability.raw) return false;
        if (resolve)
        {
            if (!OutStability || OutStability.residual == OutStability.raw) return false;
            for (auto* output : { OutStability.residual, OutStability.raw })
                if (output == InStability.residual || output == InStability.raw ||
                    output == OutTarget || output == OutSecond || output == OutContext) return false;
        }
    }
    if ((inspect || resolve) && InConstants.Reconstruction == 2)
    {
        if (!InLighting || InStability || OutStability) return false;
        if (resolve)
        {
            if (!OutLighting) return false;
            for (auto* input : { In0, In1, In2, In3, In4, InHistoryDistrust, InLighting })
                if (OutLighting == input) return false;
            for (auto* output : { OutTarget, OutSecond, OutContext })
                if (OutLighting == output || InLighting == output) return false;
        }
    }
    if (useInspectHeap && !HistoryInspectReady()) return false;
    auto& reconstruction = _reconstructionPipelineState[legacyGenshinScene];
    auto& reconstructionFailed = _reconstructionPipelineFailed[legacyGenshinScene];
    if (reconstruct && !reconstruction && !reconstructionFailed)
    {
        reconstructionFailed = !CreateComputePipeline(_device, &reconstruction,
            legacyGenshinScene ? b0_dlssnr_reconstruction_cso : dlssnr_reconstruction_cso,
            legacyGenshinScene ? sizeof(b0_dlssnr_reconstruction_cso) : sizeof(dlssnr_reconstruction_cso), nullptr);
        if (reconstructionFailed)
            LOG_WARN("DLSS-NR: the reconstruction pass could not be built; using the current NR picture");
    }
    auto* pipeline = reconstruct ? reconstruction : _detailReusePipelineState;
    if (finishedInspect || InConstants.Mode == DlssNr::ZzzFinishedResidual::Mode)
    {
        if (!In1 || !In2 || !In3 || !In4 || !InHistoryDistrust || !InLighting ||
            (finishedInspect ? OutSecond != nullptr : !OutSecond || OutSecond == OutTarget)) return false;
        for (auto* input : { In0, In1, In2, In3, In4, InHistoryDistrust, InLighting })
            if (input == OutTarget || input == OutSecond) return false;
        static Microsoft::WRL::ComPtr<ID3D12PipelineState> finishedResidual;
        static Microsoft::WRL::ComPtr<ID3D12PipelineState> finishedResidualInspect;
        static ID3D12Device* pipelineDevice = nullptr;
        if (pipelineDevice != _device)
        {
            finishedResidual.Reset();
            finishedResidualInspect.Reset();
            pipelineDevice = _device;
        }
        auto& selected = finishedInspect ? finishedResidualInspect : finishedResidual;
        if (!selected)
            CreateComputePipeline(_device, selected.GetAddressOf(),
                finishedInspect ? dlssnr_finished_residual_inspect_cso : dlssnr_finished_residual_cso,
                finishedInspect ? sizeof(dlssnr_finished_residual_inspect_cso) : sizeof(dlssnr_finished_residual_cso), nullptr);
        pipeline = selected.Get();
    }
    if (InConstants.Mode == DlssNrDetailReuse_CameraFit)
    {
        if (!In4 || !InHistoryDistrust || Width!=8 || Height!=8) return false;
        if (!_cameraFitPipelineState && !_cameraFitPipelineFailed)
            _cameraFitPipelineFailed=!CreateComputePipeline(_device,&_cameraFitPipelineState,dlssnr_camera_fit_cso,
                                                             sizeof(dlssnr_camera_fit_cso),nullptr);
        pipeline=_cameraFitPipelineState;
    }
    if (!pipeline) return false;
    const auto recording = NrRecording(_device, InCmdList);
    const int acquiredSlot = useInspectHeap
        ? DlssNrGpuLifetime::AcquireSlot(_historyInspectUses, _historyInspectIndex, recording)
        : DlssNrGpuLifetime::AcquireSlot(_heapUses, _heapIndex, recording);
    if (acquiredSlot < 0) return false;
    const uint32_t slot = static_cast<uint32_t>(acquiredSlot);
    FrameDescriptorHeap& currentHeap = useInspectHeap ? _historyInspectHeaps[slot] : _frameHeaps[slot];
    auto& constants = useInspectHeap ? _historyInspectConstants[slot] : _constantBuffers[slot];
    const auto& use = useInspectHeap ? _historyInspectUses[slot] : _heapUses[slot];

    ID3D12Resource* const srvs[kSrvCount] = {
        In0,
        In1 != nullptr ? In1 : In0,
        In2 != nullptr ? In2 : In0,
        In3 != nullptr ? In3 : In0,
        In4 != nullptr ? In4 : In0,
        InHistoryDistrust != nullptr ? InHistoryDistrust : In0,
        InLighting ? InLighting : (InStability.residual ? InStability.residual : In0),
        InStability.raw ? InStability.raw : In0,
    };

    for (uint32_t i = 0; i < kSrvCount; ++i)
        CreateShaderResourceView(_device, srvs[i] ? srvs[i] : srvs[0], currentHeap.GetSrvCPU(i));

    ID3D12Resource* const uavs[kUavCount] = {
        OutTarget, OutSecond != nullptr ? OutSecond : OutTarget,
        OutContext != nullptr ? OutContext : OutTarget,
        OutLighting ? OutLighting : (OutStability.residual ? OutStability.residual : OutTarget),
        OutStability.raw ? OutStability.raw : OutTarget };

    for (uint32_t i = 0; i < kUavCount; ++i)
        CreateUnorderedAccessView(_device, uavs[i] ? uavs[i] : uavs[0], currentHeap.GetUavCPU(i), 0);

    constants.Write(InConstants);

    if (!DlssNrGpuLifetime::Retain(use, { currentHeap.GetHeapCSU(), constants.Get(),
            _rootSignature, pipeline, In0, In1, In2, In3, In4,
            OutTarget, OutSecond, InHistoryDistrust, OutContext,
            InStability.residual, InStability.raw, OutStability.residual, OutStability.raw,
            InLighting, OutLighting })) return false;

    ID3D12DescriptorHeap* heaps[] = { currentHeap.GetHeapCSU() };
    InCmdList->SetDescriptorHeaps(_countof(heaps), heaps);
    InCmdList->SetComputeRootSignature(_rootSignature);
    InCmdList->SetPipelineState(pipeline);
    InCmdList->SetComputeRootDescriptorTable(0, currentHeap.GetTableGPUStart());
    InCmdList->Dispatch((Width + _numThreadsX - 1) / _numThreadsX, (Height + _numThreadsY - 1) / _numThreadsY, 1);

    return true;
}

bool DlssNr_Dx12::SpatialReady()
{
    if (!_spatialPipelineFailed && _init && (!_spatialPipelineState || !_spatialGuidesPipelineState))
    {
        if (!_spatialPipelineState)
            CreateComputePipeline(_device, &_spatialPipelineState, dlssnr_spatial_cso, sizeof(dlssnr_spatial_cso),
                                  nullptr);
        if (!_spatialGuidesPipelineState)
            CreateComputePipeline(_device, &_spatialGuidesPipelineState, dlssnr_spatial_guides_cso,
                                  sizeof(dlssnr_spatial_guides_cso), nullptr);

        if (!_spatialPipelineState || !_spatialGuidesPipelineState)
        {
            _spatialPipelineFailed = true;
            LOG_WARN("DLSS-NR: the Compress screen edges passes could not be built; NR runs on the whole picture");
        }
    }

    return _init && _spatialPipelineState != nullptr && _spatialGuidesPipelineState != nullptr;
}

bool DlssNr_Dx12::DispatchSpatial(ID3D12GraphicsCommandList* InCmdList, const DlssNr::Spatial::Constants& InConstants,
                                  ID3D12Resource* In0, ID3D12Resource* In1, ID3D12Resource* In2,
                                  ID3D12Resource* Out0, ID3D12Resource* Out1)
{
    if (!SpatialReady() || InCmdList == nullptr || _device == nullptr || Out0 == nullptr || InConstants.width == 0 ||
        InConstants.height == 0)
        return false;

    const bool guides = InConstants.mode == 101 || InConstants.mode == 104;
    ID3D12Resource* const first = In0 != nullptr ? In0 : In1;

    if (first == nullptr)
        return false;

    const int acquiredSlot = DlssNrGpuLifetime::AcquireSlot(_heapUses, _heapIndex, NrRecording(_device, InCmdList));
    if (acquiredSlot < 0) return false;
    const uint32_t slot = static_cast<uint32_t>(acquiredSlot);

    FrameDescriptorHeap& currentHeap = _frameHeaps[slot];

    // The shader reads t0..t2 only. The rest of the table gets t0 as a stand-in so no descriptor in it is unbound.
    ID3D12Resource* const srvs[kSrvCount] = {
        first,
        In1 != nullptr ? In1 : first,
        In2 != nullptr ? In2 : first,
        first,
        first,
        first,
    };

    for (uint32_t i = 0; i < kSrvCount; ++i)
        CreateShaderResourceView(_device, srvs[i] ? srvs[i] : srvs[0], currentHeap.GetSrvCPU(i));

    ID3D12Resource* const uavs[kUavCount] = { Out0, Out1 != nullptr ? Out1 : Out0, Out0 };

    for (uint32_t i = 0; i < kUavCount; ++i)
        CreateUnorderedAccessView(_device, uavs[i] ? uavs[i] : uavs[0], currentHeap.GetUavCPU(i), 0);

    _constantBuffers[slot].Write(InConstants);

    if (!DlssNrGpuLifetime::Retain(_heapUses[slot], { currentHeap.GetHeapCSU(), _constantBuffers[slot].Get(),
            _rootSignature, guides ? _spatialGuidesPipelineState : _spatialPipelineState, In0, In1, In2, Out0, Out1 })) return false;

    ID3D12DescriptorHeap* heaps[] = { currentHeap.GetHeapCSU() };
    InCmdList->SetDescriptorHeaps(_countof(heaps), heaps);
    InCmdList->SetComputeRootSignature(_rootSignature);
    InCmdList->SetPipelineState(guides ? _spatialGuidesPipelineState : _spatialPipelineState);
    InCmdList->SetComputeRootDescriptorTable(0, currentHeap.GetTableGPUStart());
    InCmdList->Dispatch((InConstants.width + _numThreadsX - 1) / _numThreadsX,
                        (InConstants.height + _numThreadsY - 1) / _numThreadsY, 1);

    return true;
}

bool DlssNr_Dx12::DispatchResidualPass(ID3D12GraphicsCommandList* InCmdList,
                                       const DlssNrConstants& InConstants, ID3D12Resource* InSource,
                                       ID3D12Resource* InModel, ID3D12Resource* InOriginal,
                                       ID3D12Resource* InMotion, ID3D12Resource* OutTarget, bool flipGainY)
{
    if (!_finishedColorPipelineState && _init)
        CreateComputePipeline(_device, &_finishedColorPipelineState, dlssnr_finished_color_cso,
                              sizeof(dlssnr_finished_color_cso), nullptr);
    auto* pipeline = _finishedColorPipelineState;
    if (!_init || pipeline == nullptr || InCmdList == nullptr || _device == nullptr ||
        InSource == nullptr || OutTarget == nullptr)
        return false;

    const int acquiredSlot = DlssNrGpuLifetime::AcquireSlot(_heapUses, _heapIndex, NrRecording(_device, InCmdList));
    if (acquiredSlot < 0) return false;
    const uint32_t slot = static_cast<uint32_t>(acquiredSlot);

    FrameDescriptorHeap& currentHeap = _frameHeaps[slot];

    // Same table shape as DispatchPass: the finished-colour shader reads t0..t3 + u0, and t4/t5/u1 get
    // the source as a stand-in so no descriptor in the table is left unbound.
    ID3D12Resource* const srvs[kSrvCount] = {
        InSource,
        InModel != nullptr ? InModel : InSource,
        InOriginal != nullptr ? InOriginal : InSource,
        InMotion != nullptr ? InMotion : InSource,
        InSource,
        InSource,
    };

    for (uint32_t i = 0; i < kSrvCount; ++i)
        CreateShaderResourceView(_device, srvs[i] ? srvs[i] : srvs[0], currentHeap.GetSrvCPU(i));

    ID3D12Resource* const uavs[kUavCount] = { OutTarget, OutTarget, OutTarget };

    for (uint32_t i = 0; i < kUavCount; ++i)
        CreateUnorderedAccessView(_device, uavs[i] ? uavs[i] : uavs[0], currentHeap.GetUavCPU(i), 0);

    const DlssNr::FinishedColourConstants finished { InConstants.Mode, InConstants.WhitePoint,
        InConstants.Width, InConstants.Height, InConstants.TransferStrength, flipGainY ? 1u : 0u, 0u, InConstants.MaxRatio };
    _constantBuffers[slot].Write(finished);

    if (!DlssNrGpuLifetime::Retain(_heapUses[slot], { currentHeap.GetHeapCSU(), _constantBuffers[slot].Get(),
            _rootSignature, pipeline, InSource, InModel, InOriginal, InMotion, OutTarget })) return false;

    ID3D12DescriptorHeap* heaps[] = { currentHeap.GetHeapCSU() };
    InCmdList->SetDescriptorHeaps(_countof(heaps), heaps);
    InCmdList->SetComputeRootSignature(_rootSignature);
    InCmdList->SetPipelineState(pipeline);
    InCmdList->SetComputeRootDescriptorTable(0, currentHeap.GetTableGPUStart());

    const UINT dispatchWidth = (InConstants.Width + _numThreadsX - 1) / _numThreadsX;
    const UINT dispatchHeight = (InConstants.Height + _numThreadsY - 1) / _numThreadsY;
    InCmdList->Dispatch(dispatchWidth, dispatchHeight, 1);

    return true;
}



void DlssNr_Dx12::Dispatch(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* colour,
                           ID3D12Resource* depth, ID3D12Resource* motion, ID3D12Resource* output,
                           const DlssNrFrameInfo& frame, ID3D12CommandQueue* timingQueue)
{
    Dispatch(cmdList, colour, depth, motion, output, frame, timingQueue, nullptr);
}

void DlssNr_Dx12::Dispatch(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* colour,
                           ID3D12Resource* depth, ID3D12Resource* motion, ID3D12Resource* output,
                           const DlssNrFrameInfo& frame, ID3D12CommandQueue* timingQueue, FullCurrentResult* fullCurrentAnswer)
{
    if (fullCurrentAnswer) *fullCurrentAnswer = {};
    std::lock_guard<std::recursive_mutex> nrLock(g_nrMutex);
    const Config& cfg = *Config::Instance();

    // Depth is the one input the model can run without: NVIDIA's own retail DLL treats it as an optional
    // refinement of motion-vector dilation at object edges (it is null in every known capture, including
    // NVIDIA's own native integration), while colour, motion and output are unconditional. A frame with no
    // depth loses that edge refinement and depth-based reuse/trust discrimination, not NR itself.
    if (g_nr.failed || cmdList == nullptr || colour == nullptr || motion == nullptr || output == nullptr)
    {
        ReportSkipOnce(g_nr.failed ? "it already failed this session" : "a resource was missing");
        return;
    }

    ID3D12Resource* target = output;
    if (g_exclusiveModelRecording)
    {
        if (g_exclusiveModelRecording->Complete())
            g_exclusiveModelRecording.reset();
        else if (g_exclusiveModelRecording->listOwner.Get() != DetailReuse::RealSubmittedCommands(cmdList) ||
                 g_exclusiveModelRecording->closed || g_exclusiveModelRecording->submitted ||
                 g_exclusiveModelRecording->quarantined)
        {
            ReportSkipOnce("the previous game command list using NR has not retired");
            return;
        }
    }
    const bool separateInput = colour != output;
    if (separateInput && (!frame.FinishedPicture || !frame.IndependentCommands || frame.BeforeUpscale ||
                          !NrPresentation::CompatibleColourInput(colour, output)))
    {
        ReportSkipOnce("the distinct colour input/output contract is unsupported");
        return;
    }
    // Bind before any subrect/normalization/packing changes the guide pointers.
    // Exact synchronous provenance only; it grants no resource admission rights.
    const auto* nativeInputObservation = native::NrInputObservation::Current(
        timingQueue, cmdList, colour, depth, motion, frame.HistoryDistrust, frame.SubmissionEpoch);

    // Feature creation records GPU work too, and may return before the first evaluate.
    // Guard the entire dispatch, not just the colour passes at the bottom. Otherwise
    // creation/resize during an RE Engine loading screen captures NR's bindings as
    // the game's state, or returns with those bindings still active.
    const bool restoreRequired = cfg.RestoreComputeSignature.value_or_default() ||
                                 cfg.RestoreGraphicSignature.value_or_default();
    if (restoreRequired && !frame.IndependentCommands && !D3D12Hooks::CanRestoreRootSignature(cmdList))
    {
        ReportSkipOnce("the upscaler could not restore state this frame");
        return;
    }
    ScopedNrStateEnvelope stateEnvelope(cmdList);

    // A completed upscaler output normally arrives as a UAV. The pre-SR colour input instead arrives
    // readable. Track every transition so both paths return the resource exactly as their caller gave
    // it to us; a pre-SR resource without UAV support is written through a scratch-and-copy fallback.
    const D3D12_RESOURCE_STATES outputArrival =
        frame.FinishedPicture ? (D3D12_RESOURCE_STATES) frame.OutputArrivalState : frame.BeforeUpscale
            ? (!frame.PrivateColorCopy && Config::Instance()->ColorResourceBarrier.has_value()
                   ? (D3D12_RESOURCE_STATES) Config::Instance()->ColorResourceBarrier.value()
                   : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
            : Config::Instance()->OutputResourceBarrier.has_value()
            ? (D3D12_RESOURCE_STATES) Config::Instance()->OutputResourceBarrier.value()
            : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES targetState = outputArrival;
    const auto TransitionTarget = [&](D3D12_RESOURCE_STATES to)
    {
        Barrier(cmdList, target, targetState, to);
        targetState = to;
    };

    ID3D12Device* device = nullptr;

    if (FAILED(target->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr)
    {
        ReportSkipOnce("the output texture belongs to no D3D12 device");
        return;
    }

    // Reclaim completed generations before considering any new allocations.
    TickNrRetired();

    const D3D12_RESOURCE_DESC desc = target->GetDesc();
    // Internal shader/model resources use a stable colour family. Keep desc.Format exact for every
    // resource copied directly to/from the game; views of the real resources handle channel order.
    const auto colourFormat = (DXGI_FORMAT) DlssNr::CanonicalColourFormat((int) desc.Format);
    // R11 is game storage; model/proxy arithmetic needs a signed FP16 workspace.
    // Exact game-copy formats and their GPU retirement stay independent.
    const auto proxyFormat=static_cast<DXGI_FORMAT>(DlssNr::WorkingColourFormat(desc.Format));
    const auto active = frame.BeforeUpscale
        ? DlssNr::PreSrColorExtent(desc, frame.RenderSubrectWidth, frame.RenderSubrectHeight)
        : std::optional<DlssNr::ColorExtent> { DlssNr::ColorExtent { (unsigned int) desc.Width, desc.Height } };
    if (!active)
    {
        ReportSkipOnce("the pre-SR active colour size is invalid");
        device->Release();
        return;
    }
    const auto width = active->width;
    const auto height = active->height;
    const bool cropColor = frame.BeforeUpscale && (width != desc.Width || height != desc.Height);
    const bool targetSupportsUav = cropColor || (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0;
    // One format decision for admission and allocation: the non-UAV resolve is copied back to the
    // exact game texture; a shader-only original uses canonical colour, or float for decoded HDR.
    const DXGI_FORMAT keepFormat = !targetSupportsUav ? desc.Format
                                   : DlssNrColourEncoding::ShaderConverts(frame.InputEncoding)
                                       ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                       : colourFormat;

    // No depth this frame resolves to an empty depth region.
    const auto guideDesc = depth != nullptr ? depth->GetDesc() : D3D12_RESOURCE_DESC {};
    const auto motionDesc = motion->GetDesc();
    auto guides = DlssNr::ResolveGuideRegions(
        { depth != nullptr ? (unsigned int) guideDesc.Width : 0u, depth != nullptr ? guideDesc.Height : 0u },
        { (unsigned int) motionDesc.Width, motionDesc.Height }, { frame.RenderSubrectWidth, frame.RenderSubrectHeight },
        { frame.OutputWidth, frame.OutputHeight }, frame.MotionVectorsLowResolution, frame.DepthSubrectBaseX,
        frame.DepthSubrectBaseY, frame.MotionSubrectBaseX, frame.MotionSubrectBaseY);
    if (!guides.motion.valid())
    {
        ReportSkipOnce("the motion-vector subrect is empty");
        device->Release();
        return;
    }
    // Depth with an empty subrect is no depth.
    if (!guides.depth.valid())
    {
        if (nativeInputObservation && depth)
        {
            static thread_local native::NrInputObservation::Reporter regionReporter;
            if (regionReporter.Sample(nativeInputObservation->depth, false, false))
                LOG_INFO("R849 NR depth excluded: pid={} epoch={} generation={} sourceFrame={} picture={} "
                         "stage=empty-depth-subrect input_depth=0x{:X} allocation={}x{} base={},{} "
                         "render={}x{} no_depth_substitution=true",
                         GetCurrentProcessId(), frame.SubmissionEpoch, nativeInputObservation->generation,
                         nativeInputObservation->sourceFrame, nativeInputObservation->pictureSerial,
                         reinterpret_cast<uintptr_t>(depth), guideDesc.Width, guideDesc.Height,
                         frame.DepthSubrectBaseX, frame.DepthSubrectBaseY,
                         frame.RenderSubrectWidth, frame.RenderSubrectHeight);
        }
        depth = nullptr;
    }
    const auto guideWidth = guides.depth.width, guideHeight = guides.depth.height;
    const auto motionWidth = guides.motion.width, motionHeight = guides.motion.height;
    auto depthBaseX = guides.depth.x, depthBaseY = guides.depth.y;
    auto motionBaseX = guides.motion.x, motionBaseY = guides.motion.y;

    g_nr.guideWidth = guideWidth;
    g_nr.guideHeight = guideHeight;
    g_nr.guideDepthInverted = frame.DepthInverted;

    // The game's own encoding, passed through. Every resource already carries a subrect saying how
    // big it is, so scaling by the resolution ratio on top of that counts it twice -- vectors come
    // out too long and the model warps its history past where the surface went.
    g_nr.guideMvScaleX = frame.MvScaleX;
    const auto coordinateMapping = DlssNr::GuideCoordinates::Resolve(
        cfg.DlssNrDepthTextureFlipY.value_or_default(), cfg.DlssNrMotionTextureFlipY.value_or_default(),
        cfg.DlssNrMotionYInverted.value_or_default(), depth != nullptr,
        frame.MotionIsPictureFlow, frame.DepthIsPictureAligned, frame.MotionIsPictureAligned);
    const bool invertMotionY = coordinateMapping.vectorYNegated;
    g_nr.guideMvScaleY = invertMotionY ? -frame.MvScaleY : frame.MvScaleY;
    const bool depthTextureFlipY = coordinateMapping.depthRowsFlip;
    const bool motionTextureFlipY = coordinateMapping.motionRowsFlip;
    const unsigned coordinateKey = coordinateMapping.key;
    const bool coordinateKeyChanged = g_nr.guideCoordinateKey != coordinateKey;
    const uint32_t jitterCancelMode = std::min(cfg.DlssNrMotionJitterCancelMode.value_or_default(), 2u);
    if (g_nr.lastJitterCancelMode != jitterCancelMode)
    {
        g_nr.lastJitterCancelMode = jitterCancelMode;
        g_nr.reset = true;
        g_nr.mvJitterState.Reset();
        g_nr.mvJitterCancelLogged = false;
        LOG_INFO("DLSS-NR jittered MV cancellation mode changed: {}",
                 jitterCancelMode == 1u ? "off" : (jitterCancelMode == 2u ? "inverted" : "auto"));
    }
    const bool jitterReset = frame.Reset || frame.FreshColorResetFallback || g_nr.reset || coordinateKeyChanged;
    const auto* jitterOwnerSrc = frame.NativePreSrRoute ? frame.NativePreSrOwner : frame.SceneGuideOwner;
    const DlssNr::MotionJitterCancellation::Identity jitterIdentity {
        frame.SourceAttemptSerial ? frame.SourceAttemptSerial : frame.SourceCaptureSerial,
        { jitterOwnerSrc[0], jitterOwnerSrc[1], jitterOwnerSrc[2] },
        frame.RenderSubrectWidth, frame.RenderSubrectHeight,
        frame.OutputWidth ? frame.OutputWidth : width,
        frame.OutputHeight ? frame.OutputHeight : height,
        motionWidth, motionHeight,
        frame.MotionVectorsLowResolution
    };
    DlssNr::MotionJitterCancellation::Result mvJitterCancel {};
    if (jitterCancelMode == 1u)
    {
        g_nr.mvJitterState.Reset();
    }
    else
    {
        mvJitterCancel = DlssNr::MotionJitterCancellation::Compute(
            g_nr.mvJitterState, frame.NativeMotionJitterKnown, frame.NativeMotionVectorsJittered,
            frame.MotionIsPictureFlow || frame.MotionIsPictureAligned,
            frame.NativeCurrentJitterKnown, frame.NativeJitterX, frame.NativeJitterY,
            jitterReset, frame.MvScaleX, frame.MvScaleY,
            jitterIdentity);
        if (jitterCancelMode == 2u && mvJitterCancel.active)
        {
            mvJitterCancel.rawOffsetX = -mvJitterCancel.rawOffsetX;
            mvJitterCancel.rawOffsetY = -mvJitterCancel.rawOffsetY;
        }
    }

    if (mvJitterCancel.active != g_nr.mvJitterCancelLogged)
    {
        g_nr.mvJitterCancelLogged = mvJitterCancel.active;
        LOG_INFO("DLSS-NR jittered MV cancellation: active={} mode={} rawMvScale={},{} guideMvScale={},{} jitter={},{} rawOffset={},{}",
                 mvJitterCancel.active, jitterCancelMode, frame.MvScaleX, frame.MvScaleY, g_nr.guideMvScaleX, g_nr.guideMvScaleY,
                 frame.NativeJitterX, frame.NativeJitterY,
                 mvJitterCancel.rawOffsetX, mvJitterCancel.rawOffsetY);
    }
    const bool normalizeGuides = depthTextureFlipY || motionTextureFlipY || mvJitterCancel.active;
    if (coordinateKeyChanged)
    {
        g_nr.guideCoordinateKey = coordinateKey;
        g_nr.reset = true;
        LOG_INFO("DLSS-NR guide coordinates: depthRowsFlip={} motionRowsFlip={} vectorYNegated={} "
                 "motionIsPictureFlow={} depthIsPictureAligned={} depthRowsContractFlip={} hasDepth={}; "
                 "mapping contract changed, reset history once; jitter contract unchanged/UNKNOWN",
                 depthTextureFlipY, motionTextureFlipY, invertMotionY, frame.MotionIsPictureFlow,
                 frame.DepthIsPictureAligned, (coordinateKey & 1u) != 0, depth != nullptr);
    }
    if (!normalizeGuides)
    {
        ParkNrResource(g_nr.coordinateDepth);
        ParkNrResource(g_nr.coordinateMotion);
    }

    if (frame.Reset || frame.FreshColorResetFallback)
    {
        g_nr.reset = true;

        static unsigned long long resets = 0;
        ++resets;

        if (resets <= 3 || resets % 100 == 0)
            LOG_INFO("DLSS-NR: history reset reason={} ({} so far)",
                     frame.FreshColorResetFallback ? "fresh-current-color-without-native-guides" : "caller-reset", resets);
    }

    // A scene cut the game did not flag, found a few evaluates ago (DlssNr_SceneCut.inl; SceneCut=2 only).
    const auto sceneCutMode = SceneCut::NormalizedMode(cfg);
    SceneCut::BeginFrame(sceneCutMode, frame.Reset, frame.MotionMatchesPicture);
    // Optional cut resets stay separate from persistent init/resize/game resets.
    // Only the current route/mode can request them at the actual model call.

    // Logged whenever it changes, not once per session.
    //
    // A guide size change does not rebuild the feature -- the guides are handed over as subrects and
    // the output size is what the model is built for -- so a once-only line goes stale the moment the
    // player moves the quality slider, and every later line in the log is then read against numbers
    // that stopped being true. In Nioh 3 the session opened at DLAA, moved to 66% and ended at 33%,
    // and the log claimed 1920x1080 guides throughout.
    struct GuideReport
    {
        bool valid;
        bool depthInverted;
        float mvScaleX;
        float mvScaleY;
        unsigned int guideW;
        unsigned int guideH;
        unsigned int frameW;
        unsigned int frameH;
        DXGI_FORMAT depthFormat;
        DXGI_FORMAT motionFormat;
    };

    static GuideReport loggedGuides {};

    const GuideReport guidesNow { true,
                                  g_nr.guideDepthInverted,
                                  g_nr.guideMvScaleX,
                                  g_nr.guideMvScaleY,
                                  guideWidth,
                                  guideHeight,
                                  width,
                                  (unsigned int) height,
                                  depth != nullptr ? guideDesc.Format : DXGI_FORMAT_UNKNOWN,
                                  motionDesc.Format };

    if (!loggedGuides.valid || loggedGuides.depthInverted != guidesNow.depthInverted ||
        loggedGuides.mvScaleX != guidesNow.mvScaleX || loggedGuides.mvScaleY != guidesNow.mvScaleY ||
        loggedGuides.guideW != guidesNow.guideW || loggedGuides.guideH != guidesNow.guideH ||
        loggedGuides.frameW != guidesNow.frameW || loggedGuides.frameH != guidesNow.frameH ||
        loggedGuides.depthFormat != guidesNow.depthFormat || loggedGuides.motionFormat != guidesNow.motionFormat)
    {
        loggedGuides = guidesNow;
        LOG_INFO("DLSS-NR guides: depth {} (format {}), motion vector scale {} x {} (format {}), guides {}x{} for a "
                 "{}x{} frame",
                 g_nr.guideDepthInverted ? "inverted" : "not inverted", (int) guidesNow.depthFormat,
                 g_nr.guideMvScaleX, g_nr.guideMvScaleY, (int) guidesNow.motionFormat, guideWidth, guideHeight,
                 width, height);
    }

    // The port needs no capability block, so it also runs where the NGX core cannot start (AMD, Intel).
    if (!EnsureForwarder() || (!g_nr.isPort && !EnsureCapabilityParams(device)))
    {
        g_nr.failed = true;
        LOG_ERROR("DLSS-NR unavailable: {}", g_nr.reason);
        device->Release();
        return;
    }

    // What the model works at. The frame and its edit stay full resolution; only the model's input and
    // answer change size, and the resolve enlarges (or minifies) the answer while compositing. Below 1
    // the model runs reduced and cheaper; above 1 it SUPERSAMPLES -- the proxy is upscaled to a larger
    // working size so the model denoises a super-native input, which the resolve then samples back down.
    // Capped at 2x: cost grows with the area and NGX acceptance above native is what this probe tests.
    //
    // Auto: derived from the render:output ratio the upscaler itself already reconstructed detail at,
    // rather than the manual slider. This only makes sense once NR sees the upscaler's own output --
    // pre-SR, NR is looking at the render-resolution buffer directly and there is no ratio to derive
    // from -- so it is scoped to post-SR placement (RunBeforeSr off, or forced off by Ray
    // Reconstruction, which always runs NR after RR+SR). Width and height are averaged rather than
    // taking width alone, so an asymmetric render subrect (padding, non-uniform dynamic-resolution
    // scaling) still lands on a sane single scale for this model, which -- like the manual slider --
    // only ever works at one uniform percentage, not a separate X/Y one.

    float workScale = cfg.DlssNrWorkingScale.value_or_default();
    if (!frame.BeforeUpscale && cfg.DlssNrModelResolutionAuto.value_or_default() &&
        frame.RenderSubrectWidth > 0 && frame.OutputWidth > 0 &&
        frame.RenderSubrectHeight > 0 && frame.OutputHeight > 0)
        workScale = 0.5f * ((float) frame.RenderSubrectWidth / (float) frame.OutputWidth +
                            (float) frame.RenderSubrectHeight / (float) frame.OutputHeight);
    if (!std::isfinite(workScale))
        workScale = 1.0f;
    workScale = workScale < 0.25f ? 0.25f : (workScale > 2.0f ? 2.0f : workScale);
    g_nr.appliedWorkScale.store(workScale, std::memory_order_relaxed);
    const unsigned int configuredPasses =
        std::clamp(cfg.DlssNrPasses.value_or_default(),
                   1u, DlssNr::MaxPassCount);
    const bool proxyBackend = cfg.DlssNrUseProxy.value_or_default();
    const unsigned int requestedPasses = proxyBackend ? 1u : configuredPasses;
    const auto scales = DlssNr::LayerResolution::Resolve(workScale, requestedPasses, cfg.DlssNrLayerResolution);
    workScale = scales.shared;
    const auto workWidth = AlignWorkSize((unsigned int) (width * workScale + 0.5f), width);
    const auto workHeight = AlignWorkSize((unsigned int) (height * workScale + 0.5f), height);
    const bool reduced = workWidth != width || workHeight != height;
    std::array<decltype(DlssNr::Profiles::EffectivePassProfileFor(cfg, 0u)), DlssNr::MaxPassCount> frameProfiles {};
    bool wantsFp8 = false, wantsNvfp4 = false;
    for (unsigned pass = 0; pass < configuredPasses; ++pass)
    {
        const auto preset = (frameProfiles[pass] = DlssNr::Profiles::EffectivePassProfile(cfg, pass)).preset;
        wantsFp8 |= DlssNr::Fp8::WeightSet(preset).has_value();
        wantsNvfp4 |= pass < requestedPasses && DlssNr::Nvfp4::IsNvfp4(preset);
    }
    if (wantsNvfp4 && !proxyBackend)
    {
        const auto luid = device->GetAdapterLuid();
        const auto* adapters = IdentifyGpu::getLoaderRoutingSnapshot();
        const bool supported = adapters && std::any_of(adapters->begin(), adapters->end(), [&](const auto& gpu) {
            return IsEqualLUID(gpu.luid, luid) && gpu.vendorId == VendorId::Nvidia &&
                   gpu.nvidiaArchInfo.architecture_id >= NV_GPU_ARCHITECTURE_GB200;
        });
        if (!supported)
        {
            DlssNr::Nvfp4::Refuse("NVFP4 requires a verified Blackwell or newer NVIDIA rendering device");
            device->Release();
            return;
        }
    }
    if (proxyBackend && wantsFp8)
    {
        for (const auto preset : { DlssNr::Fp8::ModelTwoDouble4k, DlssNr::Fp8::ModelTwoTriple4k })
            DlssNr::Fp8::RefuseDx12(preset, "FP8 requires NGX D3D12; the driver proxy is not supported");
        device->Release();
        return;
    }
    std::array<DlssNr::Fp8::PreparationUse, DlssNr::MaxPassCount> fp8Preparations;
    if (wantsFp8)
    {
        if (g_nr.fp8PreparationDevice.Get() != device && !D3D12DeviceIdentity::Same(g_nr.fp8PreparationDevice.Get(), device))
        {
            if (g_nr.fp8PreparationDevice) DlssNr::Fp8::ReleaseDx12(g_nr.fp8PreparationDevice.Get());
            g_nr.fp8PreparationDevice = device;
        }
        for (unsigned pass = 0; pass < requestedPasses; ++pass)
        {
            const auto preset = frameProfiles[pass].preset;
            if (DlssNr::Fp8::WeightSet(preset))
                fp8Preparations[pass] = DlssNr::Fp8::RequestDx12(preset, CustomModelAssetRoot(), device);
        }
    }
    // Independent layer Look is a DX12-only consumer. A Vulkan game may reach this
    // implementation through the bridge, but must retain the existing global Look path.
    // Api() on IFeature_VkwDx12 reports DX12, the execution backend. State.api
    // retains the Vulkan NGX origin; native Vulkan Present uses the interop tag
    // even after its wrapped swapchain has reported a DX12 present.
    const auto& gameState = State::Instance();
    const bool vulkanGame = gameState.api == Vulkan || gameState.swapchainApi == Vulkan ||
                            gameState.swapchainInteropApi == SwapchainInteropApi::VkwDx12;
    const bool independentLayerLook = !vulkanGame;
    if (!independentLayerLook)
    {
        static bool reportedVulkanGlobalLook = false;
        if (!reportedVulkanGlobalLook)
        {
            reportedVulkanGlobalLook = true;
            LOG_INFO("DLSS-NR: Vulkan per-layer Look is disabled; using the existing global Look path");
        }
    }

    // Conservative bound: all 10 non-loop DispatchPass sites, 1 exposure adaptation,
    // 3 spatial stages, 9 detail-reuse slots (BeforeModel <= 4; AfterModel <= 5), 1 calibration, 2 later FG transfers,
    // and one clamp per extra model pass. Mutually exclusive branches are counted too.
    // Under g_nrMutex no other recording can consume slots between this preflight and
    // the dispatches. Completed slots can only increase availability.
    unsigned layerLookSlots = 0;
    bool layerLookMaskRequested = false;
    std::array<DlssNr::LayerLook::Profile, DlssNr::MaxPassCount> layerLookProfiles {};
    if (independentLayerLook && cfg.DlssNrLayerLookMode.value_or_default())
    {
        for (unsigned pass = 0; pass < requestedPasses; ++pass)
        {
            const auto& look = layerLookProfiles[pass] = DlssNr::LayerLook::Resolve(cfg, pass);
            if (!look.enabled) continue;
            ++layerLookSlots;
            layerLookMaskRequested |= look.protectUi;
        }
    }
    if (layerLookMaskRequested)
    {
        const char* refusal = !kLayerLookUiMaskShaderReady
            ? "layer Look UI mask requires matching regenerated mode-14 mask bytecode"
            : (!frame.FinishedPicture || frame.BeforeUpscale || cropColor || reduced)
            ? "layer Look UI mask requires exact native final-picture pixel coordinates"
            : (cfg.DlssNrDetailReuse.value_or_default() || (cfg.DlssNrPresentedTemporalDetail.value_or_default() || cfg.DlssNrReconstruction.value_or_default()))
            ? "layer Look UI mask has no current-mask contract for cached/temporal answers"
            : !DrawUiMask::LayerLookAvailable(cmdList, colour, width, height)
            ? "layer Look UI mask has no compatible same-frame Filter mask in the real NR callback"
            : nullptr;
        if (refusal)
        {
            ReportSkipOnce(refusal);
            device->Release();
            return;
        }
    }
    if (layerLookSlots != 0 && !kLayerLookShaderReady)
    {
        ReportSkipOnce("independent layer Look requires regenerated mode-14 shader bytecode with layer ABI 20261020");
        device->Release();
        return;
    }
    // The proxy returns before the native per-layer loop and has no equivalent consumer.
    if (layerLookSlots != 0 && proxyBackend)
    {
        ReportSkipOnce("independent layer Look is unavailable on the proxy model path");
        device->Release();
        return;
    }
    const unsigned requiredSlots = 26u + requestedPasses - 1u + layerLookSlots + (normalizeGuides ? 1u : 0u) +
        (frame.NativeSceneRoute && frame.FinishedPicture && !frame.BeforeUpscale ? 3u : 0u);

    // HoYoShade now runs at NativeProducer's submitted color boundary before
    // the whole NR chain, independently of NR admission/guide warmup.

    // Compress screen edges (DlssNr_Spatial.inl): whether the model works on a packed picture this frame, and at what
    // size. Everything about the model below (its features, its surfaces, the guides it is handed) follows the packed
    // size; the encode, the resolve and the frame stay at the ordinary ones.
    const uint64_t spatialSignature = EdgeCompression::SignatureOf(
        proxyFormat, depth != nullptr ? guideDesc.Format : DXGI_FORMAT_UNKNOWN,
        depth != nullptr ? (unsigned int) guideDesc.Width : 0u, depth != nullptr ? guideDesc.Height : 0u,
        motionDesc.Format, (unsigned int) motionDesc.Width, motionDesc.Height);

    bool spatialReset = false;
    bool spatial = EdgeCompression::Begin(cfg, width, height, workScale, proxyBackend, spatialSignature, spatialReset,
                                         frame.FrameGenerationInput && !frame.FgCompressionRecording);

    if (spatialReset)
        g_nr.reset = true;

    const unsigned int modelWidth = spatial ? EdgeCompression::Layout().modelW : workWidth;
    const unsigned int modelHeight = spatial ? EdgeCompression::Layout().modelH : workHeight;
    const DlssNr::LayerResolution::Extent grid {modelWidth, modelHeight};
    const auto layerPlan = DlssNr::LayerResolution::Layout(scales, {width, height}, grid, spatial, AlignWorkSize);
    unsigned layerSlot = 0;
    if (layerPlan.conversions)
    {
        for (const auto extent : layerPlan.custom)
            if (std::max(extent.width, extent.height) > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
            {
                ReportSkipOnce("per-layer resolution exceeds the device texture extent");
                device->Release();
                return;
            }
        while (layerSlot < g_nr.layerSlots.size() && g_nr.layerSlots[layerSlot].use &&
               !g_nr.layerSlots[layerSlot].use->Complete()) ++layerSlot;
        if (layerSlot == g_nr.layerSlots.size())
        {
            g_nr.reset = true;
            ReportSkipOnce("per-layer resolution scratch is still in flight");
            device->Release();
            return;
        }
    }
    if (!HasDispatchCapacity(requiredSlots + layerPlan.conversions, cfg.DlssNrLutFile.value_or_default().empty() ? 0u : 1u))
    {
        ReportSkipOnce("GPU descriptor slots are still in flight; bypassing this frame");
        device->Release();
        return;
    }

    if (spatial && !EdgeCompression::ReserveFrame(device, cfg, EdgeCompression::Layout(), requestedPasses,
            proxyFormat, desc.Format, keepFormat, cropColor, normalizeGuides, guides, depth, motion,
            frame.BeforeUpscale, frame.RayReconstruction, frame.OwnedEvaluateColour, layerPlan, layerSlot))
    {
        ReportSkipOnce("spatial scratch capacity is unavailable; bypassing this frame");
        device->Release();
        return;
    }

    if (spatial && (!SpatialReady() || !EdgeCompression::Prepare(device, EdgeCompression::Layout(), workScale > 1.0f)))
    {
        EdgeCompression::TurnOff(DlssNr::Spatial::Status::TurnedOffResources);
        g_nr.reset = true;
        // This round reserved the packed chain. Do not allocate an unreserved
        // ordinary chain in the same frame after a resource/pipeline failure.
        device->Release();
        return;
    }

    if (!spatial)
        EdgeCompression::Release();

    const DXGI_FORMAT modelFormat = spatial ? EdgeCompression::kFormat : proxyFormat;
    const auto modelView = TranslateTypelessFormats(modelFormat);
    const bool halfLookFeedback = modelView == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const bool canFuseLookFeedback = halfLookFeedback || modelView == DXGI_FORMAT_R32G32B32A32_FLOAT;
    if (layerLookMaskRequested && (spatial || modelWidth != width || modelHeight != height))
    {
        // A same-size packed layout is still not the capture's coordinate domain.
        ReportSkipOnce("layer Look UI mask has no spatial-pack/model-resize coordinate contract");
        device->Release();
        return;
    }

    // The Replace curves take the model's answer as the picture and never read the proxy, so the unpack's loss at the
    // edges would land on screen with nothing to cancel it. The unpack then adds it back, measured against the picture the
    // uncompressed path would have shown the model (mode 103), which is built below the way that path builds it.
    const bool replaceCorrection =
        spatial && DlssNrProxyCurve::IsReplace(cfg.DlssNrReversibleMode.value_or_default());

    if(g_nr.sourceColourFormat!=colourFormat) {
        if(g_nr.sourceColourFormat!=DXGI_FORMAT_UNKNOWN) {
            // R11 and FP16 now share allocations, but never their colour history.
            g_nr.reset=true;InvalidateExposureMeter();
        }
        g_nr.sourceColourFormat=colourFormat;
    }
    ReleaseSurfacesIfFormatChanged(modelFormat, proxyFormat);

    const bool resolutionChanged = g_nr.width != width || g_nr.height != height ||
                                   g_nr.workWidth != modelWidth || g_nr.workHeight != modelHeight;
    const bool placementChanged = g_nr.feature != nullptr &&
        (g_nr.beforeUpscale != frame.BeforeUpscale ||
         g_nr.rayReconstruction != frame.RayReconstruction);

    // The reviewed NVIDIA evaluator reads model scalars on each invocation; preset/style remain
    // creation boundaries. Unknown evaluators retain scalar-triggered guarded recreation.
    const bool tuningChanged = !TuningMatchesFeature(cfg, requestedPasses);
    const bool layersChanged = g_nr.layerPlan.custom != layerPlan.custom;
    if (layersChanged) ParkLayerSurfaces();

    if (g_nr.feature != nullptr && (resolutionChanged || tuningChanged || placementChanged || layersChanged))
    {
        LOG_INFO("DLSS-NR model rebuild requested: target {}x{} -> {}x{}, model {}x{} -> {}x{}, "
                 "resolutionChanged={} tuningChanged={} placementChanged={} pid={} dispatch={} "
                 "retiredEntries={} trackedRecordings={} registryHalted={} watchedOverflow={} watchedOverflowPeak={}",
                 g_nr.width, g_nr.height, width, height, g_nr.workWidth, g_nr.workHeight,
                 modelWidth, modelHeight, resolutionChanged, tuningChanged, placementChanged,
                 GetCurrentProcessId(), g_frames, g_nrGpuWork.RetiredCount(), g_nrGpuWork.Tracked(), g_nrGpuWork.Halted(),
                 DlssNrWatchedLists::g_overflowCount.load(std::memory_order_acquire),
                 DlssNrWatchedLists::g_overflowPeak.load(std::memory_order_relaxed));
        // R721 observes only actual preset differences at this render boundary.
        // Retirement and every real GPU owner below are untouched.
        ParkNrFeature(g_nr.feature);
        g_nr.featurePendingSubmission = false;
        g_nr.featureCreateUse.reset();

        for (unsigned int i = 1; i < DlssNr::MaxPassCount; ++i)
        {
            ParkNrFeature(g_nr.passFeature[i]);
            g_nr.passNeedsReset[i] = false;
            g_nr.passCreateFailed[i] = false;
            g_nr.passPendingSubmission[i] = false;
            g_nr.passCreateUse[i].reset();
        }

        // Resolution and seam changes invalidate the scratch state. Tuning does not, and throwing
        // resources away for it would mean a reallocation every time a slider moves.
        if (resolutionChanged || placementChanged)
        {
            ParkNrResource(g_nr.output);
            ParkNrResource(g_nr.passScratch);
            ParkNrResource(g_nr.layerLookScratch);
            g_nr.layerLookScratchFailed = false;
            ParkNrResource(g_nr.passClampScratch);
            ParkNrResource(g_nr.passClampScratch2);
            ParkNrResource(g_nr.colorCopy);
            ParkNrResource(g_nr.hdrCopy);
            ParkNrResource(g_nr.colorSmall);
            ParkNrResource(g_nr.outputNative);
            ParkNrResource(g_nr.activeColor);
            ParkNrResource(g_nr.lutScratch);
            g_nr.passScratchFailed = false;
            g_nr.passClampScratchFailed = false;
            g_nr.passClampScratch2Failed = false;
            g_nr.lutScratchFailed = false;
        }
    }

    // A slider can request another model while the previous generation still owns
    // GPU memory. Drain its actual submission fences without blocking the game or
    // allocating a second model. Also retire reuse history with the old surfaces.
    if (g_nr.feature == nullptr && !g_nrGpuWork.Empty())
    {
        DetailReuse::ParkAll();
        TickNrRetired();
        if (!g_nrGpuWork.Empty())
        {
            ReportSkipOnce("waiting for the previous NR generation to finish before rebuilding");
            device->Release();
            return;
        }
    }
    // keepFormat was selected before ReserveFrame, so the admitted descriptor is the one allocated here.
    // With a UAV the resolve reads this as its original; without one it reads the game's own texture
    // (OriginalIsGameColour) and writes hdrCopy for an exact-format copy back onto the game colour.

    if (g_nr.hdrCopy != nullptr && g_nr.hdrCopy->GetDesc().Format != keepFormat)
        ParkNrResource(g_nr.hdrCopy);

    // Retire the old generation before admitting this list's first NR use.
    // Registering it earlier makes an unused new recording a dependency of the
    // old model, delaying rebuild until this source slot rotates and resets.
    DlssNrGpuLifetime::Use recording;
    const auto beginRecording = [&] {
        // Feature creation can be the only GPU work recorded on a warm-up frame.
        ResTrack_Dx12::HookLateNrQueue(device);
        recording = NrRecording(device, cmdList);
        if (!recording)
        {
            ReportSkipOnce("GPU completion tracking is unavailable or full");
            return false;
        }
        std::erase_if(g_modelRecordings, [](const auto& previous) { return previous->Complete(); });
        if (std::find(g_modelRecordings.begin(), g_modelRecordings.end(), recording) == g_modelRecordings.end())
            g_modelRecordings.push_back(recording);
        if (cfg.DlssNrProxyProbe.value_or_default())
            ProbeProxyDispatch(cmdList);
        return true;
    };

    if (g_nr.output == nullptr)
    {
        g_nr.output = CreateScratch(device, modelFormat, modelWidth, modelHeight);
        g_nr.colorCopy = CreateScratch(device, proxyFormat, width, height);
        g_nr.workWidth = modelWidth;
        g_nr.workHeight = modelHeight;
    }

    g_nr.layerPlan = layerPlan;
    auto& layerWorkspace = g_nr.layerSlots[layerSlot];
    for (unsigned pass = 0; pass < requestedPasses && layerPlan.conversions; ++pass)
    {
        const auto extent = layerPlan.custom[pass];
        if (!extent.width || layerPlan.owner[pass] != pass) continue;
        auto& pair = layerWorkspace.surfaces[pass];
        if (!pair.input && !layerWorkspace.failed) pair.input = CreateScratch(device, modelFormat, extent.width, extent.height);
        if (!pair.answer && !layerWorkspace.failed) pair.answer = CreateScratch(device, modelFormat, extent.width, extent.height);
        if (!pair.input || !pair.answer)
        {
            layerWorkspace.failed = true;
            g_nr.reset = true;
            ReportSkipOnce("could not allocate per-layer resolution surfaces; reduce the layer size");
            device->Release();
            return;
        }
    }

    if (g_nr.hdrCopy == nullptr)
        g_nr.hdrCopy = CreateScratch(device, keepFormat, width, height);

    // The crop copies both ways across the game boundary: keep its exact channel order, and retire
    // only this allocation on an RGBA8/BGRA8 swap. ReserveFrame accounts for old and replacement.
    if (g_nr.activeColor != nullptr && g_nr.activeColor->GetDesc().Format != desc.Format)
        ParkNrResource(g_nr.activeColor);

    if (cropColor && g_nr.activeColor == nullptr)
        g_nr.activeColor = CreateScratch(device, desc.Format, width, height);
    if (cropColor && g_nr.activeColor == nullptr)
    {
        g_nr.failed = true;
        g_nr.reason = "the pre-SR active colour staging texture could not be allocated";
        LOG_ERROR("DLSS-NR unavailable: {}", g_nr.reason);
        device->Release();
        return;
    }

    if (requestedPasses == 1)
    {
        // Reclaim the extra raster and clear its failure latch. Raising the count later gets one fresh
        // allocation attempt; holding a failing allocation at two must not retry it every frame.
        ParkNrResource(g_nr.passScratch);
        g_nr.passScratchFailed = false;
        ParkNrResource(g_nr.passClampScratch);
        g_nr.passClampScratchFailed = false;
        ParkNrResource(g_nr.passClampScratch2);
        g_nr.passClampScratch2Failed = false;
    }
    else if (g_nr.passScratch == nullptr && !g_nr.passScratchFailed)
    {
        g_nr.passScratch = CreateScratch(device, modelFormat, modelWidth, modelHeight);
        g_nr.passScratchFailed = g_nr.passScratch == nullptr;

        if (g_nr.passScratchFailed)
            LOG_ERROR("DLSS-NR: could not allocate the model-output ping-pong; extra passes are disabled");
    }

    if (requestedPasses > 1 && g_nr.passClampScratch == nullptr && !g_nr.passClampScratchFailed)
    {
        g_nr.passClampScratch = CreateScratch(device, modelFormat, modelWidth, modelHeight);
        g_nr.passClampScratchFailed = g_nr.passClampScratch == nullptr;

        if (g_nr.passClampScratchFailed)
            LOG_ERROR("DLSS-NR: could not allocate the interpass clamp target; extra passes are disabled");
    }

    // A second clamp target, ping-ponging with the one above exactly like output/passScratch ping-pong
    // model answers: the clamp step reads the previous boundary's clamped proxy as well as writing the
    // next one, so with only one buffer the second boundary would alias its own read and write. Only
    // the second boundary (Passes=3, not Passes=2) ever reaches it -- gated on > 2, not > 1 like
    // passClampScratch, so a Passes=2 configuration doesn't permanently carry a full working-resolution
    // texture it structurally can never use. A failure here doesn't disable multipass outright, only
    // caps the chain one pass short at that second boundary (the pass loop's own null-target check).
    if (requestedPasses > 2 && g_nr.passClampScratch2 == nullptr && !g_nr.passClampScratch2Failed)
    {
        g_nr.passClampScratch2 = CreateScratch(device, modelFormat, modelWidth, modelHeight);
        g_nr.passClampScratch2Failed = g_nr.passClampScratch2 == nullptr;

        if (g_nr.passClampScratch2Failed)
            LOG_ERROR("DLSS-NR: could not allocate the second interpass clamp target; "
                      "the pass chain will stop one pass short of the third");
    }
    else if (requestedPasses <= 2 && g_nr.passClampScratch2 != nullptr)
    {
        ParkNrResource(g_nr.passClampScratch2);
        g_nr.passClampScratch2Failed = false;
    }

    // Packed, the model input comes from the colour pack instead, straight from the full-size proxy.
    // Replace keeps the ordinary reduced picture (below or above 100%) as the reference for the unpack.
    //
    // colorSmall is made at the ordinary size, which can move while the packed size (all resolutionChanged sees under
    // compression) stays, so its own size is checked: the downsample would write past a smaller one and the unpack would
    // read zeros there.
    if (g_nr.colorSmall != nullptr)
    {
        const D3D12_RESOURCE_DESC smallDesc = g_nr.colorSmall->GetDesc();

        if (DlssNr::SizeStale((unsigned) smallDesc.Width, smallDesc.Height, workWidth, workHeight))
            ParkNrResource(g_nr.colorSmall);
    }

    if (spatial && !replaceCorrection)
        ParkNrResource(g_nr.colorSmall);
    else if (reduced && g_nr.colorSmall == nullptr)
        g_nr.colorSmall = CreateScratch(device, proxyFormat, workWidth, workHeight);

    // The up/down-leg target is native (the answer is brought back to frame size before the
    // resolve) -- shared by both the supersampling down-leg (> 1) and the reduced up-leg (< 1),
    // mutually exclusive per frame.
    // Packed and supersampling, the pair is averaged into Compress screen edges' own native pair instead.
    if (workScale != 1.0f && !(spatial && workScale > 1.0f) && g_nr.outputNative == nullptr)
        g_nr.outputNative = CreateScratch(device, proxyFormat, width, height);

    if (g_nr.meter == nullptr)
    {
        g_nr.meter = CreateScratch(device, DXGI_FORMAT_R32_FLOAT, kDlssNrMeterGrid, kDlssNrMeterGrid);

        D3D12_HEAP_PROPERTIES readback {};
        readback.Type = D3D12_HEAP_TYPE_READBACK;

        D3D12_RESOURCE_DESC bufferDesc {};
        bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufferDesc.Width = kMeterBytes;
        bufferDesc.Height = 1;
        bufferDesc.DepthOrArraySize = 1;
        bufferDesc.MipLevels = 1;
        bufferDesc.Format = DXGI_FORMAT_UNKNOWN;
        bufferDesc.SampleDesc.Count = 1;
        bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        for (auto& rb : g_nr.meterReadback)
        {
            if (FAILED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       IID_PPV_ARGS(&rb))))
            {
                rb = nullptr;
                LOG_WARN("DLSS-NR: the white point meter could not allocate its readback; falling back "
                         "to the paper white slider");
            }
        }

        // The frame statistics diagnostic's own pair, so it never shares a buffer with the exposure ring.
        for (ID3D12Resource** rb : { &g_nr.diagGridReadback, &g_nr.diagExposureReadback, &g_nr.diagProxyReadback })
        {
            if (FAILED(device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       IID_PPV_ARGS(rb))))
                *rb = nullptr;
        }

        if (g_nr.meter != nullptr)
            LOG_INFO("DLSS-NR: white point meter up, {}x{} tiles", kDlssNrMeterGrid, kDlssNrMeterGrid);
    }

    if (g_nr.autoExposure == nullptr)
    {
        g_nr.autoExposure = CreateScratch(device, DXGI_FORMAT_R32_FLOAT, 1, 1);
        g_nr.autoExposureReadable = false;

        if (g_nr.autoExposure != nullptr)
            LOG_INFO("DLSS-NR: GPU automatic exposure is available");
        else
            LOG_WARN("DLSS-NR: could not allocate the automatic exposure texture");

        // A new texture holds nothing to ease from.
        g_nr.autoExposureAdapter.Invalidate();
    }

    // Tried once per device: a failure is not retried (and logged) every frame.
    if (g_nr.autoExposureRaw == nullptr && !g_nr.autoExposureRawFailed)
    {
        g_nr.autoExposureRaw = CreateScratch(device, DXGI_FORMAT_R32_FLOAT, 1, 1);
        g_nr.autoExposureRawFailed = g_nr.autoExposureRaw == nullptr;

        if (g_nr.autoExposureRawFailed)
            LOG_WARN("DLSS-NR: could not allocate the eye adaptation texture; Automatic follows every frame at once");
    }

    if (wantsNvfp4)
        DlssNr::Nvfp4::Configure(true, CustomModelAssetRoot());
    if (proxyBackend && wantsNvfp4)
    {
        DlssNr::Nvfp4::Refuse("NVFP4 requires the NGX D3D12 path; the driver proxy cannot select these models");
        device->Release();
        return;
    }

    if (g_nr.feature == nullptr && g_nr.output != nullptr && g_nr.colorCopy != nullptr &&
        g_nr.hdrCopy != nullptr)
    {
        auto snippet = FindSelectedModel();

        if (!snippet.has_value())
        {
            g_nr.failed = true;
            g_nr.reason = "nvngx_dlssnr.dll was not found beside OptiScaler or the game";
            LOG_ERROR("DLSS-NR unavailable: {}", g_nr.reason);
            device->Release();
            return;
        }

        SetExtras(cfg, nullptr, nullptr, 0, 0, 0, 0);
        const auto tuning = PassTuning(cfg, 0);
        DlssNr::ModelScalars::Invalidate(DlssNr::ModelScalars::Consumer::Dx12);
        const auto createPreset = DlssNr::Models::RuntimePreset(PassPreset(cfg, 0));
        if (!beginRecording())
        {
            device->Release();
            return;
        }
        g_nr.feature =
            g_nr.create(snippet->wstring().c_str(), State::Instance().NVNGX_ApplicationDataPath.c_str(),
                        device, cmdList, g_nr.capabilityParams, layerPlan.For(0, grid).width, layerPlan.For(0, grid).height,
                        (int) createPreset,
                        tuning.intensity, (int) PassStyle(cfg, 0),
                        tuning.structure, tuning.tone, tuning.skin,
                        tuning.autoMask ? 1 : 0,
                        // UI correction at the model's own default: with no UI layer fed to it there
                        // is nothing for it to correct.
                        1);


        if (g_nr.feature == nullptr)
        {
            g_nr.featurePendingSubmission = false;
            g_nr.featureCreateUse.reset();
            g_nr.failed = true;
            g_nr.reason = "the model would not initialise";
            if (g_nr.lastModelError && *g_nr.lastModelError())
            {
                g_nr.modelError = g_nr.lastModelError();
                g_nr.reason = g_nr.modelError.c_str();
            }
            const auto initResult = (unsigned int) (g_nr.lastInit != nullptr ? *g_nr.lastInit : 0);
            const auto createResult = (unsigned int) (g_nr.lastCreate != nullptr ? *g_nr.lastCreate : 0);

            // Cast before formatting. These are ints, and "0x{:X}" on a negative int prints
            // 0x-452FFFFF, which no one can decode back to 0xBAD00001.
            LOG_ERROR("DLSS-NR create failed: init 0x{:X} ({}), create 0x{:X} ({})", initResult,
                      NgxResultName(initResult), createResult, NgxResultName(createResult));
            device->Release();
            return;
        }

        g_nr.width = width;
        g_nr.height = height;
        g_nr.beforeUpscale = frame.BeforeUpscale;
        g_nr.rayReconstruction = frame.RayReconstruction;
        g_nr.reset = true;
        g_nr.featurePendingSubmission = true;
        g_nr.featureCreateUse = recording;
        g_nr.featureCreateEpoch = frame.SubmissionEpoch;
        g_nr.firstModelIdentityPending[0] = true;
        g_nr.firstLayerPhasePending[0] = true;
        DlssNr::ModelScalars::Observe(DlssNr::ModelScalars::Consumer::Dx12,
                                      g_nr.isPort ? nullptr : g_nr.forwarder, snippet->wstring().c_str());
        LOG_INFO("DLSS-NR live model scalars: {}",
                 DlssNr::ModelScalars::Live(DlssNr::ModelScalars::Consumer::Dx12));
        RecordBuiltPrimaryTuning(cfg);
        LOG_INFO("DLSS-NR model feature created from {}; creation_identity=[{}]", snippet->string(),
                 NrRecordingLogIdentity(recording, nativeInputObservation, g_nr.feature, g_nr.featureCreateEpoch));
        LOG_INFO("DLSS-NR running {}: target {}x{}, model input {}x{} (main network {}x{}), guides {}x{} "
                 "(preset {}, intensity {}, style {}, build epoch {})",
                 frame.RayReconstruction ? (frame.BeforeUpscale ? "before RR+SR" : "after RR+SR") :
                     (frame.BeforeUpscale ? "before SR" : "after SR"),
                 width, height, layerPlan.For(0, grid).width, layerPlan.For(0, grid).height,
                 (layerPlan.For(0, grid).width + 1) / 2, (layerPlan.For(0, grid).height + 1) / 2,
                 guideWidth, guideHeight, g_nr.builtPreset[0], g_nr.builtIntensity, g_nr.builtStyle[0],
                 frame.SubmissionEpoch);

        // Creating and evaluating a feature in the same command list is the dice-roll that hung the
        // GPU (every crash died on a creation frame). The creation goes through the game's own submit
        // first; the first evaluate happens next frame. One frame without the model is invisible.
        device->Release();
        return;
    }

    if (g_nr.feature == nullptr)
    {
        device->Release();
        return;
    }

    // Producer epochs can change without submitting the list that created this feature.
    // Require the actual creation recording's GPU completion, even across producer/queue changes.
    if (g_nr.featurePendingSubmission)
    {
        if (g_nr.featureCreateUse && g_nr.featureCreateUse->discarded)
        {
            ParkNrFeature(g_nr.feature);
            g_nr.featurePendingSubmission = false;
            g_nr.featureCreateUse.reset();
            device->Release();
            return;
        }
        if (!DlssNrGpuLifetime::CreationReady(g_nr.featureCreateUse))
        {
            device->Release();
            return;
        }

        g_nr.featurePendingSubmission = false;

        const auto creationIdentity = NrRecordingLogIdentity(g_nr.featureCreateUse, nullptr,
                                                             g_nr.feature, g_nr.featureCreateEpoch);
        g_nr.featureCreateUse.reset();
        LOG_INFO("DLSS-NR: primary feature ready after submitted epoch {}; creation_gpu_complete=true creation_identity=[{}]",
                 g_nr.featureCreateEpoch, creationIdentity);
    }

    // Park no-longer-requested feature histories immediately (their actual release remains deferred),
    // and clear their failure latch so a later 1 -> N change is a deliberate retry.
    for (unsigned int pass = 1; pass < DlssNr::MaxPassCount; ++pass)
    {
        if (pass >= requestedPasses)
        {
            ParkNrFeature(g_nr.passFeature[pass]);
            g_nr.passNeedsReset[pass] = false;
            g_nr.passCreateFailed[pass] = false;
            g_nr.passPendingSubmission[pass] = false;
            g_nr.passCreateUse[pass].reset();
        }
    }

    // Every requested layer must have completed its own creation recording.
    for (unsigned int pass = 1; pass < requestedPasses; ++pass)
    {
        if (!g_nr.passPendingSubmission[pass])
            continue;

        if (g_nr.passCreateUse[pass] && g_nr.passCreateUse[pass]->discarded)
        {
            ParkNrFeature(g_nr.passFeature[pass]);
            g_nr.passPendingSubmission[pass] = false;
            g_nr.passCreateUse[pass].reset();
            device->Release();
            return;
        }
        if (!DlssNrGpuLifetime::CreationReady(g_nr.passCreateUse[pass]))
        {
            device->Release();
            return;
        }

        g_nr.passPendingSubmission[pass] = false;

        const auto creationIdentity = NrRecordingLogIdentity(g_nr.passCreateUse[pass], nullptr,
                                                             g_nr.passFeature[pass], g_nr.passCreateEpoch[pass]);
        g_nr.passCreateUse[pass].reset();
        LOG_INFO("DLSS-NR: feature for pass {} ready after submitted epoch {}; creation_gpu_complete=true creation_identity=[{}]", pass + 1,
                 g_nr.passCreateEpoch[pass], creationIdentity);
    }

    if (!beginRecording())
    {
        device->Release();
        return;
    }

    // Build at most one missing extra feature on this invocation and evaluate nothing afterwards.
    // NGX feature creation records work on the supplied command list; evaluating that feature before
    // the list has been submitted is the creation-frame GPU hang that caused the old multi-pass path
    // to be removed. A new feature therefore gets an entire build-only frame and starts next time.
    // Also gated on the first clamp scratch buffer: without it there is nowhere to land an
    // intermediate pass's raw answer before handing it to the next pass, so no extra pass may become
    // active. Not gated on passClampScratch2 here -- a 2-pass chain (one boundary) never touches it;
    // if it failed to allocate, the pass loop itself degrades gracefully at the second boundary
    // instead of disabling multipass outright (see the clamp dispatch's own null check).
    if (g_nr.passScratch != nullptr && g_nr.passClampScratch != nullptr)
    {
        for (unsigned int pass = 1; pass < requestedPasses; ++pass)
        {
            if (g_nr.passFeature[pass] != nullptr)
                continue;

            if (g_nr.passCreateFailed[pass])
                break;

            auto snippet = FindSelectedModel();

            if (!snippet.has_value())
            {
                g_nr.passCreateFailed[pass] = true;
                LOG_ERROR("DLSS-NR: pass {} feature not built because {} disappeared",
                          pass + 1, SelectedModelFile());
            }
            else
            {
                SetExtras(cfg, nullptr, nullptr, 0, 0, 0, 0);
                const auto tuning = PassTuning(cfg, pass);
                const auto createPreset = DlssNr::Models::RuntimePreset(PassPreset(cfg, pass));
                g_nr.passFeature[pass] = g_nr.create(
                    snippet->wstring().c_str(), State::Instance().NVNGX_ApplicationDataPath.c_str(),
                    device, cmdList, g_nr.capabilityParams, layerPlan.For(pass, grid).width, layerPlan.For(pass, grid).height,
                    (int) createPreset, tuning.intensity,
                    (int) PassStyle(cfg, pass),
                    tuning.structure, tuning.tone, tuning.skin,
                    tuning.autoMask ? 1 : 0, 1);


                if (g_nr.passFeature[pass] != nullptr)
                {
                    g_nr.builtPreset[pass] = PassPreset(cfg, pass);
                    g_nr.builtPassTuning[pass] = tuning;
                    g_nr.builtStyle[pass] = PassStyle(cfg, pass);
                    g_nr.passNeedsReset[pass] = true;
                    g_nr.passPendingSubmission[pass] = true;
                    g_nr.passCreateUse[pass] = recording;
                    g_nr.passCreateEpoch[pass] = frame.SubmissionEpoch;
                    g_nr.firstModelIdentityPending[pass] = true;
                    g_nr.firstLayerPhasePending[pass] = true;
                    LOG_INFO("DLSS-NR: feature for pass {} built at {}x{} with preset {}, style {} at epoch {}; "
                             "waiting for submission; creation_identity=[{}]",
                             pass + 1, layerPlan.For(pass, grid).width, layerPlan.For(pass, grid).height, g_nr.builtPreset[pass], g_nr.builtStyle[pass],
                             frame.SubmissionEpoch, NrRecordingLogIdentity(recording, nativeInputObservation,
                                 g_nr.passFeature[pass], g_nr.passCreateEpoch[pass]));
                }
                else
                {
                    g_nr.passPendingSubmission[pass] = false;
                    g_nr.passCreateUse[pass].reset();
                    g_nr.passCreateFailed[pass] = true;
                    LOG_ERROR("DLSS-NR: feature for pass {} failed to build; using {} ready pass(es)",
                              pass + 1, pass);
                }
            }

            device->Release();
            return;
        }
    }

    // Count only a contiguous set of ready, separate feature histories. A failed extra creation never
    // falls back to reusing the main feature: that tells one temporal model several frames elapsed in
    // one game frame and makes its history fight the later layers.
    unsigned int effectivePasses = 1;
    if (g_nr.passScratch != nullptr && g_nr.passClampScratch != nullptr)
    {
        for (unsigned int pass = 1; pass < requestedPasses; ++pass)
        {
            if (g_nr.passFeature[pass] == nullptr || g_nr.passPendingSubmission[pass])
                break;
            ++effectivePasses;
        }
    }

    // Reject incomplete NVFP4 before colour, guide or timer state changes. The ordinary
    // model's ready-prefix behavior is unchanged; a full-model request cannot use it.
    if (effectivePasses != requestedPasses && (layerPlan.conversions || DlssNr::Profiles::WantsFullModel(cfg, requestedPasses)))
    {
        device->Release();
        return;
    }

    const bool calibrationWanted = CalibrationWanted();
    // Tune can pin the white point later in this frame and use only layer 0.
    bool needsLayerLookScratch = calibrationWanted && layerLookProfiles[0].enabled;
    for (unsigned pass = 0; pass < effectivePasses && !needsLayerLookScratch; ++pass)
    {
        const bool hasClamp = ((pass & 1u) == 0 ? g_nr.passClampScratch : g_nr.passClampScratch2) != nullptr;
        if (layerLookProfiles[pass].enabled && (!canFuseLookFeedback || pass + 1 == effectivePasses || !hasClamp))
            needsLayerLookScratch = true;
    }
    if (g_nr.layerLookScratch)
    {
        const auto lookDesc = g_nr.layerLookScratch->GetDesc();
        if (!needsLayerLookScratch || lookDesc.Width != modelWidth || lookDesc.Height != modelHeight ||
            lookDesc.Format != modelFormat)
            ParkNrResource(g_nr.layerLookScratch);
    }
    if (!needsLayerLookScratch) g_nr.layerLookScratchFailed = false;
    if (needsLayerLookScratch && !g_nr.layerLookScratch && !g_nr.layerLookScratchFailed)
    {
        g_nr.layerLookScratch = CreateScratch(device, modelFormat, modelWidth, modelHeight);
        g_nr.layerLookScratchFailed = !g_nr.layerLookScratch;
    }
    if (needsLayerLookScratch && !g_nr.layerLookScratch)
    {
        ReportSkipOnce("enabled layer Look scratch unavailable; refusing an incomplete layer chain");
        device->Release();
        return;
    }

    // The upscaler has just written this, so it is a UAV. The model needs it readable.
    // Whether the buffer the upscaler just wrote is linear HDR or an already tone-mapped picture is not
    // something to assume: the game says so, in the flags it created its own DLSS feature with. Running
    // the colour transform over a frame that has already been through a tonemapper is pure damage, and
    // skipping it on one that has not leaves the model reading ordinary values as enormously bright.
    // EvaluateInternal has already combined the game's HDR flag with the authoritative output format.
    // That authority matters before SR: Color and Output may use different surface formats while still
    // representing the same frame colour space.
    const bool isHdrBuffer = frame.ColourIsLinearHdr;

    static bool reportedHdr = false;
    static bool reportedHdrValue = false;
    static bool reportedBefore = false;
    static uint32_t reportedEncoding = 0;
    static bool reportedForced = false;
    static bool reportedFlagKnown = true;

    if (!reportedHdr || reportedHdrValue != isHdrBuffer || reportedBefore != frame.BeforeUpscale ||
        reportedEncoding != frame.ColourEncoding || reportedForced != frame.ColourEncodingForced ||
        reportedFlagKnown != frame.ColourEncodingFlagKnown)
    {
        reportedHdr = true;
        reportedHdrValue = isHdrBuffer;
        reportedBefore = frame.BeforeUpscale;
        reportedEncoding = frame.ColourEncoding;
        reportedForced = frame.ColourEncodingForced;
        reportedFlagKnown = frame.ColourEncodingFlagKnown;
        if (!frame.ColourEncodingForced)
            LOG_INFO("DLSS-NR {} SR: automatic colour uses {}, SR HDR flag declared={}, colour transform {}",
                     frame.BeforeUpscale ? "before" : "after",
                     !frame.ColourEncodingFlagKnown ? "source signal, transfer unknown" :
                         isHdrBuffer ? "linear HDR" : "already tone-mapped",
                     frame.ColourEncodingFlagKnown,
                     isHdrBuffer ? "on" : "off");
        else
            LOG_INFO("DLSS-NR {} SR: colour encoding forced to {}, so the colour transform is {}",
                     frame.BeforeUpscale ? "before" : "after",
                     DlssNrColourEncoding::Name((DlssNrColourEncoding::Encoding) frame.ColourEncoding),
                     isHdrBuffer ? "on" : "off");
    }

    const bool haveCodec = IsInit();

    if (!haveCodec)
    {
        g_nr.failed = true;
        g_nr.reason = "the colour codec would not compile";
        LOG_ERROR("DLSS-NR unavailable: {}", g_nr.reason);
        device->Release();
        return;
    }

    // What the upscaler produces is linear HDR with an open-ended range; the model was trained on
    // finished, sRGB-encoded frames. The white point is what maps one to the other, and it is a property
    // of the game's exposure rather than a number worth asking anyone to guess: measured means of 0.065,
    // 1.8 and 185 have all been seen in this one game.
    ++g_frames;
    TickNrRetired();
    CheckCaptureTrigger();

    if (g_captureWriteAtFrame != 0 && g_frames >= g_captureWriteAtFrame)
    {
        g_captureWriteAtFrame = 0;
        const auto captureDir = Util::DllPath().remove_filename() / "dlssnr-capture";
        const auto written = g_capture.write(captureDir);

        if (!written.empty())
            LOG_INFO("DLSS-NR wrote matched before/after frames to {}", written);
    }

    // Paper white, and nothing else. The frame is divided by this and encoded, and the soft knee
    // above 0.75 takes whatever is left over.
    //
    // It used to be divided by a white point measured from the frame -- around 3 in Cyberpunk -- which
    // was right for the old composition, where the encode had to be inverted and highlights therefore
    // had to survive it. Under the composition this now uses it is actively wrong twice over: the
    // model is handed a picture three times darker than it should see, and the highlight branch is
    // defeated. That branch hands back `originalLuma - proxyLuma`, the headroom the proxy could not
    // represent -- it exists precisely because the proxy is meant to clip. Normalising the highlights
    // away first leaves it nothing to give back.

    if (g_gpuTime == nullptr)
        g_gpuTime = std::make_unique<DlssNrGpuTime>(device, "total", true);

    if (g_ngxTime == nullptr)
        g_ngxTime = std::make_unique<DlssNrGpuTime>(device, "model");

    if (g_gpuTime != nullptr)
        g_gpuTime->Start(cmdList, recording, State::Instance().frameCount, frame.SubmissionEpoch, g_frames,
            GpuTimeline::Enabled() ? ReflexHooks::lastMarkerFrameId(RENDERSUBMIT_START) : 0);

    if (separateInput)
    {
        const auto input = NrPresentation::PrepareColourInput(cmdList, colour,
            (D3D12_RESOURCE_STATES)frame.InputArrivalState, output, outputArrival,
            cfg.DlssNrHoldFrame.value_or_default() || !cfg.DlssNrLutFile.value_or_default().empty());
        if (!input.resource)
        {
            if (g_gpuTime) g_gpuTime->End(cmdList);
            ReportSkipOnce("the distinct colour input could not be prepared");
            device->Release();
            return;
        }
        target = input.resource;
        targetState = input.state;
    }
    const bool readOnlyInput = target != output;

    // Copy just the live image, not the stale right/bottom margins. Do this only after model
    // creation/pending-submission early returns, and inside the measured GPU interval. The compact
    // texture lets every existing codec/compare/hold/capture path use unmodified pixel coordinates.
    ID3D12Resource* const gameColor = output;
    if (cropColor)
    {
        TransitionTarget(D3D12_RESOURCE_STATE_COPY_SOURCE);
        Barrier(cmdList, g_nr.activeColor, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_COPY_DEST);
        DlssNr::CopyActiveColor(cmdList, g_nr.activeColor, gameColor, *active);
        TransitionTarget(outputArrival);
        Barrier(cmdList, g_nr.activeColor, D3D12_RESOURCE_STATE_COPY_DEST,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        target = g_nr.activeColor;
        targetState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }

    const auto RecordColorWrite = [&](ID3D12Resource* destination)
    {
        if (frame.ColourRecording && destination == output) frame.ColourRecording->Write();
    };
    const auto FinishColor = [&](bool copyBack)
    {
        if (cropColor)
        {
            if (copyBack)
            {
                TransitionTarget(D3D12_RESOURCE_STATE_COPY_SOURCE);
                Barrier(cmdList, gameColor, outputArrival, D3D12_RESOURCE_STATE_COPY_DEST);
                DlssNr::CopyActiveColor(cmdList, gameColor, target, *active);
                RecordColorWrite(gameColor);
                Barrier(cmdList, gameColor, D3D12_RESOURCE_STATE_COPY_DEST, outputArrival);
            }
            TransitionTarget(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        else
        {
            TransitionTarget(outputArrival);
        }
    };

    // Fetch the game's exposure, where the game supplies one and the user asked for it.
    //
    // This used to measure the white point off the frame as well, over a 64x64 grid of tile
    // luminances. That is gone: the pass writes the frame it was measuring, so the divisor chased its
    // own output -- one Enshrouded session walked it from 0.010 to 97.910, and toggling NR at a fixed
    // spot read 41.31 off against 0.46 on. What remains dispatches a single thread to copy the game's
    // 1x1 exposure texture into tile 0. That is a courier, not a measurement, and cannot feed back.
    // Gated on the source the menu actually writes. This read the retired WhitePointFromExposure
    // flag while consumption keyed on WhitePointSource == 1, so choosing "the game's own exposure"
    // never dispatched the meter and the white point silently fell back to the slider.
    //
    // The ring carries the game's exposure or the automatic one, and a slot written for one source must
    // never be read as the other's, so a change of source starts it over.
    const uint32_t whitePointSource = cfg.DlssNrWhitePointSource.value_or_default();

    if (whitePointSource != g_nr.exposureReadbackSource)
    {
        InvalidateExposureMeter();
        g_nr.exposureReadbackSource = whitePointSource;
    }

    const bool exposureSettingOn = whitePointSource == 1;

    // Nothing held from before the option was switched off may survive switching it back on. See
    // InvalidateExposureMeter for what froze and why it read as a colour cast.
    if (exposureSettingOn && !g_nr.exposureSettingWasOn)
    {
        InvalidateExposureMeter();
        LOG_INFO("DLSS-NR exposure: option switched on, held reading discarded");
    }

    g_nr.exposureSettingWasOn = exposureSettingOn;

    const bool wantExposure = exposureSettingOn && frame.ExposureTexture != nullptr;

    if (g_nr.meter != nullptr && wantExposure)
    {
        DlssNrConstants meterParams {};
        meterParams.Mode = DlssNrMode_Meter;

        // One pixel. Only tile (0,0) is read back, and it is a courier: the shader copies the game's
        // exposure into it rather than averaging tile pixels, which is what MeterCopiesExposure asks for.
        meterParams.Width = 1;
        meterParams.Height = 1;
        meterParams.MeterCopiesExposure = 1;

        const D3D12_RESOURCE_STATES priorTargetState = targetState;
        TransitionTarget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        DispatchPass(cmdList, meterParams, target, nullptr, nullptr,
                     (ID3D12Resource*) frame.ExposureTexture, nullptr, g_nr.meter, nullptr);
        TransitionTarget(priorTargetState);

        CopyMeterToReadback(cmdList, device, true);
        ConsumeMeterReadback();
    }

    // Automatic exposure (source 3). Meter the linear HDR frame on the GPU, reduce the 4096 tile means
    // to a 1x1 exposure texture, and let the encode and resolve read it this frame -- no readback
    // wait. Not in finished-picture mode, which keeps its own display white point, and not on a frame
    // the game already tone mapped, where there is no linear scene to meter.
    //
    // The meter reads `target` as it stands before this pass writes anything: the upscaler's fresh
    // output. Nothing this pass writes is measured, which is what the removed statistical meter got
    // wrong.
    bool usingAutoExposure = false;

    // Nor on display light with a pinned white point (forced PQ: its reference white, see ApplyColourEncoding).
    if (whitePointSource == 3 && !frame.FinishedPicture && isHdrBuffer && frame.WhitePointOverride <= 0.0f &&
        g_nr.meter != nullptr && g_nr.autoExposure != nullptr)
    {
        DlssNrConstants meterParams {};
        meterParams.Mode = DlssNrMode_Meter;
        meterParams.Width = kDlssNrMeterGrid;
        meterParams.Height = kDlssNrMeterGrid;
        meterParams.MeterCopiesExposure = 0;
        meterParams.InputEncoding = frame.InputEncoding; // reads the game's frame

        const D3D12_RESOURCE_STATES priorTargetState = targetState;
        TransitionTarget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        DispatchPass(cmdList, meterParams, target, nullptr, nullptr, nullptr, nullptr, g_nr.meter, nullptr);
        TransitionTarget(priorTargetState);

        Barrier(cmdList, g_nr.meter, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (g_nr.autoExposureReadable)
            Barrier(cmdList, g_nr.autoExposure, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        DlssNrConstants autoParams {};
        autoParams.Mode = DlssNrMode_AutoExposure;
        autoParams.Width = 1;
        autoParams.Height = 1;
        autoParams.PreExposure = frame.PreExposure;
        autoParams.ExposureSourceWidth = width;
        autoParams.ExposureSourceHeight = height;
        autoParams.AutoExposureShadowProtection =
            std::clamp(cfg.DlssNrAutoExposureShadowProtection.value_or_default(), 0.0f, 100.0f);
        SetAutoExposureMeter(autoParams, cfg.DlssNrAutoExposureMeter.value_or_default() != DlssNrExposureMeter::kAverage,
                             cfg.DlssNrAutoExposureMeterLowPercent.value_or_default(),
                             cfg.DlssNrAutoExposureMeterHighPercent.value_or_default());

        // Eye adaptation (DlssNr_ExposureAdapt.h): the reading goes to autoExposureRaw and a one-texel pass eases
        // autoExposure toward it. Without that texture or the pass, the meter writes autoExposure itself, as before;
        // the evaluations it does so leave a gap the adapter snaps across.
        const float brighterSeconds = DlssNrExposureAdapt::Seconds(
            cfg.DlssNrAutoExposureAdaptBrighterSeconds.value_or_default(), DlssNrExposureAdapt::kDefaultBrighterSeconds);
        const float darkerSeconds = DlssNrExposureAdapt::Seconds(cfg.DlssNrAutoExposureAdaptDarkerSeconds.value_or_default());
        const bool adapting = (brighterSeconds > 0.0f || darkerSeconds > 0.0f) && g_nr.autoExposureRaw != nullptr &&
                              ExposureAdaptReady();
        g_nr.autoExposureAdapting = adapting;

        DispatchPass(cmdList, autoParams, g_nr.meter, nullptr, nullptr, nullptr, nullptr,
                     adapting ? g_nr.autoExposureRaw : g_nr.autoExposure, nullptr);

        if (adapting)
        {
            Barrier(cmdList, g_nr.autoExposureRaw, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

            // g_frames counts NR evaluations, so one Automatic skipped (another source, finished picture) is a gap;
            // g_nr.reset is the game's cut (and a new feature). NR off counts none: the elapsed time does it.
            const double now =
                std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            const DlssNrExposureAdapt::Step step =
                g_nr.autoExposureAdapter.Next(g_frames, now, brighterSeconds, darkerSeconds, g_nr.reset);

            // Overlays the first fields (dlssnr_exposure_adapt.hlsl): WhitePoint carries the brighter blend, Width the snap, Height the darker blend.
            DlssNrConstants adaptParams {};
            adaptParams.Mode = DlssNrMode_AutoExposure;
            adaptParams.WhitePoint = step.blendBrighter;
            adaptParams.Width = step.snap ? 1u : 0u;
            adaptParams.Height = step.DarkerBits();

            if (!DispatchExposureAdapt(cmdList, adaptParams, g_nr.autoExposureRaw, g_nr.autoExposure))
            {
                g_nr.autoExposureAdapter.Invalidate();
                g_nr.autoExposureAdapting = false;
            }
        }

        Barrier(cmdList, g_nr.meter, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Barrier(cmdList, g_nr.autoExposure, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        g_nr.autoExposureReadable = true;
        usingAutoExposure = true;

        // The game's exposure into the meter's tile (0,0), read back beside Automatic's: the follow-game calibration
        // needs the two from the same frame. The meter's tiles have been reduced already; nothing else reads them now.
        // Same rule as Vulkan: only while following the game's exposure (DlssNr_GameDefaults.h), so nothing is learned
        // while it is off (switching it on later starts learning at that moment).
        const bool pairGameExposure = frame.ExposureTexture != nullptr && DlssNr::FollowGameOn(cfg);

        if (pairGameExposure)
        {
            DlssNrConstants courierParams {};
            courierParams.Mode = DlssNrMode_Meter;
            courierParams.Width = 1;
            courierParams.Height = 1;
            courierParams.MeterCopiesExposure = 1;

            TransitionTarget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            DispatchPass(cmdList, courierParams, target, nullptr, nullptr, (ID3D12Resource*) frame.ExposureTexture,
                         nullptr, g_nr.meter, nullptr);
            TransitionTarget(priorTargetState);
        }

        // The reading rides home beside the eased value, and autoExposureRaw goes back to the UAV state the meter
        // writes it in.
        if (adapting)
            Barrier(cmdList, g_nr.autoExposureRaw, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_COPY_SOURCE);

        CopyAutoExposureToReadback(cmdList, frame.PreExposure, pairGameExposure,
                                   adapting ? g_nr.autoExposureRaw : nullptr);

        if (adapting)
            Barrier(cmdList, g_nr.autoExposureRaw, D3D12_RESOURCE_STATE_COPY_SOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ConsumeMeterReadback();
    }

    // LUT-apply epic (dlssnr-lut-apply), Story 2: grade `target` through a
    // loaded .cube file before the model sees it. Deliberately placed AFTER the crop above and the
    // exposure measurement above that, not right after g_gpuTime->Start where Story 2 originally put
    // it -- that measured the LUT's own graded output as if it were the clean upscaler frame, repeating
    // (from a different angle) the exact mistake the Automatic-exposure meter's own comment above warns
    // about ("nothing this pass writes is measured"). A nonlinear grade shifts apparent scene brightness
    // by a different, content-dependent amount per scene, so the symptom wasn't a fixed bias but
    // exposure needing a different correction shot to shot (found 2026-10-04, user report). Grading
    // here instead means the meter and crop both still see the clean frame, exactly as they did before
    // this epic existed; only the model and everything after it see the grade. Writes back onto
    // `target` itself (via lutScratch and a GPU copy) rather than reassigning the pointer, so codec,
    // model and resolve all still run exactly as they did before the epic existed, LUT loaded or not.
    {
        const std::string lutPath = cfg.DlssNrLutFile.value_or_default();

        if (!lutPath.empty())
        {
            // The graded scratch is copied onto target, not sampled by the resolve: exact game format.
            if (g_nr.lutScratch != nullptr && g_nr.lutScratch->GetDesc().Format != desc.Format)
            {
                ParkNrResource(g_nr.lutScratch);
                g_nr.lutScratchFailed = false;
            }

            // A failed allocation leaves no descriptor; retry only when the exact game format changes.
            if (g_nr.lutScratchFailed && g_nr.lutScratchAttemptFormat != desc.Format)
                g_nr.lutScratchFailed = false;

            if (g_nr.lutScratch == nullptr && !g_nr.lutScratchFailed)
            {
                g_nr.lutScratchAttemptFormat = desc.Format;
                g_nr.lutScratch = CreateScratch(device, desc.Format, width, height);
                g_nr.lutScratchFailed = g_nr.lutScratch == nullptr;

                if (g_nr.lutScratchFailed)
                    LOG_ERROR("DLSS-NR: could not allocate the LUT pass's scratch target; LutFile is ignored");
            }

            if (g_nr.lutScratchFailed)
                DlssNr::ReportLutStatus(true, _lutState.loadedPath, _lutState.lut.size, true,
                                        "could not allocate the LUT pass's scratch target", lutPath,
                                        cfg.DlssNrLutStrength.value_or_default());

            if (g_nr.lutScratch != nullptr)
            {
                const D3D12_RESOURCE_STATES priorTargetState = targetState;
                TransitionTarget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

                const float lutStrength = std::clamp(cfg.DlssNrLutStrength.value_or_default(), 0.0f, 1.0f);
                // The divisor the encode below will use, so a linear HDR frame lands in the LUT's 0-1 domain where the
                // model's own proxy puts it. Not AutoTrimEffective: that is only the Trim on top of the base white point,
                // and a game whose frame is scaled by its exposure (RDR2: paper white ~1700x) would otherwise be seen
                // as ~1000x over white -- the whole picture pinned at the top of the curve.
                const float lutWhitePoint =
                    frame.WhitePointOverride > 0.0f ? frame.WhitePointOverride : ResolveWhitePoint(cfg, isHdrBuffer);
                const bool graded =
                    DispatchLut(cmdList, target, g_nr.lutScratch, width, height, lutStrength, frame.InputEncoding,
                                isHdrBuffer, lutWhitePoint, lutPath);

                DlssNr::ReportLutStatus(true, _lutState.loadedPath, _lutState.lut.size, _lutState.failed,
                                        _lutState.error, _lutState.attemptedPath, lutStrength);

                if (graded)
                {
                    // Copy the graded scratch back onto `target` itself: nothing after this point needs to
                    // know a LUT ran, including the model dispatch ahead, which otherwise has no idea its
                    // own source (`target`) might be aliased to a texture it does not own.
                    TransitionTarget(D3D12_RESOURCE_STATE_COPY_DEST);
                    Barrier(cmdList, g_nr.lutScratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                            D3D12_RESOURCE_STATE_COPY_SOURCE);
                    DlssNr::CopyActiveColor(cmdList, target, g_nr.lutScratch, DlssNr::ColorExtent { width, height });
                    RecordColorWrite(target);
                    Barrier(cmdList, g_nr.lutScratch, D3D12_RESOURCE_STATE_COPY_SOURCE,
                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }

                // Parsed-but-unusable (a malformed file) or the pipeline failed to build takes the same path
                // back: restore exactly the state target was in before this block touched it.
                TransitionTarget(priorTargetState);
            }
        }
        else
        {
            // LutFile was cleared: neither the scratch target nor the uploaded 3D texture (up to ~16 MB for
            // a 128^3 lattice) is reused by anything else, so there is no reason to keep holding either --
            // the same hold-only-while-wanted discipline activeColor's own scratch follows for cropColor.
            // Fixed (Review Pass, 2026-10-04): this used to park only the scratch target, so _lutTexture
            // stayed resident for the rest of the session once any LUT had ever loaded. A no-op once
            // already released/parked.
            ParkNrResource(g_nr.lutScratch);
            ReleaseLutTexture();
            DlssNr::ReportLutStatus(false, "", 0, false, "", "", cfg.DlssNrLutStrength.value_or_default());
        }
    }

    // Automatic follows the game's own exposure when that is on (DlssNr_GameDefaults.h: a known unexposed game or the
    // user's choice), once the calibration has locked and while the game is still supplying its exposure this frame.
    // See DlssNr_FollowGame.h.
    g_nr.followingGame = usingAutoExposure && frame.ExposureTexture != nullptr && DlssNr::FollowGameOn(cfg) &&
                         DlssNrFollowGame::Instance().Locked() && g_nr.autoPairGameExposure > 1e-8f;
    const float exposureBaseScale = g_nr.followingGame ? DlssNrFollowGame::Instance().Scale() : 1.0f;

    // "Tune for this scene" (DlssNr_ExposureCalibrate_Dx12.inl): before the white point is resolved, so a run's
    // pinned white point (CalibrationWhitePoint) reaches the encode and resolve below. While no run is on and the menu
    // is not looking, only a timestamp.
    if (calibrationWanted)
        CalibrationBeginFrame(cfg, device, width, height,
                              CalibrationSituation(cfg, usingAutoExposure, isHdrBuffer, frame.FinishedPicture,
                                                   frame.ExposureTexture != nullptr,
                                                   DlssNrColourEncoding::ShaderConverts(frame.InputEncoding)),
                              CalibrationBase(cfg));
    else
        CalibrationIdleFrame();

    // Frame statistics diagnostic (ini [DlssNr] FrameStats). Every 120th frame: average every tile of the
    // frame NR was handed into the meter grid and queue it for readback, then courier the game's exposure
    // texture (when there is one) into tile 0 and queue that too. Runs whatever the white point source,
    // and after the blocks above have finished with the meter, so it can overwrite anything in it: the
    // next frame's own dispatch writes it all again. The grid is copied out before the courier touches
    // tile 0. Read eight frames later, below, once the white point in force is known.
    if (cfg.DlssNrFrameStats.value_or_default() && g_nr.meter != nullptr && g_nr.diagGridReadback != nullptr &&
        g_nr.diagExposureReadback != nullptr && g_nr.diagQueuedAt == 0 && (g_frames % 120) == 0)
    {
        const D3D12_RESOURCE_STATES priorTargetState = targetState;
        const D3D12_RESOURCE_DESC gameDesc = gameColor->GetDesc();

        DlssNrConstants gridParams {};
        gridParams.Mode = DlssNrMode_Meter;
        gridParams.Width = kDlssNrMeterGrid;
        gridParams.Height = kDlssNrMeterGrid;
        gridParams.MeterCopiesExposure = 0;
        gridParams.InputEncoding = frame.InputEncoding; // reads the game's frame

        TransitionTarget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        DispatchPass(cmdList, gridParams, target, nullptr, nullptr, nullptr, nullptr, g_nr.meter, nullptr);
        TransitionTarget(priorTargetState);
        CopyMeterGridTo(cmdList, g_nr.diagGridReadback);

        if (frame.ExposureTexture != nullptr)
        {
            DlssNrConstants courierParams {};
            courierParams.Mode = DlssNrMode_Meter;
            courierParams.Width = 1;
            courierParams.Height = 1;
            courierParams.MeterCopiesExposure = 1;

            TransitionTarget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            DispatchPass(cmdList, courierParams, target, nullptr, nullptr, (ID3D12Resource*) frame.ExposureTexture,
                         nullptr, g_nr.meter, nullptr);
            TransitionTarget(priorTargetState);
            CopyMeterGridTo(cmdList, g_nr.diagExposureReadback);
        }

        g_nr.diagQueuedAt = g_frames;
        g_nr.diagProxyQueued = false;
        g_nr.diagPassthrough = !isHdrBuffer;
        g_nr.diagFormat = gameDesc.Format;
        g_nr.diagWidth = (unsigned int) gameDesc.Width;
        g_nr.diagHeight = gameDesc.Height;
        g_nr.diagPreExposure = frame.PreExposure;
        g_nr.diagExposureSupplied = frame.ExposureTexture != nullptr;
    }

    g_nr.gamePreExposure = frame.PreExposure;

    float whitePoint = frame.WhitePointOverride > 0.0f ? frame.WhitePointOverride : ResolveWhitePoint(cfg, isHdrBuffer);

    // While Tune for this scene runs, the white point is pinned on the CPU (the base frozen at its start times the
    // step's Trim) and the shader is not asked to recompute it from the live exposure, so the steps differ only by the
    // Trim. The sweep aborts if the live base drifts.
    const float calibrationWhitePoint = CalibrationWhitePoint();
    const bool calibrationPinned = calibrationWhitePoint > 0.0f;
    if (calibrationPinned)
        whitePoint = calibrationWhitePoint;

    if (g_nr.diagQueuedAt != 0 && g_frames >= g_nr.diagQueuedAt + 8)
        ReportFrameStats(whitePoint, whitePointSource);

    // Zero-latency exposure (D3D12, source 1): when the game hands us a live exposure texture, the
    // white point is recomputed in-shader every frame from it (ExposurePreMul / exposure) instead of
    // the 3-4 frame CPU meter readback. whitePoint above still rides along in gWhitePoint as the
    // fallback the shader uses if the live sample is missing or absurd. Bound at t4 (InPrevEdit) below.
    ID3D12Resource* exposureTex = nullptr;
    uint32_t useGameExposure = 0;
    float exposurePreMul = 0.0f;

    if (cfg.DlssNrWhitePointSource.value_or_default() == 1 && frame.ExposureTexture != nullptr &&
        frame.WhitePointOverride <= 0.0f)
    {
        exposureTex = (ID3D12Resource*) frame.ExposureTexture;
        useGameExposure = 1;
        // The Trim no longer rides in here. It goes to the shader in the trim fields, so anchors can
        // move it with the live base white point.
        exposurePreMul = g_nr.gamePreExposure;
    }
    else if (usingAutoExposure)
    {
        // The automatic exposure texture takes the same t4 slot. It does not set UseGameExposure:
        // that flag means the game's own texture, and UseExposureWhitePoint says this one. Following the game, the
        // game's texture is bound in its place and ExposureBaseScale carries the calibration.
        exposureTex = g_nr.followingGame ? (ID3D12Resource*) frame.ExposureTexture : g_nr.autoExposure;
    }

    // Tune for this scene pins the white point for Game exposure too: not recomputed from the game's live texture.
    if (calibrationPinned)
        useGameExposure = 0;

    // Frame hold. Freeze the encode's input so a live setting change re-renders the same frame. This
    // is self-contained on purpose: it copies the output aside on hold-on and copies it BACK over the
    // live output before the encode reads it while held, so the encode's own path and barriers below
    // are untouched and the default (hold off) is byte-identical. See design/frame-hold.md.
    //
    // `target` is UAV here (normalised at entry, restored by the meter block above). The held copy is
    // left in COPY_SOURCE after capture and stays there for every restore.
    {
        const bool hold = cfg.DlssNrHoldFrame.value_or_default();

        if (hold)
        {
            const D3D12_RESOURCE_DESC td = target->GetDesc();
            const bool needCapture = !g_nr.heldActive || g_nr.heldColor == nullptr ||
                                     (unsigned int) td.Width != g_nr.heldWidth ||
                                     td.Height != g_nr.heldHeight || td.Format != g_nr.heldFormat;

            if (needCapture)
            {
                // Hold-on (or the output changed shape under a hold): capture THIS frame, do not
                // restore -- target already holds the frame to freeze, and the pass runs on it.
                if (g_nr.heldColor != nullptr)
                    ParkNrResource(g_nr.heldColor);

                g_nr.heldColor = CreateScratch(device, td.Format, (unsigned int) td.Width, td.Height);

                if (g_nr.heldColor != nullptr)
                {
                    const D3D12_RESOURCE_STATES priorTargetState = targetState;
                    TransitionTarget(D3D12_RESOURCE_STATE_COPY_SOURCE);
                    Barrier(cmdList, g_nr.heldColor, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                            D3D12_RESOURCE_STATE_COPY_DEST);
                    cmdList->CopyResource(g_nr.heldColor, target);
                    Barrier(cmdList, g_nr.heldColor, D3D12_RESOURCE_STATE_COPY_DEST,
                            D3D12_RESOURCE_STATE_COPY_SOURCE);
                    TransitionTarget(priorTargetState);

                    g_nr.heldActive = true;
                    g_nr.heldWidth = (unsigned int) td.Width;
                    g_nr.heldHeight = td.Height;
                    g_nr.heldFormat = td.Format;
                    g_nr.heldWhitePoint = whitePoint;
                }
            }
            else
            {
                // Held: restore the frozen frame onto the live output before the encode reads it.
                const D3D12_RESOURCE_STATES priorTargetState = targetState;
                TransitionTarget(D3D12_RESOURCE_STATE_COPY_DEST);
                cmdList->CopyResource(target, g_nr.heldColor);
                RecordColorWrite(target);
                TransitionTarget(priorTargetState);
            }

            // Suspend white-point measurement while held: use the snapshot so it cannot drift and
            // confound the comparison. (No-op on the capture frame, where the snapshot IS whitePoint.)
            if (g_nr.heldActive)
                whitePoint = g_nr.heldWhitePoint;
        }
        else if (g_nr.heldActive)
        {
            // Released: let go of the frozen frame and resume live input next frame.
            if (g_nr.heldColor != nullptr)
                ParkNrResource(g_nr.heldColor);
            g_nr.heldActive = false;
        }
    }

    DlssNrConstants encodeParams {};
    encodeParams.Mode = DlssNrMode_Encode;
    // A frame that is already display-referred is handed over untouched: the encode becomes a copy and
    // the resolve adds the model's edit back at full scale.
    encodeParams.Passthrough = isHdrBuffer ? 0u : 1u;
    encodeParams.InputEncoding = frame.InputEncoding;
    encodeParams.WhitePoint = whitePoint;
    encodeParams.UseGameExposure = useGameExposure;
    encodeParams.ExposurePreMul = exposurePreMul;
    encodeParams.UseExposureWhitePoint = usingAutoExposure && !calibrationPinned ? 1u : 0u;
    encodeParams.ExposureBaseScale = exposureBaseScale;
    FillExposureConstants(encodeParams, cfg, usingAutoExposure ? 3u : 1u, frame.PreExposure);
    encodeParams.ReversibleMode = cfg.DlssNrReversibleMode.value_or_default();
    // Linear stores the light as it is, and the proxy takes the colour's own format: in 8 or 10 bits that leaves too
    // few codes in the shadows, so they band (DlssNr_ProxyCurve.h). Said once per format per session; the curve runs.
    if (encodeParams.ReversibleMode == DlssNrProxyCurve::kLinear && isHdrBuffer)
    {
        static std::set<DXGI_FORMAT> warnedLinearFormats; // render thread only
        const DXGI_FORMAT proxyFormat = g_nr.colorCopy->GetDesc().Format;
        if (DlssNrProxyCurve::LinearBandsIn(proxyFormat) && warnedLinearFormats.insert(proxyFormat).second)
            LOG_WARN("DLSS-NR Linear curve on a {}-bit buffer ({}): shadows will band",
                     proxyFormat == DXGI_FORMAT_R10G10B10A2_UNORM || proxyFormat == DXGI_FORMAT_R10G10B10A2_TYPELESS ? 10 : 8,
                     (int) proxyFormat);
    }
    // Match only takes effect once a fit exists; until then the table is empty and the shader would
    // read a curve of zeros, so it falls back to the plain proxy.
    encodeParams.Width = width;
    encodeParams.Height = height;

    TransitionTarget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if(frame.CanRecordPreview()) {
        GuideCapture::SampleToken token;
        const bool preview = GuideCapture::TryBeginSample(GuideCapture::Stream::Source,token);
        const bool offline = frame.SourceOutput && frame.NativeBaseIdentityVerified && frame.NativeGuideMetadataKnown &&
            frame.RawSourceMetadata && target == output && depth && motion && GuideCapture::OfflineSampleDue(GuideCapture::Stream::Source);
        if(preview || offline) {
            struct CancelPreview {GuideCapture::SampleToken& token;~CancelPreview(){GuideCapture::CancelSample(token);}} cancel{token};
            GuideCapture::Inputs capture;capture.colour=target;
            capture.colourView=TranslateTypelessFormats(target->GetDesc().Format);
            capture.colourRect={0,0,width,height};capture.independentRecording=true;capture.colourHdr=isHdrBuffer;
            capture.colourState=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            auto stamp=DlssNrGuideObservation::Source(frame);
            stamp.colourChoice="NR pre-encode colour";stamp.tick=GuideDiagnostics::Now();
            stamp.colour=DlssNrGuideObservation::Resource(target,capture.colourRect);
            auto* actual=static_cast<ID3D12GraphicsCommandList*>(DetailReuse::RealTemporalCommands(cmdList));
            bool captured = preview && GuideCapture::TryRecord(token,actual,capture,stamp);
            if (offline)
            {
                capture.depth = depth;
                capture.motion = motion;
                capture.depthRect = {frame.DepthSubrectBaseX,frame.DepthSubrectBaseY,frame.RenderSubrectWidth,frame.RenderSubrectHeight};
                const unsigned mw = frame.MotionVectorsLowResolution ? frame.RenderSubrectWidth : frame.OutputWidth;
                const unsigned mh = frame.MotionVectorsLowResolution ? frame.RenderSubrectHeight : frame.OutputHeight;
                capture.motionRect = {frame.MotionSubrectBaseX,frame.MotionSubrectBaseY,mw,mh};
                capture.motionToUvX = mw ? frame.MvScaleX/mw : 0;
                capture.motionToUvY = mh ? frame.MvScaleY/mh : 0;
                stamp.depth = DlssNrGuideObservation::Resource(depth,capture.depthRect);
                stamp.motion = DlssNrGuideObservation::Resource(motion,capture.motionRect);
                stamp.phaseVerified = false; // Canonical SR colour and raw raster guide rows are distinct domains.
                stamp.colourChoice = "same Evaluate SR output before NR with raw scene guides";
                captured |= GuideCapture::RecordOffline(GuideCapture::Stream::Source,actual,capture,stamp);
            }
            if(captured)DlssNrWatchedLists::Add(actual);
        }
    }
    if (g_gpuTime) g_gpuTime->Mark(cmdList, DlssNrGpuTime::Point::EncodeBegin);
    if (!DispatchPass(cmdList, encodeParams, target, nullptr, nullptr, nullptr, exposureTex,
                      g_nr.colorCopy, g_nr.hdrCopy))
    {
        // Busy descriptors/upload failure recorded no current proxy. Never run
        // the model on the previous source left in persistent scratch textures.
        if (readOnlyInput) TransitionTarget((D3D12_RESOURCE_STATES)frame.InputArrivalState);
        else FinishColor(false);
        g_nr.reset = true;
        ReportSkipOnce("the current colour encode could not be recorded");
        if (g_gpuTime) g_gpuTime->End(cmdList);
        device->Release();
        return;
    }

    if (g_gpuTime) g_gpuTime->Mark(cmdList, DlssNrGpuTime::Point::EncodeEnd);
    if (readOnlyInput)
    {
        // Encode kept the original in hdrCopy. Restore the real source, then
        // resolve only into the private output; no source write or extra copy.
        TransitionTarget((D3D12_RESOURCE_STATES)frame.InputArrivalState);
        target = output;
        targetState = outputArrival;
    }
    if (targetSupportsUav)
        TransitionTarget(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    // The transitions double as the wait for the encode's writes.
    Barrier(cmdList, g_nr.colorCopy, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // Is this frame a cut from the last one (DlssNr_SceneCut.inl)? Judged on the frame the encode just wrote, which is
    // display-referred whatever the game's encoding. With SceneCut=2, Reuse detail reads the answer as its distrust.
    ID3D12Resource* const sceneCutDistrust =
        SceneCut::Run(cmdList, device, sceneCutMode, frame, g_nr.colorCopy,
                      TranslateTypelessFormats(g_nr.colorCopy->GetDesc().Format));
    Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    CalibrationCopyInput(cmdList, device, g_nr.hdrCopy);

    // Frame statistics diagnostic: on the frame it queued a sample, meter the proxy the encode just wrote (an
    // sRGB-encoded picture, so the tile means are of encoded luma) and queue that readback too. What the model
    // is really shown, measured rather than computed from the white point.
    if (g_nr.diagQueuedAt == g_frames && g_nr.diagProxyReadback != nullptr && g_nr.meter != nullptr)
    {
        DlssNrConstants proxyParams {};
        proxyParams.Mode = DlssNrMode_Meter;
        proxyParams.Width = kDlssNrMeterGrid;
        proxyParams.Height = kDlssNrMeterGrid;
        proxyParams.MeterCopiesExposure = 0;
        DispatchPass(cmdList, proxyParams, g_nr.colorCopy, nullptr, nullptr, nullptr, nullptr, g_nr.meter, nullptr);
        CopyMeterGridTo(cmdList, g_nr.diagProxyReadback);
        g_nr.diagProxyQueued = true;
    }

    // Below full resolution the model is shown a filtered shrink of the proxy; the edit it returns is
    // enlarged during the resolve while the frame underneath stays full size and untouched.
    ID3D12Resource* modelInput = g_nr.colorCopy;

    if (reduced && (!spatial || replaceCorrection) && g_nr.colorSmall != nullptr)
    {
        bool built = false;

        if (workScale > 1.0f)
        {
            // Supersample: enlarge the proxy to the larger working size with a real upscaling filter
            // (the Output Scaling upsampler) so the model sees a clean super-native input, rather than
            // the box minifier which only makes sense going down. colorCopy is NON_PIXEL_SHADER_RESOURCE
            // from the encode (SRV-ready); colorSmall is UNORDERED_ACCESS from last frame's resolve.
            // (Re)build the supersample scalers when missing or when the NR downscaler changed (the
            // filter is baked at construction). Both use NR's own DlssNrScalingDownscaler, independent
            // of Output Scaling, so the two can run different filters at once. superDown is built here
            // and used after the model (the down-leg below).
            const Scaler nrScaler = cfg.DlssNrScalingDownscaler.value_or_default();
            if (g_nr.nrScaler != nrScaler)
            {
                g_nrGpuWork.ParkObject(g_nr.superUp);
                g_nrGpuWork.ParkObject(g_nr.superDown);
                g_nr.nrScaler = nrScaler;
            }
            if (g_nr.superUp == nullptr)
                g_nr.superUp = new OS_Dx12("DLSS-NR supersample up", device, true, nrScaler);
            if (g_nr.superDown == nullptr)
                g_nr.superDown = new OS_Dx12("DLSS-NR supersample down", device, false, nrScaler);

            if (g_nr.superUp != nullptr &&
                g_nr.superUp->Dispatch(cmdList, g_nr.colorCopy, g_nr.colorSmall))
            {
                Barrier(cmdList, g_nr.colorSmall, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                built = true;
            }
        }

        if (!built)
        {
            if (workScale > 1.0f)
            {
                // Wanted to supersample but the upscaler was not available -- warn once; the box path
                // below can only enlarge blockily, so the user should know the clean path is off.
                static bool warnedSuper = false;
                if (!warnedSuper)
                {
                    warnedSuper = true;
                    LOG_WARN("DLSS-NR supersample: upscaler unavailable, falling back to a blocky enlarge.");
                }
            }

            // Sub-native (or the upsampler could not be built): box-resample the proxy to the work size.
            DlssNrConstants down {};
            down.Mode = DlssNrMode_Downsample;
            down.Width = workWidth;
            down.Height = workHeight;
            // Needed so the shader's tap-decode (DecodeProxyToLinear/EncodeLinearToProxy, averaging
            // in true linear light instead of biasing toward the curve's own concavity) knows which
            // curve the proxy it's reading is actually in -- left default-zero before, which happened
            // to be harmless only because the old box-average never branched on either field.
            down.Passthrough = isHdrBuffer ? 0u : 1u;
            down.ReversibleMode = cfg.DlssNrReversibleMode.value_or_default();
            if (!DispatchPass(cmdList, down, modelInput, nullptr, nullptr, nullptr, nullptr,
                              g_nr.colorSmall, nullptr))
            {
                Barrier(cmdList, g_nr.colorCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                FinishColor(false);
                g_nr.reset = true;
                ReportSkipOnce("the current model input resize could not be recorded");
                if (g_gpuTime) g_gpuTime->End(cmdList);
                device->Release();
                return;
            }
            Barrier(cmdList, g_nr.colorSmall, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }

        modelInput = g_nr.colorSmall;
    }

    // Read the exposure scan's candidates on the pass's own command list, once a frame.
    DlssNr::ExposureScan::Tick(device, cmdList);

    // No depth gives depthIn == nullptr; only a depth that could not be cloned is a failure.
    ID3D12Resource* depthIn = ReadableGuide(device, cmdList, depth, &g_nr.depthClone);
    ID3D12Resource* motionIn = ReadableGuide(device, cmdList, motion, &g_nr.motionClone);

    if (motionIn == nullptr || (depth != nullptr && depthIn == nullptr))
    {
        g_nr.failed = true;
        g_nr.reason = motionIn == nullptr ? "the game's motion vectors could not be made readable"
                                          : "the game's depth could not be made readable";
        LOG_ERROR("DLSS-NR unavailable: {}", g_nr.reason);
        FinishColor(false);
        if (g_gpuTime) g_gpuTime->End(cmdList);
        device->Release();
        return;
    }

    // Keep the original readable guides for raw preview and clone state restoration.
    ID3D12Resource* const rawDepthIn = depthIn;
    ID3D12Resource* const rawMotionIn = motionIn;
    bool coordinateGuidesReadable = false, sceneGuidesReadable = false;
    const auto RestoreGuideInputs = [&]()
    {
        if (g_nr.depthClone != nullptr && rawDepthIn == g_nr.depthClone)
            Barrier(cmdList, g_nr.depthClone, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_COPY_DEST);
        if (g_nr.motionClone != nullptr && rawMotionIn == g_nr.motionClone)
            Barrier(cmdList, g_nr.motionClone, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_COPY_DEST);
        if (sceneGuidesReadable)
        {
            for (auto* guide : { g_nr.sceneGuideDepth, g_nr.sceneGuideMotion })
                Barrier(cmdList, guide, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        if (coordinateGuidesReadable)
        {
            for (auto* guide : { g_nr.coordinateDepth, g_nr.coordinateMotion })
                Barrier(cmdList, guide, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
    };
    if (normalizeGuides)
    {
        const auto constants = DlssNr::Spatial::NormalizeGuides(
            guides, depthTextureFlipY, motionTextureFlipY, mvJitterCancel.rawOffsetX, mvJitterCancel.rawOffsetY);
        const auto EnsureCoordinateTexture = [&](ID3D12Resource*& texture, DXGI_FORMAT format)
        {
            if (texture && (texture->GetDesc().Width != constants.width || texture->GetDesc().Height != constants.height))
                ParkNrResource(texture);
            if (!texture) texture = CreateScratch(device, format, constants.width, constants.height);
            return texture != nullptr;
        };
        const bool ready = EnsureCoordinateTexture(g_nr.coordinateDepth, DXGI_FORMAT_R32_FLOAT) &&
                           EnsureCoordinateTexture(g_nr.coordinateMotion, DXGI_FORMAT_R32G32_FLOAT);
        if (!ready || !DispatchSpatial(cmdList, constants, g_nr.colorCopy, rawDepthIn, rawMotionIn,
                                       g_nr.coordinateDepth, g_nr.coordinateMotion))
        {
            // Never fall back to the wrong coordinate contract after a requested correction fails.
            ReportSkipOnce("guide coordinate normalization unavailable; leaving this picture unchanged");
            RestoreGuideInputs();
            Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            Barrier(cmdList, g_nr.colorCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (reduced && (!spatial || replaceCorrection) && g_nr.colorSmall)
                Barrier(cmdList, g_nr.colorSmall, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            FinishColor(false);
            if (g_gpuTime) g_gpuTime->End(cmdList);
            device->Release();
            return;
        }
        for (auto* guide : { g_nr.coordinateDepth, g_nr.coordinateMotion })
            Barrier(cmdList, guide, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        coordinateGuidesReadable = true;
        depthIn = rawDepthIn ? g_nr.coordinateDepth : nullptr;
        motionIn = g_nr.coordinateMotion;
        // Effective extents and raw units remain identical; only the extracted subrect base becomes zero.
        guides.depth.x = guides.depth.y = depthBaseX = depthBaseY = 0;
        guides.motion.x = guides.motion.y = motionBaseX = motionBaseY = 0;
    }

    // Derive phase authority at the actual consumer, after requested row extraction succeeded.
    // NGX jitter remains in canonical render-pixel space; independent vector sign changes only decoding.
    const bool nativeTemporalRouteRequested = frame.NativeSceneRoute &&
        ((frame.FinishedPicture && !frame.BeforeUpscale) || frame.NativePreSrRoute || frame.SourceOutput);
    DlssNr::NativeGuidePhase::Inputs phaseFacts;
    phaseFacts.nativeRoute = nativeTemporalRouteRequested;
    phaseFacts.freshColorFallback = frame.FreshColorResetFallback;
    phaseFacts.baseIdentity = frame.NativeBaseIdentityVerified;
    phaseFacts.currentDepth = frame.NativeCurrentDepthVerified && depthIn != nullptr;
    phaseFacts.routeConvention = frame.NativeRouteConventionVerified;
    phaseFacts.metadataKnown = frame.NativeGuideMetadataKnown;
    phaseFacts.flagsKnown = frame.NativeFeatureFlagsKnown;
    phaseFacts.jitterKnown = frame.NativeCurrentJitterKnown;
    phaseFacts.motionJitterKnown = frame.NativeMotionJitterKnown;
    phaseFacts.motionJittered = frame.NativeMotionVectorsJittered;
    phaseFacts.motionJitterCancelled = mvJitterCancel.active;
    phaseFacts.motionLowResolution = frame.MotionVectorsLowResolution;
    phaseFacts.depthRowsFlip = depthTextureFlipY;
    phaseFacts.motionRowsFlip = motionTextureFlipY;
    phaseFacts.vectorYNegated = invertMotionY;
    phaseFacts.normalizedTexturesReady = coordinateGuidesReadable;
    phaseFacts.renderWidth = frame.RenderSubrectWidth; phaseFacts.renderHeight = frame.RenderSubrectHeight;
    phaseFacts.depthWidth = guideWidth; phaseFacts.depthHeight = guideHeight;
    phaseFacts.motionWidth = motionWidth; phaseFacts.motionHeight = motionHeight;
    phaseFacts.jitterX = frame.NativeJitterX; phaseFacts.jitterY = frame.NativeJitterY;
    phaseFacts.scaleX = frame.MvScaleX; phaseFacts.scaleY = frame.MvScaleY;
    phaseFacts.decodedScaleX = g_nr.guideMvScaleX; phaseFacts.decodedScaleY = g_nr.guideMvScaleY;
    auto nativePhase = DlssNr::NativeGuidePhase::Resolve(phaseFacts);

    // Compress screen edges: pack the proxy, the depth and the motion into the smaller picture the model works on. The
    // vectors are taken to native pixels with the game's scale first, and the packed ones are exact in packed pixels.
    ID3D12Resource* modelDepth = depthIn;
    ID3D12Resource* modelMotion = motionIn;

    // Resolve exact source facts independently of the executable name. Both
    // source routes prepare model guides at the current colour phase while
    // native history keeps its original units and independent temporal authority.
    const auto sceneRequest = DlssNr::SceneGuides::Requested(frame);
    const bool retainedSceneSource = sceneRequest == DlssNr::SceneGuides::Request::RetainedSource;
    auto* sourceSceneMotion = retainedSceneSource
        ? static_cast<ID3D12Resource*>(frame.SceneGuideMotion) : rawMotionIn;
    const unsigned sourceMotionW = retainedSceneSource ? frame.SceneMotionWidth : motionWidth;
    const unsigned sourceMotionH = retainedSceneSource ? frame.SceneMotionHeight : motionHeight;
    const unsigned sourceMotionX = retainedSceneSource ? frame.SceneMotionBaseX : frame.MotionSubrectBaseX;
    const unsigned sourceMotionY = retainedSceneSource ? frame.SceneMotionBaseY : frame.MotionSubrectBaseY;
    const float sourceScaleX = retainedSceneSource ? frame.SceneMvScaleX : frame.MvScaleX;
    const float sourceScaleY = retainedSceneSource ? frame.SceneMvScaleY : frame.MvScaleY;
    auto sceneCoordinates = coordinateMapping;
    // Reuse descriptors on the native path; a typeless clone has its own actual
    // readable descriptor. Retained motion is distinct from final-picture flow.
    const auto sourceDepthDesc = rawDepthIn && rawDepthIn != depth ? rawDepthIn->GetDesc() : guideDesc;
    auto sourceMotionDesc = rawMotionIn != motion ? rawMotionIn->GetDesc() : motionDesc;
    if (retainedSceneSource)
    {
        sceneCoordinates = DlssNr::GuideCoordinates::Resolve(
            cfg.DlssNrDepthTextureFlipY.value_or_default(), cfg.DlssNrMotionTextureFlipY.value_or_default(),
            cfg.DlssNrMotionYInverted.value_or_default(), rawDepthIn != nullptr, false, false);
        sourceMotionDesc = sourceSceneMotion ? sourceSceneMotion->GetDesc() : D3D12_RESOURCE_DESC {};
    }
    DlssNr::SceneGuides::Consumer sceneConsumer;
    sceneConsumer.vulkanOrigin = vulkanGame; sceneConsumer.spatial = spatial;
    sceneConsumer.pictureWidth = width; sceneConsumer.pictureHeight = height;
    sceneConsumer.workWidth = workWidth; sceneConsumer.workHeight = workHeight;
    sceneConsumer.sourceMotionLowResolution =
        (frame.NativeFeatureFlags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
    sceneConsumer.depth = SceneGuideView(sourceDepthDesc, rawDepthIn != nullptr, false);
    sceneConsumer.motion = SceneGuideView(sourceMotionDesc, sourceSceneMotion != nullptr, true);
    sceneConsumer.depthRect = { frame.DepthSubrectBaseX, frame.DepthSubrectBaseY, guideWidth, guideHeight };
    sceneConsumer.motionRect = { sourceMotionX, sourceMotionY, sourceMotionW, sourceMotionH };
    sceneConsumer.scaleX = sourceScaleX; sceneConsumer.scaleY = sourceScaleY;
    sceneConsumer.coordinates = sceneCoordinates;
    const auto sceneAdmission = DlssNr::SceneGuides::Resolve(frame, sceneConsumer);
    bool sceneModelGuides = false, sceneModelMotionCanonical = false, sceneGeometry = false;
    unsigned scenePreparationFlags = 0;
    float scenePreparationPhaseX = 0.0f, scenePreparationPhaseY = 0.0f;
    const char* sceneGuideGate = sceneAdmission.reason;
    // Admission permits recording only. Allocation/descriptor/recording failure
    // cannot publish prepared guides. The existing slot/queue/fence gates remain.
    if (sceneAdmission.NeedsPreparation())
    {
        const auto ensureScene = [&](ID3D12Resource*& r, DXGI_FORMAT format) {
            if (r && (r->GetDesc().Width != workWidth || r->GetDesc().Height != workHeight ||
                      r->GetDesc().Format != format)) ParkNrResource(r);
            if (!r) r = CreateScratch(device, format, workWidth, workHeight);
            return r != nullptr;
        };
        const bool pictureFlow = frame.SceneGuideSourceVerified && frame.MotionIsPictureFlow &&
            frame.MotionMatchesPicture && frame.HistoryDistrust && frame.PictureGuideEpoch != 0 &&
            motionWidth == width && motionHeight == height && motionBaseX == 0 && motionBaseY == 0 &&
            frame.MvScaleX == 1.0f && frame.MvScaleY == 1.0f;
        DlssNrDetailReuseConstants prep {};
        prep.Mode = DlssNrDetailReuse_PrepareSceneGuides;
        prep.WorkWidth = workWidth; prep.WorkHeight = workHeight;
        prep.MotionWidth = sourceMotionW; prep.MotionHeight = sourceMotionH;
        prep.MotionBaseX = sourceMotionX; prep.MotionBaseY = sourceMotionY;
        prep.DepthWidth = guideWidth; prep.DepthHeight = guideHeight;
        prep.DepthBaseX = frame.DepthSubrectBaseX; prep.DepthBaseY = frame.DepthSubrectBaseY;
        prep.DepthInverted = frame.DepthInverted ? 1u : 0u;
        prep.MvScaleX = sourceScaleX; prep.MvScaleY = sourceScaleY;
        prep.NativeMotionPhaseUvX = prep.NativeDepthPhaseUvX = sceneAdmission.phaseUvX;
        prep.NativeMotionPhaseUvY = prep.NativeDepthPhaseUvY = sceneAdmission.phaseUvY;
        prep.SceneGuideFlags = (sceneCoordinates.depthRowsFlip ? 1u : 0u) |
            (sceneCoordinates.motionRowsFlip ? 2u : 0u) | (sceneCoordinates.vectorYNegated ? 4u : 0u) |
            (pictureFlow ? 8u : 0u);
        prep.ScenePictureWidth = width; prep.ScenePictureHeight = height;
        // The model keeps the existing two-component motion format. Four
        // components are required only for the separate conditional history view.
        if (ensureScene(g_nr.sceneGuideMotion, pictureFlow ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32_FLOAT) &&
            ensureScene(g_nr.sceneGuideDepth, DXGI_FORMAT_R32_FLOAT) &&
            DispatchDetailReuse(cmdList, prep, workWidth, workHeight, modelInput, nullptr,
                pictureFlow ? static_cast<ID3D12Resource*>(frame.HistoryDistrust) : nullptr,
                sourceSceneMotion, rawDepthIn, g_nr.sceneGuideMotion, g_nr.sceneGuideDepth,
                pictureFlow ? motionIn : nullptr))
        {
            for (auto* guide : { g_nr.sceneGuideDepth, g_nr.sceneGuideMotion })
                Barrier(cmdList, guide, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            sceneGuidesReadable = sceneModelGuides = true;
            scenePreparationFlags = prep.SceneGuideFlags;
            scenePreparationPhaseX = prep.NativeDepthPhaseUvX;
            scenePreparationPhaseY = prep.NativeDepthPhaseUvY;
            sceneGuideGate = "canonical-recorded";
            modelDepth = g_nr.sceneGuideDepth;
            sceneModelMotionCanonical = !frame.MotionIsPictureFlow;
            if (sceneModelMotionCanonical) modelMotion = g_nr.sceneGuideMotion;
            sceneGeometry = pictureFlow; // conditional veto, never picture-depth authority
        }
        else sceneGuideGate = "preparation-unavailable";
    }
    // Owner identity survives even a failed preparation. A source replacement
    // cannot reuse a different source's model/cohort history merely because its rects match.
    const auto sceneContract = DlssNr::SceneGuides::MakeHistoryKey(
        frame, sceneConsumer, sceneAdmission, sceneModelGuides, sceneGeometry);
    // A changed model guide convention requires one real reset, never a periodic TTL.
    // These are stable source facts; neither source ordinal nor varying current J is in this comparison.
    // Also clear a prior capability on leaving the route; executable identity
    // cannot keep an old scene contract alive after its producer disappears.
    if (g_nr.sceneModelContract != sceneContract)
    {
        g_nr.sceneModelContract = sceneContract;
        g_nr.reset = true;
    }
    if(sceneAdmission.NeedsPreparation()&&!sceneModelGuides)
    {
        RestoreGuideInputs();
        Barrier(cmdList,g_nr.hdrCopy,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Barrier(cmdList,g_nr.colorCopy,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if(reduced&&(!spatial||replaceCorrection)&&g_nr.colorSmall)
            Barrier(cmdList,g_nr.colorSmall,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        FinishColor(false);
        g_nr.reset=true;
        ReportSkipOnce("current model guide phase preparation unavailable; leaving this picture unchanged");
        if(g_gpuTime)g_gpuTime->End(cmdList);
        device->Release();
        return;
    }

    // What the uncompressed path would show the model at this Model resolution, on the ordinary grid: the encoded proxy
    // itself at 100%, else the picture built just above the way that path builds it (box downsample below 100%, the NR
    // upscaler above), from the same encoded proxy. Only Replace needs it.
    ID3D12Resource* spatialReference = modelInput;

    static constexpr const char* genshinGames[] = { "yuanshen.exe", "genshinimpact.exe" };
    static const bool genshinGame = DlssNrExeMatch::IsKnownGame(gameState.gameExe, genshinGames);
    const bool nativeSceneColourStage = frame.SourceOutput || (frame.FinishedPicture && frame.IndependentCommands);
    const bool nativeSceneSpatialPack = spatial && !sceneModelGuides && genshinGame && !vulkanGame &&
        nativeSceneColourStage && !frame.BeforeUpscale && (!frame.FrameGenerationInput || frame.FgCompressionRecording) &&
        !frame.MotionIsPictureFlow && !frame.MotionIsPictureAligned && !frame.DepthIsPictureAligned &&
        frame.NativePresentQueueIdentity && DlssNr::SceneGuides::ValidSerial(frame.SourceCaptureSerial) &&
        DlssNr::SceneGuides::ValidSerial(frame.SourceCaptureEpoch) && nativePhase.verified;
    if (g_nr.nativeSceneSpatialPack != nativeSceneSpatialPack)
    {
        g_nr.nativeSceneSpatialPack = nativeSceneSpatialPack;
        g_nr.reset = true;
    }

    if (spatial)
    {
        using DlssNr::Spatial::MakeConstants;
        const auto& spatialLayout = EdgeCompression::Layout();
        auto guideConstants = DlssNr::Spatial::GuidePackConstants(
            spatialLayout, guides, g_nr.guideMvScaleX, g_nr.guideMvScaleY,
            width, height, frame.RenderSubrectWidth, frame.RenderSubrectHeight,
            frame.MotionVectorsLowResolution, frame.MotionIsPictureFlow,
            frame.MotionVectorsLowResolution && !frame.MotionIsPictureFlow && nativePhase.verified && !frame.BeforeUpscale,
            nativePhase.motionX, nativePhase.motionY);
        if (sceneModelGuides && sceneModelMotionCanonical)
            guideConstants = DlssNr::Spatial::CanonicalGuidePack(spatialLayout, workWidth, workHeight);
        else if (nativeSceneSpatialPack)
            guideConstants = DlssNr::Spatial::NativeSceneGuidePack(spatialLayout, guides,
                g_nr.guideMvScaleX, g_nr.guideMvScaleY, nativePhase.motionX, nativePhase.motionY);

        if (!guides.depth.valid())
        {
            guideConstants.depthRect[0] = guideConstants.depthRect[1] = 0.0f;
            guideConstants.depthRect[2] = guideConstants.depthRect[3] = 1.0f;
        }

        const bool packedColor =
            DispatchSpatial(cmdList, MakeConstants(spatialLayout, 100, guides, 1.0f, 1.0f), g_nr.colorCopy, nullptr,
                            nullptr, EdgeCompression::color);
        const bool packedGuides = packedColor && DispatchSpatial(cmdList, guideConstants, g_nr.colorCopy,
                                                                 sceneModelGuides ? modelDepth : depthIn,
                                                                 sceneModelMotionCanonical ? modelMotion : motionIn, EdgeCompression::depth,
                                                                 EdgeCompression::motion);

        if (!packedGuides)
        {
            // The frame is given up, not NR: put everything back as the next frame finds it, and run it ordinary.
            EdgeCompression::TurnOff(DlssNr::Spatial::Status::TurnedOffDispatch);
            g_nr.reset = true;
            Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            Barrier(cmdList, g_nr.colorCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            // The Replace reference was left readable by the block that built it; the end of a normal frame puts it back.
            if (reduced && replaceCorrection && g_nr.colorSmall != nullptr)
                Barrier(cmdList, g_nr.colorSmall, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            FinishColor(false);

            if (g_gpuTime != nullptr)
                g_gpuTime->End(cmdList);

            RestoreGuideInputs();

            device->Release();
            return;
        }

        for (ID3D12Resource* packed : { EdgeCompression::color, EdgeCompression::depth, EdgeCompression::motion })
            Barrier(cmdList, packed, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        modelInput = EdgeCompression::color;
        modelDepth = depth != nullptr ? EdgeCompression::depth : nullptr;
        modelMotion = EdgeCompression::motion;
    }

    // mvToModelSubrect converts raw MV into MVecSubrect pixels (used by ReconstructV2, DetailReuse, and default MVecScale).
    // When ModelMvScaleMode == 1 (ModelSize), nvngx_dlssnr receives MVecScale scaled into working resolution (workWidth x workHeight).
    const uint32_t modelMvScaleMode = std::min(cfg.DlssNrModelMvScaleMode.value_or_default(), 1u);
    if (g_nr.lastModelMvScaleMode != modelMvScaleMode)
    {
        g_nr.lastModelMvScaleMode = modelMvScaleMode;
        g_nr.reset = true;
        LOG_INFO("DLSS-NR non-spatial MVecScale mode changed: {} ({})",
                 modelMvScaleMode, modelMvScaleMode == 1u ? "ModelSize" : "MVecSubrect");
    }
    const bool sceneSourceUnits = sceneAdmission.Admitted() && !frame.MotionIsPictureFlow;
    const auto unitScale = DlssNr::Spatial::ResolveMotionToTargetScale(
        motionWidth, motionHeight, width, height, frame.RenderSubrectWidth, frame.RenderSubrectHeight,
        motionWidth, motionHeight, frame.MotionVectorsLowResolution, frame.MotionIsPictureFlow);
    const float mvToModelSubrectX = sceneSourceUnits ? (sourceMotionW ? float(motionWidth) / sourceMotionW : 1.0f) : unitScale.x;
    const float mvToModelSubrectY = sceneSourceUnits ? (sourceMotionH ? float(motionHeight) / sourceMotionH : 1.0f) : unitScale.y;
    const auto modelEvalUnitScale = (modelMvScaleMode == 1u)
        ? DlssNr::Spatial::ResolveMotionToTargetScale(
              workWidth, workHeight, width, height, frame.RenderSubrectWidth, frame.RenderSubrectHeight,
              motionWidth, motionHeight, frame.MotionVectorsLowResolution, frame.MotionIsPictureFlow)
        : unitScale;
    const float mvToModelEvalX = sceneSourceUnits
        ? (sourceMotionW ? float(modelMvScaleMode == 1u ? workWidth : motionWidth) / sourceMotionW : 1.0f)
        : modelEvalUnitScale.x;
    const float mvToModelEvalY = sceneSourceUnits
        ? (sourceMotionH ? float(modelMvScaleMode == 1u ? workHeight : motionHeight) / sourceMotionH : 1.0f)
        : modelEvalUnitScale.y;


    SetExtras(cfg, nullptr, nullptr, 0, 0, 0, 0);

    // The proxy path, when asked for. Same inputs, same model -- the difference is who calls it.
    //
    // Nothing falls back automatically. A silent fallback would mean never finding out the proxy
    // path was broken: the picture would look right either way, because the forwarder would be
    // quietly doing the work.
    if (cfg.DlssNrUseProxy.value_or_default())
    {
        const bool proxyReset = g_nr.reset || SceneCut::ResetRequested();
        const auto sceneCutAttempt = SceneCut::BeginModelAttempt(1, true);
        const unsigned int proxyResult = DlssNr::Proxy::Run(
            cmdList, device, modelInput, sceneModelGuides ? modelDepth : depthIn,
            sceneModelMotionCanonical ? modelMotion : motionIn, g_nr.output, workWidth, workHeight,
            sceneModelGuides ? workWidth : guideWidth, sceneModelGuides ? workHeight : guideHeight,
            sceneModelMotionCanonical ? workWidth : motionWidth, sceneModelMotionCanonical ? workHeight : motionHeight,
            sceneModelGuides ? 0u : depthBaseX, sceneModelGuides ? 0u : depthBaseY,
            sceneModelMotionCanonical ? 0u : motionBaseX, sceneModelMotionCanonical ? 0u : motionBaseY,
            g_nr.guideDepthInverted, proxyReset,
            sceneModelMotionCanonical ? 1.0f : g_nr.guideMvScaleX * mvToModelEvalX,
            sceneModelMotionCanonical ? 1.0f : g_nr.guideMvScaleY * mvToModelEvalY);

        SceneCut::ModelRecorded(sceneCutAttempt, cmdList, 0, 0, proxyReset, proxyResult == 1);
        SceneCut::EndModelAttempt(sceneCutAttempt);
        DlssNr::NotifySceneCutModelResetAccepted(proxyReset, proxyResult == 1);
        g_nr.reset = false;

        if (proxyResult != 1)
        {
            g_nr.failed = true;
            g_nr.reason = "the proxy path could not run the model";
            LOG_ERROR("DLSS-NR (proxy): evaluate returned 0x{:X} ({}), disabling for this session",
                      proxyResult, NgxResultName(proxyResult));
        }

        RestoreGuideInputs();
        Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Barrier(cmdList, g_nr.colorCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (reduced && g_nr.colorSmall)
            Barrier(cmdList, g_nr.colorSmall, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (g_gpuTime) g_gpuTime->End(cmdList);
        FinishColor(false);
        device->Release();
        return;
    }

    // A "Tune for this scene" run measures the first pass alone: it is the only one that sees the game's frame, the later
    // ones refine the model's own answer and make up whatever detail it missed, which flattens the measure until only the
    // shadow and highlight penalties decide (3 passes in NBA 2K27 picked +1 EV over a flat curve). The result then holds
    // for any pass count. The later passes keep their features and sit the run out; they restart their history after it,
    // as after any skipped frame.
    if (calibrationPinned && effectivePasses > 1 && !wantsFp8)
    {
        for (unsigned int skipped = 1; skipped < effectivePasses; ++skipped)
            g_nr.passNeedsReset[skipped] = true;

        effectivePasses = 1;
    }

    {
        static unsigned int loggedConfigured = 0;
        static unsigned int loggedEffective = 0;
        if (loggedConfigured != configuredPasses || loggedEffective != effectivePasses)
        {
            loggedConfigured = configuredPasses;
            loggedEffective = effectivePasses;
            LOG_INFO("DLSS-NR model passes: configured {}, effective {}", configuredPasses,
                     effectivePasses);
        }
    }

    // Encode happened once above. Keep that base proxy immutable and ping-pong only model answers:
    //   pass 0: base -> A, pass 1: A -> B, pass 2: B -> A.
    // The final answer is resolved once against the original base, so matched-residual transfer is the
    // cumulative final-minus-base edit and colour/transfer controls are not compounded.
    ID3D12Resource* passInput = modelInput;
    ID3D12Resource* passOutput = g_nr.output;
    ID3D12Resource* passClampTarget = g_nr.passClampScratch;
    ID3D12Resource* finalAnswer = nullptr;
    bool outputReadable = false;
    bool scratchReadable = false;
    bool clampReadable = false;
    bool clamp2Readable = false;
    bool layerLookReadable = false;

    // g_nr.passClampScratch/passClampScratch2 are a third and fourth participant in this same
    // UAV/NPSR dance: an intermediate pass's raw answer lands in whichever one is the current
    // passClampTarget, saturated against the proxy it replaces, and is read back as the next pass's
    // input -- written and read again at most once per remaining intermediate boundary, exactly like
    // output/passScratch. Two of them, ping-ponging, because the clamp step now also reads the
    // *previous* boundary's clamped proxy (as gModel, to rescale the edit against) while writing the
    // next one -- with only one buffer the second boundary would alias its own read and write.
    //
    // The fallthrough below assumes the only resource this lambda is ever called with, besides the
    // three named explicitly, is g_nr.passScratch -- true for every call site in this function today.
    // A future call site passing anything else here (colorSmall, activeColor, ...) would silently
    // share passScratch's tracked state instead of getting its own, with no compiler or runtime
    // signal -- add it as a named case above rather than relying on the fallthrough.
    const auto ReadableFlag = [&](ID3D12Resource* resource) -> bool&
    {
        if (resource == g_nr.layerLookScratch)
            return layerLookReadable;
        if (resource == g_nr.output)
            return outputReadable;
        if (resource == g_nr.passClampScratch)
            return clampReadable;
        if (resource == g_nr.passClampScratch2)
            return clamp2Readable;
        return scratchReadable;
    };

    const auto MakeModelReadable = [&](ID3D12Resource* resource)
    {
        bool& readable = ReadableFlag(resource);
        if (!readable)
        {
            Barrier(cmdList, resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            readable = true;
        }
    };

    const auto MakeModelWritable = [&](ID3D12Resource* resource)
    {
        bool& readable = ReadableFlag(resource);
        if (readable)
        {
            Barrier(cmdList, resource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            readable = false;
        }
    };

    // A pass whose own feature already exists but that skips evaluating this frame -- because the
    // chain stopped short at an earlier boundary -- must not resume next time with passReset=false:
    // NGX would then treat the skipped frame(s) as continuous history instead of a gap, the same
    // ghosting risk a camera cut or a freshly-created layer already guards against.
    const auto ArmSkippedPassResets = [&](unsigned int firstSkipped)
    {
        for (unsigned int skipped = firstSkipped; skipped < effectivePasses; ++skipped)
            g_nr.passNeedsReset[skipped] = true;
    };

    bool changedUpstreamLook = false;
    uint64_t lookChainRevision = 0;
    if (independentLayerLook)
    {
        for (unsigned pass = 0; pass < effectivePasses; ++pass)
        {
            if (changedUpstreamLook) g_nr.passNeedsReset[pass] = true;
            const auto revision = DlssNr::LayerLook::Revision(layerLookProfiles[pass]);
            if (layerLookProfiles[pass].enabled)
                lookChainRevision = DlssNr::LayerLook::AppendRevision(lookChainRevision, pass, revision);
            changedUpstreamLook |= revision != g_nr.layerLookRevision[pass];
            g_nr.layerLookRevision[pass] = revision;
        }
    }
    else
    {
        std::fill(std::begin(g_nr.layerLookRevision), std::end(g_nr.layerLookRevision), 0ull);
    }
    int result = NVSDK_NGX_Result_Success;

    // What the model is handed as its guides: the game's, at the game's sizes and scale; or packed, where all three are
    // the packed picture's own (motion in packed pixels, so a scale of 1).
    const unsigned int evalGuideW = spatial ? modelWidth : sceneModelGuides ? workWidth : guideWidth;
    const unsigned int evalGuideH = spatial ? modelHeight : sceneModelGuides ? workHeight : guideHeight;
    const unsigned int evalMotionW = spatial ? modelWidth : sceneModelMotionCanonical ? workWidth : motionWidth;
    const unsigned int evalMotionH = spatial ? modelHeight : sceneModelMotionCanonical ? workHeight : motionHeight;
    const unsigned int evalDepthX = spatial || sceneModelGuides ? 0u : depthBaseX;
    const unsigned int evalDepthY = spatial || sceneModelGuides ? 0u : depthBaseY;
    const float evalMvScaleX = spatial || sceneModelMotionCanonical ? 1.0f : g_nr.guideMvScaleX * mvToModelEvalX;
    const float evalMvScaleY = spatial || sceneModelMotionCanonical ? 1.0f : g_nr.guideMvScaleY * mvToModelEvalY;

    // Reuse detail between frames (DlssNr_DetailReuse.inl): every other frame skips the model and moves the previous
    // frame's detail onto this frame's input instead. On such a frame the answer lands in g_nr.output (at rest, UAV).
    // The frame as reuse sees it: a scene cut's distrust where the frame has no history distrust of its own.
    DlssNrFrameInfo reuseInfo = frame;
    if (reuseInfo.HistoryDistrust == nullptr && sceneCutDistrust != nullptr)
        reuseInfo.HistoryDistrust = sceneCutDistrust;

    DetailReuse::Frame reuseFrame;
    // DX12 execution keeps the default DXGI clock/stamp selection, including Vulkan bridges.
    // Reject unsupported game origins separately from that execution clock.
    reuseFrame.unsupportedVulkanGameOrigin = vulkanGame;
    reuseFrame.pass = this;
    reuseFrame.cmdList = cmdList;
    reuseFrame.device = device;
    reuseFrame.cfg = &cfg;
    reuseFrame.info = &reuseInfo;
    reuseFrame.legacyGenshinScene = genshinGame && frame.SourceOutput &&
        GameRouting::UseLegacyGenshinScene(cfg, GameRouting::Identity::Genshin, DlssNr::TaaSourceOutputOnly());
    reuseFrame.beforeUpscale = frame.BeforeUpscale;
    reuseFrame.finishedPicture = frame.FinishedPicture;
    reuseFrame.nativePreSrRoute = frame.NativePreSrRoute;
    reuseFrame.preSrProducerQueueVerified = frame.NativePreSrRoute &&
        frame.NativeBaseIdentityVerified && timingQueue != nullptr &&
        timingQueue == frame.NativePresentQueueIdentity;
    reuseFrame.independentFeedbackRequested = !zzzFinishedHistoryPreview && NrDetailHistoryPolicy::RequestsPresentedFeedback(
        (cfg.DlssNrPresentedTemporalDetail.value_or_default() || cfg.DlssNrReconstruction.value_or_default()), vulkanGame);
    std::copy(std::begin(frame.NativePreSrOwner), std::end(frame.NativePreSrOwner), reuseFrame.preSrOwner.begin());
    if (frame.NativePreSrRoute && frame.RenderSubrectWidth && frame.RenderSubrectHeight)
    {
        reuseFrame.currentRasterJitterUvX = frame.NativeJitterX / frame.RenderSubrectWidth;
        reuseFrame.currentRasterJitterUvY = frame.NativeJitterY / frame.RenderSubrectHeight;
    }
    reuseFrame.answerFormat = modelFormat;
    reuseFrame.workWidth = workWidth;
    reuseFrame.workHeight = workHeight;
    reuseFrame.motionWidth = motionWidth;
    reuseFrame.motionHeight = motionHeight;
    reuseFrame.motionBaseX = motionBaseX;
    reuseFrame.motionBaseY = motionBaseY;
    reuseFrame.motionAllocWidth = (unsigned int) motionIn->GetDesc().Width;
    reuseFrame.motionAllocHeight = motionIn->GetDesc().Height;
    reuseFrame.depthWidth = guideWidth;
    reuseFrame.depthHeight = guideHeight;
    reuseFrame.depthBaseX = depthBaseX;
    reuseFrame.depthBaseY = depthBaseY;
    reuseFrame.depthInverted = g_nr.guideDepthInverted;
    reuseFrame.passthrough = !isHdrBuffer;
    reuseFrame.reversibleMode = encodeParams.ReversibleMode;
    // Derive reuse's motion-grid units independently of experimental MVecScale ModelSize scaling:
    // reuse divides reuseFrame.mvScale by motionWidth x motionHeight.
    reuseFrame.mvScaleX = (spatial || sceneModelMotionCanonical)
        ? (evalMotionW ? (1.0f / static_cast<float>(evalMotionW)) * motionWidth : 1.0f)
        : (g_nr.guideMvScaleX * mvToModelSubrectX);
    reuseFrame.mvScaleY = (spatial || sceneModelMotionCanonical)
        ? (evalMotionH ? (1.0f / static_cast<float>(evalMotionH)) * motionHeight : 1.0f)
        : (g_nr.guideMvScaleY * mvToModelSubrectY);
    // Native NGX source units are motion-subrect pixels, not final-colour pixels.
    // StarRail history remains on its existing readable guide/phase path.
    if (frame.NativeSceneRoute && frame.NativeGuideMetadataKnown)
    {
        reuseFrame.mvScaleX = g_nr.guideMvScaleX;
        reuseFrame.mvScaleY = g_nr.guideMvScaleY;
    }
    reuseFrame.sceneGuideContract = sceneContract;
    reuseFrame.modelInput = modelInput;
    reuseFrame.motion = motionIn;
    reuseFrame.depth = depthIn;
    reuseFrame.output = g_nr.output;
    reuseFrame.orderedPictureQueue = frame.OrderedPictureReuseQueue &&
        frame.FinishedPicture && frame.IndependentCommands && frame.MotionIsPictureFlow &&
        frame.MotionMatchesPicture && timingQueue != nullptr && !vulkanGame;
    for (unsigned i = 0; i < reuseFrame.pictureProducer.size(); ++i)
        reuseFrame.pictureProducer[i] = frame.OrderedPictureReuseOwner[i];
    reuseFrame.owner = reinterpret_cast<uintptr_t>(g_nr.feature);
    const DlssNrHistoryExposure::Input historyExposure {
        reuseFrame.independentFeedbackRequested,frame.SourceOutput,frame.BeforeUpscale,frame.NativePreSrRoute,
        frame.FinishedPicture,frame.ColourIsLinearHdr,spatial,cfg.DlssNrCompare.value_or_default(),
        cfg.DlssNrDebugView.value_or_default(),frame.InputEncoding,frame.ColourEncoding,
        frame.ColourEncodingFlagKnown,frame.ColourEncodingForced,frame.PreExposure,
        frame.SceneGuideSourceVerified && frame.NativeSceneRoute && frame.NativeBaseIdentityVerified &&
        frame.NativeCurrentDepthVerified && !frame.MotionIsPictureFlow && cfg.DlssNrReconstruction.value_or_default() };
    const bool historyExposureIndependent=DlssNrHistoryExposure::Independent(historyExposure,encodeParams);
    const bool historySceneDomain = !vulkanGame && DlssNrHistoryExposure::SceneDomain(historyExposure, encodeParams);
    reuseFrame.sceneDomain = historySceneDomain;
    bool sceneHistoryAttempted = false;
    // A GPU texture's address/delayed meter never proves its contents. Only the
    // ordinary passthrough or post-resolve scene history can omit the internal
    // meter. Legacy model skipping retains its exact exposure gate.
    reuseFrame.exposureContractKnown = exposureTex == nullptr &&
        std::isfinite(whitePoint) && std::isfinite(exposurePreMul) && std::isfinite(exposureBaseScale) &&
        std::isfinite(frame.PreExposure) && frame.PreExposure > 0.0f;
    std::memcpy(reuseFrame.encodedTransform.data(), &encodeParams, reuseFrame.encodedTransform.size());
    reuseFrame.exposureContract = { DetailReuse::FloatBits(whitePoint), DetailReuse::FloatBits(exposurePreMul),
        DetailReuse::FloatBits(exposureBaseScale), DetailReuse::FloatBits(frame.PreExposure),
        encodeParams.UseGameExposure, encodeParams.UseExposureWhitePoint,
        encodeParams.ReversibleMode, (static_cast<uint64_t>(colourFormat)<<1) | (isHdrBuffer ? 1ull : 0ull) };
    if (historyExposureIndependent)
    {
        const auto historyEncoding=DlssNrHistoryExposure::CanonicalEncoding(encodeParams);
        std::memcpy(reuseFrame.encodedTransform.data(),&historyEncoding,reuseFrame.encodedTransform.size());
        reuseFrame.exposureContractKnown=true;
        reuseFrame.exposureContract={DetailReuse::FloatBits(1),DetailReuse::FloatBits(0),DetailReuse::FloatBits(1),
            DetailReuse::FloatBits(frame.PreExposure),0,0,encodeParams.ReversibleMode,
            (static_cast<uint64_t>(colourFormat)<<1)|DlssNrHistoryExposure::Domain(historyExposure)};
    }
    // Native scene facts come from the capture / real-present handoff.
    // Unknown guide phase or queue must never be inferred from final-picture flags.
    reuseFrame.nativeTemporalRouteRequested = nativeTemporalRouteRequested;
    reuseFrame.pictureTemporalRouteRequested = frame.PictureTemporalRoute && frame.FinishedPicture &&
        !frame.BeforeUpscale && reuseFrame.orderedPictureQueue;
    // Recheck the actual consumer mapping after guide extraction. The producer proves only
    // canonical picture-pixel current -> previous motion and unjittered picture-UV depth.
    // Manual row/vector changes have no equivalent proof here and retain fresh-model fallback.
    const bool pictureTemporalQualified = reuseFrame.pictureTemporalRouteRequested &&
        frame.PictureTemporalGuidesVerified && frame.PictureGuideEpoch != 0 &&
        frame.MotionMatchesPicture && frame.MotionIsPictureFlow && frame.DepthIsPictureAligned &&
        depthIn != nullptr && motionIn != nullptr && frame.HistoryDistrust != nullptr &&
        !frame.FreshColorResetFallback && !spatial &&
        !depthTextureFlipY && !motionTextureFlipY && !invertMotionY &&
        frame.MvScaleX == 1.0f && frame.MvScaleY == 1.0f &&
        motionBaseX == 0 && motionBaseY == 0 && depthBaseX == 0 && depthBaseY == 0 &&
        guideWidth == frame.OutputWidth && guideHeight == frame.OutputHeight &&
        motionWidth == frame.OutputWidth && motionHeight == frame.OutputHeight;
    // Model guides and temporal guides have different provenance. The ZZZ
    // successful-source endpoint may keep scene depth for Evaluate without
    // asserting that it maps the post-HUD picture. Only the existing measured
    // flow/trust capabilities can select a depth-free history view below.
    const bool pictureFlowModelSceneDepth = frame.PictureFlowModelSceneDepth &&
        frame.FinishedPicture && frame.MotionMatchesPicture && frame.MotionIsPictureFlow &&
        !frame.NativeSceneRoute && !frame.DepthIsPictureAligned &&
        !frame.PictureTemporalGuidesVerified && !frame.FreshColorResetFallback;
    const bool pictureFlowDepthCompatible =
        (depthIn == nullptr && guideWidth == 0 && guideHeight == 0) ||
        (pictureFlowModelSceneDepth && depthIn != nullptr && guideWidth != 0 && guideHeight != 0);
    const bool pictureFlowFeedbackQualified = reuseFrame.pictureTemporalRouteRequested &&
        frame.PictureFlowGuidesVerified && frame.PictureGuideEpoch != 0 &&
        frame.MotionMatchesPicture && frame.MotionIsPictureFlow &&
        pictureFlowDepthCompatible && motionIn != nullptr && frame.HistoryDistrust != nullptr &&
        !frame.FreshColorResetFallback && !spatial &&
        !motionTextureFlipY && !invertMotionY &&
        frame.MvScaleX == 1.0f && frame.MvScaleY == 1.0f &&
        motionBaseX == 0 && motionBaseY == 0 &&
        motionWidth == frame.OutputWidth && motionHeight == frame.OutputHeight &&
        cfg.DlssNrDetailReuseInterval.value_or_default() == 1 &&
        cfg.DlssNrPresentedTemporalDetail.value_or_default();
    // Independent capability: exact successful-source phase and measured final-color
    // motion/trust for EVERY source, including sources on which the model is skipped.
    // Interval-1 authority above cannot enable this path. No scene depth substitute.
    const bool pictureFlowReuseQualified = reuseFrame.pictureTemporalRouteRequested &&
        frame.PictureFlowReuseGuidesVerified && !frame.NativeSceneRoute &&
        frame.PictureGuideEpoch != 0 && frame.PictureGuideEpoch != UINT64_MAX &&
        frame.SubmissionEpoch != 0 && frame.SubmissionEpoch != UINT64_MAX &&
        frame.MotionMatchesPicture && frame.MotionIsPictureFlow && !frame.DepthIsPictureAligned &&
        !frame.MotionVectorsLowResolution && pictureFlowDepthCompatible &&
        motionIn != nullptr && frame.HistoryDistrust != nullptr &&
        !frame.FreshColorResetFallback && !spatial && (!depthTextureFlipY || pictureFlowModelSceneDepth) &&
        !motionTextureFlipY && !invertMotionY &&
        frame.MvScaleX == 1.0f && frame.MvScaleY == 1.0f && motionBaseX == 0 && motionBaseY == 0 &&
        motionWidth == frame.OutputWidth && motionHeight == frame.OutputHeight &&
        cfg.DlssNrDetailReuse.value_or_default() && cfg.DlssNrDetailReuseInterval.value_or_default() > 1 &&
        cfg.DlssNrDetailReuseInterval.value_or_default() <= 8;
    if ((pictureFlowFeedbackQualified || pictureFlowReuseQualified) && pictureFlowModelSceneDepth)
    {
        // Default to the existing depth-free flow ABI. Only an actually recorded
        // conditional scene-guide preparation below may add geometric rejection;
        // model-only lowres depth never grants picture-depth authority.
        reuseFrame.depth = nullptr;
        reuseFrame.depthWidth = reuseFrame.depthHeight = 0;
        reuseFrame.depthBaseX = reuseFrame.depthBaseY = 0;
        const auto modelDepthDesc = depthIn->GetDesc();
        reuseFrame.pictureModelDepthContract = { 1ull, static_cast<uint64_t>(modelDepthDesc.Format),
            guideWidth, guideHeight, depthBaseX, depthBaseY, g_nr.guideDepthInverted ? 1ull : 0ull,
            frame.NativeFeatureFlagsKnown ? 1ull : 0ull, frame.NativeFeatureFlags,
            frame.RayReconstruction ? 1ull : 0ull };
    }
    if ((pictureFlowFeedbackQualified || pictureFlowReuseQualified) && sceneGeometry)
    {
        reuseFrame.sceneGeometryVerified = true;
        reuseFrame.depth = g_nr.sceneGuideMotion;
        reuseFrame.depthWidth = workWidth; reuseFrame.depthHeight = workHeight;
        reuseFrame.depthBaseX = reuseFrame.depthBaseY = 0;
        reuseFrame.depthInverted = true; // packed geometry already stores far-zero Z
    }
    reuseFrame.pictureGuideContractVerified = pictureTemporalQualified;
    reuseFrame.pictureFlowFeedbackVerified = pictureFlowFeedbackQualified;
    reuseFrame.pictureFlowReuseRequested = frame.PictureFlowReuseGuidesVerified;
    reuseFrame.pictureFlowReuseVerified = pictureFlowReuseQualified;
    reuseFrame.pictureGuideEpoch = frame.PictureGuideEpoch;
    reuseFrame.pictureGuideCutSerial = frame.PictureGuideCutSerial;
    reuseFrame.temporalRequested = !frame.FreshColorResetFallback &&
        (reuseFrame.nativeTemporalRouteRequested || reuseFrame.pictureTemporalRouteRequested) &&
        cfg.DlssNrPresentedTemporalDetail.value_or_default();
    // Independent content policy only; never grants guide/queue/source authority.
    // Genshin's explicit presentation flag selects its separate anchor history.
    static constexpr const char* detailFeedbackGames[] = { "starrail.exe", "zenlesszonezero.exe" };
    static const bool detailFeedbackGame = DlssNrExeMatch::IsKnownGame(State::Instance().gameExe, detailFeedbackGames);
    reuseFrame.lightEditFeedback = detailFeedbackGame && reuseFrame.temporalRequested && !vulkanGame;
    const bool pictureFeedbackQualified =
        (pictureTemporalQualified || pictureFlowFeedbackQualified || pictureFlowReuseQualified) &&
        reuseFrame.temporalRequested;
    if (nativePhase.verified && frame.NativePreSrRoute)
    {
        // Pre-SR Color and its guides share this raster phase. Only the separate
        // feedback history converts to the previous accepted raster jitter.
        nativePhase.motionX = nativePhase.motionY = nativePhase.depthX = nativePhase.depthY = 0;
        nativePhase.reason = "current-ngx-pre-sr-raster-after-row-normalization";
    }
    reuseFrame.nativeGuideContractVerified = nativePhase.verified;
    reuseFrame.cameraFitDepth=genshinGame && nativePhase.verified && frame.NativeSceneRoute && !vulkanGame;
    reuseFrame.baseIdentityVerified = frame.NativeBaseIdentityVerified ||
        pictureTemporalQualified || pictureFlowFeedbackQualified || pictureFlowReuseQualified;
    reuseFrame.currentDepthVerified = (frame.NativeCurrentDepthVerified || pictureTemporalQualified) &&
        depthIn != nullptr && guideWidth != 0 && guideHeight != 0;
    reuseFrame.temporalQueue = reinterpret_cast<ID3D12CommandQueue*>(frame.NativePresentQueueIdentity);
    if (!reuseFrame.nativeTemporalRouteRequested)
        reuseFrame.temporalQueue = timingQueue != nullptr ? timingQueue
            : static_cast<ID3D12CommandQueue*>(State::Instance().currentCommandQueue);
    if (reuseFrame.temporalQueue != nullptr)
    {
        ID3D12CommandQueue* realQueue = nullptr;
        if (Util::CheckForRealObject(__FUNCTION__, reuseFrame.temporalQueue, (IUnknown**) &realQueue))
            reuseFrame.temporalQueue = realQueue;
    }
    // The current authenticated producer wins over any historical list observation.
    // Only hint-only routes may fall back to an observed producer queue.
    if (!reuseFrame.nativeTemporalRouteRequested)
        reuseFrame.temporalQueue = DlssNrGpuLifetime::SelectProducerQueue(reuseFrame.orderedPictureQueue,
            reuseFrame.temporalQueue, DetailReuse::ProvenProducerQueue(cmdList, reuseFrame.temporalQueue));
    // The StarRail endpoint records its own independent list, then executes it on
    // this same actual queue. Resolve authenticates the CURRENT consumer guides,
    // after row normalization and vector decoding. The producer's aggregate
    // NativeGuideContractVerified predates those operations and rejects manual
    // row/sign controls even when Resolve proves their actual normalized result.
    // Keep exact capture/endpoint identity; a queue hint or fresh-colour fallback
    // cannot grant ordered publication. Physical owners still retire on real fences.
    auto* nativeEndpointQueue = timingQueue;
    if (reuseFrame.nativeTemporalRouteRequested && nativeEndpointQueue != nullptr)
    {
        ID3D12CommandQueue* realEndpointQueue = nullptr;
        if (Util::CheckForRealObject(__FUNCTION__, nativeEndpointQueue, (IUnknown**) &realEndpointQueue))
            nativeEndpointQueue = realEndpointQueue;
    }
    reuseFrame.orderedNativeQueue = reuseFrame.nativeTemporalRouteRequested &&
        (frame.IndependentCommands || frame.SourceOutput) && nativePhase.verified &&
        frame.SourceCaptureSerial != 0 && frame.SourceCaptureSerial != UINT64_MAX &&
        frame.SourceCaptureEpoch != 0 && frame.SourceCaptureEpoch != UINT64_MAX &&
        reuseFrame.baseIdentityVerified && reuseFrame.currentDepthVerified && !frame.FreshColorResetFallback &&
        reuseFrame.temporalQueue != nullptr && nativeEndpointQueue == reuseFrame.temporalQueue && !vulkanGame;
    reuseFrame.nativeGuidePhaseVerified = nativePhase.verified;
    reuseFrame.nativeMotionPhaseUvX = nativePhase.motionX;
    reuseFrame.nativeMotionPhaseUvY = nativePhase.motionY;
    reuseFrame.nativeDepthPhaseUvX = nativePhase.depthX;
    reuseFrame.nativeDepthPhaseUvY = nativePhase.depthY;
    reuseFrame.nativeMotionJitterCancelUvX = nativePhase.cancelX;
    reuseFrame.nativeMotionJitterCancelUvY = nativePhase.cancelY;
    // Producer cuts invalidate feedback even if the optional NR model reset policy is Off/Count.
    // This does not change frame.Reset or the model's own reset request.
    reuseFrame.modelReset = g_nr.reset || SceneCut::ResetRequested() ||
        (frame.SourceOutput && frame.Reset) ||
        ((pictureFeedbackQualified || pictureFlowReuseQualified) && frame.PictureTemporalReset);
    reuseFrame.edgeCompression = spatial; // the two do not run together; Reuse detail says so in the menu
    // A Tune step pins the white point (calibrationPinned); a Measure detail run copies and measures without pinning,
    // and measures Reuse bottleneck as it runs.
    reuseFrame.fullModelRequired = frame.FullModelRequired || wantsFp8;
    reuseFrame.blocked = calibrationPinned || g_nr.heldActive || frame.FreshColorResetFallback;
    // Temporal identity belongs to a captured native base frame, not the model clock.
    reuseFrame.frameNumber = reuseFrame.nativeTemporalRouteRequested
        ? frame.SourceCaptureSerial
        : (frame.SubmissionEpoch != 0 ? frame.SubmissionEpoch : g_frames);
    {
        // The motion size is left out on purpose: saved vectors are uv displacements, so a render-size change does not
        // invalidate them.
        unsigned long long revision = (unsigned long long) (uintptr_t) g_nr.feature;
        for (const unsigned long long part :
             { g_nr.featureCreateEpoch, (unsigned long long) effectivePasses, (unsigned long long) workWidth,
               (unsigned long long) workHeight })
            revision = revision * 1000003ull ^ part;
        reuseFrame.revision = revision * 1000003ull ^ coordinateKey;
        // Cache the exact post-Look chain, including layer order and inherited effective values.
        // Preserve the old cache identity byte-for-byte when no layer is enabled.
        if (lookChainRevision) reuseFrame.revision = reuseFrame.revision * 1000003ull ^ lookChainRevision;
        // Exact local settings used by each live layer belong to the config
        // epoch, even when the provider keeps the same feature pointer.
        for (unsigned pass = 0; pass < effectivePasses; ++pass)
        {
            const auto profile = DlssNr::Profiles::EffectivePassProfileFor(cfg, pass);
            const auto extent = layerPlan.custom[pass];
            if (extent.width) reuseFrame.revision = reuseFrame.revision * 1000003ull ^ (uint64_t(extent.width) << 32 | extent.height);
            const auto& tuning = profile.tuning;
            for (uint64_t part : { DetailReuse::FloatBits(tuning.intensity),
                DetailReuse::FloatBits(tuning.structure), DetailReuse::FloatBits(tuning.tone),
                DetailReuse::FloatBits(tuning.skin), uint64_t(tuning.autoMask), uint64_t(profile.style),
                uint64_t(profile.preset) })
                reuseFrame.revision = reuseFrame.revision * 1000003ull ^ part;
        }
        for (uint64_t part : { DetailReuse::FloatBits(cfg.DlssNrPassFeedback.value_or_default()),
            DetailReuse::FloatBits(cfg.DlssNrDetailReuseSteady.value_or_default()),
            DetailReuse::FloatBits(cfg.DlssNrDetailReuseFill.value_or_default()),
            DetailReuse::FloatBits(DlssNr::DetailReuseDepthToleranceEffective(cfg)),
            DetailReuse::FloatBits(cfg.DlssNrDetailReuseClipGamma.value_or_default()),
            DetailReuse::FloatBits(cfg.DlssNrDetailReuseClipFalloff.value_or_default()),
            DetailReuse::FloatBits(cfg.DlssNrDetailReuseSigmaFloor.value_or_default()),
            DetailReuse::FloatBits(cfg.DlssNrLutStrength.value_or_default()),
            uint64_t(reinterpret_cast<uintptr_t>(_lutTexture)) })
            reuseFrame.revision = reuseFrame.revision * 1000003ull ^ part;
    }
    if (reuseFrame.independentFeedbackRequested)
    {
        for (const uint64_t part : std::array<uint64_t, 13> {
                 uint64_t(cfg.DlssNrReconstruction.value_or_default()),
                 cfg.DlssNrReconstructionHistoryMs.value_or_default(),
                 DetailReuse::FloatBits(cfg.DlssNrReconstructionStrength.value_or_default()),
                 DetailReuse::FloatBits(cfg.DlssNrReconstructionSpatial.value_or_default()),
                 DetailReuse::FloatBits(cfg.DlssNrReconstructionResponse.value_or_default()),
                 DetailReuse::FloatBits(cfg.DlssNrReconstructionFinalStabilityMix.value_or_default()),
                 cfg.DlssNrPresentedTemporalDurationMs.value_or_default(),
                 cfg.DlssNrPresentedTemporalMaxAgeMs.value_or_default(),
                 DetailReuse::FloatBits(cfg.DlssNrPresentedTemporalStrength.value_or_default()),
                 DetailReuse::FloatBits(DlssNr::HistoryThresholds::Depth(cfg)),
                 DetailReuse::FloatBits(DlssNr::HistoryThresholds::Colour(cfg)),
                 DetailReuse::FloatBits(DlssNr::HistoryThresholds::Motion(cfg)),
                 DetailReuse::FloatBits(cfg.DlssNrPresentedTemporalNoiseFloor.value_or_default()) })
            reuseFrame.revision = reuseFrame.revision * 1000003ull ^ part;
        const auto* sourceOwner = frame.NativePreSrRoute ? frame.NativePreSrOwner : frame.SceneGuideOwner;
        for (unsigned n = 0; n < 3; ++n)
            reuseFrame.revision = reuseFrame.revision * 1000003ull ^ sourceOwner[n];
        if (frame.NativePreSrRoute)
            reuseFrame.revision = reuseFrame.revision * 1000003ull ^ frame.SourceCaptureEpoch;
    }
    DetailReuse::Plan reusePlan;
    {
        // BeforeModel establishes/reset the scalar accounting epoch before the
        // nested CPU scopes below are opened.
        // No old detail, spread or composed history may cross into this unphased
        // base profile, including the first frame after a different NR route.
        // Keep BeforeModel/AfterModel's existing pending-fence lifecycle intact.
        reusePlan = DetailReuse::BeforeModel(reuseFrame);
    }
    const bool useUnifiedReconstructV2 = !vulkanGame && cfg.DlssNrReconstruction.value_or_default() && !zzzFinishedHistoryPreview;
    if (!historySceneDomain && !useUnifiedReconstructV2) DetailHistory::Before(reuseFrame);
    ID3D12Resource* const reconDepthRes = sceneModelGuides ? g_nr.sceneGuideDepth : depthIn;
    ID3D12Resource* const reconMotionRes = sceneModelMotionCanonical ? g_nr.sceneGuideMotion : motionIn;

    ID3D12Resource* const actualModelMotion = (spatial || sceneModelMotionCanonical) ? modelMotion : reusePlan.motion;
    const unsigned int modelEvalMotionW = evalMotionW;
    const unsigned int modelEvalMotionH = evalMotionH;
    const float modelEvalMvScaleX = evalMvScaleX;
    const float modelEvalMvScaleY = evalMvScaleY;
    const unsigned actualModelMotionBaseX = (spatial || sceneModelMotionCanonical) ? 0u : reusePlan.motionBaseX;
    const unsigned actualModelMotionBaseY = (spatial || sceneModelMotionCanonical) ? 0u : reusePlan.motionBaseY;
    auto cadenceIdentity = DetailReuse::reuseEvidence.identity;
    cadenceIdentity.dispatch = g_frames;
    cadenceIdentity.listGeneration = DetailReuse::temporalRecording.pending
        ? DetailReuse::temporalRecording.generation : 0;
    DetailReuse::ledger.Remember(cadenceIdentity);
    // Bounded consumer-side diagnostics. Previous ID passed the phase contract only, not recording/submission/completion.
    if (frame.NativeSceneRoute && !frame.FreshColorResetFallback)
    {
        static uint64_t previousPhaseVerifiedSerial=0, previousPhaseVerifiedEpoch=0, lastPhaseLogEpoch=0;
        static unsigned lastPhaseKey=~0u;
        static std::string lastPhaseReason;
        const bool changed = lastPhaseKey != coordinateKey || lastPhaseReason != nativePhase.reason;
        const bool due = !lastPhaseLogEpoch || frame.SubmissionEpoch < lastPhaseLogEpoch ||
            frame.SubmissionEpoch - lastPhaseLogEpoch >= 300;
        const bool boundedChange = changed && (frame.SubmissionEpoch >= lastPhaseLogEpoch &&
            frame.SubmissionEpoch - lastPhaseLogEpoch >= 60);
        if (due || boundedChange)
        {
            const auto delta = previousPhaseVerifiedSerial && frame.SourceCaptureSerial >= previousPhaseVerifiedSerial
                ? frame.SourceCaptureSerial - previousPhaseVerifiedSerial : 0;
            LOG_INFO("DLSS-NR native phase: captureSerial={} captureEpoch={} submissionEpoch={} previousPhaseVerifiedSerial={} "
                "previousPhaseVerifiedEpoch={} serialDelta={} phaseAuthority={} phaseReason={} modelReset={} realignReset={} "
                "coordinateKey={} depthRowsFlip={} motionRowsFlip={} vectorYNegated={} normalized={} "
                "jitterKnown={} mvJitterKnown={} mvJittered={} lowres={} jitter=({}, {}) phase=({}, {}) "
                "historyUsable={} captureHistory={}", frame.SourceCaptureSerial, frame.SourceCaptureEpoch,
                frame.SubmissionEpoch, previousPhaseVerifiedSerial, previousPhaseVerifiedEpoch, delta, nativePhase.verified,
                nativePhase.reason, reuseFrame.modelReset, reusePlan.resetModel, coordinateKey, depthTextureFlipY,
                motionTextureFlipY, invertMotionY, coordinateGuidesReadable, frame.NativeCurrentJitterKnown,
                frame.NativeMotionJitterKnown, frame.NativeMotionVectorsJittered, frame.MotionVectorsLowResolution,
                frame.NativeJitterX, frame.NativeJitterY, nativePhase.motionX, nativePhase.motionY,
                DetailReuse::decision.historyUsable, DetailReuse::decision.captureHistory);
            lastPhaseLogEpoch=frame.SubmissionEpoch; lastPhaseKey=coordinateKey; lastPhaseReason=nativePhase.reason;
        }
        if (nativePhase.verified)
        { previousPhaseVerifiedSerial=frame.SourceCaptureSerial; previousPhaseVerifiedEpoch=frame.SourceCaptureEpoch; }
    }
    const bool reused = reusePlan.reused;
    // History is captured by AfterModel before the final resolve, with the effective
    // pass count and post-Look chain in its contract. A successful reuse therefore
    // carries those edits even though this frame records no layer Look dispatch.
    bool independentLookConsumed = false;
    if (reused)
    {
        finalAnswer = g_nr.output;
        MakeModelReadable(finalAnswer);
        independentLookConsumed = independentLayerLook && layerLookSlots != 0;
    }
    if (reusePlan.resetModel)
        g_nr.reset = true;

    // Preview storage is independent of the model target and NR descriptor ring.
    unsigned captureDebugView = 0;

    // The model's own time: the passes alone, so the detail reuse work above counts as surrounding work (and a reused
    // frame's model time is about zero).
    if (g_gpuTime) g_gpuTime->Mark(cmdList, DlssNrGpuTime::Point::ModelBegin);
    if (g_ngxTime != nullptr)
        g_ngxTime->Start(cmdList, recording, State::Instance().frameCount, frame.SubmissionEpoch, g_frames);

    // Dispatch-local scalars only: reuse must never export the preceding full frame's inputs.
    // Guide extents below are the invariant Evaluate arguments, not texture descriptor sizes.
    struct ModelInputSample
    {
        uintptr_t depth = 0, motion = 0;
        uint64_t dispatch = 0;
        unsigned calls = 0, failures = 0, motionBaseX = 0, motionBaseY = 0;
        int lastPass = -1, lastResult = -1; // no call: result is not valid
    } modelInputSample;

    DlssNrCadence::StageScope modelCpu(DetailReuse::ledger, DlssNrCadence::Stage::ModelLoop, cadenceIdentity);
    if (!reused) ++DetailReuse::ledger.reuseFull; // a fresh chain, including a failed/shortened chain


    static_assert(DlssNr::MaxPassCount == DlssNrSceneCut::SubmissionReceipts::kPasses);
    bool fp8Ready = true;
    if (wantsFp8 && !reused)
        for (unsigned pass = 0; pass < effectivePasses; ++pass)
        {
            const auto preset = frameProfiles[pass].preset;
            const auto set = DlssNr::Fp8::WeightSet(preset);
            if (!set) continue;
            const auto& preparation = fp8Preparations[pass];
            const auto report = DlssNr::Fp8::InspectDx12(preparation);
            const bool ready = report.state == DlssNr::Fp8::PreparationState::Ready;
            fp8Ready &= ready;
            if (DlssNr::Fp8::TakeReportDx12(preparation, report.state) || (!preparation && g_frames <= 3))
            {
                const auto extent = layerPlan.For(pass, grid);
                LOG_INFO("F6 NR FP8 preparation: dispatch={} epoch={} pass={} preset={} set={} size={}x{} resized={} state={} phase={} reason={} worker_delay_ms={:.3f} worker_wall_ms={:.3f} manifest_ms={:.3f} allocate_ms={:.3f} read_ms={:.3f} submit_ms={:.3f} retire_worker_ms={:.3f} untimed_ms=-1 ready={} waits_on_render_thread=false",
                    g_frames, frame.SubmissionEpoch, pass, preset, *set, extent.width, extent.height, extent != grid,
                    static_cast<unsigned>(report.state), report.phase, report.reason, report.workerDelayMs, report.workerWallMs, report.manifestMs,
                    report.allocateMs, report.readMs, report.submitMs, report.retireMs, ready);
            }
        }
    const auto sceneCutAttempt = SceneCut::BeginModelAttempt(reused || !fp8Ready ? 0u : effectivePasses, false);
    unsigned completedModelPasses = 0u;
    bool fullModelRejected = !fp8Ready;
    if (!fp8Ready)
    {
        result = NVSDK_NGX_Result_Fail;
        ArmSkippedPassResets(0);
    }
    const float passFeedback = std::clamp(cfg.DlssNrPassFeedback.value_or_default(), 0.0f, 1.0f);
    for (unsigned int pass = 0; !reused && pass < effectivePasses && result == NVSDK_NGX_Result_Success;
         ++pass)
    {
        DlssNrCadence::StageScope layerCpu(DetailReuse::ledger, DlssNrCadence::Stage::Layer,
                                          cadenceIdentity, pass, &modelCpu);
        using PhaseClock = std::chrono::steady_clock;
        const bool tracePhases = std::exchange(g_nr.firstLayerPhasePending[pass], false);
        auto phaseStart = tracePhases ? PhaseClock::now() : PhaseClock::time_point {};
        const auto markPhase = [&]() -> double {
            if (!tracePhases) return -1.;
            const auto now = PhaseClock::now();
            return std::chrono::duration<double, std::milli>(now - std::exchange(phaseStart, now)).count();
        };
        if (cfg.DlssNrKernelProfile.value_or_default() && !g_layerTime[pass])
            g_layerTime[pass] = std::make_unique<DlssNrGpuTime>(device, "layer");
        auto* layerTimer = cfg.DlssNrKernelProfile.value_or_default() ? g_layerTime[pass].get() : nullptr;
        if (layerTimer) layerTimer->Start(cmdList, recording, State::Instance().frameCount, frame.SubmissionEpoch, g_frames);
        NrLayerGpuScope layerGpu { layerTimer, cmdList };
        void* const passFeature = pass == 0 ? g_nr.feature : g_nr.passFeature[pass];
        const bool passReset = g_nr.reset || SceneCut::ResetRequested() || (pass > 0 && g_nr.passNeedsReset[pass]);
        const auto& profile = frameProfiles[pass];
        const auto& tuning = profile.tuning;

        MakeModelWritable(passOutput);
        const auto extent = layerPlan.For(pass, grid);
        const auto& pair = layerWorkspace.surfaces[layerPlan.owner[pass]];
        const bool resized = extent != grid;
        const auto setupMs = markPhase();
        double transferMs = -1., previewMs = -1., armMs = -1.;
        const auto reportPhases = [&](const char* outcome) {
            if (tracePhases)
                LOG_INFO("F6 NR first layer: dispatch={} epoch={} pass={} preset={} size={}x{} resized={} next={} setup_wall_ms={:.3f} transfer_record_wall_ms={:.3f} guide_preview_wall_ms={:.3f} arm_wall_ms={:.3f} unentered_ms=-1 gpu_time=false",
                    g_frames, frame.SubmissionEpoch, pass, profile.preset, extent.width, extent.height, resized,
                    outcome, setupMs, transferMs, previewMs, armMs);
        };
        auto* providerInput = resized ? pair.input : passInput;
        auto* providerOutput = resized ? pair.answer : passOutput;
        struct LayerReads
        {
            ID3D12GraphicsCommandList* commands;
            ID3D12Resource* input {}, *answer {};
            ~LayerReads()
            {
                for (auto* image : {input, answer})
                    if (image) Barrier(commands, image, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
        } layerReads {cmdList};
        if (resized)
        {
            layerWorkspace.use = recording;
            DlssNrConstants transfer {};
            transfer.Mode = DlssNrMode_LayerInput;
            transfer.Width = extent.width;
            transfer.Height = extent.height;
            if (!DispatchPass(cmdList, transfer, passInput, nullptr, nullptr, nullptr, nullptr, providerInput, nullptr))
            {
                transferMs = markPhase();
                reportPhases("resize_rejected");
                fullModelRejected = true;
                result = NVSDK_NGX_Result_Fail;
                ArmSkippedPassResets(pass);
                break;
            }
            Barrier(cmdList, providerInput, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            layerReads.input = providerInput;
        }
        const auto transferWall = markPhase();
        if (resized) transferMs = transferWall;
        // ViT reuse of the NVIDIA model: tell the NvAPI wrapper which feature this is, whether it starts over, how often to compute the bottleneck,
        // and the frame slot (successfulDispatches counts NR frames and is constant across one frame's passes, so all passes compute on the
        // same frame and all reuse on the next; see DlssNrVitReuse.h for why the passes must not be offset)
        // While detail reuse runs, full frames are every other frame: a ViT slot keyed to them would compute only
        // every fourth game frame (or never, on the odd parity), so the bottleneck is computed every time. Also in a
        // Vulkan game reaching this through the D3D12 bridge (IFeature_VkwDx12): Reuse bottleneck is off for Vulkan
        // games, as on the native Vulkan path (the reused result flashed in dark scenes there).
        // A temporary busy reuse recording must not toggle the model's bottleneck
        // history every other frame. Reserve full bottleneck evaluation for the
        // selected detail mode, even while its current frame uses fresh NR.
        const bool detailModeSelected = NrDetailHistoryPolicy::RequiresFullModelEvaluation(
            cfg.DlssNrDetailReuse.value_or_default(), cfg.DlssNrDetailReuseInterval.value_or_default(),
            (cfg.DlssNrPresentedTemporalDetail.value_or_default() || cfg.DlssNrReconstruction.value_or_default()));
        const bool vitEveryFrame = frame.FullModelRequired || frame.FreshColorResetFallback || detailModeSelected || reusePlan.active ||
            State::Instance().api == Vulkan;
        markPhase();
        // Sample the actual first-pass consumer after normalization, packing,
        // and composed-motion selection. Borrowed game lists cannot run the sampler.
        if (pass==0 && frame.CanRecordPreview()) {
            GuideCapture::SampleToken previewToken;
            const bool samplePreview=GuideCapture::TryBeginSample(GuideCapture::Stream::NrModel,previewToken);
            const bool sampleOffline=GuideCapture::OfflineWanted(GuideCapture::Stream::NrModel);
            struct CancelPreview {GuideCapture::SampleToken& token;~CancelPreview(){GuideCapture::CancelSample(token);}} cancelPreview{previewToken};
            if(samplePreview||sampleOffline) {
            GuideCapture::Inputs capture;
            capture.colour=providerInput; capture.depth=modelDepth; capture.motion=actualModelMotion;
            capture.colourState=capture.depthState=capture.motionState=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            capture.colourRect={0,0,extent.width,extent.height};
            capture.depthRect={evalDepthX,evalDepthY,evalGuideW,evalGuideH};
            capture.motionRect={actualModelMotionBaseX,actualModelMotionBaseY,evalMotionW,evalMotionH};
            const float previewMvScaleX = (spatial || sceneModelMotionCanonical) ? 1.0f : (g_nr.guideMvScaleX * mvToModelSubrectX);
            const float previewMvScaleY = (spatial || sceneModelMotionCanonical) ? 1.0f : (g_nr.guideMvScaleY * mvToModelSubrectY);
            capture.motionToUvX=evalMotionW?previewMvScaleX/static_cast<float>(evalMotionW):0.0f; capture.motionToUvY=evalMotionH?previewMvScaleY/static_cast<float>(evalMotionH):0.0f;
            capture.independentRecording=true;
            auto stamp=DlssNrGuideObservation::Source(frame);
            stamp.configuration=reuseFrame.revision; stamp.phaseVerified=nativePhase.verified;
            stamp.depthFlip=depthTextureFlipY; stamp.motionFlip=motionTextureFlipY; stamp.yNegated=invertMotionY;
            stamp.colour=DlssNrGuideObservation::Resource(providerInput,capture.colourRect);
            stamp.depth=DlssNrGuideObservation::Resource(modelDepth,capture.depthRect);
            stamp.motion=DlssNrGuideObservation::Resource(actualModelMotion,capture.motionRect);
            stamp.scaleX=evalMvScaleX; stamp.scaleY=evalMvScaleY;
            stamp.tick=GuideDiagnostics::Now(); // capture time belongs to this exact recording
            stamp.colourChoice="first model proxy";
            auto* realCaptureList=static_cast<ID3D12GraphicsCommandList*>(DetailReuse::RealTemporalCommands(cmdList));
            const bool previewRecorded=samplePreview&&GuideCapture::TryRecord(previewToken,realCaptureList,capture,stamp);
            const bool offlineRecorded=sampleOffline&&GuideCapture::RecordOffline(GuideCapture::Stream::NrModel,realCaptureList,capture,stamp);
            if(previewRecorded||offlineRecorded)DlssNrWatchedLists::Add(realCaptureList);
            }
        }
        const auto previewWall = markPhase();
        if (pass == 0 && frame.CanRecordPreview()) previewMs = previewWall;
        const bool fp8Pass = DlssNr::Fp8::WeightSet(profile.preset).has_value();
        const bool fullModelPass = DlssNr::Models::NeedsFullModel(profile.preset);
        if (fp8Pass && !DlssNr::Fp8::BeginDx12(fp8Preparations[pass], cmdList, recording))
        {
            armMs = markPhase();
            reportPhases("fp8_recording_rejected");
            fullModelRejected = true;
            result = NVSDK_NGX_Result_Fail;
            ArmSkippedPassResets(pass);
            break;
        }
        // The full-network model owns these launches. Preserve the old hybrid/reuse settings for other layers.
        DlssNrNative::SetPrecision(fullModelPass ? 0u : cfg.DlssNrPrecision.value_or_default());
        DlssNr::Nvfp4::BeginEvaluation(profile.preset);
        DlssNrNative::BeginEvaluate(passFeature, passReset,
                                    (vitEveryFrame || fullModelPass) ? 1u : std::clamp(cfg.DlssNrVitEvery.value_or_default(), 1u, 2u),
                                    (vitEveryFrame || fullModelPass) ? 1u : std::clamp(cfg.DlssNrVitEveryPlain.value_or_default(), 1u, 2u),
                                    (long long) (g_nr.successfulDispatches & 0x3FFFFFFFFFFFFFFFull), cmdList,
                                    cfg.DlssNrKernelProfile.value_or_default());
        armMs = markPhase();
        {
        DlssNrCadence::StageScope providerCpu(DetailReuse::ledger, DlssNrCadence::Stage::ProviderCall,
                                             cadenceIdentity, pass, &layerCpu);
        ++DetailReuse::ledger.modelCalls; // actual calls, including failures
        if (pass < DetailReuse::ledger.layerModelCalls.size()) ++DetailReuse::ledger.layerModelCalls[pass];
        result = g_nr.evaluate(
            cmdList, passFeature, g_nr.capabilityParams, providerInput, modelDepth, actualModelMotion,
            providerOutput, extent.width, extent.height, evalGuideW, evalGuideH, modelEvalMotionW, modelEvalMotionH,
            evalDepthX, evalDepthY, actualModelMotionBaseX, actualModelMotionBaseY,
            g_nr.guideDepthInverted ? 1 : 0,
            passReset ? 1 : 0, tuning.intensity,
            (int) profile.style, tuning.structure,
            tuning.tone, tuning.skin,
            tuning.autoMask ? 1 : 0, modelEvalMvScaleX,
            modelEvalMvScaleY);
        providerCpu.Stop();
        DlssNr::Nvfp4::EndEvaluation(cmdList);
        if ((fp8Pass && !DlssNr::Fp8::EndDx12(profile.preset, recording, result == NVSDK_NGX_Result_Success)) ||
            (result == NVSDK_NGX_Result_Success && !DlssNr::Nvfp4::OursRan(true)))
        {
            fullModelRejected = true;
            result = NVSDK_NGX_Result_Fail;
        }
        reportPhases(result == NVSDK_NGX_Result_Success ? "provider_recorded" : "provider_rejected");
        // Capture the actual forwarder arguments/result before reuse or post-model work can change state.
        struct ScalarReceipt { bool valid=false; void* feature=nullptr; uint64_t epoch=0; float skin=0; bool mask=false; };
        static std::array<ScalarReceipt, DlssNr::MaxPassCount> scalarReceipts{};
        auto& scalarReceipt = scalarReceipts[pass];
        if (!scalarReceipt.valid || scalarReceipt.feature != passFeature ||
            scalarReceipt.epoch != g_nr.featureCreateEpoch || scalarReceipt.skin != tuning.skin || scalarReceipt.mask != tuning.autoMask)
        {
            scalarReceipt = {true, passFeature, g_nr.featureCreateEpoch, tuning.skin, tuning.autoMask};
            float readback=0;
            const auto getResult=g_nr.capabilityParams->Get("DLSSNR.SkinStructureStrength", &readback);
            unsigned maskReadback=0;
            const auto maskResult=g_nr.capabilityParams->Get("DLSSNR.UseAutoMask", &maskReadback);
            LOG_INFO("F6 NR scalar receipt: dispatch={} pass={} feature={:X} create_epoch={} preset={} style={} "
                     "skin_requested={} skin_readback={} get_result={} evaluate_result={} apply_model={} live={} "
                     "auto_mask_requested={} auto_mask_readback={} mask_get_result={} observation=parameter_table_not_visual_effect",
                     g_frames,pass,reinterpret_cast<uintptr_t>(passFeature),g_nr.featureCreateEpoch,
                     profile.preset,profile.style,tuning.skin,readback,static_cast<unsigned>(getResult),
                     static_cast<unsigned>(result),cfg.DlssNrApplyModel.value_or_default(),
                     DlssNr::ModelScalars::Live(DlssNr::ModelScalars::Consumer::Dx12),
                     tuning.autoMask,maskReadback,static_cast<unsigned>(maskResult));
        }
        modelInputSample.depth = reinterpret_cast<uintptr_t>(modelDepth);
        modelInputSample.motion = reinterpret_cast<uintptr_t>(actualModelMotion);
        modelInputSample.motionBaseX = actualModelMotionBaseX;
        modelInputSample.motionBaseY = actualModelMotionBaseY;
        modelInputSample.dispatch = g_frames;
        ++modelInputSample.calls;
        modelInputSample.failures += result != NVSDK_NGX_Result_Success;
        modelInputSample.lastPass = static_cast<int>(pass);
        modelInputSample.lastResult = result;
        // Join the recorded preview to this actual call, including when preview is off.
        // Captured copies and declared mappings cannot establish the native texture's pixel orientation.
        if (retainedSceneSource && sceneAdmission.routeEligible && pass == 0)
        {
            static unsigned orientationLines = 0;
            static double lastOrientationMs = -1000.0;
            const double now = Util::MillisecondsNow();
            if (orientationLines < 64 && now - lastOrientationMs >= 1000.0)
            {
                ++orientationLines;
                lastOrientationMs = now;
                const auto captured = std::format(
                    "depth=0x{:X} rect={},{}+{}x{} motion=0x{:X} rect={},{}+{}x{} mvScale={},{} "
                    "owner={:X},{:X},{} flagsKnown={} flags={} metadataKnown={} jitterKnown={} jitter={},{} mvJitterKnown={} mvJittered={}",
                    reinterpret_cast<uintptr_t>(rawDepthIn), frame.DepthSubrectBaseX, frame.DepthSubrectBaseY,
                    guideWidth, guideHeight, reinterpret_cast<uintptr_t>(sourceSceneMotion),
                    sourceMotionX, sourceMotionY, sourceMotionW, sourceMotionH, sourceScaleX, sourceScaleY,
                    frame.SceneGuideOwner[0], frame.SceneGuideOwner[1], frame.SceneGuideOwner[2],
                    frame.NativeFeatureFlagsKnown, frame.NativeFeatureFlags, frame.NativeGuideMetadataKnown,
                    frame.NativeCurrentJitterKnown, frame.NativeJitterX, frame.NativeJitterY,
                    frame.NativeMotionJitterKnown, frame.NativeMotionVectorsJittered);
                const auto mapping = std::format(
                    "coordinateKey={} coordinateRecorded={} sceneKey={} sceneRecorded={} sceneFlags={} "
                    "sceneDepthRowsFlip={} sceneMotionRowsFlip={} sceneVectorYNegated={} phaseUv={},{} "
                    "gate={} depthSetting={} motionSetting={} signSetting={}",
                    coordinateKey, coordinateGuidesReadable, sceneCoordinates.key, sceneModelGuides,
                    scenePreparationFlags, sceneCoordinates.depthRowsFlip, sceneCoordinates.motionRowsFlip,
                    sceneCoordinates.vectorYNegated, scenePreparationPhaseX, scenePreparationPhaseY, sceneGuideGate,
                    cfg.DlssNrDepthTextureFlipY.value_or_default(), cfg.DlssNrMotionTextureFlipY.value_or_default(),
                    cfg.DlssNrMotionYInverted.value_or_default());
                const auto model = std::format(
                    "depth=0x{:X} rect={},{}+{}x{} motion=0x{:X} rect={},{}+{}x{} size={}x{} mvScale={},{} "
                    "reversedZ={} sceneDepth={} sceneMotion={} pictureFlow={} depthPictureAligned={} motionPictureAligned={}",
                    reinterpret_cast<uintptr_t>(modelDepth), evalDepthX, evalDepthY, evalGuideW, evalGuideH,
                    reinterpret_cast<uintptr_t>(actualModelMotion), actualModelMotionBaseX, actualModelMotionBaseY,
                    evalMotionW, evalMotionH, extent.width, extent.height, evalMvScaleX, evalMvScaleY,
                    g_nr.guideDepthInverted, sceneModelGuides, sceneModelMotionCanonical,
                    frame.MotionIsPictureFlow, frame.DepthIsPictureAligned, frame.MotionIsPictureAligned);
                const auto preview = GuideCapture::PreviewStatus();
                LOG_INFO("F6 NR depth orientation: pid={} epoch={} captureSerial={} captureEpoch={} dispatch={} pass={} result={} "
                         "input_scope=dlssnr_call_evaluate_v2 captured_copy=[{}] mapping=[{}] model=[{}] preview=[{}] "
                         "nativeRows=UNKNOWN cameraMatrices=not-model-arguments fgFlipAuthority=none "
                         "line={}/64 gpu_complete=UNKNOWN pixels=UNKNOWN",
                         GetCurrentProcessId(), frame.SubmissionEpoch, frame.SourceCaptureSerial,
                         frame.SourceCaptureEpoch, g_frames, pass, result, captured, mapping, model, preview,
                         orientationLines);
            }
        }
        // ApplyNativeInput's depth flag is upstream of guide preparation. Report
        // the exact arguments of the actual forwarder call, including null depth.
        // No Evaluate on reused/skipped frames and no extra GPU work for tracing.
        if (nativeInputObservation)
        {
            static thread_local native::NrInputObservation::Reporter modelInputReporter;
            const bool sampled = modelInputReporter.Sample(nativeInputObservation->depth, modelDepth != nullptr,
                                                           result == NVSDK_NGX_Result_Success);
            if (sampled || g_nr.firstModelIdentityPending[pass])
                LOG_INFO("R849 NR model input: pid={} epoch={} generation={} sourceFrame={} picture={} pass={} "
                         "input_depth={} region_depth={} readable_depth={} model_depth={} "
                         "source_depth={} guide_depth={} null_stage={} depth_resource=0x{:X} motion_resource=0x{:X} "
                         "depth_rect={},{}+{}x{} motion_size={}x{} model_size={}x{} spatial={} reset={} "
                         "result={} input_scope=dlssnr_call_evaluate_v2 gpu_complete=UNKNOWN "
                         "first_model_recording={} model_identity=[{}] selected_source={} origin_source={} prepared_source={} source_lifetime={} origin_lifetime={} content_loss={} content_version={} clear_serial={} writer_covered={}/{} writer_unresolved={} mapping_serial={} mapped_resource={} imported_resource={}",
                         GetCurrentProcessId(), frame.SubmissionEpoch, nativeInputObservation->generation,
                         nativeInputObservation->sourceFrame, nativeInputObservation->pictureSerial, pass,
                         nativeInputObservation->guideDepth != nullptr, depth != nullptr,
                         rawDepthIn != nullptr, modelDepth != nullptr,
                         native::NrInputObservation::Text(nativeInputObservation->depth.source),
                         native::NrInputObservation::Text(nativeInputObservation->depth.guide),
                         modelDepth ? "none" : !nativeInputObservation->guideDepth ? "native-input-depth-missing" :
                             !depth ? "empty-depth-subrect" : "model-depth-missing-after-preparation",
                         reinterpret_cast<uintptr_t>(modelDepth),
                         reinterpret_cast<uintptr_t>(actualModelMotion),
                         evalDepthX, evalDepthY, evalGuideW, evalGuideH, evalMotionW, evalMotionH,
                         extent.width, extent.height, spatial, passReset, result,
                         g_nr.firstModelIdentityPending[pass], NrRecordingLogIdentity(recording,
                             nativeInputObservation, passFeature,
                             pass == 0 ? g_nr.featureCreateEpoch : g_nr.passCreateEpoch[pass]),
                         nativeInputObservation->source.selected,nativeInputObservation->source.original,nativeInputObservation->source.prepared,
                         nativeInputObservation->source.lifetime,nativeInputObservation->source.originalLifetime,nativeInputObservation->source.loss,
                         nativeInputObservation->source.version,nativeInputObservation->source.clear,nativeInputObservation->source.covered,
                         nativeInputObservation->source.total,nativeInputObservation->source.unresolved,nativeInputObservation->source.mapping,
                         nativeInputObservation->source.mapped,nativeInputObservation->source.imported);
        }
        else if (g_nr.firstModelIdentityPending[pass])
            LOG_INFO("DLSS-NR first model recording: epoch={} pass={} preset={} style={} result={} model_identity=[{}]",
                     frame.SubmissionEpoch, pass, g_nr.builtPreset[pass], g_nr.builtStyle[pass], result,
                     NrRecordingLogIdentity(recording, nullptr, passFeature,
                         pass == 0 ? g_nr.featureCreateEpoch : g_nr.passCreateEpoch[pass]));
        g_nr.firstModelIdentityPending[pass] = false;
        SceneCut::ModelRecorded(sceneCutAttempt, cmdList, pass, reinterpret_cast<uintptr_t>(passFeature),
                                passReset, result == NVSDK_NGX_Result_Success);
        if (pass == 0) DlssNr::NotifySceneCutModelResetAccepted(passReset, result == NVSDK_NGX_Result_Success);
        if (result != NVSDK_NGX_Result_Success)
        {
            ++DetailReuse::ledger.modelFailures;
            if (pass < DetailReuse::ledger.layerModelFailures.size()) ++DetailReuse::ledger.layerModelFailures[pass];
        }
        }
        if (DlssNrNative::EndEvaluate(cmdList))
            LOG_WARN("DLSS-NR: the model's kernel launches were not in the expected order; Reuse bottleneck is off for "
                     "this session");

        for (const std::string& report : DlssNrNative::TakeProfileReports())
            LOG_INFO("{}", report);

        if (result != NVSDK_NGX_Result_Success)
            break;

        if (pass > 0)
            g_nr.passNeedsReset[pass] = false;

        if (resized)
        {
            Barrier(cmdList, providerOutput, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            layerReads.answer = providerOutput;
            DlssNrConstants transfer {};
            transfer.Mode = DlssNrMode_LayerReturn;
            transfer.Width = grid.width;
            transfer.Height = grid.height;
            if (!DispatchPass(cmdList, transfer, providerOutput, providerInput, passInput, nullptr, nullptr, passOutput, nullptr))
            {
                fullModelRejected = true;
                result = NVSDK_NGX_Result_Fail;
                ArmSkippedPassResets(pass);
                break;
            }
        }
        finalAnswer = passOutput;
        MakeModelReadable(finalAnswer);

        // Use the same immutable profile that passed preflight.
        const auto& layerLook = layerLookProfiles[pass];
        const bool feedsNext = pass + 1 < effectivePasses;
        const bool fusedLook = layerLook.enabled && feedsNext && passClampTarget && canFuseLookFeedback;
        if (layerLook.enabled)
        {
            auto* const lookOutput = fusedLook ? passClampTarget : g_nr.layerLookScratch;
            MakeModelWritable(lookOutput);
            DlssNrConstants lookParams {};
            lookParams.Mode = DlssNrMode_LayerLook;
            lookParams.Width = modelWidth;
            lookParams.Height = modelHeight;
            DlssNrLook::FillWorkingDomain(lookParams, encodeParams);
            DlssNrLook::Fill(lookParams, layerLook);
            if (fusedLook)
            {
                lookParams.LayerLookFlags |= DlssNrLayerLook_Feedback;
                if (halfLookFeedback) lookParams.LayerLookFlags |= DlssNrLayerLook_FeedbackHalf;
                lookParams.PassFeedback = passFeedback;
            }
            // Borrow the actual same-frame mask inside the NativeDriver NR bracket.
            std::optional<DrawUiMask::LayerLookRead> uiRead;
            if (layerLook.protectUi) uiRead.emplace(cmdList, colour, modelWidth, modelHeight);
            ID3D12Resource* const uiMask = uiRead ? uiRead->Resource() : nullptr;
            if ((layerLook.protectUi && !uiMask) ||
                !DispatchPass(cmdList, lookParams, finalAnswer, passInput, nullptr, nullptr, uiMask,
                              lookOutput, nullptr))
            {
                // Never cache or present a chain that silently omitted an enabled effect.
                result = NVSDK_NGX_Result_Fail;
                ArmSkippedPassResets(pass + 1);
                break;
            }
            uiRead.reset(); // The dispatch retains t4 through the real recording generation.
            MakeModelReadable(lookOutput);
            if (!fusedLook) finalAnswer = lookOutput;
            independentLookConsumed = true;
        }

        ++completedModelPasses;
        if (feedsNext)
        {
            // passClampScratch2 is only allocated when the base clamp buffer (passClampScratch) is,
            // not gated into whether multipass runs at all (a 2-pass chain, one boundary, never needs
            // it) -- so a transient allocation failure on just this second buffer must not disable a
            // 2-pass chain that would otherwise have worked. Ending the chain here, one pass short of
            // requested, is the same graceful-degradation shape as the feature-readiness check above
            // (a "ready contiguous prefix", never a hard failure over one missing extra layer).
            if (passClampTarget == nullptr)
            {
                static bool warnedNoClampTarget = false;
                if (!warnedNoClampTarget)
                {
                    warnedNoClampTarget = true;
                    LOG_WARN("DLSS-NR: second interpass clamp target unavailable; stopping at {} pass(es)",
                             pass + 1);
                }
                ArmSkippedPassResets(pass + 1);
                // A shortened answer cannot be saved under the full post-Look chain revision.
                if (layerPlan.conversions || layerLookSlots != 0 || DlssNr::Profiles::WantsFullModel(cfg, requestedPasses))
                    result = NVSDK_NGX_Result_Fail;
                break;
            }

            if (!fusedLook)
            {
                MakeModelWritable(passClampTarget);
                DlssNrConstants clampParams {};
                clampParams.Mode = DlssNrMode_ClampProxy;
                clampParams.Width = modelWidth;
                clampParams.Height = modelHeight;
                clampParams.PassFeedback = passFeedback;
                if (!DispatchPass(cmdList, clampParams, finalAnswer, passInput, nullptr, nullptr, nullptr,
                                  passClampTarget, nullptr))
                {
                    static bool warnedClamp = false;
                    if (!warnedClamp)
                    {
                        warnedClamp = true;
                        LOG_WARN("DLSS-NR: interpass clamp dispatch failed; stopping at {} pass(es)", pass + 1);
                    }
                    ArmSkippedPassResets(pass + 1);
                    // An enabled layer chain or NVFP4 cannot deliver a shortened answer.
                    if (layerPlan.conversions || layerLookSlots != 0 || DlssNr::Profiles::WantsFullModel(cfg, requestedPasses))
                        result = NVSDK_NGX_Result_Fail;
                    break;
                }
                MakeModelReadable(passClampTarget);
            }

            passInput = passClampTarget;
            passClampTarget =
                passClampTarget == g_nr.passClampScratch ? g_nr.passClampScratch2 : g_nr.passClampScratch;
            passOutput = passOutput == g_nr.output ? g_nr.passScratch : g_nr.output;
        }
    }

    SceneCut::EndModelAttempt(sceneCutAttempt); // revoke a shortened/abandoned chain, keep its request pending

    if (g_ngxTime != nullptr)
        g_ngxTime->End(cmdList);
    if (g_gpuTime) g_gpuTime->Mark(cmdList, DlssNrGpuTime::Point::ModelEnd);
    modelCpu.Stop();

    // A failed interpass clamp may leave a displayable successful prefix. Its
    // detail is not the full chain named by reuseFrame.revision/Contract(f), so
    // neither feedback nor skipped-model history may capture that prefix.
    if (wantsFp8 && (result != NVSDK_NGX_Result_Success || completedModelPasses != requestedPasses))
    {
        fullModelRejected = true;
        result = NVSDK_NGX_Result_Fail;
    }
    const bool historyAnswerComplete = DlssNrDetailReuse::HistoryAnswerComplete(
        result == NVSDK_NGX_Result_Success, reused, effectivePasses, completedModelPasses);
    if(historyAnswerComplete&&!reused)CaptureHistoryColour(reuseFrame,finalAnswer,4,modelWidth,modelHeight);
    // Steady a full frame's answer and save this frame's history (DlssNr_DetailReuse.inl).
    {
        DlssNrCadence::StageScope afterCpu(DetailReuse::ledger, DlssNrCadence::Stage::ReuseAfter, cadenceIdentity);
        DetailReuse::AfterModel(reuseFrame, reusePlan, historyAnswerComplete, finalAnswer);
        auto* const freshAnswer = finalAnswer;
        if(!GuideCapture::HistoryDebugView()&&g_nr.historyDebug)
        {ParkNrResource(g_nr.historyDebug);g_nr.historyDebugDevice=nullptr;g_nr.historyDebugQueue=nullptr;}
        if (!historySceneDomain && !useUnifiedReconstructV2)
            DetailHistory::After(reuseFrame, historyAnswerComplete, finalAnswer,CaptureHistoryDebug);
        if(historyAnswerComplete)CaptureHistoryColour(reuseFrame,finalAnswer,5,modelWidth,modelHeight);
        if (freshAnswer != finalAnswer)
        {
            const auto feedback = DetailHistory::Status();
            DetailReuse::CaptureContribution(reuseFrame, freshAnswer, finalAnswer,
                feedback.historySource, feedback.historyUsable);
        }
    }

    if (g_gpuTime) g_gpuTime->Mark(cmdList, DlssNrGpuTime::Point::HistoryEnd);
    // Model-call success and history recording are separate observations. Neither
    // CPU result nor queue ordering proves GPU completion or nonzero contribution.
    g_nr.reset = false;

    // Compress screen edges: the packed model input and the model's answer back to the ordinary grid, both through the
    // same resampling, so what the resolve takes from the pair is the model's change. The resolve, the enlargement and
    // the supersample down-leg below work on these two instead of the packed ones.
    ID3D12Resource* ordinaryProxy = modelInput;
    ID3D12Resource* ordinaryAnswer = finalAnswer;
    bool spatialUnpacked = false;
    bool spatialFailed = false;

    if (spatial && result == NVSDK_NGX_Result_Success && finalAnswer != nullptr)
    {
        spatialUnpacked =
            DispatchSpatial(cmdList,
                            DlssNr::Spatial::MakeConstants(EdgeCompression::Layout(), replaceCorrection ? 103 : 102,
                                                           guides, 1.0f, 1.0f),
                            modelInput, finalAnswer, replaceCorrection ? spatialReference : nullptr,
                            EdgeCompression::proxy, EdgeCompression::answer);

        if (spatialUnpacked)
        {
            for (ID3D12Resource* unpacked : { EdgeCompression::proxy, EdgeCompression::answer })
                Barrier(cmdList, unpacked, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            ordinaryProxy = EdgeCompression::proxy;
            ordinaryAnswer = EdgeCompression::answer;
        }
        else
        {
            EdgeCompression::TurnOff(DlssNr::Spatial::Status::TurnedOffDispatch);
            g_nr.reset = true;
            spatialFailed = true;
        }
    }

    // Unified Spatiotemporal NR Residual Reconstruction (v2):
    // Runs at NR model working resolution (workWidth x workHeight) on the ordinary unpacked grid
    // using NR's own normalized depth and motion vectors (zero optical flow, zero full-res copies).
    if (!useUnifiedReconstructV2)
    {
        if (g_reconstructWasActive || g_reconstructV2.HasAllocatedTextures())
        {
            g_reconstructV2.ReleaseTextures([](ID3D12Resource*& res) { ParkNrResource(res); });
            PublishReconstructStatus({});
            g_reconstructGpuTiming.Store(std::nullopt);
            g_reconstructWasActive = false;
        }
    }
    else if (historyAnswerComplete && (!spatial || spatialUnpacked) &&
             ordinaryProxy != nullptr && ordinaryAnswer != nullptr &&
             !calibrationPinned && !g_nr.heldActive && cfg.DlssNrApplyModel.value_or_default())
    {
        g_reconstructWasActive = true;
        ID3D12Resource* const reconDepth = reconDepthRes;
        ID3D12Resource* const reconMotion = reconMotionRes;
        const auto proxyDesc = ordinaryProxy->GetDesc();
        const auto ansDesc = ordinaryAnswer->GetDesc();
        if (reconMotion != nullptr &&
            proxyDesc.Width == workWidth && proxyDesc.Height == workHeight &&
            ansDesc.Width == workWidth && ansDesc.Height == workHeight)
        {
            uint64_t reconContract = 14695981039346656037ull;
            {
                auto mixC = [&](uint64_t v) { reconContract = (reconContract ^ v) * 1099511628211ull; };
                mixC(reinterpret_cast<uintptr_t>(device));
                mixC(reinterpret_cast<uintptr_t>(timingQueue));
                mixC(g_nr.featureCreateEpoch);
                mixC(effectivePasses);
                if (layerPlan.conversions) mixC(reuseFrame.revision);
                mixC(workWidth);
                mixC(workHeight);
                mixC(coordinateKey);
                mixC(lookChainRevision);
                mixC(isHdrBuffer ? 1ull : 0ull);
                mixC(encodeParams.ReversibleMode);
                mixC(frame.FinishedPicture ? 1ull : 0ull);
                mixC(frame.BeforeUpscale ? 2ull : 0ull);
                mixC(frame.SourceOutput ? 4ull : 0ull);
                mixC(spatial ? 8ull : 0ull);
                mixC(reconDepth != nullptr ? 16ull : 0ull);
                mixC(g_nr.guideDepthInverted ? 32ull : 0ull);
                if (reconContract == 0ull) reconContract = 1ull;
            }
            const auto reconRetain = [&](IUnknown* const* objs, size_t count) -> bool
            {
                if (!recording) return false;
                for (size_t i = 0; i < count; ++i)
                    if (!recording->Retain(objs[i])) return false;
                return true;
            };
            const auto reconPark = [](ID3D12Resource*& res) { ParkNrResource(res); };
            const auto reconAcquireSlot = [&](uint32_t, uint32_t& cursor) -> int
            {
                return DlssNrGpuLifetime::AcquireSlot(g_reconstructSlotUses, cursor, recording);
            };

            DlssNr::ReconstructV2::Inputs reconIn {};
            reconIn.device = device;
            reconIn.cmdList = cmdList;
            reconIn.realCmdList = static_cast<ID3D12CommandList*>(DetailReuse::RealTemporalCommands(cmdList));
            reconIn.expectedQueue = timingQueue ? DetailHistory::RealQueue(timingQueue) : nullptr;
            reconIn.rawProxy = ordinaryProxy;
            reconIn.freshAnswer = ordinaryAnswer;
            reconIn.depth = reconDepth;
            reconIn.motion = reconMotion;
            reconIn.workWidth = workWidth;
            reconIn.workHeight = workHeight;
            reconIn.depthBaseX = sceneModelGuides ? 0u : depthBaseX;
            reconIn.depthBaseY = sceneModelGuides ? 0u : depthBaseY;
            reconIn.depthWidth = sceneModelGuides ? workWidth : guideWidth;
            reconIn.depthHeight = sceneModelGuides ? workHeight : guideHeight;
            reconIn.motionBaseX = sceneModelMotionCanonical ? 0u : motionBaseX;
            reconIn.motionBaseY = sceneModelMotionCanonical ? 0u : motionBaseY;
            reconIn.motionWidth = sceneModelMotionCanonical ? workWidth : motionWidth;
            reconIn.motionHeight = sceneModelMotionCanonical ? workHeight : motionHeight;
            reconIn.mvToUvX = sceneModelMotionCanonical ? (1.0f / static_cast<float>(workWidth))
                : (reconIn.motionWidth ? (g_nr.guideMvScaleX * mvToModelSubrectX / static_cast<float>(reconIn.motionWidth)) : 0.0f);
            reconIn.mvToUvY = sceneModelMotionCanonical ? (1.0f / static_cast<float>(workHeight))
                : (reconIn.motionHeight ? (g_nr.guideMvScaleY * mvToModelSubrectY / static_cast<float>(reconIn.motionHeight)) : 0.0f);
            reconIn.depthPhaseUvX = (!sceneModelGuides && nativePhase.verified) ? nativePhase.depthX : 0.0f;
            reconIn.depthPhaseUvY = (!sceneModelGuides && nativePhase.verified) ? nativePhase.depthY : 0.0f;
            reconIn.motionPhaseUvX = (!sceneModelMotionCanonical && nativePhase.verified) ? nativePhase.motionX : 0.0f;
            reconIn.motionPhaseUvY = (!sceneModelMotionCanonical && nativePhase.verified) ? nativePhase.motionY : 0.0f;
            if (frame.NativePreSrRoute && frame.RenderSubrectWidth && frame.RenderSubrectHeight)
            {
                reconIn.jitterUvX = frame.NativeJitterX / static_cast<float>(frame.RenderSubrectWidth);
                reconIn.jitterUvY = frame.NativeJitterY / static_cast<float>(frame.RenderSubrectHeight);
            }
            reconIn.depthInverted = g_nr.guideDepthInverted;
            reconIn.isFinishedPicture = frame.FinishedPicture;
            reconIn.isPreSrRaster = frame.NativePreSrRoute || frame.BeforeUpscale;
            reconIn.reset = reuseFrame.modelReset;
            reconIn.sourceSerial = frame.SourceAttemptSerial ? frame.SourceAttemptSerial : frame.SourceCaptureSerial;
            reconIn.contractHash = reconContract;
            reconIn.timestampSeconds = frame.GuideObservationTick
                ? (static_cast<double>(frame.GuideObservationTick) / 1000.0)
                : (Util::MillisecondsNow() / 1000.0);

            reconIn.strength = cfg.DlssNrReconstructionStrength.value_or_default();
            reconIn.historySeconds = std::clamp(cfg.DlssNrReconstructionHistoryMs.value_or_default(), 16u, 500u) / 1000.0f;
            reconIn.spatialStrength = cfg.DlssNrReconstructionSpatial.value_or_default();
            reconIn.response = cfg.DlssNrReconstructionResponse.value_or_default();
            reconIn.depthTolerance = DlssNr::HistoryThresholds::Depth(cfg);
            reconIn.colorTolerance = DlssNr::HistoryThresholds::Colour(cfg);
            reconIn.motionTolerance = DlssNr::HistoryThresholds::Motion(cfg);
            reconIn.noiseFloor = cfg.DlssNrPresentedTemporalNoiseFloor.value_or_default();

            const auto v2Rej = NrRejection::V2::Read();
            reconIn.depthSlopeScale = v2Rej.values[0];
            reconIn.contrastScale = v2Rej.values[1];
            reconIn.hudThreshold = v2Rej.values[2];
            reconIn.motionJumpScale = v2Rej.values[3];
            reconIn.catmullTrust = v2Rej.values[4];
            reconIn.antiLagGain = v2Rej.values[5];
            reconIn.depthEdgeFloor = v2Rej.values[6];
            reconIn.fireflyClamp = v2Rej.values[7];
            reconIn.reasonMode = v2Rej.mode;
            reconIn.reasonFocus = v2Rej.focus;
            reconIn.reasonOpacity = v2Rej.opacity;

            if (g_gpuTime) g_gpuTime->MarkSceneHistory(cmdList);
            const auto startupOrdinal = g_reconstructV2.Startup().ordinal;
            ID3D12Resource* const reconstructed = g_reconstructV2.Execute(reconIn, reconRetain, reconPark, reconAcquireSlot);

            const auto startup = g_reconstructV2.Startup();
            if (startup.ordinal != startupOrdinal)
                LOG_INFO("NR V2 pipeline startup: path={} caller_pso_ms={:.3f}", startup.path, startup.callerMs);
            if (g_gpuTime)
                g_gpuTime->MarkSceneHistory(cmdList, reconstructed != nullptr
                    ? DlssNrGpuTime::SceneHistory::Reconstruction
                    : DlssNrGpuTime::SceneHistory::NotRecorded);
            if (reconstructed != nullptr)
            {
                ordinaryAnswer = reconstructed;
                DlssNrWatchedLists::Add(reconIn.realCmdList);
            }
            PublishReconstructStatus(g_reconstructV2.Status());
        }
        else
        {
            g_reconstructV2.ResetHistory();
            PublishReconstructStatus({ false, false, false, workWidth, workHeight, 0, "guide-or-extent-mismatch" });
        }
    }
    else
    {
        g_reconstructWasActive = true;
        g_reconstructV2.ResetHistory();
        PublishReconstructStatus({ false, false, false, workWidth, workHeight, 0,
            (!historyAnswerComplete || (spatial && !spatialUnpacked)) ? "incomplete-model-answer" : "paused-or-unapplied" });
    }

    // Supersampling probe: report the model working ABOVE native so a test log tells us whether NGX even
    // accepts a super-native evaluate and what it returns. Once per working-size change, or on any error.
    if (modelWidth > width || modelHeight > height)
    {
        static unsigned int lastSuper = 0;
        if (lastSuper != modelWidth || result != 1)
        {
            lastSuper = modelWidth;
            LOG_INFO("DLSS-NR SUPERSAMPLE: model at {}x{} = {:.2f}x native {}x{}, evaluate result {} ({})",
                     modelWidth, modelHeight, (float) modelWidth / (float) width, width, height, result,
                     NgxResultName((unsigned int) result));
        }
    }

    bool composed = false;

    // Once, a few seconds in, so it lands after the values have been written at least once.
    static bool tuningReported = false;

    if (!tuningReported && g_frames > 240 && g_nr.capabilityParams != nullptr)
    {
        tuningReported = true;

        // This checks the parameter table, not whether the neural network uses a
        // setting. Multipass leaves the final pass's values in this shared table.
        auto report = [](const char* name, float wrote)
        {
            float value = 0.0f;
            const NVSDK_NGX_Result r = g_nr.capabilityParams->Get(name, &value);
            LOG_INFO("DLSS-NR readback {} -> {} (we wrote {}, result 0x{:X})", name, value, wrote,
                     (uint32_t) r);
        };

        const auto lastTuning = PassTuning(cfg, effectivePasses - 1);
        LOG_INFO("DLSS-NR parameter-table readback for pass {} (not proof of visual effect)", effectivePasses);
        report("DLSSNR.Intensity", lastTuning.intensity);
        report("DLSSNR.LocalStructureStrength", lastTuning.structure);
        report("DLSSNR.LocalToneStrength", lastTuning.tone);
        report("DLSSNR.SkinStructureStrength", lastTuning.skin);
        unsigned int autoMask = 0;
        const auto maskResult = g_nr.capabilityParams->Get("DLSSNR.UseAutoMask", &autoMask);
        LOG_INFO("DLSS-NR AutoMask readback: {} (wrote {}, result 0x{:X})", autoMask,
                 lastTuning.autoMask, (uint32_t) maskResult);

        unsigned int style = 0;
        const NVSDK_NGX_Result styleResult = g_nr.capabilityParams->Get("DLSSNR.Style", &style);
        LOG_DEBUG("DLSS-NR readback DLSSNR.Style -> {} (result 0x{:X})", style, (uint32_t) styleResult);

        // The preset is the last control whose arrival has never been checked, and three of them look
        // identical in play. Either it is not landing or the presets really are alike.
        unsigned int preset = 0;
        const NVSDK_NGX_Result presetResult =
            g_nr.capabilityParams->Get("DLSSNR.Hint.Render.Preset", &preset);
        LOG_DEBUG("DLSS-NR readback DLSSNR.Hint.Render.Preset -> {} (result 0x{:X}, we wrote {})", preset,
                 (uint32_t) presetResult, PassPreset(cfg, 0));

        LOG_DEBUG("DLSS-NR wrote intensity {}, local structure {}, local tone {}, style {}",
                 cfg.DlssNrIntensity.value_or_default(), cfg.DlssNrLocalStructure.value_or_default(),
                 cfg.DlssNrLocalTone.value_or_default(),
                 PassStyle(cfg, 0));
    }

    if (result == NVSDK_NGX_Result_Success && !spatialFailed)
    {
        // Resolve takes the difference between what the model returned and what it was shown, and adds
        // that back to the frame. At strength zero the result is what the upscaler produced, exactly, and
        // anything the model left alone is untouched rather than round-tripped through the curve. (A forced gamma 2.2
        // or PQ Colour encoding is the exception: the frame is converted on the way in and back on the way out.)
        DlssNrConstants resolveParams {};
        resolveParams.Mode = DlssNrMode_Resolve;
        resolveParams.WhitePoint = whitePoint;
        resolveParams.UseGameExposure = useGameExposure;
        resolveParams.ExposurePreMul = exposurePreMul;
        resolveParams.UseExposureWhitePoint = usingAutoExposure && !calibrationPinned ? 1u : 0u;
        resolveParams.ExposureBaseScale = exposureBaseScale;
        FillExposureConstants(resolveParams, cfg, usingAutoExposure ? 3u : 1u, frame.PreExposure);
        resolveParams.Width = width;
        resolveParams.Height = height;
        DlssNrLook::FillFinal(resolveParams, cfg, independentLookConsumed);
        resolveParams.ModelWorkScale = (reduced && workScale < 1.0f) ? workScale : 1.0f;
        resolveParams.DebugView = cfg.DlssNrDebugView.value_or_default();
        captureDebugView = resolveParams.DebugView;
        // The debug views' scale when the shader has no live exposure to take the base white point from: the white
        // point in force on a linear HDR frame, the Paper white slider on a tone-mapped one. See DebugViewScale in
        // dlssnr.hlsl, which prefers the base white point (before the Trim) whenever the exposure texture is bound.
        resolveParams.DebugScale = isHdrBuffer ? whitePoint : cfg.DlssNrWhitePointScale.value_or_default();
        resolveParams.Passthrough = isHdrBuffer ? 0u : 1u;
        resolveParams.InputEncoding = frame.InputEncoding;
        resolveParams.ReversibleMode = cfg.DlssNrReversibleMode.value_or_default();
        resolveParams.CompareMode = cfg.DlssNrCompare.value_or_default();
        resolveParams.CompareSplit = cfg.DlssNrCompareSplit.value_or_default();
        resolveParams.CompareZoom = std::max(1.0f, cfg.DlssNrCompareZoom.value_or_default());
        resolveParams.CompareSwap = cfg.DlssNrCompareSwap.value_or_default() ? 1u : 0u;

        // The numbers the composition actually ran with, logged when any of them changes.
        //
        // A colour report without these cannot be read. Paper white alone decides whether the model
        // was shown a sensible picture or a blown one, and it was absent from every log in the first
        // round of reports -- one tester's "much better at 16" had to be taken on trust because
        // nothing in the file said what the value was. Debug view and compare mode are here for the
        // same reason from the other direction: both change what is on screen, and a screenshot with
        // one left on is indistinguishable from a bug.
        struct ComposeReport
        {
            bool valid;
            float whitePoint;
            float transfer;
            float colour;
            float maxRatio;
            unsigned int passthrough;
            unsigned int debugView;
            unsigned int compareMode;
            unsigned int residual;
            unsigned int reversibleMode;
            unsigned int workW;
            unsigned int workH;
            unsigned int passes;
            float passFeedback;
        };

        static ComposeReport loggedCompose {};

        // Quantised to the precision it is printed at. Comparing raw floats logged 2376 lines in one
        // Enshrouded session, because a measured white point drifts continuously and every drift was a
        // change. A line per meaningful change is the point; a line per frame is a different problem.
        const ComposeReport composeNow { true,
                                         std::round(resolveParams.WhitePoint * 100.0f) / 100.0f,
                                         resolveParams.TransferStrength,
                                         resolveParams.ColourStrength,
                                         resolveParams.MaxRatio,
                                         resolveParams.Passthrough,
                                         resolveParams.DebugView,
                                         resolveParams.CompareMode,
                                         resolveParams.Transfer,
                                         resolveParams.ReversibleMode,
                                         g_nr.workWidth,
                                         g_nr.workHeight,
                                         effectivePasses,
                                         std::clamp(cfg.DlssNrPassFeedback.value_or_default(), 0.0f, 1.0f) };

        if (!loggedCompose.valid || loggedCompose.whitePoint != composeNow.whitePoint ||
            loggedCompose.transfer != composeNow.transfer || loggedCompose.colour != composeNow.colour ||
            loggedCompose.maxRatio != composeNow.maxRatio ||
            loggedCompose.passthrough != composeNow.passthrough ||
            loggedCompose.debugView != composeNow.debugView ||
            loggedCompose.compareMode != composeNow.compareMode ||
            loggedCompose.residual != composeNow.residual || loggedCompose.reversibleMode != composeNow.reversibleMode ||
            loggedCompose.workW != composeNow.workW ||
            loggedCompose.workH != composeNow.workH || loggedCompose.passes != composeNow.passes ||
            loggedCompose.passFeedback != composeNow.passFeedback)
        {
            loggedCompose = composeNow;
            LOG_INFO("DLSS-NR composition: paper white {:.2f}x, detail {:.2f}, colour {:.2f}, guard "
                     "{:.1f}x, colour transform {}, transfer {} ({}), reversible mode {}, model {}x{}, passes {} (feedback {:.2f}), "
                     "debug view {}, compare {}",
                     composeNow.whitePoint, composeNow.transfer, composeNow.colour, composeNow.maxRatio,
                     composeNow.passthrough != 0 ? "off (frame already tone mapped)" : "on (linear HDR)",
                     composeNow.residual == 2 ? "NVIDIA residual" : composeNow.residual >= 1 ? "matched residual" : "classic",
                     composeNow.residual, composeNow.reversibleMode, composeNow.workW,
                     composeNow.workH, composeNow.passes, composeNow.passFeedback, composeNow.debugView,
                     composeNow.compareMode);
        }

        // Supersampling down-leg. Average the Nx model answer back to native with the chosen filter, so
        // the resolve composites a native answer against the native proxy 1:1 -- a real area resample,
        // not the single bilinear tap the Nx answer would otherwise get in the resolve (which aliases
        // the model's detail into noise, the "noisier above 100%" the probe showed). On success the
        // resolve reads the native proxy (colorCopy) and native answer (outputNative); on failure it
        // falls back to the Nx pair. finalAnswer is NPSR here; outputNative is UAV from last frame.
        bool superDownOk = false;
        bool pairDownOk = false; // packed and supersampling: the unpacked pair, both halves averaged to native
        if (spatial && workScale > 1.0f)
        {
            // The proxy goes through the same filter as the answer, so the resolve compares like with like. If either
            // fails, the unpacked pair goes to the resolve as it is (both halves through the resolve's own tap).
            const Scaler nrScaler = cfg.DlssNrScalingDownscaler.value_or_default();
            if (g_nr.nrScaler != nrScaler)
            {
                g_nrGpuWork.ParkObject(g_nr.superUp);
                g_nrGpuWork.ParkObject(g_nr.superDown);
                EdgeCompression::ReleaseDown();
                g_nr.nrScaler = nrScaler;
            }
            if (g_nr.superDown == nullptr)
                g_nr.superDown = new OS_Dx12("DLSS-NR supersample down", device, false, nrScaler);
            // The proxy's filter has to be the answer's. Compression off and on again around a change of the NR
            // downscaler would otherwise leave this one on the old filter (superDown is rebuilt by the other path).
            if (EdgeCompression::proxyDown != nullptr && EdgeCompression::proxyDownScaler != nrScaler)
                EdgeCompression::ReleaseDown();
            if (EdgeCompression::proxyDown == nullptr)
            {
                EdgeCompression::proxyDown =
                    new OS_Dx12("DLSS-NR compress screen edges proxy down", device, false, nrScaler);
                EdgeCompression::proxyDownScaler = nrScaler;
            }

            pairDownOk = g_nr.superDown != nullptr && EdgeCompression::proxyDown != nullptr &&
                         EdgeCompression::proxyDown->Dispatch(cmdList, ordinaryProxy, EdgeCompression::proxyNative) &&
                         g_nr.superDown->Dispatch(cmdList, ordinaryAnswer, EdgeCompression::answerNative);

            if (pairDownOk)
            {
                for (ID3D12Resource* native : { EdgeCompression::proxyNative, EdgeCompression::answerNative })
                    Barrier(cmdList, native, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                superDownOk = true;
            }
        }
        else if (workScale > 1.0f && g_nr.superDown != nullptr && g_nr.outputNative != nullptr &&
                 g_nr.superDown->Dispatch(cmdList, ordinaryAnswer, g_nr.outputNative))
        {
            Barrier(cmdList, g_nr.outputNative, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            superDownOk = true;
        }

        // Reduced up-leg (mirrors the down-leg above). DlssNrReducedUpscaleMethod: 0 = Bilinear
        // (not SGSR1-enlarged), 1 = SGSR1 answer. The proxy side used to be independently
        // SGSR1-enlargeable too (old methods 2/3), removed: applied to only one side of the
        // model/proxy comparison it fed a filter mismatch into the composition instead of real
        // detail, and had no effect on Replace at all (Replace never reads the proxy) -- see
        // plans/2026-09-18-dlssnr-enlarge-filter-simplify.md. Whichever side is not
        // SGSR1-enlarged still correctly reads from modelInput (the real downsampled source the
        // model saw) via the resolve's own implicit bilinear tap (dlssnr.hlsl:931-932) -- that is
        // not the old colorCopy-vs-modelInput bug ("the low res image got combined with the final
        // image"), which was comparing against the wrong buffer entirely, not merely a
        // softer-filtered one.
        bool sgsrAnswerOk = false;
        const uint32_t upscaleMethod = cfg.DlssNrReducedUpscaleMethod.value_or_default();
        const bool wantsSgsr1Answer = upscaleMethod == 1;
        // Gated on `reduced` (the actual rounded-size flag), not just workScale < 1.0f -- a workScale
        // that rounds back to the native size (e.g. Auto's continuous ratio landing at 0.9998) would
        // otherwise engage SGSR1 at 1:1, wasted work that also isn't guaranteed identity-preserving.
        if (reduced && workScale < 1.0f && wantsSgsr1Answer)
        {
            const float sgsr1EdgeThreshold = 0.300f;
            const float sgsr1EdgeSharpness = 2.00f;

            if (g_nr.outputNative != nullptr)
            {
                if (g_nr.sgsr1UpAnswer == nullptr)
                    g_nr.sgsr1UpAnswer = new SGSR1_Dx12("DLSS-NR SGSR1 up (answer)", device);

                if (g_nr.sgsr1UpAnswer != nullptr &&
                    g_nr.sgsr1UpAnswer->Dispatch(cmdList, ordinaryAnswer, g_nr.outputNative,
                                                 resolveParams.ReversibleMode, resolveParams.Passthrough,
                                                 sgsr1EdgeThreshold, sgsr1EdgeSharpness))
                {
                    Barrier(cmdList, g_nr.outputNative, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    sgsrAnswerOk = true;
                }
            }

            // INFO-level, change-gated like the composition log above -- the pass's own Dispatch()
            // only logs at DEBUG (matches superUp/superDown's identical silence), which wasn't
            // enough to confirm engagement while diagnosing a "still looks blurred" report.
            static bool hasLoggedSgsrUp = false;
            static uint32_t lastLoggedState = 0xFFFFFFFFu;
            const uint32_t state = sgsrAnswerOk ? 1u : 0u;
            if (!hasLoggedSgsrUp || lastLoggedState != state)
            {
                LOG_INFO("DLSS-NR SGSR1 up-leg: answer {} (method {}, workScale {:.3f}, "
                         "{}x{} -> {}x{})",
                         sgsrAnswerOk ? "engaged" : "NOT engaged",
                         upscaleMethod, workScale, workWidth, workHeight, width, height);
                lastLoggedState = state;
                hasLoggedSgsrUp = true;
            }
        }
        else if (reduced && workScale < 1.0f)
        {
            // Parity with the SGSR1 branch's own log above, change-gated the same way, so a log
            // scan can confirm the user's Bilinear choice actually took effect without needing a
            // breakpoint.
            static bool hasLoggedBilinear = false;
            if (!hasLoggedBilinear)
            {
                LOG_INFO("DLSS-NR reduced up-leg: Bilinear selected, SGSR1 skipped entirely "
                         "(workScale {:.3f}, {}x{} -> {}x{})",
                         workScale, workWidth, workHeight, width, height);
                hasLoggedBilinear = true;
            }
        }

        ID3D12Resource* resolveProxy = pairDownOk ? EdgeCompression::proxyNative
                                       : superDownOk ? g_nr.colorCopy : ordinaryProxy;
        ID3D12Resource* resolveAnswer = pairDownOk ? EdgeCompression::answerNative
                                        : (superDownOk || sgsrAnswerOk) ? g_nr.outputNative : ordinaryAnswer;

        // Pre-SR Color is not guaranteed to have UAV support. Write directly when legal; otherwise
        // resolve into hdrCopy while the original Color remains readable, then copy the result back.
        ID3D12Resource* resolveOriginal = targetSupportsUav ? g_nr.hdrCopy : target;
        resolveParams.OriginalIsGameColour = targetSupportsUav ? 0u : 1u;
        ID3D12Resource* resolveTarget = targetSupportsUav ? target : g_nr.hdrCopy;

        if (targetSupportsUav)
        {
            TransitionTarget(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        else
        {
            Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }

        if (g_gpuTime) g_gpuTime->MarkResolveSlice(cmdList, DlssNrGpuTime::ResolveSlice::Dispatch, false);
        composed = DispatchPass(cmdList, resolveParams, resolveProxy, resolveAnswer, resolveOriginal, motionIn,
                                exposureTex, resolveTarget, nullptr);
        if (composed && g_gpuTime) g_gpuTime->MarkResolveSlice(cmdList, DlssNrGpuTime::ResolveSlice::Dispatch, true);
        if (!composed)
        {
            // The private output may still contain last frame. A CPU model
            // success does not authorize publishing it after a failed resolve.
            g_nr.reset = true;
            DetailHistory::Invalidate();
            ReportSkipOnce("the current final colour resolve could not be recorded");
        }

        // The mask preview is a diagnostic, not a resolved scene. The normal
        // AbortScene path below invalidates previous feedback across this gap.
        const bool skinMaskPreview = resolveParams.SkinProtection != DlssNrSkinProtection_Off &&
                                     resolveParams.ShowSkinMask != 0;
        if (composed && frame.FinishedPicture && (!frame.NativeSceneRoute || zzzFinishedHistoryPreview))
            zzzFinishedLookRevision = (reuseFrame.revision * 1000003ull) ^ DlssNrLook::Revision(resolveParams);
        if (composed && historySceneDomain && !skinMaskPreview && !zzzFinishedHistoryPreview && !useUnifiedReconstructV2)
        {
            auto sceneFrame = reuseFrame;
            sceneFrame.modelInput = resolveOriginal;
            sceneFrame.sceneOutput = resolveTarget;
            sceneFrame.exposureContractKnown = true; // both inputs are now in the fixed scene domain
            sceneFrame.exposureContract = { DetailReuse::FloatBits(1), DetailReuse::FloatBits(0),
                DetailReuse::FloatBits(1), DetailReuse::FloatBits(frame.PreExposure), 0, 0,
                resolveParams.ReversibleMode, (static_cast<uint64_t>(colourFormat) << 1) |
                    DlssNrHistoryExposure::Domain(historyExposure) | (1ull << 62) };
            Microsoft::WRL::ComPtr<ID3D12Resource> freshScene;
            if (frame.CanRecordPreview() && GuideCapture::AlignedHistoryDue(device, frame.RawSourceMetadata.get()))
            {
                const auto desc = resolveTarget->GetDesc();
                if (desc.Width == resolveParams.Width && desc.Height == resolveParams.Height &&
                    DlssNr::EvaluateColour::Prepare(device, desc, freshScene) &&
                    DlssNrGpuLifetime::Retain(NrRecording(device, cmdList), {freshScene.Get(), resolveTarget}))
                    DlssNr::EvaluateColour::Record(cmdList, resolveTarget, freshScene.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                else freshScene.Reset();
            }
            if (g_gpuTime) g_gpuTime->MarkSceneHistory(cmdList);
            const bool currentSceneAnswer = sceneFrame.legacyGenshinScene ?
                DlssNr::ZzzFinishedResidual::FullCurrentAnswer(frame.FullModelRequired, composed, reused,
                    historyAnswerComplete, modelInputSample.calls, spatial, spatialUnpacked) :
                historyAnswerComplete && (!spatial || spatialUnpacked);
            DetailHistory::AfterScene(sceneFrame, resolveParams, currentSceneAnswer, CaptureHistoryDebug, CaptureSceneHistoryDebug);
            sceneHistoryAttempted = true;
            const auto feedback = DetailHistory::Status();
            if (freshScene)
            {
                GuideCapture::Inputs capture;
                capture.colour=resolveTarget; capture.colourState=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                capture.colourView=freshScene->GetDesc().Format;
                capture.contribution=freshScene.Get(); capture.contributionState=D3D12_RESOURCE_STATE_COPY_DEST;
                capture.compareFreshAnswer=true; capture.independentRecording=true;
                capture.depth=sceneFrame.depth; capture.motion=sceneFrame.motion;
                capture.depthRect={sceneFrame.depthBaseX,sceneFrame.depthBaseY,sceneFrame.depthWidth,sceneFrame.depthHeight};
                capture.motionRect={sceneFrame.motionBaseX,sceneFrame.motionBaseY,sceneFrame.motionWidth,sceneFrame.motionHeight};
                capture.motionToUvX=sceneFrame.motionWidth?sceneFrame.mvScaleX/sceneFrame.motionWidth:0;
                capture.motionToUvY=sceneFrame.motionHeight?sceneFrame.mvScaleY/sceneFrame.motionHeight:0;
                auto stamp=DlssNrGuideObservation::Source(frame);
                stamp.configuration=sceneFrame.revision; stamp.historySource=feedback.historySource;
                stamp.historyAvailable=feedback.historyUsable; stamp.fusionRecorded=feedback.recorded;
                stamp.colourChoice="final scene versus same-evaluate fresh NR"; stamp.reason=feedback.reason;
                stamp.tick=GuideDiagnostics::Now();
                stamp.depth=DlssNrGuideObservation::Resource(capture.depth,capture.depthRect);
                stamp.motion=DlssNrGuideObservation::Resource(capture.motion,capture.motionRect);
                stamp.colour=DlssNrGuideObservation::Resource(resolveTarget,{0,0,resolveParams.Width,resolveParams.Height});
                auto* list=static_cast<ID3D12GraphicsCommandList*>(DetailReuse::RealTemporalCommands(cmdList));
                if(GuideCapture::RecordOffline(GuideCapture::Stream::History,list,capture,stamp))
                    DlssNrWatchedLists::Add(list);
            }
            if (g_gpuTime)
            {
                using Scene = DlssNrGpuTime::SceneHistory;
                g_gpuTime->MarkSceneHistory(cmdList, !feedback.recorded ? Scene::NotRecorded :
                    cfg.DlssNrReconstruction.value_or_default() ? Scene::Reconstruction :
                    cfg.DlssNrPresentedTemporalDetail.value_or_default() ? Scene::Stabilization : Scene::Detail);
            }
            static unsigned sceneHistoryLines = 0;
            static std::string sceneHistoryReason;
            if (sceneHistoryLines < 4 || (sceneHistoryLines < 32 && sceneHistoryReason != feedback.reason))
            {
                ++sceneHistoryLines; sceneHistoryReason = feedback.reason;
                LOG_DEBUG("DLSS-NR scene history: source={} active={} usable={} recorded={} reason={} bytes={}",
                    feedback.source, feedback.active, feedback.historyUsable, feedback.recorded, feedback.reason, feedback.bytes);
            }
        }
        if (composed && targetSupportsUav) RecordColorWrite(target);
        if (composed && !targetSupportsUav)
        {
            if (g_gpuTime) g_gpuTime->MarkResolveSlice(cmdList, DlssNrGpuTime::ResolveSlice::CopyBack, false);
            Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_COPY_SOURCE);
            const D3D12_RESOURCE_STATES priorTargetState = targetState;
            TransitionTarget(D3D12_RESOURCE_STATE_COPY_DEST);
            cmdList->CopyResource(target, g_nr.hdrCopy);
            RecordColorWrite(target);
            TransitionTarget(priorTargetState);
            Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_COPY_SOURCE,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (g_gpuTime) g_gpuTime->MarkResolveSlice(cmdList, DlssNrGpuTime::ResolveSlice::CopyBack, true);
        }
        else if (!targetSupportsUav)
        {
            // Restore the same post-resolve state even when no write happened.
            Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }

        if (composed && CalibrationActive())
        {
            const D3D12_RESOURCE_STATES priorTargetState = targetState;
            TransitionTarget(D3D12_RESOURCE_STATE_COPY_SOURCE);
            CalibrationMeasure(this, cmdList, device, target, ordinaryProxy, width, height);
            TransitionTarget(priorTargetState);
        }

        MakeModelWritable(g_nr.output);
        if (g_nr.passScratch != nullptr)
            MakeModelWritable(g_nr.passScratch);
        if (g_nr.layerLookScratch != nullptr)
            MakeModelWritable(g_nr.layerLookScratch);
        if (g_nr.passClampScratch != nullptr)
            MakeModelWritable(g_nr.passClampScratch);
        if (g_nr.passClampScratch2 != nullptr)
            MakeModelWritable(g_nr.passClampScratch2);

        if (pairDownOk)
        {
            for (ID3D12Resource* native : { EdgeCompression::proxyNative, EdgeCompression::answerNative })
                Barrier(cmdList, native, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        else if (superDownOk || sgsrAnswerOk)
            Barrier(cmdList, g_nr.outputNative, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        // On-demand capture works in this path too: the staging copy still holds the frame as the
        // upscaler produced it, and the edited frame is the output itself. The write happens a few
        // frames later, once the GPU is certainly past these copies -- this path has no fence of its
        // own.
        if (composed && g_capture.isActive())
        {
            g_capture.record(cmdList, device, g_nr.colorCopy,
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, target,
                             targetState);

            if (g_capture.readyToWrite() && g_captureWriteAtFrame == 0)
                g_captureWriteAtFrame = g_frames + 8;
        }
    }
    else if (fullModelRejected)
    {
        // Keep the original picture and all recorded resources. A recognition warm-up may retry;
        // neither an ordinary-model fallback nor a partial layer chain enters display/history.
        g_nr.reset = true;
    }
    else if (spatialFailed)
    {
        // The unpack failed and has already turned compression off; this frame keeps the game's picture.
    }
    else if (spatial)
    {
        // The model would not take the packed picture. NR is fine; compression is what is turned off.
        EdgeCompression::TurnOff(DlssNr::Spatial::Status::TurnedOffModel);
        g_nr.reset = true;
        LOG_WARN("DLSS-NR compress screen edges: evaluate returned 0x{:X} ({}) on the packed picture", (uint32_t) result,
                 NgxResultName((unsigned int) result));
    }
    else
    {
        g_nr.failed = true;
        g_nr.reason = "the model refused to run";
        if (g_nr.lastModelError && *g_nr.lastModelError())
        {
            g_nr.modelError = g_nr.lastModelError();
            g_nr.reason = g_nr.modelError.c_str();
        }
        LOG_ERROR("DLSS-NR evaluate returned 0x{:X} ({}), disabling for this session", (uint32_t) result,
                  NgxResultName((unsigned int) result));
    }

    if (historySceneDomain && !sceneHistoryAttempted) DetailHistory::AbortScene(reuseFrame);
    // HDR scene history follows exposure restoration and is included in Resolve
    // timing. The ordinary proxy history keeps its existing History timing.
    if (g_gpuTime) g_gpuTime->Mark(cmdList, DlssNrGpuTime::Point::ResolveEnd);
    // On an evaluation failure, intermediate A/B inputs may still be readable. Restore both persistent
    // ping-pong surfaces to the UAV state the next frame starts from.
    MakeModelWritable(g_nr.output);
    if (g_nr.passScratch != nullptr)
        MakeModelWritable(g_nr.passScratch);
    if (g_nr.layerLookScratch != nullptr)
        MakeModelWritable(g_nr.layerLookScratch);
    if (g_nr.passClampScratch != nullptr)
        MakeModelWritable(g_nr.passClampScratch);
    if (g_nr.passClampScratch2 != nullptr)
        MakeModelWritable(g_nr.passClampScratch2);

    DetailReuse::AfterResolve(cmdList);
    DetailHistory::AfterResolve(cmdList);

    GuideDiagnostics::ObserveConsumers([&] {
    auto modelObservation=DlssNrGuideObservation::Source(frame);
    modelObservation.configuration=reuseFrame.revision;
    modelObservation.feature=reinterpret_cast<uintptr_t>(g_nr.feature);
    modelObservation.owner=reuseFrame.owner;
    modelObservation.depthFlip=depthTextureFlipY; modelObservation.motionFlip=motionTextureFlipY;
    modelObservation.yNegated=invertMotionY; modelObservation.depthInverted=g_nr.guideDepthInverted;
    modelObservation.opticalFlow=frame.MotionIsPictureFlow; modelObservation.phaseVerified=nativePhase.verified;
    modelObservation.Set(GuideDiagnostics::Field::Phase,nativePhase.verified,true,GuideDiagnostics::Origin::ActualCall);
    const auto primaryExtent = layerPlan.For(0, grid);
    modelObservation.colour=DlssNrGuideObservation::Resource(layerPlan.custom[0].width ? layerWorkspace.surfaces[0].input : modelInput,
                                                            {0,0,primaryExtent.width,primaryExtent.height});
    modelObservation.depth=DlssNrGuideObservation::Resource(modelDepth,{evalDepthX,evalDepthY,evalGuideW,evalGuideH});
    modelObservation.motion=DlssNrGuideObservation::Resource(actualModelMotion,
        {actualModelMotionBaseX,actualModelMotionBaseY,evalMotionW,evalMotionH});
    modelObservation.scaleX=evalMvScaleX; modelObservation.scaleY=evalMvScaleY;
    modelObservation.modelSuccess=!reused && historyAnswerComplete && modelInputSample.calls!=0;
    modelObservation.accepted=modelInputSample.calls!=0;
    modelObservation.stage=modelInputSample.calls?GuideDiagnostics::Stage::Recorded:GuideDiagnostics::Stage::Rejected;
    modelObservation.reason=reused?"model skipped: history reuse":modelObservation.modelSuccess?
        "model chain recorded successfully":"model chain failed or incomplete";
    modelObservation.resetReason=reuseFrame.modelReset?"source/model reset":reusePlan.resetModel?"reuse realignment":"";
    modelObservation.colourChoice="first model proxy";
    DlssNrGuideObservation::Recorded(GuideDiagnostics::Consumer::NrModel,modelObservation,recording);
    auto historyObservation=modelObservation;
    historyObservation.colour=DlssNrGuideObservation::Resource(historySceneDomain && DetailHistory::Status().active ?
        DetailHistory::sceneRaw : reuseFrame.modelInput,{0,0,workWidth,workHeight});
    historyObservation.depth=DlssNrGuideObservation::Resource(reuseFrame.depth,
        {reuseFrame.depthBaseX,reuseFrame.depthBaseY,reuseFrame.depthWidth,reuseFrame.depthHeight});
    historyObservation.motion=DlssNrGuideObservation::Resource(reuseFrame.motion,
        {reuseFrame.motionBaseX,reuseFrame.motionBaseY,reuseFrame.motionWidth,reuseFrame.motionHeight});
    historyObservation.scaleX=reuseFrame.mvScaleX; historyObservation.scaleY=reuseFrame.mvScaleY;
    historyObservation.historySource=DetailReuse::publishedOrdinal;
    historyObservation.historyAvailable=DetailReuse::decision.historyUsable;
    historyObservation.fusionRecorded=DetailReuse::temporalFusionRecorded;
    const bool historyCaptureRecorded=DetailReuse::temporalRecording.pending && DetailReuse::temporalRecording.publish &&
        DetailReuse::temporalRecording.commands==DetailReuse::RealTemporalCommands(cmdList) &&
        DetailReuse::temporalRecording.ordinal==reuseFrame.frameNumber;
    historyObservation.accepted=historyCaptureRecorded || historyObservation.fusionRecorded;
    historyObservation.stage=historyObservation.accepted?GuideDiagnostics::Stage::Recorded:GuideDiagnostics::Stage::Rejected;
    const auto historyStatus=DetailReuse::host.Status();
    historyObservation.reason=historyObservation.fusionRecorded?"history fusion recorded; contribution unmeasured":
        historyCaptureRecorded?"history source capture recorded; fusion not recorded":
        !sceneAdmission.Admitted() && sceneAdmission.routeEligible?sceneGuideGate:
        !nativePhase.verified && reuseFrame.nativeTemporalRouteRequested?nativePhase.reason:
        !historyStatus.why.empty()?historyStatus.why:DetailReuse::historyReadiness;
    if (reuseFrame.independentFeedbackRequested)
    {
        const auto feedback = DetailHistory::Status();
        historyObservation.historySource = feedback.historySource;
        historyObservation.historyAvailable = feedback.historyUsable;
        historyObservation.fusionRecorded = feedback.recorded && feedback.historyUsable;
        historyObservation.accepted = feedback.recorded;
        historyObservation.stage = feedback.recorded ? GuideDiagnostics::Stage::Recorded : GuideDiagnostics::Stage::Rejected;
        historyObservation.reason = feedback.recorded
            ? (feedback.historyUsable ? "independent residual feedback recorded; pixel contribution unmeasured"
                                      : "fresh detail seed recorded; no prior history accepted")
            : feedback.reason;
        historyObservation.colourChoice = historySceneDomain ? "exposure-restored scene-log residual history" :
            frame.NativePreSrRoute ? "pre-SR raster residual history" : "canonical scene residual history";
    }
    // Rejected history does not become Completed just because the model's list did.
    if (historyObservation.accepted)
        DlssNrGuideObservation::Recorded(GuideDiagnostics::Consumer::NrHistory,historyObservation,recording);
    else GuideDiagnostics::Publish(GuideDiagnostics::Consumer::NrHistory,historyObservation);
    });

    Barrier(cmdList, g_nr.hdrCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    if (spatial)
    {
        for (ID3D12Resource* packed : { EdgeCompression::color, EdgeCompression::depth, EdgeCompression::motion })
            Barrier(cmdList, packed, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        if (spatialUnpacked)
            for (ID3D12Resource* unpacked : { EdgeCompression::proxy, EdgeCompression::answer })
                Barrier(cmdList, unpacked, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }

    // The final resolve commits the active rectangle. Earlier LUT/held-colour
    // writes remain visible even when the model fails; recording tracks both.
    if (spatial)
    {
        static uint64_t previousLayout=0;
        static unsigned spatialReceipts=0;
        const auto layoutKey=(uint64_t(modelWidth)<<32)|modelHeight;
        if (spatialReceipts<4 || previousLayout!=layoutKey || g_frames%300==0)
        {
            ++spatialReceipts; previousLayout=layoutKey;
            LOG_INFO("F6 NR spatial receipt: dispatch={} source={}x{} ordinary={}x{} model={}x{} "
                     "pack_recorded=true guides_recorded=true native_scene_pack={} source_output={} model_result={} unpack_recorded={} "
                     "final_resolve_recorded={} queue={:X} observation=commands_recorded_not_gpu_complete",
                     g_frames,width,height,workWidth,workHeight,modelWidth,modelHeight,
                     nativeSceneSpatialPack,frame.SourceOutput,static_cast<unsigned>(result),spatialUnpacked,composed,
                     reinterpret_cast<uintptr_t>(timingQueue));
        }
    }
    FinishColor(composed);
    if (composed && frame.ColourRecording) frame.ColourRecording->Resolve();
    if (fullCurrentAnswer)
    {
        const bool complete = DlssNr::ZzzFinishedResidual::FullCurrentAnswer(frame.FullModelRequired, composed, reused,
            historyAnswerComplete, modelInputSample.calls, spatial, spatialUnpacked);
        *fullCurrentAnswer = {complete, complete && spatial && spatialUnpacked};
    }
    // Only the selected final colour, after guide/debug replacement AND active
    // rectangle copyback. Dedicated Present routes defer to their actual endpoint.
    if (State::Instance().api != Vulkan && State::Instance().swapchainApi != Vulkan &&
        State::Instance().swapchainInteropApi != SwapchainInteropApi::VkwDx12 &&
        State::Instance().swapchainApi != DX12 && !frame.BeforeUpscale && !frame.PrivateColorCopy &&
        !DlssNrCurrentOutput::deferEndpoint && DlssNrCurrentOutput::Capture::Instance().Requested())
    {
        DlssNrCurrentOutput::Metadata metadata;
        metadata.epoch = frame.SubmissionEpoch; metadata.dispatch = g_frames;
        metadata.encoding = !frame.ColourEncodingFlagKnown ? 0u :
            frame.ColourEncoding ? frame.ColourEncoding : frame.ColourIsLinearHdr ? 1u : 2u;
        metadata.hdr = frame.ColourIsLinearHdr; metadata.debugView = captureDebugView;
        metadata.guidePreview = 0; // preview never replaces normal NR/SDK colour
        metadata.reused = reused; metadata.modelApplied = composed && cfg.DlssNrApplyModel.value_or_default();
        DlssNrCurrentOutput::Capture::Instance().Record(cmdList, device, gameColor, outputArrival,
            0, 0, width, height, metadata, recording, nullptr, nullptr, false,
            DetailReuse::RealTemporalCommands(cmdList));
    }
    if (composed)
        ++g_nr.successfulDispatches;

    if (g_gpuTime != nullptr)
    {
        g_gpuTime->End(cmdList);

        // This path records into the game's own list, so there is no queue of ours to read from.
        // A caller that knows which queue the list goes to says so; otherwise the one the upscaler was
        // invoked on serves. The bridges have to say, because they run on a queue of their own that
        // State never learns about -- a Vulkan game creates no D3D12 swapchain, so nothing ever sets
        // currentCommandQueue and the cost went unreported.
        auto* queue = timingQueue != nullptr ? timingQueue
                                             : (ID3D12CommandQueue*) State::Instance().currentCommandQueue;

        if (queue != nullptr)
        {
            if (auto ms = g_gpuTime->ReadGpuTime(queue); ms.has_value())
                g_lastGpuTime = ms;
            // Every completed frame, not only the newest: full and reused frames alternate, and two can complete
            // between reads.
            const auto totalEvidence = g_gpuTime->TakeFreshEvidence();
            if (!totalEvidence.empty())
            {
                const auto latest = std::max_element(totalEvidence.begin(), totalEvidence.end(),
                    [](const auto& a, const auto& b) { return a.sequence < b.sequence; });
                if (std::isfinite(latest->milliseconds) && latest->milliseconds >= 0.0)
                {
                    PublishNrGpuTiming(latest->milliseconds, latest->dispatch);
                    PipelineTiming::PublishStage(PipelineTiming::Stage::NrGpu, latest->milliseconds);
                }
            }
            for (const auto& sample : totalEvidence)
            {
                static unsigned phaseLines = 0;
                if (sample.intervalsKnown && phaseLines < 1024)
                {
                    ++phaseLines;
                    const auto& ms = sample.intervalsMs;
                    LOG_INFO("F6 NR GPU partition: sampleDispatch={} sampleEpoch={} queue=0x{:x} list=0x{:x} fenceTarget={} fenceCompleted={} total_ms={:.4f} before_encode_ms={:.4f} encode_ms={:.4f} model_prepare_ms={:.4f} model_ms={:.4f} history_ms={:.4f} resolve_ms={:.4f} finish_ms={:.4f} disjoint=true same_recording=true sampling=first3_then64 completion=existing_actual_queue_fence no_new_wait=true gpu_active_exclusive=UNKNOWN",
                        sample.dispatch, sample.submissionEpoch, sample.queue, sample.list,
                        sample.fenceTarget, sample.fenceCompleted, sample.milliseconds,
                        ms[0], ms[1], ms[2], ms[3], ms[4], ms[5], ms[6]);
                    if (sample.resolveDispatchMs)
                        LOG_INFO("F6 NR GPU resolve detail: sampleDispatch={} sampleEpoch={} queue=0x{:x} list=0x{:x} fenceTarget={} prior_to_resolve_dispatch_ms={:.4f} resolve_dispatch_ms={:.4f} target_copyback_ms={:.4f} copyback_timed={} untimed_ms=-1 subset=resolve same_recording=true",
                            sample.dispatch, sample.submissionEpoch, sample.queue, sample.list, sample.fenceTarget,
                            sample.beforeResolveDispatchMs, *sample.resolveDispatchMs,
                            sample.resolveCopyBackMs.value_or(-1.), sample.resolveCopyBackMs.has_value());
                    using Scene = DlssNrGpuTime::SceneHistory;
                    if (sample.sceneHistory != Scene::Absent)
                    {
                        if (sample.sceneHistory == Scene::Reconstruction && std::isfinite(sample.sceneHistoryMs) && sample.sceneHistoryMs >= 0.0)
                            g_reconstructGpuTiming.Store(sample.sceneHistoryMs, sample.dispatch);
                        const char* mode = sample.sceneHistory == Scene::Reconstruction ? "experimental-nr-reconstruction" :
                            sample.sceneHistory == Scene::Stabilization ? "independent-full-model-residual" :
                            sample.sceneHistory == Scene::Detail ? "detail-reuse" : "not-recorded";
                        LOG_INFO("F6 NR GPU scene history: sampleDispatch={} sampleEpoch={} queue=0x{:x} list=0x{:x} fenceTarget={} feedbackMode={} scene_history_ms={:.4f} subset=resolve same_recording=true",
                            sample.dispatch, sample.submissionEpoch, sample.queue, sample.list, sample.fenceTarget,
                            mode, sample.sceneHistoryMs);
                    }
                }
                DetailReuse::RecordGpuTime(sample.milliseconds);
                GpuTimeline::Publish(GpuTimeline::Stream::Nr, sample.reflexFrame, sample.beginQpcUs, sample.endQpcUs,
                    sample.timelineDevice);
            }

            if (g_ngxTime != nullptr)
            {
                if (auto ngx = g_ngxTime->ReadGpuTime(queue); ngx.has_value())
                    g_lastNgxTime = ngx;
            }

            const auto modelEvidence = g_ngxTime ? g_ngxTime->TakeFreshEvidence()
                                                  : std::vector<DlssNrGpuTime::Evidence> {};
            for (const auto& sample : totalEvidence)
                DetailReuse::ledger.RecordGpu(DlssNrCadence::Stage::TotalGpu, 0, sample);
            for (const auto& sample : modelEvidence)
                DetailReuse::ledger.RecordGpu(DlssNrCadence::Stage::ModelGpu, 0, sample);
            for (unsigned layer = 0; layer < g_layerTime.size(); ++layer)
                if (g_layerTime[layer])
                {
                    g_layerTime[layer]->ReadGpuTime(queue);
                    for (const auto& sample : g_layerTime[layer]->TakeFreshEvidence())
                        DetailReuse::ledger.RecordGpu(DlssNrCadence::Stage::Layer, layer, sample);
                }
            // Preserve the existing every-dispatch GPU sampling. Emit only freshly completed sequences:
            // initial identity examples, long intervals, and periodic coverage. No new waits or configuration.
            static UINT64 evidenceObservations = 0, evidenceLines = 0, evidenceSuppressed = 0;
            static constexpr UINT64 evidenceLineLimit = 2048;
            ++evidenceObservations;
            const bool evidenceStatus = evidenceObservations <= 3 || evidenceObservations % 600 == 0;
            // R835 NR timing: reuse existing CPU/GPU timestamps only. This
            // diagnostic has no route/gate/configuration or GPU-work authority.
            static DlssNrStageTiming::Accounting nrTiming;
            static unsigned nrTimingExports=0;
            if (frame.IndependentCommands && !vulkanGame)
            {
                nrTiming.Observe(DetailReuse::ledger,frame.NativeSceneRoute,g_frames);
                if (evidenceStatus && nrTimingExports<64)
                {
                    ++nrTimingExports;
                    for (size_t stage=0;stage<nrTiming.stages.size();++stage)
                    {
                        const auto& t=nrTiming.stages[stage];
                        const auto& c=t.lastCpu;const auto& g=t.lastGpu;
                        LOG_INFO("R835 NR timing: pid={} generation={} owner=0x{:x} config={} nativeScene={} observeDispatch={} stage={} cpuCount={} cpuInclusiveNs={} cpuExclusiveNs={} cpuMaxNs={} gpuCount={} gpuSumNs={:.3f} gpuMaxNs={:.3f} lost={} invalid={} cpuDispatch={} cpuBeginNs={} cpuEndNs={} gpuDispatch={} gpuBeginTicks={} gpuEndTicks={} queueHz={} list=0x{:x} queue=0x{:x} fenceTarget={} fenceCompleted={} export={}/64 cpuClock=steady_wall_not_scheduled gpuClock=queue_timestamp nested=true no_authority=true",
                            GetCurrentProcessId(),nrTiming.generation,nrTiming.epoch.owner,nrTiming.epoch.config,
                            nrTiming.nativeScene,g_frames,stage,t.cpuCount,t.cpuInclusiveNs,t.cpuExclusiveNs,
                            t.cpuMaxNs,t.gpuCount,static_cast<double>(t.gpuSumNs),static_cast<double>(t.gpuMaxNs),
                            nrTiming.dropped,nrTiming.invalid,c.identity.dispatch,c.cpuBeginNs,c.cpuEndNs,
                            g.identity.dispatch,g.gpuBeginTicks,g.gpuEndTicks,g.queueHz,g.identity.list,
                            g.identity.queue,g.fenceTarget,g.fenceCompleted,nrTimingExports);
                    }
                }
            }
            else nrTiming.Suspend();
            // Scalar export shares the existing cadence/sink. At most 64 lines
            // per process, never one line per layer/frame and no new flush.
            static unsigned cadenceEvidenceLines = 0;
            if (evidenceStatus && cadenceEvidenceLines < 64)
            {
                ++cadenceEvidenceLines;
                const auto& account = DetailReuse::ledger;
                const auto& reuse = DetailReuse::reuseEvidence;
                const auto feedback = DetailHistory::Status();
                LOG_INFO("DLSS-NR cadence recorded owner=0x{:x} config={} picture={} dispatch={} queue=0x{:x} list=0x{:x} listGen={} modelCalls={} modelFailures={} reuseFull={} reuseAccepted={} reuseRefused={} requested={} intervalUsed={} cacheReason={} sourceOrdinal={} sourceFenceTarget={} sourceFenceCompleted={} sourceQueueOrdered={} pendingRecordings={} targetFence={} slotInFlight={} bytesUpperBound={} exposureUnknown={} fenceUnknown={} slotBusy={} byteCap={} gpuCompletionSamples={} colourSize={}x{} workSize={}x{} motionRect={},{}+{}x{} modelMvScale={},{} reuseMvScale={},{} coordinateKey={} motionIsPictureFlow={} nativePhaseVerified={} historyReadSlot={} historyWriteSlot={} captureRecorded={} sourceOrdinal_scope=nr_reuse_source nativeSrJoin={} srGeneration={} srSourceFrame={} srPictureSerial={} "
                    "detailFeedbackRequested={} detailFeedbackActive={} detailFeedbackHistoryUsable={} detailFeedbackRecorded={} detailFeedbackPublished={} detailFeedbackQueueOrdered={} detailFeedbackSource={} detailFeedbackReason={} detailFeedbackPending={} detailFeedbackBytes={} "
                    "historyReadiness={} recordingReadiness={} sourceFenceObject=0x{:x} orderedNativeQueue={} producerNativeGuideContract={} "
                    "feedbackRequested={} feedbackMode={} guideGate={} producerDepthGuides={} producerFlowGuides={} feedbackActive={} feedbackHistoryUsable={} feedbackFusionRecorded={} feedbackDurationMs={} feedbackCoeff={} feedbackMaxAgeMs={} feedbackStrengthLimit={} feedbackReset={} feedbackDepth={} completedRetirementsOnly={} "
                    "sceneModelGuides={} sceneModelMotion={} conditionalSceneGeometry={} sceneSource={} sceneGuideGate={} guideMappingVersion=1 "
                    "modelMode={} modelDispatch={} modelCallsThisDispatch={} modelFailuresThisDispatch={} "
                    "modelLastPass={} modelLastResult={} modelOutcome={} modelPassesCompleted={} modelPassesPlanned={} historyAnswerComplete={} modelDepth=0x{:x} modelMV=0x{:x} "
                    "modelDepthRect={},{}+{}x{} modelMVRect={},{}+{}x{} modelSize={}x{} "
                    "modelInput_scope=last_actual_evaluate_this_dispatch modelGpuComplete=UNKNOWN "
                    "sr_to_backbuffer_pixels=UNKNOWN presented=UNKNOWN queueWait=UNKNOWN gpuExclusive=UNKNOWN "
                    "watchedOverflow={} watchedOverflowPeak={} retiredEntries={} trackedRecordings={} registryHalted={} exportLine={}/64",
                    reuse.identity.owner, reuse.identity.config, reuse.identity.pictureOrdinal, g_frames,
                    reuse.identity.queue, reuse.identity.list, reuse.identity.listGeneration,
                    account.modelCalls, account.modelFailures, account.reuseFull, account.reuseAccepted,
                    account.reuseRefused, reuse.intervalRequested, reuse.intervalUsed,
                    DlssNrCadence::CacheReasonName(reuse.cacheReason), reuse.sourceOrdinal, reuse.sourceFence,
                    reuse.sourceFenceCompleted, reuse.sourceQueueOrdered, reuse.pendingRecordings,
                    DetailReuse::temporalRecording.submitted ? DetailReuse::temporalRecording.value : 0,
                    reuse.slotInFlight, reuse.bytes,
                    account.cacheReasons[static_cast<size_t>(DlssNrCadence::CacheReason::ExposureUnknown)],
                    account.cacheReasons[static_cast<size_t>(DlssNrCadence::CacheReason::FenceUnknown)],
                    account.cacheReasons[static_cast<size_t>(DlssNrCadence::CacheReason::SlotInFlight)],
                    account.cacheReasons[static_cast<size_t>(DlssNrCadence::CacheReason::ByteCap)],
                    account.gpuCompletionObserved, width, height, workWidth, workHeight,
                    reuseFrame.motionBaseX, reuseFrame.motionBaseY, motionWidth, motionHeight,
                    evalMvScaleX, evalMvScaleY, reuseFrame.mvScaleX, reuseFrame.mvScaleY,
                    coordinateKey, frame.MotionIsPictureFlow, nativePhase.verified,
                    DetailReuse::cur, DetailReuse::temporalRecording.write,
                    DetailReuse::temporalRecording.publish, nativeInputObservation!=nullptr,
                    nativeInputObservation?nativeInputObservation->generation:0,
                    nativeInputObservation?nativeInputObservation->sourceFrame:0,
                    nativeInputObservation?nativeInputObservation->pictureSerial:0,
                    feedback.requested, feedback.active, feedback.historyUsable,
                    feedback.recorded, feedback.published, feedback.queueOrdered,
                    feedback.historySource, feedback.reason, feedback.pending, feedback.bytes,
                    DetailReuse::historyReadiness, DetailReuse::recordingReadiness,
                    DetailReuse::sourceFenceIdentity,
                    reuseFrame.orderedNativeQueue, frame.NativeGuideContractVerified,
                    (cfg.DlssNrPresentedTemporalDetail.value_or_default() || cfg.DlssNrReconstruction.value_or_default()),
                    cfg.DlssNrReconstruction.value_or_default() ? "experimental-nr-reconstruction" :
                    reuseFrame.independentFeedbackRequested ? "independent-full-model-residual" :
                    reuseFrame.sceneGeometryVerified ? "picture-flow-conditional-scene-geometry" :
                    reuseFrame.pictureFlowReuseVerified ? "picture-flow-source-interval-no-depth" :
                    reuseFrame.pictureFlowFeedbackVerified ? "picture-flow-colour-no-depth" :
                        pictureTemporalQualified ? "picture-depth" :
                        reuseFrame.nativeTemporalRouteRequested ? "native-depth" : "unqualified",
                    !(cfg.DlssNrPresentedTemporalDetail.value_or_default() || cfg.DlssNrReconstruction.value_or_default()) ? "not-requested" :
                    reuseFrame.nativeTemporalRouteRequested ? (nativePhase.verified ? "native-qualified" : nativePhase.reason) :
                    pictureFeedbackQualified ? "qualified" :
                        !reuseFrame.pictureTemporalRouteRequested ? "ordinary-picture-route-unverified" :
                        !frame.PictureTemporalGuidesVerified && !frame.PictureFlowGuidesVerified &&
                            !frame.PictureFlowReuseGuidesVerified ? "producer-guide-contract-not-issued" :
                        "consumer-guide-coordinate-or-mode-unverified",
                    frame.PictureTemporalGuidesVerified, frame.PictureFlowGuidesVerified,
                    reuseFrame.independentFeedbackRequested ? feedback.active :
                        reusePlan.active && reusePlan.temporal && reuseFrame.temporalRequested,
                    reuseFrame.independentFeedbackRequested ? feedback.historyUsable : DetailReuse::decision.historyUsable,
                    reuseFrame.independentFeedbackRequested ? feedback.recorded && feedback.historyUsable :
                        DetailReuse::temporalFusionRecorded,
                    std::min(cfg.DlssNrPresentedTemporalDurationMs.value_or_default(), Config::kPresentedTemporalDurationMaxMs),
                    DetailReuse::params.TemporalHistoryWeight,
                    cfg.DlssNrPresentedTemporalMaxAgeMs.value_or_default(),
                    cfg.DlssNrPresentedTemporalStrength.value_or_default(), reuseFrame.modelReset, reuseFrame.depth != nullptr,
                    reuse.completedRetirementsOnly,
                    sceneModelGuides, sceneModelMotionCanonical, reuseFrame.sceneGeometryVerified, frame.SourceCaptureSerial, sceneGuideGate,
                    reused ? "reuse-no-evaluate" : modelInputSample.calls ? "full-model" : "no-evaluate",
                    modelInputSample.dispatch, modelInputSample.calls, modelInputSample.failures,
                    modelInputSample.lastPass, modelInputSample.lastResult,
                    !modelInputSample.calls ? "not-called" : modelInputSample.failures ? "failure" : "success",
                    completedModelPasses, effectivePasses, historyAnswerComplete,
                    modelInputSample.depth, modelInputSample.motion,
                    modelInputSample.calls ? evalDepthX : 0u, modelInputSample.calls ? evalDepthY : 0u,
                    modelInputSample.calls ? evalGuideW : 0u, modelInputSample.calls ? evalGuideH : 0u,
                    modelInputSample.motionBaseX, modelInputSample.motionBaseY,
                    modelInputSample.calls ? evalMotionW : 0u, modelInputSample.calls ? evalMotionH : 0u,
                    modelInputSample.calls ? layerPlan.For(modelInputSample.lastPass, grid).width : 0u,
                    modelInputSample.calls ? layerPlan.For(modelInputSample.lastPass, grid).height : 0u,
                    DlssNrWatchedLists::g_overflowCount.load(std::memory_order_acquire),
                    DlssNrWatchedLists::g_overflowPeak.load(std::memory_order_relaxed),
                    g_nrGpuWork.RetiredCount(), g_nrGpuWork.Tracked(), g_nrGpuWork.Halted(), cadenceEvidenceLines);
                if (feedback.requested && !feedback.active && feedback.pending &&
                    std::strcmp(feedback.reason, "recording-awaits-completion-and-reset") == 0)
                    DetailReuse::LogNativeRecordingEvidence();
            }
            const auto observe = [&](const char* scope, DlssNrGpuTime* timer,
                                     const std::vector<DlssNrGpuTime::Evidence>& fresh) {
                if (!timer) return;
                const auto status = timer->Status();
                const auto emit = [&]() {
                    if (evidenceLines < evidenceLineLimit) { ++evidenceLines; return true; }
                    ++evidenceSuppressed;
                    return false;
                };
                // Counts describe coverage, never a zero GPU duration for missing samples.
                // Keep status after the sample budget is exhausted so suppression remains visible.
                if (evidenceStatus)
                    LOG_INFO("DLSS-NR GPU evidence status scope={} observeAppFrame={} observeEpoch={} observeDispatch={} fresh={} pending={} recorded={} submitted={} quarantined={} attempts={} sampled={} skipped={} reset={} abandoned={} completed={} invalid={} mapFailed={} frequencyFailed={} signalFailed={} deviceRemoved={} freshOverflow={} evidenceLines={} evidenceLimit={} evidenceSuppressed={} missingReceipt={} awaitingReset={} completion=shared_recording_fence timer_signals=0",
                        scope, State::Instance().frameCount, frame.SubmissionEpoch, g_frames,
                        fresh.size(), status.pending, status.recorded, status.submitted, status.quarantined,
                        status.attempts, status.attempts - status.dropped, status.dropped, status.reset,
                        status.abandoned, status.completed, status.invalid, status.mapFailed,
                        status.frequencyFailed, status.signalFailed, status.deviceRemoved, status.freshOverflow,
                        evidenceLines, evidenceLineLimit, evidenceSuppressed, status.missingReceipt, status.awaitingReset);
                for (const auto& sample : fresh)
                    if ((sample.sequence <= 3 || sample.sequence % 64 == 0 || sample.milliseconds >= 50.0) && emit())
                        LOG_INFO("DLSS-NR GPU evidence completed scope={} observeAppFrame={} observeEpoch={} observeDispatch={} sampleAppFrame={} sampleEpoch={} sampleDispatch={} sameDispatch={} sequence={} beginTicks={} endTicks={} queueHz={} ms={:.4f} list=0x{:x} queue=0x{:x} fence=0x{:x} fenceTarget={} fenceCompleted={}",
                            scope, State::Instance().frameCount, frame.SubmissionEpoch, g_frames,
                            sample.appFrame, sample.submissionEpoch, sample.dispatch,
                            sample.dispatch == g_frames, sample.sequence, sample.beginTicks, sample.endTicks,
                            sample.queueHz, sample.milliseconds, sample.list, sample.queue, sample.fence,
                            sample.fenceTarget, sample.fenceCompleted);
            };
            observe("total", g_gpuTime.get(), totalEvidence);
            observe("model_interval", g_ngxTime.get(), modelEvidence);

            static unsigned long long lastSplitLog = 0;
            if (g_lastGpuTime.has_value() && g_lastNgxTime.has_value() && g_frames - lastSplitLog > 600)
            {
                lastSplitLog = g_frames;
                const auto& total = g_gpuTime->LatestEvidence();
                const auto& model = g_ngxTime->LatestEvidence();
                LOG_INFO("DLSS-NR latest completed intervals: total={:.2f} ms (dispatch {}), model_interval={:.2f} ms (dispatch {}); independently completed, no exclusive remainder inferred; observeDispatch={}",
                         g_lastGpuTime.value(), total ? total->dispatch : 0,
                         g_lastNgxTime.value(), model ? model->dispatch : 0, g_frames);
                if (reusePlan.active)
                {
                    const auto status = DetailReuse::Status();
                    const auto& why = DetailReuse::cadence.Causes();
                    LOG_INFO("DLSS-NR detail reuse: {:.2f} ms per frame on average ({:.2f} to {:.2f}) over the last 16; "
                             "full {}, reused {}, fallback {}, held {}; fallbacks: reset {}, blocked {}, gap {} (last "
                             "step {} of {} allowed), settings changed {}, not recorded {}",
                             status.averageMs, status.lightMs, status.heavyMs, status.full, status.reused,
                             status.fallback, status.held, why.reset, why.blocked, why.gap, why.lastGapStep,
                             why.lastMaxStep, why.changed, why.notRecorded);
                }
            }
        }
    }

    // Put the guide clones this frame copied into back where the next frame's copy expects to find them.
    // A clone this frame did not use (no depth, or a typed guide) is still in COPY_DEST.
    RestoreGuideInputs();

    if (reduced && (!spatial || replaceCorrection) && g_nr.colorSmall != nullptr)
        Barrier(cmdList, g_nr.colorSmall, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    // Leave the staging copy as the next frame expects to find it.
    Barrier(cmdList, g_nr.colorCopy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    device->Release();
}

namespace DlssNr
{
uint64_t BeginExternalSrTiming(ID3D12Device* device, ID3D12GraphicsCommandList* list)
{
    ID3D12CommandList* real = nullptr;
    auto* identity = Util::CheckForRealObject(__FUNCTION__, list, (IUnknown**)&real) ? real : list;
    const void* watched = identity;
    if (!DlssNrWatchedLists::Any(1, &watched)) return 0;
    std::unique_lock lock(g_nrMutex, std::try_to_lock);
    if (!lock || !g_nrGpuWork.Watches(identity)) return 0;
    auto recording = g_nrGpuWork.Recording(device, identity);
    if (!recording) return 0;
    std::lock_guard timerLock(g_externalSrMutex);
    if (g_externalSrDevice.Get() != device)
    {
        g_externalSrTime = std::make_unique<DlssNrGpuTime>(device, "external SR", false, true);
        g_externalSrPublished.Reset();
        g_externalSrDevice = device;
    }
    g_externalSrTime->ReadGpuTime(nullptr);
    for (const auto& sample : g_externalSrTime->TakeFreshEvidence())
        if (sample.beginTicks && sample.queueHz && sample.fenceTarget && sample.fenceCompleted >= sample.fenceTarget)
            PipelineTiming::PublishStage(PipelineTiming::Stage::SrGpu, sample.milliseconds);
    if (!g_externalSrTime->Start(list, recording)) return 0;
    return recording->generation;
}

void EndExternalSrTiming(ID3D12GraphicsCommandList* list, uint64_t generation)
{
    if (!generation) return;
    std::lock_guard timerLock(g_externalSrMutex);
    if (!g_externalSrTime) return;
    ID3D12GraphicsCommandList* real = nullptr;
    auto* identity = Util::CheckForRealObject(__FUNCTION__, list, (IUnknown**)&real) ? real : list;
    const int slot = g_externalSrTime->End(list, generation);
    if (slot >= 0) g_externalSrPublished.Set(static_cast<unsigned>(slot), {identity, generation});
}

static void ExternalSrSubmitting(ID3D12CommandList* const* lists, UINT count, ExternalSrTiming::Batch& batch)
{
    g_externalSrPublished.Capture(lists, count, batch);
}

namespace Late { bool IsZzzProcess(); }

bool TaaSourceOutputOnly() noexcept
{
    return taa::source_output::Selected(taa::OwnsInput());
}

GameRouting::NrPlacement SelectedPlacement()
{
    static const auto game = GameRouting::IdentifyExecutable(Util::ExePath().native());
    const auto& config = *Config::Instance();
    return GameRouting::ResolveNrPlacement(game, TaaSourceOutputOnly(),
        config.DlssNrGenshinPresentPipeline.ReadObserved(), config.DlssNrFinishedPicture.ReadObserved(),
        config.DlssNrRunBeforeSr.ObservedValue(), config.DlssNrDeferredDlss.ObservedValue());
}

bool UsesSourceOutput()
{
    return SelectedPlacement() == GameRouting::NrPlacement::SourceOutput;
}

ZzzFinishedResidual::Route ZzzFinishedResidual::SelectedRoute()
{
    static const auto game = GameRouting::IdentifyExecutable(Util::ExePath().native());
    const auto& state = State::Instance();
    const auto& cfg = *Config::Instance();
    if (game == GameRouting::Identity::Other || state.externalFrameGeneration ||
        native::OpticalFgNrEnabled() || !cfg.DlssNrEnabled.ObservedValue() ||
        SelectedPlacement() != GameRouting::NrPlacement::FinishedPicture)
        return Route::None;
    if (state.swapchainInteropApi == SwapchainInteropApi::Dx11wDx12)
        return Route::Dx11Bridge;
    if (state.swapchainInteropApi == SwapchainInteropApi::None && state.swapchainApi == DX12 &&
        !state.currentD3D11Device)
        return Route::NativeDx12;
    return Route::None;
}

namespace Late { bool CaptureResidual(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*, float, bool); }
#include "DlssNr_DeferredSr.inl"
std::string DeferredDlssStatus() { return SynchronousDeferredDlssStatus(); }

void RetryAfterFailure()
{
    std::lock_guard nrLock(g_nrMutex);
    g_nr.failed = false;
    g_nr.reason = "";
    g_nr.reset = true;
    EdgeCompression::tracker.Retry();
    if (g_nr.fp8PreparationDevice) DlssNr::Fp8::RetryFailedDx12(g_nr.fp8PreparationDevice.Get());

}

#include "DlssNr_Late.inl"
// One plain-data status channel; menu closed does not stop input or worker progress.
CurrentOutputCaptureInfo CurrentOutputCaptureStatus()
{
    const auto status = DlssNrCurrentOutput::Capture::Instance().GetStatus();
    return { status.revision, status.busy, status.failed, status.message, status.directory };
}

void RequestCurrentOutputCapture(CurrentCaptureKind kind)
{
    auto& capture = DlssNrCurrentOutput::Capture::Instance();
    const auto& state = State::Instance();
    if (kind != CurrentCaptureKind::Output)
    {
        const auto& cfg = *Config::Instance();
        if (ZzzFinishedResidual::SelectedRoute() == ZzzFinishedResidual::Route::None)
        { capture.Unavailable("Mode 101 needs a supported Finished Picture source without external FG"); return; }
        if (cfg.DlssNrHoldFrame.value_or_default() || !ZzzFinishedResidual::WantsFilter(
                cfg.DlssNrReconstruction.value_or_default(), cfg.DlssNrApplyModel.value_or_default(),
                cfg.DlssNrCompare.value_or_default() || cfg.DlssNrDebugView.value_or_default() ||
                cfg.DlssNrShowSkinMask.value_or_default(), cfg.DlssNrReconstructionStrength.value_or_default(),
                cfg.DlssNrReconstructionHistoryMs.value_or_default()))
        { capture.Unavailable("Mode 101 needs active reconstruction with Hold Frame and debug overrides off"); return; }
        if (kind == CurrentCaptureKind::RegionBurst)
            capture.RequestMode101Burst(Util::DllPath().parent_path() / "nr-mode101-bursts");
        else
            capture.Request(Util::DllPath().parent_path() / "nr-mode101-captures", true);
        return;
    }
    if (state.api == Vulkan || state.swapchainApi == Vulkan || state.swapchainInteropApi == SwapchainInteropApi::VkwDx12)
    { capture.Unavailable("Vulkan capture is disabled in this version"); return; }
    // On a true DX12 chain the Present endpoint can capture ordinary output too.
    // DX11 has no authenticated final-colour copy here while NR is disabled.
    if (state.swapchainApi != DX12 && !Config::Instance()->DlssNrEnabled.value_or_default())
    { capture.Unavailable("NR-off DX11 final-output capture is not implemented; DX12 Present supports NR on/off"); return; }
    capture.Request(Util::DllPath().parent_path() / "current-output-captures");
}

void CaptureCurrentPresentOutput(IDXGISwapChain* swapchain, ID3D12CommandQueue* queue)
{
    auto& capture = DlssNrCurrentOutput::Capture::Instance();
    if (!capture.Requested()) return;
    // No waiting on resize or the worker. Scope precedes every local backbuffer
    // reference, including early-return paths, until after the sole submission.
    DlssNrCurrentOutput::Capture::PresentScope captureAdmission;
    if (!captureAdmission) return;
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    const auto& state = State::Instance();
    if (!swapchain || !queue || state.api == Vulkan || state.swapchainApi != DX12 ||
        state.swapchainInteropApi == SwapchainInteropApi::VkwDx12) return;
    // Do not let an auxiliary window/swapchain steal the screenshot request.
    if (!state.currentRealSwapchain || state.currentRealSwapchain != swapchain) return;
    // The caller is LocalPresent's real swapchain/creation queue, after its NR
    // edits, before MenuOverlayDx. Never use State::currentCommandQueue as proof.
    auto* actualQueue = Late::RealQueue(queue);
    Microsoft::WRL::ComPtr<IDXGISwapChain3> chain;
    Microsoft::WRL::ComPtr<ID3D12Resource> output;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (actualQueue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        FAILED(swapchain->QueryInterface(IID_PPV_ARGS(&chain))) ||
        FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&output))) ||
        FAILED(actualQueue->GetDevice(IID_PPV_ARGS(&device)))) return;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
        FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&commands))))
    { capture.RejectPending("Present capture command allocation failed"); return; }
    const auto desc = output->GetDesc();
    const auto colors = SwapchainColorSpace::Read(swapchain);
    DlssNrCurrentOutput::Metadata metadata;
    metadata.epoch = state.frameCount;
    metadata.encoding = !colors ? 0u : colors == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? 4u :
                        colors == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ? 1u :
                        colors == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ? 3u : 0u;
    metadata.colorSpaceKnown = colors.has_value(); metadata.colorSpace = unsigned(colors.value_or(DXGI_COLOR_SPACE_CUSTOM));
    metadata.hdr = metadata.encoding == 1 || metadata.encoding == 4;
    metadata.modelApplicationKnown = false; metadata.selectionKnown = false;
    metadata.debugView = Config::Instance()->DlssNrDebugView.value_or_default();
    metadata.guidePreview = 0; // independent output preview only
    metadata.modelApplied = Config::Instance()->DlssNrEnabled.value_or_default() && Config::Instance()->DlssNrApplyModel.value_or_default();
    metadata.stage = "DX12-current-Present-backbuffer-after-NR-before-Opt-UI";
    // Copy-only private list: never register in the NR registry. Its own fence,
    // exact allocator/queue/list and one-shot closure own every GPU reference.
    if (!capture.Record(commands.Get(), device.Get(), output.Get(), D3D12_RESOURCE_STATE_PRESENT,
            0, 0, unsigned(desc.Width), desc.Height, metadata, {}, actualQueue, allocator.Get(), true, commands.Get()))
    {
        commands->Close();
        return;
    }
    if (FAILED(commands->Close()))
    {
        capture.CancelOwnedRecording(commands.Get());
        return;
    }
    ID3D12CommandList* lists[] { commands.Get() };
    const auto callbacksBefore = finishedPictureSubmitCallbacks;
    const auto previewReceipt=FinishedPictureSubmitting(actualQueue,1,lists);
    actualQueue->ExecuteCommandLists(1, lists);
    if (finishedPictureSubmitCallbacks == callbacksBefore)
        FinishedPictureSubmitted(actualQueue, 1, lists, previewReceipt);
    capture.SealOwned(commands.Get()); // private list has no other consumer or future execution
}



// Reads the game's parameter block and runs the pass on what it finds.
//
// This is the call site's job, not the pass's. A caller that has the resources in hand -- a
// reprojection stage, a frame generation path, anything that is not the upscaler seam -- calls
// RunPass directly and never touches an NGX parameter block.
void EvaluateInternal(ID3D12GraphicsCommandList* cmdList, NVSDK_NGX_Parameter* params,
                      bool beforeUpscale, ID3D12CommandQueue* timingQueue, bool rayReconstruction,
                      unsigned long long submissionEpoch, UpscaleSource source = {}, bool sourceOutput = false,
                      source_colour::Recording* colourRecording = nullptr,
                      const source_colour::BridgeSourceBindings* bridgeBindings = nullptr)
{
    if (UsesSourceOutput() && !sourceOutput) return;
    std::lock_guard<std::recursive_mutex> nrLock(g_nrMutex);
    const Config& cfg = *Config::Instance();
    static uint32_t appliedColourEncoding = 0;
    // Preserve the actual external value: generic invalid-to-Auto fallback must
    // never grant the bounded Genshin contract authority to an unknown setting.
    static uint32_t selectedColourEncoding = 0;
    static uint64_t appliedColourGeneration = 0;
    static bool colourEncodingInitialized = false;
    if (!colourEncodingInitialized)
    {
        const uint32_t configured = cfg.DlssNrColourEncoding.value_or_default();
        selectedColourEncoding = configured;
        appliedColourEncoding = DlssNrSettingsQueue::IsValidColourEncoding(configured) ? configured : 0;
        if (!DlssNrSettingsQueue::IsValidColourEncoding(configured))
            LOG_WARN("DLSS-NR colour encoding ini_value_invalid={} ; using automatic decoding", configured);
        colourEncodingInitialized = true;
    }
    uint32_t queuedColourEncoding = 0;
    uint64_t queuedColourGeneration = 0;
    if (DlssNrSettingsQueue::ConsumeColourEncoding(queuedColourEncoding, queuedColourGeneration) &&
        queuedColourGeneration > appliedColourGeneration)
    {
        selectedColourEncoding = queuedColourEncoding;
        appliedColourEncoding = queuedColourEncoding;
        appliedColourGeneration = queuedColourGeneration;
    }
    static_assert(DlssNrColourEncoding::kAuto==0,"Genshin external Auto selector must stay synchronized");

    static unsigned lastPrecision=0;
    const unsigned precision=cfg.DlssNrPrecision.value_or_default();
    if(lastPrecision!=precision)
    {
        RetryAfterFailure();
        DeferredSr::Cancel();
        lastPrecision = precision;
    }
    DlssNrNative::SetPrecision(precision);
    const unsigned finishedMode = sourceOutput || !cfg.DlssNrFinishedPicture.value_or_default() ? 0u :
        (cfg.DlssNrRunBeforeSr.value_or_default() || cfg.DlssNrDeferredDlss.value_or_default()) ? 2u : 1u;
    static unsigned lastFinishedMode = 0;
    if (lastFinishedMode != finishedMode)
    {
        g_nr.reset = true;
        if (g_gpuTime) g_gpuTime->ClearLast();
        if (g_ngxTime) g_ngxTime->ClearLast();
        g_lastGpuTime.reset(); PublishNrGpuTiming(std::nullopt);
        g_lastNgxTime.reset();
        Late::Cancel();
        DeferredSr::Cancel();
        lastFinishedMode = finishedMode;
    }
    if (finishedMode)
    {
        if (!cfg.DlssNrEnabled.value_or_default())
        { DeferredSr::Cancel(); Late::Cancel(); return; }
        if (timingQueue || State::Instance().swapchainInteropApi != SwapchainInteropApi::None)
        {
            DeferredSr::Cancel();
            // The explicit DX11 capture/present endpoint owns mode 1. Internal SR
            // callbacks must leave its pending guides and temporal history intact.
            if (PreserveFinishedBridgeOwner(finishedMode,
                    State::Instance().swapchainInteropApi == SwapchainInteropApi::Dx11wDx12))
            {
                static bool reportedBridgeOwner = false;
                if (!reportedBridgeOwner)
                {
                    reportedBridgeOwner = true;
                    LOG_INFO("DLSS-NR finished picture: internal SR callback preserves DX11 bridge ownership");
                }
                return;
            }
            Late::Cancel();
            Late::Say("This option needs a native DirectX 12 game.");
            return;
        }
        // Before the pre-SR model and private DLSS run, so nothing is computed that cannot be composed.
        if (Late::PausedForGameFrameGeneration() && !Late::ZzzGameFrameGenerationStale())
        {
            DeferredSr::Cancel(); Late::Cancel(!Late::ComposeOnGameFg());
            if (!Late::ComposeOnGameFg())
                Late::Say(Late::pausedForGameFg);
            if (finishedMode == 2) DeferredSr::Say("paused: the game's own frame generation is on");
            return;
        }
        if (finishedMode == 2)
        {
            if (rayReconstruction)
            { DeferredSr::Cancel(); Late::Cancel(); Late::Say("Running the model before SR with this option does not support Ray Reconstruction."); return; }
            if (cmdList && params)
            {
                const auto submitted = State::Instance().frameCount;
                const auto epoch = g_nrSeamClock.AtSeam(beforeUpscale, false, submitted);
                if (beforeUpscale) DeferredSr::Before(cmdList, params, epoch, submitted, nullptr, source);
                else DeferredSr::After(cmdList, params, epoch);
            }
        }
        else
        {
            DeferredSr::Cancel();
            if (beforeUpscale) Late::Capture(cmdList, params, rayReconstruction, false, 0, false, source);
        }
        return;
    }
    Late::PrepareDirectEvaluation(sourceOutput);
    if (sourceOutput || !cfg.DlssNrEnabled.value_or_default() || !cfg.DlssNrDeferredDlss.value_or_default() || rayReconstruction)
    {
        DeferredSr::Cancel();
        if (rayReconstruction && cfg.DlssNrEnabled.value_or_default() && cfg.DlssNrDeferredDlss.value_or_default())
            DeferredSr::Say("inactive: Ray Reconstruction; using ordinary before/after NR placement");
    }
    else
    {
        if (cmdList != nullptr && params != nullptr)
        {
            const auto submitted = timingQueue != nullptr ? submissionEpoch : State::Instance().frameCount;
            const auto epoch = g_nrSeamClock.AtSeam(beforeUpscale, timingQueue != nullptr, submitted);
            if (beforeUpscale)
                DeferredSr::Before(cmdList, params, epoch, submitted, timingQueue, source);
            else
                DeferredSr::After(cmdList, params, epoch);
        }
        return;
    }

    if (!cfg.DlssNrEnabled.value_or_default())
    {
        ReportSkipOnce("it is switched off");
        return;
    }

    if (cmdList == nullptr || params == nullptr)
    {
        ReportSkipOnce("no command list or no parameter block");
        return;
    }

    // Both SR and RR+SR use the same placement control. Unsupported colour subrects
    // retain the common post-upscale fallback; RR identity only separates history
    // and prevents using the SR-only deferred-residual experiment on an RR feature.
    // Skipped entirely while RR is active: configuredBefore below forces post-SR regardless of
    // this result, so there is nothing to gain from the GetResource/GetDesc work every frame.
    // A Tune runs after SR while Before SR is set, and NR goes back before SR when it ends (TuneRunsAfterSr).
    const bool tuneAfterSr = cfg.DlssNrRunBeforeSr.value_or_default() &&
                             DlssNrExposureCalibrate::TuneRunsAfterSr(DlssNrExposureCalibrate::TheRun(), GetTickCount64());
    const bool beforeSrSet = !sourceOutput && cfg.DlssNrRunBeforeSr.value_or_default() && !tuneAfterSr;

    // NR failing while a Tune moved it after SR (the model does not fit at output size, say) is a failure of that
    // placement, not of the user's: back before SR, it tries once more.
    {
        static bool failedAfterSrForTune = false;
        if (tuneAfterSr && g_nr.failed)
        {
            failedAfterSrForTune = true;
        }
        else if (!tuneAfterSr && failedAfterSrForTune)
        {
            failedAfterSrForTune = false;
            if (g_nr.failed)
            {
                LOG_WARN("DLSS-NR: failed after SR during Tune ({}); back before SR, trying again", g_nr.reason);
                RetryAfterFailure();
            }
        }
    }

    bool preSrCompatible = true;
    if (beforeSrSet && !rayReconstruction)
    {
        ID3D12Resource* preColor = GetResource(params, NVSDK_NGX_Parameter_Color, "DLSSD.Color");
        unsigned int renderWidth = 0, renderHeight = 0, colorBaseX = 0, colorBaseY = 0;
        params->Get(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, &renderWidth);
        params->Get(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, &renderHeight);
        params->Get(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, &colorBaseX);
        params->Get(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, &colorBaseY);

        if (preColor == nullptr)
        {
            preSrCompatible = false;
        }
        else
        {
            const D3D12_RESOURCE_DESC colorDesc = preColor->GetDesc();
            const unsigned int allocationWidth = (unsigned int) colorDesc.Width;
            const unsigned int allocationHeight = colorDesc.Height;
            const auto active = PreSrColorExtent(colorDesc, renderWidth, renderHeight, colorBaseX, colorBaseY);
            preSrCompatible = active.has_value();

            if (active && (active->width != allocationWidth || active->height != allocationHeight))
            {
                static bool reportedPadding = false;
                if (!reportedPadding)
                {
                    reportedPadding = true;
                    LOG_INFO("DLSS-NR before SR: staging active {}x{} from padded Color allocation {}x{}; "
                             "only the active rectangle is copied back. Model size follows active size and WorkingScale.",
                             active->width, active->height, allocationWidth, allocationHeight);
                }
            }

            if (!preSrCompatible)
            {
                static bool warnedSubrect = false;
                if (!warnedSubrect)
                {
                    warnedSubrect = true;
                    LOG_WARN("DLSS-NR before SR requires a valid origin-zero active rectangle inside a "
                             "single-sample 2D Color texture; got allocation {}x{}, active {}x{} at {},{}. "
                             "Falling back after SR.",
                             allocationWidth, allocationHeight, renderWidth, renderHeight, colorBaseX,
                             colorBaseY);
                }
            }
        }
    }

    // Ray Reconstruction already denoises the frame before either NR seam runs, so placing NR
    // before it only exposes the edit to RR's own denoise pass -- which cannot tell a deliberate
    // edit from noise it is trained to remove unless the edit is motion-consistent across frames
    // the way real scene detail is. Running NR after RR sidesteps that entirely: RR active forces
    // post-SR placement unconditionally, regardless of the RunBeforeSR setting.
    const bool configuredBefore = beforeSrSet && preSrCompatible && !rayReconstruction;

    // Where NR would run without a Tune, for the run's wait (CalibrationSituation): kept from before the Tune moved it.
    if (!tuneAfterSr)
        g_nr.beforeSrPlacement = configuredBefore;

    if (!sourceOutput && configuredBefore != beforeUpscale)
        return;

    // Which of the game's APIs this evaluate arrived through.
    //
    // Says out loud what was previously only reasoned about: an FSR or XeSS title reaches this pass
    // transitively, because those shims call OptiScaler's own NVSDK_NGX_D3D12_EvaluateFeature and
    // this pass hangs off that. Nothing needed adding to the shims -- a call there would run the
    // model twice -- but "nothing needed adding" is a claim, and this is the line that checks it.
    {
        static ApiUpscalerInput saidApi = (ApiUpscalerInput) -1;
        const ApiUpscalerInput api = State::Instance().currentInputApiName;

        if (saidApi != api)
        {
            saidApi = api;
            LOG_INFO("DLSS-NR reached through the game's {} input", ApiUpscalerInputName(api));
        }
    }

    ID3D12Resource* output = GetResource(params, NVSDK_NGX_Parameter_Output, "DLSSD.Output");
    ID3D12Resource* target = beforeUpscale
                                 ? GetResource(params, NVSDK_NGX_Parameter_Color, "DLSSD.Color")
                                 : output;
    ID3D12Resource* depth = GetResource(params, NVSDK_NGX_Parameter_Depth, "DLSSD.Depth");
    ID3D12Resource* motion = GetResource(params, NVSDK_NGX_Parameter_MotionVectors, "DLSSD.MotionVectors");

    // Depth is optional -- NVIDIA's own retail DLL treats it as a refinement of motion-vector dilation at
    // object edges, not a required input, and it is null in every known capture including NVIDIA's own
    // native integration. Without colour/output or motion there is nothing to run on; that is not a
    // failure -- some evaluates legitimately carry none of it -- so it stays quiet and tries again next frame.
    if (target == nullptr || motion == nullptr)
    {
        ReportSkipOnce(target == nullptr ? (beforeUpscale ? "the parameters carried no color texture"
                                                          : "the parameters carried no output texture")
                                         : "the parameters carried no motion vectors");
        return;
    }

    unsigned int createFlags = source.featureFlags;
    if (!source.featureFlagsKnown)
        params->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, &createFlags);

    DlssNrFrameInfo frame {};
    frame.ColourRecording = colourRecording;
    frame.BridgeSourceGuidesMatchEvaluate = sourceOutput && !rayReconstruction && bridgeBindings &&
        bridgeBindings->Matches({source.virtualContext, source.ngxHandle, source.virtualGeneration, submissionEpoch,
            cmdList, timingQueue, output, depth, motion});
    frame.PreviewIndependentCommands = source.ownedPreviewRecording == cmdList && cmdList &&
        cmdList->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT;
    frame.DepthInverted = (createFlags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
    frame.MotionVectorsLowResolution = (createFlags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
    if (output != nullptr)
    {
        frame.OutputWidth = (unsigned int) output->GetDesc().Width;
        frame.OutputHeight = output->GetDesc().Height;
    }
    unsigned int outputWidth = 0, outputHeight = 0;
    params->Get(NVSDK_NGX_Parameter_OutWidth, &outputWidth);
    params->Get(NVSDK_NGX_Parameter_OutHeight, &outputHeight);
    if (outputWidth && outputHeight)
    {
        frame.OutputWidth = outputWidth;
        frame.OutputHeight = outputHeight;
    }
    frame.BeforeUpscale = beforeUpscale;
    frame.RayReconstruction = rayReconstruction;
    frame.SubmissionEpoch = timingQueue != nullptr ? submissionEpoch : State::Instance().frameCount;

    // Color and Output may use different formats even though DLSS treats them as the same frame colour
    // space. Output is the stable authority across injection points; target is only a fallback for a
    // malformed parameter block.
    ID3D12Resource* colourAuthority = beforeUpscale ? target : (output != nullptr ? output : target);
    // Finished Picture decodes the screen, not this evaluate, and reports its own choice.
    ApplyColourEncoding(frame, appliedColourEncoding,
                        (source.effectiveColorCreateFlags.value_or(createFlags) & NVSDK_NGX_DLSS_Feature_Flags_IsHDR) != 0,
                        source.syntheticColorFlagKnown.value_or(true),
                        colourAuthority != nullptr ? colourAuthority->GetDesc().Format : DXGI_FORMAT_UNKNOWN,
                        sourceOutput || !Config::Instance()->DlssNrFinishedPicture.value_or_default());{
        unsigned int gameReset = 0;

        if (params->Get(NVSDK_NGX_Parameter_Reset, &gameReset) == NVSDK_NGX_Result_Success)
            frame.Reset = gameReset != 0;
    }

    // Read numeric facts from this exact Evaluate and the live feature. Diagnostic
    // observations are never a capability for source identity or GPU retirement.
    EvaluateGuides::Read(frame, *params, source, depth, motion);
    frame.DepthIsPictureAligned = source.preparedRasterGuides;
    frame.MotionIsPictureAligned = source.preparedRasterGuides;
    if (beforeUpscale || sourceOutput)
    {
        frame.SourceOutput = sourceOutput;
        frame.FullModelRequired = sourceOutput;
        frame.NativePreSrRoute = beforeUpscale;
        frame.NativeSceneRoute = true;
        frame.NativePreSrOwner[0] = source.ngxHandle;
        frame.NativePreSrOwner[1] = reinterpret_cast<uintptr_t>(source.virtualContext);
        frame.NativePreSrOwner[2] = source.virtualGeneration;
        // Use the actual producer's source clock. Counting only NR calls would
        // hide skipped sources and pair one-frame MV with older history.
        // Callers without a real source ordinal keep fresh NR.
        frame.SourceCaptureSerial = submissionEpoch;
        frame.SourceAttemptSerial = submissionEpoch;
        frame.SourceCaptureEpoch = source.virtualGeneration;
        // DX11-on-12 supplies its actual producer queue. A native caller that
        // only has a global queue hint keeps fresh NR until it proves an owner.
        frame.NativePresentQueueIdentity = timingQueue;
        // This call holds the live provider and its Color/guide parameters. A
        // counter, a cached descriptor or a global queue cannot replace that.
        frame.NativeBaseIdentityVerified = source.virtualContext != nullptr &&
            source.virtualGeneration != 0 && source.virtualGeneration != UINT64_MAX &&
            GetResource(params, beforeUpscale ? NVSDK_NGX_Parameter_Color : NVSDK_NGX_Parameter_Output,
                beforeUpscale ? "DLSSD.Color" : "DLSSD.Output") == target &&
            EvaluateGuides::Fits(target, 0, 0, sourceOutput ? frame.OutputWidth : frame.RenderSubrectWidth,
                sourceOutput ? frame.OutputHeight : frame.RenderSubrectHeight);
        if (sourceOutput)
            std::copy(std::begin(frame.NativePreSrOwner), std::end(frame.NativePreSrOwner), frame.SceneGuideOwner);
        frame.NativeCurrentDepthVerified = frame.NativeBaseIdentityVerified &&
            EvaluateGuides::Fits(depth, frame.DepthSubrectBaseX, frame.DepthSubrectBaseY,
                frame.RenderSubrectWidth, frame.RenderSubrectHeight);
        frame.NativeRouteConventionVerified = frame.NativeBaseIdentityVerified && frame.NativeGuideMetadataKnown;
    }

    // Consume immutable source-frame/profile values rather than mutable provider flags.
    // The identity domain sets the actual encode/resolve passthrough path.
    {
        float preExposure = 0.0f;
        const bool havePre =
            params->Get(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, &preExposure) == NVSDK_NGX_Result_Success;

        void* exposureTex = nullptr;
        params->Get(NVSDK_NGX_Parameter_ExposureTexture, &exposureTex);

        frame.ExposureTexture = exposureTex;
        frame.PreExposure = havePre && preExposure > 1e-6f ? preExposure : 1.0f;

        g_nr.exposureOfferedNow = exposureTex != nullptr;
        g_nr.exposureEverOffered = g_nr.exposureEverOffered || g_nr.exposureOfferedNow;
        g_nr.exposureFrames++;

        const bool autoExposureFlag = (createFlags & NVSDK_NGX_DLSS_Feature_Flags_AutoExposure) != 0;

        struct ExposureReport
        {
            bool valid;
            float pre;
            bool havePre;
            bool haveTexture;
            bool autoFlag;
        };

        static ExposureReport logged {};
        const ExposureReport now { true, havePre ? preExposure : 0.0f, havePre, exposureTex != nullptr,
                                   autoExposureFlag };

        if (!logged.valid || logged.havePre != now.havePre || logged.haveTexture != now.haveTexture ||
            logged.autoFlag != now.autoFlag ||
            std::abs(logged.pre - now.pre) > std::max(0.01f * std::abs(now.pre), 1e-4f))
        {
            logged = now;
            LOG_INFO("DLSS-NR exposure from the game: DLSS.Pre.Exposure {}, ExposureTexture {}, "
                     "auto-exposure flag {}",
                     now.havePre ? std::to_string(now.pre) : std::string("not supplied"),
                     now.haveTexture ? "supplied" : "not supplied", now.autoFlag ? "set" : "clear");
        }

        // The value itself, once it has come back off the GPU. Separate from the line above because
        // that one says what the game offers and this one says what it actually reads -- and because
        // the reading arrives three frames after the offer.
        static float loggedExposure = -1.0f;

        if (g_nr.gameExposure > 1e-6f &&
            std::abs(loggedExposure - g_nr.gameExposure) > std::max(0.02f * g_nr.gameExposure, 1e-5f))
        {
            loggedExposure = g_nr.gameExposure;
            LOG_INFO("DLSS-NR game exposure {:.5f} (pre-exposure {:.3f}) -> white point would be {:.2f}",
                     g_nr.gameExposure, g_nr.gamePreExposure, g_nr.gamePreExposure / g_nr.gameExposure);
        }

        // The scan's number, on the same cadence, so one log carries both.
        //
        // This is the whole validation. In a game that hands over an exposure texture there is a
        // known-correct value; if the scan's candidate tracks it, the scan found the right buffer
        // rather than merely a moving one, and can be trusted where a game hands over nothing.
        // Comparing two numbers after the fact needs both written down, and until now the scan's
        // value existed only in a menu nobody can read while playing.
        {
            int which = 0;
            float low = 0.0f, high = 0.0f;
            const float scanned = DlssNr::ExposureScan::BestValue(&which, &low, &high);

            static float loggedScan = -1.0f;

            if (scanned > 0.0f && std::abs(loggedScan - scanned) > std::max(0.02f * scanned, 1e-6f))
            {
                loggedScan = scanned;

                if (g_nr.gameExposure > 1e-6f)
                    LOG_INFO("DLSS-NR exposure scan: candidate {} = {:.5f} ({:.5f}..{:.5f})  |  the "
                             "game's own exposure is {:.5f}  |  ratio {:.4f}",
                             which, scanned, low, high, g_nr.gameExposure, scanned / g_nr.gameExposure);
                else
                    LOG_INFO("DLSS-NR exposure scan: candidate {} = {:.5f} ({:.5f}..{:.5f})  |  this "
                             "game supplies no exposure to compare against",
                             which, scanned, low, high);
            }
        }
    }

    // The upscaler's inputs are at render resolution while colour and output are at display
    // resolution; the model takes that as a subrect per resource, which the pass reads from the
    // resources themselves.
    ID3D12Device* device = nullptr;

    if (FAILED(target->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr)
    {
        ReportSkipOnce("the output texture belongs to no D3D12 device");
        return;
    }

    // The pass is the object, so the caller holds it. Built once, on the device the frame is on.
    if (g_compose == nullptr)
        g_compose = std::make_unique<DlssNr_Dx12>("Neural Rendering", device);

    device->Release();

    if (g_compose == nullptr)
    {
        ReportSkipOnce("the pass could not be created");
        return;
    }

    g_compose->Dispatch(cmdList, target, depth, motion, target, frame, timingQueue);
}

void EvaluateAfterUpscale(ID3D12GraphicsCommandList* cmdList, NVSDK_NGX_Parameter* params,
                          ID3D12CommandQueue* timingQueue, bool rayReconstruction,
                          unsigned long long submissionEpoch, UpscaleSource source)
{
    EvaluateInternal(cmdList, params, false, timingQueue, rayReconstruction, submissionEpoch, source);
}

void EvaluateZzzSourceOutput(uint64_t, ID3D12GraphicsCommandList*, NVSDK_NGX_Parameter*,
                             ID3D12Resource*, UpscaleSource, bool, std::optional<D3D12_RESOURCE_STATES>)
{}

source_colour::Result EvaluateSourceOutput(ID3D12GraphicsCommandList* cmdList, NVSDK_NGX_Parameter* params,
                          ID3D12Resource* recordedOutput, ID3D12CommandQueue* queue,
                          unsigned long long sourceOrdinal, bool rayReconstruction, UpscaleSource source,
                          const source_colour::BridgeSourceBindings* bridgeBindings)
{
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    if (!UsesSourceOutput() || !cmdList || !queue || !params || !recordedOutput ||
        !sourceOrdinal || sourceOrdinal == UINT64_MAX || !source.virtualContext ||
        !source.virtualGeneration || source.virtualGeneration == UINT64_MAX ||
        GetResource(params, NVSDK_NGX_Parameter_Output, "DLSSD.Output") != recordedOutput) return source_colour::Result::Unknown;
    // Selection suppresses duplicate Present/FG models; only this live typed
    // TAA bridge invocation can authorize a TAA source write. Metadata is not a capability.
    if (taa::source_output::Selected(taa::OwnsInput()) &&
        !taa::source_output::Authorized(source.virtualGeneration)) return source_colour::Result::Unknown;
    source_colour::Recording recording;
    EvaluateInternal(cmdList, params, false, queue, rayReconstruction, sourceOrdinal, source, true, &recording, bridgeBindings);
    const bool written = recording.resolved;
    Late::Say(!Config::Instance()->DlssNrEnabled.value_or_default() ? "NR is switched off." :
        written ? "SR output -> NR -> detail retention; game composition follows." :
        recording.modified ? "Source colour changed by LUT/hold; final NR resolve was not recorded." :
                  "Preparing NR; keeping the current SR output.");
    // Startup/route changes may need more than three submissions. Publish the
    // first actual resolve in each source generation as well as sparse samples.
    // These identities are diagnostic only and retain no GPU objects.
    static const void* reportedContext = nullptr;
    static uint64_t reportedGeneration = 0;
    static bool reportedWrite = false;
    if (reportedContext != source.virtualContext || reportedGeneration != source.virtualGeneration)
    {
        reportedContext = source.virtualContext;
        reportedGeneration = source.virtualGeneration;
        reportedWrite = false;
    }
    const bool firstWrite = written && !reportedWrite;
    reportedWrite |= written;
    if (sourceOrdinal <= 3 || sourceOrdinal % 300 == 0 || firstWrite)
        LOG_INFO("F6 source NR: source={} generation={} output={} list={} queue={} written={} mutation={} stage=sr-output same_recording=true present_model=false",
            sourceOrdinal, source.virtualGeneration, (void*)recordedOutput, (void*)cmdList, (void*)queue, written, unsigned(recording.Outcome()));
    return recording.Outcome();
}

void EvaluateBeforeUpscale(ID3D12GraphicsCommandList* cmdList, NVSDK_NGX_Parameter* params,
                           ID3D12CommandQueue* timingQueue, unsigned long long submissionEpoch,
                           bool rayReconstruction, UpscaleSource source)
{
    EvaluateInternal(cmdList, params, true, timingQueue, rayReconstruction, submissionEpoch, source);
}

// The pass. Resources in, nothing read from anywhere the caller cannot see.

void ProbeD3D11(void* d3d11Device)
{
    static bool done = false;

    if (done || d3d11Device == nullptr)
        return;

    // Every other entry point in this file takes the lock before touching g_nr; this one was reaching
    // EnsureForwarder without it.
    std::lock_guard<std::recursive_mutex> nrLock(g_nrMutex);

    // Opt in only. See the note on DlssNrProbeD3D11: this is the one call in the pass that reaches
    // into a subsystem on the game's own device rather than reading something we already hold.
    if (!Config::Instance()->DlssNrProbeD3D11.value_or_default())
        return;

    done = true;

    if (!EnsureForwarder())
        return;

    auto probe = (int (*)(const wchar_t*)) GetProcAddress(g_nr.forwarder, "dlssnr_d3d11_probe");
    auto init = (int (*)(const wchar_t*, const wchar_t*, void*, int, int*, int*)) GetProcAddress(
        g_nr.forwarder, "dlssnr_d3d11_init");

    if (probe == nullptr || init == nullptr)
    {
        LOG_INFO("DLSS-NR D3D11: this forwarder has no D3D11 probe");
        return;
    }

    auto snippet = Util::FindFilePath(g_dllDir, "nvngx_dlssnr.dll");

    if (!snippet.has_value())
        snippet = Util::FindFilePath(Util::ExePath().remove_filename(), "nvngx_dlssnr.dll");

    if (!snippet.has_value())
        return;

    // Four bits, one per entry point: init 1, create 2, evaluate 4, release 8.
    const int bits = probe(snippet->wstring().c_str());

    // And the question NGX has an API for. Asked first because it creates nothing: if the feature
    // declines D3D11 here, that is the feature's own answer rather than our reading of a failed init.
    auto requirements = (int (*)(const wchar_t*, void*, unsigned int*, unsigned int*, unsigned int*))
        GetProcAddress(g_nr.forwarder, "dlssnr_d3d11_requirements");

    if (requirements != nullptr)
    {
        // The adapter the game is actually running on. Without it the query answers
        // AdapterUnsupported, which looks like a verdict on the hardware and is really a verdict on
        // the question -- that is what the first attempt got, on a 5080.
        IDXGIAdapter* adapter = nullptr;
        IDXGIFactory1* factory = nullptr;

        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory != nullptr)
            factory->EnumAdapters(0, &adapter);

        unsigned int supported = 0xFFFFFFFFu;
        unsigned int minArch = 0;
        unsigned int minOs = 0;
        const int rc = requirements(snippet->wstring().c_str(), adapter, &supported, &minArch, &minOs);

        const char* meaning = supported == 0        ? "SUPPORTED"
                              : (supported & 16)    ? "NotImplemented -- the feature has no D3D11 path"
                              : (supported & 4)     ? "AdapterUnsupported"
                              : (supported & 2)     ? "DriverVersionUnsupported"
                              : (supported & 8)     ? "OSVersionBelowMinimum"
                              : (supported & 1)     ? "CheckNotPresent"
                                                    : "unknown";

        LOG_WARN("DLSS-NR D3D11: GetFeatureRequirements {} ({}), FeatureSupported 0x{:X} -- {}. "
                 "minimum architecture 0x{:X}, minimum OS 0x{:X}",
                 rc, NgxResultName((unsigned int) rc), supported, meaning, minArch, minOs);

        if (adapter != nullptr)
            adapter->Release();

        if (factory != nullptr)
            factory->Release();
    }

    LOG_INFO("DLSS-NR D3D11: entry points resolved {}/15 (init {}, create {}, evaluate {}, release {})",
             bits, (bits & 1) ? "yes" : "no", (bits & 2) ? "yes" : "no", (bits & 4) ? "yes" : "no",
             (bits & 8) ? "yes" : "no");

    if (bits != 15)
    {
        LOG_INFO("DLSS-NR D3D11: incomplete surface, the bridge stays the only route");
        return;
    }

    // Four ways of asking, since the feature has already said it supports this platform.
    int attempt = 0;
    int results[4] = { -9, -9, -9, -9 };

    const int result = init(snippet->wstring().c_str(), State::Instance().NVNGX_ApplicationDataPath.c_str(),
                            d3d11Device, 0x0000015, &attempt, results);

    static const char* kNames[4] = { "Init_Ext on our own copy", "Init on our own copy",
                                     "Init_Ext on the shared module", "Init on the shared module" };

    for (int i = 0; i < 4; ++i)
    {
        LOG_INFO("DLSS-NR D3D11:   {} -> {} ({})", kNames[i], results[i],
                 results[i] == -2   ? "module not loaded"
                 : results[i] == -3 ? "export missing"
                 : results[i] == -9 ? "not reached"
                                    : NgxResultName((unsigned int) results[i]));
    }

    if (result == 1)
        LOG_WARN("DLSS-NR D3D11: initialised, via {}. The feature already said this platform is "
                 "supported; now the call works too. Next is a feature create on a device context.",
                 attempt > 0 ? kNames[attempt - 1] : "?");
    else
        // Deliberately not "so the bridge is required". GetFeatureRequirements answers 0x0 SUPPORTED
        // with a minimum architecture this card meets, so the platform is not the obstacle and saying
        // otherwise here would be printing a conclusion the evidence does not carry.
        LOG_WARN("DLSS-NR D3D11: every init variant refused, last {} ({}) -- though the feature itself "
                 "reports this platform as supported, so the obstacle is in how it is being called",
                 result, NgxResultName((unsigned int) result));
}

bool IsRunning() { return g_nr.feature != nullptr && !g_nr.failed; }

const char* FailureReason() { return g_nr.failed ? g_nr.reason : ""; }

const char* BackendName() { return g_nr.forwarder == nullptr ? "" : g_nr.isPort ? "vendor-neutral port" : "NVIDIA NGX"; }

// What the game offers by way of exposure, and what has been read from it. For the menu, so a user
// can see whether this game supplies one at all without having to read a log.
ExposureStatus GameExposureStatus()
{
    ExposureStatus s {};
    s.seenFrames = g_nr.exposureFrames;
    s.offeredNow = g_nr.exposureOfferedNow;
    s.everOffered = g_nr.exposureEverOffered;
    s.exposure = g_nr.gameExposure;
    s.preExposure = g_nr.gamePreExposure;
    return s;
}

// What the automatic exposure has measured, for the menu and for capturing Trim anchors.
ExposureStatus AutoExposureStatus()
{
    ExposureStatus s {};
    s.seenFrames = g_nr.autoExposureFrames;
    s.offeredNow = g_nr.autoExposureReadable;
    s.everOffered = g_nr.autoExposureFrames != 0;
    s.exposure = g_nr.autoExposureValue;
    s.preExposure = g_nr.autoExposurePreExposure;
    return s;
}

FollowGameStatus FollowGameExposureStatus()
{
    FollowGameStatus s {};
    s.gameExposureSeen = g_nr.autoPairGameExposure > 0.0f;
    s.following = g_nr.followingGame;
    s.disagreementEv = FollowDisagreementEv();
    return s;
}

// Read every menu frame, so it does not take g_nrMutex (held through NR's whole recording): the status is published
// at the end of each BeforeModel.
DetailReuseInfo DetailReuseStatus()
{
    const auto& config = *Config::Instance();
    if (ZzzFinishedResidual::SelectedRoute() != ZzzFinishedResidual::Route::None &&
        config.DlssNrReconstruction.value_or_default())
    {
        using Status = ZzzFinishedResidual::Status;
        const auto observation = ZzzFinishedResidual::PresentObservation::Decode(
            ZzzFinishedResidual::nativePresentObservation.load(std::memory_order_relaxed));
        using Reason = ZzzFinishedResidual::PresentReason;
        const bool nativeZzz = Late::IsZzzProcess() && ZzzFinishedResidual::SelectedRoute() == ZzzFinishedResidual::Route::NativeDx12;
        const auto status = nativeZzz ? (observation.reason == Reason::HistorySubmitted ? Status::Reprojected :
            observation.reason == Reason::SeedOnly ? Status::Seeded : observation.reason == Reason::Format ? Status::UnsupportedFormat :
            observation.reason == Reason::Unobserved ? Status::Off : Status::CurrentOnly) :
            ZzzFinishedResidual::status.load(std::memory_order_relaxed);
        auto result = DetailReuse::Published();
        result.active = status == Status::Seeded || status == Status::Reprojected;
        result.feedbackHistoryUsable = status == Status::Reprojected;
        result.why = result.feedbackHistoryUsable ? "finished-picture-flow" : result.active ? "finished-picture-seed" :
            status == Status::UnsupportedFormat ? "finished-picture-unsupported-format" :
            status == Status::Off ? "finished-picture-unobserved" : "finished-picture-current-only";
        return result;
    }
    // Menu reads a fixed published observation, never the NR mutex or GPU owner.
    const auto feedback = DetailHistory::Published();
    if (!feedback.requested)
        return DetailReuse::Published();
    auto result = DetailReuse::Published();
    result.active = feedback.recorded;
    result.full = feedback.full;
    result.reused = 0; // persistent detail never skips a model evaluation
    result.modelCalls = feedback.modelCalls;
    result.modelFailures = feedback.modelFailures;
    result.modelCallCountsKnown = feedback.modelCallCountsKnown;
    result.feedbackSource = feedback.source;
    result.feedbackConfiguration = feedback.configuration;
    result.feedbackOwner = feedback.owner;
    result.feedbackHistoryUsable = feedback.historyUsable;
    result.baseFps = 0; // old interval cadence does not measure this independent route
    result.why = feedback.reason;
    return result;
}

// A copy published as each evaluate's scene-cut work ends (DlssNr_SceneCut.inl): the menu never waits for g_nrMutex.
SceneCutInfo SceneCutStatus() { return SceneCut::Status(); }
void PublishNativeSceneCutStatus(const SceneCutInfo& info) { SceneCut::PublishNative(info); }

namespace { thread_local NativeSceneCutResetScope* nativeSceneCutAttempt = nullptr; }
NativeSceneCutResetScope::NativeSceneCutResetScope(bool requested)
    : _requested(requested), _previous(nativeSceneCutAttempt)
{
    nativeSceneCutAttempt = this;
    SceneCut::SelectNative(true);
}
NativeSceneCutResetScope::~NativeSceneCutResetScope() { nativeSceneCutAttempt = _previous; }
bool NativeSceneCutResetRequested() { return nativeSceneCutAttempt && nativeSceneCutAttempt->_requested; }
void NotifySceneCutModelResetAccepted(bool reset, bool success)
{
    if (nativeSceneCutAttempt)
    {
        if (reset && success && nativeSceneCutAttempt->_requested) nativeSceneCutAttempt->_accepted = true;
    }
    // Shared-route CPU success is recorded per command list/model pass above;
    // only SceneCut::Submitted may acknowledge its optional reset request.
}

int CurrentModelResolutionPercent() { return (int) lroundf(g_nr.appliedWorkScale.load(std::memory_order_relaxed) * 100.0f); }

Spatial::Published EdgeCompressionStatus()
{
    std::lock_guard<std::mutex> lock(EdgeCompression::publishedLock);
    return EdgeCompression::published;
}

void CurrentModelSize(unsigned int& width, unsigned int& height)
{
    width = g_nr.workWidth;
    height = g_nr.workHeight;
}

std::optional<double> LastGpuTime() { return g_lastGpuTime; }
GpuTimingSample ReadGpuTiming()
{
    return g_nrGpuTiming.Read();
}

GpuTimingSample ReadReconstructionGpuTiming()
{
    if (!Config::Instance()->DlssNrReconstruction.value_or_default()) return {};
    if (const auto unified = g_reconstructGpuTiming.Read(); unified.publishedMs) return unified;
    const auto sample = Late::reconstructionTiming.published.Read();
    if (!sample.publishedMs || !Late::ReconstructionFilterEnabled(*Config::Instance()) ||
        ZzzFinishedResidual::SelectedRoute() != ZzzFinishedResidual::Route::NativeDx12)
        return {};
    return sample;
}



ReconstructV2StatusInfo ReconstructV2Status()
{
    std::lock_guard<std::mutex> lock(g_reconstructStatusMutex);
    return g_reconstructStatus;
}

void RequestCapture(unsigned int frames)
{
    ClearCaptureDirectory();
    g_capture.request(frames);
}

bool CaptureInProgress() { return g_capture.isActive(); }

void Shutdown()
{
    std::lock_guard<std::recursive_mutex> nrLock(g_nrMutex);
    captureTrigger.Reset();
    g_reconstructV2.CancelPrewarm();
    Late::reconstructionTiming.Clear();
    DlssNrCurrentOutput::Capture::Instance().Shutdown();
    DlssNr::ModelScalars::Invalidate(DlssNr::ModelScalars::Consumer::Dx12);
    if (!DetailReuse::SafeToRelease() || !DetailHistory::SafeToRelease())
    {
        LOG_WARN("DLSS-NR shutdown deferred: detail reuse submission is in flight or completion is unknown");
        return;
    }
    Late::Cancel();
    // Poll only: retain model resources if a private current-colour list can still use them.
    // The existing resize fence wait drains these lists; shutdown never adds a queue/CPU wait.
    if (!Late::FreshColorSafeToRelease())
    {
        LOG_WARN("DLSS-NR shutdown deferred: fresh-current-color work is still in flight or quarantined");
        return;
    }
    // This registry also owns the layer Look dispatches and parked scratch surfaces.
    // Reuse/fresh-colour completion alone does not cover ordinary model recordings.
    // Poll only; retain resources while an unsubmitted or unsignalled use remains.
    if (!DlssNrGpuLifetime::Complete(g_nrGpuWork.Snapshot()))
    {
        LOG_WARN("DLSS-NR shutdown deferred: model/Look submission is in flight or completion is unknown");
        return;
    }

    DeferredSr::Shutdown();
    CalibrationShutdown();
    EdgeCompression::Shutdown();

    CollectRetiredNrAllocations();

    // The model recording registry above proved every real consumer complete.
    // These shared kernels/weights must never retire at a CPU Evaluate boundary.
    if (g_nr.output != nullptr)
    {
        Microsoft::WRL::ComPtr<ID3D12Device> nvfp4Device;
        if (SUCCEEDED(g_nr.output->GetDevice(IID_PPV_ARGS(&nvfp4Device))))
        {
            DlssNr::Nvfp4::Release(nvfp4Device.Get());
        }
    }
    if (auto fp8Device = std::move(g_nr.fp8PreparationDevice)) DlssNr::Fp8::ReleaseDx12(fp8Device.Get());

    if (g_nr.feature != nullptr && g_nr.release != nullptr)
        g_nr.release(g_nr.feature);

    g_nr.feature = nullptr;
    g_nr.featurePendingSubmission = false;
    g_nr.featureCreateUse.reset();

    for (unsigned int pass = 1; pass < DlssNr::MaxPassCount; ++pass)
    {
        void*& f = g_nr.passFeature[pass];
        if (f != nullptr && g_nr.release != nullptr)
            g_nr.release(f);

        f = nullptr;
        g_nr.passNeedsReset[pass] = false;
        g_nr.passCreateFailed[pass] = false;
        g_nr.passPendingSubmission[pass] = false;
        g_nr.passCreateUse[pass].reset();
    }

    if (g_nr.output != nullptr)
    {
        g_nr.output->Release();
        g_nr.output = nullptr;
    }

    for (auto& slot : g_nr.layerSlots)
    {
        for (auto& pair : slot.surfaces)
        {
            if (pair.input) pair.input->Release();
            if (pair.answer) pair.answer->Release();
        }
        slot = {};
    }
    g_nr.layerPlan = {};
    DetailReuse::Release();
    DetailHistory::Release();
    SceneCut::Release();

    if (g_nr.passScratch != nullptr)
    {
        g_nr.passScratch->Release();
        g_nr.passScratch = nullptr;
    }
    g_nr.passScratchFailed = false;

    if (g_nr.layerLookScratch != nullptr)
    {
        g_nr.layerLookScratch->Release();
        g_nr.layerLookScratch = nullptr;
    }
    g_nr.layerLookScratchFailed = false;
    std::fill(std::begin(g_nr.layerLookRevision), std::end(g_nr.layerLookRevision), 0ull);
    if (g_nr.passClampScratch != nullptr)
    {
        g_nr.passClampScratch->Release();
        g_nr.passClampScratch = nullptr;
    }
    g_nr.passClampScratchFailed = false;

    if (g_nr.passClampScratch2 != nullptr)
    {
        g_nr.passClampScratch2->Release();
        g_nr.passClampScratch2 = nullptr;
    }
    g_nr.passClampScratch2Failed = false;

    if (g_nr.colorCopy != nullptr)
    {
        g_nr.colorCopy->Release();
        g_nr.colorCopy = nullptr;
    }

    if (g_nr.hdrCopy != nullptr)
    {
        g_nr.hdrCopy->Release();
        g_nr.hdrCopy = nullptr;
    }

    if (g_nr.activeColor != nullptr)
    {
        g_nr.activeColor->Release();
        g_nr.activeColor = nullptr;
    }

    if (g_nr.lutScratch != nullptr)
    {
        g_nr.lutScratch->Release();
        g_nr.lutScratch = nullptr;
    }
    g_nr.lutScratchFailed = false;
    g_nr.lutScratchAttemptFormat = DXGI_FORMAT_UNKNOWN;

    if (g_nr.colorSmall != nullptr)
    {
        g_nr.colorSmall->Release();
        g_nr.colorSmall = nullptr;
    }

    if (g_nr.superUp != nullptr)
    {
        delete g_nr.superUp;
        g_nr.superUp = nullptr;
    }

    if (g_nr.superDown != nullptr)
    {
        delete g_nr.superDown;
        g_nr.superDown = nullptr;
    }

    if (g_nr.sgsr1UpAnswer != nullptr)
    {
        delete g_nr.sgsr1UpAnswer;
        g_nr.sgsr1UpAnswer = nullptr;
    }

    if (g_nr.outputNative != nullptr)
    {
        g_nr.outputNative->Release();
        g_nr.outputNative = nullptr;
    }

    if (g_nr.heldColor != nullptr)
    {
        g_nr.heldColor->Release();
        g_nr.heldColor = nullptr;
    }
    g_nr.heldActive = false;

    if (g_nr.meter != nullptr)
    {
        g_nr.meter->Release();
        g_nr.meter = nullptr;
    }

    if (g_nr.autoExposure != nullptr)
    {
        g_nr.autoExposure->Release();
        g_nr.autoExposure = nullptr;
    }

    if (g_nr.autoExposureRaw != nullptr)
    {
        g_nr.autoExposureRaw->Release();
        g_nr.autoExposureRaw = nullptr;
    }

    g_nr.autoExposureRawValue = 0.0f;
    g_nr.autoExposureAdapting = false;
    g_nr.autoExposureRawFailed = false;
    g_nr.autoExposureAdapter.Invalidate();

    g_nr.autoExposureReadable = false;
    g_nr.autoExposureValue = 0.0f;
    g_nr.autoExposurePreExposure = 1.0f;
    g_nr.autoExposureFrames = 0;
    g_nr.autoPairGameExposure = 0.0f;
    g_nr.autoPairPreExposure = 1.0f;
    g_nr.followingGame = false;

    // exposureReadbackSource is deliberately left alone. The ring's frame counter and slot kinds are
    // reset below, which is all a recreate needs; resetting the source too would make the next frame
    // look like a change of source, and that clears the held game exposure -- the value the note
    // further down says must survive a recreate.

    for (auto& rb : g_nr.meterReadback)
    {
        if (rb != nullptr)
        {
            rb->Release();
            rb = nullptr;
        }
    }

    for (ID3D12Resource** rb : { &g_nr.diagGridReadback, &g_nr.diagExposureReadback, &g_nr.diagProxyReadback })
    {
        if (*rb != nullptr)
        {
            (*rb)->Release();
            *rb = nullptr;
        }
    }

    g_nr.diagQueuedAt = 0;

    // The slots these flags describe have just been released, so nothing may vouch for what the next
    // buffers happen to contain. gameExposure is deliberately NOT cleared here: a recreate is a
    // transition within the same scene, and dropping to the slider for a few frames would be the
    // flicker the held value exists to prevent. The user switching the option off is the case where
    // the held value has to go, and that is handled at the edge in Dispatch.
    for (uint32_t& kind : g_nr.meterExposureKind)
        kind = 0u;

    g_nr.meterFrames = 0;


    if (g_nr.depthClone != nullptr)
    {
        g_nr.depthClone->Release();
        g_nr.depthClone = nullptr;
    }



    if (g_nr.motionClone != nullptr)
    {
        g_nr.motionClone->Release();
        g_nr.motionClone = nullptr;
    }

    for (auto** resource : { &g_nr.coordinateDepth, &g_nr.coordinateMotion, &g_nr.sceneGuideMotion, &g_nr.sceneGuideDepth })
    {
        if (*resource) { (*resource)->Release(); *resource = nullptr; }
    }
    g_nr.guideCoordinateKey = ~0u;
    g_nr.mvJitterState.Reset();
    g_nr.mvJitterCancelLogged = false;
    g_nr.lastJitterCancelMode = 0;
    g_nr.lastModelMvScaleMode = 0;
    g_nr.sceneModelContract = {};
    g_capture.release();
    g_gpuTime.reset();
    Late::reconstructionTiming.timer.reset();
    g_reconstructV2.Release(nullptr);
    for (auto& use : g_reconstructSlotUses) use.reset();
    g_reconstructWasActive = false;
    g_reconstructGpuTiming.Store(std::nullopt);
    PublishReconstructStatus({});
    {
        std::lock_guard timerLock(g_externalSrMutex);
        g_externalSrPublished.Reset();
        g_externalSrTime.reset();
        g_externalSrDevice.Reset();
    }
    g_ngxTime.reset();
    for (auto& timer : g_layerTime) timer.reset();
    g_lastNgxTime.reset();
    g_lastGpuTime.reset(); PublishNrGpuTiming(std::nullopt);

    g_compose.reset();
    for (auto& surfaces : fgComposeSlots) surfaces = {};
    for (auto& use : fgComposeUses) use.reset();
    nextFgComposeSlot = 0;
    g_exclusiveModelRecording.reset();
    g_modelRecordings.clear();
    fgComposeLogged = false;
}
} // namespace DlssNr

namespace
{
namespace DetailReuse
{
void RetireCompletedNativeRecordings(const Frame& f)
{
    // Only these actual independent endpoints can ask their pool owner to
    // close idle recordings. The current list is already recording and MUST be
    // excluded. Serial/epoch tie it to this source, not a physical FG Present.
    if (!f.orderedNativeQueue || !f.info ||
        !DlssNr::Late::BridgeContinuationEnabled() ||
        !f.info->NativeSceneRoute || !f.info->IndependentCommands ||
        f.info->FreshColorResetFallback || !f.frameNumber || f.frameNumber == UINT64_MAX ||
        !f.info->SourceCaptureEpoch || f.info->SourceCaptureEpoch == UINT64_MAX)
        return;
    auto* currentList = RealTemporalCommands(f.cmdList);
    for (const auto& slot : DlssNr::Late::slots)
    {
        if (!slot.dx11Bridge || slot.residualOnly || slot.quarantined || !slot.commands ||
            RealSubmittedCommands(slot.commands.Get()) != currentList ||
            slot.serial != f.frameNumber || slot.frame.SourceCaptureSerial != f.frameNumber ||
            slot.frame.SourceCaptureEpoch != f.info->SourceCaptureEpoch || !slot.backBufferIdentity)
            continue;
        // The existing owner checks each idle slot's ORIGINAL final fence and
        // every NR execution token before allocator/list Reset. The real reset
        // hook closes generations; CollectHistory alone never fabricates closure.
        DlssNr::Late::RetireCompletedPrivateRecordings(&slot);
        return;
    }
}

void LogNativeRecordingEvidence()
{
    // Called only by the existing bounded cadence export under g_nrMutex. The
    // published source is not necessarily the blocker; read the exact record,
    // token and private owner without resetting, collecting or granting reuse.
    DetailHistory::recordings.Each([](const DetailHistory::Recording& record)
    {
        const auto& use = record.resourceUse;
        if (!record.pending && (!use || use->Complete())) return;
        const bool hasFence = record.fence != nullptr;
        const auto completed = hasFence ? record.fence->GetCompletedValue() : 0;
        LOG_INFO("DLSS-NR feedback blocker record: source={} generation={} commands={} owner={} "
                 "pending={} submitted={} quarantined={} retirementProven={} retirementAmbiguous={} "
                 "queue={} retirementQueue={} fence={} target={} completed={} token={} tokenGeneration={} "
                 "tokenClosed={} tokenDiscarded={} tokenSubmitted={} tokenQuarantined={} tokenGpuComplete={} "
                 "tokenComplete={} fusedReadable={} recording_scope=exact_record observation_only=true",
            record.ordinal, record.generation, static_cast<void*>(record.commands),
            static_cast<void*>(record.commandOwner.Get()), record.pending, record.submitted,
            record.quarantined, record.retirementProven, record.retirementAmbiguous,
            static_cast<void*>(record.queue), static_cast<void*>(record.retirementQueue.Get()),
            static_cast<void*>(record.fence.Get()), record.value, completed,
            static_cast<void*>(use.get()), use ? use->generation : 0,
            use && use->closed, use && use->discarded, use && use->submitted,
            use && use->quarantined, use && use->GpuComplete(), use && use->Complete(), DetailHistory::fusedReadable);
        if (use)
            for (unsigned n = 0; n < use->executions.size(); ++n)
            {
                const auto& execution = use->executions[n];
                if (!execution.queue) continue;
                LOG_INFO("DLSS-NR feedback blocker execution: source={} tokenGeneration={} execution={} "
                         "queue={} fence={} target={} completed={} fenceKnown={} observation_only=true",
                    record.ordinal, use->generation, n, static_cast<void*>(execution.queue.Get()),
                    static_cast<void*>(execution.fence.Get()), execution.target,
                    execution.fence ? execution.fence->GetCompletedValue() : 0, execution.fence != nullptr);
            }
        unsigned groupIndex = 0;
        for (auto* group : { &DlssNr::Late::slots, &DlssNr::Late::freshColorSlots })
        {
            for (unsigned n = 0; n < group->size(); ++n)
            {
                const auto& slot = (*group)[n];
                if (!slot.commands) continue;
                auto* identity = RealSubmittedCommands(slot.commands.Get());
                if (identity != record.commands && identity != record.commandOwner.Get() &&
                    (!use || identity != use->listOwner.Get())) continue;
                LOG_INFO("DLSS-NR feedback blocker private owner: source={} group={} slot={} commands={} "
                         "serial={} captureSource={} captureEpoch={} backBuffer={} pending={} submitted={} "
                         "quarantined={} sourceDepthFinished={} fence={} ready={} done={} completed={} "
                         "producerQueue={} observation_only=true",
                    record.ordinal, groupIndex, n, static_cast<void*>(identity), slot.serial,
                    slot.frame.SourceCaptureSerial, slot.frame.SourceCaptureEpoch, slot.backBufferIdentity,
                    slot.pending, slot.submitted, slot.quarantined, slot.nrFilter.DepthSourceFinished(),
                    static_cast<void*>(slot.fence.Get()), slot.ready, slot.done,
                    slot.fence ? slot.fence->GetCompletedValue() : 0, static_cast<void*>(slot.producerQueue.Get()));
            }
            ++groupIndex;
        }
    });
}
} // namespace DetailReuse
} // namespace
