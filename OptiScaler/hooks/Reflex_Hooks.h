#pragma once
#include <d3d12.h>
#include <atomic>
#include <mutex>
#include <nvapi/NvApiTypes.h>

#include "Hook_Utils.h"
#include "low_latency/ll_util.h"
#include <native/XefgReflexRule.h>
#include <runtime/ReflexMarkerTiming.h>

enum TimingType : uint32_t
{
    TimeRange, // Raw range in microseconds, stored in length; other entries are normalized
    Simulation,
    RenderSubmit,
    Present,
    Driver,
    OsRenderQueue,
    BeforeGpu, // Only the non-overlapping prefix of the OS queue window.
    GpuRender,

    TimingTypeCOUNT
};

class ReflexHooks
{
    inline static bool _inited = false;
    inline static std::atomic<uint32_t> _minimumIntervalUs = 0; // Last accepted override, not the attempted value.
    inline static std::atomic<bool> _fpsLimitRetry = false;
    inline static NV_SET_SLEEP_MODE_PARAMS _lastSleepParams {};
    inline static IUnknown* _lastSleepDev = nullptr;
    enum class GameSleepMode { Untracked, Original, Blocked };
    inline static std::atomic<GameSleepMode> _lastD3DBlocked = GameSleepMode::Untracked;
    inline static std::atomic<GameSleepMode> _lastVulkanBlocked = GameSleepMode::Untracked;
    inline static uint64_t _nextGameModeRetryAt = 0;
    // Timing observations do not authorize a cap or replace its SetSleepMode device.
    inline static IUnknown* _ownSleepDev = nullptr;
    inline static IUnknown* _observedSleepDev = nullptr;
    inline static IUnknown* _sourceReportD3D = nullptr;
    inline static HANDLE _sourceReportVulkan = nullptr;
    inline static uint64_t _sourceReportD3DFirstFrame = 0;
    inline static uint64_t _sourceReportVulkanFirstFrame = 0;
    inline static std::mutex _sleepObservationMutex;
    inline static std::mutex _updateMutex;
    inline static std::atomic<uint8_t> _FgNumFramesToGenerate = 0;
    inline static std::atomic<uint64_t> _lastAsyncMarkerFrameId = 0;
    inline static std::atomic<uint64_t> _updatesWithoutMarker = 0;

    inline static std::atomic<uint64_t> _lastMarkerFrame = 0;

    inline static NV_VULKAN_SET_SLEEP_MODE_PARAMS _lastVkSleepParams {};
    inline static HANDLE _lastVkSleepDev = nullptr;
    inline static std::atomic<HANDLE> _vkTimingMarkerDevice = nullptr; // Not a cap/Sleep owner.

    inline static std::thread::id _lastSetSleepThread {};

    // A bridged Vulkan game's own Reflex calls going to XeFG's XeLL (native/XefgReflexRule.h): logged when it changes
    // (noteBridgedForwarding), and whether the NvAPI_Vulkan_* calls have been handed to their new owner since it
    // changed (written under _sleepModeMutex)
    inline static std::atomic<bool> _bridgedForwarding = false;
    inline static std::atomic<bool> _vkNvApiForwarding = false;
    // The sleep mode a game set through VK_NV_low_latency2 (null set: none), for the cap hand-over (_sleepModeMutex)
    inline static native::xefgreflex::SleepMode _lastLl2Mode {};
    inline static bool _lastLl2ModeSet = false;

    // The device the NvAPI_Vulkan_* calls go to XeLL on, else null; the first call after a change gives the game's last
    // sleep mode to its new owner
    static ID3D12Device* vkForwardDevice();
    // The marker bookkeeping every game marker does: the frame IDs XeFG follows (gameXellFrameId) and the menu read
    static void noteMarker(uint64_t frameId, uint32_t markerType, IUnknown* device);
    static NvAPI_Status forwardVkSleepMode(ID3D12Device* xellDevice, HANDLE vkDevice,
                                           const NV_VULKAN_SET_SLEEP_MODE_PARAMS& game);

