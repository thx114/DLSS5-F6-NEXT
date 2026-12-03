#include "pch.h"
#include <runtime/ReflexQueueTiming.h>
#include <runtime/PipelineTiming.h>
#include <runtime/ReflexReportPolicy.h>
#include "Reflex_Hooks.h"
#include "ReflexForwarding.h"
#include <Config.h>
#include <Util.h>

#include <nvapi/fakenvapi.h>

#include <native/VkPresentBridge.h>
#include <native/NativeLowLatency.h>
#include <misc/IdentifyGpu.h>
#include <proxies/Streamline_Proxy.h>
#include <framegen/dlssg/DLSSG_Dx12.h>
#include <framegen/dlssg/FgDepthContract.h>
#include <framegen/dlssg/StarRailF5DsPolicy.h>
#include <runtime/HookCpuTiming.h>
#include <low_latency/GpuTimeline.h>

#include <magic_enum.hpp>
#include <nvapi/fakenvapi/nvapi_calls.h>

#include <math.h>
#include <imgui/ImGuiNotify.hpp>

#include <intrin.h>
#include <unordered_map>

// Written on the marker's thread, read by XeFG on the threads that tag its frames
static inline std::atomic<uint64_t> _lastFrameId[20] = {};
// Not a reference: dropped by forgetSleepDevice when the device goes
static inline std::atomic<IUnknown*> _lastDev[20] = {};

namespace
{
namespace Timing = ReflexMarkerTiming;
std::mutex markerTimingMutex;
Timing::Ledger markerTiming;
thread_local auto markerSource = Timing::Source::Unknown;

struct MarkerSourceScope
{
    Timing::Source previous;
    explicit MarkerSourceScope(Timing::Source source) : previous(std::exchange(markerSource, source)) {}
    ~MarkerSourceScope() { markerSource = previous; }
};

Timing::Device ReportDevice(Timing::Api api, const void* device, bool markerOnly)
{
    const auto address = reinterpret_cast<uintptr_t>(device);
    // The emulation shim has a shared report array, not a per-device report.
    // The query device is useful to log, but cannot authorize marker attribution.
    if (markerOnly) return { api, address, 0 };
    std::lock_guard lock(markerTimingMutex);
    return markerTiming.Get(api, address);
}
void ForgetTimingDevice(Timing::Api api, const void* device)
{
    std::lock_guard lock(markerTimingMutex);
    markerTiming.Forget(api, reinterpret_cast<uintptr_t>(device));
}

// Only an accepted endpoint on the report provider earns provenance. This lock
// is never held while calling a driver, Streamline or the XeLL shim.
template<class Forward>
NvAPI_Status SendTimingMarker(Timing::Api api, const void* device, uint64_t frame,
                              Timing::Point point, Timing::Source source, Forward&& forward)
{
    if (!device || !frame || point == Timing::Point::Count) return forward();
    Timing::Device owner;
    {
        std::lock_guard lock(markerTimingMutex);
        owner = markerTiming.Begin(api, reinterpret_cast<uintptr_t>(device));
    }
    const auto status = forward();
    if (status == NVAPI_OK)
    {
        std::lock_guard lock(markerTimingMutex);
        markerTiming.Accept(owner, frame, point, source);
    }
    return status;
}

Timing::Point PointFor(NV_LATENCY_MARKER_TYPE type)
{
    using enum Timing::Point;
    switch (type)
    {
    case SIMULATION_START: return SimStart;
    case SIMULATION_END: return SimEnd;
    case RENDERSUBMIT_START: return SubmitStart;
    case RENDERSUBMIT_END: return SubmitEnd;
    case PRESENT_START: return PresentStart;
    case PRESENT_END: return PresentEnd;
    default: return Count;
    }
}
Timing::Point PointFor(NV_VULKAN_LATENCY_MARKER_TYPE type)
{
    using enum Timing::Point;
    switch (type)
    {
    case VULKAN_SIMULATION_START: return SimStart;
    case VULKAN_SIMULATION_END: return SimEnd;
    case VULKAN_RENDERSUBMIT_START: return SubmitStart;
    case VULKAN_RENDERSUBMIT_END: return SubmitEnd;
    case VULKAN_PRESENT_START: return PresentStart;
    case VULKAN_PRESENT_END: return PresentEnd;
    default: return Count;
    }
}

bool BlockReportedGameMode()
{
    return native::lowlatency::BlocksGameReflex() && !fakenvapi::isUsingAsMainNvapi();
}

template<class Mode>
void ApplyBlockedGameMode(Mode& mode)
{
    mode.bLowLatencyMode = false;
    mode.bLowLatencyBoost = false;
    if constexpr (requires { mode.bUseMarkersToOptimize; }) mode.bUseMarkersToOptimize = false;
}
}

// #define LOG_REFLEX_CALLS

void ReflexHooks::noteMarker(uint64_t frameId, uint32_t markerType, IUnknown* device)
{
    // TODO: reflexFrameId gets constantly changed, up and down depending on the marker
    State::Instance().reflexFrameId = frameId;

    // if (markerType == PRESENT_END)
    if (markerType < std::size(_lastFrameId))
    {
        _lastFrameId[markerType] = frameId;
        _lastDev[markerType] = device;
    }

    // Our own markers (Optical F5Low's low latency) are not the game sending markers
    if (markerType == SIMULATION_START && !_ownCall)
        _lastMarkerFrame = State::Instance().fgLastFrame;
}

ID3D12Device* ReflexHooks::bridgedXellDevice()
{
    const bool xefgOutput = State::Instance().activeFgOutput == FGOutput::XeFG;

    // Lock-free (XeFG's present thread asks while the bridge's teardown holds its lock and waits for that thread)
    ID3D12Device* device = xefgOutput ? VkPresentBridge::Device() : nullptr;
    const bool dxvkWithoutVulkanBridge = VkPresentBridge::DxvkGame() && !VkPresentBridge::DxvkThroughVulkan();
    const bool forward =
        native::xefgreflex::ShouldForward(xefgOutput, device != nullptr, dxvkWithoutVulkanBridge);

    return forward ? device : nullptr;
}

void ReflexHooks::noteBridgedForwarding(bool forwarding)
{
    if (_bridgedForwarding.exchange(forwarding) != forwarding)
    {
        if (forwarding)
            LOG_INFO("The game's Vulkan Reflex now feeds XeFG's XeLL on the bridge's D3D12 device");
        else
            LOG_INFO("The game's Vulkan Reflex no longer feeds XeFG's XeLL");
    }
}

bool ReflexHooks::gameReflexFeedsXell()
{
    return bridgedReflexForwarding() || (State::Instance().activeFgOutput == FGOutput::XeFG && gameCalledReflex());
}

namespace
{
native::xefgreflex::SleepMode ToMode(const NV_VULKAN_SET_SLEEP_MODE_PARAMS& params)
{
    native::xefgreflex::SleepMode mode;
    mode.lowLatency = params.bLowLatencyMode != 0;
    mode.boost = params.bLowLatencyBoost != 0;
    mode.minimumIntervalUs = params.minimumIntervalUs;
    return mode;
}

bool ForceDisabled() { return Config::Instance()->FN_ForceReflex.value_or_default() == ForceReflex::ForceDisable; }

bool XefgOutput() { return State::Instance().activeFgOutput == FGOutput::XeFG; }

// XefgReflexRule.h XellHoldsCap, from frame generation's own state: update()'s fgActive is false on every generated
// frame's present, and the answer must not flip with it
bool XellHoldsCap()
{
    static const bool intelGpu = IdentifyGpu::getPrimaryGpu().vendorId == VendorId::Intel;
    return native::xefgreflex::XellHoldsCap(ForceDisabled(), intelGpu, native::lowlatency::XefgGenerating());
}

// A D3D game's sleep mode (cap already in) as its Reflex output gets it: XefgReflexRule.h SleepModeForOutput
NV_SET_SLEEP_MODE_PARAMS ForOutput(const NV_SET_SLEEP_MODE_PARAMS& params)
{
    native::xefgreflex::SleepMode mode;
    mode.lowLatency = params.bLowLatencyMode != 0;
    mode.boost = params.bLowLatencyBoost != 0;
    mode.minimumIntervalUs = params.minimumIntervalUs;
    mode = native::xefgreflex::SleepModeForOutput(mode, 0, XefgOutput(), ForceDisabled());

    NV_SET_SLEEP_MODE_PARAMS out = params;
    out.bLowLatencyMode = mode.lowLatency;
    return out;
}
// Build from the requested interval without publishing it as an accepted cap.
NV_SET_SLEEP_MODE_PARAMS XellSleepModeParams(const native::xefgreflex::SleepMode& game, uint32_t intervalUs)
{
    const auto mode = native::xefgreflex::SleepModeForOutput(game, intervalUs, true, ForceDisabled());

    NV_SET_SLEEP_MODE_PARAMS params {};
    params.version = NV_SET_SLEEP_MODE_PARAMS_VER;
    params.bLowLatencyMode = mode.lowLatency;
    params.bLowLatencyBoost = mode.boost;
    params.minimumIntervalUs = mode.minimumIntervalUs;
    params.bUseMarkersToOptimize = mode.useMarkersToOptimize;
    return params;
}
} // namespace

NvAPI_Status ReflexHooks::xellSetSleepMode(ID3D12Device* xellDevice, const native::xefgreflex::SleepMode& game)
{
    auto params = XellSleepModeParams(game, _minimumIntervalUs);
    const auto result = nvapi_calls::NvAPI_D3D_SetSleepMode(xellDevice, &params);

    static bool logged = false;
    if (result != NVAPI_OK && !logged)
    {
        logged = true;
        LOG_WARN("XeLL refused the game's sleep mode: {}", magic_enum::enum_name(result));
    }

    return result;
}

void ReflexHooks::noteLowLatency2SleepMode(const native::xefgreflex::SleepMode* mode)
{
    std::scoped_lock lock(_sleepModeMutex);

    _lastLl2ModeSet = mode != nullptr;
    _lastLl2Mode = mode != nullptr ? *mode : native::xefgreflex::SleepMode {};
}

NvAPI_Status ReflexHooks::xellSleep(ID3D12Device* xellDevice)
{
    const auto result = nvapi_calls::NvAPI_D3D_Sleep(xellDevice);

    static bool logged = false;
    if (result != NVAPI_OK && !logged)
    {
        logged = true;
        LOG_WARN("XeLL Sleep failed: {}", magic_enum::enum_name(result));
    }

    return result;
}

void ReflexHooks::xellMarker(ID3D12Device* xellDevice, uint64_t frameId, uint32_t nvapiMarker)
{
    _updatesWithoutMarker = 0;
    noteMarker(frameId, nvapiMarker, nullptr);

    if (!native::xefgreflex::XellTakesMarker(nvapiMarker))
        return;

    NV_LATENCY_MARKER_PARAMS params {};
    params.version = NV_LATENCY_MARKER_PARAMS_VER;
    params.frameID = frameId;
    params.markerType = (NV_LATENCY_MARKER_TYPE) nvapiMarker;
    nvapi_calls::NvAPI_D3D_SetLatencyMarker(xellDevice, &params);
}

ID3D12Device* ReflexHooks::vkForwardDevice()
{
    auto* device = bridgedXellDevice();
    noteBridgedForwarding(device != nullptr);

    if ((device != nullptr) == _vkNvApiForwarding.load(std::memory_order_acquire))
        return device;

    std::scoped_lock lock(_sleepModeMutex);

    if ((device != nullptr) == _vkNvApiForwarding.load(std::memory_order_relaxed))
        return device;

    _vkNvApiForwarding = device != nullptr;

    // The game set its sleep mode to the other side: its new owner gets it (the old one keeps what it had). The driver
    // gets the cap back with it, as setFPSLimit gives it while the driver is the owner.
    if (_lastVkSleepDev != nullptr)
    {
        if (device != nullptr)
        {
            forwardVkSleepMode(device, _lastVkSleepDev, _lastVkSleepParams);
        }
        else
        {
            NV_VULKAN_SET_SLEEP_MODE_PARAMS params = _lastVkSleepParams;

            if (_minimumIntervalUs != 0)
                params.minimumIntervalUs = (std::max<decltype(params.minimumIntervalUs)>)(params.minimumIntervalUs, _minimumIntervalUs);

            o_NvAPI_Vulkan_SetSleepMode(_lastVkSleepDev, &params);
        }
    }

    return device;
}

