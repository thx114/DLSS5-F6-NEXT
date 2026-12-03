#include "pch.h"
#include <upscalers/BackendSelection.h>

#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif

#include "menu_common.h"
#include "F6Motion.h"
#include "MenuHotpathContext.h"
#include "ReflexMonitorSample.h"
#include "MenuPages.h"
#include "DlssPresetMenuPolicy.h"
#include "NextgenUi.h"
#include "NextgenWidgets.h"
#include "NextgenF5Panels.h"
#include "GuideDiagnosticsMenu.h"
#include "NrCaptureCountdown.h"
#include <runtime/GuideCalibrationRuntime.h>
#include "UiLocalization.h"
#include "HoYoShadeLocalization.h"
#include "MiRocketCards.h"
#include "MiModPicker.h"
#include "NativeFilePicker.h"
#include <mods/gimi/GimiRuntime.h>
#include <mods/gimi/GimiSelectionPlan.h>
#include <mods/MiHostAvailability.h>
#include <mods/gimi/MiRocketCatalog.h>
#include <mods/MiWorkLane.h>
#include <mods/textures/MiTextureCatalog.h>
#include <mods/zzmi/ZzmiDx12.h>
#include <mods/zzmi/ZzmiCapture.h>
#include <mods/zzmi/ZzmiCpuTiming.h>
#include <mods/gimi/GimiUserState.h>
#include <mods/gimi/MiGame.h>
#include <runtime/GameIdentity.h>
#include <runtime/F6InputPolicy.h>
#include <framegen/dlssg/DlssgTelemetry.h>
#include <framegen/dlssg/DLSSG_Dx12.h>
#include <framegen/dlssg/DlssgSourceSimulation.h>
#include <framegen/FgSourceCpuLatency.h>
#include <framegen/FgRuntimeStatus.h>
#include <framegen/FgProviderIdentity.h>
#include <framegen/GuideOrientation.h>
#include <dlssnr/DlssNr_ExposureScan.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <utility>

#include <dlssnr/DlssNr.h>
#include <native/VirtualUpscalerDriver.h>
#include <inputs/taa/TaaInputDx11.h>
#include <native/NativeLowLatency.h>
#include <native/VkPresentBridge.h>

#include "input/input_system.h"
#include "MenuInputPolicy.h"
#include <wrapped/wrapped_swapchain.h>

#include "font/Hack_Compressed.h"
#include "font/Inter_Compressed.h"

#include <proxies/XeSS_Proxy.h>
#include <proxies/XeFG_Proxy.h>
#include <proxies/FfxApi_Proxy.h>
#include <proxies/Streamline_Proxy.h>

#include <framegen/nvngx/Nvngx_FG.h>

#include <nvapi/fakenvapi.h>
#include <hooks/FG_Hooks.h>
#include <hooks/Reflex_Hooks.h>
#include <hooks/Streamline_Hooks.h>

#include <version_check.h>

#include <upscaler_time/UpscalerTime_Vk.h>
#include <runtime/PipelineTiming.h>
#include <runtime/ZzzSourceCpuTimeline.h>
#include "OverlayStageHistory.h"
#include "OverlayTimingLayout.h"
#include <runtime/GameIdentity.h>
#include <integration/HoYoShadeFilterTiming.h>

#include <imgui/imgui_internal.h>
#include <imgui/ImGuiNotify.hpp>
#include <imgui/imgui_impl_win32.h>
#include <imgui/imgui_impl_uwp.h>

#include <mutex>
#include <cstdarg>

#include <array>
#include <chrono>
#include <memory>
#include <type_traits>
#include <misc/IdentifyGpu.h>
#include <hooks/Xell_Hooks.h>
#include <low_latency/input/input_common.h>

enum class UiTargetMode
{
    SDR,
    LinearHDR,
    ScRGB,
    PQ,
    HLG
};

#define MARK_ALL_BACKENDS_CHANGED()                                                                                    \
    for (auto& singleChangeBackend : State::Instance().changeBackend)                                                  \
        singleChangeBackend.second = true;

static float fontSize = 14.0f; // just changing this doesn't make other elements scale ideally
static bool _hdrTonemapApplied = false;
static bool nextgenThemePending = false;
static bool nextgenStyleActive = false;
static bool nextgenRebuildPending = false;
static float nextgenPendingScale = 0.0f;
static ImVec4 SdrColors[ImGuiCol_COUNT];

// Modern style: colours that are drawn outside style.Colors (already tone-mapped for HDR output).
struct ModernPalette
{
    ImVec4 card;
    ImVec4 cardHeader;
    ImVec4 cardHeaderHover;
    ImVec4 cardHeaderActive;
    ImVec4 navBar;
    ImVec4 navSelected;
    ImVec4 navHover;
    ImVec4 navActive;
};

static bool gModernActive = false;
static ModernPalette gModernPalette {};
static ImFont* gHackFont = nullptr;
static ImFont* gInterFont = nullptr;
static ImFont* gClassicFont = nullptr;

bool MenuStyle::IsModern() { return gModernActive; }
bool MenuStyle::IsNextgen() { return nextgenStyleActive; }
ImFont* MenuStyle::MonoFont() { return gHackFont; }
const ImVec4& MenuStyle::CardColor() { return gModernPalette.card; }
const ImVec4& MenuStyle::CardHeaderColor() { return gModernPalette.cardHeader; }
const ImVec4& MenuStyle::CardHeaderHoverColor() { return gModernPalette.cardHeaderHover; }
const ImVec4& MenuStyle::CardHeaderActiveColor() { return gModernPalette.cardHeaderActive; }

static bool inputMenu = false;
static bool inputFG = false;
static bool inputFps = false;
static bool inputFpsCycle = false;
static uint64_t lastInputTick = 0;
static uint64_t lastShortcutFireTick = 0;
constexpr uint64_t debounceThreshold = 1000;

static bool ffxInitTried = false;
static bool xefgInitTried = false;
static std::string windowTitle;
static std::string selectedUpscalerName = "";
static Upscaler currentBackend = Upscaler::Reset;
static std::string currentBackendName = "";
static int refreshRate = 0;
static ImVec2 lastPosition(-1000.0f, -1000.0f);

// The game can report an interpolation count through its own NGX parameters.
// An absent report is unknown; the F6-owned provider has no per-source count here.
static int DlssgInterpolationCount(const State& state)
{
    // GetState returns a query-interval total, not a per-source multiplier.
    // Neither it nor requested options can supply a measured generated count.
    if (state.activeFgOutput==FGOutput::DLSSG)
        return 0;
    if (const int reported = state.dlssgDetectedInterpolationCount; reported > 0)
        return reported;

    return 0;
}

static const char* FgRuntimeText(framegen::RuntimeStatus status)
{
    switch (status)
    {
    case framegen::RuntimeStatus::External: return "外部控制；生成状态未知";
    case framegen::RuntimeStatus::Off: return "关闭";
    case framegen::RuntimeStatus::NoRoute: return "未选择可用路线";
    case framegen::RuntimeStatus::Initializing: return "正在初始化";
    case framegen::RuntimeStatus::Paused: return "已暂停；等待重建";
    case framegen::RuntimeStatus::Waiting: return "已启用；等待输入";
    case framegen::RuntimeStatus::InputGap: return "输入暂缺；显示原始帧";
    case framegen::RuntimeStatus::OutputObserved: return "已启用；已观测 SDK 输出";
    case framegen::RuntimeStatus::SdkDisabled: return "SDK 未启用帧生成";
    case framegen::RuntimeStatus::SdkError: return "输出异常；等待新状态";
    case framegen::RuntimeStatus::Stale: return "状态已过期；等待新采样";
    default: return "已启用；生成状态未确认";
    }
}

static ImVec2 splashPosition(-1000.0f, -1000.0f);
static ImVec2 splashSize(0.0f, 0.0f);
static double splashStart = 0.0;
static double splashLimit = 0.0;

static float lastMenuScale = 0.0f;
static CustomOptional<uint32_t> srPresetDraft { 0 };
static CustomOptional<uint32_t> rrPresetDraft { 0 };
static int lastKey = 0;
static bool inputDlssNr = false;
static bool inputCurrentOutputCapture = false;
static auto currentCaptureKind = DlssNr::CurrentCaptureKind::Output;
static bool capturingKey = false;

// Keep an explicit open request across renderer/window recreation. Final shutdown and
// an invalid HWND revoke it; transient menu rendering failures leave it recoverable.
static bool menuOpenRequested = false;
static bool menuIntentEligibleForRebuild = false;
static NrCaptureCountdown::OneShot nrCaptureCountdown;



template <typename T, size_t N> struct RingBuffer
{
    std::array<T, N> data {};
    size_t head { 0 };
    size_t count { N };
    double sum { 0.0 };

    RingBuffer() { data.fill(static_cast<T>(0)); }

    void Push(T v)
    {
        if (count == N)
        {
            sum -= data[head];
        }
        else
        {
            ++count;
        }
        data[head] = v;
        sum += v;
        head = (head + 1) % N;
    }

    size_t Size() const { return N; }

    T At(size_t i) const
    {
        size_t start = head;
        return data[(start + i) % N];
    }

    float Average() const { return static_cast<float>(sum / static_cast<double>(N)); }
};

const int plotWidth = 360;
static RingBuffer<float, plotWidth> gFrameTimes;
static RingBuffer<float, plotWidth> gUpscalerTimes;
static menu::OverlayStageHistory<plotWidth> bridgeSrHistory;

struct FsExistsCache
{
    std::wstring lastPath;
    bool cached { false };
    std::chrono::steady_clock::time_point nextRefresh { std::chrono::steady_clock::time_point::min() };
    std::chrono::milliseconds interval { 2000 };

    bool Get(const std::filesystem::path& path)
    {
        auto now = std::chrono::steady_clock::now();
        if (path != lastPath || now >= nextRefresh)
        {
            lastPath = path;
            cached = std::filesystem::exists(path);
            nextRefresh = now + interval;
        }
        return cached;
    }
};

static FsExistsCache nukemsExists;
static FsExistsCache enablerExists;

struct FlagDefinition
{
    std::string name;
    uint32_t mask;
    std::string description;
};

inline std::string StrFmt(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    const auto translatedFormat = MenuText::Translate(fmt);
    int len = std::vsnprintf(nullptr, 0, translatedFormat.c_str(), args);
    va_end(args);
    std::string out(len, '\0');
    va_start(args, fmt);
    std::vsnprintf(out.data(), len + 1, translatedFormat.c_str(), args);
    va_end(args);
    return MenuText::Translate(out);
}

// The authenticated Genshin FG child is an output window. Keep its input
// on the same native owner as native Presents, including backend re-init.
// Switching away from a foreign subclass chain can otherwise lose the saved
// original and reinstall OptiInput above a chain that still calls OptiInput.
static HWND ResolveMenuInputOwner(HWND hwnd) noexcept { return hwnd; }

// FG alone requires an explicit opt-in and a new press/release after every interruption.
// Keep its arm separate: another shortcut can share this VK (including the menu key).
struct FgShortcutState
{
    int key = 0;
    HWND owner = nullptr;
    bool accepting = false;
    bool waitForRelease = true;
    bool armed = false;
};
static FgShortcutState fgShortcut;

static void ResetFgShortcut()
{
    fgShortcut.accepting = false;
    fgShortcut.waitForRelease = true;
    fgShortcut.armed = false;
    inputFG = false;
}

static bool CanAcceptFgShortcut(Config* config)
{
    const int key = config->FGShortcutKey.value_or_default();
    if (!config->FGShortcutEnabled.value_or_default() || key <= 0 || key >= 256 ||
        capturingKey || GetTickCount64() - lastInputTick <= debounceThreshold ||
        !OptiInput::IsFocused() || ImGui::GetCurrentContext() == nullptr)
        return false;

    const auto& io = ImGui::GetIO();
    return !io.AppFocusLost && !io.WantTextInput && !io.WantCaptureKeyboard && !ImGui::IsAnyItemActive();
}

static void LogFgShortcutPolicy(Config* config, const char* source)
{
    LOG_INFO("FG shortcut policy: source={} Menu.FGShortcutEnabled={} Menu.FGShortcutKey={} "
             "disabled_clears_pending=true fresh_press_release_required=true input_source=UNKNOWN",
             source, config->FGShortcutEnabled.value_or_default(), config->FGShortcutKey.value_or_default());
}

void MenuCommon::UpdateManualInput(HWND targetHwnd)
{
    const auto inputOwner = ResolveMenuInputOwner(targetHwnd);
    OptiInput::BeginFrame(inputOwner);
    if (gimi::runtime::Enabled())
        gimi::runtime::InputFrame(OptiInput::CaptureKeyboardFrame(), !_isVisible && !capturingKey);

    const auto config = Config::Instance();

    const auto currentTick = GetTickCount64();

    // A shortcut fires on key release. Under some input stacks (notably Assetto Corsa + CSP) the
    // same physical tap is observed by more than one acquisition path (WndProc hook, message-queue
    // hook, GetAsyncKeyState poll) on different frames, which produces a second spurious release
    // edge and makes the menu "close then immediately re-open". Require a fresh press edge between
    // fires, plus a short cooldown, so one tap can only toggle once.
    static bool shortcutArmed[256] = {};
    constexpr uint64_t shortcutCooldown = 250;

    auto CheckShortcut = [&](int vk, bool& inputFlag, const char* logMessage, bool captureChord = false)
    {
        if (inputFlag)
            return;

        if (vk <= 0 || vk >= 256)
            return;

        if (OptiInput::IsKeyPressed(vk))
        {
            shortcutArmed[vk] = true;
            if (captureChord)
                currentCaptureKind = !OptiInput::IsKeyDown(VK_SHIFT) ? DlssNr::CurrentCaptureKind::Output :
                    OptiInput::IsKeyDown(VK_CONTROL) ? DlssNr::CurrentCaptureKind::RegionBurst : DlssNr::CurrentCaptureKind::Stages;
        }

        if (!shortcutArmed[vk])
            return;

        if (currentTick - lastShortcutFireTick < shortcutCooldown)
            return;

        if (OptiInput::IsKeyReleased(vk))
        {
            shortcutArmed[vk] = false;
            lastShortcutFireTick = currentTick;
            lastKey = vk;
            // receivingWmInputs = false;
            inputFlag = true;
            LOG_DEBUG("{}", logMessage);
        }
    };

    const bool canAcceptInputs = lastInputTick + debounceThreshold < currentTick;

    if (!capturingKey && canAcceptInputs)
    {
        if (!_isVisible && inputOwner && GetForegroundWindow() == inputOwner &&
            OptiInput::IsKeyDown(VK_CONTROL) && OptiInput::IsKeyPressed(VK_OEM_3))
            GuideDiagnosticsMenu::ExportPreviewPair(*config);
        CheckShortcut(config->ShortcutKey.value_or_default(), inputMenu, "Menu key pressed, will be switching menu");
        CheckShortcut(config->FpsShortcutKey.value_or_default(), inputFps, "Menu key pressed, will be switching FPS");
        CheckShortcut(config->FpsCycleShortcutKey.value_or_default(), inputFpsCycle,
                      "Menu key pressed, will be switching FPS mode");
        CheckShortcut(config->DlssNrToggleKey.value_or_default(), inputDlssNr,
                      "Neural Rendering key pressed, will be toggling the pass");
        CheckShortcut(config->CurrentOutputCaptureKey.value_or_default(), inputCurrentOutputCapture,
                      "Current output capture key released", true);
    }
    else if (capturingKey)
    {
        lastInputTick = currentTick;
    }

    // The common shortcut path intentionally keeps the existing menu-open behavior.
    // FG is sampled separately even while disabled so old pending/armed state is revoked.
    const int fgKey = config->FGShortcutKey.value_or_default();
    if (fgShortcut.key != fgKey || fgShortcut.owner != inputOwner)
    {
        ResetFgShortcut();
        fgShortcut.key = fgKey;
        fgShortcut.owner = inputOwner;
    }

    if (!CanAcceptFgShortcut(config))
    {
        ResetFgShortcut();
    }
    else
    {
        if (!fgShortcut.accepting)
        {
            fgShortcut.accepting = true;
            fgShortcut.waitForRelease = true;
            fgShortcut.armed = false;
            inputFG = false;
        }

        if (fgShortcut.waitForRelease)
        {
            // Discard initial held/synthetic edges after enable, focus, capture or key changes.
            // Observe a quiet up sample before a subsequent press can arm this shortcut.
            if (!OptiInput::IsKeyDown(fgKey) && !OptiInput::IsKeyPressed(fgKey) &&
                !OptiInput::IsKeyReleased(fgKey))
                fgShortcut.waitForRelease = false;
        }
        else if (!inputFG)
        {
            if (OptiInput::IsKeyPressed(fgKey))
                fgShortcut.armed = true;

            if (OptiInput::IsKeyReleased(fgKey))
            {
                const bool fire = fgShortcut.armed && currentTick - lastShortcutFireTick >= shortcutCooldown;
                fgShortcut.armed = false;
                fgShortcut.waitForRelease = true;
                if (fire)
                {
                    inputFG = true;
                    lastShortcutFireTick = currentTick;
                    lastKey = fgKey;
                    LOG_DEBUG("Opted-in FG shortcut released: vk={} input_source=UNKNOWN", fgKey);
                }
            }
        }
    }

    lastKey = OptiInput::GetLastPressedKey();
}

void MenuCommon::ShowTooltip(const char* tip)
{
    MenuText::ItemHelp(tip);
}

void MenuCommon::ShowHelpMarker(const char* tip)
{
    ShowTooltip(tip);
}

void MenuCommon::ShowResetButton(CustomOptional<bool, NoDefault>* initFlag, std::string buttonName)
{
    ImGui::SameLine();

    ImGui::BeginDisabled(!initFlag->has_value());

    if (MenuText::Button(buttonName.c_str()))
    {
        initFlag->reset();
        ReInitUpscaler();
    }

    ImGui::EndDisabled();
}

inline void MenuCommon::ReInitUpscaler()
{
    if (!State::Instance().currentFeature)
        return;

    if (State::Instance().currentFeature->GetUpscalerType() == Upscaler::DLSSD)
        State::Instance().newBackend = Upscaler::DLSSD;
    else
        State::Instance().newBackend = currentBackend;

    MARK_ALL_BACKENDS_CHANGED();
}

void MenuCommon::SeparatorWithHelpMarker(const char* label, const char* tip)
{
    MenuText::SeparatorText(label);
    ShowHelpMarker(tip);
}

class Keybind
{
    std::string name;
    int id;
    bool waitingForKey = false;

  public:
    Keybind(std::string name, int id) : name(name), id(id) {}

    static std::string KeyNameFromVirtualKeyCode(USHORT virtualKey)
    {
        if (virtualKey == (USHORT) UnboundKey)
            return "未绑定";

        UINT scanCode = MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC);

        // Keys like Home would display as Num 0 without this fix
        switch (virtualKey)
        {
        case VK_INSERT:
        case VK_DELETE:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_UP:
        case VK_DOWN:
        case VK_NUMLOCK:
        case VK_DIVIDE:
        case VK_RCONTROL:
        case VK_RMENU:
            scanCode |= 0xE000;
            break;
        }

        LONG lParam = (scanCode & 0xFF) << 16;
        if (scanCode & 0xE000)
            lParam |= 1 << 24;

        wchar_t buf[64] = {};
        if (GetKeyNameTextW(lParam, buf, static_cast<int>(std::size(buf))) != 0)
            return wstring_to_string(buf);

        return "未知";
    }

    void CancelCapture()
    {
        if (!waitingForKey)
            return;
        waitingForKey = false;
        capturingKey = false;
        lastInputTick = GetTickCount64();
        lastKey = 0;
        ResetFgShortcut();
    }

    void Render(CustomOptional<int>& configKey)
    {
        ImGui::PushID(id);
        if (MenuText::Button(name.c_str()))
        {
            waitingForKey = true;
            capturingKey = true;
            lastKey = 0;
            ResetFgShortcut();
        }
        ImGui::PopID();

        if (waitingForKey)
        {
            ImGui::SameLine();
            MenuText::Text("请按任意键…");

            if (lastKey == 0 || lastKey == VK_LBUTTON || lastKey == VK_RBUTTON || lastKey == VK_MBUTTON)
                return;

            if (lastKey == VK_ESCAPE)
            {
                waitingForKey = false;
                capturingKey = false;
                return;
            }

            if (lastKey == VK_BACK)
                lastKey = UnboundKey;

            configKey = lastKey;
            waitingForKey = false;
            capturingKey = false;
            return;
        }

        ImGui::SameLine();
        MenuText::Text(KeyNameFromVirtualKeyCode(configKey.value_or_default()).c_str());

        ImGui::SameLine();
        ImGui::PushID(id);
        if (MenuText::Button("R"))
        {
            configKey.reset();
        }
        ImGui::PopID();
    }
};

std::string MenuStyle::ShortcutName(int virtualKey)
{
    return Keybind::KeyNameFromVirtualKeyCode(static_cast<USHORT>(virtualKey));
}

Upscaler MenuCommon::GetBackendCode(const API api)
{
    if (auto feature = State::Instance().currentFeature)
        return feature->GetUpscalerType();

    Upscaler upscaler;

    if (api == DX11)
        upscaler = Config::Instance()->Dx11Upscaler.value_or_default();
    else if (api == DX12)
        upscaler = Config::Instance()->Dx12Upscaler.value_or_default();
    else
        upscaler = Config::Instance()->VulkanUpscaler.value_or_default();

    return upscaler;
}

void MenuCommon::GetCurrentBackendInfo(const API api, Upscaler& upscaler, std::string* name)
{
    upscaler = GetBackendCode(api);
    *name = UpscalerDisplayName(upscaler, api);
}

// Init/render already belong to the menu owner. Lifetime distinguishes context
// address reuse; TLS caches store only scalar identities, never an ImGui context.
static std::uint64_t g_menuGpuLifetime = 0;
static thread_local const GpuInformation* g_framePrimaryGpu = nullptr;

struct MenuGpuSnapshotKey
{
    std::uint64_t MenuLifetime;
    std::uint64_t BackendGeneration;
    std::uint64_t OutputGeneration;
    MenuHotpaths::Backend Path;
    std::uintptr_t DeviceIdentity;
    std::uintptr_t RendererIdentity;
    std::uintptr_t FeatureIdentity;
    std::uintptr_t Dx11Identity;
    std::uintptr_t Dx12Identity;
    std::uintptr_t VkIdentity;
    API GameApi;
    Upscaler ActiveBackend;
    Upscaler RequestedBackend;
    Upscaler Dx11Backend;
    Upscaler Dx12Backend;
    Upscaler VulkanBackend;
    bool PreferDedicated;
    bool PreferFirstDedicated;
    bool DoNotLoadAmdxc64;
    bool operator==(const MenuGpuSnapshotKey&) const = default;
};

static const GpuInformation& MenuPrimaryGpu()
{
    // Even a combo changing the requested backend halfway through this frame
    // must not replace a snapshot still borrowed by other section helpers.
    if (g_framePrimaryGpu != nullptr)
        return *g_framePrimaryGpu;

    const auto& state = State::Instance();
    const auto config = Config::Instance();
    const auto* frame = MenuHotpaths::Current;
    const MenuGpuSnapshotKey key {
        g_menuGpuLifetime, frame ? frame->BackendGeneration : 0, frame ? frame->OutputGeneration : 0,
        frame ? frame->Path : MenuHotpaths::Backend::Other, frame ? frame->DeviceIdentity : 0,
        reinterpret_cast<std::uintptr_t>(ImGui::GetIO().BackendRendererUserData),
        reinterpret_cast<std::uintptr_t>(state.currentFeature),
        reinterpret_cast<std::uintptr_t>(state.currentD3D11Device),
        reinterpret_cast<std::uintptr_t>(state.currentD3D12Device),
        reinterpret_cast<std::uintptr_t>(state.currentVkDevice), state.api,
        state.currentFeature ? state.currentFeature->GetUpscalerType() : Upscaler::Reset, state.newBackend,
        config->Dx11Upscaler.value_or_default(), config->Dx12Upscaler.value_or_default(),
        config->VulkanUpscaler.value_or_default(), config->PreferDedicatedGpu.value_or_default(),
        config->PreferFirstDedicatedGpu.value_or_default(), config->Fsr4DoNotLoadAmdxc64.value_or_default()
    };
    struct Cache
    {
        std::optional<MenuGpuSnapshotKey> Key;
        std::optional<GpuInformation> Snapshot;
        ULONGLONG NextRetry = 0;
    };
    static thread_local Cache cache;
    static const GpuInformation unavailable {}; // Unknown, never invented capabilities.
    if (!cache.Key || !(*cache.Key == key))
    {
        cache.Key = key;
        cache.Snapshot.reset();
        cache.NextRetry = 0;
    }
    const ULONGLONG now = GetTickCount64();
    if (now >= cache.NextRetry)
    {
        // Refresh ready capabilities too: identity keys do not track their publication.
        // The frame-borrow guard above defers all replacement until no frame uses it.
        // Between attempts there is no IdentifyGpu lock or GPU-information copy.
        cache.NextRetry = now + 1000;
        try
        {
            auto gpu = IdentifyGpu::getCachedPrimaryGpu();
            if (gpu.vendorId == VendorId::Invalid)
            {
                // Preserve DXVK recursion protection and the caller's original value.
                struct SkipVulkanHooks
                {
                    bool Previous = State::Instance().vulkanSkipHooks;
                    SkipVulkanHooks() { State::Instance().vulkanSkipHooks = true; }
                    ~SkipVulkanHooks() { State::Instance().vulkanSkipHooks = Previous; }
                } skip;
                gpu = IdentifyGpu::getPrimaryGpu();
            }
            if (gpu.vendorId != VendorId::Invalid)
                cache.Snapshot.emplace(std::move(gpu));
            else
                cache.Snapshot.reset(); // Failed refresh is unknown, not stale capabilities.
        }
        catch (...)
        {
            cache.Snapshot.reset(); // Discovery/copy failure must also remain recoverable.
        }
        // Bound both ready refreshes and failed retries after slow calls complete.
        cache.NextRetry = GetTickCount64() + 1000;
    }
    return cache.Snapshot ? *cache.Snapshot : unavailable;
}

class MenuGpuFrameScope final
{
    const GpuInformation* Previous;

  public:
    explicit MenuGpuFrameScope(const GpuInformation* gpu) noexcept : Previous(g_framePrimaryGpu)
    { g_framePrimaryGpu = gpu; }
    ~MenuGpuFrameScope() { g_framePrimaryGpu = Previous; }
    MenuGpuFrameScope(const MenuGpuFrameScope&) = delete;
    MenuGpuFrameScope& operator=(const MenuGpuFrameScope&) = delete;
};

void MenuCommon::RenderUpscalerCombo(const API api, Upscaler currentUpscaler, const std::vector<Upscaler>& options)
{
    const auto& primaryGpu = MenuPrimaryGpu();

    // Determine display name
    Upscaler targetBackend = State::Instance().newBackend;
    if (targetBackend == Upscaler::Reset)
        targetBackend = currentUpscaler;

    std::string selectedName = UpscalerDisplayName(targetBackend, api);

    // Apply the same GPU/API filter the combo used, then fold a short list into the house
    // single-select group. Longer filtered lists (five or more) keep the combo unchanged.
    std::vector<Upscaler> available;
    available.reserve(options.size());
    for (auto opt : options)
    {
        // Check if GPU is capable of a given backend
        if (opt == Upscaler::DLSS && !primaryGpu.dlssCapable)
            continue;

        // DLSS on D3D12 for a Vulkan game needs the GPU and the DLSS library just the same
        if (opt == Upscaler::DLSS_on12 && api == API::Vulkan &&
            (!primaryGpu.dlssCapable || !State::Instance().NVNGX_DLSS_Path.has_value()))
            continue;

        // Not all Intel GPUs support native DX11 XeSS but don't think we have a good way to check exactly
        if (opt == Upscaler::XeSS && api == API::DX11 && primaryGpu.vendorId != VendorId::Intel)
            continue;

        available.push_back(opt);
    }

    if (!available.empty() && available.size() < 5)
    {
        std::vector<std::string> labels;
        std::vector<const char*> labelPointers;
        labels.reserve(available.size());
        labelPointers.reserve(available.size());
        // -1 keeps the group unselected when the active backend is filtered out; picking a
        // button then sets the new backend explicitly.
        int selected = -1;
        for (size_t i = 0; i < available.size(); ++i)
        {
            labels.push_back(UpscalerDisplayName(available[i], api));
            if (targetBackend == available[i])
                selected = (int) i;
        }
        for (const auto& label : labels)
            labelPointers.push_back(label.c_str());

        int choice = selected;
        if (MenuText::Segmented("##UpscalerCombo", &choice, labelPointers.data(), (int) available.size()) &&
            choice >= 0 && choice < (int) available.size())
            State::Instance().newBackend = available[(size_t) choice];
        return;
    }

    if (MenuText::BeginCombo("##UpscalerCombo", selectedName.c_str()))
    {
        for (auto opt : available)
        {
            bool isSelected = (currentUpscaler == opt);
            if (MenuText::Selectable(UpscalerDisplayName(opt, api).c_str(), isSelected))
            {
                State::Instance().newBackend = opt;
            }
        }
        ImGui::EndCombo();
    }
}

void MenuCommon::AddDx11Backends(Upscaler upscaler)
{
    RenderUpscalerCombo(API::DX11, upscaler,
                        { Upscaler::XeSS, Upscaler::FSR22, Upscaler::FSR31, Upscaler::XeSS_on12, Upscaler::FSR21_on12,
                          Upscaler::FSR22_on12, Upscaler::FFX_on12, Upscaler::DLSS, Upscaler::DLSS_on12 });
}

void MenuCommon::AddDx12Backends(Upscaler upscaler)
{
    RenderUpscalerCombo(API::DX12, upscaler,
                        { Upscaler::XeSS, Upscaler::FSR21, Upscaler::FSR22, Upscaler::FFX, Upscaler::DLSS });
}

void MenuCommon::AddVulkanBackends(Upscaler upscaler)
{
    // "FG only (game's upscaler)" feeds frame generation from a Vulkan-on-D3D12 backend only: the others would leave it
    // without inputs (upscalers/FeatureProvider_Vk.h)
    if (Config::Instance()->DlssNrNativeFrameGenerationOnly.value_or_default())
    {
        RenderUpscalerCombo(API::Vulkan, upscaler, { Upscaler::DLSS_on12, Upscaler::FFX_on12, Upscaler::FSR21_on12 });
        ShowHelpMarker("已启用 Optical F5Low 仅插帧模式，只列出可提供插帧输入的 D3D12 超分副本。退出此模式后可选其他后端。");
        return;
    }

    RenderUpscalerCombo(API::Vulkan, upscaler,
                        { Upscaler::XeSS, Upscaler::FSR21, Upscaler::FSR22, Upscaler::FFX, Upscaler::FSR21_on12,
                          Upscaler::FFX_on12, Upscaler::DLSS });
}

template <HasDefaultValue B> void MenuCommon::AddResourceBarrier(std::string name, CustomOptional<int32_t, B>* value)
{
    const char* states[] = { "自动",
                             "COMMON",
                             "VERTEX_AND_CONSTANT_BUFFER",
                             "INDEX_BUFFER",
                             "RENDER_TARGET",
                             "UNORDERED_ACCESS",
                             "DEPTH_WRITE",
                             "DEPTH_READ",
                             "NON_PIXEL_SHADER_RESOURCE",
                             "PIXEL_SHADER_RESOURCE",
                             "STREAM_OUT",
                             "INDIRECT_ARGUMENT",
                             "COPY_DEST",
                             "COPY_SOURCE",
                             "RESOLVE_DEST",
                             "RESOLVE_SOURCE",
                             "RAYTRACING_ACCELERATION_STRUCTURE",
                             "SHADING_RATE_SOURCE",
                             "GENERIC_READ",
                             "ALL_SHADER_RESOURCE",
                             "PRESENT",
                             "PREDICATION",
                             "VIDEO_DECODE_READ",
                             "VIDEO_DECODE_WRITE",
                             "VIDEO_PROCESS_READ",
                             "VIDEO_PROCESS_WRITE",
                             "VIDEO_ENCODE_READ",
                             "VIDEO_ENCODE_WRITE" };
    const int values[] = { -1,  0,   1,     2,      4,      8,      16,      32,       64,   128,
                           256, 512, 1024,  2048,   4096,   8192,   4194304, 16777216, 2755, 192,
                           0,   310, 65536, 131072, 262144, 524288, 2097152, 8388608 };

    int selected = value->value_or(-1);

    const char* selectedName = "";

    for (int n = 0; n < 28; n++)
    {
        if (values[n] == selected)
        {
            selectedName = states[n];
            break;
        }
    }

    if (MenuText::BeginCombo(name.c_str(), selectedName))
    {
        if (MenuText::Selectable(states[0], !value->has_value()))
            value->reset();

        for (int n = 1; n < 28; n++)
        {
            if (MenuText::Selectable(states[n], selected == values[n]))
                *value = values[n];
        }

        ImGui::EndCombo();
    }
}

static uint32_t GetPresetIndex(IFeature* feature, bool dlssd = false)
{
    auto ratio = (float) feature->TargetWidth() / (float) feature->RenderWidth();

    if (!dlssd)
    {
        if (State::Instance().dlssPresetsOverridenByOpti)
        {
            LOG_DEBUG("DLSS Presets overridden by Opti, using Opti preset indices with ratio: {}", ratio);

            if (ratio <= (Config::Instance()->QualityRatio_UltraPerformance.value_or_default() + 0.01f))
            {
                return Config::Instance()->RenderPresetForAll.value_or(
                    Config::Instance()->RenderPresetUltraPerformance.value_or_default());
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Performance.value_or_default() + 0.01f))
            {
                return Config::Instance()->RenderPresetForAll.value_or(
                    Config::Instance()->RenderPresetPerformance.value_or_default());
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Balanced.value_or_default() + 0.01f))
            {
                return Config::Instance()->RenderPresetForAll.value_or(
                    Config::Instance()->RenderPresetBalanced.value_or_default());
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Quality.value_or_default() + 0.01f))
            {
                return Config::Instance()->RenderPresetForAll.value_or(
                    Config::Instance()->RenderPresetQuality.value_or_default());
            }
            else if (ratio <= (Config::Instance()->QualityRatio_UltraQuality.value_or_default() + 0.01f))
            {
                return Config::Instance()->RenderPresetForAll.value_or(
                    Config::Instance()->RenderPresetUltraQuality.value_or_default());
            }
            else
            {
                return Config::Instance()->RenderPresetForAll.value_or(
                    Config::Instance()->RenderPresetDLAA.value_or_default());
            }
        }
        else if (State::Instance().dlssPresetsOverriddenExternally)
        {
            LOG_DEBUG("DLSS Presets overridden externally, using external preset index: {}",
                      State::Instance().dlssRenderPresetExternal);

            return State::Instance().dlssRenderPresetExternal;
        }
        else
        {
            if (ratio <= (Config::Instance()->QualityRatio_UltraPerformance.value_or_default() + 0.01f))
            {
                return State::Instance().dlssRenderPresetUltraPerformance;
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Performance.value_or_default() + 0.01f))
            {
                return State::Instance().dlssRenderPresetPerformance;
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Balanced.value_or_default() + 0.01f))
            {
                return State::Instance().dlssRenderPresetBalanced;
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Quality.value_or_default() + 0.01f))
            {
                return State::Instance().dlssRenderPresetQuality;
            }
            else if (ratio <= (Config::Instance()->QualityRatio_UltraQuality.value_or_default() + 0.01f))
            {
                return State::Instance().dlssRenderPresetUltraQuality;
            }
            else
            {
                return State::Instance().dlssRenderPresetDLAA;
            }
        }
    }
    else
    {
        if (State::Instance().dlssdPresetsOverridenByOpti)
        {
            if (ratio <= (Config::Instance()->QualityRatio_UltraPerformance.value_or_default() + 0.01f))
            {
                return Config::Instance()->DLSSDRenderPresetForAll.value_or(
                    Config::Instance()->DLSSDRenderPresetUltraPerformance.value_or_default());
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Performance.value_or_default() + 0.01f))
            {
                return Config::Instance()->DLSSDRenderPresetForAll.value_or(
                    Config::Instance()->DLSSDRenderPresetPerformance.value_or_default());
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Balanced.value_or_default() + 0.01f))
            {
                return Config::Instance()->DLSSDRenderPresetForAll.value_or(
                    Config::Instance()->DLSSDRenderPresetBalanced.value_or_default());
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Quality.value_or_default() + 0.01f))
            {
                return Config::Instance()->DLSSDRenderPresetForAll.value_or(
                    Config::Instance()->DLSSDRenderPresetQuality.value_or_default());
            }
            else if (ratio <= (Config::Instance()->QualityRatio_UltraQuality.value_or_default() + 0.01f))
            {
                return Config::Instance()->DLSSDRenderPresetForAll.value_or(
                    Config::Instance()->DLSSDRenderPresetUltraQuality.value_or_default());
            }
            else
            {
                return Config::Instance()->DLSSDRenderPresetForAll.value_or(
                    Config::Instance()->DLSSDRenderPresetDLAA.value_or_default());
            }
        }
        else if (State::Instance().dlssdPresetsOverriddenExternally)
        {
            return State::Instance().dlssdRenderPresetExternal;
        }
        else
        {
            if (ratio <= (Config::Instance()->QualityRatio_UltraPerformance.value_or_default() + 0.01f))
            {
                return State::Instance().dlssdRenderPresetUltraPerformance;
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Performance.value_or_default() + 0.01f))
            {
                return State::Instance().dlssdRenderPresetPerformance;
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Balanced.value_or_default() + 0.01f))
            {
                return State::Instance().dlssdRenderPresetBalanced;
            }
            else if (ratio <= (Config::Instance()->QualityRatio_Quality.value_or_default() + 0.01f))
            {
                return State::Instance().dlssdRenderPresetQuality;
            }
            else if (ratio <= (Config::Instance()->QualityRatio_UltraQuality.value_or_default() + 0.01f))
            {
                return State::Instance().dlssdRenderPresetUltraQuality;
            }
            else
            {
                return State::Instance().dlssdRenderPresetDLAA;
            }
        }
    }

    return 0;
}

// TODO: disable presets based on the detected DLSS version
template <HasDefaultValue B> void MenuCommon::AddDLSSRenderPreset(std::string name, CustomOptional<uint32_t, B>* value)
{
    // clang-format off
    static const std::vector<MenuOption<uint32_t>> presets = {
        { NVSDK_NGX_DLSS_Hint_Render_Preset_Default, "默认", 
            "跟随游戏设置" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_A, "预设 A",
            "适合性能、均衡和质量模式的旧变体，用于减少拖影。近期版本已移除。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_B, "预设 B",
            "适合极致性能模式，与预设 A 类似。近期版本已移除。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_C, "预设 C",
            "适合性能、均衡和质量模式，更偏重当前帧信息。近期版本已移除。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_D, "预设 D",
            "性能、均衡和质量模式的旧默认值，偏重画面稳定。近期版本已移除。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_E, "预设 E",
            "DLSS 3.7 以上的改进 D 预设。近期版本已移除。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_F, "预设 F",
            "极致性能与 DLAA 的旧默认预设，近期版本已移除。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_G, "预设 G",
            "未使用" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_H_Reserved, "预设 H",
            "未使用" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_I_Reserved, "预设 I",
            "未使用" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_J, "预设 J",
            "类似 K，可能拖影略少。第一代 Transformer。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_K, "预设 K",
            "DLAA、均衡和质量的默认预设，第一代 Transformer。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_L, "预设 L",
            "极致性能默认预设，第二代 Transformer。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_M, "预设 M",
            "性能默认预设，第二代 Transformer。" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_N, "预设 N",
            "未使用" },
        { NVSDK_NGX_DLSS_Hint_Render_Preset_O, "预设 O",
            "未使用" },
        { NV_PRESET_LATEST, "最新",
            "DLL 支持的最新预设。" }
    };
    // clang-format on

    PopulateCombo(name, *value, presets);
}

template <HasDefaultValue B> void MenuCommon::AddDLSSDRenderPreset(std::string name, CustomOptional<uint32_t, B>* value)
{
    // We don't have DLSSD definitions so using raw values
    static const std::vector<MenuOption<uint32_t>> presets = {
        { 0, "默认", "跟随游戏设置" },
        { 1, "预设 A", "预设 A，近期版本已移除。" },
        { 2, "预设 B", "预设 B，近期版本已移除。" },
        { 3, "预设 C", "预设 C，近期版本已移除。" },
        { 4, "预设 D", "默认 Transformer 模型。" },
        { 5, "预设 E", "最新 Transformer 模型，需要景深引导时须使用。" },
        { 6, "预设 F", "最新 Transformer 模型，需要景深引导时须使用。" },
        { NV_PRESET_LATEST, "最新", "DLL 支持的最新预设。" }
    };

    PopulateCombo(name, *value, presets);
}

template <typename TStorage, typename T>
void MenuCommon::PopulateCombo(const std::string& name, TStorage& currentValue,
                               const std::vector<MenuOption<T>>& options)
{
    if (options.empty())
        return;

    // Assumes that different types mean that TStorage is std::optional
    T currentVal;
    if constexpr (std::is_same_v<TStorage, T>)
        currentVal = currentValue;
    else
        currentVal = currentValue.value_or(options[0].value);

    // Find the label for the currently selected item
    std::string preview = "未知";
    for (const auto& opt : options)
    {
        if (opt.value == currentVal)
        {
            preview = opt.label;
            break;
        }
    }

    if (MenuText::BeginCombo(name.c_str(), preview.c_str()))
    {
        for (const auto& opt : options)
        {
            if (opt.hidden)
                continue;

            if (opt.disabled)
                ImGui::BeginDisabled();

            bool isSelected = (currentVal == opt.value);
            if (MenuText::Selectable(opt.label.c_str(), isSelected))
                currentValue = opt.value;

            // Show tooltip for the individual item if it exists
            if (!opt.tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                MenuText::SetTooltip("%s", opt.tooltip.c_str());

            if (opt.disabled)
                ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
}

// Fold a short MenuOption list (1..4 visible entries) into the house single-select group.
// Longer or unproven lists keep the caller's existing combo by returning false here, so the
// stored value contract, disabled states and per-option tooltips survive either presentation.
template <typename TStorage, typename T>
bool TryPopulateComboGroup(const std::string& name, TStorage& currentValue,
                           const std::vector<MenuOption<T>>& options)
{
    int visibleCount = 0;
    for (const auto& opt : options)
        if (!opt.hidden)
            ++visibleCount;

    if (options.empty() || visibleCount == 0 || visibleCount > 4)
        return false;

    T currentVal;
    if constexpr (std::is_same_v<TStorage, T>)
        currentVal = currentValue;
    else
        currentVal = currentValue.value_or(options[0].value);

    std::vector<const char*> names;
    std::vector<const char*> tips;
    std::vector<T> values;
    bool enabled[4] = { true, true, true, true };
    names.reserve((size_t) visibleCount);
    tips.reserve((size_t) visibleCount);
    values.reserve((size_t) visibleCount);

    // -1 keeps the group unselected when the stored value is not one of the visible
    // entries (for example a hidden None); picking a button then commits explicitly.
    int selected = -1;
    for (const auto& opt : options)
    {
        if (opt.hidden)
            continue;
        const int index = (int) values.size();
        if (opt.value == currentVal)
            selected = index;
        names.push_back(opt.label.c_str());
        enabled[index] = !opt.disabled;
        tips.push_back(opt.tooltip.empty() ? nullptr : opt.tooltip.c_str());
        values.push_back(opt.value);
    }

    if (MenuText::Segmented(name.c_str(), &selected, names.data(), visibleCount, enabled, nullptr,
                            tips.data()))
        currentValue = values[(size_t) selected];
    return true;
}

static UiTargetMode getUiTargetMode()
{
    const auto& state = State::Instance();

    const bool fallback = !Config::Instance()->OverlayMenu.value_or_default();

    if (fallback)
    {
        // We have no reliable swapchain/output color-space information here.
        // Only classify the upscaled working image.
        if (state.currentFeature && state.currentFeature->IsHdr())
            return UiTargetMode::LinearHDR;

        return UiTargetMode::SDR;
    }

    const auto& output = state.outputColorSpace;

    // If SetColorSpace1 has not provided a known/valid color space,
    // fall back conservatively.
    if (!output.valid)
        return UiTargetMode::SDR;

    switch (output.transfer)
    {
    case ColorTransfer::Linear:
        // scRGB: linear Rec.709 RGB.
        //
        // hdrOutputActive is intentionally NOT required here.
        // A scRGB swapchain is still linear even when the physical output
        // is currently SDR. hdrOutputActive only affects the desired
        // reference-white scaling in toneMapColor().
        if (output.model == ColorModel::RGB && output.primaries == ColorPrimaries::Rec709)
        {
            return UiTargetMode::ScRGB;
        }

        break;

    case ColorTransfer::PQ:
        // Direct PQ UI rendering currently assumes RGB PQ / Rec.2020.
        //
        // Do not treat YCbCr PQ as an RGB render target.
        if (output.model == ColorModel::RGB && output.primaries == ColorPrimaries::Rec2020)
        {
            return UiTargetMode::PQ;
        }

        break;

    case ColorTransfer::HLG:
        // Current HLG UI path assumes an RGB render target.
        //
        // DXGI HLG modes are commonly YCbCr, so reject unsupported
        // combinations rather than applying an RGB HLG transform blindly.
        if (output.model == ColorModel::RGB && output.primaries == ColorPrimaries::Rec2020)
        {
            return UiTargetMode::HLG;
        }

        break;

    case ColorTransfer::SRGB:
        return UiTargetMode::SDR;

    case ColorTransfer::Unknown:
    default:
        break;
    }

    // Unsupported model / primaries / transfer combination.
    return UiTargetMode::SDR;
}

static float srgbToLinear(float x)
{
    x = std::clamp(x, 0.0f, 1.0f);

    if (x <= 0.04045f)
        return x / 12.92f;

    return std::pow((x + 0.055f) / 1.055f, 2.4f);
}

static ImVec4 legacyHdrToneMap(const ImVec4& color)
{
    constexpr float exposure = 1.0f;
    constexpr float strength = 1.0f;

    const float peak = std::max(color.x, std::max(color.y, color.z));

    if (peak <= 0.0f)
        return color;

    const float exposedPeak = peak * exposure;
    const float mappedPeak = exposedPeak / (1.0f + exposedPeak);

    const float reinhardScale = mappedPeak / peak;
    const float scale = 1.0f + (reinhardScale - 1.0f) * strength;

    return ImVec4(color.x * scale, color.y * scale, color.z * scale, color.w);
}

static ImVec4 toneMapColor(const ImVec4& color)
{
    const auto mode = getUiTargetMode();

    switch (mode)
    {
    case UiTargetMode::SDR:
        return color;

    case UiTargetMode::LinearHDR:
        return ImVec4(srgbToLinear(color.x), srgbToLinear(color.y), srgbToLinear(color.z), color.w);

    case UiTargetMode::ScRGB:
    {
        constexpr float scRgbReferenceWhiteNits = 80.0f;
        constexpr float hdrUiWhiteNits = 203.0f;

        const float uiWhiteNits = State::Instance().hdrOutputActive ? hdrUiWhiteNits : scRgbReferenceWhiteNits;

        const float scale = uiWhiteNits / scRgbReferenceWhiteNits;

        return ImVec4(srgbToLinear(color.x) * scale, srgbToLinear(color.y) * scale, srgbToLinear(color.z) * scale,
                      color.w);
    }

    case UiTargetMode::PQ:
        // Direct ImGui rendering into a nonlinear PQ target.
        //
        // Proper PQ encoding of vertex colors produces incorrect results
        // with the standard ImGui alpha blend state because blending then
        // happens in PQ space.
        //
        // Keep the known-good legacy compression until PQ rendering is
        // moved to a linear intermediate/composite pass.
        return legacyHdrToneMap(color);

    case UiTargetMode::HLG:
        // Same fundamental nonlinear-blending problem as PQ.
        // Conservative compatibility behavior for now.
        return legacyHdrToneMap(color);

    default:
        return color;
    }
}

static void MenuHdrCheck(ImGuiIO io)
{
    if (!_hdrTonemapApplied)
    {
        ImGuiStyle& style = ImGui::GetStyle();
        const auto mode = getUiTargetMode();

        LOG_INFO("Output HDR: {}, UI Mode: {}", State::Instance().hdrOutputActive, magic_enum::enum_name(mode));

        CopyMemory(SdrColors, style.Colors, sizeof(style.Colors));

        // Apply tone mapping to the ImGui style
        for (int i = 0; i < ImGuiCol_COUNT; ++i)
        {
            ImVec4 color = style.Colors[i];
            style.Colors[i] = toneMapColor(color);
        }

        _hdrTonemapApplied = true;
    }
}

static float MenuResolutionScale(ImGuiIO io)
{
    if (Config::Instance()->MenuScale.has_value())
        return Config::Instance()->MenuScale.value();

    // Calculate menu scale according to display resolution
    float y = State::Instance().screenHeight;

    if (io.DisplaySize.y != 0)
        y = (float) io.DisplaySize.y;

    // 1000p is minimum for 1.0 menu ratio
    float result = (float) ((int) (y / 108.0f)) / 10.0f;

    result = std::round(result * 10.0f) / 10.0f;

    if (result < 0.5f)
        result = 0.5f;

    if (result > 2.0f)
        result = 2.0f;

    return result;
}

inline static std::string GetSourceString(UINT source)
{
    switch (source)
    {
    case 1:
        return "RTV";
    case 2:
        return "SRV";
    case 4:
        return "UAV";
    case 8:
        return "OM";
    case 16:
        return "Ups";
    case 32:
        return "SCR";
    case 64:
        return "SGR";
    default:
        return std::format("{}", source);
    }
}

inline static std::string GetDispatchString(UINT source)
{
    switch (source)
    {
    case 512:
        return "DI";
    case 1024:
        return "DII";
    case 256:
        return "Disp";
    default:
        return std::format("{}", source);
    }
}

void MenuCommon::ApplyThemeStyle()
{
    if (ImGui::GetCurrentContext() == nullptr)
        return;

    ImGuiStyle& style = ImGui::GetStyle();

    auto conf = Config::Instance();
    bool lightTheme = conf->LightTheme.value_or_default();

    const bool modern = conf->ModernTheme.value_or_default();
    gModernActive = modern;

    // Base (unscaled) values; RebuildStyle scales them with Menu Scale.
    if (modern)
    {
        style.WindowRounding = 8.0f;
        style.ChildRounding = 6.0f;
        style.FrameRounding = 5.0f;
        style.PopupRounding = 6.0f;
        style.ScrollbarRounding = 6.0f;
        style.GrabRounding = 4.0f;
        style.TabRounding = 5.0f;

        style.WindowPadding = ImVec2(12.0f, 10.0f);
        style.FramePadding = ImVec2(8.0f, 5.0f);
        style.ItemSpacing = ImVec2(8.0f, 6.0f);
        style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);

        style.ChildBorderSize = 0.0f;
        style.FrameBorderSize = 0.0f;
        style.TabBorderSize = 0.0f;
        style.ScrollbarSize = 8.0f;
    }
    else
    {
        style.WindowRounding = 2.0f;
        style.ChildRounding = 1.0f;
        style.FrameRounding = 2.0f;
        style.PopupRounding = 2.0f;
        style.ScrollbarRounding = 2.0f;
        style.GrabRounding = 2.0f;
        style.TabRounding = 2.0f;

        style.WindowPadding = ImVec2(8.0f, 8.0f);
        style.FramePadding = ImVec2(4.0f, 3.0f);
        style.ItemSpacing = ImVec2(8.0f, 4.0f);
        style.ItemInnerSpacing = ImVec2(4.0f, 4.0f);

        style.ChildBorderSize = 1.0f;
        style.FrameBorderSize = lightTheme ? 1.0f : 0.0f;
        style.TabBorderSize = lightTheme ? 1.0f : 0.0f;
        style.ScrollbarSize = 10.0f;
    }

    style.WindowBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.GrabMinSize = 10.0f;

    auto Clamp01 = [](float v) { return std::max(0.0f, std::min(v, 1.0f)); };

    auto Mix = [](const ImVec4& a, const ImVec4& b, float t, float alpha = 1.0f)
    { return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, alpha); };

    auto Luminance = [](const ImVec4& c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; };

    auto Saturate = [&](const ImVec4& color, float amount)
    {
        float lum = Luminance(color);

        return ImVec4(Clamp01(lum + (color.x - lum) * amount), Clamp01(lum + (color.y - lum) * amount),
                      Clamp01(lum + (color.z - lum) * amount), color.w);
    };

    ImVec4 accent = ImVec4(conf->MenuAccentColorR.value_or_default(), conf->MenuAccentColorG.value_or_default(),
                           conf->MenuAccentColorB.value_or_default(), 1.0f);

    ImVec4 bgAccent = ImVec4(conf->MenuBGColorR.value_or_default(), conf->MenuBGColorG.value_or_default(),
                             conf->MenuBGColorB.value_or_default(), 1.0f);

    float luminance = Luminance(accent);

    const ImVec4 bgDark = lightTheme ? ImVec4(0.80f, 0.82f, 0.86f, 1.00f) : ImVec4(0.09f, 0.09f, 0.10f, 1.00f);
    const ImVec4 bgMid = lightTheme ? ImVec4(0.89f, 0.91f, 0.95f, 1.00f) : ImVec4(0.11f, 0.11f, 0.12f, 1.00f);
    const ImVec4 bgLight = lightTheme ? ImVec4(0.96f, 0.97f, 0.99f, 1.00f) : ImVec4(0.14f, 0.14f, 0.15f, 1.00f);

    const ImVec4 textPrimary = lightTheme ? ImVec4(0.05f, 0.06f, 0.08f, 1.00f) : ImVec4(0.90f, 0.93f, 0.95f, 1.00f);
    const ImVec4 textDim = lightTheme ? ImVec4(0.22f, 0.25f, 0.31f, 1.00f) : ImVec4(0.54f, 0.58f, 0.62f, 1.00f);

    const ImVec4 borderCol = lightTheme ? ImVec4(0.35f, 0.40f, 0.50f, 1.00f) : ImVec4(0.24f, 0.24f, 0.26f, 1.00f);
    const ImVec4 dimBg = lightTheme ? ImVec4(0.30f, 0.33f, 0.38f, 0.20f) : ImVec4(0.09f, 0.10f, 0.13f, 0.20f);
    const ImVec4 modalDimBg = lightTheme ? ImVec4(0.22f, 0.24f, 0.28f, 0.55f) : ImVec4(0.04f, 0.04f, 0.07f, 0.55f);

    // MenuBGColor: only background/surface tint.
    auto BgTint = [&](const ImVec4& base, float strength = 1.0f, float alpha = 1.0f)
    {
        float t = lightTheme ? (0.180f * strength) : (0.120f * strength);
        return Mix(base, bgAccent, t, alpha);
    };

    // MenuAccentColor: all visible interactive accent colors.
    auto AccentSoft = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgLight, accent, 0.14f, alpha) : Mix(bgDark, accent, 0.32f, alpha); };

    auto AccentMed = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgLight, accent, 0.42f, alpha) : Mix(bgDark, accent, 0.55f, alpha); };

    auto AccentStrong = [&](float alpha = 1.0f) { return ImVec4(accent.x, accent.y, accent.z, alpha); };

    const ImVec4 bgTitle = AccentSoft();

    auto SurfaceHover = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgLight, accent, 0.12f, alpha) : Mix(bgLight, accent, 0.18f, alpha); };

    auto SurfaceActive = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgLight, accent, 0.20f, alpha) : Mix(bgLight, accent, 0.28f, alpha); };

    auto TitleActive = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgTitle, accent, 0.18f, alpha) : Mix(bgTitle, accent, 0.16f, alpha); };

    auto PlotAccent = [&](float alpha = 1.0f)
    {
        if (lightTheme)
        {
            // Darken slightly for contrast on light bg — no channel floors
            return Mix(accent, ImVec4(0.00f, 0.00f, 0.00f, 1.00f), 0.20f, alpha);
        }

        // Brighten slightly for visibility on dark bg — no channel floors
        return Mix(accent, ImVec4(1.00f, 1.00f, 1.00f, 1.00f), 0.35f, alpha);
    };

    auto PlotAccentHovered = [&](float alpha = 1.0f)
    {
        if (lightTheme)
        {
            return Mix(PlotAccent(alpha), ImVec4(0.00f, 0.00f, 0.00f, 1.00f), 0.15f, alpha);
        }

        return Mix(PlotAccent(alpha), ImVec4(1.00f, 1.00f, 1.00f, 1.00f), 0.25f, alpha);
    };

    auto AccentReadable = [&](float alpha = 1.0f)
    {
        // Apply saturation boost and luminance correction only here,
        // so AccentStrong / AccentMed / AccentSoft stay true to the user's pick.
        ImVec4 a = Saturate(accent, lightTheme ? 1.35f : 1.25f);
        float lum = Luminance(a);

        if (lightTheme && lum > 0.72f)
            a = Mix(a, ImVec4(0.0f, 0.0f, 0.0f, 1.0f), 0.35f, 1.0f);

        if (!lightTheme && lum < 0.25f)
            a = Mix(a, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.30f, 1.0f);

        return ImVec4(a.x, a.y, a.z, alpha);
    };

    ImVec4* c = ImGui::GetStyle().Colors;

    float minAlpha = Config::Instance()->MenuBGColorA.value_or_default() >= 0.5f
                         ? Config::Instance()->MenuBGColorA.value_or_default()
                         : 0.5f;

    c[ImGuiCol_Text] = textPrimary;
    c[ImGuiCol_TextDisabled] = textDim;
    c[ImGuiCol_TextLink] = AccentReadable();

    // MenuBGColor only.
    c[ImGuiCol_WindowBg] = BgTint(bgDark, 1.00f, Config::Instance()->MenuBGColorA.value_or_default());
    c[ImGuiCol_ChildBg] = BgTint(bgMid, 1.10f, minAlpha + 0.1f);
    c[ImGuiCol_PopupBg] =
        lightTheme ? BgTint(bgLight, 0.90f) : BgTint(ImVec4(0.09f, 0.10f, 0.13f, 0.97f), 0.90f, 0.97f);
    c[ImGuiCol_MenuBarBg] = BgTint(bgDark, 0.85f);
    c[ImGuiCol_DockingEmptyBg] = BgTint(bgDark, 0.75f);

    c[ImGuiCol_Border] = borderCol;
    c[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);

    // Neutral background, not MenuBGColor.
    c[ImGuiCol_FrameBg] = BgTint(bgLight, 0.50f, minAlpha + 0.15f);
    c[ImGuiCol_FrameBgHovered] = SurfaceHover();
    c[ImGuiCol_FrameBgActive] = SurfaceActive();

    c[ImGuiCol_TitleBg] = BgTint(bgTitle, 0.40f);
    c[ImGuiCol_TitleBgActive] = TitleActive();
    c[ImGuiCol_TitleBgCollapsed] = ImVec4(bgTitle.x, bgTitle.y, bgTitle.z, 0.75f);

    c[ImGuiCol_ScrollbarBg] = BgTint(bgDark, 0.60f, minAlpha + 0.2f);
    c[ImGuiCol_ScrollbarGrab] = AccentSoft();
    c[ImGuiCol_ScrollbarGrabHovered] = AccentMed();
    c[ImGuiCol_ScrollbarGrabActive] = AccentStrong();

    c[ImGuiCol_CheckMark] = AccentReadable();
    c[ImGuiCol_SliderGrab] = AccentMed();
    c[ImGuiCol_SliderGrabActive] = AccentReadable();
    c[ImGuiCol_InputTextCursor] = AccentReadable();

    c[ImGuiCol_Button] = AccentSoft();
    c[ImGuiCol_ButtonHovered] = AccentMed();
    c[ImGuiCol_ButtonActive] = AccentStrong();

    c[ImGuiCol_Header] = AccentSoft(0.90f);
    c[ImGuiCol_HeaderHovered] = AccentMed(0.95f);
    c[ImGuiCol_HeaderActive] = AccentStrong();

    c[ImGuiCol_Separator] = borderCol;
    c[ImGuiCol_SeparatorHovered] = AccentMed(0.85f);
    c[ImGuiCol_SeparatorActive] = AccentStrong();

    c[ImGuiCol_ResizeGrip] = AccentSoft(0.30f);
    c[ImGuiCol_ResizeGripHovered] = AccentStrong(0.70f);
    c[ImGuiCol_ResizeGripActive] = AccentStrong(0.95f);

    c[ImGuiCol_Tab] = AccentSoft();
    c[ImGuiCol_TabHovered] = AccentMed();
    c[ImGuiCol_TabSelected] = AccentSoft();
    c[ImGuiCol_TabSelectedOverline] = AccentStrong();
    c[ImGuiCol_TabDimmed] = BgTint(bgDark, 0.60f);
    c[ImGuiCol_TabDimmedSelected] = AccentSoft(0.75f);
    c[ImGuiCol_TabDimmedSelectedOverline] = borderCol;

    c[ImGuiCol_DockingPreview] = AccentStrong(0.70f);

    c[ImGuiCol_PlotLines] = PlotAccent();
    c[ImGuiCol_PlotLinesHovered] = PlotAccentHovered();
    c[ImGuiCol_PlotHistogram] = PlotAccent(0.85f);
    c[ImGuiCol_PlotHistogramHovered] = PlotAccentHovered();

    c[ImGuiCol_TableHeaderBg] = BgTint(bgMid, 0.80f, minAlpha + 0.25f);
    c[ImGuiCol_TableBorderStrong] = borderCol;
    c[ImGuiCol_TableBorderLight] = lightTheme ? ImVec4(0.68f, 0.72f, 0.80f, 1.00f) : AccentSoft();
    c[ImGuiCol_TableRowBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = lightTheme ? ImVec4(0.00f, 0.00f, 0.00f, 0.045f) : ImVec4(1.00f, 1.00f, 1.00f, 0.03f);

    c[ImGuiCol_TreeLines] = borderCol;
    c[ImGuiCol_TextSelectedBg] = AccentMed(0.38f);
    c[ImGuiCol_DragDropTarget] = AccentStrong(0.90f);
    c[ImGuiCol_NavCursor] = AccentReadable();
    c[ImGuiCol_NavWindowingHighlight] = AccentStrong(0.70f);
    c[ImGuiCol_NavWindowingDimBg] = dimBg;
    c[ImGuiCol_ModalWindowDimBg] = modalDimBg;

    if (modern)
    {
        // Layers: window (bgDark) < panes (bgMid) < section cards (bgLight); inputs sit inset in the cards.
        // Same alpha as ChildBg, so Background Alpha reaches the cards too.
        const ImVec4 card =
            Mix(BgTint(bgLight, 0.80f), textPrimary, lightTheme ? 0.00f : 0.03f, std::min(minAlpha + 0.1f, 1.0f));
        const ImVec4 inset = BgTint(bgDark, 0.85f);
        const float insetAlpha = std::min(minAlpha + 0.15f, 1.0f);

        c[ImGuiCol_Border] = Mix(bgDark, textPrimary, 0.16f);
        c[ImGuiCol_Separator] = Mix(card, textPrimary, 0.14f);
        c[ImGuiCol_TableBorderStrong] = c[ImGuiCol_Separator];
        c[ImGuiCol_TableBorderLight] = Mix(card, textPrimary, 0.10f);
        c[ImGuiCol_ScrollbarBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);

        c[ImGuiCol_FrameBg] = ImVec4(inset.x, inset.y, inset.z, insetAlpha);
        c[ImGuiCol_FrameBgHovered] = Mix(inset, accent, lightTheme ? 0.12f : 0.18f);
        c[ImGuiCol_FrameBgActive] = Mix(inset, accent, lightTheme ? 0.20f : 0.28f);

        c[ImGuiCol_Header] = Mix(card, accent, lightTheme ? 0.14f : 0.18f, 0.90f);
        c[ImGuiCol_HeaderHovered] = Mix(card, accent, lightTheme ? 0.24f : 0.30f, 0.95f);
        c[ImGuiCol_HeaderActive] = Mix(card, accent, lightTheme ? 0.36f : 0.42f);

        gModernPalette.card = toneMapColor(card);
        gModernPalette.cardHeader = toneMapColor(ImVec4(card.x, card.y, card.z, 0.0f));
        gModernPalette.cardHeaderHover = toneMapColor(Mix(card, accent, lightTheme ? 0.12f : 0.18f));
        gModernPalette.cardHeaderActive = toneMapColor(Mix(card, accent, lightTheme ? 0.20f : 0.28f));
        gModernPalette.navBar = toneMapColor(AccentReadable());
        gModernPalette.navSelected = toneMapColor(AccentReadable(lightTheme ? 0.18f : 0.22f));
        gModernPalette.navHover = toneMapColor(AccentReadable(0.26f));
        gModernPalette.navActive = toneMapColor(AccentReadable(0.34f));
    }

    _hdrTonemapApplied = false;
    MenuHdrCheck(ImGui::GetIO());
}

// Every theme, font-affecting and Menu Scale change goes through here so none of them drops the scale.
void MenuCommon::RebuildStyle(float menuScale)
{
    // Settings remain authoritative; rebuild only after temporary NEXT styles are gone.
    if (nextgenStyleActive)
    {
        nextgenRebuildPending = true;
        nextgenPendingScale = menuScale;
        return;
    }

    if (ImGui::GetCurrentContext() == nullptr)
        return;

    if (menuScale <= 0.0f)
        menuScale = lastMenuScale > 0.0f ? lastMenuScale : 1.0f;

    ImGuiStyle& style = ImGui::GetStyle();

    // ScaleAllSizes is lossy and changes the stored sizes, so start from a fresh style.
    style = ImGuiStyle();

    ApplyThemeStyle();

    style.ScaleAllSizes(menuScale);
    style.MouseCursorScale = 1.0f;
}

void MenuCommon::ApplyThemeFont()
{
    if (ImGui::GetCurrentContext() == nullptr || gClassicFont == nullptr)
        return;

    const bool useInter = Config::Instance()->ModernTheme.value_or_default() && gInterFont != nullptr;
    ImGui::GetIO().FontDefault = useInter ? gInterFont : gClassicFont;
}

// Live numbers keep the fixed-width font so digits don't jitter when the default is proportional.
static void PushMonoFontSize(float size)
{
    if (gHackFont != nullptr)
        ImGui::PushFont(gHackFont, size);
    else
        ImGui::PushFontSize(size);
}

static double lastTime = 0.0;
static double lastFrameTime = 0.0;
static UINT64 uwpTargetFrame = 0;

void MenuCommon::Present()
{
    _frameCount++;

    auto now = Util::MillisecondsNow();

    if (lastTime > 0.0)
        lastFrameTime = now - lastTime;

    lastTime = now;

    if (_handle != nullptr)
        UpdateManualInput(_handle);
}

struct VersionCheckStatus
{
    bool completed = false;
    bool updateAvailable = false;
    std::string latestTag;
    std::string latestUrl;
    std::string error;
};

struct MenuCommon::RenderMenuContext
{
    State& state;
    decltype(Config::Instance()) config;
    ImGuiIO& io;
    IFeature* currentFeature = nullptr;

    double now = 0.0;
    double frameTime = 0.0;
    double frameRate = 0.0;
    float menuResScale = 1.0f;
    float fpsScale = 1.0f;
    float averageFrameTime = 0.0f;
    float averageUpscalerFT = 0.0f;
    bool usesBridgeSrTiming = false;
    PipelineTiming::StageSample srTiming {};

    bool frameTimesCalculated = false;
    bool newFrame = false;
    bool usesSourceStatistics = false;
    std::string frameStatistics;
    framegen::RuntimeSnapshot fgObservation {};
    framegen::RuntimeStatus fgStatus = framegen::RuntimeStatus::Off;

    VersionCheckStatus versionStatus;
    std::string currentVersionText;

    // Borrowed only for this frame from the menu owner's immutable snapshot.
    const GpuInformation* primaryGpu = nullptr;
};

bool MenuCommon::SamplePhysicalInput()
{
    if (!_isInited || !_handle) return false;
    UpdateManualInput(_handle);
    const bool requested = inputMenu || inputFG || inputFps || inputFpsCycle || inputDlssNr || inputCurrentOutputCapture ||
                           nrCaptureCountdown.Armed();
    if (!requested) OptiInput::EndFrame(_isVisible);
    return requested;
}

void MenuCommon::UpdateRenderTiming(RenderMenuContext& ctx, bool inputSampled)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& now = ctx.now;
    auto& frameTime = ctx.frameTime;
    auto& frameRate = ctx.frameRate;

    if (config->OverlayMenu.value_or_default())
    {
        _frameCount++;

        // FPS & frame time calculation
        if (lastTime > 0.0)
        {
            frameTime = now - lastTime;
            frameRate = 1000.0 / frameTime;
        }

        lastTime = now;

        if (!inputSampled && _handle != nullptr)
            UpdateManualInput(_handle);
    }
    else
    {
        if (state.activeFgInput == FGInput::NoFG || state.activeFgOutput == FGOutput::NoFG)
            MenuCommon::Present();

        frameTime = lastFrameTime;
        frameRate = 1000.0 / frameTime;
    }

    std::lock_guard timingLock(state.frameTimeMutex);
    state.frameTimes.pop_front();
    state.frameTimes.push_back(frameTime);
}

void MenuCommon::UpdateMenuInputMode(RenderMenuContext& ctx)
{
    auto& io = ctx.io;

    if (!_isVisible)
        capturingKey = false;
    MenuInputPolicy::SetVisible(io, _isVisible);
}

void MenuCommon::HandleMenuShortcuts(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& io = ctx.io;

    // Handle Inputs
    {
        if (inputCurrentOutputCapture)
        {
            inputCurrentOutputCapture = false;
            DlssNr::RequestCurrentOutputCapture(currentCaptureKind);
        }
        // Worker publishes plain data only; ImGui notifications stay on the menu thread.
        static unsigned long long captureStatusRevision = 0;
        const auto capture = DlssNr::CurrentOutputCaptureStatus();
        if (capture.revision != captureStatusRevision)
        {
            captureStatusRevision = capture.revision;
            ImGuiToast toast { capture.failed ? ImGuiToastType::Warning : ImGuiToastType::Info, 6000 };
            toast.setTitle("Current output capture");
            toast.setContent("%s%s%s", capture.message.c_str(), capture.directory.empty() ? "" : "\n",
                             capture.directory.c_str());
            ImGui::InsertNotification(toast);
        }
        // Recheck at consumption: no queued event can bypass opt-in, focus or UI capture.
        if (!CanAcceptFgShortcut(config) || !fgShortcut.accepting ||
            fgShortcut.key != config->FGShortcutKey.value_or_default())
            ResetFgShortcut();

        if (inputFG)
        {
            inputFG = false;

            const bool genshinDlssgRequest = GameRouting::IsGenshinExecutable(Util::ExePath().wstring()) &&
                !state.externalFrameGeneration && state.activeFgInput == FGInput::Upscaler &&
                state.activeFgOutput == FGOutput::DLSSG;
            if (genshinDlssgRequest ||
                (state.activeFgInput != FGInput::NoFG && state.activeFgOutput != FGOutput::NoFG &&
                 (state.currentFGSwapchain != nullptr || state.activeFgInput == FGInput::NvngxFG)))
            {
                config->FGEnabled = !config->FGEnabled.value_or_default();
                LOG_DEBUG("Opted-in FG shortcut setting FGEnabled to {} input_source=UNKNOWN",
                          config->FGEnabled.value_or_default());

                if (config->FGEnabled.value_or_default())
                {
                    state.fgChanged = true;
                }
            }
        }

        if (inputFps)
        {
            inputFps = false;
            config->ShowFps = !config->ShowFps.value_or_default();
        }

        if (inputDlssNr)
        {
            inputDlssNr = false;
            config->DlssNrEnabled = !config->DlssNrEnabled.value_or_default();
            LOG_DEBUG("Neural Rendering toggle key pressed, setting DlssNrEnabled to {}",
                      config->DlssNrEnabled.value_or_default());

            ImGuiToast toast { ImGuiToastType::Info, 2000 };
            toast.setTitle(MenuText::Translate("DLSS 神经渲染").c_str());
            toast.setContent("%s", MenuText::Translate(config->DlssNrEnabled.value_or_default() ? "On" : "关闭").c_str());
            ImGui::InsertNotification(toast);
        }

        if (inputFpsCycle && config->ShowFps.value_or_default())
            config->FpsOverlayType = (FpsOverlay) ((config->FpsOverlayType.value_or_default() + 1) % FpsOverlay_COUNT);

        if (inputMenu)
        {
            inputMenu = false;
            ResetFgShortcut();
            if (_isVisible) DlssNr::CommitPendingMenuEdits();
            _isVisible = !_isVisible;
            menuOpenRequested = _isVisible;
            if (!_isVisible)
                menuIntentEligibleForRebuild = false;

            LOG_DEBUG("Menu key pressed, {0}", _isVisible ? "opening ImGui" : "closing ImGui");

            if (_isVisible)
            {
                io.ClearEventsQueue();
                io.ClearInputKeys();
                io.ClearInputMouse();

                OptiInput::ResetMenuInputTransientState();

                RebuildStyle();

                refreshRate = Util::GetActiveRefreshRate(_handle);

                auto optiPath = std::filesystem::path(Config::Instance()->MainDllPath.value());
                state.artursFgFileAvailable = enablerExists.Get(optiPath / L"dlss-enabler-headless.dll");
                state.nukemsFgFileAvailable = nukemsExists.Get(optiPath / L"dlssg_to_fsr3_amd_is_better.dll");

                // A backend can become active while the menu is open. Initialize
                // both drafts from their own setting, without borrowing RR for SR.
                srPresetDraft = config->RenderPresetForAll.value_or_default();
                rrPresetDraft = config->DLSSDRenderPresetForAll.value_or_default();
            }
            else
            {
                ImGui::CloseCurrentPopup();

                _showHudlessWindow = false;
            }

            io.MouseDrawCursor = _isVisible;
            io.WantCaptureKeyboard = _isVisible;
            io.WantCaptureMouse = _isVisible;
        }

        inputFpsCycle = false;
    }
}

void MenuCommon::UpdateVersionAndStartupNotifications(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& now = ctx.now;

    constexpr double splashTime = 7000.0;
    // One-shot startup warning notifications.
    if (!state.postDone)
    {
        if (state.postCodes & PostCode::SlPluginsAlreadyInMemory)
        {
            auto filename = Util::DllPath().filename().string();
            to_lower_in_place(filename);

            ImGuiToast notification { ImGuiToastType::Warning, 10000 };
            notification.setTitle(MenuText::Translate("检测到延迟加载的 Streamline 钩子").c_str());
            notification.setContentProvider([filename] {
                return MenuText::Format(
                    "建议将 OptiScaler 从 %s 改为其他支持的加载文件名，否则可能出现异常。",
                    filename.c_str());
            });
            ImGui::InsertNotification(notification);
        }

        if (state.postCodes & PostCode::TryingFsr4Fp8OnUnsupported)
        {
            ImGuiToast notification { ImGuiToastType::Warning, 10000 };
            notification.setTitle(MenuText::Translate("配置可能不匹配").c_str());
            notification.setContent(MenuText::Translate("FSR4 FP8 仅支持 AMD 显卡").c_str());
            ImGui::InsertNotification(notification);
        }

        state.postDone = true;
    }

    // Initialize splash timing once per process.
    if (splashLimit < 1.0f)
    {
        splashStart = now + 100.0;
        splashLimit = splashStart + splashTime;
    }
}

void MenuCommon::BeginMenuFrameIfNeeded(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& io = ctx.io;
    auto& now = ctx.now;
    auto& newFrame = ctx.newFrame;

    // New frame check
    // The lamp is drawn while the menu is closed, which is the whole point of it. Tied to its own
    // setting and nothing else: an overlay that appears because a scan is running, rather than
    // because someone asked for it, is an overlay nobody asked for.
    const bool scanIndicator = config->DlssNrScanMeter.value_or_default() &&
                               DlssNr::ExposureScan::Where() != DlssNr::ExposureScan::Verdict::Off;

    // These are demand categories, not proof of visible pixels. A toast may
    // expire while being built; StarRail's existing notice path can be empty.
    const bool notificationDemand = config->IsStarRailInputProfile() || ImGui::notifications.size() > 0;
    const bool otherOverlayDemand =
        (!config->DisableSplash.value_or_default() && now > splashStart && now < splashLimit) || scanIndicator ||
        nrCaptureCountdown.CountingDown() ||
        (config->DlssNrCompare.value_or_default() != 0 && config->DlssNrCompareTags.value_or_default());
    if (auto* frame = MenuHotpaths::Current)
    {
        frame->MenuVisible = _isVisible;
        frame->FpsOverlay = config->ShowFps.value_or_default();
        frame->NotificationDemand = notificationDemand;
        frame->OtherOverlayDemand = otherOverlayDemand;
    }

    // UpdateF5LowHint's closed-menu notice still needs an initialized frame.
    if (otherOverlayDemand || notificationDemand || config->ShowFps.value_or_default() || _isVisible ||
        MiPreviewCache::detail::Instance().NeedsMaintenance())
    {
        if (!_isUWP)
        {
            OptiInput::NewImGuiWin32Frame();
        }
        else
        {
            ImVec2 displaySize { state.screenWidth, state.screenHeight };
            ImGui_ImplUwp_NewFrame(displaySize);
        }

        OptiInput::FeedImGui(_isVisible);

        MenuHdrCheck(io);
        ImGui::NewFrame();
        MiPreviewCache::detail::Instance().BeginFrame();

        newFrame = true;
    }
}

void MenuCommon::RenderSplashWindow(RenderMenuContext& ctx)
{
    auto config = ctx.config;
    auto& io = ctx.io;
    auto& now = ctx.now;

    constexpr double fadeTime = 1000.0;

    // Splash screen
    if (!config->DisableSplash.value_or_default())
    {
        if (now > splashStart && now < splashLimit)
        {
            NextgenUi::OverlayStyleScope overlayStyle;

            ImGui::SetNextWindowSize({ 0.0f, 0.0f });
            ImGui::SetNextWindowBgAlpha(config->FpsOverlayAlpha.value_or_default());
            ImGui::SetNextWindowPos(splashPosition, ImGuiCond_Always);

            float windowAlpha = 1.0f;
            if (auto diff = now - splashStart; diff < fadeTime)
                windowAlpha = static_cast<float>(diff / fadeTime);
            else if (auto diff = splashLimit - now; diff < fadeTime)
                windowAlpha = static_cast<float>(diff / fadeTime);

            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, windowAlpha);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 8));
            ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));

            if (!config->OverlaysUseTheme.value_or_default())
            {
                ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, toneMapColor(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)));
            }

            if (MenuText::Begin("启动提示", nullptr,
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDecoration |
                                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoNav))
            {
                float splashScale = 1.0f;
                float baseScaleHeight = 720.0f;

                if (io.DisplaySize.y > baseScaleHeight)
                    splashScale = io.DisplaySize.y / baseScaleHeight;

                if (config->UseHQFont.value_or_default())
                    ImGui::PushFontSize(std::round(splashScale * fontSize));
                else
                    ImGui::SetWindowFontScale(splashScale);

                MenuText::Text("F6 —— 按 %s 打开菜单",
                            Keybind::KeyNameFromVirtualKeyCode(config->ShortcutKey.value_or_default()).c_str());

                splashSize = ImGui::GetWindowSize();

                if (config->UseHQFont.value_or_default())
                    ImGui::PopFontSize();

                ImGui::End();

                splashPosition.x = 0.0f; // io.DisplaySize.x - splashWinSize.x;
                splashPosition.y = io.DisplaySize.y - splashSize.y;
            }

            if (!config->OverlaysUseTheme.value_or_default())
                ImGui::PopStyleColor(4);
            else
                ImGui::PopStyleColor(2);

            ImGui::PopStyleVar(2);
        }
    }
}

void MenuCommon::RenderNotifications(RenderMenuContext& ctx)
{
    NextgenUi::OverlayStyleScope overlayStyle;
    auto config = ctx.config;
    auto& io = ctx.io;

    // Notifications
    const UiTargetMode uiTargetMode = getUiTargetMode();
    const bool tonemapRequired = uiTargetMode != UiTargetMode::SDR;

    float screenHeight = State::Instance().screenHeight;
    if (io.DisplaySize.y != 0)
        screenHeight = io.DisplaySize.y;

    // Map resolution height to scale, 0.5 for 480p, 2.0 for 1440p
    constexpr float slope = (2.0f - 0.5f) / (1440.f - 480.f);
    float notificationScale = 0.5f + slope * (screenHeight - 480.f);
    notificationScale = std::clamp(notificationScale, 0.5f, 2.0f);

    if (config->UseHQFont.value_or_default())
        ImGui::PushFontSize(std::round(notificationScale * fontSize));

    // No fallback font, SetWindowFontScale needs to be called after Begin()

    // Non-StarRail only updates the hint timer/enqueues its toast before frame demand is checked.
    // Keep StarRail's existing window draw inside the initialized frame and scaled font scope.
    if (config->IsStarRailInputProfile())
        DlssNr::UpdateF5LowHint(config);

    ImGui::RenderNotifications(ImGuiToastPos::TopCenter, notificationScale, tonemapRequired,
                              +[](const char* text) { return MenuText::Translate(text ? text : ""); });


    if (config->UseHQFont.value_or_default())
        ImGui::PopFontSize();
}

void MenuCommon::UpdateFrameTimeAverages(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& frameTime = ctx.frameTime;
    auto& frameRate = ctx.frameRate;
    auto& frameTimesCalculated = ctx.frameTimesCalculated;
    auto& menuResScale = ctx.menuResScale;
    auto& fpsScale = ctx.fpsScale;
    auto& averageFrameTime = ctx.averageFrameTime;
    auto& averageUpscalerFT = ctx.averageUpscalerFT;

    // FPS Overlay font
    fpsScale = config->FpsScale.value_or(menuResScale);

    // Update frame time & upscaler time averages
    averageFrameTime = 0.0f;
    averageUpscalerFT = 0.0f;

    if (config->ShowFps.value_or_default() || _isVisible)
    {
        // Read once for this renderer frame. A missed observation lock keeps
        // the last coherent sample, with its age still checked below.
        ctx.fgStatus = framegen::SelectRuntimeStatus({state.externalFrameGeneration,
            config->FGEnabled.value_or_default(),
            state.activeFgInput != FGInput::NoFG && state.activeFgOutput != FGOutput::NoFG,
            state.currentFG != nullptr});
        const auto sampleNow = framegen::RuntimeNowNs();
        const bool ownProvider = !state.externalFrameGeneration && config->FGEnabled.value_or_default() &&
            state.activeFgInput != FGInput::NoFG && state.activeFgOutput != FGOutput::NoFG;
        if (ownProvider && framegen::RuntimeState().Read(
            framegen::ProviderIdentity(state.currentFG), sampleNow, ctx.fgObservation))
            ctx.fgStatus = ctx.fgObservation.status;
        ctx.usesSourceStatistics = state.activeFgOutput != FGOutput::NoFG || state.externalFrameGeneration ||
            (F6InputPolicy::DirectDlssInputs && ctx.currentFeature != nullptr);
        struct StatisticsCache {
            GuideDiagnostics::Statistics observed;
            uint64_t sourceEnd=0,querySequence=0,instance=0,epoch=0;
            bool sourceKnown=false,sdkKnown=false,showOutput=false,english=false;
            std::string text;
        };
        static thread_local StatisticsCache cache;
        auto& observed=cache.observed;
        if (ctx.usesSourceStatistics) GuideDiagnostics::ReadStatistics(observed);
        const bool sourceKnown = observed.source.known && std::isfinite(observed.source.hz) &&
            observed.source.hz > 0 && FrameTiming::RateIsFresh(observed.source.lastNs, FrameTrace::NowNs());
        if (ctx.usesSourceStatistics)
        {
            frameRate = sourceKnown ? observed.source.hz : 0.0;
            frameTime = frameRate > 0 ? 1000.0/frameRate : 0.0;
            const auto& sdkRate = ctx.fgObservation.outputRate;
            const bool sdkKnown = ownProvider && ctx.fgStatus == framegen::RuntimeStatus::OutputObserved &&
                sdkRate.known && sdkRate.frames > 0 && std::isfinite(sdkRate.hz) && sdkRate.hz > 0.0;
            const bool showOutput = ownProvider || state.externalFrameGeneration;
            const bool english = NextgenUi::English();
            // Generated-output callbacks reuse text until the actual source,
            // SDK interval or freshness changes. They do not recalculate FPS.
            if (cache.text.empty() || cache.sourceEnd!=observed.source.lastNs ||
                cache.querySequence!=sdkRate.sequence || cache.sourceKnown!=sourceKnown || cache.sdkKnown!=sdkKnown ||
                cache.instance!=ctx.fgObservation.instance || cache.epoch!=ctx.fgObservation.epoch ||
                cache.showOutput!=showOutput || cache.english!=english)
            {
                cache.sourceEnd=observed.source.lastNs;cache.querySequence=sdkRate.sequence;
                cache.instance=ctx.fgObservation.instance;cache.epoch=ctx.fgObservation.epoch;
                cache.sourceKnown=sourceKnown;cache.sdkKnown=sdkKnown;cache.showOutput=showOutput;cache.english=english;
                const auto source = sourceKnown ? StrFmt("%.0f", frameRate) : std::string("--");
                if (showOutput)
                {
                    const auto output = sdkKnown ? StrFmt("%.0f", sdkRate.hz) : std::string("--");
                    cache.text = output + " / " + source;
                }
                else
                    cache.text = MenuText::Format("源 %s FPS", source);
            }
            ctx.frameStatistics=cache.text;
        }
        else
        {
            constexpr double windowMs = FrameTiming::RateHorizonNs / 1e6;
            double elapsed = 0.0;
            unsigned samples = 0;
            std::lock_guard timingLock(state.frameTimeMutex);
            for (auto it = state.frameTimes.rbegin(); it != state.frameTimes.rend() && elapsed < windowMs; ++it)
            {
                if (*it <= 0.0 || !std::isfinite(*it)) break;
                elapsed += *it;
                ++samples;
            }
            frameTime = samples ? elapsed / samples : 0.0;
            frameRate = frameTime > 0.0 ? 1000.0 / frameTime : 0.0;
        }
        frameTimesCalculated = true;

        static const bool genshin = GameRouting::IsGenshinExecutable(Util::ExePath().native());
        ctx.usesBridgeSrTiming = genshin && state.api == DX11 && ctx.currentFeature &&
            ctx.currentFeature->IsWithDx12() && ctx.currentFeature->GetUpscalerType() == Upscaler::DLSS_on12;
        const auto* handle = ctx.usesBridgeSrTiming ? ctx.currentFeature->Handle() : nullptr;
        ctx.srTiming = ctx.usesBridgeSrTiming
            ? PipelineTiming::ReadBridgeSr(handle ? handle->Id : 0)
            : PipelineTiming::ReadStage(PipelineTiming::Stage::SrGpu);
        bridgeSrHistory.Observe(handle ? handle->Id : 0, ctx.srTiming);

        float lastFT = 0.0f;
        float lastUT = 0.0f;
        {
            std::lock_guard<std::mutex> ftLock(state.frameTimeMutex);
            lastFT = static_cast<float>(ctx.usesSourceStatistics ? frameTime :
                (state.frameTimes.empty() ? 0.0 : state.frameTimes.back()));
            lastUT = static_cast<float>(state.upscaleTimes.empty() ? 0.0 : state.upscaleTimes.back());
        }
        gFrameTimes.Push(lastFT);
        if (!ctx.usesBridgeSrTiming) gUpscalerTimes.Push(lastUT);

        averageFrameTime = gFrameTimes.Average();
        averageUpscalerFT = gUpscalerTimes.Average();
    }
}

// Labels for the comparison views.
//
// Drawn straight onto the foreground draw list, not as ImGui windows -- the last attempt made them
// draggable windows and the clamping fought the split. Here each label is clipped to its own side of
// the comparison, so in the wipe the moving split reveals and hides it exactly as it does the
// pictures, and there is nothing to drag. Both wipe labels sit in the same top-left corner, each
// clipped to its side, so whichever picture currently owns that corner is the one whose label shows.
void MenuCommon::RenderNrCompareTags()
{
    auto* config = Config::Instance();

    const uint32_t mode = config->DlssNrCompare.value_or_default();

    if (mode == 0 || !config->DlssNrCompareTags.value_or_default())
        return;

    const ImVec2 screen = ImGui::GetIO().DisplaySize;

    if (screen.x < 1.0f || screen.y < 1.0f)
        return;

    const bool swap = config->DlssNrCompareSwap.value_or_default();
    const float split = mode == 1 ? 0.5f
                                  : std::clamp(config->DlssNrCompareSplit.value_or_default(), 0.0f, 1.0f);
    const float splitX = split * screen.x;

    const float scale = std::clamp(config->DlssNrTagScale.value_or_default(), 0.5f, 5.0f);

    // The left side is the untouched frame unless swapped -- matching the shader's
    // showOriginal = (uv.x < split) != swap.
    const std::string leftText = MenuText::Translate(swap ? "DLSS NR：开启" : "DLSS NR：关闭");
    const std::string rightText = MenuText::Translate(swap ? "DLSS NR：关闭" : "DLSS NR：开启");

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize() * scale;
    const float margin = 10.0f * scale;

    // Both labels flank the divider along the top: the left picture's label is right-aligned just
    // left of the split, the right picture's is left-aligned just right of it. Each is clipped to its
    // own side, so in the wipe the split reveals and hides them along with the images.
    auto drawTag = [&](const char* text, float x, ImVec2 clipMin, ImVec2 clipMax)
    {
        const ImVec2 size = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
        const float padX = fontSize * .45f;
        const float padY = fontSize * .18f;

        // Never let a label run off the visible frame as it grows.
        x = std::min(std::max(x, padX), screen.x - size.x - padX);
        float y = std::min(margin, screen.y - size.y - margin);
        y = std::max(y, padY);

        dl->PushClipRect(clipMin, clipMax, true);
        dl->AddRectFilled(ImVec2(x - padX, y - padY), ImVec2(x + size.x + padX, y + size.y + padY),
                          IM_COL32(0, 0, 0, 150), (size.y + 2.0f * padY) * 0.5f);
        dl->AddText(font, fontSize, ImVec2(x + 2.0f, y + 2.0f), IM_COL32(0, 0, 0, 140), text);
        dl->AddText(font, fontSize, ImVec2(x, y), IM_COL32(255, 255, 255, 255), text);
        dl->PopClipRect();
    };

    const ImVec2 leftSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, leftText.c_str());

    // Left picture's label: right edge a margin in from the split. Right picture's: left edge a margin
    // out from the split.
    drawTag(leftText.c_str(), splitX - margin - leftSize.x, ImVec2(0.0f, 0.0f), ImVec2(splitX, screen.y));
    drawTag(rightText.c_str(), splitX + margin, ImVec2(splitX, 0.0f), ImVec2(screen.x, screen.y));
}

// Read completed durations on the Reflex UI polling boundary. Absolute GPU
// placement needs a shared frame/clock receipt; a duration is never an offset.
struct OverlayGpuTimings
{
    DlssNr::GpuTimingSample nr {};
    DlssNr::GpuTimingSample reconstruction {};
    uint64_t capturedMs = 0, fgFrame = 0, lowLatencyFrame = 0;
    bool nrEnabled = false;
    void Capture(bool nrRequested, uint64_t fg, uint64_t lowLatency)
    {
        nr = nrRequested ? DlssNr::ReadGpuTiming() : DlssNr::GpuTimingSample {};
        reconstruction = nrRequested ? DlssNr::ReadReconstructionGpuTiming() : DlssNr::GpuTimingSample {};
        capturedMs = GetTickCount64(); fgFrame = fg; lowLatencyFrame = lowLatency;
        nrEnabled = nrRequested;
    }
};

// Completed duration and its scope; schematic placement never changes the sample.
struct OverlayGpuDuration
{
    std::optional<double> milliseconds;
    std::optional<double> reconstructionMs;
};

static OverlayGpuDuration ReadOverlayGpuDuration(const OverlayGpuTimings& sample)
{
    if (!sample.nrEnabled)
        return {};

    const auto fresh = [&](const DlssNr::GpuTimingSample& timing) -> std::optional<double> {
        if (timing.publishedMs && sample.capturedMs >= timing.publishedMs && sample.capturedMs - timing.publishedMs <= 5000 &&
            std::isfinite(timing.milliseconds) && timing.milliseconds >= 0.0)
            return timing.milliseconds;
        return std::nullopt;
    };
    return { fresh(sample.nr), fresh(sample.reconstruction) };
}

struct OverlayTimingPlot
{
    double rangeMs;
    float width;
    float labelWidth = 0.0f;
    float durationWidth = 0.0f;

    static void FormatDuration(char (&text)[32], std::optional<double> ms)
    {
        if (ms)
            ImFormatString(text, sizeof(text), "%.1f ms", *ms);
        else
            ImFormatString(text, sizeof(text), "--");
    }

    void Measure(const char* label, std::optional<double> ms)
    {
        char text[32];
        FormatDuration(text, ms);
        labelWidth = std::max(labelWidth, ImGui::CalcTextSize(label).x);
        durationWidth = std::max(durationWidth, ImGui::CalcTextSize(text).x);
    }

    void Draw(const char* label, ImVec4 color, std::optional<double> ms,
              const OverlayTimingLayout::IntervalRow* row = nullptr) const
    {
        char text[32];
        FormatDuration(text, ms);
        const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
        const float textWidth = labelWidth + gap + durationWidth;
        const float minBarWidth = ImGui::GetFontSize() * 4.0f;
        ImGui::Dummy(ImVec2(std::max(width, textWidth + gap + minBarWidth), ImGui::GetTextLineHeight()));
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        const float left = min.x + textWidth + gap;
        auto* draw = ImGui::GetWindowDrawList();
        const auto barColor = ms ? ImGui::GetColorU32(toneMapColor(color)) : ImGui::GetColorU32(ImGuiCol_TextDisabled);
        draw->AddText(min, barColor, label);
        draw->AddText(ImVec2(min.x + textWidth - ImGui::CalcTextSize(text).x, min.y), barColor, text);
        if (!row)
            return;

        const float barWidth = max.x - left;
        const float padY = std::max(1.0f, (max.y - min.y) * 0.16f);
        const float top = min.y + padY;
        const float bottom = std::max(top + 2.0f, max.y - padY);
        draw->AddRectFilled(ImVec2(left, top), ImVec2(left + barWidth, bottom), IM_COL32(255, 255, 255, 18), 2.0f);
        const float start = left + barWidth * static_cast<float>(row->beginMs / rangeMs);
        const float end = left + barWidth * static_cast<float>(row->endMs / rangeMs);
        if (end == start)
            draw->AddLine(ImVec2(start, top), ImVec2(start, bottom), barColor);
        else
            draw->AddRectFilled(ImVec2(start, top), ImVec2(end, bottom), barColor);
    }
};

struct OverlayPipelineBreakdown
{
    PipelineTiming::StageSample modGpu {};
    HoYoShade::Diagnostics::FilterTimingView filterGpu {};
    PipelineTiming::StageSample srGpu {};
    PipelineTiming::StageSample nrGpu {};
    double worstBlockMs = 0.0;
    PipelineTiming::BlockSource worstBlockSource = PipelineTiming::BlockSource::BeforeSrWait;
    uint64_t activeBlocks = 0;

    static OverlayPipelineBreakdown Capture(const PipelineTiming::StageSample& srTiming)
    {
        OverlayPipelineBreakdown out;
        out.modGpu = PipelineTiming::ReadStage(PipelineTiming::Stage::ModGpu);
        out.filterGpu = HoYoShade::Diagnostics::ReadFilterTiming();
        out.srGpu = srTiming;
        out.nrGpu = PipelineTiming::ReadStage(PipelineTiming::Stage::NrGpu);
        for (unsigned i = 0; i < PipelineTiming::BlockSourceCount; ++i)
        {
            const auto src = static_cast<PipelineTiming::BlockSource>(i);
            const auto b = PipelineTiming::ReadBlock(src);
            if (b.fresh && b.lastMs >= 0.25)
            {
                ++out.activeBlocks;
                if (b.lastMs > out.worstBlockMs)
                {
                    out.worstBlockMs = b.lastMs;
                    out.worstBlockSource = src;
                }
            }
        }
        return out;
    }
};

struct OverlayTimingReport
{
    double rangeMs = 0.0;
    bool markerOnly = false;
    std::optional<TimingEntry> simulation, renderSubmit, present, driver, beforeGpu, osQueue, gpuRender;
    std::optional<TimingEntry> bridgeGpu, nrGpu;
    std::optional<double> bridgeGpuMs, nrGpuMs, gpuActiveMs;
};

static void RenderOverlaySourceCpuLatency()
{
    using namespace framegen::sourcecpu;
    const bool en = NextgenUi::English();
    const auto tr = [en](const char* cn, const char* eng) { return en ? eng : cn; };
    const auto sample = FGHooks::ObserveSourceCpuLatency();
    const auto now = GetTickCount64();
    ImGui::Separator();
    MenuText::TextUnformatted(tr("源帧 CPU 延迟 · 按实测顺序", "Source-frame CPU latency · measured order"));
    if (sample.sequence && Fresh(now, sample.capturedMs))
    {
        MenuText::TextDisabled(tr("DLSSG 源 Present #%llu · 线程 %u · %llu ms 前",
                                  "DLSSG source Present #%llu · thread %u · %llu ms ago"),
                               sample.sequence, sample.thread, now - sample.capturedMs);
        if (sample.result != 0)
            MenuText::TextDisabled(tr("呈现返回 0x%08X", "Present returned 0x%08X"), sample.result);
        if (ImGui::BeginTable("##SourceCpuLatency", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn(tr("CPU 阶段", "CPU stage"));
            ImGui::TableSetupColumn(tr("经过时间", "Wall time"));
            ImGui::TableHeadersRow();
            const auto draw = [&](Stage stage, const char* label, bool nested = false) {
                const auto row = sample.At(stage);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (nested) ImGui::Indent(ImGui::GetFontSize());
                MenuText::TextUnformatted(label);
                if (nested) ImGui::Unindent(ImGui::GetFontSize());
                ImGui::TableSetColumnIndex(1);
                if (row.observation == Observation::Measured)
                    MenuText::Text("%.2f ms", PipelineTiming::QpcDeltaMs(row.interval.begin, row.interval.end));
                else
                    MenuText::TextDisabled("%s", row.observation == Observation::NotCalled
                        ? tr("未调用", "Not called") : tr("未知", "Unknown"));
            };
            draw(Stage::Simulation, tr("睡眠结束 → 首次提交（模拟估计）", "Sleep end → first submit (simulation estimate)"));
            draw(Stage::SdkPresent, tr("SDK Present 调用", "SDK Present call"));
            draw(Stage::PostSdk, tr("SDK 返回 → 标记阶段结束", "SDK return → marker phase end"));
            draw(Stage::PresentEndMarker, tr("其中：PresentEnd 标记", "Included: PresentEnd marker"), true);
            draw(Stage::Cleanup, tr("呈现后清理", "Post-Present cleanup"));
            draw(Stage::Unlock, tr("节奏决策与释放锁", "Pacing decision and unlock"));
            draw(Stage::ReflexSleep, tr("释放锁后：Reflex Sleep 调用", "After unlock: Reflex Sleep call"));
            draw(Stage::FrameLimiter, tr("释放锁后：F6 限帧调用", "After unlock: F6 limiter call"));
            ImGui::EndTable();
        }
    }
    else
    {
        const auto nativeSample = native::lowlatency::ReadSourceCpuTiming();
        const auto tick = PipelineTiming::QpcNow();
        if (nativeSample.frame && nativeSample.presentStart && nativeSample.presentStart < nativeSample.presentEnd &&
            tick >= nativeSample.presentEnd && PipelineTiming::QpcDeltaMs(nativeSample.presentEnd, tick) <= FreshnessMs)
        {
            MenuText::TextDisabled(tr("原生源帧 #%llu · 独立 QPC 记录", "Native source frame #%llu · separate QPC record"), nativeSample.frame);
            if (nativeSample.simulationStart && nativeSample.simulationStart < nativeSample.simulationEnd && nativeSample.simulationEnd <= nativeSample.presentStart)
                MenuText::Text(tr("睡眠结束 → 首次提交（模拟估计）：%.2f ms", "Sleep end → first submit (simulation estimate): %.2f ms"),
                               PipelineTiming::QpcDeltaMs(nativeSample.simulationStart, nativeSample.simulationEnd));
            else
                MenuText::TextDisabled("%s", tr("模拟阶段：未知", "Simulation: unknown"));
            MenuText::Text(tr("原生源 Present：%.2f ms", "Native source Present: %.2f ms"),
                           PipelineTiming::QpcDeltaMs(nativeSample.presentStart, nativeSample.presentEnd));
        }
        else
            MenuText::TextDisabled("%s", tr("暂无可用的同次源 Present CPU 样本", "No fresh source Present CPU sample"));
    }
    const auto render = ZzzSourceCpuTimeline::Read(State::Instance().currentSwapchain, now);
    if (render.capturedMs)
    {
        MenuText::TextDisabled(tr("ZZZ 源帧调用链 · 线程 %u · %llu ms 前", "ZZZ source-call timeline · thread %u · %llu ms ago"),
                               render.thread, now - render.capturedMs);
        if (ImGui::BeginTable("##ZzzRenderCpu", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
        {
            ImGui::TableSetupColumn(tr("边界", "Boundary"));
            ImGui::TableSetupColumn(tr("经过时间", "Wall time"));
            ImGui::TableHeadersRow();
            const auto draw = [&](RenderStage stage, const char* label) {
                const auto row = render.At(stage);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                MenuText::TextUnformatted(label);
                ImGui::TableSetColumnIndex(1);
                if (row.observation == Observation::Measured)
                    MenuText::Text("%.2f ms", PipelineTiming::QpcDeltaMs(row.interval.begin, row.interval.end));
                else
                    MenuText::TextDisabled("%s", row.observation == Observation::NotCalled ? tr("未调用", "Not called") : "N/A");
            };
            draw(RenderStage::ReturnToEvaluate, tr("上次源 Present 返回 → SR 路由", "Previous source Present return → SR route"));
            draw(RenderStage::EvaluateToBeforeSr, tr("SR 路由 → BeforeSR", "SR route → BeforeSR"));
            draw(RenderStage::BeforeSr, tr("BeforeSR 调用", "BeforeSR call"));
            draw(RenderStage::EvaluateTail, tr("BeforeSR 后续或未过滤的 Evaluate", "Evaluate after BeforeSR, or unfiltered Evaluate"));
            draw(RenderStage::EvaluateToPresent, tr("Evaluate 返回 → 源 Present 入口", "Evaluate return → source Present entry"));
            draw(RenderStage::SourcePresent, tr("源 Present 入口 → 返回（含录制、提交与节流）", "Source Present entry → return (incl. recording, submit and pacing)"));
            draw(RenderStage::ReturnToReturn, tr("源帧总间隔（不另加）", "Source-frame interval (total, not additive)"));
            ImGui::EndTable();
        }
        MenuText::TextDisabled("%s", tr("只关联同一线程、两次源 Present 之间唯一一次成功的 SR 求值；不等同于 Reflex。",
                                        "Joins one successful SR evaluation on the same thread between source Presents; not Reflex."));
    }
    MenuText::TextDisabled("%s", tr("CPU 端经过时间；不含独立 GPU 计时。“其中”行不相加。",
                                    "CPU wall time; no GPU timings. Do not add included rows."));
    const auto mod = State::Instance().swapchainApi == DX12 && zzmi::requested.load(std::memory_order_relaxed)
        ? PipelineTiming::ReadStage(PipelineTiming::Stage::ModCpu) : PipelineTiming::StageSample {};
    const auto beforeSr = PipelineTiming::ReadStage(PipelineTiming::Stage::BeforeSrCpu);
    const auto beforeSrWait = PipelineTiming::ReadBlock(PipelineTiming::BlockSource::BeforeSrWait);
    if (mod.fresh || beforeSr.fresh || beforeSrWait.fresh)
    {
        const auto readAt = GetTickCount64();
        MenuText::TextDisabled("%s", tr("独立近期样本（不与上表对齐）", "Separate recent samples (not joined to the table)"));
        if (mod.fresh && readAt >= mod.updatedTickMs)
            MenuText::Text(tr("ZZMI CPU %.2f ms（跨线程经过时间之和，%llu ms 前）",
                              "ZZMI CPU %.2f ms (sum of elapsed times across threads, %llu ms ago)"),
                           mod.lastMs, readAt - mod.updatedTickMs);
        if (beforeSr.fresh && readAt >= beforeSr.updatedTickMs)
            MenuText::Text(tr("BeforeSR CPU 整次调用 %.2f ms（%llu ms 前）",
                              "BeforeSR CPU full call %.2f ms (%llu ms ago)"),
                           beforeSr.lastMs, readAt - beforeSr.updatedTickMs);
        if (beforeSrWait.fresh && readAt >= beforeSrWait.updatedTickMs)
            MenuText::Text(tr("BeforeSR CPU 围栏等待 %.2f ms（独立，%llu ms 前）",
                              "BeforeSR CPU fence wait %.2f ms (independent, %llu ms ago)"),
                           beforeSrWait.lastMs, readAt - beforeSrWait.updatedTickMs);
        if (beforeSr.fresh && beforeSrWait.fresh)
            MenuText::TextDisabled("%s", tr("整次调用与围栏等待可能重叠，不相加。",
                                            "Full call and fence wait may overlap; do not add."));
    }
}

static void RenderOverlayTimingBars(float maxWidth, double sourceFrameMs, const OverlayTimingReport& report, bool nrEnabled,
                                    const OverlayGpuDuration& nrDuration, const OverlayPipelineBreakdown& pipe)
{
    const bool en = NextgenUi::English();
    const auto tr = [en](const char* cn, const char* eng) { return en ? eng : cn; };
    using OverlayTimingLayout::ReportSpan;
    const auto span = [](const std::optional<TimingEntry>& entry) -> std::optional<ReportSpan> {
        return entry ? std::optional(ReportSpan{entry->position, entry->length}) : std::nullopt;
    };
    const auto ema = [](const PipelineTiming::StageSample& sample) -> std::optional<double> {
        return sample.fresh ? std::optional(sample.emaMs) : std::nullopt;
    };
    const auto validDuration = [](const std::optional<double>& sample) -> std::optional<double> {
        return sample && std::isfinite(*sample) && *sample >= 0.0 ? sample : std::nullopt;
    };

    const auto& filterSample = pipe.filterGpu.sample;
    const bool driverReport = report.rangeMs > 0.0 && !report.markerOnly;
    const auto srReportMs = driverReport ? validDuration(report.bridgeGpuMs) : std::nullopt;
    const auto nrReportMs = driverReport ? validDuration(report.nrGpuMs) : std::nullopt;
    const auto nrMs = nrReportMs ? nrReportMs : nrDuration.milliseconds ? nrDuration.milliseconds : ema(pipe.nrGpu);
    const char* average = tr("平滑", "EMA");
    const char* recent = tr("近期", "recent");
    const char* reportLabel = tr("报告", "report");
    enum Stage : size_t { Sim, Submit, Present, Driver, BeforeGpu, OsQueue, GpuRender, GpuActive, Mod, ReShade, Sr, Nr, Reconstruction, StageCount };
    struct RowStyle { const char* label; ImVec4 color; const char* durationSource = nullptr; };
    const std::array<RowStyle, StageCount> styles {{
        { tr("模拟", "Sim"), { 0.768f, 0.169f, 0.169f, 1.0f } },
        { tr("渲染提交", "Submit"), { 0.235f, 0.705f, 0.294f, 1.0f } },
        { tr("呈现", "Present"), { 1.0f, 0.88f, 0.098f, 1.0f } },
        { tr("驱动", "Driver"), { 0.263f, 0.388f, 0.847f, 1.0f } },
        { tr("GPU 前时间", "Before GPU"), { 0.85f, 0.56f, 0.19f, 1.0f } },
        { tr("渲染队列", "RenderQueue"), { 0.76f, 0.50f, 0.18f, 1.0f } },
        { tr("GPU 渲染", "GPU Render"), { 0.569f, 0.117f, 0.705f, 1.0f } },
        { tr("GPU 活跃时间", "GPU Active"), { 0.569f, 0.117f, 0.705f, 1.0f }, reportLabel },
        { "MOD GPU", { 0.24f, 0.80f, 0.90f, 1.0f }, average },
        { tr("ReShade 超分前", "ReShade BeforeSR"), { 0.92f, 0.45f, 0.78f, 1.0f }, recent },
        { "SR GPU", { 0.38f, 0.62f, 1.0f, 1.0f }, srReportMs ? reportLabel : average },
        { "NR GPU", { 0.38f, 0.82f, 0.44f, 1.0f }, nrReportMs ? reportLabel : nrDuration.milliseconds ? recent : average },
        { tr("NR 重构 GPU", "NR reconstruction GPU"), { 0.20f, 0.88f, 0.69f, 1.0f }, recent },
    }};
    std::array<OverlayTimingLayout::Sample, StageCount> samples {};
    samples[Sim].sameReport = span(report.simulation);
    samples[Submit].sameReport = span(report.renderSubmit);
    samples[Present].sameReport = span(report.present);
    if (driverReport)
    {
        samples[Driver].sameReport = span(report.driver);
        samples[BeforeGpu].sameReport = span(report.beforeGpu);
        samples[OsQueue].sameReport = span(report.osQueue);
        samples[GpuRender].sameReport = span(report.gpuRender);
    }
    samples[Mod].durationMs = ema(pipe.modGpu);
    if (filterSample)
        samples[ReShade].durationMs = filterSample->milliseconds;
    samples[Sr] = { driverReport ? span(report.bridgeGpu) : std::nullopt, srReportMs ? srReportMs : ema(pipe.srGpu) };
    if (nrEnabled)
        samples[Nr] = { driverReport ? span(report.nrGpu) : std::nullopt, nrMs };

    if (!samples[Sim].sameReport)
    {
        const auto source = FGHooks::ReadDlssgSourceSimulation();
        if (source.frame && source.device && source.simulationStart && source.simulationStart < source.simulationEnd &&
            source.simulationEnd <= source.presentStart && source.presentStart < source.presentEnd)
            samples[Sim].durationMs = PipelineTiming::QpcDeltaMs(source.simulationStart, source.simulationEnd);
    }
    const auto* config = Config::Instance();
    static const auto game = GameRouting::IdentifyExecutable(Util::ExePath().native());
    const bool showReconstruction = game == GameRouting::Identity::ZenlessZoneZero && nrEnabled &&
        State::Instance().swapchainApi == API::DX12 && config->DlssNrFinishedPicture.value_or_default() &&
        config->DlssNrReconstruction.value_or_default();
    if (showReconstruction)
        samples[Reconstruction].durationMs = nrDuration.reconstructionMs;
    const bool beforeSr = nrEnabled && !DlssNr::UsesSourceOutput() && (config->DlssNrRunBeforeSr.value_or_default() ||
        (config->DlssNrFinishedPicture.value_or_default() && config->DlssNrDeferredDlss.value_or_default()));
    auto layout = OverlayTimingLayout::Build(report.rangeMs, samples);
    const auto scale = OverlayTimingLayout::PlaceEstimates(layout, report.rangeMs > 0.0 ? report.rangeMs : sourceFrameMs,
        GpuRender, std::array<size_t, 5>{Mod, ReShade, beforeSr ? Nr : Sr, beforeSr ? Sr : Nr, Reconstruction}, Sim);
    std::array<const OverlayTimingLayout::IntervalRow*, StageCount> byStage {};
    for (size_t index = 0; index < layout.intervalCount; ++index)
    {
        const auto& row = layout.intervals[index];
        if (row.index < StageCount)
            byStage[row.index] = &row;
    }
    static bool seenCpuStages = false;
    seenCpuStages |= byStage[Sim] || byStage[Submit] || byStage[Present];
    const auto gpuActiveMs = driverReport ? validDuration(report.gpuActiveMs) : std::nullopt;
    OverlayTimingPlot plot { scale > 0.0 ? scale : 1.0, maxWidth };
    // Reserve typical two-digit duration width so row columns do not jump horizontally across 10 ms.
    plot.Measure(styles[BeforeGpu].label, 99.9);
    for (size_t index = 0; index < layout.intervalCount; ++index)
    {
        const auto& row = layout.intervals[index];
        plot.Measure(styles[row.index].label, row.endMs - row.beginMs);
    }
    if (!byStage[BeforeGpu])
        plot.Measure(styles[BeforeGpu].label, std::nullopt);
    if (seenCpuStages)
    {
        for (const Stage stage : {Sim, Submit, Present})
            if (!byStage[stage])
                plot.Measure(styles[stage].label, std::nullopt);
    }
    if (!byStage[ReShade])
        plot.Measure(styles[ReShade].label, std::nullopt);
    if (nrEnabled && !byStage[Nr])
        plot.Measure(styles[Nr].label, std::nullopt);
    if (showReconstruction && !byStage[Reconstruction])
        plot.Measure(styles[Reconstruction].label, std::nullopt);
    if (!byStage[GpuRender])
        plot.Measure(styles[GpuRender].label, std::nullopt);
    if (gpuActiveMs)
        plot.Measure(styles[GpuActive].label, gpuActiveMs);

    const auto drawInterval = [&](const OverlayTimingLayout::IntervalRow& row) {
        const auto& style = styles[row.index];
        plot.Draw(style.label, style.color, row.endMs - row.beginMs, &row);
        if (MenuText::ItemHelpHovered() && ImGui::BeginTooltip())
        {
            MenuText::Text(row.estimated ? tr("估算位置 %.2f–%.2f ms", "Estimated position: %.2f–%.2f ms") :
                tr("报告内 %.2f–%.2f ms", "%.2f–%.2f ms in report"), row.beginMs, row.endMs);
            if (row.estimated)
                MenuText::Text("%s: %s", tr("耗时来源", "Duration source"), style.durationSource ? style.durationSource : "CPU QPC");
            if (row.index == ReShade && filterSample)
                MenuText::Text(tr("输入记录 %llu，%llu 毫秒前开始采样", "Input record %llu, sampled %llu ms ago"),
                    filterSample->frame, filterSample->ageMs);
            if (row.index == OsQueue)
                MenuText::Text("%s", tr("驱动报告的操作系统渲染队列；可与 GPU 渲染重叠，耗时不能相加。",
                    "OS render queue from the driver report; may overlap GPU Render. Do not add the durations."));
            ImGui::EndTooltip();
        }
    };

    const auto drawStageOrPlaceholder = [&](Stage stage, bool showPlaceholder, const char* emptyTip = nullptr) {
        if (const auto* row = byStage[stage])
        {
            drawInterval(*row);
            return;
        }
        if (!showPlaceholder)
            return;
        plot.Draw(styles[stage].label, styles[stage].color, std::nullopt);
        if (emptyTip && MenuText::ItemHelpHovered() && ImGui::BeginTooltip())
        {
            MenuText::TextUnformatted(emptyTip);
            ImGui::EndTooltip();
        }
    };

    drawStageOrPlaceholder(BeforeGpu, true);
    const std::array<Stage, 10> middleOrder {
        Sim, Submit, Present, Driver, OsQueue, Mod, ReShade,
        beforeSr ? Nr : Sr, beforeSr ? Sr : Nr, Reconstruction
    };
    const bool filterNotExecuted = pipe.filterGpu.attempt == HoYoShade::Diagnostics::FilterAttempt::NotExecuted;
    const char* filterMissingTip = filterNotExecuted
        ? tr("ReShade 超分前：未执行（最近一次尝试未应用超分前滤镜，不代表其他 ReShade 阶段未运行）",
             "ReShade BeforeSR: not executed (latest attempt did not apply BeforeSR effects; other stages may still run)")
        : tr("ReShade 超分前：暂无最新 GPU 采样", "ReShade BeforeSR: no fresh GPU sample");
    for (const Stage stage : middleOrder)
    {
        if (stage == Sim || stage == Submit || stage == Present)
            drawStageOrPlaceholder(stage, seenCpuStages);
        else if (stage == ReShade)
            drawStageOrPlaceholder(ReShade, true, filterMissingTip);
        else if (stage == Nr)
            drawStageOrPlaceholder(Nr, nrEnabled);
        else if (stage == Reconstruction)
            drawStageOrPlaceholder(Reconstruction, showReconstruction);
        else
            drawStageOrPlaceholder(stage, false);
    }
    if (gpuActiveMs)
        plot.Draw(styles[GpuActive].label, styles[GpuActive].color, gpuActiveMs);
    drawStageOrPlaceholder(GpuRender, true);
}

void MenuCommon::RenderPerformanceOverlay(RenderMenuContext& ctx)
{
    RenderNrCompareTags();


    auto& state = ctx.state;
    auto config = ctx.config;
    auto& io = ctx.io;
    auto& currentFeature = ctx.currentFeature;
    auto& now = ctx.now;
    auto& frameTime = ctx.frameTime;
    auto& frameRate = ctx.frameRate;
    auto& menuResScale = ctx.menuResScale;
    auto& fpsScale = ctx.fpsScale;
    auto& averageFrameTime = ctx.averageFrameTime;
    auto& averageUpscalerFT = ctx.averageUpscalerFT;


    // If Fps overlay is visible
    if (config->ShowFps.value_or_default())
    {
        NextgenUi::OverlayStyleScope overlayStyle;
        bool stylePushed = false;

        const static auto defaultStyle = ImGuiStyle();

        // Rescale the fps overlay every frame because it shares style with the main menu
        if (config->FpsScale.has_value() && config->FpsScale.value() != menuResScale)
        {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, defaultStyle.WindowPadding * fpsScale);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, defaultStyle.FramePadding * fpsScale);
            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, defaultStyle.CellPadding * fpsScale);
            ImGui::PushStyleVar(ImGuiStyleVar_SeparatorTextPadding, defaultStyle.SeparatorTextPadding * fpsScale);

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, defaultStyle.ItemSpacing * fpsScale);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, defaultStyle.ItemInnerSpacing * fpsScale);
            ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, defaultStyle.IndentSpacing * fpsScale);

            stylePushed = true;
        }

        // Anchor this frame, including first use/context recreation. A cached
        // previous size/position can put the FPS window outside a resized output.
        const auto corner = config->FpsOverlayPosition.value_or_default();
        const bool right = corner == FpsOverlayPos_TopRight || corner == FpsOverlayPos_BottomRight;
        const bool bottom = corner == FpsOverlayPos_BottomLeft || corner == FpsOverlayPos_BottomRight;
        const float splashOffset = bottom && !config->DisableSplash.value_or_default() &&
            now > splashStart && now < splashLimit ? splashSize.y : 0.0f;
        ImGui::SetNextWindowPos(ImVec2(right ? io.DisplaySize.x : 0.0f,
            bottom ? (std::max)(0.0f, io.DisplaySize.y - splashOffset) : 0.0f),
            ImGuiCond_Always, ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));

        // Set overlay window properties
        ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));  // Transparent border
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0)); // Transparent frame background

        if (!config->OverlaysUseTheme.value_or_default())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, toneMapColor(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)));
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
        }

        ImGui::SetNextWindowBgAlpha(config->FpsOverlayAlpha.value_or_default()); // Transparent background

        if (!config->OverlaysUseTheme.value_or_default())
        {
            ImVec4 green(0.0f, 1.0f, 0.0f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_PlotLines, toneMapColor(green));
        }

        if (MenuText::Begin("性能叠加层", nullptr,
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDecoration |
                             ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoNav))
        {
            std::string api;
            if (MenuPrimaryGpu().usesDxvk && state.api == DX11)
            {
                if (state.swapchainInteropApi == SwapchainInteropApi::None)
                    api = "DXVK";
                else
                    api = "DXVK w/Dx12";
            }
            else if (MenuPrimaryGpu().usesVkd3dProton && state.api == DX12)
            {
                api = "VKD3D";
            }
            else
            {
                switch (state.swapchainApi)
                {
                case Vulkan:
                    api = state.swapchainInteropApi == SwapchainInteropApi::VkwDx12 ? "VLK w/DX12" : "VLK";
                    break;

                case DX11:
                    api = "D3D11";
                    break;

                case DX12:
                    if (state.swapchainInteropApi == SwapchainInteropApi::Dx11wDx12)
                        api = "D3D11 w/DX12";
                    else
                        api = "D3D12";

                    break;

                default:
                    switch (state.api)
                    {
                    case Vulkan:
                        api = "VLK";
                        break;

                    case DX11:
                        api = "D3D11";
                        break;

                    case DX12:
                        api = "D3D12";
                        break;

                    default:
                        api = "???";
                        break;
                    }

                    break;
                }
            }

            if (config->UseHQFont.value_or_default())
                PushMonoFontSize(std::round(fpsScale * fontSize));
            else
                ImGui::SetWindowFontScale(fpsScale);

            std::string firstLine = "";
            std::string secondLine = "";
            std::string thirdLine = "";

            std::string fgText;

            const int fakeFramesCount = DlssgInterpolationCount(state);
            auto formatFg = [&](std::string_view name, int maxFakeFrames)
            {
                if (fakeFramesCount > maxFakeFrames)
                    return MenuText::Format("（%s 不支持超过 %dx）", std::string(name), maxFakeFrames);

                else if (fakeFramesCount == 0)
                    return MenuText::Format("（%s 状态未知）", std::string(name));

                return std::format(" ({} x{})", name, fakeFramesCount + 1);
            };

            const FGNvngxReplacement activeNvngxFg = state.activeFgNvngx;
            if (activeNvngxFg == FGNvngxReplacement::Arturs)
            {
                fgText = formatFg("Enabler", Nvngx_FG::getMaxFakeFramesCount());
            }
            else if (activeNvngxFg == FGNvngxReplacement::Nukems)
            {
                fgText = formatFg("Nukems", Nvngx_FG::getMaxFakeFramesCount());
            }
            else if (activeNvngxFg == FGNvngxReplacement::FFX)
            {
                fgText = formatFg("FFX", Nvngx_FG::getMaxFakeFramesCount());
            }
            else if (activeNvngxFg == FGNvngxReplacement::Combo)
            {
                fgText = formatFg("Combo", Nvngx_FG::getMaxFakeFramesCount());
            }
            else if (state.activeFgOutput == FGOutput::DLSSG)
            {
                fgText = MenuText::Format("（DLSSG：%s）", FgRuntimeText(ctx.fgStatus));
            }
            else if (state.activeFgOutput != FGOutput::NoFG || state.externalFrameGeneration)
            {
                fgText = MenuText::Format("（FG：%s）", FgRuntimeText(ctx.fgStatus));
            }

            const auto overlayType = config->FpsOverlayType.value_or_default();
            const bool hasFeature = currentFeature && !currentFeature->IsFrozen();

            // Prepare Line 1
            std::string featurePart;
            std::string fpsPart;

            if (hasFeature)
            {
                const bool usesDx12CompatLayer = currentFeature->IsWithDx12();

                featurePart = StrFmt(" | %s -> %s %u.%u.%u%s", ApiUpscalerInputName(state.currentInputApiName).c_str(),
                                     currentFeature->ShortName().c_str(), currentFeature->Version().major,
                                     currentFeature->Version().minor, currentFeature->Version().patch,
                                     usesDx12CompatLayer ? " w/Dx12" : "");
            }


            if (ctx.usesSourceStatistics)
            {
                fpsPart=ctx.frameStatistics; // same immutable reading as footer
            }
            else if (!std::isfinite(frameRate) || frameRate <= 0.0)
            {
                fpsPart = "--";
            }
            else
            {
                switch (overlayType)
                {
                case FpsOverlay_JustFPS:
                    fpsPart = StrFmt("%6.1f ", frameRate);
                    break;

                case FpsOverlay_Simple:
                    fpsPart = StrFmt("FPS：%6.1f，%7.2f ms", frameRate, frameTime);
                    break;

                default:
                    fpsPart = std::isfinite(averageFrameTime) && averageFrameTime > 0.0f
                        ? StrFmt("FPS：%6.1f，平均：%6.1f", frameRate, 1000.0f / averageFrameTime)
                        : StrFmt("FPS：%6.1f", frameRate);
                    break;
                }
            }

            if (overlayType <= FpsOverlay_Simple)
                firstLine = fpsPart;
            else
                firstLine = StrFmt("%s | %s%s%s", api.c_str(), fpsPart.c_str(), fgText.c_str(), featurePart.c_str());

            double latestFrameTimeMs = 0.0;
            double latestUpscaleTimeMs = 0.0;
            {
                std::lock_guard<std::mutex> ftLock(state.frameTimeMutex);
                if (!state.frameTimes.empty()) latestFrameTimeMs = state.frameTimes.back();
                if (!state.upscaleTimes.empty()) latestUpscaleTimeMs = state.upscaleTimes.back();
            }

            // Prepare Line 2
            if (config->FpsOverlayType.value_or_default() >= FpsOverlay_Detailed)
            {
                if (config->FpsOverlayHorizontal.value_or_default())
                {
                    ImGui::SameLine(0.0f, 0.0f);
                    MenuText::Text(" | ");
                    ImGui::SameLine(0.0f, 0.0f);
                }
                else
                {
                    ImGui::Spacing();
                }

                secondLine = StrFmt("帧耗时：%7.2f ms，平均：%7.2f ms", latestFrameTimeMs, averageFrameTime);
            }

            // Prepare Line 3
            if (config->FpsOverlayType.value_or_default() >= FpsOverlay_Full)
            {
                if (ctx.usesBridgeSrTiming)
                {
                    if (ctx.srTiming.fresh)
                        thirdLine = StrFmt(NextgenUi::English() ? "DLSS SR GPU: %.2f ms (EMA %.2f ms)" :
                            "DLSS 超分 GPU：%.2f ms（平滑 %.2f ms）", ctx.srTiming.lastMs, ctx.srTiming.emaMs);
                    else
                        thirdLine = NextgenUi::English() ? "DLSS SR GPU: --" : "DLSS 超分 GPU：--";
                }
                else
                    thirdLine = StrFmt("超分耗时：%7.2f ms，平均：%7.2f ms", latestUpscaleTimeMs, averageUpscalerFT);
            }

            ImVec2 plotSize;
            if (config->FpsOverlayHorizontal.value_or_default())
            {
                plotSize = { fpsScale * 150, fpsScale * 16 };
            }
            else
            {
                // Find the widest text width
                auto firstSize = MenuText::CalcTextSize(firstLine.c_str());
                auto secondSize = MenuText::CalcTextSize(secondLine.c_str());
                auto thirdSize = MenuText::CalcTextSize(thirdLine.c_str());
                auto textWidth = 0.0f;

                if (firstSize.x > secondSize.x)
                    textWidth = firstSize.x > thirdSize.x ? firstSize.x : thirdSize.x;
                else
                    textWidth = secondSize.x > thirdSize.x ? secondSize.x : thirdSize.x;

                auto minWidth = fpsScale * 300.0f;
                auto plotWidth = textWidth < minWidth ? minWidth : textWidth;

                plotSize = { plotWidth, fpsScale * 30 };
            }

            // Draw the overlay
            MenuText::Text(firstLine.c_str());

            if (config->FpsOverlayType.value_or_default() >= FpsOverlay_Detailed)
            {
                if (config->FpsOverlayHorizontal.value_or_default())
                {
                    ImGui::SameLine(0.0f, 0.0f);
                    MenuText::Text(" | ");
                    ImGui::SameLine(0.0f, 0.0f);
                }
                else
                {
                    ImGui::Spacing();
                }

                MenuText::Text(secondLine.c_str());
            }

            if (config->FpsOverlayType.value_or_default() >= FpsOverlay_DetailedGraph)
            {
                if (config->FpsOverlayHorizontal.value_or_default())
                    ImGui::SameLine(0.0f, 0.0f);

                // Graph of frame times
                ImGui::PlotLines(
                    "##FrameTimeGraph",
                    [](void* rb, int idx) -> float { return static_cast<RingBuffer<float, plotWidth>*>(rb)->At(idx); },
                    &gFrameTimes, plotWidth, 0, nullptr, 0.0f, 66.6f, plotSize);
            }

            if (config->FpsOverlayType.value_or_default() >= FpsOverlay_Full)
            {
                if (config->FpsOverlayHorizontal.value_or_default())
                {
                    ImGui::SameLine(0.0f, 0.0f);
                    MenuText::Text(" | ");
                    ImGui::SameLine(0.0f, 0.0f);
                }
                else
                {
                    ImGui::Spacing();
                }

                MenuText::Text(thirdLine.c_str());
            }

            if (config->FpsOverlayType.value_or_default() >= FpsOverlay_FullGraph)
            {
                if (config->FpsOverlayHorizontal.value_or_default())
                    ImGui::SameLine(0.0f, 0.0f);

                // Graph of upscaler times
                if (ctx.usesBridgeSrTiming && bridgeSrHistory.Count() < 2)
                    ImGui::Dummy(plotSize);
                else if (ctx.usesBridgeSrTiming)
                    ImGui::PlotLines("##BridgeSrGpuGraph", [](void*, int idx) { return bridgeSrHistory.At(idx); },
                                     nullptr, bridgeSrHistory.Count(), 0, nullptr, 0.0f, 20.0f, plotSize);
                else
                    ImGui::PlotLines("##UpscalerFrameTimeGraph",
                        [](void* rb, int idx) -> float { return static_cast<RingBuffer<float, plotWidth>*>(rb)->At(idx); },
                        &gUpscalerTimes, plotWidth, 0, nullptr, 0.0f, 20.0f, plotSize);
            }

            if (config->FpsOverlayType.value_or_default() >= FpsOverlay_ReflexTimings)
            {
                if (state.swapchainApi == DX12 && zzmi::requested.load(std::memory_order_relaxed))
                {
                    const auto zzmiCpu = zzmi::ObserveCpuTiming();
                    if (zzmiCpu.frame)
                    {
                        using zzmi::CpuStage;
                        MenuText::Text("ZZMI CPU  %.2f ms / 源帧", zzmiCpu.ModMilliseconds());
                        if (MenuText::ItemHelpHovered() && ImGui::BeginTooltip())
                        {
                            MenuText::Text("源帧 %llu，各线程的 CPU 端经过时间之和", zzmiCpu.frame);
                            MenuText::Text("录制 %.2f ms   描述符 %.2f ms", zzmiCpu.At(CpuStage::Recording), zzmiCpu.At(CpuStage::Descriptors));
                            MenuText::Text("提交准备 %.2f ms   蒙皮锁等待 %.2f ms", zzmiCpu.At(CpuStage::PrepareSubmit), zzmiCpu.At(CpuStage::PlaybackLock));
                            MenuText::Text("退休信号 %.2f ms   呈现与衣柜 %.2f ms", zzmiCpu.At(CpuStage::Retirement),
                                zzmiCpu.At(CpuStage::SourcePresent) + zzmiCpu.At(CpuStage::Overlay));
                            MenuText::Text("原生 ExecuteCommandLists 单列 %.2f ms", zzmiCpu.At(CpuStage::Execute));
                            ImGui::EndTooltip();
                        }
                    }
                    else
                        MenuText::TextDisabled("ZZMI CPU  等待源帧采样");
                }
                constexpr auto delayBetweenPollsMs = 100;
                static auto previousPoll = 0.0;
                static OverlayGpuTimings gpuTimings {};
                const bool pollTimings = previousPoll <= 0.001 || now < previousPoll ||
                    previousPoll + delayBetweenPollsMs < now ||
                    gpuTimings.nrEnabled != config->DlssNrEnabled.value_or_default();
                if (pollTimings)
                {
                    gpuTimings.Capture(config->DlssNrEnabled.value_or_default(),
                        ctx.fgObservation.sourceFrame, state.reflexFrameId);
                    previousPoll = now;
                }

                const auto nrDuration = ReadOverlayGpuDuration(gpuTimings);
                auto pipeBreakdown = OverlayPipelineBreakdown::Capture(ctx.srTiming);
                const float maxWidth = config->FpsOverlayHorizontal.value_or_default()
                    ? fpsScale * 300.0f : plotSize.x;

                // Sticky anti-flicker display hold (up to 6.0s for batched Reflex reports / 3.0s for ReShade) prevents poll/batch gaps from blinking rows out.
                static decltype(pipeBreakdown.filterGpu.sample) heldFilterSample {};
                static double heldFilterSampleAt = 0.0;
                if (pipeBreakdown.filterGpu.attempt == HoYoShade::Diagnostics::FilterAttempt::NotExecuted)
                {
                    heldFilterSample.reset();
                }
                else if (pipeBreakdown.filterGpu.sample)
                {
                    heldFilterSample = pipeBreakdown.filterGpu.sample;
                    heldFilterSampleAt = now;
                }
                else if (heldFilterSample && now >= heldFilterSampleAt && (now - heldFilterSampleAt) <= 3000.0)
                {
                    pipeBreakdown.filterGpu.sample = heldFilterSample;
                }
                else
                {
                    heldFilterSample.reset();
                }

                const auto& liveReport = ReflexMonitor::Read();
                const auto isValidDriverReport = [](const ReflexHooks::TimingReportSnapshot& r) {
                    const auto& rng = r.timingData[TimingType::TimeRange];
                    return r.frameId != 0 && !r.markerOnly && rng && std::isfinite(rng->length) && rng->length > 0.0;
                };
                static ReflexHooks::TimingReportSnapshot heldDriverReport {};
                static double heldDriverReportAt = 0.0;
                if (isValidDriverReport(liveReport))
                {
                    heldDriverReport = liveReport;
                    heldDriverReportAt = now;
                }
                else if (!(heldDriverReport.frameId != 0 && now >= heldDriverReportAt && (now - heldDriverReportAt) <= 6000.0))
                {
                    heldDriverReport = {};
                }
                const auto& timingReport = isValidDriverReport(liveReport)
                    ? liveReport
                    : (heldDriverReport.frameId != 0 ? heldDriverReport : liveReport);
                const auto& timingData = timingReport.timingData;
                const auto& range = timingData[TimingType::TimeRange];
                const bool hasTimeline = timingReport.frameId != 0 && range &&
                    std::isfinite(range->length) && range->length > 0.0;
                const bool en = NextgenUi::English();
                if (const auto latency = hasTimeline ? ReflexMonitor::DriverLatencyMs(timingReport) : std::nullopt)
                {
                    MenuText::Text(en ? "Reflex latency: %.1f ms" : "Reflex 耗时：%.1f ms", *latency);
                    if (timingReport.simulation != ReflexMarkerTiming::Source::Application)
                        MenuText::ItemHelp(en ? "Simulation to GPU completion; the start point is estimated."
                            : "从模拟开始到 GPU 完成；起点为估算值。");
                }
#ifdef LOW_LATENCY_INPUTS
                static TimingData inputTiming {};
                if (pollTimings)
                {
                    inputTiming = {};
                    if (!InputCommon::get_timing_data(inputTiming))
                        inputTiming = {};
                }

                if ((!hasTimeline || timingReport.markerOnly) && inputTiming.timeRange &&
                    std::isfinite(inputTiming.timeRange->length) && inputTiming.timeRange->length > 0.0)
                {
                    RenderOverlayTimingBars(
                        maxWidth, averageFrameTime, { .rangeMs = inputTiming.timeRange->length / 1000.0, .markerOnly = true,
                            .simulation = inputTiming.simulation, .renderSubmit = inputTiming.renderSubmit,
                            .present = inputTiming.present },
                        gpuTimings.nrEnabled, nrDuration, pipeBreakdown);
                }
                else
#endif
                {
                    const double reportMs = hasTimeline ? range->length / 1000.0 : 0.0;

                    RenderOverlayTimingBars(
                        maxWidth, averageFrameTime, { .rangeMs = reportMs, .markerOnly = timingReport.markerOnly,
                            .simulation = timingData[TimingType::Simulation], .renderSubmit = timingData[TimingType::RenderSubmit],
                            .present = timingData[TimingType::Present], .driver = timingData[TimingType::Driver],
                            .beforeGpu = timingData[TimingType::BeforeGpu], .osQueue = timingData[TimingType::OsRenderQueue],
                            .gpuRender = timingData[TimingType::GpuRender], .bridgeGpu = timingReport.bridgeGpu, .nrGpu = timingReport.nrGpu,
                            .bridgeGpuMs = timingReport.bridgeGpuMs, .nrGpuMs = timingReport.nrGpuMs,
                            .gpuActiveMs = timingReport.gpuActiveRenderTimeUs
                                ? std::optional(static_cast<double>(*timingReport.gpuActiveRenderTimeUs) / 1000.0) : std::nullopt },
                        gpuTimings.nrEnabled, nrDuration, pipeBreakdown);
                }
                if (pipeBreakdown.activeBlocks > 0)
                {
                    const auto alertColor = pipeBreakdown.worstBlockMs >= 4.0
                        ? ImVec4(1.0f, 0.35f, 0.35f, 1.0f)
                        : ImVec4(1.0f, 0.78f, 0.28f, 1.0f);
                    MenuText::TextColored(alertColor, en
                        ? "CPU Block: %s %.2fms"
                        : "CPU 阻断: %s %.2fms",
                        PipelineTiming::BlockSourceName(pipeBreakdown.worstBlockSource, en),
                        pipeBreakdown.worstBlockMs);
                    if (MenuText::ItemHelpHovered() && ImGui::BeginTooltip())
                    {
                        for (unsigned i = 0; i < PipelineTiming::BlockSourceCount; ++i)
                        {
                            const auto src = static_cast<PipelineTiming::BlockSource>(i);
                            const auto b = PipelineTiming::ReadBlock(src);
                            if (b.count > 0)
                                MenuText::Text("%s: last %.2fms | peak %.2fms | n=%llu",
                                    PipelineTiming::BlockSourceName(src, en), b.lastMs, b.peakMs, b.count);
                        }
                        ImGui::EndTooltip();
                    }
                }
                const int shortcut = config->FpsShortcutKey.value_or_default();
                if (shortcut == UnboundKey)
                {
                    MenuText::TextDisabled("%s", en ? "No close shortcut is bound" : "未绑定关闭快捷键");
                }
                else
                {
                    static thread_local int cachedKey = UnboundKey;
                    static thread_local std::string keyName;
                    if (cachedKey != shortcut)
                    {
                        keyName = shortcut == VK_PRIOR ? "PageUp" : Keybind::KeyNameFromVirtualKeyCode(static_cast<USHORT>(shortcut));
                        cachedKey = shortcut;
                    }
                    MenuText::TextDisabled(en ? "Press %s to close this page" : "按 %s 关闭此页面", keyName.c_str());
                }
            }
            if (config->FpsOverlayCpuLatency.value_or_default())
                RenderOverlaySourceCpuLatency();
        }

        // Restore the style
        if (!config->OverlaysUseTheme.value_or_default())
            ImGui::PopStyleColor(5);
        else
            ImGui::PopStyleColor(2);

        if (config->UseHQFont.value_or_default())
            ImGui::PopFontSize();

        ImGui::End();

        if (stylePushed)
            ImGui::PopStyleVar(7);

    }
}

// Which upscaler files and hooks were found: for troubleshooting a game whose upscaler call does not arrive. Drawn
// inside a tooltip, by the header's lines (here and DlssNr::RenderHeaderBanner's offer).
static void UpscalerFileChecks()
{
    const auto& state = State::Instance();
    const auto& primaryGpu = MenuPrimaryGpu();

    if (primaryGpu.dlssCapable)
    {
        MenuText::Text("nvngx_dlss : %s", state.NVNGX_DLSS_Path.has_value() ? "存在" : "不存在");
        ImGui::SameLine(0.0f, 16.0f);
        MenuText::Text("nvngx_dlssd : %s", state.NVNGX_DLSSD_Path.has_value() ? "存在" : "不存在");
    }
    else
    {
        MenuText::Text("nvngx.dll: %s", state.nvngxExists ? "存在" : "不存在");
        ImGui::SameLine(0.0f, 16.0f);
        MenuText::Text("nvngx 替代模块：%s", state.nvngxReplacement.has_value() ? "存在" : "不存在");
    }

    MenuText::Text("libxess: %s", (state.libxessExists || XeSSProxy::Module() != nullptr) ? "存在" : "不存在");

    MenuText::Text("FSR 钩子：%s", state.fsrHooks ? "存在" : "不存在");
    ImGui::SameLine(0.0f, 16.0f);
    MenuText::Text("FSR 3.1: %s", FfxApiProxy::Dx12Module() != nullptr ? "存在" : "不存在");
    ImGui::SameLine(0.0f, 16.0f);
    MenuText::Text("FSR 3.1 SR: %s", FfxApiProxy::Dx12Module_SR() != nullptr ? "存在" : "不存在");
    ImGui::SameLine(0.0f, 16.0f);
    MenuText::Text("FSR 3.1 FG: %s", FfxApiProxy::Dx12Module_FG() != nullptr ? "存在" : "不存在");
}

void MenuCommon::RenderMainMenuHeaderMessages(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& currentFeature = ctx.currentFeature;
    auto& menuResScale = ctx.menuResScale;
    auto& currentVersionText = ctx.currentVersionText;
    auto& primaryGpu = *ctx.primaryGpu;

    if (!_showHudlessWindow && !ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow))
        ImGui::SetWindowFocus();

    if (config->MenuScale.has_value())
    {
        _selectedScale = ((int) (menuResScale * 10.0f)) - 4;
    }
    else
    {
        _selectedScale = 0;
    }

    // Upscaler state is one line in every case, so the panes below never move when it changes.
    const bool upscalerFiles = state.nvngxExists || state.nvngxReplacement.has_value() ||
                               state.NVNGX_DLSS_Path.has_value() || NVNGXProxy::NVNGXModule() != nullptr ||
                               state.fsrHooks || state.libxessExists || XeSSProxy::Module() != nullptr;

    std::vector<std::string> upscalers;

    if (state.fsrHooks)
        upscalers.push_back("FSR");

    if (state.nvngxExists || state.nvngxReplacement.has_value() || state.NVNGX_DLSS_Path.has_value() ||
        NVNGXProxy::NVNGXModule() != nullptr || primaryGpu.dlssCapable)
        upscalers.push_back("DLSS");

    if (state.libxessExists || XeSSProxy::Module() != nullptr)
        upscalers.push_back("XeSS");

    auto joined = upscalers | std::views::join_with(std::string { " or " });

    std::string joinedUpscalers(joined.begin(), joined.end());

    // Optical F5Low's lines (the native modes, menu/HeaderBanner.h) come first; the rule leaves a game's own feature,
    // and the cases with no offer to make, to the lines below.
    const bool f5lowLine = DlssNr::RenderHeaderBanner(
        config,
        currentFeature == nullptr || !currentFeature->IsInited() ? HeaderBanner::Feature::None
        : native::IsVirtualUpscalerFeature(currentFeature)       ? HeaderBanner::Feature::F5Low
        : currentFeature->IsFrozen()                           ? HeaderBanner::Feature::Frozen
                                                                 : HeaderBanner::Feature::Game,
        upscalerFiles, joinedUpscalers, currentFeature != nullptr ? currentFeature->Name() : std::string(),
        toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)), UpscalerFileChecks);

    if (f5lowLine)
    {
        // Drawn by DlssNr::RenderHeaderBanner.
    }
    else if (currentFeature == nullptr || !currentFeature->IsInited())
    {
        if (upscalerFiles)
        {
            MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)),
                               "F6 尚未接入游戏超分调用。已启用 %s 时请检查输入接入；菜单或加载画面可能暂停调用。",
                               joinedUpscalers.c_str());
            // Troubleshooting reads remain lazy, while hovering the status text.
            if (MenuText::ItemHelpHovered() && ImGui::BeginTooltip())
            {
                MenuText::TextUnformatted("超分功能在菜单中不一定运行。");
                ImGui::Spacing();

                UpscalerFileChecks();

                ImGui::EndTooltip();
            }
        }
        else
        {
            MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.4f, 0.35f, 1.f)),
                               "F6 尚未检测到可用的超分输入，游戏加载期间也可能尚未接入。");
        }
    }
    else if (currentFeature->IsFrozen())
    {
        MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)),
                           "%s 已启用，但游戏尚未使用，请进入游戏场景。",
                           currentFeature->Name().c_str());
    }
}

namespace
{
const char* MiText(const char* chinese, const char* english)
{
    return NextgenUi::English() ? english : chinese;
}

enum class MiModPickerMode { Ini, Folder, AppendFolder, ScanRoot };

std::optional<gimi::runtime::Selection> PickMiMod(MiModPickerMode mode, gimi::runtime::Game game,
    std::optional<gimi::HostGraphicsApi> api, gimi::runtime::Selection draft)
{
    const COMDLG_FILTERSPEC type { L"MOD INI", L"*.ini" };
    const auto tick = GetTickCount64();
    const auto selected = NativeFilePicker::Open(std::filesystem::u8path(draft.scanRoot.empty() ? draft.modsRoot : draft.scanRoot), &type,
                                                  mode != MiModPickerMode::Ini);
    LOG_INFO("MI mod picker: pid={} worker={} dialog_ms={} selected={}",
             GetCurrentProcessId(), GetCurrentThreadId(), GetTickCount64() - tick, selected.has_value());
    if (!selected) return std::nullopt;
    const auto path = gimi::PathUtf8(*selected);
    if (mode == MiModPickerMode::ScanRoot)
    {
        if (!gimi::IsExternalModRoot(selected->lexically_normal()))
            throw std::runtime_error("Choose a Mods directory, outside the manager's Core or installation root.");
        gimi::runtime::Selection source;
        source.scanRoot = path;
        return source;
    }
    if (mode == MiModPickerMode::AppendFolder && !gimi::Trim(draft.ini).empty()) draft.ini += '|' + path;
    else draft.ini = path;
    if (api && draft.bundledHost.empty()) gimi::RepairSelectionPaths(draft, game, *api);
    return draft;
}

enum class MiRoute { Pending, Dx11, Dx11Interop, Dx12, Vulkan, VulkanInterop };

MiRoute MiSourceRoute(const State& state)
{
    if (state.swapchainInteropApi == SwapchainInteropApi::VkwDx12 || VkPresentBridge::OutputActive()) return MiRoute::VulkanInterop;
    if (state.swapchainInteropApi == SwapchainInteropApi::Dx11wDx12) return MiRoute::Dx11Interop;
    switch (state.swapchainApi)
    {
    case DX11: return MiRoute::Dx11;
    case DX12: return MiRoute::Dx12;
    case Vulkan: return MiRoute::Vulkan;
    default: return MiRoute::Pending;
    }
}

void RenderZzmiInspector(MiRoute route, bool enabled)
{
    const char* source = nullptr;
    switch (route)
    {
    case MiRoute::Dx12: source = MiText("原生 DX12", "Native DX12"); break;
    case MiRoute::Dx11: source = "DX11"; break;
    case MiRoute::Dx11Interop: source = "DX11 → DX12"; break;
    case MiRoute::Vulkan: source = "Vulkan"; break;
    case MiRoute::VulkanInterop: source = "Vulkan → DX12"; break;
    default: source = MiText("待识别", "Not identified yet"); break;
    }
    MenuText::Text(MiText("绝区零绘制来源：%s", "ZZZ draw source: %s"), source);
    if (!ImGui::TreeNode(MiText("查找原生部件身份###zzmi.capture", "Inspect native draw identities###zzmi.capture"))) return;
    if (route != MiRoute::Dx12)
    {
        MenuText::TextWrapped("%s", route == MiRoute::Pending ? MiText("等待游戏源交换链。", "Waiting for the game swapchain.") :
            MiText("当前不是原生 DX12 绘制，无法采样。", "Capture unavailable: the game is not drawing in native DX12."));
        ImGui::TreePop();
        return;
    }

    static unsigned countFilter = 0;
    MenuText::InputScalar(MiText("索引数量（0 为全部）", "Index count (0 = all)"), ImGuiDataType_U32, &countFilter);
    const auto report = zzmi::ObserveCapture();
    const bool busy = report.phase == zzmi::CapturePhase::Pending || report.phase == zzmi::CapturePhase::Recording;
    ImGui::BeginDisabled(!enabled || busy);
    if (MenuText::Button(MiText("记录一个源帧###zzmi.arm", "Record one source interval###zzmi.arm"))) zzmi::RequestCapture(countFilter);
    ImGui::EndDisabled();
    if (!enabled) MenuText::TextWrapped("%s", MiText("MI 未启用；不需要先选择 MOD。", "MI is off; no MOD selection is required."));
    else if (busy) MenuText::TextWrapped("%s", MiText("等待相邻两次真实源 Present。", "Waiting for consecutive source Presents."));
    else if (report.phase == zzmi::CapturePhase::Unavailable)
        MenuText::TextWrapped("%s", MiText("设备已切换或录制覆盖不足，请重新记录。", "Device changed or recording coverage unavailable; capture again."));
    else if (report.phase == zzmi::CapturePhase::Complete)
    {
        MenuText::Text(MiText("已记录 %u 组；未知视图 %llu 次；超出表容量 %llu 次", "%u groups; %llu unknown views; %llu calls beyond capacity"),
            report.size, report.unknownViews, report.overflowCalls);
        for (unsigned index = 0; index < report.size; ++index)
        {
            const auto& entry = report.entries[index];
            const auto& draw = entry.draw;
            MenuText::Text("%08X  first=%u  count=%u  base=%d  R%u  x%llu%s", draw.hash, draw.first, draw.count,
                draw.base, draw.format == DXGI_FORMAT_R32_UINT ? 32u : 16u, entry.calls,
                draw.ambiguous ? MiText("（同规格歧义，不替换）", " (ambiguous, not replaceable)") :
                draw.placed ? MiText("（堆内缓冲，不替换网格）", " (placed buffer, no mesh replacement)") : "");
            if (ImGui::IsItemHovered() && ImGui::BeginTooltip())
            {
                for (unsigned slot = 0; slot < draw.strides.size(); ++slot)
                    if (draw.known & (1u << slot)) MenuText::Text("vb%u stride=%u", slot, draw.strides[slot]);
                ImGui::EndTooltip();
            }
            bool hidden = report.hiddenRow == index;
            ImGui::PushID(static_cast<int>(index));
            ImGui::SameLine(); ImGui::BeginDisabled(!enabled || (!entry.canHide && !hidden));
            if (MenuText::Checkbox(MiText("临时隐藏此组###zzmi.hide", "Temporarily hide this group###zzmi.hide"), &hidden) &&
                zzmi::SetDrawHidden(report.sequence, index, hidden))
                LOG_INFO("ZZMI preview: pid={} sample={} row={} hash={:08X} first={} count={} hidden={} priorSkipped={}",
                         GetCurrentProcessId(), report.sequence, index, draw.hash, draw.first, draw.count, hidden, hidden ? 0 : report.hiddenCalls);
            ImGui::EndDisabled();
            bool ranges = report.rangeRow == index;
            if (ranges || zzmi::HasOriginalRanges(draw))
            {
                ImGui::BeginDisabled(!enabled || (!entry.canHide && !ranges));
                if (MenuText::Checkbox(MiText("对这个缓冲应用包内饰件开关###zzmi.ranges", "Apply package part switches to this buffer###zzmi.ranges"), &ranges) &&
                    zzmi::SetOriginalRanges(report.sequence, index, ranges))
                    LOG_INFO("ZZMI original ranges: pid={} sample={} row={} enabled={} priorCalls={}",
                             GetCurrentProcessId(), report.sequence, index, ranges, report.rangeCalls);
                ImGui::EndDisabled();
                if (ranges) MenuText::Text(MiText("原网格分段命中 %llu 次", "Original-range matches: %llu"), report.rangeCalls);
            }
            ImGui::PopID();
            if (report.hiddenRow == index)
                MenuText::TextWrapped(MiText("已跳过 %llu 次绘制录制；取消勾选即可恢复之后录制的绘制。", "%llu draw recordings skipped; uncheck to restore subsequent recordings."), report.hiddenCalls);
        }
        for (unsigned index = 0; index < report.missingSize; ++index)
        {
            const auto& entry = report.missing[index]; const auto& draw = entry.draw;
            MenuText::Text(MiText("未知 [%s] first=%u count=%u base=%d 视图=%u 字节 x%llu",
                                  "Unknown [%s] first=%u count=%u base=%d view=%u bytes x%llu"),
                           zzmi::ViewIssueName(draw.issue), draw.first, draw.count, draw.base, draw.viewBytes, entry.calls);
        }
    }
    ImGui::TreePop();
}
}

void MenuCommon::RenderGimiSettings(RenderMenuContext& ctx)
{
    auto config = ctx.config;
    static const auto game = gimi::runtime::GameFromExecutable(Util::ExePath().filename().wstring());
    if (game == gimi::runtime::Game::Unknown)
    {
        MenuText::TextWrapped("MI 面板适用于原神、崩坏：星穹铁道、绝区零和蓝色星原。");
        return;
    }
    const auto text = MiText;
    if (game == gimi::runtime::Game::AzurPromilia)
        MenuText::TextWrapped("%s", text("APMI：使用 F6 的 DX11 MOD 执行器；尚不支持 APMIv1 合并骨骼。",
            "APMI uses the F6 DX11 mod executor; APMIv1 merged skeletons are not supported yet."));
    const bool zenless = game == gimi::runtime::Game::ZenlessZoneZero;
    const auto route = MiSourceRoute(State::Instance());
    std::optional<gimi::HostGraphicsApi> hostApi;
    if (route == MiRoute::Dx11 || route == MiRoute::Dx11Interop) hostApi = gimi::HostGraphicsApi::Dx11;
    else if (route == MiRoute::Dx12 && zenless) hostApi = gimi::HostGraphicsApi::Dx12;
    const auto renderTexturePacks = [&] {
        if (MenuText::TreeNode(text("材质包（按需加载）###mi.texture.packs", "Texture packs (streaming)###mi.texture.packs")))
        {
            if (hostApi != gimi::HostGraphicsApi::Dx11)
                MenuText::TextWrapped("%s", text("独立贴图包需要 DX11 游戏输入。", "Standalone texture packs require a DX11 game source."));
            else
            {
                auto enabled = config->MiTexturesEnabled.value_or_default();
                auto storage = config->MiDirectStorage.value_or_default();
                auto paths = config->MiTexturePacks.value_or_default();
                static std::array<char, 4096> add{};
                static std::string error;
                std::vector<std::filesystem::path> packs;
                try { packs = mi::textures::ParsePackList(paths); }
                catch (const std::exception& failure) { error = failure.what(); }
                const auto apply = [&] {
                    paths.clear();
                    for (const auto& path : packs)
                    {
                        if (!paths.empty()) paths += '|';
                        paths += gimi::PathUtf8(path);
                    }
                    config->MiTexturePacks = paths;
                    config->MiTexturesEnabled = enabled;
                    config->MiDirectStorage = storage;
                    gimi::runtime::ConfigureTextures({paths, enabled, storage});
                };
                if (MenuText::Checkbox(text("启用材质包", "Enable texture packs"), &enabled)) apply();
                if (MenuText::Checkbox(text("试用 DirectStorage（失败自动用 DDS）", "Try DirectStorage (DDS fallback)"), &storage)) apply();
                MenuText::TextWrapped(text("拖动左侧手柄调整优先级（上方优先）；改完点底部「保存设置」。首次开启后，重进场景或重启才能识别之前已创建的纹理。",
                                           "Drag rows to reorder priority (higher rows win ties). Save Settings to keep the order. Re-enter the area or restart for textures created before capture."));
                std::vector<std::string> packLabels;
                std::vector<std::string> packPaths;
                packLabels.reserve(packs.size());
                packPaths.reserve(packs.size());
                for (const auto& pack : packs)
                {
                    const auto full = gimi::PathUtf8(pack);
                    const auto fname = gimi::PathUtf8(pack.filename());
                    packLabels.push_back(fname.empty() ? full : fname);
                    packPaths.push_back(full);
                }
                const auto reorder = NextgenWidgets::ReorderableItemList(
                    "##mi.texture.packs.list", "F6_MI_TEXPACK_MOVE",
                    packLabels, packPaths,
                    text("拖动调整优先级", "Drag to reorder priority"),
                    text("移除此材质包", "Remove this texture pack"));
                if (reorder.from >= 0 && reorder.to >= 0 && reorder.from != reorder.to &&
                    reorder.from < static_cast<int>(packs.size()) && reorder.to < static_cast<int>(packs.size()))
                {
                    auto moved = std::move(packs[static_cast<std::size_t>(reorder.from)]);
                    packs.erase(packs.begin() + reorder.from);
                    packs.insert(packs.begin() + reorder.to, std::move(moved));
                    apply();
                }
                else if (reorder.remove >= 0 && reorder.remove < static_cast<int>(packs.size()))
                {
                    packs.erase(packs.begin() + reorder.remove);
                    apply();
                }
                MenuText::InputText(text("材质包 INI 绝对路径", "Absolute texture pack INI path"), add.data(), add.size());
                if (MenuText::Button(text("添加材质包", "Add texture pack")))
                {
                    try
                    {
                        auto input = mi::textures::ParsePackList(add.data());
                        if (input.size() != 1 || packs.size() == mi::textures::MaxPacks ||
                            std::find(packs.begin(), packs.end(), input.front()) != packs.end()) throw std::runtime_error("Select one new texture pack INI");
                        packs.push_back(std::move(input.front())); apply(); add[0] = 0; error.clear();
                    }
                    catch (const std::exception& failure) { error = failure.what(); }
                }
                if (!error.empty()) ImGui::TextUnformatted(error.c_str());
                if (enabled)
                {
                    const auto stats = mi::textures::ReadStatistics();
                    ImGui::Text(text("映射 %u，缺件 %u，重叠 %u", "Mappings %u, missing %u, overlaps %u"),
                        stats.mappings, stats.missing, stats.shadowed);
                    ImGui::Text(text("已加载 %llu，GPU 解压 %llu，显存 %.1f MiB", "Loaded %llu, GPU-decompressed %llu, resident %.1f MiB"),
                        stats.uploaded, stats.gpuStorage, double(stats.residentBytes) / (1024.0 * 1024.0));
                    ImGui::TextWrapped("%s", stats.message.c_str());
                }
            }
            ImGui::TreePop();
        }
    };
    {
        // Keep the complete applied value separate from an unsubmitted editor draft.
        using gimi::runtime::ComponentError;
        struct Editor
        {
            gimi::runtime::Selection baseline, draft;
            std::string componentLines;
            std::filesystem::path catalogHost, catalogRoot;
            MiModPickerMode pickerMode = MiModPickerMode::Ini;
            std::string persistenceError;
            std::filesystem::path historyPath;
            std::vector<gimi::runtime::Selection> history;
            std::shared_ptr<const gimi::RocketCatalogScan> rocketScan;
            std::optional<gimi::runtime::Selection> catalogChoice;
            std::shared_ptr<mi::WorkLane::Task<gimi::ModSelectionAssessment>> assessmentTask;
            std::optional<gimi::ModSelectionAssessment> assessment;
            std::shared_ptr<mi::WorkLane::Task<bool>> coverTask;
            std::string coverStatus;
            std::string catalogError;
            MiModPicker picker;
            std::uint64_t draftRevision = 0;
            bool initialized = false, dirty = false, active = false;
            ComponentError error = ComponentError::None;
        };
        static Editor editor;
        const auto current = config->MiSelection();
        const auto resetAssessment = [&] {
            editor.assessmentTask.reset();
            editor.assessment.reset();
            editor.catalogError.clear();
        };
        const auto setDraft = [&](const gimi::runtime::Selection& choice) {
            ++editor.draftRevision;
            editor.draft = choice;
            editor.catalogChoice.reset();
            resetAssessment();
            editor.componentLines = choice.component;
            std::replace(editor.componentLines.begin(), editor.componentLines.end(), '|', '\n');
            editor.componentLines.reserve(8192);
            editor.catalogHost = std::filesystem::u8path(choice.hostRoot);
            editor.catalogRoot = gimi::SelectionCatalogRoot(game, choice);
            editor.initialized = true;
            editor.dirty = false;
            editor.active = false;
            editor.error = ComponentError::None;
        };
        const auto load = [&] { editor.baseline = current; setDraft(current); };
        if (!editor.initialized)
        {
            editor.historyPath = gimi::ProductSelectionPath(game, editor.persistenceError);
            if (!editor.historyPath.empty()) gimi::LoadSelections(editor.historyPath, editor.history, editor.persistenceError);
        }
        if (!editor.initialized) load();
        editor.baseline.enabled = current.enabled; // the enable toggle is independent of the path draft
        bool conflict = current != editor.baseline;
        if (conflict && !editor.dirty && !editor.active && !editor.catalogChoice) { load(); conflict = false; }

        bool enabled = current.enabled;
        const auto submit = [&](gimi::runtime::Selection applied) {
            enabled = applied.enabled;
            applied.bundledHost = current.bundledHost;
            applied.launchSource = current.launchSource;
            applied.launchScanRoot = current.launchScanRoot;
            if (!applied.bundledHost.empty())
            {
                applied.namespaceRoot.clear();
                applied.hostRoot.clear();
            }
            config->SetMiSelection(applied);
            gimi::SaveSelection(editor.historyPath, applied, editor.history, editor.persistenceError);
            gimi::runtime::Configure(applied, true);
            editor.baseline = applied;
            setDraft(applied);
        };
        if (MenuText::Checkbox(text("启用 MOD###启用所选单组件", "Enable MOD###启用所选单组件"), &enabled))
        {
            config->GimiEnabled = enabled;
            editor.baseline.enabled = enabled;
            // Toggling only uses the complete applied Config strings, never the draft.
            auto applied = current;
            applied.enabled = enabled;
            gimi::SaveSelection(editor.historyPath, applied, editor.history, editor.persistenceError);
            gimi::runtime::Configure(std::move(applied));
        }
        if (ImGui::IsItemHovered() && ImGui::BeginTooltip())
        {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 38.0f);
            ImGui::TextUnformatted(text("控制所选 MOD 入口。DX11 游戏重新开启后，可能需要重进场景或重启游戏。",
                                        "Controls selected MOD entries. After re-enabling in DX11, reload the scene or restart if needed."));
            if (hostApi)
            {
                ImGui::Separator();
                if (*hostApi == gimi::HostGraphicsApi::Dx12)
                {
                    const auto native = zzmi::Observe();
                    ImGui::Text("DX12: %s", native.message.empty() ? text("未启用", "Disabled") : native.message.c_str());
                    if (native.materialMisses)
                        MenuText::Text(text("材质绑定无法确认，保留原绘制：%llu", "Material binding unconfirmed; original draws kept: %llu"), native.materialMisses);
                    MenuText::Text(text("已处理绘制 %llu · 蒙皮替换 %llu · 队列 %llu / 完成 %llu",
                                        "Draws %llu · skinned %llu · submitted %llu / completed %llu"),
                        static_cast<unsigned long long>(native.recorded), static_cast<unsigned long long>(native.posedDraws),
                        static_cast<unsigned long long>(native.submitted), static_cast<unsigned long long>(native.completed));
                }
                else
                {
                    const auto mod = gimi::runtime::Observe();
                    const char* brief = !enabled ? text("已关闭", "Off")
                        : (mod.executed > 0 || mod.matched > 0) ? text("运行中", "Active")
                        : mod.message[0] ? text("就绪", "Ready")
                        : text("未选择", "No entry");
                    ImGui::Text("%s · %s %llu / %llu (%s %u, %s %u)", brief,
                                text("执行/匹配", "Exec/Match"),
                                static_cast<unsigned long long>(mod.executed),
                                static_cast<unsigned long long>(mod.matched),
                                text("退休中", "Retiring"), mod.pending,
                                text("隔离", "Quarantined"), mod.quarantined);
                    if (mod.apmiRasterSubmissions.has_value())
                        MenuText::Text(text("本次 APMI 会话：所选绘制提交 %llu 次（不含仅执行脚本）",
                                            "APMI session: selected raster submissions %llu (excludes script-only execution)"),
                            static_cast<unsigned long long>(*mod.apmiRasterSubmissions));
                    if (mod.message[0])
                        ImGui::TextUnformatted(mod.message);
                    if (mod.hostRoot[0])
                    {
                        ImGui::TextUnformatted(mod.hostRoot);
                        MenuText::Text(text("宿主设置：映射 %u，原工具来源 %u，未激活 %u",
                                            "Host settings: mapped %u, original-tool metadata %u, inactive %u"),
                            mod.hostNativeSettings, mod.hostSourceSettings, mod.hostInactiveSettings);
                    }
                }
            }
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }

        const auto catalogSource = current.bundledHost.empty() ? gimi::ModCatalogSource::Legacy :
            current.launchSource == "Rocket" ? gimi::ModCatalogSource::Rocket : gimi::ModCatalogSource::Xxmi;
        const auto refreshRocket = [&] {
            if (hostApi)
                editor.rocketScan = gimi::RocketCatalogScan::Start(game, *hostApi, editor.catalogHost, editor.catalogRoot, catalogSource);
        };
        if (hostApi && (!editor.rocketScan || !editor.rocketScan->Matches(game, *hostApi, editor.catalogHost, editor.catalogRoot, catalogSource)))
            refreshRocket();
        const auto* packages = (hostApi && editor.rocketScan) ? editor.rocketScan->Packages() : nullptr;
        if (editor.coverTask && editor.coverTask->Ready())
        {
            try
            {
                if (editor.coverTask->Take())
                {
                    MiPreviewCache::Clear();
                    editor.coverStatus = text("封面已更新。", "Mod cover updated.");
                }
            }
            catch (const std::exception& failure) { editor.coverStatus = failure.what(); }
            editor.coverTask.reset();
        }
        if (hostApi)
        {
            static ImGuiTextFilter rocketSearch;
            if (!packages)
            {
                ImGui::Spacing();
                ImGui::TextDisabled("%s", text("正在查找 MOD…", "Finding mods…"));
            }
            else
            {
                ImGui::Spacing();
                const float refreshW = ImGui::CalcTextSize(text("刷新", "Refresh")).x + ImGui::GetStyle().FramePadding.x * 2.5f;
                const float searchW = std::max(120.0f, ImGui::GetContentRegionAvail().x - refreshW - ImGui::GetStyle().ItemSpacing.x);
                NextgenWidgets::SearchBox("##mi.rocket.search", rocketSearch,
                                          text("搜索 MOD…", "Search MOD..."), searchW);
                ImGui::SameLine();
                if (MenuText::Button(text("刷新###mi.rocket.refresh", "Refresh###mi.rocket.refresh")))
                {
                    MiPreviewCache::Clear();
                    resetAssessment();
                    refreshRocket();
                }
                else if (editor.rocketScan->Failed())
                {
                    ImGui::TextDisabled("%s", text("MOD 扫描失败，请检查同目录的 F6Mod.asi。",
                                                    "Mod scan failed. Check the adjacent F6Mod.asi."));
                }
                else if (packages->empty())
                {
                    ImGui::TextDisabled("%s", text("扫描目录中没有可用 MOD", "No mods available in the scan folder"));
                }
                else
                {
                    ImGui::Spacing();
                    ImGui::BeginDisabled(conflict);
                    const float cardAreaMaxH = std::max(300.0f, ImGui::GetContentRegionAvail().y * 0.72f);
                    const gimi::RocketPackage* coverRequested = nullptr;
                    const auto* clicked = DrawMiRocketCards(*packages,
                        editor.catalogChoice ? *editor.catalogChoice : editor.baseline,
                        "###mi.rocket.cards", &rocketSearch, cardAreaMaxH,
                        editor.coverTask ? nullptr : text("设置 MOD 封面…", "Set mod cover…"), &coverRequested,
                        text("添加封面…###mi.cover.add", "Add cover…###mi.cover.add"));
                    ImGui::EndDisabled();
                    if (coverRequested)
                    {
                        static auto* worker = new mi::WorkLane;
                        editor.coverStatus.clear();
                        editor.coverTask = worker->Submit([package = std::filesystem::u8path(coverRequested->selection.ini)] {
                            const COMDLG_FILTERSPEC filter{L"Images", L"*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.gif"};
                            const auto folder = MiPreviewCache::detail::CustomCoverPath(package).parent_path();
                            const auto image = NativeFilePicker::Open(folder, &filter);
                            if (!image) return false;
                            MiPreviewCache::detail::SaveCustomCover(package, *image);
                            return true;
                        });
                        if (!editor.coverTask)
                            editor.coverStatus = text("无法打开封面选择器，请重试。", "Could not open the cover picker. Try again.");
                    }
                    if (clicked)
                    {
                        auto choice = editor.catalogChoice.value_or(editor.baseline);
                        if (!editor.catalogChoice && editor.catalogRoot != gimi::SelectionCatalogRoot(game, editor.baseline))
                        {
                            choice.ini.clear();
                            choice.hostRoot.clear();
                            choice.modsRoot.clear();
                            choice.libraries.clear();
                            choice.importRoot.clear();
                            choice.namespaceRoot.clear();
                            choice.bundledHost = current.bundledHost;
                            choice.launchSource = current.launchSource;
                            choice.launchScanRoot = current.launchScanRoot;
                        }
                        if (choice.scanRoot.empty() || (!editor.catalogChoice && editor.catalogRoot != gimi::SelectionCatalogRoot(game, editor.baseline)))
                            choice.scanRoot = clicked->selection.scanRoot;
                        if (const char* error = gimi::ToggleCatalogPackage(choice, *clicked)) editor.catalogError = error;
                        else
                        {
                            editor.catalogChoice = std::move(choice);
                            resetAssessment();
                        }
                    }
                }
            }
            const auto& choice = editor.catalogChoice ? *editor.catalogChoice : editor.baseline;
            const auto selected = gimi::ParsePackagePaths(choice.ini).size();
            if (selected || editor.catalogChoice)
            {
                MenuText::Text(text("已勾选 %zu 个 MOD", "%zu mods checked"), selected);
                ImGui::BeginDisabled(conflict || !selected || !choice.PackageMode() || bool(editor.assessmentTask));
                if (MenuText::Button(text("性能初筛###mi.catalog.assess", "Performance check###mi.catalog.assess")))
                {
                    static auto* worker = new mi::WorkLane;
                    resetAssessment();
                    editor.assessmentTask = worker->Submit([selectedGame = game, api = *hostApi, choice] {
                        return gimi::AssessModSelection(selectedGame, api, choice);
                    });
                    if (!editor.assessmentTask)
                        editor.catalogError = text("初筛暂忙，请重试。", "Performance check is busy. Try again.");
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(conflict || !selected);
                if (MenuText::Button(text("清空勾选###mi.catalog.clear", "Clear checks###mi.catalog.clear")))
                {
                    auto cleared = choice;
                    cleared.ini.clear();
                    cleared.component.clear();
                    cleared.entries.clear();
                    cleared.enabled = false;
                    editor.catalogChoice = std::move(cleared);
                    resetAssessment();
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(conflict || !editor.catalogChoice || bool(editor.assessmentTask) ||
                                     (editor.assessment && !editor.assessment->error.empty()));
                if (MenuText::Button(text("应用所选 MOD###mi.catalog.apply", "Apply checked mods###mi.catalog.apply")))
                    submit(*editor.catalogChoice);
                ImGui::EndDisabled();
            }
            if (editor.assessmentTask && editor.assessmentTask->Ready())
            {
                try { editor.assessment = editor.assessmentTask->Take(); }
                catch (const std::exception& failure) { editor.catalogError = failure.what(); }
                editor.assessmentTask.reset();
            }
            if (editor.assessmentTask) ImGui::TextDisabled("%s", text("正在初筛…", "Checking selected mods…"));
            if (editor.coverTask) ImGui::TextDisabled("%s", text("正在选择封面…", "Choosing a cover…"));
            if (!editor.coverStatus.empty()) ImGui::TextWrapped("%s", editor.coverStatus.c_str());
            if (editor.assessment)
            {
                const auto& result = *editor.assessment;
                if (!result.error.empty()) ImGui::TextWrapped("%s", result.error.c_str());
                else
                {
                    MenuText::Text(text("素材 %zu 个 · %.1f MiB（磁盘） · 缺失 %zu", "Assets %zu · %.1f MiB on disk · %zu missing"),
                        result.assetFiles, double(result.assetBytes) / (1024.0 * 1024.0), result.missingAssets);
                    MenuText::Text(text("绘制声明 %zu · 计算声明 %zu · 跨包共用哈希 %zu", "Draw commands %zu · compute commands %zu · shared hashes %zu"),
                        result.drawCommands, result.computeCommands, result.sharedHashes);
                    MenuText::TextWrapped("%s", text("静态统计包含核心，帧耗时和显存需在游戏里测量。",
                        "Static counts include the core. Frame time and VRAM require in-game measurement."));
                }
            }
            if (!editor.catalogError.empty()) ImGui::TextWrapped("%s", editor.catalogError.c_str());
        }
        else
        {
            ImGui::Spacing();
            MenuText::TextWrapped("%s", route == MiRoute::Pending
                ? text("等待游戏源交换链。", "Waiting for the game swapchain.")
                : text("当前游戏的 MI 没有此绘制 API 的执行器。", "MI has no executor for this game and graphics API."));
        }

        const auto browse = [&](MiModPickerMode mode) {
            auto draft = editor.draft;
            draft.component.clear();
            draft.entries.clear();
            if (editor.picker.Start(editor.draftRevision, hostApi, [mode, hostApi, draft = std::move(draft)]() mutable {
                    return PickMiMod(mode, game, hostApi, std::move(draft));
                }))
                editor.pickerMode = mode;
            else
                editor.persistenceError = text("无法启动 MOD 文件选择器，请重试。", "Could not start the MOD picker. Try again.");
        };
        const auto switchScanRoot = [&](const std::string& newScanRoot) {
            MiPreviewCache::Clear();
            resetAssessment();
            editor.catalogRoot = std::filesystem::u8path(newScanRoot);
            if (current.ini.empty())
            {
                auto persisted = current;
                persisted.scanRoot = newScanRoot;
                config->SetMiSelection(persisted);
                gimi::SaveSelection(editor.historyPath, persisted, editor.history, editor.persistenceError);
                editor.baseline.scanRoot = newScanRoot;
                editor.draft.scanRoot = newScanRoot;
            }
            refreshRocket();
        };
        ImGui::Spacing();
        ImGui::BeginDisabled(editor.picker.Pending() || conflict);
        if (MenuText::Button(text("选择扫描文件夹###mi.scan.folder", "Choose scan folder###mi.scan.folder")))
            browse(MiModPickerMode::ScanRoot);
        ImGui::EndDisabled();
        if (!editor.catalogRoot.empty())
            ImGui::TextWrapped("%s", gimi::PathUtf8(editor.catalogRoot).c_str());
        if (!current.bundledHost.empty() && gimi::PathUtf8(editor.catalogRoot) != current.launchScanRoot &&
            MenuText::Button(text("使用启动器扫描目录###mi.scan.reset", "Use launcher scan folder###mi.scan.reset")))
            switchScanRoot(current.launchScanRoot);
        const auto resize = [](ImGuiInputTextCallbackData* data) -> int {
            if (data->EventFlag == ImGuiInputTextFlags_CallbackResize)
            {
                auto& value = *static_cast<std::string*>(data->UserData);
                value.resize(static_cast<std::size_t>(data->BufTextLen));
                data->Buf = value.data();
            }
            return 0;
        };
        editor.active = false;
        const auto input = [&](const char* caption, const char* identity, std::string& value,
                               const char* help, bool multiline = false) {
            MenuText::TextUnformatted(caption);
            MenuText::ItemHelp(help);
            // Use the original field identity independently of its visible caption.
            const std::string label = std::string("###") + identity;
            const bool changed = multiline
                ? ImGui::InputTextMultiline(label.c_str(), value.data(), value.capacity() + 1,
                    ImVec2(-FLT_MIN, ImGui::GetTextLineHeightWithSpacing() * 6.0f + ImGui::GetStyle().FramePadding.y * 2),
                    ImGuiInputTextFlags_CallbackResize, resize, &value)
                : (ImGui::SetNextItemWidth(-FLT_MIN), ImGui::InputText(label.c_str(), value.data(), value.capacity() + 1,
                    ImGuiInputTextFlags_CallbackResize, resize, &value));
            editor.active |= ImGui::IsItemActive();
            MenuText::ItemHelp(help);
            if (changed) { ++editor.draftRevision; editor.dirty = true; editor.error = ComponentError::None; }
            return changed;
        };

        ImGui::Spacing();
        const ImGuiTreeNodeFlags manualFlags = (editor.dirty || conflict || editor.error != ComponentError::None)
            ? ImGuiTreeNodeFlags_DefaultOpen : 0;
        if (auto advCh = ScopedCollapsingHeader(text("高级与手动导入###gimi.manual", "Advanced & manual import###gimi.manual"), manualFlags);
            advCh.IsHeaderOpen())
        {
            ImGui::BeginDisabled(editor.picker.Pending() || conflict);
            if (MenuText::Button(text("选 MOD 文件夹##gimi.browse.folder", "Choose MOD folder##gimi.browse.folder"))) browse(MiModPickerMode::Folder);
            ImGui::SameLine();
            if (MenuText::Button(text("选 INI##gimi.browse.ini", "Choose INI##gimi.browse.ini"))) browse(MiModPickerMode::Ini);
            ImGui::SameLine();
            if (MenuText::Button(text("追加文件夹##gimi.browse.append", "Add folder##gimi.browse.append"))) browse(MiModPickerMode::AppendFolder);
            ImGui::EndDisabled();

            if (!current.bundledHost.empty() && editor.dirty && !editor.draft.ini.empty())
            {
                ImGui::TextWrapped("%s", editor.draft.ini.c_str());
                ImGui::BeginDisabled(conflict);
                if (MenuText::Button(text("应用 MOD###gimi.bundled.apply", "Apply mod###gimi.bundled.apply")))
                {
                    auto applied = editor.draft;
                    applied.enabled = true;
                    submit(std::move(applied));
                }
                ImGui::EndDisabled();
            }
            if (current.bundledHost.empty() && MenuText::TreeNode(text("手动路径与组件覆盖###gimi.manual.paths", "Manual paths & component overrides###gimi.manual.paths")))
            {
                input(text("MOD 文件或目录", "MOD files or folders"), "INI 绝对路径##gimi", editor.draft.ini,
                      text("用 | 分隔多个绝对路径。多包共用一个扫描目录或宿主，指定组件留空。",
                           "Separate absolute paths with |. Multiple packages share a scan folder or host. Leave Components blank."));
                input(text("原宿主根 INI（可选）", "Original host root INI (optional)"), "gimi.hostRoot", editor.draft.hostRoot,
                      text("整包 MI 填写原 d3dx.ini 绝对路径。读取真实根变量与 Core Include，并仅导入所选 MOD；不会自动启用。",
                           "For MI packages, enter the original d3dx.ini. Imports the root globals, Core Includes and only the selected mods; never enables them automatically."));
                if (input(text("指定组件（可选）", "Specific components (optional)"), "组件节名##gimi", editor.componentLines,
                          text("留空按包加载。可填 1–64 个入口，每行一个，例如 ib@canonicalName。",
                               "Leave blank for package mode, or enter 1–64 overrides such as ib@canonicalName, one per line."), true))
                {
                    const auto lines = gimi::Trim(editor.componentLines);
                    editor.draft.component.clear();
                    for (std::size_t i = 0; i < lines.size(); ++i)
                    {
                        const char ch = lines[i];
                        if (ch == '\r' && i + 1 < lines.size() && lines[i + 1] == '\n') ++i;
                        editor.draft.component += ch == '\r' || ch == '\n' ? '|' : ch;
                    }
                }
                input(text("旧式入口绑定", "Legacy entry binding"), "精确绑定##gimi", editor.draft.trigger,
                      text("旧式入口可选 ib、vb0..7、ps-t0..127、vs-t0..127、vs 或 ps。带 @ 的入口各用自己的绑定。",
                           "Plain entries use ib, vb0..7, ps-t0..127, vs-t0..127, vs or ps. Qualified entries use their declared binding."));
                input(text("依赖 INI 路径", "Dependency INI paths"), "依赖 INI 路径##gimi", editor.draft.libraries,
                      text("可留空；最多 16 个明确的绝对路径，以 | 分隔。原宿主已 Include 的 core 无需重复填写。",
                           "Optional: up to 16 explicit absolute paths separated by |. The host's real core Include does not need to be repeated here."));
                input(text("原目录基准（可选）", "Original directory base (optional)"), "gimi.namespaceRoot", editor.draft.namespaceRoot,
                      text("通常留空。填写原宿主根时自动使用它的父目录；这里若填写必须相同。仅用于保留原规范节名，不扩大 MOD 的文件权限。",
                           "Usually leave empty. Host import uses the root INI's parent; an explicit base must match it. Preserves original canonical section names without expanding MOD file authority."));
                input(text("Mods 根目录（可选）", "Mods root (optional)"), "gimi.modsRoot", editor.draft.modsRoot,
                      text("允许原宿主递归入口下的所选 Mod 包。", "Admit the selected mod under the original host's recursive Mods directory."));

                if (conflict)
                    MenuText::TextWrapped("%s", text("配置已变化；草稿已保留，请重新载入后编辑。",
                                                    "Configuration changed. Draft retained; reload before editing."));
                ImGui::BeginDisabled(conflict);
                const bool apply = MenuText::Button(text("应用 MOD###应用所选组件##gimi", "Apply mod###应用所选组件##gimi"));
                ImGui::EndDisabled();
                MenuText::ItemHelp(text("应用后为当前游戏保存选择。", "Applies and remembers the selection for this game."));
                if (apply)
                {
                    auto applied = editor.draft;
                    applied.enabled = enabled;
                    editor.error = gimi::runtime::ParseComponents(applied).error;
                    if (editor.error == ComponentError::None) submit(std::move(applied));
                }
                ImGui::TreePop();
            }

            if (current.bundledHost.empty()) renderTexturePacks();
            if (zenless) RenderZzmiInspector(route, enabled);
        }
        if (editor.error != ComponentError::None)
        {
            const auto english = gimi::runtime::ComponentErrorMessage(editor.error);
            const char* chinese = nullptr;
            switch (editor.error)
            {
            case ComponentError::InvalidName: chinese = "需要 1–64 个非空入口，每个节名最多 255 字节。"; break;
            case ComponentError::TooLong: chinese = "带绑定的入口串最多 8192 字节，旧式入口串最多 255 字节。"; break;
            case ComponentError::MixedSyntax: chinese = "请统一使用节名或 target@节名，每个带绑定的入口只能有一个 @。"; break;
            case ComponentError::InvalidTarget: chinese = "可用绑定为 ib、vb0..7、ps-t0..127、vs-t0..127、vs 或 ps。"; break;
            case ComponentError::DuplicateName: chinese = "规范组件节名不能重复。"; break;
            case ComponentError::MixedInput: chinese = "请选择一种组件输入方式。"; break;
            case ComponentError::None: break;
            }
            MenuText::TextWrapped("%s", text(chinese, english));
        }
        if (editor.dirty || conflict || editor.catalogChoice || editor.error != ComponentError::None)
        {
            if (MenuText::Button(text("重新载入已应用值###gimi.reload", "Reload applied values###gimi.reload"))) load();
            MenuText::ItemHelp(text("丢弃本面板未提交的编辑，重新读取当前设置；不写配置。",
                                   "Discard this panel's unsubmitted edits and read the current settings. Does not write configuration."));
        }
        // Poll after this frame's edits and reloads. An active ImGui input still owns its edit buffer.
        if (!editor.active)
        {
            try
            {
                if (auto selected = editor.picker.Poll(editor.draftRevision, hostApi, conflict))
                {
                    if (editor.pickerMode == MiModPickerMode::ScanRoot)
                        switchScanRoot(selected->scanRoot);
                    else
                    {
                        if (!editor.baseline.scanRoot.empty())
                        {
                            selected->hostRoot.clear();
                            selected->libraries.clear();
                            selected->importRoot.clear();
                            selected->modsRoot.clear();
                            selected->namespaceRoot = selected->scanRoot;
                        }
                        setDraft(*selected);
                        editor.dirty = true;
                    }
                    editor.persistenceError.clear();
                }
            }
            catch (const std::exception& failure) { editor.persistenceError = failure.what(); }
        }
        if (editor.picker.Pending()) ImGui::TextDisabled("%s", text("等待文件选择…", "Waiting for file selection…"));
        if (!editor.persistenceError.empty())
            MenuText::TextWrapped("%s", editor.persistenceError.c_str());
    }
}

void MenuCommon::RenderTaaSourceSettings(RenderMenuContext& ctx)
{
    auto* config=ctx.config;
    MenuText::SeparatorText("TAA 输入源（实验）");
    const auto apply=[&]{taa::Configure(config->TaaMode.value_or_default(),config->TaaProfile.value_or(""),{},config->TaaCandidate.value_or(""));};
    const char* modes[]{"关闭","发现","自动替换"};
    int mode=static_cast<int>(config->TaaMode.value_or_default());
    if (MenuText::Combo("TAA 模式",&mode,modes,3)) {
        config->TaaMode=static_cast<taa::Mode>(mode);
        apply();
    }
    MenuText::TextWrapped("自动分析 TAA 输入并选择可替换候选；也可手动固定候选。下方仍选择实际超分后端，仅支持 D3D11。");
    if (mode==0) return;
    const auto status=taa::ReadStatus();
    const auto ready=std::count_if(status.candidates.begin(),status.candidates.end(),[](const auto& c){return bool(c.inferred);});
    MenuText::Text("TAA 候选：已观察 %u／通过输入检查 %u",unsigned(status.candidates.size()),unsigned(ready));
    if(!status.evidenceDirectory.empty())MenuText::TextWrapped("着色器诊断目录：%s",status.evidenceDirectory.c_str());
    std::vector<const taa::Candidate*> candidates;
    for(const auto& c:status.candidates)candidates.push_back(&c);
    std::stable_sort(candidates.begin(),candidates.end(),[](const auto* a,const auto* b){
        if(bool(a->inferred)!=bool(b->inferred))return bool(a->inferred);
        return uint64_t(a->width)*a->height>uint64_t(b->width)*b->height;
    });
    std::vector<std::string> labels;labels.reserve(candidates.size()+2);labels.push_back(MenuText::Translate("自动选择"));
    int selection=0;
    for(size_t i=0;i<candidates.size();++i) {
        const auto& c=*candidates[i];
        labels.push_back(std::format("{} {:016X}  {}x{}{}",c.stage==taa::Stage::Pixel?"PS":"CS",c.hash,c.width,c.height,c.inferred?" *":""));
        if(c.Key()==status.selected)selection=int(i)+1;
    }
    if(status.selected.hash&&selection==0){labels.push_back(taa::KeyText(status.selected));selection=int(labels.size())-1;}
    std::vector<const char*> choices;choices.reserve(labels.size());for(const auto& label:labels)choices.push_back(label.c_str());
    if(MenuText::Combo("TAA 候选",&selection,choices.data(),int(choices.size()))) {
        config->TaaCandidate=selection>0&&size_t(selection)<=candidates.size()?taa::KeyText(candidates[size_t(selection)-1]->Key()):std::string{};
        config->TaaProfile=std::string{};apply();
    }
    MenuText::TextWrapped("带 * 的候选已解析并通过输入检查。未解析的候选可固定查看原因；不会填入猜测的运动或 jitter。");
    if(status.active.hash)ImGui::Text("%s",taa::KeyText(status.active).c_str());
    if(status.selected.hash) {
        const auto selected=std::find_if(status.candidates.begin(),status.candidates.end(),[&](const auto& c){return c.Key()==status.selected;});
        if(selected!=status.candidates.end()){ImGui::TextWrapped("%s",selected->bindings.c_str());MenuText::TextWrapped("%s",selected->reason.c_str());}
        else MenuText::TextWrapped("等待选定候选出现；可切回自动选择。");
    }
    if(MenuText::Button("恢复自动选择")){config->TaaCandidate=std::string{};config->TaaProfile=std::string{};apply();}
    if(MenuText::TreeNode("高级 TAA 配置（可选）")) {
    static std::array<char,1024> profile{};
    static std::string lastProfile;
    static bool initialized=false;
    const auto selected=config->TaaProfile.value_or("");
    if (!initialized || selected!=lastProfile) {
        initialized=true;lastProfile=selected;
        std::snprintf(profile.data(),profile.size(),"%s",selected.c_str());
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    MenuText::InputText("TAA 配置路径",profile.data(),profile.size());
    if (MenuText::Button("载入 TAA 配置")) {
        config->TaaProfile=std::string(profile.data());lastProfile=profile.data();
        config->TaaCandidate=std::string{};
        apply();
    }
    ImGui::TreePop();
    }
    if (!status.ownerReady) MenuText::TextWrapped("等待游戏的 D3D11 输入；D3D12 和 Vulkan 继续使用原有链路。");
    if (!status.profileError.empty()) MenuText::TextWrapped("%s",status.profileError.c_str());
    if (!status.detail.empty()) MenuText::TextWrapped("%s",status.detail.c_str());
    MenuText::Text("TAA：匹配 %llu／调用 %llu／当前输出 %llu",static_cast<unsigned long long>(status.matches),
        static_cast<unsigned long long>(status.evaluations),static_cast<unsigned long long>(status.outputs));
    if(!status.active.hash&&mode==2)MenuText::TextWrapped("正在等待可替换候选；展开列表查看每项分析状态。");
    if (MenuText::TreeNode("TAA 候选着色器")) {
        for (const auto& candidate:status.candidates) {
            ImGui::Text("%s %016llX  %llu",candidate.stage==taa::Stage::Pixel?"PS":"CS",
                static_cast<unsigned long long>(candidate.hash),static_cast<unsigned long long>(candidate.calls));
            ImGui::TextWrapped("%s",candidate.bindings.c_str());
            MenuText::TextWrapped("%s",candidate.reason.c_str());
        }
        ImGui::TreePop();
    }
}

void MenuCommon::RenderActiveUpscalerSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& currentFeature = ctx.currentFeature;
    auto& menuResScale = ctx.menuResScale;
    auto& primaryGpu = *ctx.primaryGpu;

    if (currentFeature != nullptr && !currentFeature->IsFrozen())
    {
        if (native::IsVirtualUpscalerFeature(currentFeature))
            DlssNr::RenderF5LowUpscalerNote();

        // UPSCALERS -----------------------------
        MenuText::SeparatorText("超分辨率");
        ShowTooltip("选择超分方案");

        GetCurrentBackendInfo(state.api, currentBackend, &currentBackendName);

        std::string spoofingText;

        ImGui::PushItemWidth(180.0f * menuResScale);

        const bool usesDlssd = currentFeature->GetUpscalerType() == Upscaler::DLSSD;
        const bool usesDx12CompatLayer = currentFeature->IsWithDx12();
        const char* apiLabel = state.api == DX11 ? "D3D11" : (state.api == DX12 ? "D3D12" : "Vulkan");

        if (state.api == DX11 || state.api == DX12)
        {
            spoofingText = config->DxgiSpoofing.value_or_default() ? MenuText::Translate("开启") : MenuText::Translate("关闭");
        }
        else
        {
            auto vlkSpoof = config->VulkanSpoofing.value_or_default();
            auto vlkExtSpoof = config->VulkanExtensionSpoofing.value_or_default();
            if (vlkSpoof && vlkExtSpoof)
                spoofingText = MenuText::Translate("开启＋扩展");
            else if (vlkSpoof)
                spoofingText = MenuText::Translate("开启");
            else if (vlkExtSpoof)
                spoofingText = MenuText::Translate("仅扩展");
            else
                spoofingText = MenuText::Translate("关闭");
        }

        const auto inputName = ApiUpscalerInputName(state.currentInputApiName);
        ImGui::TextDisabled("%s %s· %s %d.%d.%d%s · %s %s · %s %s",
                            apiLabel, primaryGpu.usesDxvk ? "(DXVK) " : "",
                            currentFeature->ShortName().c_str(), currentFeature->Version().major,
                            currentFeature->Version().minor, currentFeature->Version().patch,
                            (state.api != DX12 && usesDx12CompatLayer) ? " w/Dx12" : "",
                            MenuText::Translate("输入").c_str(), inputName.c_str(),
                            MenuText::Translate("伪装").c_str(), spoofingText.c_str());
        if (ImGui::IsItemHovered() && !primaryGpu.name.empty())
            ImGui::SetTooltip("%s", primaryGpu.name.c_str());

        if (!usesDlssd)
        {
            if (state.api == DX11)
                AddDx11Backends(currentBackend);
            else if (state.api == DX12)
                AddDx12Backends(currentBackend);
            else
                AddVulkanBackends(currentBackend);
        }

        ImGui::PopItemWidth();

        if (!usesDlssd)
        {
            ImGui::SameLine(0.0f, 6.0f);

            if (MenuText::Button("切换超分##2") && state.newBackend != Upscaler::Reset)
            {
                if (state.newBackend == Upscaler::XeSS)
                {
                    // Reseting them for xess
                    config->DisableReactiveMask.reset();
                    config->DlssReactiveMaskBias.reset();
                }

                BackendSelection::Commit(state.api, state.newBackend, *config);
                MARK_ALL_BACKENDS_CHANGED();
            }
        }

        if (currentFeature->AccessToReactiveMask())
        {
            ImGui::BeginDisabled(config->DisableReactiveMask.value_or(false));

            auto useAsTransparency = config->FsrUseMaskForTransparency.value_or_default();
            if (MenuText::Checkbox("将反应遮罩用作透明度遮罩", &useAsTransparency))
                config->FsrUseMaskForTransparency = useAsTransparency;

            ImGui::EndDisabled();
        }

        if (primaryGpu.dlssCapable && !state.NVNGX_DLSS_Path.has_value())
        {
            ImGui::Spacing();
            MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)), "F6 未找到 nvngx_dlss.dll，F6 的 DLSS 后端已关闭。");
        }
    }

    if (currentFeature != nullptr && !currentFeature->IsFrozen())
    {
        const bool usesDlssd = currentFeature->GetUpscalerType() == Upscaler::DLSSD;

        // Dx11 with Dx12
        if (state.api == DX11 && currentFeature->IsWithDx12())
        {
            ImGui::Spacing();
            if (auto ch = ScopedCollapsingHeader("DX11 转 DX12 设置"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                if (bool dontUseNTShared = config->DontUseNTShared.value_or_default();
                    MenuText::Checkbox("不使用 NTShared", &dontUseNTShared))
                    config->DontUseNTShared = dontUseNTShared;

                ImGui::Spacing();
                ImGui::Spacing();
            }
        }

        if (state.api == Vulkan && currentFeature->IsWithDx12())
        {
            ImGui::Spacing();
            if (auto ch = ScopedCollapsingHeader("Vulkan 转 DX12 设置"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                if (bool inputsUseCopy = config->VulkanUseCopyForInputs.value_or_default();
                    MenuText::Checkbox("用 CopyResource 复制输入", &inputsUseCopy))
                    config->VulkanUseCopyForInputs = inputsUseCopy;

                if (bool outputUseCopy = config->VulkanUseCopyForOutput.value_or_default();
                    MenuText::Checkbox("用 CopyResource 复制输出", &outputUseCopy))
                    config->VulkanUseCopyForOutput = outputUseCopy;

                ImGui::Spacing();
                ImGui::Spacing();
            }
        }

        // UPSCALER SPECIFIC -----------------------------

        // XeSS -----------------------------
        if (currentBackend == Upscaler::XeSS && !usesDlssd)
        {
            ImGui::Spacing();
            if (auto ch = ScopedCollapsingHeader("XeSS 设置"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                const char* models[] = { "KPSS", "SPLAT", "MODEL_3", "MODEL_4", "MODEL_5", "MODEL_6" };
                auto configModes = config->NetworkModel.value_or_default();

                if (configModes < 0 || configModes > 5)
                    configModes = 0;

                const char* selectedModel = models[configModes];

                if (MenuText::BeginCombo("网络模型", selectedModel))
                {
                    for (int n = 0; n < 6; n++)
                    {
                        if (MenuText::Selectable(models[n], (config->NetworkModel.value_or_default() == n)))
                        {
                            config->NetworkModel = n;
                            state.newBackend = currentBackend;
                            MARK_ALL_BACKENDS_CHANGED();
                        }
                    }

                    ImGui::EndCombo();
                }
                ShowHelpMarker("可能没有明显作用");

                if (bool dbg = state.xessDebug; MenuText::CheckboxInline("转储（Shift+Del）", &dbg))
                    state.xessDebug = dbg;

                ImGui::SameLine(0.0f, 6.0f);
                int dbgCount = state.xessDebugFrames;

                ImGui::PushItemWidth(95.0f * menuResScale);
                if (MenuText::InputInt("帧", &dbgCount))
                {
                    if (dbgCount < 4)
                        dbgCount = 4;
                    else if (dbgCount > 999)
                        dbgCount = 999;

                    state.xessDebugFrames = dbgCount;
                }

                ImGui::PopItemWidth();

                ImGui::Spacing();
                ImGui::Spacing();
            }
        }

        // FFX -----------------
        if (!usesDlssd && (currentBackend == Upscaler::FFX || currentBackend == Upscaler::FFX_on12))
        {
            MenuText::SeparatorText("FFX 设置");

            if (_ffxUpscalerIndex < 0)
                _ffxUpscalerIndex = config->FfxUpscalerIndex.value_or_default();

            if (currentBackend == Upscaler::FFX ||
                currentBackend == Upscaler::FFX_on12 && state.ffxUpscalerVersionNames.size() > 0)
            {
                const int ffxUpscalerCount = (int) state.ffxUpscalerVersionIds.size();
                if (ffxUpscalerCount > 0 && ffxUpscalerCount < 5)
                {
                    // The SDK list is short enough to fold into a single-select group; the
                    // pending choice still only commits through the "切换超分" button below.
                    std::vector<std::string> labels;
                    std::vector<const char*> labelPointers;
                    labels.reserve((size_t) ffxUpscalerCount);
                    for (int n = 0; n < ffxUpscalerCount; ++n)
                        labels.push_back(StrFmt("FSR %s", state.ffxUpscalerVersionNames[n]));
                    for (const auto& label : labels)
                        labelPointers.push_back(label.c_str());

                    int choice = _ffxUpscalerIndex;
                    if (MenuText::Segmented("FFX 超分", &choice, labelPointers.data(), ffxUpscalerCount))
                        _ffxUpscalerIndex = choice;
                }
                else
                {
                    ImGui::PushItemWidth(135.0f * menuResScale);

                    auto currentName = StrFmt("FSR %s", state.ffxUpscalerVersionNames[_ffxUpscalerIndex]);
                    if (MenuText::BeginCombo("FFX 超分", currentName.c_str()))
                    {
                        for (int n = 0; n < state.ffxUpscalerVersionIds.size(); n++)
                        {
                            auto name = StrFmt("FSR %s##%d", state.ffxUpscalerVersionNames[n], n);
                            if (MenuText::Selectable(name.c_str(), config->FfxUpscalerIndex.value_or_default() == n))
                                _ffxUpscalerIndex = n;
                        }

                        ImGui::EndCombo();
                    }
                    ImGui::PopItemWidth();
                }

                ShowHelpMarker("FFX SDK 报告的超分后端列表");

                ImGui::SameLine(0.0f, 6.0f);

                if (MenuText::Button("切换超分") &&
                    _ffxUpscalerIndex != config->FfxUpscalerIndex.value_or_default())
                {
                    config->FfxUpscalerIndex = _ffxUpscalerIndex;
                    state.newBackend = currentBackend;
                    MARK_ALL_BACKENDS_CHANGED();
                }

                auto majorFsrVersion = currentFeature->Version().major;

                if (majorFsrVersion >= 4)
                {
                    ImGui::Spacing();

                    // Colorspaces
                    const char* colorSpaces[] = { "线性（默认）", "非线性", "非线性 sRGB",
                                                  "非线性 PQ" };
                    int currentColorSpace = 0;
                    if (config->FsrNonLinearPQ.value_or_default())
                        currentColorSpace = 3;
                    else if (config->FsrNonLinearSRGB.value_or_default())
                        currentColorSpace = 2;
                    else if (config->FsrNonLinearColorSpace.value_or_default())
                        currentColorSpace = 1;

                    if (MenuText::Segmented("输入色彩空间", &currentColorSpace, colorSpaces,
                                            IM_ARRAYSIZE(colorSpaces)))
                    {
                        bool isSrgb = (currentColorSpace == 2);
                        bool isPq = (currentColorSpace == 3);

                        config->FsrNonLinearSRGB = isSrgb;
                        config->FsrNonLinearPQ = isPq;

                        if (isSrgb || isPq)
                        {
                            config->FsrNonLinearColorSpace.set_volatile_value(true);
                        }
                        else if (currentColorSpace == 1) // Just non-Linear
                        {
                            config->FsrNonLinearColorSpace = true;
                        }
                        else // Linear
                        {
                            config->FsrNonLinearColorSpace = false;
                        }

                        state.newBackend = currentBackend;
                        MARK_ALL_BACKENDS_CHANGED();
                    }
                    ShowHelpMarker("选择游戏输入的色彩空间。\n非线性／sRGB 可能改善 FSR4 质量，也可能增加拖影。\nPQ 较少见，可能增加拖影或造成光照异常。");

                    // FSR 4 Presets
                    const char* presets[] = { "默认",  "预设 0", "预设 1", "预设 2",
                                              "预设 3", "预设 4", "预设 5" };
                    int currentPresetIdx = config->Fsr4Preset.has_value() ? config->Fsr4Preset.value() + 1 : 0;

                    if (currentPresetIdx < 0 || currentPresetIdx >= IM_ARRAYSIZE(presets))
                        currentPresetIdx = 0;

                    ImGui::SetNextItemWidth(150.0f * menuResScale);
                    if (MenuText::Combo("FSR4 预设", &currentPresetIdx, presets, IM_ARRAYSIZE(presets)))
                    {
                        if (currentPresetIdx == 0)
                            config->Fsr4Preset.reset();
                        else
                            config->Fsr4Preset = currentPresetIdx - 1;

                        state.newBackend = currentBackend;
                        MARK_ALL_BACKENDS_CHANGED();
                    }
                    ShowHelpMarker("FSR4 内部预设按不同分辨率调优，不会改变游戏里的质量档位。\n0：原生抗锯齿；1：质量／超高质量；2：均衡；3：性能；4：动态分辨率；5：极致性能。");

                    // Display the active preset right next to the combo box instead of using a table
                    ImGui::SameLine();
                    if (state.currentFsr4Preset.has_value())
                        MenuText::TextDisabled("（当前：%d）", state.currentFsr4Preset.value());
                    else if (FSR4ModelSelection::IsInt8FsrHooked())
                        MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)), "（可能回退到 FSR3）");
                    else
                        MenuText::TextDisabled("（钩子安装失败）");
                }

                if (majorFsrVersion >= 3)
                {
                    ImGui::Spacing();

                    bool debugView = config->FsrDebugView.value_or_default();
                    if (MenuText::Checkbox("超分调试视图", &debugView))
                    {
                        config->FsrDebugView = debugView;

                        // FSR 4's debug view requires backend reinit
                        if (majorFsrVersion > 3)
                        {
                            state.newBackend = currentBackend;
                            MARK_ALL_BACKENDS_CHANGED();
                        }
                    }

                    if (majorFsrVersion > 3)
                    {
                        ShowHelpMarker("左上：膨胀运动矢量\n右上：预测混合系数");
                    }
                    else
                    {
                        ShowHelpMarker("左上：膨胀运动矢量；上中：保护区域；右上：膨胀深度。\n中间：超分画面。\n左下：遮挡解除遮罩；下中：反应性；右下：细节保护抑制。");
                    }

                    if (majorFsrVersion > 3)
                    {
                        ImGui::SameLine(0.0f, 20.0f * menuResScale);
                        bool fsr4wm = config->Fsr4EnableWatermark.value_or_default();
                        if (MenuText::Checkbox("水印", &fsr4wm))
                        {
                            LOG_DEBUG("FSR4 Watermark set to {}", fsr4wm);
                            config->Fsr4EnableWatermark = fsr4wm;
                        }

                        ShowHelpMarker("更改后请保存设置，下次启动生效。");
                    }
                }

                if (currentFeature->Version() >= feature_version { 3, 1, 1 } &&
                    currentFeature->Version() < feature_version { 4, 0, 0 })
                {
                    ImGui::Spacing();

                    if (currentFeature != nullptr)
                    {
                        MenuText::Text("FSR 3.1 预设：");

                        ImGui::SameLine(0.0f, 6.0f);

                        // This will be applied by default
                        if (MenuText::Button("稳定性"))
                        {
                            auto const scaleRatioX =
                                (float) currentFeature->TargetWidth() / (float) currentFeature->RenderWidth();
                            auto const scaleRatioY =
                                (float) currentFeature->TargetHeight() / (float) currentFeature->RenderHeight();
                            auto const scaleRatio = std::max(scaleRatioX, scaleRatioY);

                            config->FsrVelocity = 0.5f;
                            config->FsrReactiveScale = 0.25f;

                            config->FsrShadingScale.reset();
                            config->FsrAccAddPerFrame.reset();
                            config->FsrMinDisOccAcc.reset();
                            config->FsrShadingScale.set_volatile_value(0.5f / scaleRatio);
                            config->FsrAccAddPerFrame.set_volatile_value(scaleRatio / 10.0f);
                            config->FsrMinDisOccAcc.set_volatile_value(scaleRatio / 20.0f);
                        }

                        ImGui::SameLine(0.0f, 6.0f);

                        if (MenuText::Button("运动"))
                        {
                            auto const scaleRatioX =
                                (float) currentFeature->TargetWidth() / (float) currentFeature->RenderWidth();
                            auto const scaleRatioY =
                                (float) currentFeature->TargetHeight() / (float) currentFeature->RenderHeight();
                            auto const scaleRatio = std::max(scaleRatioX, scaleRatioY);

                            config->FsrVelocity = 1.0f;
                            config->FsrReactiveScale = 0.5f;

                            config->FsrShadingScale.reset();
                            config->FsrAccAddPerFrame.reset();
                            config->FsrMinDisOccAcc.reset();
                            config->FsrShadingScale.set_volatile_value(1.0f / scaleRatio);
                            config->FsrAccAddPerFrame.set_volatile_value(scaleRatio / 10.0f);
                            config->FsrMinDisOccAcc.set_volatile_value(scaleRatio / 20.0f);
                        }

                        ImGui::SameLine(0.0f, 6.0f);

                        if (MenuText::Button("默认"))
                        {
                            config->FsrVelocity = 1.0f;
                            config->FsrReactiveScale = 1.0f;
                            config->FsrShadingScale = 1.0f;
                            config->FsrAccAddPerFrame = 0.333f;
                            config->FsrMinDisOccAcc = -0.333f;
                        }
                    }

                    ImGui::Spacing();

                    if (auto ch = ScopedCollapsingHeader("FSR3 超分手动调优"); ch.IsHeaderOpen())
                    {
                        ScopedIndent indent {};
                        ImGui::Spacing();
                        ImGui::Spacing();

                        ImGui::PushItemWidth(220.0f * menuResScale);

                        float velocity = config->FsrVelocity.value_or_default();
                        if (MenuText::SliderFloat("速度系数", &velocity, 0.00f, 1.0f, "%.2f"))
                            config->FsrVelocity = velocity;

                        ShowHelpMarker("0 可改善亮像素的时序稳定性。低值更稳定但拖影更多，高值可能更像素化但拖影较少。");

                        if (currentFeature->Version() >= feature_version { 3, 1, 4 })
                        {
                            // Reactive Scale
                            float reactiveScale = config->FsrReactiveScale.value_or_default();
                            if (MenuText::SliderFloat("反应性缩放", &reactiveScale, 0.0f, 1.0f, "%.3f"))
                                config->FsrReactiveScale = reactiveScale;

                            ShowHelpMarker("开发测试选项：提高反应遮罩数值，观察是否减少拖影。");

                            // Shading Scale
                            float shadingScale = config->FsrShadingScale.value_or_default();
                            if (MenuText::SliderFloat("着色变化缩放", &shadingScale, 0.0f, 1.0f, "%.3f"))
                                config->FsrShadingScale = shadingScale;

                            ShowHelpMarker("放大 FSR 3.1 计算的着色变化，使反应性更强。");

                            // Accumulation Added Per Frame
                            float accAddPerFrame = config->FsrAccAddPerFrame.value_or_default();
                            if (MenuText::SliderFloat("每帧累计增量", &accAddPerFrame, 0.0f, 1.0f, "%.3f"))
                                config->FsrAccAddPerFrame = accAddPerFrame;

                            ShowHelpMarker("控制遮挡解除或反应遮罩大于 0 时的每帧累计。降低此值并为拖影物体设置接近 1 的反应遮罩可减少拖影，但可能增加细小结构闪烁。");

                            // Min Disocclusion Accumulation
                            float minDisOccAcc = config->FsrMinDisOccAcc.value_or_default();
                            if (MenuText::SliderFloat("遮挡解除最低累计", &minDisOccAcc, -1.0f, 1.0f, "%.3f"))
                                config->FsrMinDisOccAcc = minDisOccAcc;

                            ShowHelpMarker("提高可减少相互遮挡的细物体周围白像素闪烁，过高可能增加拖影。");
                        }

                        ImGui::PopItemWidth();

                        ImGui::Spacing();
                        ImGui::Spacing();
                    }
                }
            }
        }

        // DLSS -----------------
        const auto presetBackend = currentFeature->GetUpscalerType();
        const auto presetPage = DlssPresetMenu::SettingsFor(presetBackend, config->DLSSEnabled.value_or_default(),
                                                          currentFeature->Version().major);
        if (presetPage != DlssPresetMenu::Page::Hidden)
        {
            auto& comboPreset = usesDlssd ? rrPresetDraft : srPresetDraft;
            if (usesDlssd)
                MenuText::SeparatorText("光线重建设置");
            else
                MenuText::SeparatorText("DLSS 设置");

            auto overridden =
                usesDlssd ? state.dlssdPresetsOverriddenExternally : state.dlssPresetsOverriddenExternally;

            if (overridden)
            {
                MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)), "预设正被外部工具覆盖");
                ShowHelpMarker("通常由 NVIDIA App 或 NVIDIA Inspector 等工具的覆盖设置引起。");
                // MenuText::Text("选择下方设置会关闭外部覆盖。\n"//             "but you need to Save Settings and restart the game");

                ImGui::Spacing();
            }

            if (usesDlssd)
            {
                if (bool pOverride = config->DLSSDRenderPresetOverride.value_or_default();
                    MenuText::Checkbox("渲染预设覆盖", &pOverride))
                    config->DLSSDRenderPresetOverride = pOverride;

                ShowHelpMarker("各预设各有优缺点。覆盖可能改善画质；启用或关闭后点击应用。");

                /*
                auto currentPresetIndex = GetPresetIndex(currentFeature, true);

                if (currentPresetIndex == 0)
                    MenuText::Text("当前预设：默认");
                else
                    MenuText::Text("当前预设：%c", 64 + currentPresetIndex);
                */

                ImGui::BeginDisabled(!config->DLSSDRenderPresetOverride.value_or_default() /*|| overridden*/);
                ImGui::PushItemWidth(135.0f * menuResScale);

                AddDLSSDRenderPreset("覆盖预设", &comboPreset);

                ImGui::PopItemWidth();
                ImGui::EndDisabled();
            }
            else
            {
                static const char* srModelLabels[] = { "默认", "J", "K", "L", "M" };
                static const uint32_t srModelValues[] = {
                    NVSDK_NGX_DLSS_Hint_Render_Preset_Default,
                    NVSDK_NGX_DLSS_Hint_Render_Preset_J,
                    NVSDK_NGX_DLSS_Hint_Render_Preset_K,
                    NVSDK_NGX_DLSS_Hint_Render_Preset_L,
                    NVSDK_NGX_DLSS_Hint_Render_Preset_M
                };
                int srModel = config->RenderPresetOverride.value_or_default() ? -1 : 0;
                if (config->RenderPresetOverride.value_or_default())
                {
                    for (int i = 1; i < IM_ARRAYSIZE(srModelValues); ++i)
                        if (comboPreset.value_or_default() == srModelValues[i]) srModel = i;
                }
                if (MenuText::Segmented("SR 模型预设", &srModel, srModelLabels, IM_ARRAYSIZE(srModelLabels)))
                {
                    comboPreset = srModelValues[srModel];
                    config->RenderPresetOverride = srModel != 0;
                }
                ShowHelpMarker("选择 J/K/L/M 后点击下方“应用更改”，对所有 SR 质量档使用该预设。K/L/M 是否被当前 NGX 版本接受由 SDK 决定，SDK 可能回退到默认预设。");
            }

            if (MenuText::Button("应用更改"))
            {
                LOG_DEBUG("Applying DLSS/DLSSD preset override changes, preset index: {}",
                          comboPreset.value_or_default());

                if (usesDlssd)
                    config->DLSSDRenderPresetForAll = comboPreset.value_or_default();
                else
                    config->RenderPresetForAll = comboPreset.value_or_default();

                // Recreate the active SR or RR feature on its original route.
                state.newBackend = presetBackend;
                MARK_ALL_BACKENDS_CHANGED();
            }

            if (!usesDlssd && MenuText::TreeNode("全部 SR 预设（高级）"))
            {
                bool pOverride = config->RenderPresetOverride.value_or_default();
                if (MenuText::Checkbox("渲染预设覆盖", &pOverride))
                    config->RenderPresetOverride = pOverride;
                ImGui::BeginDisabled(!config->RenderPresetOverride.value_or_default());
                ImGui::PushItemWidth(135.0f * menuResScale);
                AddDLSSRenderPreset("覆盖预设", &comboPreset);
                ImGui::PopItemWidth();
                ImGui::EndDisabled();
                ImGui::TreePop();
            }

            ImGui::Spacing();

            // Keep the existing advanced NGX options on their original routes.
            if (usesDlssd || presetBackend == Upscaler::DLSS)
            {
                if (auto ch = ScopedCollapsingHeader(usesDlssd ? "高级光线重建设置" : "高级 DLSS 设置");
                    ch.IsHeaderOpen())
                {
                    ScopedIndent indent {};
                    ImGui::Spacing();

                    bool appIdOverride = config->UseGenericAppIdWithDlss.value_or_default();
                    if (MenuText::Checkbox("DLSS 使用通用应用编号", &appIdOverride))
                        config->UseGenericAppIdWithDlss = appIdOverride;

                    ShowHelpMarker("NGX 使用通用应用编号，可解决部分游戏预设覆盖不生效的问题。需要重启游戏。");

                    ImGui::BeginDisabled(!config->RenderPresetOverride.value_or_default() || overridden);
                    ImGui::Spacing();
                    ImGui::PushItemWidth(135.0f * menuResScale);

                    if (usesDlssd)
                    {
                        AddDLSSDRenderPreset("DLAA 预设", &config->DLSSDRenderPresetDLAA);
                        AddDLSSDRenderPreset("超高质量预设", &config->DLSSDRenderPresetUltraQuality);
                        AddDLSSDRenderPreset("质量预设", &config->DLSSDRenderPresetQuality);
                        AddDLSSDRenderPreset("均衡预设", &config->DLSSDRenderPresetBalanced);
                        AddDLSSDRenderPreset("性能预设", &config->DLSSDRenderPresetPerformance);
                        AddDLSSDRenderPreset("极致性能预设", &config->DLSSDRenderPresetUltraPerformance);
                    }
                    else
                    {
                        AddDLSSRenderPreset("DLAA 预设", &config->RenderPresetDLAA);
                        AddDLSSRenderPreset("超高质量预设", &config->RenderPresetUltraQuality);
                        AddDLSSRenderPreset("质量预设", &config->RenderPresetQuality);
                        AddDLSSRenderPreset("均衡预设", &config->RenderPresetBalanced);
                        AddDLSSRenderPreset("性能预设", &config->RenderPresetPerformance);
                        AddDLSSRenderPreset("极致性能预设", &config->RenderPresetUltraPerformance);
                    }
                    ImGui::PopItemWidth();
                    ImGui::EndDisabled();

                    ImGui::Spacing();
                    ImGui::Spacing();
                }
            }
        }
    }
}

// One line under the DLSSG override slider. The slider says what was requested; this says whether it
// happened: what the game asked for, what was sent on after any override, and what Streamline reports it
// presented at the last check. Nothing is drawn while DLSS-G is off.
static void RenderDlssgTelemetry()
{
    const auto& telemetry = framegen::DlssgTelemetry::Get();

    if (!telemetry.optionsSeen.load(std::memory_order_acquire) || !telemetry.active.load(std::memory_order_relaxed))
        return;

    if (!telemetry.stateSeen.load(std::memory_order_acquire))
    {
        MenuText::TextDisabled("DLSS-G：等待 Streamline 状态…");
        return;
    }

    const unsigned int requestedX = telemetry.requested.load(std::memory_order_relaxed) + 1;
    const unsigned int sentX = telemetry.sent.load(std::memory_order_relaxed) + 1;
    const unsigned int presented = telemetry.presented.load(std::memory_order_relaxed);
    const unsigned int result = telemetry.result.load(std::memory_order_relaxed);

    const bool accepted = result == 0;
    const ImVec4 green(0.4f, 0.9f, 0.5f, 1.0f);
    const ImVec4 amber(0.95f, 0.70f, 0.20f, 1.0f);

    MenuText::TextColored(accepted ? green : amber, "游戏请求 %uX，发送 %uX；上次查询间隔呈现 %u 帧（区间最高 %u）",
                       requestedX, sentX, presented, telemetry.maxPresented.load(std::memory_order_relaxed));

    if (result != 0)
        MenuText::TextColored(amber, "此次请求的 slDLSSGSetOptions 返回值：%u。", result);
}

void MenuCommon::RenderFrameGenerationSelection(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    DlssNr::RenderF5LowFrameGenHint(config, ctx.currentFeature == nullptr || !ctx.currentFeature->IsInited());
    bool external = config->ExternalFrameGeneration.value_or_default();
    if (MenuText::Checkbox("禁用内置帧生成###外部插帧", &external))
        config->ExternalFrameGeneration = external;
    ShowHelpMarker("让游戏或外部模块控制 Streamline、Reflex 和插帧。NR 和 NGX 超分仍可用。保存后重启。");
    if (external != state.externalFrameGeneration)
        MenuText::TextWrapped("更改插帧控制方需要保存设置并重启游戏。");

    auto& menuResScale = ctx.menuResScale;
    auto& primaryGpu = *ctx.primaryGpu;

    // A Vulkan game gets OptiFG and the outputs through the present bridge (native/VkPresentBridge.h), which is made when the
    // game starts: they are offered while it is up, and before it while Optical F5Low can make one (choose, save, restart).
    const bool vulkanNoFg = state.swapchainApi == API::Vulkan && state.swapchainInteropApi != SwapchainInteropApi::VkwDx12 &&
                            (MenuPrimaryGpu().usesDxvk || !config->DlssNrEnabled.value_or_default());

    if (state.externalFrameGeneration)
    {
        MenuText::TextWrapped("外部插帧已启用，请在游戏或外部模块中设置倍数。");
        return;
    }

    const auto hookStatus = FGHooks::SwapchainHookStatus();
    if (config->FGEnabled.value_or_default() &&
        hookStatus != S_OK && hookStatus != HRESULT_FROM_WIN32(ERROR_NOT_READY))
        MenuText::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
            "FG 接入失败（0x%08X），需要重启后重试；NR 可继续使用。", static_cast<unsigned>(hookStatus));

    // Match startup routing without rewriting the persisted legacy selection.
    const auto effectiveInput = [](FGInput saved) {
        if constexpr (!F6InputPolicy::PublicFsrInputs)
            if (saved == FGInput::FSRFG || saved == FGInput::FSRFG30)
                return FGInput::Upscaler;
        return saved;
    };
    const auto savedInput = config->FGInput.value_or_default();
    const bool redirectedFsrInput = effectiveInput(savedInput) != savedInput;

    static std::vector<MenuOption<FGInput>> inputOptions;
    inputOptions.clear();

    // clang-format off

    inputOptions = {
        { FGInput::NoFG, "无" },
        { FGInput::Upscaler, "OptiFG（超分输入）",
            "需要启用超分，可搭配各插帧输出，但部分组合可能不完善。避免界面异常需要 HUD 修正。" },
        { FGInput::DLSSG, "通过 Streamline 的 DLSS-G",
            "可搭配各插帧输出。需在游戏启用 DLSS 插帧，原生支持去 HUD 输入；仅限使用 Streamline 的游戏。" },
        { FGInput::NvngxFG, "通过 NGX 的 DLSS-G",
            "限 FSR 插帧替代方案。需在游戏启用 DLSS 插帧，原生支持去 HUD 输入，使用 Streamline 交换链调度。" },
        { FGInput::FSRFG, "FSR 3.1 FG",
            "可搭配各插帧输出。需在游戏启用 FSR 插帧，原生支持去 HUD 输入。" },
        { FGInput::FSRFG30, "FSR 3.0 FG",
            "可搭配各插帧输出。需在游戏启用 FSR 插帧，原生支持去 HUD 输入。" },
        { FGInput::XeFG, "XeFG" }
    };

    // clang-format on

    auto constexpr nvngxInputIndex = (uint32_t) FGInput::NvngxFG;

    // XeFG input requirements
    auto constexpr xefgInputIndex = (uint32_t) FGInput::XeFG;
    inputOptions[xefgInputIndex].set_disabled(true, "尚未实现作为输入的支持，请使用插帧输出选项。");

    // OptiFG requirements
    auto constexpr optiFgIndex = (uint32_t) FGInput::Upscaler;
    inputOptions[optiFgIndex].set_disabled(vulkanNoFg, "不支持此图形接口");

    if (!inputOptions[optiFgIndex].disabled && state.activeFgOutput == FGOutput::FSRFG && !FfxApiProxy::IsFGReady() &&
        !ffxInitTried)
    {
        ffxInitTried = true;
        FfxApiProxy::InitFfxDx12();
        inputOptions[optiFgIndex].set_disabled(!FfxApiProxy::IsFGReady(), "缺少 amd_fidelityfx_dx12.dll");
    }
    else if (!inputOptions[optiFgIndex].disabled && state.activeFgOutput == FGOutput::XeFG && !xefgInitTried &&
             XeFGProxy::Module() == nullptr)
    {
        xefgInitTried = true;
        XeFGProxy::InitXeFG();
        inputOptions[optiFgIndex].set_disabled(XeFGProxy::Module() == nullptr, "缺少 libxess_fg.dll");
    }

    // DLSSG inputs requirements
    auto constexpr dlssgInputIndex = (uint32_t) FGInput::DLSSG;
    // inputOptions[dlssgInputIndex].set_disabled(state.streamlineVersion.major == 0, "Game doesn't use streamline");
    inputOptions[dlssgInputIndex].set_disabled(state.swapchainApi == API::DX11, "不支持此图形接口");

    // FSRFG inputs requirements
    auto constexpr fsrfgInputIndex = (uint32_t) FGInput::FSRFG;
    inputOptions[fsrfgInputIndex].set_hidden(!F6InputPolicy::PublicFsrInputs);
    inputOptions[fsrfgInputIndex].set_disabled(state.swapchainApi != API::DX12, "不支持此图形接口");

    // FSRFG30 inputs requirements
    auto constexpr fsrfg30InputIndex = (uint32_t) FGInput::FSRFG30;
    inputOptions[fsrfg30InputIndex].set_hidden(!F6InputPolicy::PublicFsrInputs);
    inputOptions[fsrfg30InputIndex].set_disabled(state.swapchainApi != API::DX12, "不支持此图形接口");

    if (!config->FGInput.has_value())
        config->FGInput = config->FGInput.value_or_default(); // need to have a value before combo

    /// FG OUTPUTS

    static std::vector<MenuOption<FGOutput>> outputOptions;
    outputOptions.clear();

    // clang-format off

    outputOptions = {
        { FGOutput::NoFG, "无" },
        { FGOutput::FSRFG, "FSR FG", "FSR3／4 插帧，RDNA4 自动升级到 FSR4 插帧。效果与 XeFG 因场景而异。" },
        { FGOutput::DLSSG, "DLSSG", "DLSS-G 输出，可搭配 Nukem 等替代模块。" },
        { FGOutput::XeFG, "XeFG", "XeFG 开销较高，通用兼容性较好。XeFG 3 通常较好处理 HUD；界面拖影时可启用界面合成。" },
    };

    // clang-format on

    // DLSSG output requirements
    auto constexpr dlssgOutputIndex = (uint32_t) FGOutput::DLSSG;
    const bool supportsDlssg = primaryGpu.nvidiaArchInfo.architecture_id >= NV_GPU_ARCHITECTURE_AD100;
    const bool hasDlssgReplacement =
        state.nukemsFgFileAvailable || state.artursFgFileAvailable || FfxApiProxy::IsFGReady(false);

    if (!supportsDlssg && hasDlssgReplacement)
    {
        outputOptions[dlssgOutputIndex].tooltip =
            "硬件不支持原生 DLSS-G，仅可使用 NGX 插帧替代模块。";
    }

    outputOptions[dlssgOutputIndex].set_disabled(vulkanNoFg, "不支持此图形接口");
    outputOptions[dlssgOutputIndex].set_disabled(!supportsDlssg && !hasDlssgReplacement,
                                                 "硬件不支持，且没有替代模块。");

    // For that one case of DX11 DLSSG
    const auto streamlineVersion = state.streamlineVersion;
    const bool nukemsUnsupportedApi =
        state.swapchainApi == API::DX11 &&
        (streamlineVersion == feature_version { 0, 0, 0 } || streamlineVersion > feature_version { 2, 0, 1 });
    inputOptions[nvngxInputIndex].set_disabled(nukemsUnsupportedApi, "不支持此图形接口");

    // FSR FG output requirements
    auto constexpr fsrfgOutputIndex = (uint32_t) FGOutput::FSRFG;
    outputOptions[fsrfgOutputIndex].set_disabled(vulkanNoFg, "不支持此图形接口");

    // XeFG output requirements
    auto constexpr xefgOutputIndex = (uint32_t) FGOutput::XeFG;
    outputOptions[xefgOutputIndex].set_disabled(vulkanNoFg, "不支持此图形接口");
    // Unsupported FG input selected
    const auto currentInputIndex = (uint32_t) state.activeFgInput;
    if (!redirectedFsrInput && config->FGInput != FGInput::NoFG && inputOptions.size() > currentInputIndex &&
        inputOptions[currentInputIndex].disabled && state.activeFgInput == config->FGInput)
    {
        LOG_WARN("Resetting FGInput to NoFG: {}", inputOptions[currentInputIndex].label);
        config->FGInput = FGInput::NoFG;

        // Changing active can be dangerous but we are talking about an unsupported mode
        // which shouldn't even actually have taken affect
        state.activeFgInput = FGInput::NoFG;
    }

    // Unsupported FG output selected
    const auto currentOutputIndex = (uint32_t) state.activeFgOutput;
    if (config->FGOutput != FGOutput::NoFG && outputOptions.size() > currentOutputIndex &&
        outputOptions[currentOutputIndex].disabled && state.activeFgOutput == config->FGOutput)
    {
        LOG_WARN("Resetting FGOutput to NoFG: {}", outputOptions[currentOutputIndex].label);
        config->FGOutput = FGOutput::NoFG;
        state.activeFgOutput = FGOutput::NoFG;
    }

    if (!config->FGOutput.has_value())
        config->FGOutput = config->FGOutput.value_or_default(); // need to have a value before combo

    /// FG NVNGX REPLACEMENT

    static std::vector<MenuOption<FGNvngxReplacement>> nvngxOptions;
    nvngxOptions.clear();

    // clang-format off

    nvngxOptions = {
        { FGNvngxReplacement::None, "无替代（原生 DLSS-G）", "原生 DLSS-G，用于 RTX 40 以上。"},
        { FGNvngxReplacement::Nukems, "Nukem's", "FSR 3 FG" },
        { FGNvngxReplacement::Arturs, "Enabler", "FSR3 多倍插帧" },
        { FGNvngxReplacement::FFX, "FSR 3/4 FG", "通过 FFX 的 FSR3／4 插帧" },
        { FGNvngxReplacement::Combo, "FFX + Enabler", "中间生成帧用 FFX，其余用 Enabler。\n2X：FFX；3X：Enabler；4X：两者；5X：Enabler；6X：两者。" },
    };

    // clang-format on

    bool replaceFgOutputWithNvngx = false;
    bool showNvngxFgDowndown = false;

    if (config->FGInput == FGInput::NvngxFG)
    {
        config->FGOutput = FGOutput::NoFG;
        replaceFgOutputWithNvngx = true;
    }
    else if (config->FGOutput == FGOutput::DLSSG)
    {
        showNvngxFgDowndown = true;
    }

    auto constexpr fgNvngxNoneIndex = (uint32_t) FGNvngxReplacement::None;
    nvngxOptions[fgNvngxNoneIndex].set_disabled(!supportsDlssg, "不支持此硬件");

    if (replaceFgOutputWithNvngx)
    {
        nvngxOptions[fgNvngxNoneIndex].label = "无";
        nvngxOptions[fgNvngxNoneIndex].set_hidden(true);
    }

    auto constexpr fgNvngxNukemsIndex = (uint32_t) FGNvngxReplacement::Nukems;
    nvngxOptions[fgNvngxNukemsIndex].set_disabled(!state.nukemsFgFileAvailable,
                                                  "缺少 dlssg_to_fsr3_amd_is_better.dll");

    auto constexpr fgNvngxArtursIndex = (uint32_t) FGNvngxReplacement::Arturs;
    nvngxOptions[fgNvngxArtursIndex].set_disabled(!state.artursFgFileAvailable, "缺少 dlss-enabler-headless.dll");

    auto constexpr fgNvngxFfxIndex = (uint32_t) FGNvngxReplacement::FFX;
    nvngxOptions[fgNvngxFfxIndex].set_disabled(!FfxApiProxy::IsFGReady(false),
                                               "缺少 amd_fidelityfx_framegeneration_dx12.dll");

    auto constexpr fgNvngxComboIndex = (uint32_t) FGNvngxReplacement::Combo;
    nvngxOptions[fgNvngxComboIndex].set_disabled(
        !FfxApiProxy::IsFGReady(false) || !state.artursFgFileAvailable,
        "缺少 amd_fidelityfx_framegeneration_dx12.dll 或 dlss-enabler-headless.dll");

    // TODO: Automatically switch to any other option

    if (!config->FGNvngxReplacement.has_value())
        config->FGNvngxReplacement = config->FGNvngxReplacement.value_or_default(); // need to have a value before combo

    if (state.activeFgInput != FGInput::ForceXeLL)
    {
        auto selectedInput = effectiveInput(config->FGInput.value_or_default());
        const auto priorSelection = selectedInput;
        PopulateCombo("插帧输入", selectedInput, inputOptions);
        if (selectedInput != priorSelection)
            config->FGInput = selectedInput;
        ShowTooltip("用于插帧的数据来源，即游戏原生支持的插帧接口。");
        if (redirectedFsrInput && inputOptions.size() > currentInputIndex)
        {
            MenuText::TextDisabled("本次有效插帧输入：%s", inputOptions[currentInputIndex].label.c_str());
            ShowHelpMarker("旧 FSR 插帧输入仅保留在保存配置中；本次通过 DLSS 超分提供输入。");
        }

        if (replaceFgOutputWithNvngx)
        {
            // Disable None?
            if (!TryPopulateComboGroup("NGX 插帧后端", config->FGNvngxReplacement, nvngxOptions))
                PopulateCombo("NGX 插帧后端", config->FGNvngxReplacement, nvngxOptions);
            ShowTooltip("替代原生 DLSS-G 的后端。");
        }
        else
        {
            // FGOutput always offers exactly four visible choices; present them as a full-width single-select group
            // and keep each option's hardware/API availability as a disabled state on its button.
            const char* outputNames[4];
            bool outputEnabled[4];
            int outputChoice = 0;
            const auto storedOutput = config->FGOutput.value_or(outputOptions[0].value);
            for (int i = 0; i < 4; ++i)
            {
                outputNames[i] = outputOptions[i].label.c_str();
                outputEnabled[i] = !outputOptions[i].disabled;
                if (outputOptions[i].value == storedOutput)
                    outputChoice = i;
            }

            if (MenuText::Segmented("插帧输出", &outputChoice, outputNames, 4, outputEnabled))
                config->FGOutput = outputOptions[outputChoice].value;
            ShowTooltip("实际使用的插帧方案；不可用的后端会以自己的禁用状态显示。");
        }

        // Should be on a new line
        if (showNvngxFgDowndown)
        {
            if (!TryPopulateComboGroup("NGX 插帧替代模块", config->FGNvngxReplacement, nvngxOptions))
                PopulateCombo("NGX 插帧替代模块", config->FGNvngxReplacement, nvngxOptions);
            ShowTooltip("替代原生 DLSS-G 的后端。");
        }

        // Try to avoid having None selected when the gpu doesn't support DLSSG + some fallbacks
        if (!supportsDlssg && (replaceFgOutputWithNvngx || showNvngxFgDowndown) &&
            config->FGNvngxReplacement.value_or_default() == FGNvngxReplacement::None)
        {
            if (state.nukemsFgFileAvailable)
                config->FGNvngxReplacement.set_volatile_value(FGNvngxReplacement::Nukems);

            else if (state.artursFgFileAvailable)
                config->FGNvngxReplacement.set_volatile_value(FGNvngxReplacement::Arturs);

            else if (FfxApiProxy::IsFGReady(false))
                config->FGNvngxReplacement.set_volatile_value(FGNvngxReplacement::FFX);
        }

        const bool nvngxFgChanged = (replaceFgOutputWithNvngx || showNvngxFgDowndown) &&
                                    state.activeFgNvngx != config->FGNvngxReplacement.value_or_default();
        state.fgSettingsChanged = state.activeFgOutput != config->FGOutput.value_or_default() ||
                                  state.activeFgInput != effectiveInput(config->FGInput.value_or_default()) || nvngxFgChanged;

        if (state.fgSettingsChanged)
        {
            ImGui::Spacing();
            MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.0f, 1.f)),
                               "保存设置并重启后应用更改。");
            ImGui::Spacing();
        }

        const bool dlssgInputOrOutput =
            state.activeFgOutput == FGOutput::DLSSG || state.activeFgInput == FGInput::DLSSG;

        if (!state.externalFrameGeneration &&
            (state.activeFgOutput == FGOutput::DLSSG || config->FGOutput.value_or_default() == FGOutput::DLSSG))
        {
            int modelPreset = static_cast<int>(config->FGDLSSGModelPreset.value_or_default());
            static const char* modelPresets[] = { "驱动默认", "A", "B", "C" };
            if (MenuText::Segmented("DLSS FG 模型", &modelPreset, modelPresets, IM_ARRAYSIZE(modelPresets)))
                config->FGDLSSGModelPreset = static_cast<uint32_t>(modelPreset);
            ShowHelpMarker("仅覆盖本游戏进程读取到的 NVIDIA DLSS-FG 驱动设置，不写入驱动配置文件。选择后需保存设置并重启游戏，由 NGX 初始化时读取。");
        }

        ImGui::BeginDisabled(state.dlssgGameDMFGSupported && config->FGDLSSGOverrideForceDMFG.value_or_default());
        if (state.dlssgMfgMax.has_value() && state.dlssgMfgMax.value() >= 1 && !dlssgInputOrOutput)
        {
            auto maxInterpolationCount = state.dlssgMfgMax.value();

            if (maxInterpolationCount >= 1)
            {
                // 0 follows the game, 1 disables FG; otherwise total = generated + 1.
                int totalMultiplier = config->FGDLSSGOverrideInterpolationCount.has_value()
                    ? config->FGDLSSGOverrideInterpolationCount.value() + 1 : 0;
                const char* multiplierFormat = totalMultiplier == 0 ? "默认 (0)"
                    : totalMultiplier == 1 ? "关闭 (1X)" : "%dX";

                ImGui::PushItemWidth(95.0f * menuResScale);

                if (MenuText::SliderInt("覆盖 DLSS-G 总倍率", &totalMultiplier, 0, maxInterpolationCount + 1,
                                        multiplierFormat, ImGuiSliderFlags_AlwaysClamp))
                {
                    if (totalMultiplier == 0)
                    {
                        config->FGDLSSGOverrideInterpolationCount.reset();
                    }
                    else
                    {
                        const int framesToGenerate = totalMultiplier - 1;
                        LOG_DEBUG("DLSSG Interpolation Count set to: {}", framesToGenerate);
                        config->FGDLSSGOverrideInterpolationCount = framesToGenerate;
                    }

                    StreamlineHooks::updateDlssgOptions();
                }

                ImGui::PopItemWidth();
                ShowHelpMarker("0 为默认，1 为关闭；其余为总倍率，生成帧数＝总倍率－1。");
            }
        }

        ImGui::EndDisabled();

        if (state.dlssgMfgMax.has_value() && state.dlssgMfgMax.value() >= 1 && !dlssgInputOrOutput)
            RenderDlssgTelemetry();

        if (state.dlssgGameDMFGSupported && !dlssgInputOrOutput)
        {
            if (bool dynamicMFG = config->FGDLSSGOverrideForceDMFG.value_or_default();
                MenuText::Checkbox("强制动态多倍插帧", &dynamicMFG))
            {
                config->FGDLSSGOverrideForceDMFG = dynamicMFG;
                StreamlineHooks::updateDlssgOptions();
            }

            ImGui::BeginDisabled(state.dlssgLastSetMode != sl::DLSSGMode::eDynamic);
            static float fpsTarget = config->FGDLSSGFramerateTargetDMFG.value_or_default();
            MenuText::SliderFloat("动态多倍插帧目标帧率", &fpsTarget, 0, 200, "%.0f");

            ShowHelpMarker("生效上限为 0 时自动检测显示器刷新率。");

            if (MenuText::Button("应用目标"))
            {
                config->FGDLSSGFramerateTargetDMFG = fpsTarget;
                StreamlineHooks::updateDlssgOptions();
            }

            ImGui::SameLine(0.0f, 16.0f);

            if (MenuText::Button("重置目标"))
            {
                fpsTarget = 0.0f;
                config->FGDLSSGFramerateTargetDMFG.reset();
            }

            ImGui::EndDisabled();
        }

        const bool showOutputSpecificFGSettings = state.activeFgInput == FGInput::DLSSG ||
                                                  state.activeFgInput == FGInput::FSRFG ||
                                                  state.activeFgInput == FGInput::FSRFG30;

        const bool showHudCutoff = state.activeFgInput == FGInput::NvngxFG || state.activeFgOutput == FGOutput::FSRFG;

        if (showOutputSpecificFGSettings || showHudCutoff)
        {
            ImGui::Spacing();

            if (auto ch = ScopedCollapsingHeader("高级插帧设置"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                if (showOutputSpecificFGSettings)
                {
                    auto fgOutput = reinterpret_cast<IFGFeature_Dx12*>(state.currentFG);
                    if (fgOutput)
                    {
                        ImGui::BeginDisabled(!fgOutput->IsActive());

                        const auto isUsingUIAny = fgOutput->IsUsingUIAny();
                        const auto isUsingHudlessAny = fgOutput->IsUsingHudlessAny();

                        bool disableUI = config->FGDisableUI.value_or_default();
                        ImGui::BeginDisabled(!isUsingUIAny && !disableUI);
                        if (MenuText::Checkbox("禁用界面纹理", &disableUI))
                        {
                            config->FGDisableUI = disableUI;
                            fgOutput->UpdateTarget();
                        }
                        ShowHelpMarker("忽略游戏提供的界面纹理。");
                        ImGui::EndDisabled();

                        bool disableHudless = config->FGDisableHudless.value_or_default();
                        ImGui::BeginDisabled(!isUsingHudlessAny && !disableHudless);
                        if (MenuText::Checkbox("禁用去 HUD 输入", &disableHudless))
                        {
                            config->FGDisableHudless = disableHudless;
                        }
                        ShowHelpMarker("忽略游戏提供的去 HUD 输入。");
                        ImGui::EndDisabled();

                        bool depthValidNow = config->FGDepthValidNow.value_or_default();
                        if (MenuText::Checkbox("深度使用 ValidNow", &depthValidNow))
                            config->FGDepthValidNow = depthValidNow;
                        ShowHelpMarker("会增加显存占用，Uniscaler 需要此设置，其他游戏也可能需要。");

                        bool velocityValidNow = config->FGVelocityValidNow.value_or_default();
                        if (MenuText::Checkbox("运动矢量使用 ValidNow", &velocityValidNow))
                            config->FGVelocityValidNow = velocityValidNow;
                        ShowHelpMarker("会增加显存占用，Uniscaler 需要此设置，其他游戏也可能需要。");

                        bool hudlessValidNow = config->FGHudlessValidNow.value_or_default();
                        if (MenuText::Checkbox("去 HUD 输入使用 ValidNow", &hudlessValidNow))
                            config->FGHudlessValidNow = hudlessValidNow;
                        ShowHelpMarker("会增加显存占用，部分游戏可能需要。");

                        bool firstHudless = config->FGOnlyAcceptFirstHudless.value_or_default();
                        if (MenuText::Checkbox("接受首个去 HUD 输入", &firstHudless))
                            config->FGOnlyAcceptFirstHudless = firstHudless;
                        ShowHelpMarker("源端标记多个去 HUD 资源时，仅使用第一个。");

                        if (bool skipReset = config->FGSkipReset.value_or_default();
                            MenuText::Checkbox("忽略重置信号", &skipReset))
                        {
                            config->FGSkipReset = skipReset;
                        }
                        ShowHelpMarker("忽略插帧输入的重置信号。");

                        ImGui::EndDisabled();

                        ImGui::PushItemWidth(80.0f * menuResScale);
                        auto frameAhead = config->FGAllowedFrameAhead.value_or_default();
                        if (MenuText::InputInt("允许提前帧数", &frameAhead, 1, 1) && frameAhead > 0 && frameAhead < 4)
                        {
                            config->FGAllowedFrameAhead = frameAhead;
                        }
                        ShowHelpMarker("插帧允许领先游戏的帧数。可能减少插帧反复开关，也可能产生问题。");
                        ImGui::PopItemWidth();

                        const char* ftSources[] = { "输入来源", "OptiScaler", "零值" };
                        const char* ftSourceInfos[] = { "使用 DLSS-G 或 FSR 插帧提供的帧耗时。",
                                                        "使用 OptiScaler 计算的帧耗时。",
                                                        "让 XeFG 自行处理帧耗时。" };

                        // Two sources are always offered; XeFG adds its own third. The list never
                        // exceeds three, so a single-select group fits and keeps each source's note.
                        const int currentSourceCount = state.activeFgOutput == FGOutput::XeFG ? 3 : 2;
                        int previousSet = (int) config->FTInput.value_or_default();
                        previousSet = std::clamp(previousSet, 0, IM_ARRAYSIZE(ftSources) - 1);
                        int currentSet = previousSet;

                        if (MenuText::Segmented("帧耗时输入来源", &currentSet, ftSources, currentSourceCount,
                                                nullptr, nullptr, ftSourceInfos))
                        {
                            LOG_DEBUG("FTInput has changed {} -> {}", ftSources[previousSet], ftSources[currentSet]);
                            config->FTInput = (FrameTimeSource) currentSet;
                        }

                        ShowHelpMarker("选择帧耗时来源，可能改善帧调度和卡顿。");
                    }
                }

                if (showHudCutoff)
                {
                    float fgHudCutoff = config->FGHudCutoff.value_or_default();
                    if (MenuText::SliderFloat("界面透明度截断", &fgHudCutoff, 0.00f, 1.0f, "%.2f"))
                        config->FGHudCutoff = fgHudCutoff;

                    ShowHelpMarker("截断界面透明度以辅助插值，可用界面检测视图观察差异。0 为自动。");
                }
            }
        }
    }
}

void MenuCommon::RenderFrameGenerationAdvancedSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    if (state.externalFrameGeneration || state.activeFgInput == FGInput::ForceXeLL)
        return;
    auto fgOutput = reinterpret_cast<IFGFeature_Dx12*>(state.currentFG);
    if (((state.activeFgOutput == FGOutput::FSRFG || state.activeFgOutput == FGOutput::XeFG ||
          state.activeFgOutput == FGOutput::DLSSG) &&
         state.activeFgInput != FGInput::NoFG && state.activeFgInput != FGInput::NvngxFG) &&
        fgOutput)
    {
        MenuText::Checkbox("显示检测到的界面", &state.fgHudlessCompare);
        ShowHelpMarker("需要去除 HUD 的纹理与最终画面对比；只有界面元素应显示粉红色。");

        const auto isUsingUIAny = fgOutput->IsUsingUIAny();

        ImGui::BeginDisabled(!isUsingUIAny);

        if (bool drawUIOverFG = config->FGDrawUIOverFG.value_or_default();
            MenuText::Checkbox("叠加界面纹理", &drawUIOverFG))
        {
            config->FGDrawUIOverFG = drawUIOverFG;
        }
        ShowHelpMarker("将界面资源绘制到最终画面上；界面缺失时可启用。");

        ImGui::EndDisabled();

        ImGui::BeginDisabled(!isUsingUIAny || !config->FGDrawUIOverFG.value_or_default());

        if (bool uiPremultipliedAlpha = config->FGUIPremultipliedAlpha.value_or_default();
            MenuText::Checkbox("界面预乘 alpha", &uiPremultipliedAlpha))
        {
            config->FGUIPremultipliedAlpha = uiPremultipliedAlpha;
        }
        ShowHelpMarker("界面过淡时可关闭。");

        ImGui::EndDisabled();
    }
}

void MenuCommon::RenderFrameGenerationRuntimeSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& currentFeature = ctx.currentFeature;
    auto& menuResScale = ctx.menuResScale;
    auto& primaryGpu = *ctx.primaryGpu;
    auto fgOutput = state.currentFG;

    const UiTargetMode uiTargetMode = getUiTargetMode();
    const bool outputIsHdr = uiTargetMode != UiTargetMode::SDR;

    if (config->IsStarRailInputProfile() && !state.externalFrameGeneration &&
        ((state.activeFgInput == FGInput::Upscaler && state.activeFgOutput == FGOutput::DLSSG) ||
         (config->FGInput.value_or_default() == FGInput::Upscaler && config->FGOutput.value_or_default() == FGOutput::DLSSG)))
    {
        const bool taaReplacement = config->TaaMode.value_or_default() == taa::Mode::Replace;
        bool resident = config->StarRailForceFGResident.ObservedValue();
        ImGui::BeginDisabled(taaReplacement);
        if (MenuText::Checkbox("强制 FG 常驻（崩铁）", &resident))
            config->StarRailForceFGResident = resident;
        ImGui::EndDisabled();
        ShowHelpMarker("资源短暂缺失时保留插帧会话。缺少当前帧深度或运动时显示原始帧，输入恢复后继续插帧；不重复旧画面。");
        if (taaReplacement) MenuText::TextDisabled("TAA 模式下不支持强制常驻。");
    }

    // Keep the Genshin multiplier directly below its enable request. Readiness
    // selects the original capability source; editing still changes only the
    // saved request and cannot admit FG work or claim measured output.
    static const bool genshinProcess = GameRouting::IsGenshinExecutable(Util::ExePath().wstring());
    const bool genshinDlssgRequested = genshinProcess && !state.externalFrameGeneration &&
        ((state.activeFgInput == FGInput::Upscaler && state.activeFgOutput == FGOutput::DLSSG) ||
         (config->FGInput.value_or_default() == FGInput::Upscaler && config->FGOutput.value_or_default() == FGOutput::DLSSG));
    const bool dlssgRuntimeControlsReady = state.activeFgOutput == FGOutput::DLSSG &&
        state.activeFgInput != FGInput::NoFG && state.currentFGSwapchain != nullptr &&
        StreamlineProxy::LoadStreamline() && fgOutput;
    // The user's request must remain editable after disable/teardown or a
    // temporary loss of authenticated guides. This does not admit any work.
    if (genshinDlssgRequested)
    {
        bool requested = config->FGEnabled.value_or_default();
        ImGui::BeginDisabled(state.api == Vulkan);
        if (MenuText::Checkbox("启用帧生成##genshinRequest", &requested))
        {
            config->FGEnabled = requested;
            LOG_DEBUG("Genshin FG request set FGEnabled: {}", requested);
            if (requested)
            {
                state.fgChanged = true;
            }
        }
        ImGui::EndDisabled();
        ShowHelpMarker("请求启用帧生成；实际插帧仍需当前画面的深度、运动与呈现链路就绪。");
        const int maxInterpolationCount = dlssgRuntimeControlsReady
            ? fgOutput->GetMaxInterpolationCount()
            : state.dlssgMfgMax.value_or(0);
        const int savedFrames = config->FGDLSSGInterpolationCount.value_or_default();
        const bool hasMultiplierRange = maxInterpolationCount > 1;
        const bool dynamicMFG = config->FGDLSSGForceDMFG.value_or_default();
        const bool canEditMultiplier = hasMultiplierRange && state.api != Vulkan && !dynamicMFG;
        int totalMultiplier = savedFrames + 1;
        // With unknown capability the disabled slider has no synthetic range.
        const int minimum = hasMultiplierRange ? 2 : totalMultiplier;
        const int maximum = hasMultiplierRange ? maxInterpolationCount + 1 : totalMultiplier;
        ImGui::BeginDisabled(!canEditMultiplier);
        ImGui::PushItemWidth(95.0f * menuResScale);
        if (MenuText::SliderInt(dlssgRuntimeControlsReady
                ? "帧生成倍数###总倍率##DLSSG"
                : "帧生成倍数###请求总倍率##genshinDlssg", &totalMultiplier, minimum, maximum, "%dX",
                                ImGuiSliderFlags_AlwaysClamp) && canEditMultiplier)
        {
            const int framesToGenerate = totalMultiplier - 1;
            config->FGDLSSGInterpolationCount = framesToGenerate;
            LOG_DEBUG("Genshin DLSSG requested interpolation count set to: {}", framesToGenerate);
        }
        ImGui::PopItemWidth();
        ImGui::EndDisabled();
        ShowHelpMarker("设置 DLSS-G 保存请求；不代表实际插帧。生成帧数＝总倍率－1。");
        const char* genshinStatusHint = state.api == Vulkan
            ? "Vulkan 暂不支持此帧生成路径。"
            : !hasMultiplierRange ? "尚未确认可调倍率范围；保留已保存请求。"
            : dynamicMFG ? "动态多倍插帧已启用，手动倍率不可修改。"
            : !dlssgRuntimeControlsReady ? "当前原神 FG 输出尚未就绪，正在保留原生画面。"
            : "仅修改保存请求；实际插帧仍需输出链路就绪。";
        MenuText::TextDisabled("当前 DLSS-G 状态：%s", FgRuntimeText(ctx.fgStatus));
        ShowHelpMarker(genshinStatusHint);
    }

    // FSR FG controls
    if (state.activeFgOutput == FGOutput::FSRFG && state.activeFgInput != FGInput::NoFG &&
        state.currentFGSwapchain != nullptr)
    {
        if (state.activeFgInput != FGInput::Upscaler ||
            (currentFeature != nullptr && !currentFeature->IsFrozen()) && FfxApiProxy::IsFGReady())
        {
            MenuText::SeparatorText("帧生成（FSR）");

            if (_ffxFGIndex < 0)
                _ffxFGIndex = config->FfxFGIndex.value_or_default();

            if (state.ffxFGVersionNames.size() > 0)
            {
                const int ffxFgCount = (int) state.ffxFGVersionIds.size();
                if (ffxFgCount > 0 && ffxFgCount < 5)
                {
                    // Short SDK list: fold into a group; the pending choice still commits via 切换插帧.
                    std::vector<std::string> labels;
                    std::vector<const char*> labelPointers;
                    labels.reserve((size_t) ffxFgCount);
                    for (int n = 0; n < ffxFgCount; ++n)
                        labels.push_back(StrFmt("FSR %s", state.ffxFGVersionNames[n]));
                    for (const auto& label : labels)
                        labelPointers.push_back(label.c_str());

                    int choice = _ffxFGIndex;
                    if (MenuText::Segmented("FFX 插帧", &choice, labelPointers.data(), ffxFgCount))
                        _ffxFGIndex = choice;
                }
                else
                {
                    ImGui::PushItemWidth(135.0f * menuResScale);

                    auto currentName = StrFmt("FSR %s", state.ffxFGVersionNames[_ffxFGIndex]);
                    if (MenuText::BeginCombo("FFX 插帧", currentName.c_str()))
                    {
                        for (int n = 0; n < state.ffxFGVersionIds.size(); n++)
                        {
                            auto name = StrFmt("FSR %s", state.ffxFGVersionNames[n]);
                            if (MenuText::Selectable(name.c_str(), config->FfxFGIndex.value_or_default() == n))
                                _ffxFGIndex = n;
                        }

                        ImGui::EndCombo();
                    }
                    ImGui::PopItemWidth();
                }

                ShowHelpMarker("FFX SDK 报告的插帧后端列表");

                if (MenuText::Button("切换插帧") && _ffxFGIndex != config->FfxFGIndex.value_or_default())
                {
                    config->FfxFGIndex = _ffxFGIndex;
                    state.fgChanged = true;
                    state.scChanged = true;
                }
            }

            bool fgActive = config->FGEnabled.value_or_default();
            if (MenuText::Checkbox("启用##2", &fgActive))
            {
                config->FGEnabled = fgActive;
                LOG_DEBUG("FGEnabled set FGEnabled: {}", fgActive);

                if (config->FGEnabled.value_or_default())
                    state.fgChanged = true;
            }
            ShowHelpMarker("启用帧生成");

            bool fgAsync = config->FGAsync.value_or_default();
            if (MenuText::Checkbox("允许异步", &fgAsync))
            {
                config->FGAsync = fgAsync;

                if (config->FGEnabled.value_or_default())
                {
                    state.fgChanged = true;
                    state.scChanged = true;
                    LOG_DEBUG("Async set FGChanged");
                }
            }
            ShowHelpMarker("异步可能改善插帧性能，但可能崩溃，特别是同时启用 HUD 修正时。");

            bool fgDV = config->FGDebugView.value_or_default();
            if (MenuText::Checkbox("调试视图##2", &fgDV))
            {
                config->FGDebugView = fgDV;

                if (config->FGEnabled.value_or_default())
                {
                    state.fgChanged = true;
                    LOG_DEBUG("DebugView set FGChanged");
                }
            }
            ShowHelpMarker("FSR 3.1 插帧调试视图：上方为游戏运动矢量、深度、光流运动矢量；中间为生成帧；下方为遮挡解除遮罩、无界面插值源和去 HUD 资源。");

            if (state.currentFG && state.currentFG->Version().major > 3)
            {
                if (bool fgwm = config->FSRFGEnableWatermark.value_or_default();
                    MenuText::Checkbox("启用水印", &fgwm))
                {
                    LOG_DEBUG("FSRFGEnableWatermark set FGWatermark: {}", fgwm);
                    config->FSRFGEnableWatermark = fgwm;
                }

                ShowHelpMarker("更改后请保存设置，下次启动生效。");
            }

            ImGui::Spacing();

            if (auto ch = ScopedCollapsingHeader("扩展 FSR 插帧设置"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                MenuText::CheckboxInline("仅显示生成帧", &state.fgOnlyGenerated);
                ShowHelpMarker("仅显示 FSR 3.1 生成的帧。");

                ImGui::SameLine(0.0f, 16.0f);
                auto debugResetLines = config->FGDebugResetLines.value_or_default();
                if (MenuText::Checkbox("调试重置线", &debugResetLines))
                {
                    config->FGDebugResetLines = debugResetLines;
                    LOG_DEBUG("Enabled set FGDebugLines: {}", debugResetLines);
                }
                ShowHelpMarker("绘制插值跳过线。");

                auto debugTearLines = config->FGDebugTearLines.value_or_default();
                if (MenuText::CheckboxInline("调试撕裂线", &debugTearLines))
                {
                    config->FGDebugTearLines = debugTearLines;
                    LOG_DEBUG("Enabled set FGDebugLines: {}", debugTearLines);
                }
                ShowHelpMarker("绘制撕裂与插值跳过线。");

                ImGui::SameLine(0.0f, 16.0f);
                auto debugPacingLines = config->FGDebugPacingLines.value_or_default();
                if (MenuText::Checkbox("调试调度线", &debugPacingLines))
                {
                    config->FGDebugPacingLines = debugPacingLines;
                    LOG_DEBUG("Enabled set FGDebugLines: {}", debugPacingLines);
                }
                ShowHelpMarker("绘制帧调度线。");

                ImGui::Spacing();
                if (MenuText::TreeNode("插帧矩形设置"))
                {
                    ImGui::PushItemWidth(95.0f * menuResScale);
                    int rectLeft = config->FGRectLeft.value_or(0);
                    if (MenuText::InputInt("矩形左边", &rectLeft))
                        config->FGRectLeft = rectLeft;
                    ShowHelpMarker("调整插帧区域，适配带黑边的画面。");

                    ImGui::SameLine(0.0f, 16.0f);
                    int rectTop = config->FGRectTop.value_or(0);
                    if (MenuText::InputInt("矩形上边", &rectTop))
                        config->FGRectTop = rectTop;
                    ShowHelpMarker("调整插帧区域，适配带黑边的画面。");

                    int rectWidth = config->FGRectWidth.value_or(0);
                    if (MenuText::InputInt("矩形宽度", &rectWidth))
                        config->FGRectWidth = rectWidth;
                    ShowHelpMarker("调整插帧区域，适配带黑边的画面。");

                    ImGui::SameLine(0.0f, 16.0f);
                    int rectHeight = config->FGRectHeight.value_or(0);
                    if (MenuText::InputInt("矩形高度", &rectHeight))
                        config->FGRectHeight = rectHeight;
                    ShowHelpMarker("调整插帧区域，适配带黑边的画面。");

                    ImGui::PopItemWidth();

                    ImGui::BeginDisabled(!config->FGRectLeft.has_value() && !config->FGRectTop.has_value() &&
                                         !config->FGRectWidth.has_value() && !config->FGRectHeight.has_value());

                    if (MenuText::Button("重置插帧矩形"))
                    {
                        config->FGRectLeft.reset();
                        config->FGRectTop.reset();
                        config->FGRectWidth.reset();
                        config->FGRectHeight.reset();
                    }

                    ShowHelpMarker("恢复插帧矩形默认值。");

                    ImGui::EndDisabled();
                    ImGui::TreePop();
                }

                auto fg = state.currentFG;
                if (fg != nullptr && strcmp(fg->Name(), "FSR-FG") == 0 &&
                    FfxApiProxy::VersionDx12_FG() >= feature_version { 3, 1, 3 })
                {
                    ImGui::Spacing();

                    if (MenuText::TreeNode("帧调度调优"))
                    {
                        auto fptEnabled = config->FGFramePacingTuning.value_or_default();
                        if (MenuText::Checkbox("启用调优", &fptEnabled))
                        {
                            config->FGFramePacingTuning = fptEnabled;
                            state.fsrfgFramePaceTuningChanged = true;
                        }

                        ImGui::BeginDisabled(!config->FGFramePacingTuning.value_or_default());

                        ImGui::PushItemWidth(115.0f * menuResScale);
                        auto fptSafetyMargin = config->FGFPTSafetyMarginInMs.value_or_default();
                        if (MenuText::InputFloat("安全余量（ms）", &fptSafetyMargin, 0.01f, 0.1f, "%.2f"))
                            config->FGFPTSafetyMarginInMs = fptSafetyMargin;
                        ShowHelpMarker("安全余量，单位毫秒。FSR 默认 0.1ms，OptiScaler 默认 0.01ms。");

                        auto fptVarianceFactor = config->FGFPTVarianceFactor.value_or_default();
                        if (MenuText::SliderFloat("方差系数", &fptVarianceFactor, 0.0f, 1.0f, "%.2f"))
                            config->FGFPTVarianceFactor = fptVarianceFactor;
                        ShowHelpMarker("FSR 默认 0.1，OptiScaler 默认 0.3。");
                        ImGui::PopItemWidth();

                        auto fpHybridSpin = config->FGFPTAllowHybridSpin.value_or_default();
                        if (MenuText::Checkbox("启用混合自旋", &fpHybridSpin))
                            config->FGFPTAllowHybridSpin = fpHybridSpin;
                        ShowHelpMarker("允许帧调度自旋锁休眠以降低 CPU 占用，帧率提升可能更慢。");

                        ImGui::PushItemWidth(115.0f * menuResScale);
                        auto fptHybridSpinTime = config->FGFPTHybridSpinTime.value_or_default();
                        if (MenuText::SliderInt("混合自旋时间", &fptHybridSpinTime, 0, 100))
                            config->FGFPTHybridSpinTime = fptHybridSpinTime;
                        ShowHelpMarker("混合自旋启用时的自旋时长，以计时器分辨率单位计算。不建议低于 2，否则容易超时。");
                        ImGui::PopItemWidth();

                        auto fpWaitForSingleObjectOnFence =
                            config->FGFPTAllowWaitForSingleObjectOnFence.value_or_default();
                        if (MenuText::Checkbox("使用 fence 事件等待", &fpWaitForSingleObjectOnFence))
                        {
                            config->FGFPTAllowWaitForSingleObjectOnFence = fpWaitForSingleObjectOnFence;
                        }
                        ShowHelpMarker("等待 fence 值时使用 WaitForSingleObject，而非持续自旋。");

                        if (MenuText::Button("应用计时更改"))
                            state.fsrfgFramePaceTuningChanged = true;

                        ImGui::EndDisabled();
                        ImGui::TreePop();
                    }
                }

                ImGui::Spacing();
                ImGui::Spacing();
            }
        }
    }

    // XeFG controls
    if (state.activeFgOutput == FGOutput::XeFG && state.activeFgInput != FGInput::NoFG &&
        state.activeFgInput != FGInput::ForceXeLL && state.currentFGSwapchain != nullptr && XeFGProxy::InitXeFG() &&
        fgOutput)
    {
        MenuText::SeparatorText("帧生成（XeFG）");

        bool ignoreChecks = config->FGXeFGIgnoreInitChecks.value_or_default();

        bool nativeAA = false;
        if (state.activeFgInput == FGInput::Upscaler && currentFeature != nullptr)
            nativeAA = currentFeature->RenderWidth() == currentFeature->DisplayWidth();

        const bool correctMVs = fgOutput->IsLowResMV() || nativeAA ||
                                (State::Instance().gameQuirks & GameQuirk::ForceFGRenderSizeMVs) || ignoreChecks;

        if (!correctMVs || state.realExclusiveFullscreen)
        {
            config->FGEnabled.reset();
            config->FGXeFGDebugView.reset();
        }

        const bool restartNeeded = config->FGXeFGDepthInverted.value_or_default() != fgOutput->IsInvertedDepth() ||
                                   config->FGXeFGJitteredMV.value_or_default() != fgOutput->IsJitteredMVs() ||
                                   config->FGXeFGHighResMV.value_or_default() == fgOutput->IsLowResMV();

        bool cantActivate = false;
        if (restartNeeded)
        {
            MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)),
                               "请重启游戏以应用正确的 XeFG 设置。");
        }
        else
        {
            if (!correctMVs)
                MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.f, 1.f)),
                                   "需要关闭膨胀运动矢量。");

            if (!ignoreChecks && state.realExclusiveFullscreen)
            {
                cantActivate = true;
                MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.f, 1.f)), "需要无边框显示模式。");
            }

            if (!ignoreChecks && outputIsHdr)
            {
                if (state.currentSwapchainDesc.BufferDesc.Format >= DXGI_FORMAT_R32G32B32A32_TYPELESS &&
                    state.currentSwapchainDesc.BufferDesc.Format <= DXGI_FORMAT_R16G16B16A16_SINT)
                {
                    cantActivate = true;
                    MenuText::TextColored(toneMapColor(ImVec4(1.0f, 0.0f, 0.0f, 1.f)), "XeFG 仅支持 HDR10。");
                }
            }
        }

        if (!correctMVs || cantActivate || ignoreChecks)
        {
            if (MenuText::Checkbox("忽略初始化检查", &ignoreChecks))
                config->FGXeFGIgnoreInitChecks = ignoreChecks;

            ShowHelpMarker("忽略 XeFG 前置检查。不要用它跳过虚幻引擎游戏的运动矢量尺寸警告，可能崩溃或降低画质。");
        }

        ImGui::BeginDisabled(!correctMVs || cantActivate);

        bool fgActive = config->FGEnabled.value_or_default();
        if (MenuText::Checkbox("启用##3", &fgActive))
        {
            config->FGEnabled = fgActive;
            LOG_DEBUG("Enabled set FGEnabled: {}", fgActive);

            if (config->FGEnabled.value_or_default())
                state.fgChanged = true;
        }

        ShowHelpMarker("启用帧生成");

        auto maxInterpolationCount = fgOutput->GetMaxInterpolationCount();

        if (maxInterpolationCount > 1)
        {
            // Keep the saved request visible even before the provider applies it.
            int totalMultiplier = config->FGXeFGInterpolationCount.value_or_default() + 1;

            ImGui::PushItemWidth(95.0f * menuResScale);

            if (MenuText::SliderInt("总倍率##XeFG", &totalMultiplier, 2, maxInterpolationCount + 1, "%dX",
                                    ImGuiSliderFlags_AlwaysClamp))
            {
                const int framesToGenerate = totalMultiplier - 1;
                LOG_DEBUG("XeFG Interpolation Count set to: {}", framesToGenerate);
                state.fgChanged = true;
                config->FGXeFGInterpolationCount = framesToGenerate;
            }

            ImGui::PopItemWidth();

            ShowHelpMarker("设置 XeFG 保存请求；不代表实际插帧。生成帧数＝总倍率－1。");
        }

        ImGui::BeginDisabled(!fgOutput->IsUsingHudlessAny() || XeFGProxy::SetUiCompositionState() == nullptr);
        bool fgCompositeUI = config->FGXeFGUIComposition.value_or_default();
        if (MenuText::Checkbox("界面合成", &fgCompositeUI))
            config->FGXeFGUIComposition = fgCompositeUI;

        ShowHelpMarker("关闭 HUD／界面插值，恢复旧 XeFG 2 行为，可修正透明界面伪影。");
        ImGui::EndDisabled();

        bool fgDV = config->FGXeFGDebugView.value_or_default();
        if (MenuText::Checkbox("调试视图##2", &fgDV))
        {
            config->FGXeFGDebugView = fgDV;

            if (config->FGXeFGDebugView.value_or_default())
            {
                state.fgChanged = true;
                LOG_DEBUG("DebugView set FGChanged");
            }
        }
        ShowHelpMarker("启用 XeFG 调试视图。");

        ImGui::EndDisabled();

        bool fgBorderless = config->FGXeFGForceBorderless.value_or_default();
        if (MenuText::Checkbox("强制无边框", &fgBorderless))
            config->FGXeFGForceBorderless = fgBorderless;

        ShowHelpMarker("强制无边框显示。建议游戏全屏分辨率与显示器一致；可能影响稳定性。需要重启游戏。");

        // Disable this for now
        // ImGui::SameLine(0.0f, 16.0f);
        // MenuText::Checkbox("仅显示生成帧##2", &state.fgOnlyGenerated);
        // ShowHelpMarker("仅显示 XeFG 生成帧。");

        ImGui::Spacing();
        if (auto ch = ScopedCollapsingHeader("扩展 XeFG 设置"); ch.IsHeaderOpen())
        {
            ImGui::Spacing();
            if (MenuText::TreeNode("矩形设置"))
            {
                ImGui::PushItemWidth(95.0f * menuResScale);
                int rectLeft = config->FGRectLeft.value_or(0);
                if (MenuText::InputInt("矩形左边##2", &rectLeft))
                    config->FGRectLeft = rectLeft;
                ShowHelpMarker("调整插帧区域，适配带黑边的画面。");

                ImGui::SameLine(0.0f, 16.0f);
                int rectTop = config->FGRectTop.value_or(0);
                if (MenuText::InputInt("矩形上边##2", &rectTop))
                    config->FGRectTop = rectTop;
                ShowHelpMarker("调整插帧区域，适配带黑边的画面。");

                int rectWidth = config->FGRectWidth.value_or(0);
                if (MenuText::InputInt("矩形宽度##2", &rectWidth))
                    config->FGRectWidth = rectWidth;
                ShowHelpMarker("调整插帧区域，适配带黑边的画面。");

                ImGui::SameLine(0.0f, 16.0f);
                int rectHeight = config->FGRectHeight.value_or(0);
                if (MenuText::InputInt("矩形高度##2", &rectHeight))
                    config->FGRectHeight = rectHeight;
                ShowHelpMarker("调整插帧区域，适配带黑边的画面。");

                ImGui::PopItemWidth();

                ImGui::BeginDisabled(!config->FGRectLeft.has_value() && !config->FGRectTop.has_value() &&
                                     !config->FGRectWidth.has_value() && !config->FGRectHeight.has_value());

                if (MenuText::Button("重置插帧矩形##2"))
                {
                    config->FGRectLeft.reset();
                    config->FGRectTop.reset();
                    config->FGRectWidth.reset();
                    config->FGRectHeight.reset();
                }

                ShowHelpMarker("恢复插帧矩形默认值##2");

                ImGui::EndDisabled();
                ImGui::TreePop();
            }

            ImGui::Spacing();
            ImGui::Spacing();
        }
    }

    // DLSSG controls
    if (dlssgRuntimeControlsReady)
    {
        MenuText::SeparatorText("帧生成（DLSS-G）");

        if (state.activeFgNvngx == FGNvngxReplacement::None && (state.hdrOutputActive && outputIsHdr))
        {
            if (state.currentSwapchainDesc.BufferDesc.Format >= DXGI_FORMAT_R32G32B32A32_TYPELESS &&
                state.currentSwapchainDesc.BufferDesc.Format <= DXGI_FORMAT_R16G16B16A16_SINT)
            {
                MenuText::TextColored(toneMapColor(ImVec4(1.0f, 0.0f, 0.0f, 1.f)), "DLSS-G 仅支持 HDR10。");
            }
        }

        if (!genshinDlssgRequested)
        {
            MenuText::Text("当前 DLSS-G 状态：");
            ImGui::SameLine();
            MenuText::Text("%s", FgRuntimeText(ctx.fgStatus));

            bool fgActive = config->FGEnabled.value_or_default();
            if (MenuText::Checkbox("启用##4", &fgActive))
            {
                config->FGEnabled = fgActive;
                LOG_DEBUG("Enabled set FGEnabled: {}", fgActive);

                if (config->FGEnabled.value_or_default())
                    state.fgChanged = true;
            }

            ShowHelpMarker("启用帧生成");

        }

        auto maxInterpolationCount = fgOutput->GetMaxInterpolationCount();

        if (maxInterpolationCount > 1)
        {
            if (!genshinDlssgRequested)
            {
                ImGui::BeginDisabled(config->FGDLSSGForceDMFG.value_or_default());
                // Keep the saved request visible even before the provider applies it.
                int totalMultiplier = config->FGDLSSGInterpolationCount.value_or_default() + 1;

                ImGui::PushItemWidth(95.0f * menuResScale);

                if (MenuText::SliderInt("帧生成倍数###总倍率##DLSSG", &totalMultiplier, 2, maxInterpolationCount + 1, "%dX",
                                        ImGuiSliderFlags_AlwaysClamp))
                {
                    const int framesToGenerate = totalMultiplier - 1;
                    LOG_DEBUG("DLSSG Interpolation Count set to: {}", framesToGenerate);
                    config->FGDLSSGInterpolationCount = framesToGenerate;
                }

                ImGui::PopItemWidth();

                ShowHelpMarker("设置 DLSS-G 保存请求；不代表实际插帧。生成帧数＝总倍率－1。");

                ImGui::EndDisabled();
            }

            if (fgOutput->GetDMFGSupport())
            {
                if (bool dynamicMFG = config->FGDLSSGForceDMFG.value_or_default();
                    MenuText::Checkbox("强制动态多倍插帧", &dynamicMFG))
                {
                    config->FGDLSSGForceDMFG = dynamicMFG;
                }

                ImGui::BeginDisabled(!config->FGDLSSGForceDMFG.value_or_default());
                static float fpsTarget = config->FGDLSSGFramerateTargetDMFG.value_or_default();
                MenuText::SliderFloat("动态多倍插帧目标帧率", &fpsTarget, 0, 200, "%.0f");

                ShowHelpMarker("生效上限为 0 时自动检测显示器刷新率。");

                if (MenuText::Button("应用目标"))
                {
                    config->FGDLSSGFramerateTargetDMFG = fpsTarget;
                }

                ImGui::SameLine(0.0f, 16.0f);

                if (MenuText::Button("重置目标"))
                {
                    fpsTarget = 0.0f;
                    config->FGDLSSGFramerateTargetDMFG.reset();
                }

                ImGui::EndDisabled();
            }
        }

    }

    // OptiFG
    if (state.api != API::Vulkan && state.currentFGSwapchain != nullptr && state.activeFgInput == FGInput::Upscaler)
    {
        SeparatorWithHelpMarker("帧生成（OptiFG）", "使用超分数据进行插帧");

        if (currentFeature != nullptr && !currentFeature->IsFrozen() &&
            ((state.activeFgOutput == FGOutput::FSRFG && FfxApiProxy::IsFGReady()) ||
             (state.activeFgOutput == FGOutput::XeFG && XeFGProxy::Module() != nullptr) ||
             (state.activeFgOutput == FGOutput::DLSSG && StreamlineProxy::Module() != nullptr)))
        {
            if (!Config::Instance()->FGDisableHUDFix.value_or_default() &&
                state.swapchainInteropApi == SwapchainInteropApi::None)
            {
                bool fgHudfix = config->FGHUDFix.value_or_default();

                if (MenuText::Checkbox("HUD 修正", &fgHudfix))
                {
                    config->FGHUDFix = fgHudfix;
                    LOG_DEBUG("Enabled set FGHUDFix: {}", fgHudfix);
                    state.clearCapturedHudlesses = true;
                    state.fgChanged = true;
                }

                ShowHelpMarker("修正 HUD 稳定性，可能导致崩溃。");

                ImGui::BeginDisabled(!config->FGHUDFix.value_or_default());

                ImGui::PushItemWidth(95.0f * menuResScale);
                int hudFixLimit = config->FGHUDLimit.value_or_default();
                if (MenuText::InputInt("上限", &hudFixLimit))
                {
                    if (hudFixLimit < 1)
                        hudFixLimit = 1;
                    else if (hudFixLimit > 999)
                        hudFixLimit = 999;

                    config->FGHUDLimit = hudFixLimit;
                    LOG_DEBUG("Enabled set FGHUDLimit: {}", hudFixLimit);
                }
                ShowHelpMarker("延后去 HUD 资源捕获，过高可能崩溃。");
                ImGui::PopItemWidth();

                ImGui::SameLine(0.0f, 16.0f);
                if (MenuText::Button("分辨率##2"))
                    _showHudlessWindow = !_showHudlessWindow;

                auto immediate = config->FGImmediateCapture.value_or_default();
                if (MenuText::Checkbox("立即捕获", &immediate))
                {
                    LOG_DEBUG("Enabled set FGImmediateCapture: {}", immediate);
                    config->FGImmediateCapture = immediate;
                }
                ShowHelpMarker("在着色器执行前捕获，提高找到去 HUD 资源的机会，也可能捕获无关资源。");

                ImGui::EndDisabled();

                auto hudExtended = config->FGHUDFixExtended.value_or_default();
                if (MenuText::Checkbox("扩展检查", &hudExtended))
                {
                    LOG_DEBUG("Enabled set FGHUDFixExtended: {}", hudExtended);
                    config->FGHUDFixExtended = hudExtended;
                }
                ShowHelpMarker("扩展去 HUD 资源格式检查，可能崩溃或降低性能。");
            }

            ImGui::Spacing();
            if (auto orientCh = ScopedCollapsingHeader("方向与深度修正（高级）###optifg-orient"); orientCh.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                bool depthScale = config->FGEnableDepthScale.value_or_default();
                if (MenuText::Checkbox("缩放深度以修正 DLSS 光线重建", &depthScale))
                    config->FGEnableDepthScale = depthScale;
                ShowHelpMarker("修正 DLSS 光线重建的错误深度输入。");

                bool resourceFlip = config->FGResourceFlip.value_or_default();
                if (MenuText::Checkbox("旧版统一翻转", &resourceFlip))
                {
                    config->FGResourceFlip = resourceFlip;
                    state.fgChanged = true;
                }
                ShowHelpMarker("为下方选择沿用的项目同时翻转深度贴图、运动贴图并取反运动 Y。独立设置不受影响。");

                bool resourceFlipOffset = config->FGResourceFlipOffset.value_or_default();
                if (MenuText::Checkbox("翻转时使用偏移", &resourceFlipOffset))
                {
                    config->FGResourceFlipOffset = resourceFlipOffset;
                    state.fgChanged = true;
                }
                ShowHelpMarker("上下翻转时从纹理底部读取有效区域；只取反运动分量时不使用偏移。");

                const auto orientationOverride = [&](const char* label, auto& setting) {
                    int selected = setting.has_value() ? (setting.value() ? 2 : 1) : 0;
                    const char* choices[] = {"沿用旧设置", "关闭", "开启"};
                    if (MenuText::Segmented(label, &selected, choices, IM_ARRAYSIZE(choices)))
                    {
                        if (selected == 0) setting = std::nullopt;
                        else setting = selected == 2;
                        state.fgChanged = true;
                    }
                };
                orientationOverride("FG 深度贴图上下翻转", config->FGDepthTextureFlipY);
                orientationOverride("FG 运动贴图上下翻转", config->FGMotionTextureFlipY);
                orientationOverride("FG 运动 Y 分量取反", config->FGMotionYInverted);
                ShowHelpMarker("贴图上下翻转改变采样行，Y 分量取反改变运动方向；三项仅作用于 FG，独立于 NR。修改后重建 FG 输入。");
                const auto fgOrientation = framegen::ResolveGuideOrientation(*config, state.currentFG && state.currentFG->PreparedRasterGuides());
                MenuText::TextDisabled("FG 当前方向：深度翻转 %s / 运动翻转 %s / Y 取反 %s",
                    fgOrientation.depthFlipY ? "开启" : "关闭",
                    fgOrientation.motionFlipY ? "开启" : "关闭",
                    fgOrientation.motionYInverted ? "开启" : "关闭");
            }

            ImGui::Spacing();

            if (auto ch = ScopedCollapsingHeader("高级 OptiFG 设置"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};

                if (!Config::Instance()->FGDisableHUDFix.value_or_default() &&
                    state.swapchainInteropApi == SwapchainInteropApi::None)
                {
                    ImGui::Spacing();

                    auto rb = config->FGResourceBlocking.value_or_default();
                    if (MenuText::Checkbox("资源屏蔽", &rb))
                    {
                        config->FGResourceBlocking = rb;
                        LOG_DEBUG("Enabled set FGResourceBlocking: {}", rb);
                    }
                    ShowHelpMarker("屏蔽少用资源作为去 HUD 输入，减少闪烁等问题。切换 HUD 修正会重置屏蔽列表。");

                    auto rrc = config->FGRelaxedResolutionCheck.value_or_default();
                    if (MenuText::Checkbox("放宽资源检查", &rrc))
                    {
                        config->FGRelaxedResolutionCheck = rrc;
                        LOG_DEBUG("Enabled set FGRelaxedResolutionCheck: {}", rrc);
                    }
                    ShowHelpMarker("去 HUD 输入的分辨率检查放宽 32 像素，适合部分分辨率和比例下带黑边的游戏。");

                    ImGui::BeginDisabled(state.fgResetCapturedResources);
                    ImGui::PushItemWidth(95.0f * menuResScale);
                    if (MenuText::CheckboxInline("插帧创建列表", &state.fgCaptureResources))
                    {
                        if (!state.fgCaptureResources)
                            config->FGHUDLimit = 1;
                        else
                            state.fgOnlyUseCapturedResources = false;
                    }

                    ImGui::SameLine(0.0f, 16.0f);
                    if (MenuText::CheckboxInline("插帧使用列表", &state.fgOnlyUseCapturedResources))
                    {
                        if (state.fgCaptureResources)
                        {
                            state.fgCaptureResources = false;
                            config->FGHUDLimit = 1;
                        }
                    }

                    ImGui::SameLine(0.0f, 8.0f);
                    MenuText::Text("(%d)", state.fgCapturedResourceCount);

                    ImGui::PopItemWidth();

                    ImGui::SameLine(0.0f, 16.0f);

                    if (MenuText::Button("重置列表"))
                    {
                        LOG_DEBUG("Resetting captured resource list");

                        state.fgResetCapturedResources = true;
                        state.fgOnlyUseCapturedResources = false;
                    }

                    ImGui::EndDisabled();

                    ImGui::Spacing();
                    if (MenuText::TreeNode("跟踪设置"))
                    {
                        auto ath = config->FGAlwaysTrackHeaps.value_or_default();
                        if (MenuText::Checkbox("始终跟踪描述符堆", &ath))
                        {
                            config->FGAlwaysTrackHeaps = ath;
                            LOG_DEBUG("Enabled set FGAlwaysTrackHeaps: {}", ath);
                        }
                        ShowHelpMarker("始终跟踪资源，可能降低性能，也可能修正 HUD 修正相关崩溃。");

                        auto disableRTV = config->FGHudfixDisableRTV.value_or_default();
                        if (MenuText::Checkbox("禁用 RTV 跟踪", &disableRTV))
                            config->FGHudfixDisableRTV = disableRTV;
                        ShowHelpMarker("不跟踪 CreateRenderTargetView，可能过滤错误去 HUD 资源。");

                        auto disableSRV = config->FGHudfixDisableSRV.value_or_default();
                        if (MenuText::Checkbox("禁用 SRV 跟踪", &disableSRV))
                            config->FGHudfixDisableSRV = disableSRV;
                        ShowHelpMarker("不跟踪 CreateShaderResourceView，可能过滤错误去 HUD 资源。");

                        auto disableUAV = config->FGHudfixDisableUAV.value_or_default();
                        if (MenuText::Checkbox("禁用 UAV 跟踪", &disableUAV))
                            config->FGHudfixDisableUAV = disableUAV;
                        ShowHelpMarker("不跟踪 CreateUnorderedAccessView，可能过滤错误去 HUD 资源。");

                        auto disableOM = config->FGHudfixDisableOM.value_or_default();
                        if (MenuText::Checkbox("禁用 OM 跟踪", &disableOM))
                            config->FGHudfixDisableOM = disableOM;
                        ShowHelpMarker("不跟踪 OMSetRenderTargets，可能过滤错误去 HUD 资源。");

                        auto disableSCR = config->FGHudfixDisableSCR.value_or_default();
                        if (MenuText::Checkbox("禁用 SCR 跟踪", &disableSCR))
                            config->FGHudfixDisableSCR = disableSCR;
                        ShowHelpMarker("不跟踪 SetComputeRootDescriptorTable，可能过滤错误去 HUD 资源。");

                        auto disableSGR = config->FGHudfixDisableSGR.value_or_default();
                        if (MenuText::Checkbox("禁用 SGR 跟踪", &disableSGR))
                            config->FGHudfixDisableSGR = disableSGR;
                        ShowHelpMarker("不跟踪 SetGraphicsRootDescriptorTable，可能过滤错误去 HUD 资源。");

                        auto disableDI = config->FGHudfixDisableDI.value_or_default();
                        if (MenuText::Checkbox("禁用 DI 跟踪", &disableDI))
                            config->FGHudfixDisableDI = disableDI;
                        ShowHelpMarker("不跟踪 DrawInstanced，可能过滤错误去 HUD 资源。");

                        auto disableDII = config->FGHudfixDisableDII.value_or_default();
                        if (MenuText::Checkbox("禁用 DII 跟踪", &disableDII))
                            config->FGHudfixDisableDII = disableDII;
                        ShowHelpMarker("不跟踪 DrawIndexedInstanced，可能过滤错误去 HUD 资源。");

                        auto disableDispatch = config->FGHudfixDisableDispatch.value_or_default();
                        if (MenuText::Checkbox("禁用 Dispatch 跟踪", &disableDispatch))
                            config->FGHudfixDisableDispatch = disableDispatch;
                        ShowHelpMarker("不跟踪 Dispatch，可能过滤错误去 HUD 资源。");

                        ImGui::TreePop();
                    }
                }

                ImGui::Spacing();
                if (MenuText::TreeNode("资源设置"))
                {
                    ImGui::PushItemWidth(115.0f * menuResScale);
                    float depthScaleMax = config->FGDepthScaleMax.value_or_default();
                    if (MenuText::InputFloat("插帧深度最大缩放值", &depthScaleMax, 10.0f, 100.0f, "%.1f"))
                        config->FGDepthScaleMax = depthScaleMax;
                    ShowHelpMarker("深度值除以此值。");
                    ImGui::PopItemWidth();

                    ImGui::TreePop();
                }

                ImGui::Spacing();
                if (MenuText::TreeNode("同步设置"))
                {
                    bool useMutexForPresent = config->FGUseMutexForSwapchain.value_or_default();
                    if (MenuText::Checkbox("呈现时使用互斥锁", &useMutexForPresent))
                        config->FGUseMutexForSwapchain = useMutexForPresent;
                    ShowHelpMarker("防止插帧失步与崩溃。关闭可能提高性能，但会降低稳定性。");

                    ImGui::TreePop();
                }

                ImGui::Spacing();
                ImGui::Spacing();
            }
        }
        else if (currentFeature == nullptr || currentFeature->IsFrozen())
        {
            MenuText::Text("超分未运行"); // Probably never will be visible
        }
        else if (state.activeFgOutput == FGOutput::FSRFG && !FfxApiProxy::IsFGReady())
        {
            MenuText::TextColored(toneMapColor({ 1.0f, 0.0f, 0.0f, 1.0f }),
                               "缺少 amd_fidelityfx_dx12.dll。"); // Probably never will be visible
        }
        else if (state.activeFgOutput == FGOutput::XeFG && XeFGProxy::Module() == nullptr)
        {
            MenuText::TextColored(toneMapColor({ 1.0f, 0.0f, 0.0f, 1.0f }),
                               "缺少 libxess_fg.dll。"); // Probably never will be visible
        }
    }

    const FGNvngxReplacement activeNvngxFg = state.activeFgNvngx;
    if (activeNvngxFg != FGNvngxReplacement::None)
    {
        if (activeNvngxFg == FGNvngxReplacement::Nukems)
        {
            SeparatorWithHelpMarker("帧生成（通过 Nukem DLSS-G 的 FSR3）",
                                    "需要 Nukem 的 dlssg_to_fsr3 模块。");

            if (!state.nukemsFgFileAvailable)
            {
                MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.f, 1.f)),
                                   "请将 dlssg_to_fsr3_amd_is_better.dll 放入 OptiScaler 目录。");
            }
        }
        else if (activeNvngxFg == FGNvngxReplacement::Arturs)
        {
            SeparatorWithHelpMarker("帧生成（通过 DLSS Enabler 的 FSR3 多倍插帧）",
                                    "DLSS Enabler 模块：dlss-enabler-headless.dll");

            if (!state.artursFgFileAvailable)
            {
                MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.f, 1.f)),
                                   "请将 dlss-enabler-headless.dll 放入 OptiScaler 目录。");
            }

            MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)),
                               "使用 DLSS Enabler 的部分功能。");
        }
        else if (activeNvngxFg == FGNvngxReplacement::FFX)
        {
            SeparatorWithHelpMarker("帧生成（通过 FFX 的 FSR）", "FFX 使用 DLSS-G 交换链。");
        }
        else if (activeNvngxFg == FGNvngxReplacement::Combo)
        {
            SeparatorWithHelpMarker("帧生成（Enabler＋FFX）",
                                    "中间生成帧用 FFX，其余用 Enabler。\n2X：FFX；3X：Enabler；4X：两者；5X：Enabler；6X：两者。");
        }

        if (state.activeFgInput == FGInput::NvngxFG)
        {

            bool dmfgActive = state.dlssgGameDMFGSupported && config->FGDLSSGOverrideForceDMFG.value_or_default();

            if (!ReflexHooks::isReflexHooked())
            {
                MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.f, 1.f)), "Reflex 钩子未安装");
                MenuText::Text("AMD／Intel 显卡需安装 fakenvapi。");
            }
            else if (ReflexHooks::dlssgFrameCountToGenerate() == 0 && !dmfgActive)
            {
                MenuText::Text("请在游戏中选择 DLSS 帧生成，可能需要先选择 DLSS 超分。");
            }

            if (state.swapchainApi == DX12)
            {
                MenuText::Text("当前 DLSS-G 状态：");
                ImGui::SameLine();
                MenuText::Text("实际生成数量未知；请看 SDK 查询区间与显示事件");

                // Issue mostly shows up on AMD on Windows on pre-RDNA3 in some non-UE games
                // Hide to reduce confusion, config is still read
                const bool isUnrealEngine = State::Instance().NVNGX_Engine == NVSDK_NGX_ENGINE_TYPE_UNREAL ||
                                            State::Instance().gameQuirks & GameQuirk::ForceUnrealEngine;
                const bool isDllProxyNvngxType =
                    activeNvngxFg == FGNvngxReplacement::Nukems || activeNvngxFg == FGNvngxReplacement::Arturs;
                if (isDllProxyNvngxType && !primaryGpu.dlssCapable && primaryGpu.fsr4Support == FSR4Support::None &&
                    !primaryGpu.usesVkd3dProton && !isUnrealEngine)
                {
                    if (bool makeDepthCopy = config->NvngxFGMakeDepthCopy.value_or_default();
                        MenuText::Checkbox("修正画面异常", &makeDepthCopy))
                    {
                        config->NvngxFGMakeDepthCopy = makeDepthCopy;
                    }
                    ShowHelpMarker("复制深度缓冲区，可修正 Windows 下部分 AMD 游戏画面异常，但可能卡顿，建议仅在需要时使用。");
                }
            }
            else if (state.swapchainApi == Vulkan)
            {
                MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)),
                                   "显示此菜单时会主动暂停 DLSS-G。");
                ImGui::Spacing();
            }
        }

        bool isLoaded = false;
        if (state.swapchainApi == Vulkan)
            isLoaded = Nvngx_FG::isVulkanAvailable();
        if (state.swapchainApi == DX12)
            isLoaded = Nvngx_FG::isDx12Available();

        if (isLoaded)
        {
            if (activeNvngxFg == FGNvngxReplacement::Arturs || activeNvngxFg == FGNvngxReplacement::Combo)
            {
                auto featureVer = Nvngx_FG::version();
                auto antighostingVer = Nvngx_FG::extraVersion();
                MenuText::Text("DE 版本：%d.%d.%d.%d   GB 版本：%d.%d", featureVer.major, featureVer.minor, featureVer.patch,
                            featureVer.reserved, antighostingVer.major, antighostingVer.minor);

                static std::vector<FlagDefinition> common_flags = {
                    { "减少拖影（GB）", 0x00100000, "启用拖影修正" },
                    { "时序 HUD 固定", 0x04000000, "固定时序 HUD，稳定呈现后备缓冲区。" }
                };

                static std::vector<FlagDefinition> uncommon_flags = {
                    //{ "Hudless UI mask", 0x02000000, "Use HUD-less as UI mask (DL2 inverted semantics)" },
                    { "HUD 插值", 0x08000000, "HUD 光流插值：0 为传统固定呈现，1 为光流变形。" },
                    { "忽略界面纹理", 0x10000000, "忽略专用 DLSSG.UI 纹理，强制传统 HUD 路径。" },
                    //{ "Dp4a active", 0x20000000, "OF pipeline using dp4a-accelerated SSD (SM 6.4+)" },
                    { "固定后备缓冲区", 0x40000000, "将 DLSSG.Backbuffer 固定为本次多倍插帧的首子帧快照。" }
                };

                static std::vector<FlagDefinition> debug_flags = {
                    { "拖影修正红色标记", 0x00200000, "调试：修正像素显示红色" },
                    { "拖影修正分屏", 0x00400000, "调试：分屏对比" },
                    { "帧索引线", 0x00010000, "" },
                    { "HUD 检测", 0x00020000, "" },
                    { "遮挡解除着色", 0x00040000, "" },
                    { "伪影检测", 0x00080000, "" },
                    { "相机运动矢量调试", 0x00800000, "调试：相机运动矢量回退区域显示蓝色" },
                    { "通用可视化", 0x01000000, "调试：梯形区域可视化" }
                };

                uint32_t temp_flags = config->NvngxFGDispatchFlags.value_or_default();
                bool changed = false;

                MenuText::Text("原始调度标志：");
                changed |= MenuText::InputScalar("##RawFlags", ImGuiDataType_U32, &temp_flags, NULL, NULL, "%08X",
                                              ImGuiInputTextFlags_CharsHexadecimal);

                ImGui::SameLine(0.0f, 20.0f * menuResScale);
                if (bool showDebug = config->NvngxFGShowDebug.value_or_default();
                    MenuText::Checkbox("显示调试", &showDebug))
                {
                    config->NvngxFGShowDebug = showDebug;
                }
                ShowHelpMarker("调试标志正常工作需要此选项。");

                ImGui::Spacing();

                if (auto ch = ScopedCollapsingHeader("当前调度标志"); ch.IsHeaderOpen())
                {
                    ScopedIndent indent {};

                    auto render_flags = [&](const std::vector<FlagDefinition>& flags)
                    {
                        for (const auto& flag : flags)
                        {
                            bool flagEnabled = (temp_flags & flag.mask) == flag.mask;
                            if (MenuText::Checkbox(flag.name.c_str(), &flagEnabled))
                            {
                                if (flagEnabled) temp_flags |= flag.mask;
                                else temp_flags &= ~flag.mask;
                                changed = true;
                            }

                            if (ImGui::IsItemHovered() && !flag.description.empty())
                            {
                                MenuText::SetTooltip("%s", flag.description.c_str());
                            }
                        }
                    };

                    MenuText::TextDisabled("常用");
                    render_flags(common_flags);

                    ImGui::Spacing();
                    MenuText::TextDisabled("较少使用");
                    render_flags(uncommon_flags);

                    if (config->NvngxFGShowDebug.value_or_default())
                    {
                        ImGui::Spacing();
                        MenuText::TextDisabled("调试");
                        render_flags(debug_flags);
                    }
                }

                if (changed)
                {
                    config->NvngxFGDispatchFlags = temp_flags;
                }
            }

            if (activeNvngxFg == FGNvngxReplacement::Nukems)
            {
                if (MenuText::Checkbox("启用调试视图", &state.dlssgDebugView))
                {
                    Nvngx_FG::setDebugView(state.dlssgDebugView);
                }
                if (MenuText::Checkbox("仅显示插值帧", &state.dlssgInterpolatedOnly))
                {
                    Nvngx_FG::setInterpolatedOnly(state.dlssgInterpolatedOnly);
                }
            }

            if (activeNvngxFg == FGNvngxReplacement::FFX || activeNvngxFg == FGNvngxReplacement::Combo)
            {
                if (_ffxFGIndex < 0)
                    _ffxFGIndex = config->FfxFGIndex.value_or_default();

                if (state.ffxFGVersionNames.size() > 0)
                {
                    const int ffxFgCount = (int) state.ffxFGVersionIds.size();
                    if (ffxFgCount > 0 && ffxFgCount < 5)
                    {
                        // Short SDK list: fold into a group; the pending choice still commits via 切换插帧.
                        std::vector<std::string> labels;
                        std::vector<const char*> labelPointers;
                        labels.reserve((size_t) ffxFgCount);
                        for (int n = 0; n < ffxFgCount; ++n)
                            labels.push_back(StrFmt("FSR %s", state.ffxFGVersionNames[n]));
                        for (const auto& label : labels)
                            labelPointers.push_back(label.c_str());

                        int choice = _ffxFGIndex;
                        if (MenuText::Segmented("FFX 插帧", &choice, labelPointers.data(), ffxFgCount))
                            _ffxFGIndex = choice;
                    }
                    else
                    {
                        ImGui::PushItemWidth(135.0f * menuResScale);

                        auto currentName = StrFmt("FSR %s", state.ffxFGVersionNames[_ffxFGIndex]);
                        if (MenuText::BeginCombo("FFX 插帧", currentName.c_str()))
                        {
                            for (int n = 0; n < state.ffxFGVersionIds.size(); n++)
                            {
                                auto name = StrFmt("FSR %s", state.ffxFGVersionNames[n]);
                                if (MenuText::Selectable(name.c_str(), config->FfxFGIndex.value_or_default() == n))
                                    _ffxFGIndex = n;
                            }

                            ImGui::EndCombo();
                        }
                        ImGui::PopItemWidth();
                    }

                    ShowHelpMarker("FFX SDK 报告的插帧后端列表");

                    ImGui::SameLine(0.0f, 6.0f);

                    if (MenuText::Button("切换插帧") && _ffxFGIndex != config->FfxFGIndex.value_or_default())
                    {
                        config->FfxFGIndex = _ffxFGIndex;
                        state.fgChanged = true;
                    }
                }

                bool fgAsync = config->FGAsync.value_or_default();
                if (MenuText::Checkbox("允许异步##2", &fgAsync))
                {
                    config->FGAsync = fgAsync;

                    if (config->FGEnabled.value_or_default())
                    {
                        state.fgChanged = true;
                        LOG_DEBUG("Async set FGChanged");
                    }
                }
                ShowHelpMarker("异步可能改善插帧性能，但可能崩溃，特别是同时启用 HUD 修正时。");

                ImGui::SameLine(0.0f, 20.0f * menuResScale);
                bool fgDV = config->FGDebugView.value_or_default();
                if (MenuText::Checkbox("调试视图##3", &fgDV))
                {
                    config->FGDebugView = fgDV;

                    if (config->FGEnabled.value_or_default())
                    {
                        state.fgChanged = true;
                        LOG_DEBUG("DebugView set FGChanged");
                    }
                }
                ShowHelpMarker("FSR 3.1 插帧调试视图：上方为游戏运动矢量、深度、光流运动矢量；中间为生成帧；下方为遮挡解除遮罩、无界面插值源和去 HUD 资源。");

                if (Nvngx_FG::version().major > 3)
                {
                    ImGui::SameLine(0.0f, 20.0f * menuResScale);
                    if (bool fgwm = config->FSRFGEnableWatermark.value_or_default();
                        MenuText::Checkbox("启用水印", &fgwm))
                    {
                        LOG_DEBUG("FSRFGEnableWatermark set FGWatermark: {}", fgwm);
                        config->FSRFGEnableWatermark = fgwm;
                    }

                    ShowHelpMarker("更改后请保存设置，下次启动生效。");
                }
            }

            if (bool disableHudless = config->NvngxFGDisableHudless.value_or_default();
                MenuText::Checkbox("禁用去 HUD 输入", &disableHudless))
            {
                config->NvngxFGDisableHudless = disableHudless;
            }
            ShowHelpMarker("部分调度标志组合可能需要此设置。");
        }
    }

    // Streamline FG Inputs
    if (state.currentFGSwapchain != nullptr && state.activeFgInput == FGInput::DLSSG)
    {
        SeparatorWithHelpMarker("帧生成（Streamline 输入）", "请在游戏启用 DLSS 插帧");

        if (!ReflexHooks::isReflexHooked())
        {
            MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.f, 1.f)), "Reflex 钩子未安装");
            MenuText::Text("AMD／Intel 显卡需安装 fakenvapi。");
        }
        else if (state.currentFG != nullptr)
        {
            MenuText::Text("当前 Streamline 插帧状态：");
            ImGui::SameLine();
            MenuText::Text("%s", FgRuntimeText(ctx.fgStatus));
            if (ctx.fgStatus == framegen::RuntimeStatus::Waiting ||
                ctx.fgStatus == framegen::RuntimeStatus::InputGap)
            {
                // A feature recreate, cache miss, or a skipped present can leave a few presents
                // without a matching DLSS-G input even though the game selected FG earlier. Keep
                // the actionable selection warning for the true never-selected state only.
                const bool dlssgWasSelected = state.dlssgLastSetMode != sl::DLSSGMode::eOff ||
                                              state.dlssgLastEvaluateFrame != UINT64_MAX;
                if (dlssgWasSelected)
                    MenuText::Text("等待游戏恢复 DLSS 插帧输入。");
                else
                    MenuText::Text("请在游戏中选择 DLSS 帧生成，可能需要先选择 DLSS 超分。");
            }
        }
    }
}

void MenuCommon::RenderFsrCommonSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& currentFeature = ctx.currentFeature;

    if (currentFeature != nullptr && !currentFeature->IsFrozen())
    {
        // FSR Common -----------------
        if (currentFeature != nullptr && !currentFeature->IsFrozen() &&
            (state.activeFgOutput == FGOutput::FSRFG || IsFsr(currentBackend)))
        {
            SeparatorWithHelpMarker("FSR 通用设置", "同时影响 FSR 插帧和超分");

            bool useFsrVales = config->FsrUseFsrInputValues.value_or_default();
            if (MenuText::Checkbox("使用 FSR 输入数值", &useFsrVales))
                config->FsrUseFsrInputValues = useFsrVales;

            ImGui::Spacing();
            if (auto ch = ScopedCollapsingHeader("视野与相机参数"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                bool useVFov = config->FsrVerticalFov.has_value() || !config->FsrHorizontalFov.has_value();

                float vfov = config->FsrVerticalFov.value_or_default();
                float hfov = config->FsrHorizontalFov.value_or(90.0f);

                if (useVFov && !config->FsrVerticalFov.has_value())
                    config->FsrVerticalFov = vfov;
                else if (!useVFov && !config->FsrHorizontalFov.has_value())
                    config->FsrHorizontalFov = hfov;

                if (MenuText::RadioButton("使用垂直视野", useVFov))
                {
                    config->FsrHorizontalFov.reset();
                    config->FsrVerticalFov = vfov;
                    useVFov = true;
                }

                ImGui::SameLine(0.0f, 6.0f);

                if (MenuText::RadioButton("使用水平视野", !useVFov))
                {
                    config->FsrVerticalFov.reset();
                    config->FsrHorizontalFov = hfov;
                    useVFov = false;
                }

                if (useVFov)
                {
                    if (MenuText::SliderFloat("垂直视野", &vfov, 0.0f, 180.0f, "%.1f"))
                        config->FsrVerticalFov = vfov;

                    ShowHelpMarker("可能改善画质。");
                }
                else
                {
                    if (MenuText::SliderFloat("水平视野", &hfov, 0.0f, 180.0f, "%.1f"))
                        config->FsrHorizontalFov = hfov;

                    ShowHelpMarker("可能改善画质。");
                }

                float cameraNear;
                float cameraFar;

                cameraNear = config->FsrCameraNear.value_or_default();
                cameraFar = config->FsrCameraFar.value_or_default();

                if (MenuText::SliderFloat("相机近裁面", &cameraNear, 0.1f, 500000.0f, "%.1f"))
                    config->FsrCameraNear = cameraNear;
                ShowHelpMarker("可能改善画质并减少拖影。");

                if (MenuText::SliderFloat("相机远裁面", &cameraFar, 0.1f, 500000.0f, "%.1f"))
                    config->FsrCameraFar = cameraFar;
                ShowHelpMarker("可能改善画质并减少拖影。");

                if (MenuText::Button("重置相机参数"))
                {
                    config->FsrVerticalFov.reset();
                    config->FsrHorizontalFov.reset();
                    config->FsrCameraNear.reset();
                    config->FsrCameraFar.reset();
                }

                ImGui::SameLine(0.0f, 6.0f);
                MenuText::Text("近裁面：%.1f 远裁面：%.1f",
                            state.lastFsrCameraNear < 500000.0f ? state.lastFsrCameraNear : 500000.0f,
                            state.lastFsrCameraFar < 500000.0f ? state.lastFsrCameraFar : 500000.0f);

                ImGui::Spacing();
                ImGui::Spacing();
            }
        }
    }
}

void MenuCommon::RenderFramerateSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& menuResScale = ctx.menuResScale;

    DlssNr::RenderLowLatencySection(config);

    bool useGamesMarkers = config->FGDLSSGUseGamesReflexMarkers.value_or_default();
    ImGui::BeginDisabled(state.activeFgOutput != FGOutput::DLSSG || !ReflexHooks::gameIsSendingMarkers());
    if (MenuText::Checkbox("使用游戏 Reflex 标记", &useGamesMarkers))
    {
        config->FGDLSSGUseGamesReflexMarkers = useGamesMarkers;
        LOG_DEBUG("Changed set FGDLSSGUseGamesReflexMarkers: {}", useGamesMarkers);
    }
    ImGui::EndDisabled();

    // Framerate ---------------------
    // While Optical F5Low's low latency runs, it or OptiScaler's limiter keeps the cap (native/NativeLowLatency.h
    // OwnsFrameCap); the section stays up either way, so it does not come and go as frame generation pauses
    const bool f5lowRunning = native::lowlatency::Running();

    if (state.reflexLimitsFps || f5lowRunning || config->OverlayMenu.value_or_default())
    {
        SeparatorWithHelpMarker(
            "帧率", "尽量使用 Reflex；AMD／Intel 显卡可通过 fakenvapi 替代。");

        static std::string currentMethod {};
        LowLatencyMode fakenvapiMode = {};
        if (state.reflexLimitsFps)
        {
            fakenvapiMode = fakenvapi::getCurrentMode();

            if (fakenvapiMode == LowLatencyMode::AntiLag2)
                currentMethod = "FSR Anti-Lag 2.0";
            else if (fakenvapiMode == LowLatencyMode::LatencyFlex)
                currentMethod = "LatencyFlex";
            else if (fakenvapiMode == LowLatencyMode::XeLL)
                currentMethod = "XeLL";
            else if (fakenvapiMode == LowLatencyMode::AntiLagVk)
                currentMethod = "Vulkan AntiLag";
            else if (fakenvapiMode == LowLatencyMode::None)
            {
                if (fakenvapi::isUsingAsMainNvapi())
                    currentMethod = "无";
                else
                    currentMethod = "Reflex";
            }

            if (state.rtssReflexInjection && fakenvapiMode == LowLatencyMode::AntiLag2 &&
                config->FGOutput.value_or_default() == FGOutput::FSRFG)
                MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.8f, 0.f, 1.f)),
                                   "RTSS Reflex 注入与 FSR Anti-Lag 2.0、FSR 插帧混用可能出现问题。");
        }
        else
        {
            // Optical F5Low's low latency, also run for XeFG alone (it feeds XeFG's XeLL when the game does not)
            const auto lowLatency = f5lowRunning ? native::lowlatency::GetStatus() : native::lowlatency::Status {};
            const char* owner = lowLatency.forXefgOnly ? "（由 OptiScaler 为 XeFG 提供）" : "（Optical F5Low）";

            if (f5lowRunning && native::lowlatency::OwnsFrameCap())
                currentMethod = std::string(lowLatency.path) + owner;
            else if (f5lowRunning)
                currentMethod = std::string("OptiScaler 限帧器") + owner;
            else if (XellHooks::canLimit())
                currentMethod = "游戏的 XeLL";
            else
                currentMethod = "OptiScaler 限帧器";
        }

        if (state.rtssReflexInjection)
            currentMethod.append(" (RTSS)");

        const bool fakenvapiInactive = (fakenvapi::isUsingAsMainNvapi() || fakenvapiMode == LowLatencyMode::XeLL) &&
                                       !fakenvapi::isLowLatencyActive() && state.reflexLimitsFps;

        if (fakenvapiInactive)
            currentMethod.append("（未运行）");

        MenuText::TextDisabled("当前方案：%s", currentMethod.c_str());

        // Run for XeFG alone, the low latency's switch is on a page an XeFG player may never open
        if (f5lowRunning && !state.reflexLimitsFps && native::lowlatency::GetStatus().forXefgOnly)
        {
            ShowHelpMarker("游戏没有 Reflex，OptiScaler 自行向 XeFG 的 XeLL 提供标记。XeFG 始终使用 XeLL；开关位于 SR > 光学 F5Low。");
        }
        else if (fakenvapiMode == LowLatencyMode::AntiLag2)
        {
            ShowHelpMarker("FSR Anti-Lag 2.0 是 Anti-Lag 2 的新名称。");
        }

        if (state.reflexShowWarning)
        {
            MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.f, 1.f)),
                               "Reflex 限帧与 FSR 插帧配合会增加开销。");
        }

        // set initial value
        if (std::isinf(_limitFps))
            _limitFps = config->FramerateLimit.value_or_default();

        MenuText::SliderFloat("帧率上限", &_limitFps, 0, 200, "%.0f");

        if (MenuText::Button("应用上限"))
        {
            config->FramerateLimit = _limitFps;
        }

        ImGui::SameLine(0.0f, 8.0f);

        if (MenuText::Button("重置上限"))
        {
            _limitFps = 0.0f;
            config->FramerateLimit = _limitFps;
        }

        ImGui::Spacing();
        if (auto ch = ScopedCollapsingHeader("可变刷新率帧率上限计算器"); ch.IsHeaderOpen())
        {
            ScopedIndent indent {};
            ImGui::Spacing();

            ImGui::PushItemWidth(105.0f * menuResScale);
            MenuText::InputInt("刷新率", &refreshRate, 1, 1, ImGuiInputTextFlags_None);
            ImGui::PopItemWidth();

            float refreshRateF = static_cast<float>(refreshRate);
            // it's fine to use with real reflex, we only care about antilag
            auto fpsLimitTech = fakenvapi::getCurrentMode();
            constexpr float margin = 0.3f; // in ms
            float frameCap = std::round(10000.f / (1000.f / refreshRateF + margin)) / 10.f;

            if (fpsLimitTech == LowLatencyMode::AntiLag2 || fpsLimitTech == LowLatencyMode::AntiLagVk)
                frameCap = std::round(frameCap);

            MenuText::TextDisabled("计算上限：%.1f", frameCap);

            ImGui::SameLine(0.0f, 12.0f);

            if (MenuText::Button("设为帧率上限"))
            {
                _limitFps = frameCap;
                config->FramerateLimit = _limitFps;
            }
        }
    }
}

void MenuCommon::RenderFakenvapiSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;

    // FAKENVAPI ---------------------------
    MenuText::SeparatorText("fakenvapi");

    // Using state.reflexLimitsFps as a detection for Reflex being used on Nvidia
    bool showLatencyFlex =
        fakenvapi::isUsingAsMainNvapi() || (state.activeFgOutput == FGOutput::XeFG && state.reflexLimitsFps);

    if (showLatencyFlex)
    {
        ImGui::BeginDisabled(state.activeFgOutput == FGOutput::XeFG || state.activeFgInput == FGInput::ForceXeLL);
        if (bool forceLFX = config->FN_ForceLatencyFlex.value_or_default();
            MenuText::Checkbox("强制 LatencyFlex", &forceLFX))
        {
            config->FN_ForceLatencyFlex = forceLFX;
        }
        ShowHelpMarker("默认优先使用可用的 FSR Anti-Lag 2.0／XeLL，此选项可强制改用 LatencyFlex。");
        ImGui::EndDisabled();
    }

    // Force XeLL is always visible
    bool forceXell = config->ForceXeLL.value_or_default();
    static bool activeForceXeLL = forceXell;

    if (MenuText::Checkbox("强制 XeLL", &forceXell))
    {
        config->ForceXeLL = forceXell;
    }
    ShowHelpMarker("允许非 Intel 显卡在不插帧时使用 XeLL。会禁用插帧选项，需要重启。");

    if (activeForceXeLL != forceXell)
    {
        ImGui::Spacing();
        MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.0f, 1.f)), "保存 INI 并重启后应用更改。");
        ImGui::Spacing();
    }

    if (showLatencyFlex)
    {
        bool usingLFX = fakenvapi::getCurrentMode() == LowLatencyMode::LatencyFlex;

        ImGui::BeginDisabled(!usingLFX);
        const char* lfxModeNames[] = { "保守", "积极", "Reflex 编号" };
        int lfxMode = std::clamp<int>((int) config->FN_LatencyFlexMode.value_or_default(), 0,
                                      IM_ARRAYSIZE(lfxModeNames) - 1);
        if (MenuText::Segmented("LatencyFlex 模式", &lfxMode, lfxModeNames, IM_ARRAYSIZE(lfxModeNames)))
            config->FN_LatencyFlexMode = (LFXMode) lfxMode;
        ImGui::EndDisabled();
        ShowHelpMarker("保守：最稳妥，但延迟改善可能较少。\n积极：更明显降低延迟，但部分场景可能额外降低帧率。\nReflex 编号：兼容时效果较好，不兼容的游戏会回退到积极模式。");

        const char* reflexModeNames[] = { "跟随游戏", "强制关闭", "强制开启" };
        int reflexMode = std::clamp<int>((int) config->FN_ForceReflex.value_or_default(), 0,
                                         IM_ARRAYSIZE(reflexModeNames) - 1);
        if (MenuText::Segmented("强制 Reflex", &reflexMode, reflexModeNames, IM_ARRAYSIZE(reflexModeNames)))
            config->FN_ForceReflex = (ForceReflex) reflexMode;
        // clang-format on
    }
}

template <typename T> std::string GetMenuOptionLabel(const std::vector<MenuOption<T>>& options, T targetValue)
{
    auto it = std::find_if(options.begin(), options.end(),
                           [targetValue](const MenuOption<T>& option) { return option.value == targetValue; });

    if (it != options.end())
    {
        return it->label;
    }

    return "未知";
}

void MenuCommon::RenderLowLatencySettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;

    // Low Latency ---------------------------
    MenuText::SeparatorText("低延迟");

    static std::vector<MenuOption<LowLatencyInput>> lowLatencyInput = {
        { LowLatencyInput::None, "无（关闭）" },    { LowLatencyInput::Auto, "自动" },
        { LowLatencyInput::AntiLag2, "AntiLag 2" }, { LowLatencyInput::Reflex, "Reflex" },
        { LowLatencyInput::XeLL, "XeLL" },          { LowLatencyInput::UeLowLatency, "UeLowLatency" },
    };

    static std::vector<MenuOption<LowLatencyMode>> lowLatencyOutput = {
        { LowLatencyMode::None, "无（关闭）" },
        { LowLatencyMode::Auto, "自动" },
        { LowLatencyMode::LatencyFlex, "LatencyFlex" },
        { LowLatencyMode::AntiLag2, "AntiLag 2" },
        { LowLatencyMode::XeLL, "XeLL" },
        { LowLatencyMode::AntiLagVk, "AntiLag Vk" },
        { LowLatencyMode::Reflex, "Reflex" },
    };

    LowLatencyInput activeInput {};
    LowLatencyMode activeOutput {};

    if (MenuText::BeginTable("lowLatencyActive", 2, ImGuiTableFlags_SizingStretchSame))
    {
        InputCommon::get_currently_active(activeInput, activeOutput);

        ImGui::TableNextColumn();

        MenuText::Text("当前输入：%s", GetMenuOptionLabel(lowLatencyInput, activeInput).c_str());

        ImGui::TableNextColumn();

        MenuText::Text("当前输出：%s", GetMenuOptionLabel(lowLatencyOutput, activeOutput).c_str());

        ImGui::EndTable();
    }

    if (MenuText::BeginTable("lowLatencySelection", 2, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextColumn();

        auto avalibleInputs = InputCommon::get_avaliable_inputs();

        lowLatencyInput[(uint32_t) LowLatencyInput::AntiLag2].set_disabled(!avalibleInputs[LowLatencyInput::AntiLag2]);
        lowLatencyInput[(uint32_t) LowLatencyInput::Reflex].set_disabled(!avalibleInputs[LowLatencyInput::Reflex]);
        lowLatencyInput[(uint32_t) LowLatencyInput::XeLL].set_disabled(!avalibleInputs[LowLatencyInput::XeLL]);
        lowLatencyInput[(uint32_t) LowLatencyInput::UeLowLatency].set_disabled(
            !avalibleInputs[LowLatencyInput::UeLowLatency]);

        // need to have a value before combo
        if (!config->LowLatencyInput.has_value())
            config->LowLatencyInput = config->LowLatencyInput.value_or_default();

        PopulateCombo("输入来源", config->LowLatencyInput, lowLatencyInput);

        ImGui::TableNextColumn();

        lowLatencyOutput[(uint32_t) LowLatencyMode::AntiLagVk].set_disabled(true, "不支持");
        lowLatencyOutput[(uint32_t) LowLatencyMode::Reflex].set_disabled(true, "不支持");

        // need to have a value before combo
        if (!config->LowLatencyOutput.has_value())
            config->LowLatencyOutput = config->LowLatencyOutput.value_or_default();

        PopulateCombo("输出", config->LowLatencyOutput, lowLatencyOutput);

        ImGui::EndTable();
    }

    if (activeOutput == LowLatencyMode::LatencyFlex)
    {
        const char* lfxModeNames[] = { "保守", "积极", "Reflex 编号" };
        int lfxMode = std::clamp<int>((int) config->FN_LatencyFlexMode.value_or_default(), 0,
                                      IM_ARRAYSIZE(lfxModeNames) - 1);
        if (MenuText::Segmented("LatencyFlex 模式", &lfxMode, lfxModeNames, IM_ARRAYSIZE(lfxModeNames)))
            config->FN_LatencyFlexMode = (LFXMode) lfxMode;
        ShowHelpMarker("保守：最稳妥，但延迟改善可能较少。\n积极：更明显降低延迟，但部分场景可能额外降低帧率。\nReflex 编号：兼容时效果较好，不兼容的游戏会回退到积极模式。");
    }

    const char* reflexStateNames[] = { "跟随游戏", "强制关闭", "强制开启" };
    int reflexState = std::clamp<int>((int) config->FN_ForceReflex.value_or_default(), 0,
                                      IM_ARRAYSIZE(reflexStateNames) - 1);
    if (MenuText::Segmented("强制状态", &reflexState, reflexStateNames, IM_ARRAYSIZE(reflexStateNames)))
        config->FN_ForceReflex = (ForceReflex) reflexState;
}

void MenuCommon::RenderAnisotropySettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& currentFeature = ctx.currentFeature;
    auto& menuResScale = ctx.menuResScale;
    if (state.swapchainApi != Vulkan || state.swapchainInteropApi == SwapchainInteropApi::VkwDx12)
    {
        ImGui::Spacing();
        if (auto ch = ScopedCollapsingHeader(
                "各向异性过滤",
                (currentFeature == nullptr || currentFeature->IsFrozen()) ? ImGuiTreeNodeFlags_DefaultOpen : 0);
            ch.IsHeaderOpen())
        {
            ScopedIndent indent {};
            ImGui::Spacing();
            ImGui::PushItemWidth(65.0f * menuResScale);

            auto selectedAF =
                config->AnisotropyOverride.has_value() ? std::to_string(config->AnisotropyOverride.value()) : "自动";
            if (MenuText::BeginCombo("强制各向异性过滤", selectedAF.c_str()))
            {
                if (MenuText::Selectable("自动", !config->AnisotropyOverride.has_value()))
                    config->AnisotropyOverride.reset();

                if (MenuText::Selectable("1", config->AnisotropyOverride.value_or(0) == 1))
                    config->AnisotropyOverride = 1;

                if (MenuText::Selectable("2", config->AnisotropyOverride.value_or(0) == 2))
                    config->AnisotropyOverride = 2;

                if (MenuText::Selectable("4", config->AnisotropyOverride.value_or(0) == 4))
                    config->AnisotropyOverride = 4;

                if (MenuText::Selectable("8", config->AnisotropyOverride.value_or(0) == 8))
                    config->AnisotropyOverride = 8;

                if (MenuText::Selectable("16", config->AnisotropyOverride.value_or(0) == 16))
                    config->AnisotropyOverride = 16;

                ImGui::EndCombo();
            }

            ImGui::PopItemWidth();

            bool afComp = config->AnisotropyModifyComp.value_or_default();
            if (MenuText::Checkbox("修改比较过滤", &afComp))
                config->AnisotropyModifyComp = afComp;

            ShowHelpMarker("更新比较过滤器。");

            ImGui::SameLine(0.0f, 6.0f);

            bool afMinMax = config->AnisotropyModifyMinMax.value_or_default();
            if (MenuText::Checkbox("修改最小／最大过滤", &afMinMax))
                config->AnisotropyModifyMinMax = afMinMax;

            ShowHelpMarker("更新最小／最大过滤器。");

            bool afSkipPoint = config->AnisotropySkipPointFilter.value_or_default();
            if (MenuText::Checkbox("跳过点采样过滤", &afSkipPoint))
                config->AnisotropySkipPointFilter = afSkipPoint;

            ShowHelpMarker("不更新点采样过滤器。");

            MenuText::Text("可能需要更改分辨率或预设后生效。");
        }
    }
}

void MenuCommon::RenderActiveImageSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& currentFeature = ctx.currentFeature;
    auto& menuResScale = ctx.menuResScale;

    bool rcasEnabled = false;

    if (currentFeature != nullptr && !currentFeature->IsFrozen())
    {
        // SHARPNESS -----------------------------
        MenuText::SeparatorText("锐化强度");

        if (bool overrideSharpness = config->OverrideSharpness.value_or_default();
            MenuText::CheckboxInline("覆盖", &overrideSharpness))
        {
            config->OverrideSharpness = overrideSharpness;

            if (currentBackend == Upscaler::DLSS && currentFeature->Version().major < 3)
            {
                state.newBackend = currentBackend;
                MARK_ALL_BACKENDS_CHANGED();
            }
        }
        ShowHelpMarker("忽略游戏提供的数值，改用下方设置。");

        ImGui::SameLine(0.0f, 16.0f * menuResScale);

        float featuresCurrentSharpness = currentFeature->Sharpness();
        if (featuresCurrentSharpness > 0.0f)
            MenuText::TextDisabled("（当前锐化：%.3f）", featuresCurrentSharpness);
        else
            MenuText::TextDisabled("（当前锐化：关闭）");

        ImGui::BeginDisabled(!config->OverrideSharpness.value_or_default());

        float sharpness = config->Sharpness.value_or_default();

        if (MenuText::SliderFloat("锐化强度", &sharpness, 0.0f, 1.0f))
            config->Sharpness = sharpness;

        ImGui::EndDisabled();

        // RCAS
        // if (state.api == DX12 || state.api == DX11)
        {
            // xess or dlss version >= 2.5.1
            constexpr feature_version requiredDlssVersion = { 2, 5, 1 };
            rcasEnabled = (currentBackend == Upscaler::XeSS ||
                           (currentBackend == Upscaler::DLSS && currentFeature->Version() >= requiredDlssVersion));

            ImGui::Spacing();

            if (bool rcas = config->RcasEnabled.value_or(rcasEnabled); MenuText::Checkbox("启用 RCAS／深度感知锐化", &rcas))
                config->RcasEnabled = rcas;

            ShowHelpMarker("启用 OptiScaler 锐化滤镜，默认采用游戏强度。勾选覆盖并调整滑块可自行设置。部分超分已有锐化，不一定需要此功能。");

            ImGui::BeginDisabled(!config->RcasEnabled.value_or(rcasEnabled));

            auto sharpnessShader = std::clamp<int32_t>((int32_t) Config::Instance()->SharpnessShader.value_or_default(), 0, 2);
            static const char* sharpenShaderNames[] = { "RCAS", "深度感知（RCAS）", "深度感知（DAS）" };
            static const char* sharpenShaderTips[] = {
                "使用 AMD RCAS，增加对比度参数和运动自适应锐化支持。",
                "更智能的深度感知 RCAS 锐化，伪影较少但开销更高。物体越远，锐化越强。",
                "深度感知的方向自适应亮度锐化，伪影较少但开销更高。物体越远，锐化越强。"
            };
            if (MenuText::Segmented("锐化算法", &sharpnessShader, sharpenShaderNames, IM_ARRAYSIZE(sharpenShaderNames),
                                    nullptr, nullptr, sharpenShaderTips))
            {
                Config::Instance()->SharpnessShader = static_cast<SharpenShader>(sharpnessShader);
            }

            if (bool overrideMotionSharpness = config->MotionSharpnessEnabled.value_or_default();
                MenuText::Checkbox("启用运动自适应锐化", &overrideMotionSharpness))
                config->MotionSharpnessEnabled = overrideMotionSharpness;
            ShowHelpMarker("根据运动调整锐化强度。");

            if (Config::Instance()->SharpnessShader.value_or_default() != SharpenShader::RCAS)
            {
                if (auto ch = ScopedCollapsingHeader("高级深度感知参数"); ch.IsHeaderOpen())
                {
                    ScopedIndent indent {};
                    ImGui::Spacing();

                    if (bool overrideMSDebug = config->MotionSharpnessDebug.value_or_default();
                        MenuText::Checkbox("深度＋运动自适应调试", &overrideMSDebug))
                        config->MotionSharpnessDebug = overrideMSDebug;

                    ShowHelpMarker("蓝色标记检测到的深度边缘。红色区域增加锐化，绿色区域减少锐化。");

                    if (bool clamp = config->DAClampOutput.value_or(false); MenuText::Checkbox("限制输出范围", &clamp))
                    {
                        if (clamp)
                            config->DAClampOutput = true;
                        else
                            config->DAClampOutput.reset();
                    }

                    ShowHelpMarker("将最终画面限制到 [0,1]，减少亮边和负颜色等越界伪影。适合低动态范围；HDR 是否使用取决于色调映射。未设置时跟随超分 HDR 标志。");

                    if (currentFeature->DepthLinear())
                    {
                        float depthBias = config->DADepthBias.value_or(0.0015f);
                        if (MenuText::SliderFloat("深度偏差", &depthBias, 0.005f, 0.03f, "%.4f"))
                            config->DADepthBias = depthBias;

                        ShowHelpMarker("边缘检测忽略较小深度差异。高值减少闪烁噪声，但可能柔化几何边缘；低值保留细节但可能不稳定。");

                        float depthScale = config->DADepthScale.value_or(250.0f);
                        if (MenuText::SliderFloat("深度缩放", &depthScale, 100.0f, 600.0f, "%.1f"))
                            config->DADepthScale = depthScale;

                        ShowHelpMarker("控制深度边缘两侧的锐化抑制。高值更能减少物体边缘光晕；低值更锐利但风险更高。");
                    }
                    else
                    {
                        float depthBias = config->DADepthBias.value_or(0.001f);
                        if (MenuText::SliderFloat("深度偏差", &depthBias, 0.0001f, 0.003f, "%.4f"))
                            config->DADepthBias = depthBias;

                        ShowHelpMarker("边缘检测忽略较小深度差异。高值减少闪烁噪声，但可能柔化几何边缘；低值保留细节但可能不稳定。");

                        float depthScale = config->DADepthScale.value_or(35.0f);
                        if (MenuText::SliderFloat("深度缩放", &depthScale, 25.0f, 400.0f, "%.1f"))
                            config->DADepthScale = depthScale;

                        ShowHelpMarker("控制深度边缘两侧的锐化抑制。高值更能减少物体边缘光晕；低值更锐利但风险更高。");
                    }

                    if (MenuText::Button("重置深度参数"))
                    {
                        config->DADepthBias.reset();
                        config->DADepthScale.reset();
                    }
                }
            }
            else
            {
                if (bool contrastEnabled = config->ContrastEnabled.value_or_default();
                    MenuText::Checkbox("启用对比度控制", &contrastEnabled))
                    config->ContrastEnabled = contrastEnabled;

                ShowHelpMarker("控制高对比区域的锐化。");

                ImGui::BeginDisabled(!config->ContrastEnabled.value_or_default());

                float contrast = config->Contrast.value_or_default();
                if (MenuText::SliderFloat("对比度", &contrast, -2.0f, 2.0f, "%.2f"))
                    config->Contrast = contrast;

                ShowHelpMarker("正值降低高对比区域锐化，负值提高。");

                ImGui::EndDisabled();
            }

            ImGui::Spacing();
            if (auto ch = ScopedCollapsingHeader("运动自适应锐化##2"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                ImGui::BeginDisabled(!config->MotionSharpnessEnabled.value_or_default());

                if (Config::Instance()->SharpnessShader.value_or_default() == SharpenShader::RCAS)
                {
                    if (bool overrideMSDebug = config->MotionSharpnessDebug.value_or_default();
                        MenuText::Checkbox("运动自适应调试", &overrideMSDebug))
                        config->MotionSharpnessDebug = overrideMSDebug;
                    ShowHelpMarker("红色区域增加锐化，绿色区域减少锐化。");
                }

                float motionSharpness = config->MotionSharpness.value_or_default();
                MenuText::SliderFloat("运动锐化增量", &motionSharpness, -1.0f, 1.0f, "%.3f");
                config->MotionSharpness = motionSharpness;

                ShowHelpMarker("运动引起的最大锐化变化。负值减少运动锐化，通常推荐；正值增加。实际变化随运动缩放并受此上限限制。");

                float motionThreshod = config->MotionThreshold.value_or_default();
                MenuText::SliderFloat("运动阈值", &motionThreshod, 0.0f, 100.0f, "%.2f");
                config->MotionThreshold = motionThreshod;

                ShowHelpMarker("开始调整锐化所需的最低运动量。高值忽略小运动，更稳定；低值更敏感。");

                float motionScale = config->MotionScaleLimit.value_or_default();
                MenuText::SliderFloat("运动范围", &motionScale, 0.01f, 100.0f, "%.2f");
                config->MotionScaleLimit = motionScale;

                ShowHelpMarker("锐化调整从零到最大强度的运动范围。大值变化更平滑，小值反应更快更强。");

                ImGui::EndDisabled();

                ImGui::Spacing();
                ImGui::Spacing();
            }

            ImGui::EndDisabled();
        }

        // UPSCALE RATIO OVERRIDE -----------------
        if (auto ch = ScopedCollapsingHeader("超分比例覆盖"); ch.IsHeaderOpen())
        {
            ScopedIndent indent {};
            auto minSliderLimit = config->ExtendedLimits.value_or_default() ? 0.1f : 1.0f;
            auto maxSliderLimit = config->ExtendedLimits.value_or_default() ? 6.0f : 3.0f;

            if (bool upOverride = config->UpscaleRatioOverrideEnabled.value_or_default();
                MenuText::Checkbox("统一覆盖", &upOverride))
            {
                config->UpscaleRatioOverrideEnabled = upOverride;

                if (upOverride)
                    config->QualityRatioOverrideEnabled = false;
            }
            ShowHelpMarker("所有质量预设使用同一比例。例如 1080p 输出使用 1.5 倍比例时，内部为 720p。");

            if (bool qOverride = config->QualityRatioOverrideEnabled.value_or_default();
                MenuText::Checkbox("按质量档位覆盖", &qOverride))
            {
                config->QualityRatioOverrideEnabled = qOverride;

                if (qOverride)
                    config->UpscaleRatioOverrideEnabled = false;
            }

            ShowHelpMarker("分别覆盖各档位比例；游戏不一定支持所有档位。1080p 输出使用 1.5 倍时，内部为 720p。");

            if (config->UpscaleRatioOverrideEnabled.value_or_default())
            {
                float urOverride = config->UpscaleRatioOverrideValue.value_or_default();
                MenuText::SliderFloat("统一比例", &urOverride, minSliderLimit, maxSliderLimit, "%.3f");
                config->UpscaleRatioOverrideValue = urOverride;
            }

            if (config->QualityRatioOverrideEnabled.value_or_default())
            {
                float qDlaa = config->QualityRatio_DLAA.value_or_default();
                if (MenuText::SliderFloat("DLAA", &qDlaa, minSliderLimit, maxSliderLimit, "%.3f"))
                    config->QualityRatio_DLAA = qDlaa;

                float qUq = config->QualityRatio_UltraQuality.value_or_default();
                if (MenuText::SliderFloat("超高质量", &qUq, minSliderLimit, maxSliderLimit, "%.3f"))
                    config->QualityRatio_UltraQuality = qUq;

                float qQ = config->QualityRatio_Quality.value_or_default();
                if (MenuText::SliderFloat("质量", &qQ, minSliderLimit, maxSliderLimit, "%.3f"))
                    config->QualityRatio_Quality = qQ;

                float qB = config->QualityRatio_Balanced.value_or_default();
                if (MenuText::SliderFloat("均衡", &qB, minSliderLimit, maxSliderLimit, "%.3f"))
                    config->QualityRatio_Balanced = qB;

                float qP = config->QualityRatio_Performance.value_or_default();
                if (MenuText::SliderFloat("性能", &qP, minSliderLimit, maxSliderLimit, "%.3f"))
                    config->QualityRatio_Performance = qP;

                float qUp = config->QualityRatio_UltraPerformance.value_or_default();
                if (MenuText::SliderFloat("极致性能", &qUp, minSliderLimit, maxSliderLimit, "%.3f"))
                    config->QualityRatio_UltraPerformance = qUp;
            }
        }

        if (currentFeature != nullptr && !currentFeature->IsFrozen())
        {
            // OUTPUT SCALING -----------------------------
            if (auto ch = ScopedCollapsingHeader("输出缩放"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                // if motion vectors are not display size
                ImGui::BeginDisabled(!currentFeature->LowResMV() &&
                                     currentFeature->RenderWidth() != currentFeature->DisplayWidth());

                float defaultRatio = 1.5f;

                if (_ssRatio == 0.0f)
                {
                    _ssRatio = config->OutputScalingMultiplier.value_or(defaultRatio);
                    _ssEnabled = config->OutputScalingEnabled.value_or_default();
                    _ssDownsampler = config->OutputScalingDownscaler.value_or_default();
                }

                ImGui::BeginDisabled((currentBackend == Upscaler::XeSS || currentBackend == Upscaler::DLSS) &&
                                     currentFeature->RenderWidth() > currentFeature->DisplayWidth());
                MenuText::Checkbox("启用输出缩放###启用", &_ssEnabled);
                ImGui::EndDisabled();

                ShowHelpMarker("先输出到更高内部尺寸，再缩小到显示器尺寸。小于 1 降低开销，大于 1 提高锐度并增加开销。灰色不可选时请查 Wiki 的虚幻引擎说明；下方显示目标分辨率与总比例，总比例最大 3。");

                ImGui::BeginDisabled(!_ssEnabled || currentFeature->RenderWidth() > currentFeature->DisplayWidth());
                MenuText::SliderFloat("比例", &_ssRatio, 0.5f, 3.0f, "%.2f");
                ImGui::EndDisabled();

                ImGui::BeginDisabled(!_ssEnabled);
                {
                    // clang-format off
                    std::vector<MenuOption<Scaler>> ds_options = {
                        { Scaler::FSR1, "FSR1",
                            "默认方案，画质较好且速度很快。" },
                        { Scaler::Bicubic, "双三次",
                            "最快的传统方案，画面较柔和，适合部分缩小场景。" },
                        { Scaler::CatmullRom, "Catmull-Rom",
                            "主要用于缩小，保留对比且伪影少，但比 Lanczos 柔和。" },
                        { Scaler::Lanczos2, "Lanczos2",
                            "比 Lanczos3 更轻更快，振铃较少，但稍模糊。" },
                        { Scaler::Lanczos3, "Lanczos3",
                            "比 Lanczos2 更重更锐利，也更容易振铃；与 Kaiser3 同属高质量方案。" },
                        { Scaler::Kaiser2, "Kaiser2",
                            "类似 Lanczos2，更平滑、伪影更少，但稍模糊。" },
                        { Scaler::Kaiser3, "Kaiser3",
                            "类似 Lanczos3，伪影少得多，但 GPU 开销高得多。" },
                        { Scaler::Magic, "MAGIC",
                            "专门减少伪影，消除强烈光晕，外观自然但可能稍柔和。" }
                    };
                    // clang-format on

                    const bool isUpsampleRatio = _ssRatio < 1.0f;
                    const std::string disabledReason = "比例低于 1 时仅支持 FSR1 和双三次。";

                    for (auto& opt : ds_options)
                    {
                        if (isUpsampleRatio && opt.value > Scaler::Bicubic)
                            opt.set_disabled(true, opt.tooltip + "\n\n" + disabledReason);
                    }

                    if (isUpsampleRatio && _ssDownsampler > Scaler::Bicubic)
                        _ssDownsampler = Scaler::FSR1;

                    PopulateCombo("缩小滤镜", _ssDownsampler, ds_options);
                }
                ImGui::EndDisabled();

                bool applyEnabled = _ssEnabled != config->OutputScalingEnabled.value_or_default() ||
                                    _ssRatio != config->OutputScalingMultiplier.value_or(defaultRatio) ||
                                    _ssDownsampler != config->OutputScalingDownscaler.value_or_default();

                ImGui::BeginDisabled(!applyEnabled);
                if (MenuText::Button("应用更改"))
                {
                    config->OutputScalingEnabled = _ssEnabled;
                    config->OutputScalingMultiplier = _ssRatio;

                    if (_ssRatio < 1.0f && _ssDownsampler > Scaler::Bicubic)
                        _ssDownsampler = Scaler::FSR1;

                    config->OutputScalingDownscaler = _ssDownsampler;

                    const bool usesDlssd = currentFeature->GetUpscalerType() == Upscaler::DLSSD;
                    if (usesDlssd)
                        state.newBackend = Upscaler::DLSSD;
                    else
                        state.newBackend = currentBackend;

                    MARK_ALL_BACKENDS_CHANGED();
                }
                ImGui::EndDisabled();

                if (currentFeature != nullptr && !currentFeature->IsFrozen())
                {
                    MenuText::TextDisabled("输出缩放：%s · %dx%d（%.2fx）· 抖动 %d",
                                config->OutputScalingEnabled.value_or_default() ? "已启用" : "已关闭",
                                (uint32_t) (currentFeature->DisplayWidth() * _ssRatio),
                                (uint32_t) (currentFeature->DisplayHeight() * _ssRatio),
                                ((float) currentFeature->DisplayWidth() * _ssRatio) /
                                    (float) currentFeature->RenderWidth(),
                                currentFeature->JitterCount());
                }

                ImGui::EndDisabled();
            }
        }

        // INIT -----------------------------
        // Full-width rows keep localized labels, switches and their inline reset/help attachments together.
        {
            ImGui::Spacing();
            if (auto ch = ScopedCollapsingHeader("初始化标志###高级初始化标志"); ch.IsHeaderOpen())
            {
                ScopedIndent indent {};
                ImGui::Spacing();

                // AutoExposure is always enabled for XeSS with native Dx11.
                const bool autoExposureDisabled = state.api == API::DX11 && currentBackend == Upscaler::XeSS;
                ImGui::BeginDisabled(autoExposureDisabled);
                if (bool autoExposure = currentFeature->AutoExposure(); MenuText::Checkbox("自动曝光", &autoExposure))
                {
                    config->AutoExposure = autoExposure;
                    ReInitUpscaler();
                }
                const bool exposureHelpHovered = MenuText::ItemHelpHovered();
                ShowResetButton(&config->AutoExposure, "R");
                MenuText::ItemHelp(exposureHelpHovered,
                    "部分虚幻引擎游戏需要此设置。颜色闪烁或物体拖影时可尝试。");
                ImGui::EndDisabled();

                auto accessToReactiveMask = currentFeature->AccessToReactiveMask();
                ImGui::BeginDisabled(!accessToReactiveMask);

                bool canUseReactiveMask =
                    accessToReactiveMask && currentBackend != Upscaler::DLSS &&
                    (currentBackend != Upscaler::XeSS || currentFeature->Version() >= feature_version { 2, 0, 1 });

                bool disableReactiveMask = config->DisableReactiveMask.value_or(!canUseReactiveMask);

                if (MenuText::Checkbox("禁用反应遮罩", &disableReactiveMask))
                {
                    config->DisableReactiveMask = disableReactiveMask;

                    if (currentBackend == Upscaler::XeSS)
                    {
                        state.newBackend = currentBackend;
                        MARK_ALL_BACKENDS_CHANGED();
                    }
                }

                ImGui::EndDisabled();

                if (accessToReactiveMask)
                    ShowHelpMarker("控制反应遮罩的使用。原本提供给 DLSS 的反应遮罩与 FSR／XeSS 配合时可能降低画质。");
                else
                    ShowHelpMarker("游戏未提供反应遮罩，此选项不可用。");

                if (bool depth = currentFeature->DepthInverted(); MenuText::Checkbox("反向深度", &depth))
                {
                    config->DepthInverted = depth;
                    ReInitUpscaler();
                }
                ShowResetButton(&config->DepthInverted, "R##2");
                ShowHelpMarker("通常无需更改。");

                if (bool hdr = currentFeature->IsHdr(); MenuText::Checkbox("HDR", &hdr))
                {
                    config->HDR = hdr;
                    ReInitUpscaler();
                }
                ShowResetButton(&config->HDR, "R##1");
                ShowHelpMarker("可能改善部分游戏的紫色偏色。");

                if (bool mv = !currentFeature->LowResMV(); MenuText::Checkbox("显示分辨率运动矢量", &mv))
                {
                    config->DisplayResolution = mv;

                    // Disable output scaling when
                    // Display res MV is active
                    if (mv)
                    {
                        config->OutputScalingEnabled = false;
                        _ssEnabled = false;
                    }

                    ReInitUpscaler();
                }
                ShowResetButton(&config->DisplayResolution, "R##4");
                ShowHelpMarker("主要用于修正虚幻引擎游戏左上画面模糊。");

                if (bool jitter = currentFeature->JitteredMV(); MenuText::Checkbox("消除抖动偏移", &jitter))
                {
                    config->JitterCancellation = jitter;
                    ReInitUpscaler();
                }
                ShowResetButton(&config->JitterCancellation, "R##3");
                ShowHelpMarker("修正运动数据中已包含抖动的游戏。");

                if (currentFeature->AccessToReactiveMask() && currentBackend != Upscaler::DLSS)
                {
                    ImGui::BeginDisabled(config->DisableReactiveMask.value_or(currentBackend == Upscaler::XeSS));

                    bool binaryMask = state.api == Vulkan || currentBackend == Upscaler::XeSS;
                    auto defaultBias = binaryMask ? 0.0f : 0.45f;
                    auto maskBias = config->DlssReactiveMaskBias.value_or(defaultBias);

                    if (!binaryMask)
                    {
                        if (MenuText::SliderFloat("反应遮罩偏差", &maskBias, 0.0f, 0.9f, "%.2f"))
                            config->DlssReactiveMaskBias = maskBias;

                        ShowHelpMarker("大于 0 时启用反应遮罩。");
                    }
                    else
                    {
                        bool useRM = maskBias > 0.0f;
                        if (MenuText::Checkbox("使用二值反应遮罩", &useRM))
                        {
                            if (useRM)
                                config->DlssReactiveMaskBias = 0.45f;
                            else
                                config->DlssReactiveMaskBias.reset();
                        }
                    }

                    ImGui::EndDisabled();
                }
            }
        }
    }
}

void MenuCommon::RenderMagnifierSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;

    // Magnifier -----------------------------
    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("放大镜"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        bool magnifierEnabled = config->MagnifierEnabled.value_or_default();
        if (MenuText::Checkbox("启用放大镜", &magnifierEnabled))
            config->MagnifierEnabled = magnifierEnabled;

        ImGui::BeginDisabled(!magnifierEnabled);

        float magnifierSize = config->MagnifierSize.value_or_default();
        if (MenuText::SliderFloat("尺寸", &magnifierSize, 5.0f, 50.0f, "画面的 %.1f%%"))
            config->MagnifierSize = magnifierSize;

        int zoomFactor = config->MagnifierZoomFactor.value_or_default();
        if (MenuText::SliderInt("放大倍数", &zoomFactor, 2, 20, "%dx"))
            config->MagnifierZoomFactor = zoomFactor;

        float borderSize = config->MagnifierBorderSize.value_or_default();
        if (MenuText::SliderFloat("边框宽度", &borderSize, 0.0f, 2.0f, "画面的 %.2f%%"))
            config->MagnifierBorderSize = borderSize;

        bool staticMode = config->MagnifierStaticPosX.has_value() && config->MagnifierStaticPosY.has_value();
        int posMode = staticMode ? 1 : 0;
        static const char* posModeNames[] = { "跟随光标", "固定位置" };
        if (MenuText::Segmented("定位模式", &posMode, posModeNames, IM_ARRAYSIZE(posModeNames)))
        {
            if (posMode == 1)
            {
                config->MagnifierStaticPosX = 50.0f;
                config->MagnifierStaticPosY = 50.0f;
                staticMode = true;
            }
            else
            {
                config->MagnifierStaticPosX.reset();
                config->MagnifierStaticPosY.reset();
                staticMode = false;
            }
        }
        if (staticMode)
        {
            float staticX = config->MagnifierStaticPosX.value();
            float staticY = config->MagnifierStaticPosY.value();
            if (NextgenWidgets::ScreenPositionPad(
                    "##magnifier-pos-pad", staticX, staticY, magnifierSize,
                    NextgenUi::English() ? "Drag on the screen pad to place the magnifier"
                                         : "在迷你屏幕上直接拖动以定位放大镜"))
            {
                config->MagnifierStaticPosX = staticX;
                config->MagnifierStaticPosY = staticY;
            }
            if (MenuText::SliderFloat("固定位置 X", &staticX, 0.0f, 100.0f, "%.1f%%"))
                config->MagnifierStaticPosX = staticX;

            if (MenuText::SliderFloat("固定位置 Y", &staticY, 0.0f, 100.0f, "%.1f%%"))
                config->MagnifierStaticPosY = staticY;
        }
        else
        {
            float offsetX = config->MagnifierCursorOffsetX.value_or_default();
            if (MenuText::SliderFloat("光标偏移 X", &offsetX, -300.0f, 300.0f, "%.0f px"))
                config->MagnifierCursorOffsetX = offsetX;

            float offsetY = config->MagnifierCursorOffsetY.value_or_default();
            if (MenuText::SliderFloat("光标偏移 Y", &offsetY, -300.0f, 300.0f, "%.0f px"))
                config->MagnifierCursorOffsetY = offsetY;
        }

        ImGui::EndDisabled();
        ImGui::Spacing();
    }
}
void MenuCommon::RenderQuirksSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;

    // QUIRKS -----------------------------
    if (state.detectedQuirks.size() > 0)
    {
        ImGui::Spacing();
        if (auto ch = ScopedCollapsingHeader("已启用的兼容修正"); ch.IsHeaderOpen())
        {
            ScopedIndent indent {};
            ImGui::Spacing();

            for (const auto& quirk : state.detectedQuirks)
            {
                MenuText::TextWrapped("%s", quirk.c_str());
            }
        }
    }
}

void MenuCommon::RenderAdvancedSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& currentFeature = ctx.currentFeature;

    // ADVANCED SETTINGS -----------------------------
    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("高级设置"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        if (currentFeature != nullptr && !currentFeature->IsFrozen())
        {
            bool extendedLimits = config->ExtendedLimits.value_or_default();
            if (MenuText::Checkbox("启用扩展范围", &extendedLimits))
                config->ExtendedLimits = extendedLimits;

            ShowHelpMarker("扩大质量档位滑块范围，会改变分辨率检测逻辑，可能造成异常或崩溃。");
        }

        bool pcShaders = config->UsePrecompiledShaders.value_or_default();
        if (MenuText::Checkbox("使用预编译着色器", &pcShaders))
        {
            config->UsePrecompiledShaders = pcShaders;
            state.newBackend = currentBackend;
            MARK_ALL_BACKENDS_CHANGED();
        }

        // DRS
        MenuText::SeparatorText("动态分辨率缩放（DRS）");
        if (bool drsMin = config->DrsMinOverrideEnabled.value_or_default();
            MenuText::Checkbox("覆盖最低值", &drsMin))
            config->DrsMinOverrideEnabled = drsMin;
        ShowHelpMarker("修正忽略官方 DRS 范围的游戏。");

        if (bool drsMax = config->DrsMaxOverrideEnabled.value_or_default();
            MenuText::Checkbox("覆盖最高值", &drsMax))
            config->DrsMaxOverrideEnabled = drsMax;
        ShowHelpMarker("修正忽略官方 DRS 范围的游戏。");

        // Non-DLSS hotfixes -----------------------------
        if (currentFeature != nullptr && !currentFeature->IsFrozen() && currentBackend != Upscaler::DLSS)
        {
            // BARRIERS -----------------------------
            ImGui::Spacing();
            if (MenuText::TreeNode("资源状态屏障"))
            {
                AddResourceBarrier("颜色", &config->ColorResourceBarrier);
                AddResourceBarrier("深度", &config->DepthResourceBarrier);
                AddResourceBarrier("运动", &config->MVResourceBarrier);
                AddResourceBarrier("曝光", &config->ExposureResourceBarrier);
                AddResourceBarrier("遮罩", &config->MaskResourceBarrier);
                AddResourceBarrier("输出", &config->OutputResourceBarrier);
                ImGui::TreePop();
            }

            // HOTFIXES -----------------------------
            if (state.api == DX12)
            {
                if (MenuText::TreeNode("根签名"))
                {
                    if (bool crs = config->RestoreComputeSignature.value_or_default();
                        MenuText::Checkbox("恢复计算根签名", &crs))
                        config->RestoreComputeSignature = crs;

                    if (bool grs = config->RestoreGraphicSignature.value_or_default();
                        MenuText::Checkbox("恢复图形根签名", &grs))
                        config->RestoreGraphicSignature = grs;
                    ImGui::TreePop();
                }
            }
        }
    }
}

void MenuCommon::RenderLoggingSettings(RenderMenuContext& ctx)
{
    auto config = ctx.config;

    // LOGGING -----------------------------
    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("日志"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        if (config->LogToConsole.value_or_default() || config->LogToFile.value_or_default() ||
            config->LogToNGX.value_or_default())
            spdlog::default_logger()->set_level((spdlog::level::level_enum) config->LogLevel.value_or_default());
        else
            spdlog::default_logger()->set_level(spdlog::level::off);

        if (bool toFile = config->LogToFile.value_or_default(); MenuText::Checkbox("写入文件", &toFile))
        {
            config->LogToFile = toFile;
            PrepareLogger();
        }

        if (bool toConsole = config->LogToConsole.value_or_default(); MenuText::Checkbox("输出到控制台", &toConsole))
        {
            config->LogToConsole = toConsole;
            PrepareLogger();
        }

        const char* logLevels[] = { "详细跟踪", "调试", "信息", "警告", "错误" };
        int selectedLevel=int(config->LogLevel.value_or_default());
        if(MenuText::Segmented("日志级别",&selectedLevel,logLevels,IM_ARRAYSIZE(logLevels)))
        {
            config->LogLevel=selectedLevel;
            spdlog::default_logger()->set_level((spdlog::level::level_enum)selectedLevel);
        }
    }
}

void MenuCommon::RenderThemeSettings(RenderMenuContext& ctx)
{
    auto config = ctx.config;

    // THEME -----------------------------
    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("菜单主题与颜色"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        bool lightTheme = config->LightTheme.value_or_default();
        if (MenuText::Checkbox("浅色主题", &lightTheme))
        {
            config->LightTheme = lightTheme;
            RebuildStyle(ctx.menuResScale);
        }

        auto alpha = config->MenuBGColorA.value_or_default();
        if (MenuText::SliderFloat("背景透明度", &alpha, 0.0f, 1.0f))
        {
            config->MenuBGColorA = alpha;
            RebuildStyle(ctx.menuResScale);
        }

        if (MenuText::Button("重置背景色"))
        {
            config->MenuBGColorR.reset();
            config->MenuBGColorG.reset();
            config->MenuBGColorB.reset();
            config->MenuBGColorA.reset();
            RebuildStyle(ctx.menuResScale);
        }

        ImGui::Spacing();
    }
}

void MenuCommon::RenderFpsOverlaySettings(RenderMenuContext& ctx)
{
    auto config = ctx.config;

    // FPS OVERLAY -----------------------------
    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("帧率叠加层"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        bool fpsEnabled = config->ShowFps.value_or_default();
        if (MenuText::Checkbox("启用帧率叠加层", &fpsEnabled))
            config->ShowFps = fpsEnabled;
        ShowHelpMarker("可独立常开，不需要启用 FG 或 NR。Reflex 计时类型可显示 NR 的真实 GPU 耗时条；NR 从当前呈现条右端向右画，长度为真实已完成耗时，横向锚点仅为示意，不代表同帧 GPU 时序。没有有效样本时显示暂无数据。");

        bool fpsHorizontal = config->FpsOverlayHorizontal.value_or_default();
        if (MenuText::Checkbox("横向布局", &fpsHorizontal))
            config->FpsOverlayHorizontal = fpsHorizontal;

        const bool en = NextgenUi::English();
        const char* cornerLabels[4] = {
            en ? "Top-L" : "左上", en ? "Top-R" : "右上",
            en ? "Bot-L" : "左下", en ? "Bot-R" : "右下"
        };
        int overlayPosChoice = std::clamp<int>((int) config->FpsOverlayPosition.value_or_default(), 0, 3);
        MenuText::TextDisabled("叠加层位置");
        if (NextgenWidgets::ScreenCornerPicker("##fps-corner-picker", overlayPosChoice, fpsHorizontal, cornerLabels))
            config->FpsOverlayPosition = (FpsOverlayPos) overlayPosChoice;

        const char* fpsType[] = { "仅帧率", "简洁",       "详细",      "详细＋图表",
                                  "完整",     "完整＋图表", "Reflex 计时" };
        const char* selectedType = fpsType[std::clamp(static_cast<int>(config->FpsOverlayType.value_or_default()), 0, static_cast<int>(std::size(fpsType)) - 1)];

        if (MenuText::BeginCombo("叠加层类型", selectedType))
        {
            for (int n = 0; n < std::size(fpsType); n++)
            {
                if (MenuText::Selectable(fpsType[n], (config->FpsOverlayType.value_or_default() == n)))
                    config->FpsOverlayType = (FpsOverlay) n;
            }

            ImGui::EndCombo();
        }

        bool showCpuLatency = config->FpsOverlayCpuLatency.value_or_default();
        if (MenuText::Checkbox("显示源帧 CPU 延迟表", &showCpuLatency))
            config->FpsOverlayCpuLatency = showCpuLatency;
        ShowHelpMarker("独立于 Reflex 图表。只显示同次源 Present 的实测 CPU 顺序，无法对齐的阶段保留为未知。不需要改动插帧、限帧或低延迟设置。");

        if (MenuText::TreeNode("外观与缩放"))
        {
            float fpsAlpha = config->FpsOverlayAlpha.value_or_default();
            if (MenuText::SliderFloat("背景透明度", &fpsAlpha, 0.0f, 1.0f, "%.2f"))
                config->FpsOverlayAlpha = fpsAlpha;

            const char* options[] = { "跟随菜单", "0.5", "0.6", "0.7", "0.8", "0.9", "1.0", "1.1", "1.2",
                                      "1.3",          "1.4", "1.5", "1.6", "1.7", "1.8", "1.9", "2.0" };
            const float scale = config->FpsScale.value_or(0.0f);
            int currentIndex = std::isfinite(scale) ? std::max(int(std::clamp(scale, 0.0f, 2.0f) * 10.0f) - 4, 0) : 0;
            float values[] = { 0.0f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f, 1.0f, 1.1f, 1.2f,
                               1.3f, 1.4f, 1.5f, 1.6f, 1.7f, 1.8f, 1.9f, 2.0f };

            if (MenuText::SliderInt("缩放", &currentIndex, 0, IM_ARRAYSIZE(options) - 1, options[currentIndex],
                                 ImGuiSliderFlags_ClampOnInput))
            {
                if (currentIndex == 0)
                    config->FpsScale.reset();
                else
                    config->FpsScale = values[currentIndex];
            }

            bool useTheme = config->OverlaysUseTheme.value_or_default();
            if (MenuText::Checkbox("使用主题颜色", &useTheme))
                config->OverlaysUseTheme = useTheme;

            ImGui::TreePop();
        }
    }
}

void MenuCommon::RenderApiAndTextureSettings(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& currentFeature = ctx.currentFeature;
    auto& menuResScale = ctx.menuResScale;

    // DX11 & DX12 -----------------------------
    if (state.swapchainApi != Vulkan || state.swapchainInteropApi == SwapchainInteropApi::VkwDx12)
    {
        // V-SYNC -----------------------------
        ImGui::Spacing();
        if (auto ch = ScopedCollapsingHeader("垂直同步设置"); ch.IsHeaderOpen())
        {
            ScopedIndent indent {};
            ImGui::Spacing();

            // One tri-state choice replaces the former on/off checkbox pair and Reset button;
            // the stored ForceVsync/VsyncInterval semantics are unchanged.
            int vsyncMode = !config->ForceVsync.has_value() ? 0 : (config->ForceVsync.value() ? 1 : 2);
            bool vsyncChanged = false;
            const char* vsyncModes[] = { "游戏默认", "强制开启", "强制关闭" };
            if (MenuText::Segmented("垂直同步", &vsyncMode, vsyncModes, IM_ARRAYSIZE(vsyncModes)))
            {
                if (vsyncMode == 0)
                    config->ForceVsync.reset();
                else
                    config->ForceVsync = (vsyncMode == 1);
                vsyncChanged = true;
            }
            ShowHelpMarker("强制垂直同步开关与同步间隔");

            if (vsyncMode == 1)
            {
                const char* vsyncIntervals[] = { "0", "1", "2", "3" };
                int vsyncInterval = std::clamp<int>((int) config->VsyncInterval.value_or_default(), 0, 3);
                if (MenuText::Segmented("同步间隔", &vsyncInterval, vsyncIntervals, IM_ARRAYSIZE(vsyncIntervals)))
                {
                    config->VsyncInterval = vsyncInterval;
                    vsyncChanged = true;
                }

                ShowHelpMarker("控制 DXGI 呈现等待的刷新周期。0 为立即呈现，不等垂直同步；1 为每次刷新呈现；2 以上为每隔若干次刷新呈现，会降低有效帧率。高值可能减少撕裂，但增加延迟并限制帧率。通常低延迟用 0，普通垂直同步用 1。");
            }

            // FGHooks::FGPresent sends 1 instead (Intel: XeLL, which XeFG runs with, needs sync interval 1)
            if (config->ForceVsync.value_or(false) && config->VsyncInterval.value_or_default() > 1 &&
                state.activeFgOutput == FGOutput::XeFG)
            {
                MenuText::TextDisabled("XeFG 使用同步间隔 1，运行时不采用 %d。",
                                    config->VsyncInterval.value_or_default());
            }

            if (vsyncChanged && state.activeFgOutput == FGOutput::XeFG && state.currentFG != nullptr)
            {
                // To prevent XeLL issues
                LOG_DEBUG("V-Sync change detected, forcing XeFG reset");
                state.WAR_xefgRequestFGToggle = true;
            }
        }

        // MIPMAP BIAS & Anisotropy -----------------------------
        ImGui::Spacing();
        if (auto ch = ScopedCollapsingHeader("纹理 Mipmap 偏移"); ch.IsHeaderOpen())
        {
            ScopedIndent indent {};
            ImGui::Spacing();
            if (config->MipmapBiasOverride.has_value() && _mipBias == 0.0f)
                _mipBias = config->MipmapBiasOverride.value();

            MenuText::SliderFloat("纹理 Mipmap 偏移##2", &_mipBias, -15.0f, 15.0f, "%.6f");
            ShowHelpMarker("可能改善纹理模糊。负值更锐利，正值更模糊，对性能有小幅影响。");

            ImGui::BeginDisabled(!config->MipmapBiasOverride.has_value());
            {
                ImGui::BeginDisabled(config->MipmapBiasScaleOverride.has_value() &&
                                     config->MipmapBiasScaleOverride.value());
                {
                    bool mbFixed = config->MipmapBiasFixedOverride.value_or_default();
                    if (MenuText::Checkbox("固定偏移覆盖", &mbFixed))
                    {
                        config->MipmapBiasScaleOverride.reset();
                        config->MipmapBiasFixedOverride = mbFixed;
                    }

                    ShowHelpMarker("所有纹理使用相同覆盖值。");
                }
                ImGui::EndDisabled();

                ImGui::BeginDisabled(config->MipmapBiasFixedOverride.has_value() &&
                                     config->MipmapBiasFixedOverride.value());
                {
                    bool mbScale = config->MipmapBiasScaleOverride.value_or_default();
                    if (MenuText::Checkbox("比例偏移覆盖", &mbScale))
                    {
                        config->MipmapBiasFixedOverride.reset();
                        config->MipmapBiasScaleOverride = mbScale;
                    }

                    ShowHelpMarker("覆盖值作为比例乘数；此模式用正值提高锐度。");
                }
                ImGui::EndDisabled();

                bool mbAll = config->MipmapBiasOverrideAll.value_or_default();
                if (MenuText::Checkbox("覆盖所有纹理偏移", &mbAll))
                    config->MipmapBiasOverrideAll = mbAll;

                ShowHelpMarker("覆盖所有纹理 Mipmap 值；通常仅覆盖负偏移。");
            }
            ImGui::EndDisabled();

            ImGui::BeginDisabled(config->MipmapBiasOverride.has_value() &&
                                 config->MipmapBiasOverride.value() == _mipBias);
            {
                if (MenuText::Button("设置"))
                {
                    config->MipmapBiasOverride = _mipBias;
                    state.lastMipBias = 100.0f;
                    state.lastMipBiasMax = -100.0f;
                }
            }
            ImGui::EndDisabled();

            ImGui::SameLine(0.0f, 6.0f);

            ImGui::BeginDisabled(!config->MipmapBiasOverride.has_value());
            {
                if (MenuText::Button("重置"))
                {
                    config->MipmapBiasOverride.reset();
                    _mipBias = 0.0f;
                    state.lastMipBias = 100.0f;
                    state.lastMipBiasMax = -100.0f;
                }
            }
            ImGui::EndDisabled();

            if (config->MipmapBiasOverride.has_value())
            {
                if (config->MipmapBiasFixedOverride.value_or_default())
                {
                    MenuText::Text("当前：%.3f／%.3f，目标：%.3f", state.lastMipBias, state.lastMipBiasMax,
                                config->MipmapBiasOverride.value());
                }
                else if (config->MipmapBiasScaleOverride.value_or_default())
                {
                    MenuText::Text("当前：%.3f／%.3f，目标：基础值 × %.3f", state.lastMipBias, state.lastMipBiasMax,
                                config->MipmapBiasOverride.value());
                }
                else
                {
                    MenuText::Text("当前：%.3f／%.3f，目标：基础值 + %.3f", state.lastMipBias, state.lastMipBiasMax,
                                config->MipmapBiasOverride.value());
                }
            }
            else
            {
                MenuText::Text("当前：%.3f／%.3f", state.lastMipBias, state.lastMipBiasMax);
            }

            MenuText::TextDisabled("更改分辨率或预设后生效。");
        }
    }
}

void MenuCommon::RenderKeybindSettings(RenderMenuContext& ctx)
{
    auto config = ctx.config;

    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("快捷键"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        MenuText::TextDisabled("不支持组合键；按 Esc 取消，Backspace 清除。");
        ImGui::Spacing();

        static auto menu = Keybind("菜单", 10);
        static auto fpsOverlay = Keybind("帧率叠加层", 11);
        static auto fpsOverlayCycle = Keybind("循环切换帧率叠加层", 12);
        static auto fgEnable = Keybind("帧生成", 13);
        static auto dlssNrToggle = Keybind("神经渲染", 14);
        static auto currentOutput = Keybind("Capture current output (DX12 / NR debug)", 15);

        menu.Render(config->ShortcutKey);
        fpsOverlay.Render(config->FpsShortcutKey);
        fpsOverlayCycle.Render(config->FpsCycleShortcutKey);
        bool fgShortcutEnabled = config->FGShortcutEnabled.value_or_default();
        if (MenuText::Checkbox("启用帧生成快捷键（默认关闭）", &fgShortcutEnabled))
        {
            config->FGShortcutEnabled = fgShortcutEnabled;
            ResetFgShortcut();
            LogFgShortcutPolicy(config, "menu-opt-in");
        }
        ShowHelpMarker("仅明确启用后生效；输入文本、操作菜单或捕获按键时暂停。恢复后须先松键，再重新按下并松开。");
        if (!fgShortcutEnabled)
            fgEnable.CancelCapture();
        ImGui::BeginDisabled(!fgShortcutEnabled);
        fgEnable.Render(config->FGShortcutKey);
        ImGui::EndDisabled();
        dlssNrToggle.Render(config->DlssNrToggleKey);

        if (MenuText::TreeNode("调试截屏快捷键"))
        {
            currentOutput.Render(config->CurrentOutputCaptureKey);
            ShowHelpMarker("保存当前输出。Shift + 截屏键：单帧呈现重构阶段。Ctrl + Shift + 截屏键：短序列中央区域，用于比较帧间明暗。仅支持已认证的呈现重构路径。");
            const auto capture = DlssNr::CurrentOutputCaptureStatus();
            MenuText::TextWrapped("%s", capture.message.c_str());
            if (!capture.directory.empty()) MenuText::TextWrapped("%s", capture.directory.c_str());
            ImGui::TreePop();
        }
    }
}

// Height of the graphs and bottom bar, measured last frame so the page view can leave room for them.
static float mainMenuFooterHeight = 0.0f;

namespace {
struct GrantInput
{
    std::array<char, 48> token{};
    ImGuiID id = 0;
    bool presented = false;
    void Clear()
    {
        if (!id) return;
        SecureZeroMemory(token.data(), token.size());
        if (auto* context = ImGui::GetCurrentContext())
        {
            if (context->ActiveId == id) ImGui::ClearActiveID();
            if (auto* edit = ImGui::GetInputTextState(id))
            {
                if (edit->TextA.Size) SecureZeroMemory(edit->TextA.Data, edit->TextA.Size);
                if (edit->TextToRevertTo.Size) SecureZeroMemory(edit->TextToRevertTo.Data, edit->TextToRevertTo.Size);
                edit->ID = 0;
            }
            auto& deactivated = context->InputTextDeactivatedState;
            if (deactivated.ID == id && deactivated.TextA.Size)
                SecureZeroMemory(deactivated.TextA.Data, deactivated.TextA.Size);
        }
        id = 0;
    }
} grantInput;
}

static void RenderMiAuthorization()
{
    using mi::auth::Status;
    static const auto game = gimi::runtime::GameFromExecutable(Util::ExePath().filename().wstring());
    const auto status = gimi::MiAuthorizationStatus();
    if (game == gimi::runtime::Game::Unknown || status == Status::Unavailable)
    {
        ImGui::TextWrapped("%s", game == gimi::runtime::Game::Unknown
            ? MiText("当前游戏不支持 MOD 授权。", "MOD authorization is unavailable for this game.")
            : MiText("MOD 授权模块不可用。", "The MOD authorization module is unavailable."));
        return;
    }

    const char* message = nullptr;
    switch (status)
    {
    case Status::Pending: message = MiText("正在联网授权…", "Authorizing…"); break;
    case Status::Active: message = MiText("已授权", "Authorized"); break;
    case Status::Expired: message = MiText("授权已过期", "Authorization expired"); break;
    case Status::InvalidInput: message = MiText("请检查 F6 Key 格式。", "Check the F6 Key format."); break;
    case Status::Denied: message = MiText("F6 Key 无效或已撤销。", "The F6 Key is invalid or has been revoked."); break;
    case Status::NetworkError: message = MiText("无法完成联网授权，请重试。", "Online authorization failed. Try again."); break;
    case Status::InvalidResponse: message = MiText("无法验证服务器签发的授权。", "The server grant could not be verified."); break;
    case Status::DeviceUnavailable: message = MiText("无法使用 Windows TPM 设备密钥。", "The Windows TPM device key is unavailable."); break;
    case Status::DeviceMismatch: message = MiText("这把 F6 Key 已绑定其他设备，请联系管理员换绑。", "This F6 Key is bound to another device. Contact the administrator to transfer it."); break;
    case Status::StorageError: message = MiText("无法访问 Windows 凭据管理器。", "Windows Credential Manager is unavailable."); break;
    case Status::Retrying: message = MiText("暂时无法联网授权，正在后台重试…", "Authorization is temporarily unavailable. Retrying in the background…"); break;
    default: break;
    }
    if (status == Status::Active || status == Status::Pending)
    {
        ImGui::TextWrapped("%s", message);
        return;
    }

    auto& token = grantInput.token;
    const char* tokenLabel = "F6 Key###f6.grant";
    grantInput.presented = true;
    grantInput.id = ImGui::GetID(tokenLabel);
    ImGui::InputText(tokenLabel, token.data(), token.size(), ImGuiInputTextFlags_Password | ImGuiInputTextFlags_NoUndoRedo);
    ImGui::BeginDisabled(token[0] == '\0');
    if (ImGui::Button(MiText("联网授权", "Authorize online")))
    {
        gimi::RequestMiAuthorization(token.data());
        grantInput.Clear();
    }
    ImGui::EndDisabled();
    if (message) ImGui::TextWrapped("%s", message);
}

void MenuCommon::RenderMainMenuPages(RenderMenuContext& ctx)
{
    using MenuPages::Page;

    auto config = ctx.config;
    static const bool modGame = gimi::runtime::GameFromExecutable(Util::ExePath().filename().wstring()) !=
        gimi::runtime::Game::Unknown;
    const bool modStartupComplete = modGame && gimi::IsMiAsiStartupComplete();
    const bool modAvailable = modGame && gimi::IsMiAsiAvailable();
    const MenuPages::ModAccess modAccess {modAvailable, modAvailable && gimi::IsMiAuthorized()};

    static Page page = Page::Upscaler;
    static bool pageLoaded = false;

    if (!pageLoaded)
    {
        const auto savedPage = MenuPages::PageFromName(config->MenuPage.value_or(""));
        if (!modGame || MenuPages::GroupOf(savedPage) != MenuPages::Group::Mod || modStartupComplete)
        {
            pageLoaded = true;
            page = modAccess.Resolve(savedPage);
        }
    }

    const auto select = [&](Page next)
    {
        next = modAccess.Resolve(next);
        if (next != page)
        {
            DlssNr::CommitPendingMenuEdits();
            pageLoaded = true;
            page = next;
            config->MenuPage = std::string(MenuPages::Name(next));
        }
    };

    // A page another part of the menu asked for (a top-nav button): take it on this draw.
    if (const auto requested = MenuPages::ConsumeRequest())
        select(*requested);
    if (!modAccess.Enables(page)) select(page);

    MenuPages::MenuVisibility() = { config->MenuShowUnfinished.value_or_default(),
                                    config->MenuShowNonessential.value_or_default() };
    // A hidden diagnostics page changes navigation only, never the selected game route.
    if (!MenuPages::IsVisiblePage(page)) select(Page::Debug);
    // Keep the accepted NEXT navigation implementation as the page owner.
    NextgenUi::RenderHeader(page, modAccess);

    // Clicks use the same page authority as NR cross-links and saved MenuPage names.
    if (const auto requested = MenuPages::ConsumeRequest())
        select(*requested);

    const float footerHeight = mainMenuFooterHeight > 0.0f ? mainMenuFooterHeight :
        2.0f * ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y + 1.0f;
    // Let the page scroll even in a short window; a minimum pane must not push the footer offscreen.
    const float bodyHeight =
        std::max(1.0f, ImGui::GetContentRegionAvail().y - footerHeight - ImGui::GetStyle().ItemSpacing.y - 2.0f);

    // The attached secondary tabs and detail sheet share the NEXT background.
    const ImGuiChildFlags paneFlags = ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding;

    // Page pane, scrolls on its own. Each page owns its child window so its scroll position and measured content size
    // survive tab switches: the first frame of a revisited page lays out with its own scrollbar state instead of the
    // previous page's, and nothing has to be reset (SetScrollY inside the child would only apply a frame late).
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.f);
    char pagePaneId[48];
    std::snprintf(pagePaneId, sizeof(pagePaneId), "page##%s", MenuPages::Name(page));
    if (ImGui::BeginChild(pagePaneId, ImVec2(0.0f, bodyHeight), paneFlags))
    {
        // Each section function is called whole; openFirstHeader makes the header it starts with open by default.
        const auto section = [&](void (*render)(RenderMenuContext&), bool openFirstHeader = false)
        {
            ScopedCollapsingHeader::OpenNextHeader = openFirstHeader;
            render(ctx);
            ScopedCollapsingHeader::OpenNextHeader = false;
        };

        switch (page)
        {
        case Page::Upscaler:
        {
            const auto tr = [](const char* cn, const char* en) { return NextgenUi::English() ? en : cn; };
            const bool hasActiveFeature = ctx.currentFeature != nullptr && ctx.currentFeature->IsInited() && !ctx.currentFeature->IsFrozen();
            if (hasActiveFeature)
            {
                const float ratio = ctx.currentFeature->TargetWidth() > 0
                    ? (100.0f * static_cast<float>(ctx.currentFeature->RenderWidth()) / static_cast<float>(ctx.currentFeature->TargetWidth()))
                    : 100.0f;
                ScopedMonoFont monoFont {};
                ImGui::TextDisabled("%s: %ux%u -> %ux%u (%.0f%%)",
                    tr("当前识别分辨率（跟随游戏设置）", "Detected resolution (from game)"),
                    ctx.currentFeature->RenderWidth(), ctx.currentFeature->RenderHeight(),
                    ctx.currentFeature->TargetWidth(), ctx.currentFeature->TargetHeight(), ratio);
                ImGui::Spacing();
            }
            else
            {
                RenderMainMenuHeaderMessages(ctx);
                ImGui::Spacing();
            }

            const MenuText::ScopedSeparatorOmission heading("超分辨率");
            section(RenderActiveUpscalerSettings, true);
            break;
        }
        case Page::Image:
            section(RenderActiveImageSettings, true);
            section(RenderAnisotropySettings, false);
            break;
        case Page::NrF5Low:
            DlssNr::RenderF5LowInUpscaler(config, true);
            ImGui::Spacing();
            section(RenderTaaSourceSettings, false);
            break;
        case Page::FrameGeneration:
            section(RenderFrameGenerationSelection);
            section(RenderFrameGenerationRuntimeSettings);
            break;
        case Page::FrameGenerationAdvanced:
            section(RenderFramerateSettings);
#ifdef LOW_LATENCY_INPUTS
            section(RenderLowLatencySettings);
#else
            section(RenderFakenvapiSettings);
#endif
            section(RenderFrameGenerationAdvancedSettings);
            section(RenderFsrCommonSettings);
            break;
        case Page::OverlayLook:
            section(RenderFpsOverlaySettings, true);
            section(RenderKeybindSettings, true);
            section(RenderThemeSettings, false);
            section(RenderApiAndTextureSettings, false);
            break;
        case Page::ProGimi:
            section(RenderGimiSettings, true);
            break;
        case Page::ProUidAuthorization:
            RenderMiAuthorization();
            break;
        case Page::NrStatus:
        case Page::NrLook:
        case Page::NrLayer1:
        case Page::NrLayer2:
        case Page::NrLayer3:
        case Page::NrUnsorted:
        case Page::NrReuse:
        case Page::Hdr:
        case Page::ProFilters:
            DlssNr::RenderMenu(ctx.config, ctx.menuResScale, page);
            break;
        case Page::Debug:
        {
            const auto tr = [](const char* cn, const char* en) { return NextgenUi::English() ? en : cn; };
            if (NextgenSection::Header(tr("NR 对比与输入诊断###diag-nr-compare", "NR compare & input preview###diag-nr-compare"),
                                        ImGuiTreeNodeFlags_DefaultOpen))
            {
                if (nrCaptureCountdown.Armed())
                {
                    MenuText::TextWrapped("%s", tr("已预约采样：关闭菜单后开始 3 秒倒计时。",
                                                   "Capture armed: the 3-second countdown starts when the menu closes."));
                    if (ImGui::Button(tr("取消预约采样###nr-capture-cancel", "Cancel scheduled capture###nr-capture-cancel")))
                        nrCaptureCountdown.Cancel();
                }
                else if (ImGui::Button(tr("关闭菜单后，延时约 3 秒采样 4 帧###nr-capture-arm",
                                          "After closing the menu, wait 3 s and sample 4 frames###nr-capture-arm")))
                    nrCaptureCountdown.Arm();
                GuideDiagnosticsMenu::Render(ctx.config);
                DlssNr::RenderMenu(ctx.config, ctx.menuResScale, page);
            }
            if (NextgenSection::Header(tr("NR 运行状态与 GPU 计时###diag-nr-status", "NR runtime status & GPU timing###diag-nr-status")))
            {
                NextgenF5Panels::RenderDiagnostics(ctx.config);
            }
            section(RenderMagnifierSettings, false);
            section(RenderLoggingSettings, false);
            section(RenderQuirksSettings, false);
            section(RenderAdvancedSettings, false);
            section(RenderDeveloperSettings, false);
            break;
        }
        default:
            IM_ASSERT(false && "page without a case in RenderMainMenuPages");
            break;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void MenuCommon::RenderDeveloperSettings(RenderMenuContext& ctx)
{
    auto config = ctx.config;

    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("开发者与页面可见性###dev-visibility"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        bool showUnfinished = config->MenuShowUnfinished.value_or_default();
        if (MenuText::Checkbox("显示未完成项目", &showUnfinished))
            config->MenuShowUnfinished = showUnfinished;
        ShowHelpMarker("未完成：原神 BeforeSR / Auto-afterSR 选项、逐层尚未实现项。显示不会开放资源门禁。");

        bool showNonessential = config->MenuShowNonessential.value_or_default();
        if (MenuText::Checkbox("显示非必要项目", &showNonessential))
            config->MenuShowNonessential = showNonessential;
        ShowHelpMarker("非必要：诊断与性能页、NR 内核计时与亮度统计、复用调试调参。核心 NR、对比及输入预览保留。");
    }
}

void MenuCommon::RenderMainMenuGraphs(RenderMenuContext& ctx)
{
    auto config = ctx.config;
    auto& menuResScale = ctx.menuResScale;
    auto& currentFeature = ctx.currentFeature;
    auto& frameTime = ctx.frameTime;
    auto& frameRate = ctx.frameRate;

    // First footer row: live readings and scale; the second row owns language and actions.
    ImGui::Separator();
    const auto ft = ctx.usesSourceStatistics ? ctx.frameStatistics :
        (std::isfinite(frameRate) && frameRate > 0.0 ? StrFmt("%4.0f FPS", frameRate) : std::string("-- FPS"));
    const auto resolution = currentFeature != nullptr && !currentFeature->IsFrozen()
        ? StrFmt("%dx%d -> %dx%d", currentFeature->RenderWidth(), currentFeature->RenderHeight(),
                 currentFeature->TargetWidth(), currentFeature->TargetHeight()) : std::string();
    auto autoText = config->MenuScale.has_value() ? "自动" : StrFmt("自动（%3.1f）", menuResScale);
    // clang-format off
    const char* uiScales[] = { autoText.c_str(), "0.5", "0.6", "0.7", "0.8", "0.9", "1.0", "1.1",
                               "1.2", "1.3", "1.4", "1.5", "1.6", "1.7", "1.8", "1.9", "2.0" };
    // clang-format on

    const char* selectedScaleName = uiScales[_selectedScale];

    const auto scalePreview = MenuText::Translate(selectedScaleName);
    const auto autoPreview = MenuText::Translate(uiScales[0]);
    const float scaleWidth = std::max(ImGui::CalcTextSize(scalePreview.c_str()).x,
                                      ImGui::CalcTextSize(autoPreview.c_str()).x) +
                             ImGui::GetFrameHeight() + 2.0f * ImGui::GetStyle().FramePadding.x;

    const float available = ImGui::GetContentRegionAvail().x;
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float labelWidth = MenuText::CalcTextSize("菜单缩放").x;
    float valueWidth, resolutionWidth;
    {
        ScopedMonoFont monoFont {};
        valueWidth = ImGui::CalcTextSize(ft.c_str()).x;
        resolutionWidth = ImGui::CalcTextSize(resolution.c_str()).x;
    }
    const bool scaleInline = available >= valueWidth + scaleWidth + gap * 2.f + ImGui::GetFontSize() * 2.f;
    const bool showLabel = available >= valueWidth + scaleWidth + labelWidth + gap * 3.f + ImGui::GetFontSize() * 4.f;
    const float scaleGroupWidth = scaleInline ? scaleWidth + (showLabel ? labelWidth + gap : 0.f) : 0.f;
    const bool showResolution = !resolution.empty() && available >= valueWidth + resolutionWidth + scaleGroupWidth +
        gap * 3.f + ImGui::GetFontSize() * 8.f;
    const float graphWidth = std::max(1.f, available - valueWidth - scaleGroupWidth - gap * 2.f -
        (showResolution ? resolutionWidth + gap : 0.f));
    {
        ScopedMonoFont monoFont {};
        ImGui::PlotLines(
            "##main-menu-frame-times", [](void* rb, int idx) -> float
            { return static_cast<RingBuffer<float, plotWidth>*>(rb)->At(idx); }, &gFrameTimes, plotWidth,
            0, nullptr, FLT_MAX, FLT_MAX, ImVec2(graphWidth, ImGui::GetFrameHeight()));
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(ft.c_str());
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            if (ctx.usesSourceStatistics)
                MenuText::Text("源：超分调用频率。FG 后：SDK 报告的总输出帧率。");
            if (frameTime > 0.0)
                ImGui::Text("%.2f ms", frameTime);
            if (!showResolution && !resolution.empty())
                ImGui::TextUnformatted(resolution.c_str());
            ImGui::EndTooltip();
        }
        if (showResolution)
        {
            ImGui::SameLine();
            ImGui::TextUnformatted(resolution.c_str());
        }
    }
    if (scaleInline) NextgenUi::FooterSameLineIfFits(scaleGroupWidth);
    bool scaleLabelHovered = false;
    if (showLabel)
    {
        ImGui::AlignTextToFramePadding();
        MenuText::Text("菜单缩放");
        scaleLabelHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(std::min(scaleWidth, std::max(1.f, ImGui::GetContentRegionAvail().x)));
    // Keep the original setting ID while placing its label before the compact combo.
    const bool scaleOpen = ImGui::BeginCombo("###菜单缩放", scalePreview.c_str());
    if (scaleOpen)
    {
        for (int n = 0; n < std::size(uiScales); n++)
        {
            if (MenuText::Selectable(uiScales[n], (_selectedScale == n)))
            {
                _selectedScale = n;

                if (n == 0)
                    config->MenuScale.reset();
                else
                    config->MenuScale = 0.4f + (float) n / 10.0f;
            }
        }

        ImGui::EndCombo();
    }

    if (!scaleOpen && (scaleLabelHovered || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)))
        MenuText::SetTooltip("菜单缩放");
}

void MenuCommon::RenderMainMenuBottomBar(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& io = ctx.io;

    if (NextgenUi::RenderFooterLanguage())
        nextgenThemePending = true; // Apply on the next frame, outside the live style stack.
    const bool unsaved = config->HasUnsavedSettings(GetTickCount64());
    const auto saveLabel = MenuText::StableLabel("保存设置");
    const auto closeLabel = MenuText::StableLabel("关闭");
    const auto& style = ImGui::GetStyle();
    const float padding = 2.0f * style.FramePadding.x;
    const float saveWidth = std::ceil(ImGui::CalcTextSize(saveLabel.c_str(), nullptr, true).x + padding);
    const float closeWidth = std::ceil(ImGui::CalcTextSize(closeLabel.c_str(), nullptr, true).x + padding);
    const float rowWidth = ImGui::GetContentRegionAvail().x;
    const float actionGap = std::min(style.ItemSpacing.x, std::max(0.0f, rowWidth - 2.0f));
    const float scale = std::clamp((rowWidth - actionGap) / (saveWidth + closeWidth), 0.0f, 1.0f);
    const ImVec2 saveSize(std::max(1.0f, std::floor(saveWidth * scale)), ImGui::GetFrameHeight());
    const ImVec2 closeSize(std::max(1.0f, std::floor(closeWidth * scale)), saveSize.y);
    const float actionsWidth = saveSize.x + actionGap + closeSize.x;
    const auto rowStart = ImGui::GetCursorScreenPos();
    const float rightAlignedX = rowStart.x + rowWidth - actionsWidth;
    const float gapAfterOptions = rightAlignedX - ImGui::GetItemRectMax().x;
    if (gapAfterOptions >= style.ItemSpacing.x)
        ImGui::SameLine(0.0f, gapAfterOptions);
    else if (rightAlignedX > rowStart.x)
        ImGui::SetCursorScreenPos(ImVec2(rightAlignedX, rowStart.y));
    const bool saveShortcut = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                              ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteGlobal);
    if (unsaved)
    {
        // Unsaved edits promote Save to the filled accent call-to-action.
        NextgenUi::PushPrimaryButton();
    }
    const bool savePressed = ImGui::Button(saveLabel.c_str(), saveSize);
    if (unsaved)
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        const float r = ImGui::GetFontSize() * .16f;
        ImVec4 dotCol = NextgenUi::OnAccentText();
        dotCol.w = 0.85f;
        ImGui::GetWindowDrawList()->AddCircleFilled(
            ImVec2(bMax.x - r * 2.2f, bMin.y + r * 2.2f), r, ImGui::GetColorU32(dotCol), 12);
        NextgenUi::PopPrimaryButton();
    }
    if (savePressed || saveShortcut)
    {
        DlssNr::CommitPendingMenuEdits();
        config->SaveIni(); // Only Config's successful persistence advances the saved snapshot.
        HoYoShade::Editor::SavePreset();
    }
    if (ImGui::IsItemHovered())
    {
        if (config->LastSaveFailed()) MenuText::SetTooltip("保存失败；未保存的更改仍保留，请检查文件路径及写入权限。");
        else if (const char* text = HoYoShade::Localization::PresetSaveMessage(HoYoShade::Editor::ReadPresetSave(), NextgenUi::English()))
            ImGui::SetTooltip("%s", text);
        else
            ImGui::SetTooltip("%s", NextgenUi::English() ? "Save settings (Ctrl+S)" : "保存设置（Ctrl+S）");
    }

    ImGui::SameLine(0.0f, actionGap);

    if (ImGui::Button(closeLabel.c_str(), closeSize))
    {
        DlssNr::CommitPendingMenuEdits();
        _isVisible = false;
        menuOpenRequested = false;
        menuIntentEligibleForRebuild = false;
        MenuInputPolicy::SetVisible(io, false);

        _showHudlessWindow = false;
        io.MouseDrawCursor = false;
        io.WantCaptureKeyboard = false;
        io.WantCaptureMouse = false;
    }

    auto winSize = ImGui::GetWindowSize();
    auto winPos = ImGui::GetWindowPos();

    if (state.nvngxIniDetected)
    {
        ImGui::Spacing();
        MenuText::TextColored(toneMapColor(ImVec4(1.f, 0.f, 0.f, 1.f)),
                           "检测到 nvngx.ini，请迁移到 OptiScaler.ini 后删除旧配置。");
        ImGui::Spacing();
    }

    if (lastPosition.x < -900.0f || (lastPosition.x >= winPos.x - 1.0f && lastPosition.y >= winPos.y - 1.0f &&
                                     lastPosition.x <= winPos.x + 1.0f && lastPosition.y <= winPos.y + 1.0f))
    {
        float posX;
        float posY;

        posX = ((float) io.DisplaySize.x - winSize.x) / 2.0f;
        posY = ((float) io.DisplaySize.y - winSize.y) / 2.0f;

        // don't position menu outside of screen
        if (posX < 0.0 || posY < 0.0)
        {
            posX = 50;
            posY = 50;
        }

        ImGui::SetWindowPos(ImVec2 { posX, posY });
        lastPosition.x = posX;
        lastPosition.y = posY;
    }
}

void MenuCommon::RenderHudlessResourcesWindow(RenderMenuContext& ctx, ImGuiWindowFlags flags)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& io = ctx.io;

    auto fg = state.currentFG;
    if (_showHudlessWindow && config->FGHUDFix.value_or_default() && fg != nullptr && fg->IsActive())
    {
        auto posX = (io.DisplaySize.x - 400.0f) / 2.0f;
        auto posY = (io.DisplaySize.y - 300.0f) / 2.0f;

        ImGui::SetNextWindowPos(ImVec2 { posX, posY }, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2 { 400.0f, 300.0f });

        if (MenuText::Begin("去 HUD 资源", nullptr, flags))
        {
            NextgenUi::DrawWindowShadow();
            if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow))
                ImGui::SetWindowFocus();

            int btnCount = 100;

            if (MenuText::BeginTable("HUDlessTable", 2, ImGuiTableFlags_SizingFixedFit))
            {
                MenuText::TableSetupColumn("##1", ImGuiTableColumnFlags_WidthStretch);
                MenuText::TableSetupColumn("##2", ImGuiTableColumnFlags_WidthFixed);

                ankerl::unordered_dense::map<void*, CapturedHudlessInfo>::iterator it;

                for (it = state.capturedHudlesses.begin(); it != state.capturedHudlesses.end(); it++)
                {
                    ImGui::TableNextRow();

                    ImGui::TableSetColumnIndex(0);

                    MenuText::Text("%08x，%s->%s，次数：%llu，%s", (size_t) it->first,
                                GetSourceString(it->second.captureInfo & 0xFF).c_str(),
                                GetDispatchString(it->second.captureInfo & 0xFF00).c_str(), it->second.usageCount,
                                it->second.enabled ? "活跃" : "不活跃");

                    ImGui::TableSetColumnIndex(1);

                    btnCount++;
                    std::string text;

                    if (it->second.enabled)
                        text = StrFmt("禁用##%d", btnCount);
                    else
                        text = StrFmt("启用##%d", btnCount);

                    if (MenuText::Button(text.c_str()))
                    {
                        LOG_DEBUG("HUDless {:X}: {}", (size_t) it->first,
                                  it->second.enabled ? "正在禁用" : "正在启用");
                        it->second.enabled = !it->second.enabled;
                    }
                }

                ImGui::EndTable();
            }

            if (MenuText::Button("清空##4"))
            {
                LOG_DEBUG("Clearing captured HUDless resources");
                state.clearCapturedHudlesses = true;
            }

            ImGui::SameLine(0.0f, 8.0f);

            if (MenuText::Button("关闭##4"))
                _showHudlessWindow = false;

            ImGui::End();
        }
    }
}

void MenuCommon::RenderMainMenuWindow(RenderMenuContext& ctx)
{
    auto& state = ctx.state;
    auto config = ctx.config;
    auto& frameTime = ctx.frameTime;
    auto& frameRate = ctx.frameRate;
    auto& frameTimesCalculated = ctx.frameTimesCalculated;
    auto& menuResScale = ctx.menuResScale;

    if (!_isVisible)
        return;

    // Apply the persisted theme before NEXT pushes its temporary style overrides.
    if (nextgenRebuildPending)
    {
        nextgenRebuildPending = false;
        nextgenThemePending = false;
        RebuildStyle(nextgenPendingScale);
    }
    else if (nextgenThemePending)
    {
        nextgenThemePending = false;
        RebuildStyle(menuResScale);
    }

    // Overlay font
    if (config->UseHQFont.value_or_default())
        ImGui::PushFontSize(std::round(menuResScale * fontSize));

    // If overlay is not visible frame needs to be inited
    if (!frameTimesCalculated)
    {
        float frameCnt = 0;
        frameTime = 0;
        std::lock_guard timingLock(state.frameTimeMutex);
        for (size_t i = 299; i > 199; i--)
        {
            if (state.frameTimes[i] > 0.0)
            {
                frameTime += state.frameTimes[i];
                frameCnt++;
            }
        }

        frameTime /= frameCnt;
        frameRate = 1000.0 / frameTime;
    }

    // The detached windows below keep auto-resizing; the main window is resizable and scrolls inside its page pane.
    ImGuiWindowFlags flags = 0;
    flags |= ImGuiWindowFlags_NoSavedSettings;
    flags |= ImGuiWindowFlags_NoCollapse;
    flags |= ImGuiWindowFlags_AlwaysAutoResize;

    ImGuiWindowFlags mainFlags = (flags & ~ImGuiWindowFlags_AlwaysAutoResize) | ImGuiWindowFlags_NoScrollbar |
                                 ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoTitleBar;

    // Last size of the main window in pixels; zero until it has been drawn once.
    static ImVec2 lastWindowSize {};

    ImVec2 wantedSize { config->MenuWidth.value_or(1080.0f) * menuResScale,
                        config->MenuHeight.value_or(840.0f) * menuResScale };
    // The window can't scroll, so every size it takes (first use, rescale, drag, minimum) stays on screen.
    const ImVec2 maxSize { ctx.io.DisplaySize.x > 0.0f ? ctx.io.DisplaySize.x * 0.95f : FLT_MAX,
                           ctx.io.DisplaySize.y > 0.0f ? ctx.io.DisplaySize.y * 0.95f : FLT_MAX };
    const ImVec2 minSize { std::min(640.0f * menuResScale, maxSize.x), std::min(440.0f * menuResScale, maxSize.y) };
    wantedSize.x = std::clamp(wantedSize.x, minSize.x, maxSize.x);
    wantedSize.y = std::clamp(wantedSize.y, minSize.y, maxSize.y);
    ImGui::SetNextWindowSizeConstraints(minSize, maxSize);
    ImGui::SetNextWindowSize(wantedSize, ImGuiCond_FirstUseEver);

    if (lastWindowSize.x <= 0.0f)
        lastWindowSize = wantedSize;

    if (lastMenuScale != menuResScale)
    {
        const float oldMenuScale = lastMenuScale;
        lastMenuScale = menuResScale;

        // if UI scale is changed rescale the style
        RebuildStyle(menuResScale);

        // Keep the window the same size relative to the text.
        if (oldMenuScale > 0.0f)
        {
            lastWindowSize = { std::clamp(lastWindowSize.x * menuResScale / oldMenuScale, minSize.x, maxSize.x),
                               std::clamp(lastWindowSize.y * menuResScale / oldMenuScale, minSize.y, maxSize.y) };
            ImGui::SetNextWindowSize(lastWindowSize, ImGuiCond_Always);
        }
    }

    // NEXT presentation is a scope around the original F5 pages; feature code remains untouched.
    struct NextgenStyleActivity
    {
        NextgenStyleActivity() { nextgenStyleActive = true; }
        ~NextgenStyleActivity() { nextgenStyleActive = false; }
    } nextgenStyleActivity;
    NextgenUi::StyleScope nextgenStyle(config->LightTheme.value_or_default());

    // Main menu window (NoTitleBar): keep the original name and control ID seed.
    if (windowTitle.empty())
    {
        windowTitle = StrFmt("%s - %s %s %s %s", VER_PRODUCT_NAME, state.gameExe.c_str(),
                             state.gameName.empty() ? "" : StrFmt("- %s", state.gameName.c_str()).c_str(),
                             (state.detectedQuirks.size() > 0) ? "(Q)" : "", state.isOptiPatcherSucceed ? "(OP)" : "");
    }

    if (MenuText::Begin(windowTitle.c_str(), NULL, mainFlags))
    {
        if (!_showHudlessWindow && !ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow))
            ImGui::SetWindowFocus();
        NextgenUi::DrawWindowShadow();

        _selectedScale = config->MenuScale.has_value() ? ((int) (menuResScale * 10.0f)) - 4 : 0;

        // Remember the size (relative to Menu Scale) for Save Settings.
        const ImVec2 windowSize = ImGui::GetWindowSize();
        if (std::fabs(windowSize.x - lastWindowSize.x) > 0.5f || std::fabs(windowSize.y - lastWindowSize.y) > 0.5f)
        {
            lastWindowSize = windowSize;
            config->MenuWidth = windowSize.x / menuResScale;
            config->MenuHeight = windowSize.y / menuResScale;
        }

        // Primary 6-tab navigation sits directly at the top of the window.
        RenderMainMenuPages(ctx);

        // Live FPS bar and footer actions below the page, full width.
        const float footerTop = ImGui::GetCursorPosY();
        ImGui::Separator();
        RenderMainMenuGraphs(ctx);
        RenderMainMenuBottomBar(ctx);
        mainMenuFooterHeight = ImGui::GetCursorPosY() - footerTop;

        ImGui::End();
    }

    // Detached utility windows owned by the main menu.
    RenderHudlessResourcesWindow(ctx, flags);

    if (config->UseHQFont.value_or_default())
        ImGui::PopFontSize();
}

void KeyUp(UINT vKey)
{
    inputMenu = vKey == Config::Instance()->ShortcutKey.value_or_default();
    inputFps = vKey == Config::Instance()->FpsShortcutKey.value_or_default();
    // A release-only callback cannot establish a fresh press. FG is produced solely by
    // UpdateManualInput's opted-in press/release path, including on UWP.
    // Leave FG state to the sampling/consumer path; this callback may run off the menu thread.
    inputFpsCycle = vKey == Config::Instance()->FpsCycleShortcutKey.value_or_default();
}

// The lamp, and only the lamp.
//
// Red for dark, green for full light, with its reading beside it. No status sentence: the whole
// point of a light meter is that it is read at a glance while playing, and a paragraph in the corner
// of somebody's game is not that. Everything wordy lives in the menu, which is where someone has
// already decided to stop and read.
//
// Drawn only when its own setting is on. An overlay that appears because a scan happens to be
// running is an overlay nobody asked for.
void RenderExposureScanIndicator(float alpha)
{
    using DlssNr::ExposureScan::Verdict;

    if (!Config::Instance()->DlssNrScanMeter.value_or_default())
        return;

    if (DlssNr::ExposureScan::Where() == Verdict::Off)
        return;

    int which = 0;
    float low = 0.0f, high = 0.0f;
    const float now = DlssNr::ExposureScan::BestValue(&which, &low, &high);

    // Nothing found yet, or no range to place it in: a dim lamp, which says "watching, no reading"
    // without saying it in words.
    const bool reading = now > 0.0f && high > low;

    float lit = 0.0f;

    if (reading)
    {
        // An exposure falls as the scene brightens, so the value reads backwards unless the buffer
        // holds the reciprocal -- the same question the anchor asks, answered from the same setting,
        // because a lamp contradicting the picture would be worse than no lamp.
        lit = (high - now) / (high - low);

        if (Config::Instance()->DlssNrScanInverted.value_or_default())
            lit = 1.0f - lit;

        lit = lit < 0.0f ? 0.0f : (lit > 1.0f ? 1.0f : lit);
    }

    // Red to amber to green. A straight red-to-green fade passes through a muddy brown at the
    // midpoint, and the midpoint is where most of a session is spent.
    const ImVec4 dark(0.90f, 0.22f, 0.20f, 1.0f);
    const ImVec4 mid(0.95f, 0.75f, 0.20f, 1.0f);
    const ImVec4 bright(0.35f, 0.88f, 0.38f, 1.0f);
    const ImVec4 idle(0.45f, 0.45f, 0.45f, 1.0f);

    ImVec4 lamp = idle;

    if (reading)
    {
        const float t = lit < 0.5f ? lit * 2.0f : (lit - 0.5f) * 2.0f;
        const ImVec4& a = lit < 0.5f ? dark : mid;
        const ImVec4& b = lit < 0.5f ? mid : bright;
        lamp = ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1.0f);
    }

    NextgenUi::OverlayStyleScope overlayStyle;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 12.0f, vp->WorkPos.y + 12.0f),
                            ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(alpha);

    if (MenuText::Begin("DlssNrExposureScan", nullptr,
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove))
    {
        const float r = ImGui::GetFontSize() * 0.38f;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const ImVec2 centre(at.x + r, at.y + ImGui::GetTextLineHeight() * 0.5f);

        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddCircleFilled(centre, r, ImGui::GetColorU32(lamp), 20);
        draw->AddCircle(centre, r, ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.6f)), 20, 1.5f);

        ImGui::Dummy(ImVec2(r * 2.0f + 6.0f, ImGui::GetTextLineHeight()));
        ImGui::SameLine();

        ScopedMonoFont monoFont {};

        if (reading)
            MenuText::TextColored(lamp, "%3.0f%%  %.5f", lit * 100.0f, now);
        else
            MenuText::TextColored(idle, "--");
    }

    ImGui::End();
}

void MenuCommon::RecordPhysicalFrameTiming()
{
    if (!_isInited)
        return;

    auto& state = State::Instance();
    const double now = Util::MillisecondsNow();
    double frameTime = 0.0;
    if (Config::Instance()->OverlayMenu.value_or_default())
    {
        _frameCount++;
        if (lastTime > 0.0)
            frameTime = now - lastTime;
        lastTime = now;
    }
    else
    {
        frameTime = lastFrameTime;
    }

    std::lock_guard timingLock(state.frameTimeMutex);
    if (!state.frameTimes.empty())
        state.frameTimes.pop_front();
    state.frameTimes.push_back(frameTime);
}

bool MenuCommon::RenderMenu(bool inputSampled)
{
    if (!_isInited)
        return false;

    RenderMenuContext ctx { State::Instance(), Config::Instance(), ImGui::GetIO() };
    ctx.now = Util::MillisecondsNow();
    ctx.currentFeature = ctx.state.currentFeature;

    // 1) Collect timing and input state before any ImGui drawing.
    UpdateRenderTiming(ctx, inputSampled);
    HandleMenuShortcuts(ctx);
    if (nrCaptureCountdown.Tick(ctx.now, _isVisible || menuOpenRequested))
        DlssNr::RequestCurrentOutputCapture(DlssNr::CurrentCaptureKind::RegionBurst);
    UpdateMenuInputMode(ctx);
    GuideDiagnosticsMenu::Visibility(_isVisible);
    GuideCalibrationRuntime::Tick();

    // 2) Prepare one-shot notifications and start a new ImGui frame only when needed.
    UpdateVersionAndStartupNotifications(ctx);
    // This branch performs no ImGui drawing; a newly queued F5Low toast must demand this frame.
    if (!ctx.config->IsStarRailInputProfile())
        DlssNr::UpdateF5LowHint(ctx.config);
    BeginMenuFrameIfNeeded(ctx);
    OptiInput::EndFrame(_isVisible);

    // Only these windows consume GPU identity; notification-only/no-draw calls
    // do not fetch it. Any due refresh finishes before the frame borrow begins.
    // Nested calls keep their parent borrow; this scope never refreshes it.
    if (_isVisible || ctx.config->ShowFps.value_or_default())
        ctx.primaryGpu = &MenuPrimaryGpu();
    MenuGpuFrameScope gpuFrame(ctx.primaryGpu);

    // 3) Draw lightweight overlay windows first, preserving the original order.
    ctx.menuResScale = MenuResolutionScale(ctx.io);
    RenderSplashWindow(ctx);
    RenderNotifications(ctx);
    if (ctx.newFrame && nrCaptureCountdown.CountingDown())
    {
        NextgenUi::OverlayStyleScope overlayStyle;
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + 16.0f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowBgAlpha(0.85f);
        if (ImGui::Begin("###nr-capture-countdown", nullptr, ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing))
            ImGui::Text(NextgenUi::English() ? "NR capture in %d s (reopen menu to cancel)" :
                        "NR 采样倒计时：%d 秒（打开菜单可取消）", nrCaptureCountdown.SecondsLeft(ctx.now));
        ImGui::End();
    }
    UpdateFrameTimeAverages(ctx);
    RenderPerformanceOverlay(ctx);
    RenderExposureScanIndicator(ctx.config->FpsOverlayAlpha.value_or_default());

    // 4) Draw the full settings menu last so popups and child windows keep their existing behavior.
    grantInput.presented = false;
    RenderMainMenuWindow(ctx);
    if (!grantInput.presented) grantInput.Clear();
    if (_isVisible)
    {
        struct NextgenStyleActivity
        {
            NextgenStyleActivity() { nextgenStyleActive = true; }
            ~NextgenStyleActivity() { nextgenStyleActive = false; }
        } nextgenStyleActivity;
        NextgenUi::StyleScope nextgenStyle(ctx.config->LightTheme.value_or_default());
        GuideDiagnosticsMenu::RenderHistoryWindow(ctx.config);
    }

    if (ctx.newFrame)
        ImGui::EndFrame();

    return ctx.newFrame;
}

void MenuCommon::Init(HWND InHwnd, bool isUWP)
{
    ++g_menuGpuLifetime;
    ResetFgShortcut();
    LogFgShortcutPolicy(Config::Instance(), "menu-init");
    // Process shutdown is terminal; rebuilding a menu must not reopen resource admission.

    HWND oldHandle = nullptr;

    if (_handle != nullptr)
    {
        oldHandle = _handle;
        LOG_DEBUG("Old Handle: {:X}, ImGui Handle: {:X}", (size_t) oldHandle,
                  (size_t) ImGui::GetMainViewport()->PlatformHandleRaw);
    }

    _handle = InHwnd;
    const bool authenticatedRebuild = menuIntentEligibleForRebuild;
    _isVisible = authenticatedRebuild && menuOpenRequested;
    menuIntentEligibleForRebuild = authenticatedRebuild;
    _isUWP = isUWP;
    lastPosition = { -1000.0f, -1000.0f };

    LOG_DEBUG("Handle: {0:X}", (size_t) _handle);

    // In case d3d12 wasn't yet used up to this point, try to update GPU info late here
    IdentifyGpu::updateD3d12Capabilities();

    // Setup Dear ImGui context
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();

    ImGuiIO& io = ImGui::GetIO();
    (void) io;

    MenuInputPolicy::SetVisible(io, _isVisible);

    io.MouseDrawCursor = _isVisible;
    io.WantCaptureKeyboard = _isVisible;
    io.WantCaptureMouse = _isVisible;

    io.IniFilename = io.LogFilename = nullptr;

    bool initResult = false;

    if (io.BackendPlatformUserData == nullptr)
    {
        if (!isUWP)
        {
            // The retained FG child is an output surface, not a second input/focus owner.
            initResult = ImGui_ImplWin32_Init(ResolveMenuInputOwner(InHwnd));
            LOG_DEBUG("ImGui_ImplWin32_Init result: {0}", initResult);
        }
        else
        {
            initResult = ImGui_ImplUwp_Init(InHwnd);
            ImGui_BindUwpKeyUp(KeyUp);
            LOG_DEBUG("ImGui_ImplUwp_Init result: {0}", initResult);
        }
    }

    if (io.Fonts->Fonts.empty())
    {
        LOG_INFO("NEXT font init: atlas empty, loading theme fonts");
        gHackFont = gInterFont = gClassicFont = nullptr;

        if (Config::Instance()->UseHQFont.value_or_default())
        {
            ImFontAtlas* atlas = io.Fonts;
            atlas->Clear();

            // This automatically becomes the next default font
            ImFontConfig fontConfig;

            if (Config::Instance()->FontSize.has_value())
                fontSize = Config::Instance()->FontSize.value();

            if (Config::Instance()->TTFFontPath.has_value())
            {
                gClassicFont =
                    atlas->AddFontFromFileTTF(wstring_to_string(Config::Instance()->TTFFontPath.value()).c_str(),
                                              fontSize, &fontConfig, io.Fonts->GetGlyphRangesDefault());
            }
            else
            {
                gHackFont = atlas->AddFontFromMemoryCompressedBase85TTF(hack_compressed_compressed_data_base85,
                                                                        fontSize, &fontConfig);
                gClassicFont = gHackFont;

                // Modern style text; Hack stays loaded for the live numbers.
                gInterFont = atlas->AddFontFromMemoryCompressedBase85TTF(inter_compressed_compressed_data_base85,
                                                                         fontSize, &fontConfig);
            }

            io.FontDefault = gClassicFont;

            // NEXT: merge the CJK glyphs the Chinese UI uses into every theme font.
            // This ImGui has no cross-font fallback (a missing glyph renders as '?'),
            // so a standalone fallback font never gets used; merging is the only route.
            // The codepoints are numbers, not literals: this source must stay ASCII-safe
            // because the execution charset on this machine is GBK.
            if (GetFileAttributesW(L"C:\\Windows\\Fonts\\msyh.ttc") != INVALID_FILE_ATTRIBUTES)
            {
                static const unsigned int kCjkCodepoints[] = {
                    0x00D7, 0x2013, 0x2014, 0x201C, 0x201D, 0x2026, 0x2192, 0x2500, 0x3001, 0x3002, 0x4E00, 0x4E09,
                    0x4E0A, 0x4E0B, 0x4E0D, 0x4E0E, 0x4E13, 0x4E14, 0x4E16, 0x4E22, 0x4E24, 0x4E2A, 0x4E2D, 0x4E3A,
                    0x4E3B, 0x4E45, 0x4E48, 0x4E49, 0x4E4B, 0x4E4E, 0x4E58, 0x4E5F, 0x4E60, 0x4E86, 0x4E8B, 0x4E8C,
                    0x4E8E, 0x4E92, 0x4E94, 0x4E9B, 0x4EA4, 0x4EA7, 0x4EAB, 0x4EAE, 0x4EC0, 0x4EC5, 0x4ECA, 0x4ECD,
                    0x4ECE, 0x4ED6, 0x4EE3, 0x4EE4, 0x4EE5, 0x4EEA, 0x4EEC, 0x4EF6, 0x4EFB, 0x4F11, 0x4F18, 0x4F1A,
                    0x4F20, 0x4F2A, 0x4F30, 0x4F3C, 0x4F3D, 0x4F46, 0x4F4D, 0x4F4E, 0x4F4F, 0x4F53, 0x4F55, 0x4F59,
                    0x4F5C, 0x4F60, 0x4F73, 0x4F7F, 0x4F8B, 0x4F9B, 0x4FA7, 0x4FBF, 0x4FDD, 0x4FE1, 0x4FEE, 0x500D,
                    0x5019, 0x503C, 0x504F, 0x505C, 0x50A8, 0x50CF, 0x5141, 0x5143, 0x5145, 0x5148, 0x5149, 0x514D,
                    0x5165, 0x5168, 0x5171, 0x5173, 0x5176, 0x5177, 0x5178, 0x517C, 0x5185, 0x518D, 0x5199, 0x51B2,
                    0x51B3, 0x51BB, 0x51C6, 0x51CF, 0x51E0, 0x51ED, 0x51FA, 0x51FB, 0x5206, 0x5207, 0x5212, 0x5217,
                    0x5219, 0x521A, 0x521B, 0x521D, 0x5220, 0x5224, 0x5229, 0x522B, 0x5230, 0x5236, 0x5237, 0x524D,
                    0x526A, 0x526F, 0x5272, 0x529B, 0x529F, 0x52A0, 0x52A8, 0x52A9, 0x52BF, 0x52FE, 0x52FF, 0x5305,
                    0x5316, 0x5339, 0x533A, 0x5347, 0x534A, 0x5355, 0x5360, 0x5361, 0x5370, 0x5373, 0x5374, 0x5386,
                    0x538B, 0x539F, 0x53BB, 0x53C2, 0x53C8, 0x53CA, 0x53CC, 0x53CD, 0x53D1, 0x53D6, 0x53D7, 0x53D8,
                    0x53E0, 0x53E3, 0x53E6, 0x53EA, 0x53EF, 0x53F0, 0x53F2, 0x53F3, 0x53F7, 0x5404, 0x5408, 0x540C,
                    0x540D, 0x540E, 0x5411, 0x5417, 0x5426, 0x5427, 0x542B, 0x542F, 0x5438, 0x5448, 0x544A, 0x5468,
                    0x547D, 0x548C, 0x54C1, 0x54CD, 0x5584, 0x5668, 0x566A, 0x56DB, 0x56DE, 0x56E0, 0x56F4, 0x56FA,
                    0x56FE, 0x5706, 0x5728, 0x573A, 0x5747, 0x574F, 0x5757, 0x5766, 0x5782, 0x578B, 0x57DF, 0x57FA,
                    0x5806, 0x586B, 0x5883, 0x5899, 0x589E, 0x58F0, 0x5904, 0x5907, 0x590D, 0x5916, 0x591A, 0x591F,
                    0x5927, 0x5929, 0x592E, 0x5931, 0x5934, 0x5947, 0x597D, 0x5982, 0x5999, 0x59A5, 0x59CB, 0x5B50,
                    0x5B57, 0x5B58, 0x5B66, 0x5B83, 0x5B88, 0x5B89, 0x5B8C, 0x5B98, 0x5B9A, 0x5B9E, 0x5BB6, 0x5BB9,
                    0x5BBD, 0x5BC6, 0x5BDF, 0x5BF8, 0x5BF9, 0x5BFB, 0x5BFC, 0x5C04, 0x5C06, 0x5C0F, 0x5C11, 0x5C1A,
                    0x5C1D, 0x5C31, 0x5C3A, 0x5C3D, 0x5C3E, 0x5C40, 0x5C42, 0x5C4F, 0x5C55, 0x5C5E, 0x5D29, 0x5DE5,
                    0x5DE6, 0x5DE7, 0x5DEE, 0x5DF1, 0x5DF2, 0x5E03, 0x5E26, 0x5E27, 0x5E38, 0x5E45, 0x5E55, 0x5E72,
                    0x5E73, 0x5E74, 0x5E76, 0x5E7B, 0x5E8F, 0x5E93, 0x5E94, 0x5EA6, 0x5ED3, 0x5EF6, 0x5EFA, 0x5F00,
                    0x5F02, 0x5F03, 0x5F0F, 0x5F15, 0x5F20, 0x5F31, 0x5F3A, 0x5F53, 0x5F55, 0x5F62, 0x5F69, 0x5F71,
                    0x5F80, 0x5F84, 0x5F85, 0x5F88, 0x5F97, 0x5FAA, 0x5FAE, 0x5FD7, 0x5FD8, 0x5FD9, 0x5FEB, 0x5FFD,
                    0x6001, 0x6027, 0x603B, 0x6062, 0x606F, 0x60C5, 0x60F3, 0x610F, 0x611F, 0x613F, 0x6162, 0x620F,
                    0x6210, 0x6211, 0x6216, 0x622A, 0x6240, 0x624B, 0x624D, 0x6253, 0x6267, 0x6269, 0x626B, 0x627E,
                    0x627F, 0x628A, 0x6291, 0x6296, 0x6297, 0x62A4, 0x62A5, 0x62D0, 0x62D2, 0x62D3, 0x62D6, 0x62DF,
                    0x62E9, 0x6301, 0x6302, 0x6307, 0x6309, 0x6321, 0x632F, 0x6355, 0x635F, 0x6362, 0x636E, 0x6377,
                    0x6389, 0x6392, 0x63A2, 0x63A5, 0x63A7, 0x63A8, 0x63CF, 0x63D0, 0x63D2, 0x641C, 0x642C, 0x642D,
                    0x6495, 0x64CE, 0x652F, 0x6536, 0x6539, 0x653E, 0x6548, 0x654F, 0x6563, 0x6570, 0x6574, 0x6587,
                    0x6591, 0x65A5, 0x65AD, 0x65B0, 0x65B9, 0x65C1, 0x65CB, 0x65E0, 0x65E5, 0x65E7, 0x65E9, 0x65F6,
                    0x660E, 0x660F, 0x6613, 0x6620, 0x662F, 0x663E, 0x6655, 0x665A, 0x666E, 0x666F, 0x6670, 0x667A,
                    0x6682, 0x6696, 0x6697, 0x66DD, 0x66F2, 0x66F4, 0x66FF, 0x6700, 0x6709, 0x671F, 0x672A, 0x672C,
                    0x673A, 0x6742, 0x6743, 0x6761, 0x6765, 0x677E, 0x6781, 0x6784, 0x679C, 0x67D0, 0x67D3, 0x67D4,
                    0x67E5, 0x6807, 0x6821, 0x6837, 0x6838, 0x6839, 0x683C, 0x6846, 0x6848, 0x6863, 0x6865, 0x68AF,
                    0x68C0, 0x69FD, 0x6A21, 0x6A2A, 0x6A59, 0x6B21, 0x6B27, 0x6B3E, 0x6B62, 0x6B63, 0x6B64, 0x6B65,
                    0x6B7B, 0x6B8B, 0x6BB5, 0x6BCF, 0x6BD4, 0x6BEB, 0x6C34, 0x6C38, 0x6C42, 0x6CA1, 0x6CBF, 0x6CD5,
                    0x6CE2, 0x6CE8, 0x6D01, 0x6D0B, 0x6D3B, 0x6D41, 0x6D45, 0x6D4B, 0x6D4F, 0x6D6E, 0x6D88, 0x6DE1,
                    0x6DF1, 0x6DF7, 0x6DFB, 0x6E05, 0x6E29, 0x6E32, 0x6E38, 0x6E83, 0x6E90, 0x6ED1, 0x6EDE, 0x6EE1,
                    0x6EE4, 0x6F0F, 0x6F14, 0x6FC0, 0x706F, 0x7070, 0x70B9, 0x70C1, 0x70C8, 0x70ED, 0x7115, 0x7136,
                    0x7167, 0x7231, 0x7247, 0x7248, 0x7269, 0x7279, 0x72B6, 0x72EC, 0x7387, 0x73A9, 0x73AF, 0x73B0,
                    0x73BB, 0x7406, 0x7483, 0x74F6, 0x751F, 0x7528, 0x7531, 0x7535, 0x753B, 0x7545, 0x754C, 0x7559,
                    0x7565, 0x767B, 0x767D, 0x767E, 0x7684, 0x76AE, 0x76D6, 0x76EE, 0x76EF, 0x76F4, 0x76F8, 0x7701,
                    0x770B, 0x771F, 0x7720, 0x773C, 0x7740, 0x775B, 0x77E2, 0x77E5, 0x77E9, 0x77ED, 0x7801, 0x7840,
                    0x786C, 0x786E, 0x793A, 0x795E, 0x7981, 0x79CD, 0x79D2, 0x79D8, 0x79EF, 0x79F0, 0x79FB, 0x7A0B,
                    0x7A0D, 0x7A33, 0x7A7A, 0x7A81, 0x7A97, 0x7ACB, 0x7AEF, 0x7B11, 0x7B26, 0x7B2C, 0x7B49, 0x7B7E,
                    0x7B80, 0x7B97, 0x7C7B, 0x7C89, 0x7C92, 0x7C97, 0x7CBE, 0x7CCA, 0x7CFB, 0x7D20, 0x7D22, 0x7D2B,
                    0x7D2F, 0x7E41, 0x7EA2, 0x7EA6, 0x7EA7, 0x7EAF, 0x7EB3, 0x7EB8, 0x7EB9, 0x7EBF, 0x7EC4, 0x7EC6,
                    0x7EC8, 0x7ECF, 0x7ED1, 0x7ED3, 0x7ED8, 0x7ED9, 0x7EDC, 0x7EDD, 0x7EDF, 0x7EE7, 0x7EEA, 0x7EED,
                    0x7EFF, 0x7F13, 0x7F16, 0x7F18, 0x7F29, 0x7F3A, 0x7F51, 0x7F69, 0x7F6E, 0x7FFB, 0x8003, 0x8005,
                    0x800C, 0x8017, 0x80A4, 0x80C0, 0x80C6, 0x80CC, 0x80FD, 0x81A8, 0x81EA, 0x81F3, 0x81F4, 0x8272,
                    0x8282, 0x82B1, 0x82E5, 0x8303, 0x8350, 0x83B7, 0x83DC, 0x843D, 0x84DD, 0x853D, 0x85CF, 0x865A,
                    0x884C, 0x8861, 0x8865, 0x8868, 0x8870, 0x88AB, 0x88C1, 0x88C2, 0x88C5, 0x892A, 0x8981, 0x8986,
                    0x89C1, 0x89C2, 0x89C4, 0x89C6, 0x89C8, 0x89C9, 0x89D2, 0x89E3, 0x89E6, 0x8B66, 0x8BA1, 0x8BA4,
                    0x8BA9, 0x8BAE, 0x8BB0, 0x8BB8, 0x8BBE, 0x8BC1, 0x8BC4, 0x8BC6, 0x8BCA, 0x8BD1, 0x8BD5, 0x8BDD,
                    0x8BE5, 0x8BE6, 0x8BEF, 0x8BF4, 0x8BF7, 0x8BFB, 0x8C01, 0x8C03, 0x8C22, 0x8D1F, 0x8D25, 0x8D28,
                    0x8D39, 0x8D44, 0x8D77, 0x8D85, 0x8D8A, 0x8DB3, 0x8DC3, 0x8DDF, 0x8DE8, 0x8DEF, 0x8DF3, 0x8E2A,
                    0x8EAB, 0x8F6C, 0x8F6E, 0x8F6F, 0x8F7B, 0x8F7D, 0x8F83, 0x8F85, 0x8F91, 0x8F93, 0x8FA8, 0x8FB9,
                    0x8FC1, 0x8FC7, 0x8FD0, 0x8FD1, 0x8FD4, 0x8FD8, 0x8FD9, 0x8FDB, 0x8FDC, 0x8FDE, 0x8FDF, 0x8FF0,
                    0x8FFD, 0x9000, 0x9001, 0x9002, 0x9006, 0x9009, 0x900F, 0x9010, 0x901A, 0x901F, 0x9020, 0x903B,
                    0x9053, 0x906E, 0x907F, 0x90A3, 0x90BB, 0x90E8, 0x90FD, 0x914D, 0x91C7, 0x91CA, 0x91CC, 0x91CD,
                    0x91CE, 0x91CF, 0x9488, 0x94A9, 0x94C3, 0x94FE, 0x9500, 0x9501, 0x9510, 0x9519, 0x951A, 0x952E,
                    0x952F, 0x955C, 0x957F, 0x95E8, 0x95EA, 0x95ED, 0x95EE, 0x95F4, 0x9608, 0x961F, 0x9632, 0x9634,
                    0x9636, 0x9644, 0x9645, 0x964D, 0x9650, 0x9664, 0x9669, 0x968F, 0x9690, 0x9694, 0x969C, 0x96C6,
                    0x96F6, 0x9700, 0x9752, 0x9759, 0x975E, 0x9760, 0x9762, 0x9875, 0x9879, 0x987A, 0x987B, 0x987F,
                    0x9884, 0x9886, 0x9888, 0x9891, 0x9897, 0x9898, 0x989C, 0x989D, 0x98CE, 0x9971, 0x9988, 0x9996,
                    0x9A6C, 0x9A71, 0x9A8C, 0x9AA4, 0x9AD8, 0x9B54, 0x9EC4, 0x9ED1, 0x9ED8, 0x9F7F, 0xFF01, 0xFF08,
                    0xFF09, 0xFF0B, 0xFF0C, 0xFF0F, 0xFF1A, 0xFF1B, 0xFF1D, 0xFF1F,
                    0,
                };
                std::string cjkText;
                for (const unsigned int* cp = kCjkCodepoints; *cp != 0; ++cp)
                {
                    const unsigned int c = *cp;
                    if (c < 0x80)
                        cjkText += static_cast<char>(c);
                    else if (c < 0x800)
                    {
                        cjkText += static_cast<char>(0xC0 | (c >> 6));
                        cjkText += static_cast<char>(0x80 | (c & 0x3F));
                    }
                    else
                    {
                        cjkText += static_cast<char>(0xE0 | (c >> 12));
                        cjkText += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
                        cjkText += static_cast<char>(0x80 | (c & 0x3F));
                    }
                }

                ImFontGlyphRangesBuilder cjkBuilder;
                cjkBuilder.AddText(cjkText.c_str());
                HoYoShade::Localization::ForEachChineseText([&](const char* text) { cjkBuilder.AddText(text); });
                // ImGui retains GlyphRanges by pointer; keep immutable storage alive across
                // delayed atlas builds, renderer setup, and context recreation.
                static const ImVector<ImWchar> cjkRanges = [&cjkBuilder]()
                {
                    ImVector<ImWchar> ranges;
                    cjkBuilder.BuildRanges(&ranges);
                    return ranges;
                }();

                // Same pattern as the nextgen production host: MergeMode plus an explicit
                // DstFont. Without DstFont this ImGui merges into Fonts.back() regardless.
                ImFont* cjkTargets[] = { gClassicFont, gHackFont, gInterFont };
                int cjkMerged = 0;
                for (size_t ti = 0; ti < IM_ARRAYSIZE(cjkTargets); ++ti)
                {
                    ImFont* target = cjkTargets[ti];
                    if (target == nullptr)
                        continue;
                    bool duplicate = false;
                    for (size_t tk = 0; tk < ti; ++tk)
                        duplicate |= cjkTargets[tk] == target;
                    if (duplicate)
                        continue;

                    for (const wchar_t* cjkFile : { L"msyh.ttc", L"simhei.ttf", L"simsun.ttc", L"deng.ttf" })
                    {
                        std::wstring cjkPath = std::wstring(L"C:\\Windows\\Fonts\\") + cjkFile;
                        if (GetFileAttributesW(cjkPath.c_str()) == INVALID_FILE_ATTRIBUTES)
                            continue;

                        ImFontConfig cjkFontConfig {};
                        cjkFontConfig.MergeMode = true;
                        cjkFontConfig.DstFont = target;
                        if (io.Fonts->AddFontFromFileTTF(std::string(cjkPath.begin(), cjkPath.end()).c_str(),
                                                         fontSize, &cjkFontConfig, cjkRanges.Data) != nullptr)
                        {
                            LOG_INFO("NEXT CJK font merged into theme font {}", (void*) target);
                            cjkMerged++;
                            break;
                        }
                    }
                }
                LOG_INFO("NEXT CJK merge done: {} theme font(s)", cjkMerged);
            }
        }
    }
    else
    {
        LOG_INFO("NEXT font init skipped: atlas already holds {} font(s)", io.Fonts->Fonts.Size);
    }

    if (!Config::Instance()->OverlayMenu.value_or_default())
    {
        _hdrTonemapApplied = false;
    }

    DWORD hwndPid = 0;
    DWORD hwndTid = GetWindowThreadProcessId(_handle, &hwndPid);

    LOG_DEBUG("HWND: {:X}, IsWindow: {}, HWND PID: {}, Current PID: {}, HWND TID: {}, Current TID: {}",
              (ULONG64) _handle, IsWindow(_handle), hwndPid, GetCurrentProcessId(), hwndTid, GetCurrentThreadId());

    OptiInput::Initialize(ResolveMenuInputOwner(_handle), isUWP);

    RebuildStyle();
    ApplyThemeFont();
    _isInited = true;
}



void MenuCommon::Shutdown()
{
    nrCaptureCountdown.Cancel();
    grantInput.Clear();
    ResetFgShortcut();
    if (!MenuCommon::_isInited)
    {
        if (State::Instance().isShuttingDown)
        {
            menuOpenRequested = false;
            menuIntentEligibleForRebuild = false;
        }
        return;
    }

    // if (_oWndProc != nullptr)
    //{
    //     auto handle = (HWND) ImGui::GetMainViewport()->PlatformHandleRaw;
    //     SetLastError(0);
    //     auto restoreResult = SetWindowLongPtr(handle, GWLP_WNDPROC, (LONG_PTR) _oWndProc);
    //     auto error = GetLastError();

    //    if (restoreResult == 0 && error != 0)
    //    {
    //        LOG_ERROR("Failed to restore old WndProc. Error: {:X}", error);
    //    }

    //    _oWndProc = nullptr;
    //}

    if (!_isUWP)
        ImGui_ImplWin32_Shutdown();
    else
        ImGui_ImplUwp_Shutdown();

    ImGui::DestroyContext();
    MiPreviewCache::detail::Instance().ContextDestroyed();

    _handle = nullptr;
    _isInited = false;
    if (State::Instance().isShuttingDown)
    {
        menuOpenRequested = false;
        menuIntentEligibleForRebuild = false;
    }
    _isVisible = false;
}

void MenuCommon::HideMenu()
{
    DlssNr::CommitPendingMenuEdits();
    ResetFgShortcut();
    const bool revokeRequest = State::Instance().isShuttingDown || _handle == nullptr || !IsWindow(_handle);
    if (!_isVisible)
    {
        if (revokeRequest)
            menuOpenRequested = false;
        return;
    }

    _isVisible = false;

    // Keep a recoverable request during backend/window churn, but never carry it
    // across final teardown or an invalid native owner.
    if (revokeRequest)
        menuOpenRequested = false;

    ImGuiIO& io = ImGui::GetIO();
    (void) io;

    _showHudlessWindow = false;

    io.MouseDrawCursor = _isVisible;
    io.WantCaptureKeyboard = _isVisible;
    io.WantCaptureMouse = _isVisible;
}