    // The game's own Reflex calls versus OptiScaler's (ownSetSleepMode and friends, Optical F5Low's low latency): ours
    // go through the same wrappers, so they take the same routing, but they are not "the game sends markers".
    inline static thread_local bool _ownCall = false;
    inline static std::atomic<bool> _gameCalledReflex = false;
    struct ReportRoute
    {
        ReflexMarkerTiming::Device device;
        bool markerOnly = false; // Emulated/marker-only provider, NOT native marker estimates.
        bool sourcePresentOnly = false;
    };
    static NvAPI_Status readD3DLatency(IUnknown*, NV_LATENCY_RESULT_PARAMS*, ReportRoute* = nullptr);
    static NvAPI_Status readVulkanLatency(HANDLE, NV_VULKAN_LATENCY_RESULT_PARAMS*, ReportRoute* = nullptr);
    inline static std::atomic<bool> _gameCalledSetSleepMode = false;
    // Keep mode parameters bound to their device. Sleep observations use a
    // separate short lock so driver Sleep callbacks never wait on cap setters.
    inline static std::recursive_mutex _sleepModeMutex;
    static void noteSleepDevice(IUnknown* device, bool ownCall);
    static void refreshGameMode(bool isVulkan);

    // D3D
    inline static decltype(&NvAPI_D3D_SetSleepMode) o_NvAPI_D3D_SetSleepMode = nullptr;
    inline static decltype(&NvAPI_D3D_GetSleepStatus) o_NvAPI_D3D_GetSleepStatus = nullptr;
    inline static decltype(&NvAPI_D3D_Sleep) o_NvAPI_D3D_Sleep = nullptr;
    inline static decltype(&NvAPI_D3D_GetLatency) o_NvAPI_D3D_GetLatency = nullptr;
    inline static decltype(&NvAPI_D3D_SetLatencyMarker) o_NvAPI_D3D_SetLatencyMarker = nullptr;
    inline static decltype(&NvAPI_D3D12_SetAsyncFrameMarker) o_NvAPI_D3D12_SetAsyncFrameMarker = nullptr;

    static NvAPI_Status hkNvAPI_D3D_SetSleepMode(IUnknown* pDev, NV_SET_SLEEP_MODE_PARAMS* pSetSleepModeParams);
    static NvAPI_Status hkNvAPI_D3D_Sleep(IUnknown* pDev);
    static NvAPI_Status hkNvAPI_D3D_GetLatency(IUnknown* pDev, NV_LATENCY_RESULT_PARAMS* pGetLatencyParams);
    static NvAPI_Status hkNvAPI_D3D_SetLatencyMarker(IUnknown* pDev, NV_LATENCY_MARKER_PARAMS* pSetLatencyMarkerParams);
    static NvAPI_Status hkNvAPI_D3D12_SetAsyncFrameMarker(ID3D12CommandQueue* pCommandQueue,
                                                          NV_ASYNC_FRAME_MARKER_PARAMS* pSetAsyncFrameMarkerParams);

    // Vulkan
    inline static decltype(&NvAPI_Vulkan_SetLatencyMarker) o_NvAPI_Vulkan_SetLatencyMarker = nullptr;
    inline static decltype(&NvAPI_Vulkan_SetSleepMode) o_NvAPI_Vulkan_SetSleepMode = nullptr;
    inline static decltype(&NvAPI_Vulkan_Sleep) o_NvAPI_Vulkan_Sleep = nullptr;
    inline static decltype(&NvAPI_Vulkan_GetLatency) o_NvAPI_Vulkan_GetLatency = nullptr;
    // Not part of the hooked table (only our own low latency calls it); resolved with the rest, and optional
    inline static decltype(&NvAPI_Vulkan_InitLowLatencyDevice) o_NvAPI_Vulkan_InitLowLatencyDevice = nullptr;

    static NvAPI_Status hkNvAPI_Vulkan_SetLatencyMarker(HANDLE vkDevice,
                                                        NV_VULKAN_LATENCY_MARKER_PARAMS* pSetLatencyMarkerParams);
    static NvAPI_Status hkNvAPI_Vulkan_SetSleepMode(HANDLE vkDevice,
                                                    NV_VULKAN_SET_SLEEP_MODE_PARAMS* pSetSleepModeParams);
    static NvAPI_Status hkNvAPI_Vulkan_Sleep(HANDLE vkDevice, NvU64 signalValue);
    static NvAPI_Status hkNvAPI_Vulkan_GetLatency(HANDLE vkDevice, NV_VULKAN_LATENCY_RESULT_PARAMS* pGetLatencyParams);