// XeLL gets the game's mode, the driver the same call with low latency off (it still has to run its Sleep)
NvAPI_Status ReflexHooks::forwardVkSleepMode(ID3D12Device* xellDevice, HANDLE vkDevice,
                                             const NV_VULKAN_SET_SLEEP_MODE_PARAMS& game)
{
    xellSetSleepMode(xellDevice, ToMode(game));

    constexpr auto off = native::xefgreflex::kDriverSleepMode;
    NV_VULKAN_SET_SLEEP_MODE_PARAMS driver = game;
    driver.bLowLatencyMode = off.lowLatency;
    driver.bLowLatencyBoost = off.boost;
    driver.minimumIntervalUs = off.minimumIntervalUs;

    return o_NvAPI_Vulkan_SetSleepMode(vkDevice, &driver);
}

NvAPI_Status ReflexHooks::hkNvAPI_D3D_SetSleepMode(IUnknown* pDev, NV_SET_SLEEP_MODE_PARAMS* pSetSleepModeParams)
{
#ifdef LOG_REFLEX_CALLS
    LOG_FUNC();
#endif
    std::scoped_lock lock(_sleepModeMutex);

    const bool gameCall = isGameCall(_ReturnAddress());
    if (gameCall)
    {
        _gameCalledReflex = true;
        _gameCalledSetSleepMode = true;
    }

    // Our own calls (Optical F5Low's low latency) are not stored: update() would hand the cap to Reflex
    // (reflexLimitsFps, setFPSLimit) with no halving for frame generation. They carry the cap themselves when the low
    // latency keeps it (native/NativeLowLatencyRule.h PlanCap) and _minimumIntervalUs is never put into them.
    // With XeFG they take SleepModeForOutput too: our "off" (stopped, switched off) leaves XeLL's low latency on, as
    // XeFG wants it; with no one marking frames or sleeping any more, XeLL then waits for nothing.
    if (_ownCall)
    {
        if (XefgOutput())
        {
            auto forXefg = ForOutput(*pSetSleepModeParams);
            return nvapi_calls::NvAPI_D3D_SetSleepMode(pDev, &forXefg);
        }

        return o_NvAPI_D3D_SetSleepMode(pDev, pSetSleepModeParams);
    }

    // Store for later so we can adjust the fps whenever we want
    memcpy(&_lastSleepParams, pSetSleepModeParams, sizeof(NV_SET_SLEEP_MODE_PARAMS));
    _lastSleepDev = pDev;
    _lastD3DBlocked = GameSleepMode::Untracked;

    if (State::Instance().gameQuirks & GameQuirk::HitmanReflexHacks)
        _lastSetSleepThread = std::this_thread::get_id();

    if (_minimumIntervalUs != 0)
        pSetSleepModeParams->minimumIntervalUs = (std::max<decltype(pSetSleepModeParams->minimumIntervalUs)>)(pSetSleepModeParams->minimumIntervalUs, _minimumIntervalUs);

    if (XefgOutput())
    {
        auto forXefg = ForOutput(*pSetSleepModeParams);
        return nvapi_calls::NvAPI_D3D_SetSleepMode(pDev, &forXefg);
    }

    const bool blocked = gameCall && BlockReportedGameMode();
    auto effective = *pSetSleepModeParams;
    if (blocked) ApplyBlockedGameMode(effective);
    const auto result = o_NvAPI_D3D_SetSleepMode(pDev, blocked ? &effective : pSetSleepModeParams);
    if (gameCall && result == NVAPI_OK)
        _lastD3DBlocked = blocked ? GameSleepMode::Blocked : GameSleepMode::Original;
    return result;
}

void ReflexHooks::noteSleepDevice(IUnknown* device, bool ownCall)
{
    std::scoped_lock lock(_sleepObservationMutex);
    if (ownCall) _ownSleepDev = device;
    else _observedSleepDev = device;
}

NvAPI_Status ReflexHooks::hkNvAPI_D3D_Sleep(IUnknown* pDev)
{
#ifdef LOG_REFLEX_CALLS
    LOG_FUNC();
#endif

    const auto returnAddress = _ReturnAddress();
    // Unknown caller identity cannot authorize redirecting its Sleep to SL.
    const bool gameCall = Util::GetCallerModule(returnAddress) != nullptr && isGameCall(returnAddress);
    if (gameCall)
        _gameCalledReflex = true;

    if (gameCall && State::Instance().activeFgOutput == FGOutput::DLSSG &&
        Config::Instance()->FGEnabled.value_or_default() &&
        Config::Instance()->FGDLSSGUseGamesReflexMarkers.value_or_default() && State::Instance().currentFG &&
        State::Instance().currentFG->IsActive() && !State::Instance().currentFG->IsPaused())
    {
        if (!reflex::forwarding::sleeping)
        {
            uint32_t frameCount = (uint32_t) _lastFrameId[SIMULATION_START] + 1;

            sl::FrameToken* frameToken = nullptr;
            const auto getToken = StreamlineProxy::GetNewFrameToken();
            const auto sleep = StreamlineProxy::ReflexSleep();
            if (getToken && sleep && getToken(frameToken, &frameCount) == sl::Result::eOk && frameToken)
            {
                LOG_TRACE("Sleep for frame {}", frameCount);

                {
                    const auto forwarding = reflex::forwarding::Scope::Sleep();
                    sleep(*frameToken);
                }

                // Once SL Sleep ran, never append another native Sleep, even
                // if SL returned a failure. Preserve the existing return policy.
                return NVAPI_OK;
            }
            // SL Sleep has not run: use the original NVAPI fallback below.
        }
        else
        {
            noteSleepDevice(pDev, _ownCall);
            return o_NvAPI_D3D_Sleep(pDev);
        }
    }

    if (State::Instance().activeFgOutput == FGOutput::XeFG)
        return nvapi_calls::NvAPI_D3D_Sleep(pDev);

    // Our own Sleep (Optical F5Low's low latency) is not a Reflex device of the game's: stored, update() would see one
    // and hand the fps cap to Reflex (reflexLimitsFps) with the game's sleep parameters, which were never set (version
    // 0, low latency off), skipping OptiScaler's own limiter. Our SetSleepMode carries the cap itself
    // (native/NativeLowLatency.cpp).
    // The menu's Reflex timing graph still reads ours (updateTimingData).
    noteSleepDevice(pDev, _ownCall);

    return o_NvAPI_D3D_Sleep(pDev);
}

NvAPI_Status ReflexHooks::hkNvAPI_D3D_GetLatency(IUnknown* pDev, NV_LATENCY_RESULT_PARAMS* pGetLatencyParams)
{
    return readD3DLatency(pDev, pGetLatencyParams);
}

NvAPI_Status ReflexHooks::readD3DLatency(IUnknown* device, NV_LATENCY_RESULT_PARAMS* params, ReportRoute* route)
{
    const bool xell = XefgOutput();
    if (route)
    {
        const bool markerOnly = xell || fakenvapi::isUsingAsMainNvapi();
        *route = { ReportDevice(Timing::Api::D3D, device, markerOnly), markerOnly };
    }
    if (xell) return nvapi_calls::NvAPI_D3D_GetLatency(device, params);
    return o_NvAPI_D3D_GetLatency(device, params);
}