    VALIDATE_MEMBER_HOOK(hkNvAPI_D3D_SetSleepMode, decltype(&NvAPI_D3D_SetSleepMode))
    VALIDATE_MEMBER_HOOK(hkNvAPI_D3D_Sleep, decltype(&NvAPI_D3D_Sleep))
    VALIDATE_MEMBER_HOOK(hkNvAPI_D3D_GetLatency, decltype(&NvAPI_D3D_GetLatency))
    VALIDATE_MEMBER_HOOK(hkNvAPI_D3D_SetLatencyMarker, decltype(&NvAPI_D3D_SetLatencyMarker))
    VALIDATE_MEMBER_HOOK(hkNvAPI_D3D12_SetAsyncFrameMarker, decltype(&NvAPI_D3D12_SetAsyncFrameMarker))
    VALIDATE_MEMBER_HOOK(hkNvAPI_Vulkan_SetLatencyMarker, decltype(&NvAPI_Vulkan_SetLatencyMarker))
    VALIDATE_MEMBER_HOOK(hkNvAPI_Vulkan_SetSleepMode, decltype(&NvAPI_Vulkan_SetSleepMode))
    VALIDATE_MEMBER_HOOK(hkNvAPI_Vulkan_Sleep, decltype(&NvAPI_Vulkan_Sleep))
    VALIDATE_MEMBER_HOOK(hkNvAPI_Vulkan_GetLatency, decltype(&NvAPI_Vulkan_GetLatency))

  public:
    struct TimingReportSnapshot
    {
        std::optional<TimingEntry> timingData[TimingType::TimingTypeCOUNT] {};
        uint64_t frameId = 0;
        std::optional<uint32_t> gpuActiveRenderTimeUs;
        std::optional<double> simulationLatencyMs;
        std::optional<double> beforeGpuQueueMs; // actual nested endpoints, same report; absent is unknown
        // fakenvapi reports marker times only; its driver/queue/GPU placeholders are not measurements.
        bool markerOnly = false;
        ReflexMarkerTiming::Source simulation = ReflexMarkerTiming::Source::Unknown;
        ReflexMarkerTiming::Source renderSubmit = ReflexMarkerTiming::Source::Unknown;
        ReflexMarkerTiming::Source present = ReflexMarkerTiming::Source::Unknown;
        // Same report frame, calibrated GPU endpoints; absent is unknown.
        std::optional<TimingEntry> bridgeGpu, nrGpu;
        std::optional<double> bridgeGpuMs, nrGpuMs;
        double clockUncertaintyUs = 0.0;
    };

    static void hookReflex(PFN_NvApi_QueryInterface& queryInterface);
    static uint8_t dlssgFrameCountToGenerate();
    static void setDlssgFrameCount(uint8_t count);
    static bool isReflexHooked();
    static void* getHookedReflex(unsigned int InterfaceId);
    // Returns a complete UI-owned report under the existing device lifetime lock, or clears it on failure.
    static bool updateTimingData(TimingReportSnapshot& snapshot);
    static bool gameIsSendingMarkers();
    // The frame ID the last marker of this type carried (the game's, or ours while it does not call Reflex)
    static uint64_t lastMarkerFrameId(NV_LATENCY_MARKER_TYPE type);
    // While the game's own Reflex feeds XeLL (through fakenvapi with its IDs): the XeLL frame ID of the frame being
    // rendered, the one whose render submit started last (its simulation may be a frame ahead), or its last simulation
    // start's when it sends no render submit markers. 0 when the game sends none.
    static uint32_t gameXellFrameId();