NvAPI_Status ReflexHooks::hkNvAPI_D3D_SetLatencyMarker(IUnknown* pDev,
                                                       NV_LATENCY_MARKER_PARAMS* pSetLatencyMarkerParams)
{
#ifdef LOG_REFLEX_CALLS
    LOG_FUNC();
#endif

    const bool gameCall = isGameCall(_ReturnAddress());
    if (gameCall)
        _gameCalledReflex = true;
    const auto origin = markerSource != Timing::Source::Unknown ? markerSource :
        (gameCall ? Timing::Source::Application : Timing::Source::Unknown);
    const auto send = [&](auto&& forward) {
        return SendTimingMarker(Timing::Api::D3D, pDev, pSetLatencyMarkerParams->frameID,
                                PointFor(pSetLatencyMarkerParams->markerType), origin, forward);
    };

    // Bracket the actual driver call, not entry into the forwarding hook.
    const auto forwardDriver = [&] {
        const bool collect = pSetLatencyMarkerParams->markerType == RENDERSUBMIT_START && GpuTimeline::Enabled();
        const double begin = collect ? GpuTimeline::QpcUs() : 0.0;
        const auto result = send([&] { return o_NvAPI_D3D_SetLatencyMarker(pDev, pSetLatencyMarkerParams); });
        const double end = collect ? GpuTimeline::QpcUs() : 0.0;
        if (collect && result == NVAPI_OK)
            GpuTimeline::Marker(pSetLatencyMarkerParams->frameID, pDev, begin, end);
        return result;
    };
    _updatesWithoutMarker = 0;

    // LOG_DEBUG("frameID: {}, markerType: {}", pSetLatencyMarkerParams->frameID,
    //           magic_enum::enum_name(pSetLatencyMarkerParams->markerType));

    // Some games just stop sending any async markers when DLSSG is disabled, so a reset is needed
    if (_lastAsyncMarkerFrameId + 10 < pSetLatencyMarkerParams->frameID)
    {
        _FgNumFramesToGenerate = 0;
    }

    // RTSS reflex markers have a frameid marker in the high bits
    if (pSetLatencyMarkerParams->frameID >> 32)
    {
        if (!State::Instance().rtssReflexInjection && State::Instance().activeFgOutput == FGOutput::XeFG)
        {
            ImGuiToast notification { ImGuiToastType::Warning, 10000 };
            notification.setTitle("RTSS + XeFG detected");
            notification.setContent(
                "RTSS Reflex Injection is known to cause issues.\nEspecially when using XeFG.\nPlease disable it.");
            ImGui::InsertNotification(notification);
        }

        State::Instance().rtssReflexInjection = true;
    }

    noteMarker(pSetLatencyMarkerParams->frameID, pSetLatencyMarkerParams->markerType, pDev);

    if (State::Instance().activeFgOutput == FGOutput::DLSSG && StreamlineProxy::IsD3D12Inited() &&
        Config::Instance()->FGEnabled.value_or_default() &&
        Config::Instance()->FGDLSSGUseGamesReflexMarkers.value_or_default() && State::Instance().currentFG &&
        State::Instance().currentFG->IsActive() && !State::Instance().currentFG->IsPaused())
    {
        sl::PCLMarker marker {};
        bool noMarker = false;

        switch (pSetLatencyMarkerParams->markerType)
        {
        case SIMULATION_START:
            marker = sl::PCLMarker::eSimulationStart;
            break;

        case SIMULATION_END:
            marker = sl::PCLMarker::eSimulationEnd;
            break;

        case RENDERSUBMIT_START:
            marker = sl::PCLMarker::eRenderSubmitStart;
            break;

        case RENDERSUBMIT_END:
            marker = sl::PCLMarker::eRenderSubmitEnd;
            break;

        case PRESENT_START:
            marker = sl::PCLMarker::ePresentStart;
            break;

        case PRESENT_END:
            marker = sl::PCLMarker::ePresentEnd;
            break;

        case INPUT_SAMPLE:
            marker = sl::PCLMarker::eControllerInputSample;
            break;

        case TRIGGER_FLASH:
            marker = sl::PCLMarker::eTriggerFlash;
            break;

        case PC_LATENCY_PING:
            marker = sl::PCLMarker::eDeltaTCalculation;
            break;

        case OUT_OF_BAND_RENDERSUBMIT_START:
            marker = sl::PCLMarker::eOutOfBandRenderSubmitStart;
            break;

        case OUT_OF_BAND_RENDERSUBMIT_END:
            marker = sl::PCLMarker::eOutOfBandRenderSubmitEnd;
            break;

        case OUT_OF_BAND_PRESENT_START:
            marker = sl::PCLMarker::eOutOfBandPresentStart;
            break;

        case OUT_OF_BAND_PRESENT_END:
            marker = sl::PCLMarker::eOutOfBandPresentEnd;
            break;

        default:
            noMarker = true;
        }

        if (!noMarker && !reflex::forwarding::Active(marker))
        {
            if (pSetLatencyMarkerParams->markerType == PRESENT_START && State::Instance().currentFG != nullptr)
            {
                auto* fg = State::Instance().currentFG;
                if (auto* dlssg = dynamic_cast<DLSSG_Dx12*>(fg))
                {
                    static const bool starRailExecutable =
                        _wcsicmp(Util::ExePath().filename().c_str(), L"StarRail.exe") == 0;
                    // Only F5-loaded SDK callers are non-source here. Our native
                    // low-latency markers, game-owned Streamline and unknown callers
                    // keep their original source-clock path.
                    const bool sdkStarRailMarker = !gameCall && !_ownCall && starRailExecutable &&
                        !State::Instance().gameCalledSlInit && !State::Instance().externalFrameGeneration &&
                        State::Instance().swapchainInteropApi == SwapchainInteropApi::Dx11wDx12 &&
                        State::Instance().activeFgInput == FGInput::Upscaler;
                    // F5-DS uses these actual marker IDs for the source clock.
                    // Defer only clock adoption to the next guarded source entry:
                    // SDK worker -> source lock -> SDK Present would deadlock.
                    // Token/PCL forwarding below keeps the original marker ID.
                    // Native ZZZ owns a selected-SR ordinal plus the synchronous
                    // game's SL frame ID. Markers cannot change either. Do not enter its source
                    // lock from an SDK worker while Present waits for that worker.
                    const bool nativeZzzMarker = dlssg->OwnsNativeZzzSource() || dlssg->TracksNativeGuides();
                    if (sdkStarRailMarker && StarRailF5Ds::Selected())
                        dlssg->ObserveStarRailF5DsMarker(pSetLatencyMarkerParams->frameID);
                    else if (!sdkStarRailMarker && !nativeZzzMarker)
                        dlssg->SetFrameCountFromReflex(pSetLatencyMarkerParams->frameID);
                }
                else
                {
                    const auto frameCount = fg->FrameCount();
                    if (pSetLatencyMarkerParams->frameID - frameCount > 1)
                        LOG_WARN("FrameId Moved too much??? {} -> {}", frameCount, pSetLatencyMarkerParams->frameID);

                    if (pSetLatencyMarkerParams->frameID != frameCount)
                        fg->SetFrameCount(pSetLatencyMarkerParams->frameID);
                }

                State::Instance().reflexFrameId = pSetLatencyMarkerParams->frameID;
            }

            sl::FrameToken* frameToken = nullptr;
            uint32_t frameCount = (uint32_t) pSetLatencyMarkerParams->frameID;
            const sl::Result tokenResult = StreamlineProxy::GetNewFrameToken()(frameToken, &frameCount);
            // Independent robustness: no PCL/timing/reentry state without a
            // valid token. Preserve the original NVAPI fallback and noMarker.
            if (tokenResult != sl::Result::eOk || frameToken == nullptr)
                return noMarker ? NVAPI_OK : forwardDriver();

            const bool zzzFrame=dlssg::depth_contract::Game()==GameRouting::Identity::ZenlessZoneZero &&
                State::Instance().swapchainInteropApi==SwapchainInteropApi::None;
            if (zzzFrame && (pSetLatencyMarkerParams->frameID>UINT32_MAX ||
                static_cast<uint32_t>(*frameToken)!=frameCount))
                return noMarker ? NVAPI_OK : forwardDriver();

            LOG_TRACE("{} for frame {}", magic_enum::enum_name(marker), frameCount);

            // R897: the process was admitted by the actual StarRail source wrapper.
            // Unknown/worker callers keep parentKnown=false; no provider query or lock here.
            const bool collectMarker=HookCpuTiming::StarRailTimingActive() &&
                !State::Instance().externalFrameGeneration && !State::Instance().gameCalledSlInit &&
                State::Instance().swapchainInteropApi==SwapchainInteropApi::Dx11wDx12 &&
                State::Instance().activeFgInput==FGInput::Upscaler;
            auto markerStamp=collectMarker ? HookCpuTiming::MakeStarRailStamp(gameCall ?
                HookCpuTiming::StarRailOrigin::NvapiForwardGame : (_ownCall ?
                HookCpuTiming::StarRailOrigin::NvapiForwardOwn : HookCpuTiming::StarRailOrigin::NvapiForwardOther)) :
                HookCpuTiming::StarRailStamp{};
            if(collectMarker){
                markerStamp.marker=static_cast<uint32_t>(marker);markerStamp.frame=pSetLatencyMarkerParams->frameID;
                if (tokenResult == sl::Result::eOk && frameToken != nullptr)
                {
                    markerStamp.markerFrame=static_cast<uint64_t>(*frameToken);markerStamp.markerFrameKnown=true;
                }
            }
            HookCpuTiming::Scope markerTiming(HookCpuTiming::Stage::FgPclMarker,collectMarker);
            const auto actualPclFrame=static_cast<uint32_t>(*frameToken);
            const auto markerResult=[&] {
                // Preserve provenance only through synchronous forwarding to an
                // actual endpoint. A PCL token isn't a driver report identity.
                const MarkerSourceScope source(origin);
                const auto forwarding = reflex::forwarding::Scope::Marker(marker);
                return StreamlineProxy::PCLSetMarker()(marker, *frameToken);
            }();
            const auto markerWall=markerTiming.Finish();
            if (zzzFrame)
            {
                static std::atomic<unsigned> rows { 0 };
                if (rows.fetch_add(1,std::memory_order_relaxed)<12 || frameCount%600==0)
                    LOG_INFO("F6 ZZZ actual PCL forward: marker={} raw_id={} pcl_id={} game_caller={} thread={} result={} source_mutated=false",
                        static_cast<uint32_t>(marker),pSetLatencyMarkerParams->frameID,
                        actualPclFrame,gameCall,GetCurrentThreadId(),static_cast<int>(markerResult));
            }
            if(collectMarker){
                markerStamp.result=static_cast<uint32_t>(markerResult);markerStamp.resultKnown=true;
                HookCpuTiming::RecordStarRailCall(HookCpuTiming::StarRailCall::PclMarker,markerStamp,markerWall);
            }

            return NvAPI_Status::NVAPI_OK;
        }
        else
        {
            if (noMarker)
                return NVAPI_OK;
            else
                return forwardDriver();
        }
    }

    if (State::Instance().gameQuirks & GameQuirk::HitmanReflexHacks)
    {
        if ((pSetLatencyMarkerParams->markerType != PRESENT_START &&
             pSetLatencyMarkerParams->markerType != PRESENT_END) &&
            _lastSetSleepThread != std::this_thread::get_id())
        {
            LOG_TRACE("Skipping marker for a hack");
            return NVAPI_OK;
        }

        if (pSetLatencyMarkerParams->markerType == SIMULATION_END)
        {
            NV_LATENCY_MARKER_PARAMS newParams = *pSetLatencyMarkerParams;
            auto previousThread = _lastSetSleepThread;
            _lastSetSleepThread = std::this_thread::get_id();

            const MarkerSourceScope source(Timing::Source::Synthetic);
            newParams.markerType = RENDERSUBMIT_START;
            hkNvAPI_D3D_SetLatencyMarker(pDev, &newParams);

            newParams.markerType = RENDERSUBMIT_END;
            hkNvAPI_D3D_SetLatencyMarker(pDev, &newParams);

            _lastSetSleepThread = previousThread;
        }
    }

    if (State::Instance().activeFgOutput == FGOutput::XeFG)
        return nvapi_calls::NvAPI_D3D_SetLatencyMarker(pDev, pSetLatencyMarkerParams);

    return forwardDriver();
}

NvAPI_Status ReflexHooks::hkNvAPI_D3D12_SetAsyncFrameMarker(ID3D12CommandQueue* pCommandQueue,
                                                            NV_ASYNC_FRAME_MARKER_PARAMS* pSetAsyncFrameMarkerParams)
{
#ifdef LOG_REFLEX_CALLS
    LOG_FUNC();
#endif

    if (isGameCall(_ReturnAddress()))
        _gameCalledReflex = true;

    _lastAsyncMarkerFrameId = pSetAsyncFrameMarkerParams->frameID;

    // if (pSetAsyncFrameMarkerParams->markerType == OUT_OF_BAND_PRESENT_START)
    //{
    //     constexpr size_t history_size = 20;
    //     static size_t counter = 0;
    //     static NvU64 previous_frame_ids[history_size] = {};

    //    previous_frame_ids[counter % history_size] = pSetAsyncFrameMarkerParams->frameID;
    //    counter++;

    //    size_t valid_count = (counter < history_size) ? counter : history_size;

    //    size_t max_run_length = 1;
    //    size_t current_run = 1;

    //    for (size_t i = 1; i < valid_count; i++)
    //    {
    //        if (previous_frame_ids[i] == previous_frame_ids[i - 1])
    //        {
    //            current_run++;
    //        }
    //        else
    //        {
    //            max_run_length = std::max(max_run_length, current_run);
    //            current_run = 1;
    //        }
    //    }

    //    max_run_length = std::max(max_run_length, current_run);

    //    int detected_mode = 0;
    //    if (max_run_length >= 4)
    //        detected_mode = 3;
    //    else if (max_run_length == 3)
    //        detected_mode = 2;
    //    else if (max_run_length == 2)
    //        detected_mode = 1;

    //    // --- Stability filter ---
    //    static int candidate_mode = 0; // No FG at start
    //    static int candidate_count = 0;
    //    constexpr int stability_threshold = 4;

    //    if (detected_mode == candidate_mode)
    //    {
    //        candidate_count++;
    //    }
    //    else
    //    {
    //        candidate_mode = detected_mode;
    //        candidate_count = 1;
    //    }

    //    // Redundant
    //    // max_run_length = std::max(max_run_length, current_run);

    //    // Only commit after stable detection
    //    if (candidate_count >= stability_threshold)
    //    {
    //        if (candidate_mode == 0 && _FgNumFramesToGenerate > 0)
    //        {
    //            _FgNumFramesToGenerate = 0;
    //            LOG_DEBUG("DLSS FG no longer detected");
    //        }
    //        else if (_FgNumFramesToGenerate != candidate_mode)
    //        {
    //            _FgNumFramesToGenerate = candidate_mode;

    //            LOG_DEBUG("DLSS FG detected: {}x mode", candidate_mode + 1);
    //        }
    //    }
    //}

    if (State::Instance().activeFgOutput == FGOutput::XeFG)
        return nvapi_calls::NvAPI_D3D12_SetAsyncFrameMarker(pCommandQueue, pSetAsyncFrameMarkerParams);

    return o_NvAPI_D3D12_SetAsyncFrameMarker(pCommandQueue, pSetAsyncFrameMarkerParams);
}

NvAPI_Status ReflexHooks::hkNvAPI_Vulkan_SetLatencyMarker(HANDLE vkDevice,
                                                          NV_VULKAN_LATENCY_MARKER_PARAMS* pSetLatencyMarkerParams)
{
#ifdef LOG_REFLEX_CALLS
    LOG_FUNC();
#endif

    const bool gameCall = isGameCall(_ReturnAddress());
    if (gameCall)
        _gameCalledReflex = true;
    const auto origin = markerSource != Timing::Source::Unknown ? markerSource :
        (gameCall ? Timing::Source::Application : Timing::Source::Unknown);
    const auto forwardDriver = [&] {
        const auto point = PointFor(pSetLatencyMarkerParams->markerType);
        return SendTimingMarker(Timing::Api::Vulkan, vkDevice, pSetLatencyMarkerParams->frameID, point, origin,
                                [&] { return o_NvAPI_Vulkan_SetLatencyMarker(vkDevice, pSetLatencyMarkerParams); });
    };

    _updatesWithoutMarker = 0;

    // A bridged game: XeFG's XeLL gets the marker (and its frame ID is noted for XeFG to follow), the driver still gets
    // it too. Our own markers are not the game's.
    if (!_ownCall)
    {
        if (auto* xellDevice = vkForwardDevice())
        {
            xellMarker(xellDevice, pSetLatencyMarkerParams->frameID, (uint32_t) pSetLatencyMarkerParams->markerType);
            return forwardDriver();
        }
    }

    State::Instance().reflexFrameId = pSetLatencyMarkerParams->frameID;

    const auto result = forwardDriver();
    if (result == NVAPI_OK && pSetLatencyMarkerParams->markerType == VULKAN_SIMULATION_START)
        _vkTimingMarkerDevice.store(vkDevice, std::memory_order_relaxed);
    return result;
}