    // Calls OptiScaler makes itself (native/NativeLowLatency.cpp). Call ensureTable first. They run the hooked
    // wrappers, so XeFG's routing and fakenvapi's modes apply as for the game's calls, without counting as the game's.
    // OptiScaler's stored fps cap is never put into them: our SetSleepMode carries its own.
    static bool ensureTable(PFN_NvApi_QueryInterface queryInterface);
    static bool hasSourceReflex(ReflexMarkerTiming::Api api);
    static NvAPI_Status sourceSleepMode(IUnknown* device, NV_SET_SLEEP_MODE_PARAMS* params);
    static NvAPI_Status sourceSleepModeVulkan(HANDLE device, NV_VULKAN_SET_SLEEP_MODE_PARAMS* params);
    static NvAPI_Status sourceSleep(IUnknown* device);
    static NvAPI_Status sourceSleepVulkan(HANDLE device, NvU64 value);
    static NvAPI_Status sourceMarker(ReflexMarkerTiming::Api api, void* device, uint64_t frame,
                                     ReflexMarkerTiming::Point point);
    static void forgetSourceReport(ReflexMarkerTiming::Api api, void* device);
    static NvAPI_Status ownSetSleepMode(IUnknown* pDev, NV_SET_SLEEP_MODE_PARAMS* pParams);
    static NvAPI_Status ownSleep(IUnknown* pDev);
    static NvAPI_Status ownSetLatencyMarker(IUnknown* pDev, NV_LATENCY_MARKER_PARAMS* pParams,
                                            ReflexMarkerTiming::Source source);
    static NvAPI_Status ownGetLatency(IUnknown* pDev, NV_LATENCY_RESULT_PARAMS* pParams);
    // Same four, for a native Vulkan game (native/NativeDriverVk.cpp): vkDevice is the game's VkDevice, reinterpreted as
    // the HANDLE the Vulkan Reflex entry points take.
    static NvAPI_Status ownSetSleepModeVulkan(HANDLE vkDevice, NV_VULKAN_SET_SLEEP_MODE_PARAMS* pParams);
    static NvAPI_Status ownSleepVulkan(HANDLE vkDevice, NvU64 signalValue);
    static NvAPI_Status ownSetLatencyMarkerVulkan(HANDLE vkDevice, NV_VULKAN_LATENCY_MARKER_PARAMS* pParams,
                                                  ReflexMarkerTiming::Source source);
    static NvAPI_Status ownGetLatencyVulkan(HANDLE vkDevice, NV_VULKAN_LATENCY_RESULT_PARAMS* pParams);
    // NvAPI_Vulkan_InitLowLatencyDevice: initialises the device as a low latency device and returns the timeline
    // semaphore its Sleep signals (the app has to wait for it). NVAPI_NO_IMPLEMENTATION when the interface is missing.
    static NvAPI_Status ownInitLowLatencyDeviceVulkan(HANDLE vkDevice, HANDLE* signalSemaphore);
    // The game calls Reflex through VK_NV_low_latency2 (vkSetLatencySleepModeNV, vkLatencySleepNV, vkSetLatencyMarkerNV):
    // the game's own Reflex, as far as our low latency is concerned (it stands aside). Not for our own calls.
    static void noteGameVulkanLowLatency2(bool setSleepMode);
    // A Vulkan game on the present bridge with XeFG as the output: its own Reflex (NvAPI_Vulkan_*, VK_NV_low_latency2)
    // feeds XeFG's XeLL on the bridge's D3D12 device, and the driver gets the sleep mode with low latency off. Returns
    // the device while that holds, else null (the calls go to the driver as before). Any thread, lock-free, no side
    // effects.
    static ID3D12Device* bridgedXellDevice();
    // The game's own Vulkan Reflex calls go to XeLL now (`forwarding`) or no longer do: said by the game's calls
    // (vkForwardDevice, VK_NV_low_latency2), logged when it changes
    static void noteBridgedForwarding(bool forwarding);
    static bool bridgedReflexForwarding() { return _bridgedForwarding.load(std::memory_order_relaxed); }
    // The game's own Reflex calls reach XeFG's XeLL: forwarded on the bridge, or a D3D game's with XeFG as the output
    // (the D3D hooks). The menu's status and the low latency's log say so.
    static bool gameReflexFeedsXell();
    // The pieces VK_NV_low_latency2 (hooks/Vulkan_Hooks.cpp) shares with the NvAPI_Vulkan_* calls. The mode gets the
    // frame cap in place of its interval when one is set. A marker goes to XeLL when it takes it, and is noted either
    // way.
    static NvAPI_Status xellSetSleepMode(ID3D12Device* xellDevice, const native::xefgreflex::SleepMode& game);
    static NvAPI_Status xellSleep(ID3D12Device* xellDevice);
    // The mode the game set (null: it reset it), so the cap hand-over (setFPSLimit) sends XeLL that one with the cap
    static void noteLowLatency2SleepMode(const native::xefgreflex::SleepMode* mode);
    static void xellMarker(ID3D12Device* xellDevice, uint64_t frameId, uint32_t nvapiMarker);

    // The device is gone, or our Reflex mode is off: the fps cap no longer goes through it (setFPSLimit, update)
    static void forgetSleepDevice(IUnknown* pDev);
    static void forgetSleepDeviceVulkan(HANDLE vkDevice);

    // A Reflex call made by the game: not one of ours, and not from the Streamline OptiScaler loaded for its own DLSS
    // frame generation (`returnAddress`: the hooked function's caller)
    static bool isGameCall(void* returnAddress);

    // The game itself has called Reflex (SetSleepMode, Sleep, a marker or an async marker), ever; and SetSleepMode
    // in particular (a game that only sends markers has Reflex off).
    static bool gameCalledReflex() { return _gameCalledReflex.load(std::memory_order_relaxed); }
    static bool gameCalledSetSleepMode() { return _gameCalledSetSleepMode.load(std::memory_order_relaxed); }

    // For updating information about Reflex hooks
    static void update(bool optiFg_FgState, bool isVulkan);

    // 0 - disables the fps cap
    // Only successful submissions commit the cap; false leaves the next update pending.
    static bool setFPSLimit(float fps);
};