NvAPI_Status ReflexHooks::hkNvAPI_Vulkan_SetSleepMode(HANDLE vkDevice,
                                                      NV_VULKAN_SET_SLEEP_MODE_PARAMS* pSetSleepModeParams)
{
#ifdef LOG_REFLEX_CALLS
    LOG_FUNC();
#endif
    std::scoped_lock lock(_sleepModeMutex);

    const bool gameCall = isGameCall(_ReturnAddress());
    if (gameCall)
    {
        _gameCalledReflex = true;
        _gameCalledSetSleepMode = true;
    }

    // Our own calls: as in hkNvAPI_D3D_SetSleepMode, not stored (update() would see a Vulkan sleep device and hand the
    // cap to Reflex); they carry the cap themselves when the low latency keeps it.
    if (_ownCall)
        return o_NvAPI_Vulkan_SetSleepMode(vkDevice, pSetSleepModeParams);

    // A bridged game: the mode goes to XeFG's XeLL, the driver gets it with low latency off. Asked before the new mode
    // is stored: a change of owner hands the previous one over first.
    auto* xellDevice = vkForwardDevice();

    // Store for later so we can adjust the fps whenever we want
    memcpy(&_lastVkSleepParams, pSetSleepModeParams, sizeof(NV_VULKAN_SET_SLEEP_MODE_PARAMS));
    _lastVkSleepDev = vkDevice;
    _lastVulkanBlocked = GameSleepMode::Untracked;

    if (xellDevice != nullptr)
        return forwardVkSleepMode(xellDevice, vkDevice, *pSetSleepModeParams);

    if (_minimumIntervalUs != 0)
        pSetSleepModeParams->minimumIntervalUs = (std::max<decltype(pSetSleepModeParams->minimumIntervalUs)>)(pSetSleepModeParams->minimumIntervalUs, _minimumIntervalUs);

    const bool blocked = gameCall && BlockReportedGameMode();
    auto effective = *pSetSleepModeParams;
    if (blocked) ApplyBlockedGameMode(effective);
    const auto result = o_NvAPI_Vulkan_SetSleepMode(vkDevice, blocked ? &effective : pSetSleepModeParams);
    if (gameCall && result == NVAPI_OK)
        _lastVulkanBlocked = blocked ? GameSleepMode::Blocked : GameSleepMode::Original;
    return result;
}

NvAPI_Status ReflexHooks::hkNvAPI_Vulkan_Sleep(HANDLE vkDevice, NvU64 signalValue)
{
#ifdef LOG_REFLEX_CALLS
    LOG_FUNC();
#endif

    if (isGameCall(_ReturnAddress()))
        _gameCalledReflex = true;

    // A bridged game: XeFG's XeLL sleeps here. The driver's Sleep (its mode is off, nothing to wait for) still runs
    // whatever XeLL said, it signals the semaphore the game waits on.
    if (!_ownCall)
    {
        if (auto* xellDevice = vkForwardDevice())
            xellSleep(xellDevice);
    }

    return o_NvAPI_Vulkan_Sleep(vkDevice, signalValue);
}

NvAPI_Status ReflexHooks::hkNvAPI_Vulkan_GetLatency(HANDLE vkDevice, NV_VULKAN_LATENCY_RESULT_PARAMS* pGetLatencyParams)
{
    return readVulkanLatency(vkDevice, pGetLatencyParams);
}

NvAPI_Status ReflexHooks::readVulkanLatency(HANDLE vkDevice, NV_VULKAN_LATENCY_RESULT_PARAMS* pGetLatencyParams,
                                            ReportRoute* route)
{
#ifdef LOG_REFLEX_CALLS
    LOG_FUNC();
#endif

    // A bridged game: XeLL's report (fakenvapi's), copied field by field into the Vulkan layout
    if (!_ownCall)
    {
        if (auto* xellDevice = vkForwardDevice())
        {
            std::scoped_lock lock(_sleepModeMutex);

            // Not freed, like the others: static and big
            static NV_LATENCY_RESULT_PARAMS* d3dResults = new NV_LATENCY_RESULT_PARAMS();
            *d3dResults = {};
            d3dResults->version = NV_LATENCY_RESULT_PARAMS_VER;

            if (route) *route = { ReportDevice(Timing::Api::D3D, xellDevice, true), true };
            const auto result = nvapi_calls::NvAPI_D3D_GetLatency(xellDevice, d3dResults);

            if (result != NVAPI_OK)
                return result;

            for (size_t i = 0; i < std::size(d3dResults->frameReport); i++)
            {
                const auto& from = d3dResults->frameReport[i];
                auto& to = pGetLatencyParams->frameReport[i];

                to = {};
                to.frameID = from.frameID;
                to.inputSampleTime = from.inputSampleTime;
                to.simStartTime = from.simStartTime;
                to.simEndTime = from.simEndTime;
                to.renderSubmitStartTime = from.renderSubmitStartTime;
                to.renderSubmitEndTime = from.renderSubmitEndTime;
                to.presentStartTime = from.presentStartTime;
                to.presentEndTime = from.presentEndTime;
                to.driverStartTime = from.driverStartTime;
                to.driverEndTime = from.driverEndTime;
                to.osRenderQueueStartTime = from.osRenderQueueStartTime;
                to.osRenderQueueEndTime = from.osRenderQueueEndTime;
                to.gpuRenderStartTime = from.gpuRenderStartTime;
                to.gpuRenderEndTime = from.gpuRenderEndTime;
            }

            return NVAPI_OK;
        }
    }

    if (route)
    {
        const bool markerOnly = fakenvapi::isUsingAsMainNvapi();
        *route = { ReportDevice(Timing::Api::Vulkan, vkDevice, markerOnly), markerOnly };
    }
    return o_NvAPI_Vulkan_GetLatency(vkDevice, pGetLatencyParams);
}

void ReflexHooks::hookReflex(PFN_NvApi_QueryInterface& queryInterface)
{
    if (!_inited)
    {
#ifdef _DEBUG
        LOG_FUNC();
#endif

        o_NvAPI_D3D_SetSleepMode = GET_INTERFACE(NvAPI_D3D_SetSleepMode, queryInterface);
        o_NvAPI_D3D_Sleep = GET_INTERFACE(NvAPI_D3D_Sleep, queryInterface);
        o_NvAPI_D3D_GetLatency = GET_INTERFACE(NvAPI_D3D_GetLatency, queryInterface);
        o_NvAPI_D3D_SetLatencyMarker = GET_INTERFACE(NvAPI_D3D_SetLatencyMarker, queryInterface);
        o_NvAPI_D3D12_SetAsyncFrameMarker = GET_INTERFACE(NvAPI_D3D12_SetAsyncFrameMarker, queryInterface);
        o_NvAPI_Vulkan_SetLatencyMarker = GET_INTERFACE(NvAPI_Vulkan_SetLatencyMarker, queryInterface);
        o_NvAPI_Vulkan_SetSleepMode = GET_INTERFACE(NvAPI_Vulkan_SetSleepMode, queryInterface);
        o_NvAPI_Vulkan_Sleep = GET_INTERFACE(NvAPI_Vulkan_Sleep, queryInterface);
        o_NvAPI_Vulkan_GetLatency = GET_INTERFACE(NvAPI_Vulkan_GetLatency, queryInterface);
        o_NvAPI_Vulkan_InitLowLatencyDevice = GET_INTERFACE(NvAPI_Vulkan_InitLowLatencyDevice, queryInterface);

        _inited = o_NvAPI_D3D_SetSleepMode && o_NvAPI_D3D_Sleep && o_NvAPI_D3D_GetLatency &&
                  o_NvAPI_D3D_SetLatencyMarker && o_NvAPI_D3D12_SetAsyncFrameMarker &&
                  o_NvAPI_Vulkan_SetLatencyMarker && o_NvAPI_Vulkan_SetSleepMode && o_NvAPI_Vulkan_Sleep &&
                  o_NvAPI_Vulkan_GetLatency;

        if (_inited)
            LOG_DEBUG("Inited Reflex hooks");
    }
}

uint8_t ReflexHooks::dlssgFrameCountToGenerate() { return _FgNumFramesToGenerate; }

void ReflexHooks::setDlssgFrameCount(uint8_t count) { _FgNumFramesToGenerate = count; }

bool ReflexHooks::isReflexHooked() { return _inited; }

void* ReflexHooks::getHookedReflex(unsigned int InterfaceId)
{
    if (InterfaceId == GET_ID(NvAPI_D3D_SetSleepMode) && o_NvAPI_D3D_SetSleepMode)
    {
        return &hkNvAPI_D3D_SetSleepMode;
    }
    if (InterfaceId == GET_ID(NvAPI_D3D_Sleep) && o_NvAPI_D3D_Sleep)
    {
        return &hkNvAPI_D3D_Sleep;
    }
    if (InterfaceId == GET_ID(NvAPI_D3D_GetLatency) && o_NvAPI_D3D_GetLatency)
    {
        return &hkNvAPI_D3D_GetLatency;
    }
    if (InterfaceId == GET_ID(NvAPI_D3D_SetLatencyMarker) && o_NvAPI_D3D_SetLatencyMarker)
    {
        return &hkNvAPI_D3D_SetLatencyMarker;
    }
    if (InterfaceId == GET_ID(NvAPI_D3D12_SetAsyncFrameMarker) && o_NvAPI_D3D12_SetAsyncFrameMarker)
    {
        return &hkNvAPI_D3D12_SetAsyncFrameMarker;
    }
    if (InterfaceId == GET_ID(NvAPI_Vulkan_SetLatencyMarker) && o_NvAPI_Vulkan_SetLatencyMarker)
    {
        return &hkNvAPI_Vulkan_SetLatencyMarker;
    }
    if (InterfaceId == GET_ID(NvAPI_Vulkan_SetSleepMode) && o_NvAPI_Vulkan_SetSleepMode)
    {
        return &hkNvAPI_Vulkan_SetSleepMode;
    }
    if (InterfaceId == GET_ID(NvAPI_Vulkan_Sleep) && o_NvAPI_Vulkan_Sleep)
    {
        return &hkNvAPI_Vulkan_Sleep;
    }
    if (InterfaceId == GET_ID(NvAPI_Vulkan_GetLatency) && o_NvAPI_Vulkan_GetLatency)
    {
        return &hkNvAPI_Vulkan_GetLatency;
    }

    return nullptr;
}

#define UPDATE_TIMING_ENTRY(name, type)                                                                                \
    if (validTimingInterval(frameReport.name##StartTime, frameReport.name##EndTime))                                  \
    {                                                                                                                  \
        double name##Pos = (double) (frameReport.name##StartTime - start) / rangeUs;                                   \
        double name##Length = (double) (frameReport.name##EndTime - frameReport.name##StartTime) / rangeUs;            \
        timingData[TimingType::type] = TimingEntry { .position = name##Pos, .length = name##Length };                  \
    }                                                                                                                  \
    else                                                                                                               \
    {                                                                                                                  \
        timingData[TimingType::type].reset();                                                                          \
    }

bool ReflexHooks::updateTimingData(TimingReportSnapshot& snapshot)
{
    // Only the polling UI owns this cache; no marker thread can mutate it.
    snapshot = {};
    if (!_inited && !hasSourceReflex(Timing::Api::D3D) && !hasSourceReflex(Timing::Api::Vulkan))
        return false;

    uint64_t driverNewestFrame = 0, driverSourceFrame = 0;
    const auto selectFrame = [&](const auto& reports, const ReportRoute& route, uint64_t sourceFirstFrame) {
        driverNewestFrame = reports[std::size(reports) - 1].frameID;
        if (!route.sourcePresentOnly) return ReflexReportPolicy::LatestCompleted(reports, route.markerOnly);
        std::lock_guard lock(markerTimingMutex);
        for (size_t index = std::size(reports); index-- > 0;)
        {
            const auto& report = reports[index];
            if (report.frameID < sourceFirstFrame) continue;
            const auto marks = markerTiming.Read(route.device, report.frameID);
            if (marks.Span(Timing::Point::PresentStart, Timing::Point::PresentEnd) != Timing::Source::NativeBoundary ||
                !ReflexReportPolicy::ValidInterval(report.presentStartTime, report.presentEndTime)) continue;
            if (auto range = ReflexReportPolicy::RangeFor(report))
                return std::optional{ReflexReportPolicy::Selection{index, std::size(reports) - 1,
                    reports[std::size(reports) - 1].frameID, *range}};
        }
        return std::optional<ReflexReportPolicy::Selection>{};
    };

    auto processFrameReport = [&](const auto& frameReport, const ReflexReportPolicy::Selection& selection,
                                  const ReportRoute& route) -> bool
    {
        if (route.sourcePresentOnly && gameCalledReflex()) return false;
        TimingReportSnapshot report {};
        auto& timingData = report.timingData;
        // Missing endpoints are zero, not timestamps. Use the same complete-pair
        // rule for the graph range, individual entries and raw durations.
        const auto validTimingInterval = ReflexReportPolicy::ValidInterval;
        const auto start = selection.range.begin;
        const auto end = selection.range.end;
        const double rangeUs = static_cast<double>(end - start);
        report.markerOnly = route.markerOnly;
        // Monitor-only freshness: fgLastFrame does not advance with FG off.
        // Enrichment arrival/expiry cannot refresh a repeated report or cause
        // fallback to an older report when this selected report becomes stale.
        static ReflexReportPolicy::Freshness freshness;
        const auto reportTick=GetTickCount64();
        if (!freshness.Observe(frameReport.frameID, selection.range, route.device, route.markerOnly, reportTick))
            return false;
        const auto marks = [&] {
            if (route.markerOnly || !route.device.generation) return Timing::Marks {};
            std::lock_guard lock(markerTimingMutex);
            return markerTiming.Read(route.device, frameReport.frameID);
        }();
        using Timing::Point;
        report.present = marks.Span(Point::PresentStart, Point::PresentEnd);
        if (route.sourcePresentOnly && report.present != Timing::Source::NativeBoundary) return false;
        const bool sourceSimulation = marks.At(Point::SimStart) == Timing::Source::NativeBoundary &&
            marks.At(Point::SimEnd) == Timing::Source::FirstSubmit &&
            validTimingInterval(frameReport.simStartTime, frameReport.simEndTime) &&
            frameReport.simStartTime < frameReport.simEndTime && frameReport.simEndTime <= frameReport.presentStartTime;
        if (!route.sourcePresentOnly || sourceSimulation)
            report.simulation = marks.Span(Point::SimStart, Point::SimEnd);
        if (!route.sourcePresentOnly)
            report.renderSubmit = marks.Span(Point::SubmitStart, Point::SubmitEnd);

        // GpuTimeline caches frame/device IDs, but no report-instance receipt.
        // The same IDs may name a later report with different submit/endpoints,
        // including reuse not seen by this polling UI. Aligning an old anchor by
        // a newly computed offset would invent a same-report association. Leave
        // all enrichment unknown until the producer supplies instance evidence.
        report.frameId = frameReport.frameID;
        const auto simulationEnd = report.markerOnly ? frameReport.presentEndTime : frameReport.gpuRenderEndTime;
        if ((!route.sourcePresentOnly || (sourceSimulation && simulationEnd >= frameReport.simEndTime)) &&
            validTimingInterval(frameReport.simStartTime, simulationEnd) && simulationEnd > frameReport.simStartTime)
            report.simulationLatencyMs = static_cast<double>(simulationEnd - frameReport.simStartTime) / 1000.0;
        if (validTimingInterval(frameReport.osRenderQueueStartTime, frameReport.osRenderQueueEndTime) &&
            validTimingInterval(frameReport.gpuRenderStartTime, frameReport.gpuRenderEndTime))
            if (const auto queue = ReflexQueueTiming::Split(report.frameId, report.markerOnly,
                frameReport.osRenderQueueStartTime, frameReport.osRenderQueueEndTime,
                frameReport.gpuRenderStartTime, frameReport.gpuRenderEndTime))
            {
                report.beforeGpuQueueMs = queue->beforeGpuMs;
                PipelineTiming::PublishStage(PipelineTiming::Stage::PreGpuQueue, queue->beforeGpuMs);
                timingData[TimingType::BeforeGpu] = TimingEntry {
                    .position = static_cast<double>(frameReport.osRenderQueueStartTime - start) / rangeUs,
                    .length = queue->beforeGpuMs * 1000.0 / rangeUs };
            }
        // The current D3D SDK declares this field; the Vulkan report does not.
        // Never interpret reserved bytes or fakenvapi's synthetic GPU durations.
        if constexpr (requires { frameReport.gpuActiveRenderTimeUs; })
        {
            if (!report.markerOnly && frameReport.gpuActiveRenderTimeUs != 0)
                report.gpuActiveRenderTimeUs = frameReport.gpuActiveRenderTimeUs;
        }

        static std::atomic<ULONGLONG> nextRawReport{0};const auto rawTick=GetTickCount64();
        if(rawTick>=nextRawReport.load(std::memory_order_relaxed)){
            nextRawReport.store(rawTick+500,std::memory_order_relaxed);
            const auto duration = [&](uint64_t begin, uint64_t finish) {
                if (!validTimingInterval(begin, finish))
                    return -1.0;
                return static_cast<double>(finish - begin) / 1000.0;
            };
            LOG_INFO("R858 Reflex raw: pid={} frame={} range_ms={:.4f} submit_ms={:.4f} present_ms={:.4f} driver_ms={:.4f} queue_ms={:.4f} gpu_ms={:.4f} estimated={} raw_units=us gpu_active_ms={:.4f} gpu_active_valid={} report_frame_valid={} report_begin_us={} report_end_us={} queue_valid={} queue_begin_us={} queue_end_us={} gpu_valid={} gpu_begin_us={} gpu_end_us={} selection=latest_valid_completed report_index={} newest_index={} newest_slot_frame={} skipped_invalid_slots={} report_device=0x{:x} report_unchanged_ms={} queue_nested_valid={} before_gpu_ms={:.4f} simulation_source={} submit_source={} present_source={} report_api={} report_device_generation={} bridge_enriched=false nr_enriched=false enrichment=unknown_report_instance sample_age_ms=UNKNOWN physical_queue=UNKNOWN display_owner=UNKNOWN sim_ms={:.4f}",
                GetCurrentProcessId(),report.frameId,rangeUs/1000.0,
                duration(frameReport.renderSubmitStartTime,frameReport.renderSubmitEndTime),
                duration(frameReport.presentStartTime,frameReport.presentEndTime),
                report.markerOnly ? -1.0 : duration(frameReport.driverStartTime,frameReport.driverEndTime),
                report.markerOnly ? -1.0 : duration(frameReport.osRenderQueueStartTime,frameReport.osRenderQueueEndTime),
                report.markerOnly ? -1.0 : duration(frameReport.gpuRenderStartTime,frameReport.gpuRenderEndTime),report.markerOnly,
                report.gpuActiveRenderTimeUs ? static_cast<double>(*report.gpuActiveRenderTimeUs)/1000.0 : -1.0,
                report.gpuActiveRenderTimeUs.has_value(),report.frameId!=0,start,end,
                !report.markerOnly && validTimingInterval(frameReport.osRenderQueueStartTime,frameReport.osRenderQueueEndTime),
                frameReport.osRenderQueueStartTime,frameReport.osRenderQueueEndTime,
                !report.markerOnly && validTimingInterval(frameReport.gpuRenderStartTime,frameReport.gpuRenderEndTime),
                frameReport.gpuRenderStartTime,frameReport.gpuRenderEndTime,
                selection.index,selection.newestIndex,selection.newestFrame,selection.newestIndex-selection.index,
                route.device.address,freshness.UnchangedMs(reportTick),report.beforeGpuQueueMs.has_value(),
                report.beforeGpuQueueMs.value_or(-1.0),Timing::Name(report.simulation),Timing::Name(report.renderSubmit),
                Timing::Name(report.present),route.device.api == Timing::Api::D3D ? "d3d" : "vulkan",route.device.generation,
                route.sourcePresentOnly && !sourceSimulation ? -1.0 : duration(frameReport.simStartTime,frameReport.simEndTime));
        }
        timingData[TimingType::TimeRange] = TimingEntry { .position = 0, .length = rangeUs };
        if (!route.sourcePresentOnly || sourceSimulation)
        {
            UPDATE_TIMING_ENTRY(sim, Simulation)
        }
        if (!route.sourcePresentOnly)
        {
            UPDATE_TIMING_ENTRY(renderSubmit, RenderSubmit)
        }
        UPDATE_TIMING_ENTRY(present, Present)
        if (!report.markerOnly)
        {
            UPDATE_TIMING_ENTRY(driver, Driver)
            UPDATE_TIMING_ENTRY(osRenderQueue, OsRenderQueue) // raw, overlaps GpuRender
            UPDATE_TIMING_ENTRY(gpuRender, GpuRender)
        }

        // Publish all timings, their report ID and provenance together before returning to the UI.
        snapshot = report;
        if (route.sourcePresentOnly) driverSourceFrame = report.frameId;
        return true;
    };

    const auto readDriver = [&]() -> bool {
        Microsoft::WRL::ComPtr<IUnknown> sleepDevice;
        bool sourceD3D = false;
        uint64_t sourceFirstFrame = 0;
        {
            std::scoped_lock lock(_sleepModeMutex, _sleepObservationMutex);
            auto* markersDev = _lastFrameId[SIMULATION_START].load() != 0 ? _lastDev[SIMULATION_START].load() : nullptr;
            sourceD3D = !gameCalledReflex() && _sourceReportD3D;
            if (sourceD3D)
            {
                sleepDevice = _sourceReportD3D;
                sourceFirstFrame = _sourceReportD3DFirstFrame;
            }
            else if (gameCalledReflex() || !_sourceReportVulkan)
                sleepDevice = _lastSleepDev ? _lastSleepDev : _observedSleepDev ? _observedSleepDev :
                    _ownSleepDev ? _ownSleepDev : markersDev;
        }
        // Pin the exact D3D device; the external query and its callbacks run without
        // either publication lock. No observation grants mode/cap ownership.
        if (sleepDevice && o_NvAPI_D3D_GetLatency)
        {
            static thread_local NV_LATENCY_RESULT_PARAMS results;
            results = {};
            results.version = NV_LATENCY_RESULT_PARAMS_VER;
            ReportRoute route;
            if (sourceD3D) route = { ReportDevice(Timing::Api::D3D, sleepDevice.Get(), false), false, true };
            const auto result = sourceD3D ? o_NvAPI_D3D_GetLatency(sleepDevice.Get(), &results)
                                          : readD3DLatency(sleepDevice.Get(), &results, &route);
            if (result != NVAPI_OK)
            {
                LOG_WARN("NvAPI_D3D_GetLatency failed: {}", magic_enum::enum_name(result));
                return false;
            }
            // Selection follows completion order; never use the live marker ID.
            const auto selection = selectFrame(results.frameReport, route, sourceFirstFrame);
            if (sourceD3D)
            {
                std::scoped_lock lock(_sleepObservationMutex);
                if (_sourceReportD3D != sleepDevice.Get() || _sourceReportD3DFirstFrame != sourceFirstFrame) return false;
            }
            return selection && processFrameReport(results.frameReport[selection->index], *selection, route);
        }

        // Vulkan handles retain their existing serialized lifetime contract.
        std::scoped_lock lock(_sleepModeMutex);
        const bool sourceVulkan = !gameCalledReflex() && _sourceReportVulkan;
        const auto vkDevice = sourceVulkan ? _sourceReportVulkan :
            (_lastVkSleepDev ? _lastVkSleepDev : _vkTimingMarkerDevice.load(std::memory_order_relaxed));
        if (vkDevice && o_NvAPI_Vulkan_GetLatency)
        {
            static NV_VULKAN_LATENCY_RESULT_PARAMS results;
            results = {};
            results.version = NV_VULKAN_LATENCY_RESULT_PARAMS_VER;
            ReportRoute route;
            if (sourceVulkan) route = { ReportDevice(Timing::Api::Vulkan, vkDevice, false), false, true };
            const auto result = sourceVulkan ? o_NvAPI_Vulkan_GetLatency(vkDevice, &results)
                                             : readVulkanLatency(vkDevice, &results, &route);
            if (result != NVAPI_OK)
            {
                LOG_WARN("NvAPI_Vulkan_GetLatency failed: {}", magic_enum::enum_name(result));
                return false;
            }
            const auto selection = selectFrame(results.frameReport, route, sourceVulkan ? _sourceReportVulkanFirstFrame : 0);
            return selection && processFrameReport(results.frameReport[selection->index], *selection, route);
        }

        return false;
    };

    const bool hasDriver = readDriver();
    const auto cpu = native::lowlatency::ReadSourceCpuTiming();
    if (!cpu.frame) return hasDriver;

    const auto now = PipelineTiming::QpcNow();
    const auto presentUs = PipelineTiming::QpcDeltaMs(cpu.presentStart, cpu.presentEnd) * 1000.0;
    if (!now || now < cpu.presentEnd || presentUs <= 0.0 || PipelineTiming::QpcDeltaMs(cpu.presentEnd, now) > 2000.0)
        return hasDriver;

    const auto simUs = cpu.simulationEnd <= cpu.presentStart
        ? PipelineTiming::QpcDeltaMs(cpu.simulationStart, cpu.simulationEnd) * 1000.0 : 0.0;
    const bool hasDriverSimulation = driverSourceFrame != 0 && snapshot.timingData[TimingType::Simulation].has_value();
    const bool useCpu = !hasDriver || (!hasDriverSimulation && (simUs > 0.0 || !driverSourceFrame));
    static std::atomic<ULONGLONG> nextCpuReport{0};
    const auto cpuTick = GetTickCount64();
    if (cpuTick >= nextCpuReport.load(std::memory_order_relaxed))
    {
        nextCpuReport.store(cpuTick + 500, std::memory_order_relaxed);
        LOG_INFO("R858 Reflex source CPU: pid={} source_frame={} source_device=0x{:x} api={} dx11_bridge={} "
                 "sim_ms={:.4f} present_ms={:.4f} clock=qpc driver_newest_frame={} driver_source_frame={} selected={}",
                 GetCurrentProcessId(), cpu.frame, reinterpret_cast<uintptr_t>(cpu.device),
                 cpu.api == native::lowlatency::Api::D3D ? "d3d" : "vulkan", cpu.bridge,
                 simUs > 0.0 ? simUs / 1000.0 : -1.0, presentUs / 1000.0, driverNewestFrame, driverSourceFrame,
                 useCpu ? "source_cpu" : "driver");
    }
    if (!useCpu) return hasDriver;

    const auto start = simUs > 0.0 ? cpu.simulationStart : cpu.presentStart;
    const auto rangeUs = PipelineTiming::QpcDeltaMs(start, cpu.presentEnd) * 1000.0;
    const auto presentOffsetUs = PipelineTiming::QpcDeltaMs(start, cpu.presentStart) * 1000.0;
    snapshot = {};
    snapshot.frameId = cpu.frame;
    snapshot.markerOnly = true;
    snapshot.present = Timing::Source::NativeBoundary;
    snapshot.timingData[TimingType::TimeRange] = TimingEntry{0.0, rangeUs};
    snapshot.timingData[TimingType::Present] = TimingEntry{presentOffsetUs / rangeUs, presentUs / rangeUs};
    if (simUs > 0.0)
    {
        snapshot.simulation = Timing::Source::FirstSubmit;
        snapshot.timingData[TimingType::Simulation] = TimingEntry{0.0, simUs / rangeUs};
    }
    return true;
}

void ReflexHooks::refreshGameMode(bool isVulkan)
{
    if (State::Instance().activeFgOutput != FGOutput::NoFG || State::Instance().gameCalledSlInit ||
        !gameCalledSetSleepMode() || fakenvapi::isUsingAsMainNvapi()) return;

    const bool blocked = BlockReportedGameMode();
    const auto desired = blocked ? GameSleepMode::Blocked : GameSleepMode::Original;
    auto& applied = isVulkan ? _lastVulkanBlocked : _lastD3DBlocked;
    const auto needsReplay = [desired](GameSleepMode current) {
        return current != GameSleepMode::Untracked && current != desired;
    };
    if (!needsReplay(applied.load(std::memory_order_relaxed))) return;

    std::scoped_lock lock(_sleepModeMutex);
    const auto now = GetTickCount64();
    if (!needsReplay(applied.load(std::memory_order_relaxed)) || now < _nextGameModeRetryAt) return;
    const uint32_t interval = _minimumIntervalUs.load(std::memory_order_relaxed);
    const auto refresh = [blocked, interval](auto* device, const auto& requested, auto setter) {
        if (!device || !setter) return false;
        auto effective = requested;
        effective.minimumIntervalUs = (std::max)(effective.minimumIntervalUs,
                                                 static_cast<decltype(effective.minimumIntervalUs)>(interval));
        if (blocked) ApplyBlockedGameMode(effective);
        return setter(device, &effective) == NVAPI_OK;
    };
    const bool accepted = isVulkan ? refresh(_lastVkSleepDev, _lastVkSleepParams, o_NvAPI_Vulkan_SetSleepMode)
                                  : refresh(_lastSleepDev, _lastSleepParams, o_NvAPI_D3D_SetSleepMode);
    if (accepted) applied = desired;
    else _nextGameModeRetryAt = now + static_cast<uint64_t>(native::lowlatency::kSleepModeRetryMs);
}

// For updating information about Reflex hooks
void ReflexHooks::update(bool fgActive, bool isVulkan)
{
    if (State::Instance().externalFrameGeneration)
    {
        State::Instance().reflexLimitsFps = false;
        State::Instance().reflexShowWarning = false;
        return;
    }
    refreshGameMode(isVulkan);
    // We can still use just the markers to limit the fps with Reflex disabled
    // But need to fallback in case a game stops sending them for some reason
    _updatesWithoutMarker++;

    State::Instance().reflexShowWarning = false;

    // Only the game's own Reflex calls say it is forwarded (vkForwardDevice, VK_NV_low_latency2); with no bridge to
    // forward to it no longer is, whenever the game calls next
    auto* bridgedXell = isVulkan ? bridgedXellDevice() : nullptr;

    if (bridgedXell == nullptr)
        noteBridgedForwarding(false);

    // Reject before reading provider metadata or waiting for continuity.
    // This existing path only releases our cap; it has no FG-input work.
    if (_updatesWithoutMarker > 20 || !_inited)
    {
        State::Instance().reflexLimitsFps = false;
        // No marker owner remains to update the old divided cap. Release only
        // our override; setFPSLimit restores the game's recorded interval.
        if (_minimumIntervalUs != 0 || _fpsLimitRetry.load(std::memory_order_relaxed))
            setFPSLimit(0);
        return;
    }

    // Keep provider access inside its existing execution/lifetime contract.
    // Lifecycle takes DLSSG's continuity lock without adding work depth; only
    // scalars escape, before any setFPSLimit/NVAPI call or driver pacing wait.
    const auto fgOutput = State::Instance().activeFgOutput;
    bool hasFgProvider = false;
    UINT appliedFramesToGenerate = 0;
    if (auto* fg = State::Instance().currentFG; fg != nullptr)
    {
        hasFgProvider = true;
        // An Off/caller-inactive cap update needs no provider metadata. In
        // particular, do not wait for a retained provider's continuity lock
        // before restoring the undivided cap below. This is bookkeeping only;
        // real Present/submission/teardown keep their execution guards.
        fgActive = fgActive && Config::Instance()->FGEnabled.value_or_default();
        if (fgActive)
        {
            auto pacingExecution = fg->GuardExecution(FGExecutionScope::Lifecycle);
            fgActive = Config::Instance()->FGEnabled.value_or_default() && fg->IsActive() && !fg->IsPaused();
            if (fgActive && fgOutput == FGOutput::DLSSG)
                appliedFramesToGenerate = fg->GetInterpolatedFrameCount();
        }
    }

    std::unique_lock updateLock(_updateMutex, std::try_to_lock);
    if (!updateLock.owns_lock()) return; // a reentrant/concurrent observation can use the next update
    bool d3dModeKnown, vkModeKnown, ll2ModeKnown, d3dLowLatency, vkLowLatency;
    {
        std::scoped_lock modeLock(_sleepModeMutex);
        d3dModeKnown = _lastSleepDev != nullptr;
        vkModeKnown = _lastVkSleepDev != nullptr;
        ll2ModeKnown = _lastLl2ModeSet;
        d3dLowLatency = _lastSleepParams.bLowLatencyMode;
        vkLowLatency = _lastVkSleepParams.bLowLatencyMode;
    }
    // Only immutable facts escape the short publication lock. Cap setters keep
    // their own serialization, with no outer state lock held across callbacks.
    if (bridgedXell != nullptr && (vkModeKnown || ll2ModeKnown || gameIsSendingMarkers()))
    {
        // XeFG's XeLL holds the cap, with the game's sleep mode or one we send (setFPSLimit) once markers come, as on
        // D3D; while it cannot (XellHoldsCap) OptiScaler's limiter does. The Vulkan present and the bridge's D3D12
        // present both come here: the answer must not depend on fgActive, or it flips every frame.
        State::Instance().reflexLimitsFps = XellHoldsCap();
    }
    else if (isVulkan && vkModeKnown)
    {
        // fgActive doesn't matter for vulkan
        // isUsingAsMainNvapi() because fakenvapi might override the reflex' setting and we don't know it
        State::Instance().reflexLimitsFps = fakenvapi::isUsingAsMainNvapi() || vkLowLatency;
    }
    else if (!isVulkan && XefgOutput() && (d3dModeKnown || gameIsSendingMarkers()))
    {
        // The game's Reflex goes to XeFG's XeLL with low latency on (SleepModeForOutput), with a mode from us when it
        // never sets one: XeLL holds the cap while it can (XellHoldsCap), OptiScaler's limiter otherwise.
        State::Instance().reflexLimitsFps = XellHoldsCap();
    }
    else if (d3dModeKnown)
    {
        // Don't use when: Real Reflex markers + FSR FG + Reflex disabled, causes huge input latency
        State::Instance().reflexLimitsFps =
            fakenvapi::isUsingAsMainNvapi() || !fgActive || d3dLowLatency;
        State::Instance().reflexShowWarning = State::Instance().activeFgOutput == FGOutput::FSRFG &&
                                              !fakenvapi::isUsingAsMainNvapi() && fgActive &&
                                              d3dLowLatency;
    }
    else
    {
        State::Instance().reflexLimitsFps = false;
    }

    // Disable reflex fps limiting when reflex is force disabled
    // TODO: It changes without pressing apply, XeLL with XeFG can't actually be disabled so this is wrong
    //
    // Wait for fakenvapi to be merged into Opti for better integration
    //
    // if (State::Instance().reflexLimitsFps && (fakenvapi::isUsingAsMainNvapi() ||
    // fakenvapi::isUsingOnNvidia())
    // &&
    //    Config::Instance()->FN_ForceReflex.value_or_default() == 1)
    //{
    //    State::Instance().reflexLimitsFps = false;
    //}

    static float lastFps = 0;
    static bool lastReflexLimitsFps = State::Instance().reflexLimitsFps;
    static LowLatencyMode lastLowLatencyMode = fakenvapi::getCurrentMode();

    // Reset required when toggling Reflex
    const bool reflexLimitsFps = State::Instance().reflexLimitsFps;
    if (reflexLimitsFps != lastReflexLimitsFps)
    {
        if (!setFPSLimit(0)) return; // Keep the transition pending after a rejected release.
        lastReflexLimitsFps = reflexLimitsFps;
        lastFps = 0;
    }
    else if (fakenvapi::isUsingAsMainNvapi() && lastLowLatencyMode != fakenvapi::getCurrentMode())
    {
        const auto mode = fakenvapi::getCurrentMode();
        if (!setFPSLimit(0)) return;
        lastLowLatencyMode = mode;
        lastFps = 0;
    }

    // With XeFG, a game that only marks frames gets its sleep mode from setFPSLimit alone: once more when its markers
    // start, or with no cap change and no change of the cap's owner XeLL would never get one and never sleep
    static bool lastXefgMarkers = false;

    if (const bool xefgMarkers = XefgOutput() && gameIsSendingMarkers(); xefgMarkers != lastXefgMarkers)
    {
        if (xefgMarkers && !setFPSLimit(lastFps)) return;
        lastXefgMarkers = xefgMarkers;
    }

    if (!State::Instance().reflexLimitsFps)
        return;

    float currentFps = Config::Instance()->FramerateLimit.value_or_default();
    // Keep native-game detection's existing compatibility policy separate
    // from the provider count used solely for the cap calculation below.
    static uint8_t lastFgNumFramesToGenerate = 0;

    if (lastFgNumFramesToGenerate != _FgNumFramesToGenerate)
    {
        if (fakenvapi::isUsingAsMainNvapi())
        {
            // Don't reload when using Dynamic MFG
            if (State::Instance().dlssgLastSetMode != sl::DLSSGMode::eDynamic &&
                !Config::Instance()->FGDLSSGForceDMFG.value_or_default())
            {
                State::Instance().fakenvapiReloadLowLatency = true;
            }

            // fakenvapi's latency techs fall apart with more than 1 fake frame
            if (Config::Instance()->FN_ForceReflex.value_or_default() != ForceReflex::ForceEnable &&
                (State::Instance().dlssgLastSetMode == sl::DLSSGMode::eDynamic || _FgNumFramesToGenerate > 1))
            {
                Config::Instance()->FN_ForceReflex.set_volatile_value(ForceReflex::ForceDisable);
            }
        }

        lastFgNumFramesToGenerate = _FgNumFramesToGenerate;

        if (_FgNumFramesToGenerate == 0)
            LOG_DEBUG("DLSS FG no longer detected");
        else
            LOG_DEBUG("DLSS FG detected, mode: {}x", _FgNumFramesToGenerate + 1);
    }

    // Native Evaluate reports the game's count. Our DLSSG provider must use
    // its applied count, never that stale report or the saved request while
    // disabled/paused/recreating. Other outputs retain their own cap policy.
    const UINT framesToGenerate = hasFgProvider ? appliedFramesToGenerate :
        _FgNumFramesToGenerate.load(std::memory_order_relaxed);
    if (fgActive && fgOutput == FGOutput::FSRFG)
    {
        currentFps /= 2;
    }
    else if (framesToGenerate > 0 && fakenvapi::isUsingAsMainNvapi() &&
             fakenvapi::getCurrentMode() != LowLatencyMode::XeLL)
    {
        currentFps /= (static_cast<float>(framesToGenerate) + 1.0f);
    }

    // A no-marker return may have released the override since lastFps was
    // recorded. Reacquiring that owner must resend even an unchanged cap.
    const auto currentInterval = currentFps <= 0.0f ? 0u
        : static_cast<uint32_t>(std::round(1'000'000 / currentFps));
    if (currentFps != lastFps || currentInterval != _minimumIntervalUs ||
        _fpsLimitRetry.load(std::memory_order_relaxed))
    {
        if (setFPSLimit(currentFps))
            lastFps = currentFps;
    }
}

// 0 - disables the fps cap
bool ReflexHooks::setFPSLimit(float fps)
{
    if (State::Instance().externalFrameGeneration)
        return false;
    const auto requestedIntervalUs = fps == 0.0f ? 0u
        : static_cast<uint32_t>(std::round(1'000'000 / fps));

    std::scoped_lock lock(_sleepModeMutex);

    bool submitted = false;
    NvAPI_Status result = NVAPI_OK;
    const char* resultApi = "none";
    uint32_t submittedIntervalUs = 0;
    const auto observe = [&](const char* api, uint32_t intervalUs, NvAPI_Status status) {
        submitted = true;
        // Preserve the first refusal; otherwise report the last accepted endpoint.
        if (result == NVAPI_OK)
        {
            result = status;
            resultApi = api;
            submittedIntervalUs = intervalUs;
        }
    };

    if (_lastSleepDev != nullptr)
    {
        NV_SET_SLEEP_MODE_PARAMS temp {};
        memcpy(&temp, &_lastSleepParams, sizeof(NV_SET_SLEEP_MODE_PARAMS));
        // Removing our override restores the independent upstream interval.
        temp.minimumIntervalUs = (std::max<decltype(temp.minimumIntervalUs)>)(temp.minimumIntervalUs, requestedIntervalUs);

        if (XefgOutput())
        {
            temp = ForOutput(temp);
            const auto intervalUs = temp.minimumIntervalUs;
            const auto status = nvapi_calls::NvAPI_D3D_SetSleepMode(_lastSleepDev, &temp);
            observe("D3D/XeLL", intervalUs, status);
        }
        else
        {
            const bool knownGameMode = _lastD3DBlocked != GameSleepMode::Untracked;
            const bool blocked = knownGameMode && BlockReportedGameMode();
            if (blocked) ApplyBlockedGameMode(temp);
            const auto intervalUs = temp.minimumIntervalUs;
            const auto status = o_NvAPI_D3D_SetSleepMode(_lastSleepDev, &temp);
            if (status == NVAPI_OK && knownGameMode)
                _lastD3DBlocked = blocked ? GameSleepMode::Blocked : GameSleepMode::Original;
            observe("D3D", intervalUs, status);
        }
    }
    else if (auto* markerDev = _lastDev[SIMULATION_START].load();
             XefgOutput() && markerDev != nullptr && gameIsSendingMarkers() && bridgedXellDevice() == nullptr)
    {
        // A D3D game that marks frames but never sets a sleep mode: XeLL gets one from us, or it never sleeps
        NV_SET_SLEEP_MODE_PARAMS temp {};
        temp.version = NV_SET_SLEEP_MODE_PARAMS_VER;
        temp.minimumIntervalUs = requestedIntervalUs;
        temp = ForOutput(temp);
        const auto intervalUs = temp.minimumIntervalUs;
        const auto status = nvapi_calls::NvAPI_D3D_SetSleepMode(markerDev, &temp);
        observe("D3D/markers", intervalUs, status);
    }

    // A bridged Vulkan game: retain the existing owner hand-over before submitting its cap.
    auto* xellDevice = _lastVkSleepDev != nullptr ? vkForwardDevice() : bridgedXellDevice();

    if (xellDevice != nullptr)
    {
        native::xefgreflex::SleepMode mode;

        if (_lastVkSleepDev != nullptr)
            mode = ToMode(_lastVkSleepParams);
        else if (_lastLl2ModeSet)
            mode = _lastLl2Mode;
        else
            mode.lowLatency = true;

        if (_lastVkSleepDev != nullptr || _lastLl2ModeSet || gameIsSendingMarkers())
        {
            const auto intervalUs = (std::max)(mode.minimumIntervalUs, requestedIntervalUs);
            auto temp = XellSleepModeParams(mode, intervalUs);
            const auto submittedUs = temp.minimumIntervalUs;
            const auto status = nvapi_calls::NvAPI_D3D_SetSleepMode(xellDevice, &temp);
            observe("bridged-XeLL", submittedUs, status);
        }
    }
    else if (_lastVkSleepDev != nullptr)
    {
        NV_VULKAN_SET_SLEEP_MODE_PARAMS temp {};
        memcpy(&temp, &_lastVkSleepParams, sizeof(NV_VULKAN_SET_SLEEP_MODE_PARAMS));
        const bool knownGameMode = _lastVulkanBlocked != GameSleepMode::Untracked;
        const bool blocked = knownGameMode && BlockReportedGameMode();
        if (blocked) ApplyBlockedGameMode(temp);
        temp.minimumIntervalUs = (std::max<decltype(temp.minimumIntervalUs)>)(temp.minimumIntervalUs, requestedIntervalUs);
        const auto intervalUs = temp.minimumIntervalUs;
        const auto status = o_NvAPI_Vulkan_SetSleepMode(_lastVkSleepDev, &temp);
        if (status == NVAPI_OK && knownGameMode)
            _lastVulkanBlocked = blocked ? GameSleepMode::Blocked : GameSleepMode::Original;
        observe("Vulkan", intervalUs, status);
    }

    const bool accepted = submitted && result == NVAPI_OK;
    // Existing cap-change log, also once on failure/recovery. Repeated refusals
    // of the same request do no IO, even when the driver changes its error code.
    static bool logged = false, lastAccepted = false, lastHadSubmission = false;
    static uint32_t lastRequestedUs = 0, lastSubmittedUs = 0;
    if (!logged || requestedIntervalUs != lastRequestedUs || accepted != lastAccepted || submitted != lastHadSubmission ||
        (accepted && submittedIntervalUs != lastSubmittedUs))
    {
        logged = true;
        lastAccepted = accepted;
        lastHadSubmission = submitted;
        lastRequestedUs = requestedIntervalUs;
        lastSubmittedUs = submittedIntervalUs;
        if (accepted)
            LOG_INFO("Set FPS Limit to: {} requested_interval_us={} result_api={} submitted_interval_us={} status={} accepted=true",
                     fps, requestedIntervalUs, resultApi, submittedIntervalUs, static_cast<int>(result));
        else if (submitted)
            LOG_WARN("Set FPS Limit to: {} requested_interval_us={} result_api={} submitted_interval_us={} status={} accepted=false; cache unchanged, retry on update",
                     fps, requestedIntervalUs, resultApi, submittedIntervalUs, static_cast<int>(result));
        else
            LOG_INFO("Set FPS Limit pending: {} requested_interval_us={} submitted=false status=UNKNOWN accepted=false; no sleep-mode owner",
                     fps, requestedIntervalUs);
    }

    // A failure (or no endpoint) must not make an unchanged next update look applied.
    if (accepted)
        _minimumIntervalUs = requestedIntervalUs;
    // Partial submissions or a later return to the old target still need a retry.
    _fpsLimitRetry.store(!accepted, std::memory_order_relaxed);
    return accepted;
}

uint64_t ReflexHooks::lastMarkerFrameId(NV_LATENCY_MARKER_TYPE type)
{
    return (size_t) type < std::size(_lastFrameId) ? _lastFrameId[type].load(std::memory_order_relaxed) : 0;
}

uint32_t ReflexHooks::gameXellFrameId()
{
    if (!gameCalledReflex() || !gameIsSendingMarkers())
        return 0;

    if (const auto renderSubmit = lastMarkerFrameId(RENDERSUBMIT_START); renderSubmit != 0)
        return (uint32_t) renderSubmit;

    return (uint32_t) lastMarkerFrameId(SIMULATION_START);
}

bool ReflexHooks::gameIsSendingMarkers()
{
    return _lastMarkerFrame != 0 && ((State::Instance().fgLastFrame < _lastMarkerFrame) ||
                                     (State::Instance().fgLastFrame - _lastMarkerFrame) < 5);
}

bool ReflexHooks::ensureTable(PFN_NvApi_QueryInterface queryInterface)
{
    if (!_inited && queryInterface != nullptr)
        hookReflex(queryInterface);

    return _inited;
}

using reflex::OwnCallScope;

bool ReflexHooks::hasSourceReflex(Timing::Api api)
{
    if (fakenvapi::isUsingAsMainNvapi()) return false;
    if (api == Timing::Api::Vulkan)
        return o_NvAPI_Vulkan_SetSleepMode && o_NvAPI_Vulkan_Sleep && o_NvAPI_Vulkan_SetLatencyMarker &&
               o_NvAPI_Vulkan_GetLatency && o_NvAPI_Vulkan_InitLowLatencyDevice;
    return o_NvAPI_D3D_SetSleepMode && o_NvAPI_D3D_Sleep && o_NvAPI_D3D_SetLatencyMarker && o_NvAPI_D3D_GetLatency;
}

NvAPI_Status ReflexHooks::sourceSleepMode(IUnknown* device, NV_SET_SLEEP_MODE_PARAMS* params)
{
    std::scoped_lock lock(_sleepModeMutex);
    if (params->bLowLatencyMode ? gameCalledReflex() : gameCalledSetSleepMode()) return NVAPI_ERROR;
    OwnCallScope scope(_ownCall);
    return o_NvAPI_D3D_SetSleepMode(device, params);
}

NvAPI_Status ReflexHooks::sourceSleepModeVulkan(HANDLE device, NV_VULKAN_SET_SLEEP_MODE_PARAMS* params)
{
    std::scoped_lock lock(_sleepModeMutex);
    if (params->bLowLatencyMode ? gameCalledReflex() : gameCalledSetSleepMode()) return NVAPI_ERROR;
    OwnCallScope scope(_ownCall);
    return o_NvAPI_Vulkan_SetSleepMode(device, params);
}

NvAPI_Status ReflexHooks::sourceSleep(IUnknown* device)
{
    if (gameCalledReflex()) return NVAPI_ERROR;
    OwnCallScope scope(_ownCall);
    return o_NvAPI_D3D_Sleep(device);
}

NvAPI_Status ReflexHooks::sourceSleepVulkan(HANDLE device, NvU64 value)
{
    if (gameCalledReflex()) return NVAPI_ERROR;
    OwnCallScope scope(_ownCall);
    return o_NvAPI_Vulkan_Sleep(device, value);
}

NvAPI_Status ReflexHooks::sourceMarker(Timing::Api api, void* device, uint64_t frame, Timing::Point point)
{
    if (gameCalledReflex()) return NVAPI_ERROR;
    OwnCallScope scope(_ownCall);
    using enum Timing::Point;
    NV_LATENCY_MARKER_TYPE d3dType;
    NV_VULKAN_LATENCY_MARKER_TYPE vkType;
    switch (point)
    {
    case SimStart: d3dType = SIMULATION_START; vkType = VULKAN_SIMULATION_START; break;
    case SimEnd: d3dType = SIMULATION_END; vkType = VULKAN_SIMULATION_END; break;
    case PresentStart: d3dType = PRESENT_START; vkType = VULKAN_PRESENT_START; break;
    case PresentEnd: d3dType = PRESENT_END; vkType = VULKAN_PRESENT_END; break;
    default: return NVAPI_INVALID_ARGUMENT;
    }
    const auto source = point == SimEnd ? Timing::Source::FirstSubmit : Timing::Source::NativeBoundary;
    const auto send = [&](auto&& forward) {
        return SendTimingMarker(api, device, frame, point, source, forward);
    };
    if (api == Timing::Api::Vulkan)
    {
        NV_VULKAN_LATENCY_MARKER_PARAMS params {};
        params.version = NV_VULKAN_LATENCY_MARKER_PARAMS_VER;
        params.frameID = frame;
        params.markerType = vkType;
        const auto result = send([&] { return o_NvAPI_Vulkan_SetLatencyMarker(device, &params); });
        if (result == NVAPI_OK && point == PresentEnd && !gameCalledReflex())
        {
            std::scoped_lock lock(_sleepModeMutex);
            if (_sourceReportVulkan != device) _sourceReportVulkanFirstFrame = frame;
            _sourceReportVulkan = device;
        }
        return result;
    }

    auto* d3dDevice = static_cast<IUnknown*>(device);
    NV_LATENCY_MARKER_PARAMS params {};
    params.version = NV_LATENCY_MARKER_PARAMS_VER;
    params.frameID = frame;
    params.markerType = d3dType;
    const auto result = send([&] { return o_NvAPI_D3D_SetLatencyMarker(d3dDevice, &params); });
    if (result == NVAPI_OK && point == PresentEnd && !gameCalledReflex())
    {
        std::scoped_lock lock(_sleepObservationMutex);
        if (_sourceReportD3D != d3dDevice) _sourceReportD3DFirstFrame = frame;
        _sourceReportD3D = d3dDevice;
    }
    return result;
}

void ReflexHooks::forgetSourceReport(Timing::Api api, void* device)
{
    if (api == Timing::Api::Vulkan)
    {
        std::scoped_lock lock(_sleepModeMutex);
        if (_sourceReportVulkan == device) _sourceReportVulkan = nullptr;
    }
    else
    {
        std::scoped_lock lock(_sleepObservationMutex);
        if (_sourceReportD3D == device) _sourceReportD3D = nullptr;
    }
}

NvAPI_Status ReflexHooks::ownSetSleepMode(IUnknown* pDev, NV_SET_SLEEP_MODE_PARAMS* pParams)
{
    std::scoped_lock lock(_sleepModeMutex);

    // The game's own SetSleepMode is the last word, even one that came in just before ours. With XeFG so is any mode
    // its side set (Streamline's calls are not the game's module) or that we sent for a game that only marks frames
    // (setFPSLimit): our stop would turn XeLL's low latency and cap off under it.
    if (_gameCalledSetSleepMode || (XefgOutput() && (_lastSleepDev != nullptr || gameIsSendingMarkers())))
        return NVAPI_OK;

    OwnCallScope scope(_ownCall);
    return hkNvAPI_D3D_SetSleepMode(pDev, pParams);
}

// Streamline's own modules (sl.interposer, sl.reflex, sl.pcl, sl.dlss_g ...) and the DLSS frame generation module
static bool IsStreamlineModule(HMODULE module)
{
    if (module == nullptr)
        return false;

    static std::mutex cacheMutex;
    static std::unordered_map<HMODULE, bool> cache;

    std::scoped_lock lock(cacheMutex);

    if (auto it = cache.find(module); it != cache.end())
        return it->second;

    wchar_t path[MAX_PATH] {};
    GetModuleFileNameW(module, path, MAX_PATH);

    auto name = std::filesystem::path(path).filename().wstring();
    std::transform(name.begin(), name.end(), name.begin(), ::towlower);

    const bool streamline = name.starts_with(L"sl.") || name == L"nvngx_dlssg.dll";
    cache[module] = streamline;
    return streamline;
}

bool ReflexHooks::isGameCall(void* returnAddress)
{
    if (_ownCall)
        return false;

    // A game that started Streamline itself may run its own Reflex through it (NBA 2K27): Streamline's calls are its
    if (State::Instance().gameCalledSlInit)
        return true;

    // Otherwise Streamline is the one OptiScaler loaded for its own DLSS frame generation output: its Reflex calls are
    // OptiScaler's, not the game's
    return !IsStreamlineModule(Util::GetCallerModule(returnAddress));
}

void ReflexHooks::forgetSleepDevice(IUnknown* pDev)
{
    std::scoped_lock lock(_sleepModeMutex);

    ForgetTimingDevice(Timing::Api::D3D, pDev);
    if (pDev != nullptr && _lastSleepDev == pDev)
    {
        _lastSleepDev = nullptr;
        _lastSleepParams = {};
        _lastD3DBlocked = GameSleepMode::Untracked;
    }

    {
        std::scoped_lock observationLock(_sleepObservationMutex);
        if (pDev != nullptr && _ownSleepDev == pDev) _ownSleepDev = nullptr;
        if (pDev != nullptr && _observedSleepDev == pDev) _observedSleepDev = nullptr;
    }

    // The markers' devices too: GetLatency and setFPSLimit fall back to the last simulation start's (the next marker
    // puts a live one back)
    for (auto& dev : _lastDev)
    {
        if (auto* expected = pDev; expected != nullptr)
            dev.compare_exchange_strong(expected, nullptr);
    }
}

NvAPI_Status ReflexHooks::ownSleep(IUnknown* pDev)
{
    OwnCallScope scope(_ownCall);
    return hkNvAPI_D3D_Sleep(pDev);
}

NvAPI_Status ReflexHooks::ownSetLatencyMarker(IUnknown* pDev, NV_LATENCY_MARKER_PARAMS* pParams,
                                               Timing::Source source)
{
    OwnCallScope scope(_ownCall);
    const MarkerSourceScope timing(source);
    return hkNvAPI_D3D_SetLatencyMarker(pDev, pParams);
}

NvAPI_Status ReflexHooks::ownGetLatency(IUnknown* pDev, NV_LATENCY_RESULT_PARAMS* pParams)
{
    OwnCallScope scope(_ownCall);
    return hkNvAPI_D3D_GetLatency(pDev, pParams);
}

void ReflexHooks::forgetSleepDeviceVulkan(HANDLE vkDevice)
{
    std::scoped_lock lock(_sleepModeMutex);

    ForgetTimingDevice(Timing::Api::Vulkan, vkDevice);
    if (auto expected = vkDevice; expected)
        _vkTimingMarkerDevice.compare_exchange_strong(expected, nullptr, std::memory_order_relaxed);
    if (vkDevice != nullptr && _lastVkSleepDev == vkDevice)
    {
        _lastVkSleepDev = nullptr;
        _lastVulkanBlocked = GameSleepMode::Untracked;
    }
}

NvAPI_Status ReflexHooks::ownSetSleepModeVulkan(HANDLE vkDevice, NV_VULKAN_SET_SLEEP_MODE_PARAMS* pParams)
{
    std::scoped_lock lock(_sleepModeMutex);

    // The game's own SetSleepMode is the last word, even one that came in just before ours
    if (_gameCalledSetSleepMode)
        return NVAPI_OK;

    OwnCallScope scope(_ownCall);
    return hkNvAPI_Vulkan_SetSleepMode(vkDevice, pParams);
}

NvAPI_Status ReflexHooks::ownSleepVulkan(HANDLE vkDevice, NvU64 signalValue)
{
    OwnCallScope scope(_ownCall);
    return hkNvAPI_Vulkan_Sleep(vkDevice, signalValue);
}

NvAPI_Status ReflexHooks::ownSetLatencyMarkerVulkan(HANDLE vkDevice, NV_VULKAN_LATENCY_MARKER_PARAMS* pParams,
                                                     Timing::Source source)
{
    OwnCallScope scope(_ownCall);
    const MarkerSourceScope timing(source);
    return hkNvAPI_Vulkan_SetLatencyMarker(vkDevice, pParams);
}

NvAPI_Status ReflexHooks::ownGetLatencyVulkan(HANDLE vkDevice, NV_VULKAN_LATENCY_RESULT_PARAMS* pParams)
{
    OwnCallScope scope(_ownCall);
    return hkNvAPI_Vulkan_GetLatency(vkDevice, pParams);
}

NvAPI_Status ReflexHooks::ownInitLowLatencyDeviceVulkan(HANDLE vkDevice, HANDLE* signalSemaphore)
{
    if (o_NvAPI_Vulkan_InitLowLatencyDevice == nullptr)
        return NVAPI_NO_IMPLEMENTATION;

    return o_NvAPI_Vulkan_InitLowLatencyDevice(vkDevice, signalSemaphore);
}

void ReflexHooks::noteGameVulkanLowLatency2(bool setSleepMode)
{
    std::scoped_lock lock(_sleepModeMutex);

    _gameCalledReflex = true;

    if (setSleepMode)
        _gameCalledSetSleepMode = true;
}
