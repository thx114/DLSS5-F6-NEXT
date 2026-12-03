#include "pch.h"
#include <menu/GuideDiagnosticsMenu.h>
#include <menu/NativeFilePicker.h>
#include <menu/NrPresentFb16StatusText.h>
#include <mods/MiWorkLane.h>
#include <dlssnr/ModelScalarPolicy.h>
#include <dlssnr/NrRejectionTuning.h>
#include <menu/PendingFloatEdits.h>

#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif
#include "DlssNrFeature_Vk.h"

#include "DlssNr.h"
#include "DlssNr_ExposureScan.h"
#include "DlssNrNative.h"
#include "NrNvfp4.h"
#include "NrFp8Dx12.h"


#include <Config.h>
#include <upscalers/GameRoutePolicy.h>
#include <State.h>
#include <Util.h>
#include <runtime/GameIdentity.h>
#include <menu/menu_common.h>
#include <menu/NextgenSection.h>
#include <menu/NextgenWidgets.h>
#include <menu/MenuPages.h>
#include <menu/UiLocalization.h>
#include <menu/HoYoShadeControls.h>
#include <resource_tracking/GenericDepth_Dx12.h>
#include <resource_tracking/GenericDepth_Dx11.h>
#include <native/NativeDriverDx12.h>
#include <native/NativeDriverDx11.h>
#include <native/NativeDriverVk.h>
#include <native/VkPresentBridge.h>
#include <resource_tracking/GenericDepth_Vk.h>
#include <framegen/IFGFeature.h>
#include <hooks/FG_Hooks.h>
#include <native/NativeLowLatency.h>
#include <misc/IdentifyGpu.h>
#include <upscalers/FeatureProvider_Vk.h>
#include <nvapi/fakenvapi.h>

#include <imgui/imgui.h>
#include <imgui/ImGuiNotify.hpp>
#include <shaders/dlssnr/DlssNr_GameScale.h>
#include <shaders/dlssnr/DlssNr_Spatial.h>
#include <shaders/dlssnr/DlssNr_TrimAnchors.h>
#include <shaders/dlssnr/DlssNr_AutoTrimDefault.h>
#include <shaders/dlssnr/DlssNr_FollowGame.h>
#include <shaders/dlssnr/DlssNr_ExposureCalibrate.h>
#include <shaders/dlssnr/DlssNr_ExposureAdapt.h>
#include <shaders/dlssnr/DlssNr_ExposureMeter.h>
#include <shaders/dlssnr/DlssNr_ColourEncoding.h>
#include <shaders/dlssnr/DlssNr_ProxyCurve.h>
#include "DlssNr_ColourEncodingStatus.h"
#include "DlssNr_SettingsQueue.h"
#include "DlssNr_GameDefaults.h"
#include "DlssNr_NativeMode.h"
#include "DlssNr_LutStatus.h"
#include "DlssNr_LutFile.h"
#include "PassProfiles.h"
#include "LayerResolution.h"
#include <menu/NextgenLookControls.h>
#include <menu/NextgenNrLayers.h>
#include <menu/FramerateLatencyOutput.h>
#include <menu/ReflexMonitorSample.h>

#include <string>
#include <array>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>

namespace DlssNr
{

// Bounded UI-only stage markers for a matching PID/frame menu crash audit.
// No exception recovery and no provider/configuration operations occur here.
static bool nrMenuTraceActive = false;
static unsigned int nrMenuTraceFramesRemaining = 48;
static MenuPages::Page nrMenuTracePage = MenuPages::Page::Upscaler;

static void NrMenuBreadcrumb(const char* stage)
{
    if (!nrMenuTraceActive)
        return;

    LOG_INFO("NrMenuTrace pid={} tid={} frame={} page={} stage={}", GetCurrentProcessId(), GetCurrentThreadId(),
             ImGui::GetFrameCount(), MenuPages::Name(nrMenuTracePage), stage);
    spdlog::default_logger()->flush();
}

// Highlight guard's own ceiling -- independent of the model pass limit, which is an
// unrelated setting that happens to share this file.
static constexpr float MaxHighlightGuard = 8.0f;

// Whether this game has ever offered a Game-exposure value. Shared by the White-point-source
// panel's own "No game exposure available" readout and the Optimized Defaults preset, so the
// two stay in agreement if this definition ever changes (e.g. gains a staleness check).
static bool HaveGameExposure()
{
    return DlssNr::IsRunningVk() ? DlssNr::ExposureOfferedVk()
                                  : DlssNr::GameExposureStatus().everOffered;
}

static void HelpMarker(const char* tip);

// Retry after a failure, on whichever backend failed: Direct3D 12 at once, native Vulkan on its next frame.
static void RetryNr()
{
    DlssNr::RetryAfterFailure();
    DlssNr::RequestRetryVk();
}

// A stretch of the menu that shows status text which comes and goes, or re-wraps as it changes (a warning that appears, a
// line that only shows while something is happening). Without a slot everything below it moves when that happens, and a click
// aimed at a button lands on the next control. The slot takes `lines` lines of height whatever is in it: text drawn between
// Begin and End that needs less is padded to that, more simply grows (rare, and then it is the text that decided).
static float StatusSlotBegin() { return ImGui::GetCursorPosY(); }

static void StatusSlotEnd(float begin, int lines)
{
    const float target = begin + (float) lines * ImGui::GetTextLineHeightWithSpacing();
    const float gap = target - ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y;

    if (gap > 0.5f)
        ImGui::Dummy(ImVec2(0.0f, gap));
}

// `*.cube` files in `LUTs` inside the OptiScaler folder (MainDllPath: `OptiScaler` beside the game exe, or
// [Libraries] OptiDllPath -- where the bundled streamline/plugins folders live too), for the LUT combo below.
// Scanned once (first menu render) and on demand (the Rescan button) rather than every frame -- a directory
// listing is not worth paying for on every one of a menu's many redraws, and the folder only changes when the
// user drops a new file in.
static std::filesystem::path LutFolder()
{
    return std::filesystem::path(Config::Instance()->MainDllPath.value_or(Util::DllPath().parent_path().wstring())) /
           L"LUTs";
}

static std::vector<std::filesystem::path> ScanLutFolder()
{
    std::vector<std::filesystem::path> found;
    std::error_code ec;
    const std::filesystem::path lutsDir = LutFolder();

    if (!std::filesystem::exists(lutsDir, ec) || ec)
        return found;

    for (std::filesystem::directory_iterator it(lutsDir, ec), end; !ec && it != end; it.increment(ec))
    {
        const auto& entry = *it;
        std::error_code typeError;
        if (!entry.is_regular_file(typeError))
            continue;

        std::wstring ext = entry.path().extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return std::towlower(c); });
        if (ext == L".cube" || ext == L".lut")
            found.push_back(entry.path());
    }

    std::sort(found.begin(), found.end());
    return found;
}

// Trim multiplies the white point, so a larger Trim darkens the picture NR is shown. The menu shows it in stops
// instead, the other way round (+ = brighter) and centred on each source's own default, which reads as 0 EV.
// The conversions are Tune for this scene's own (DlssNrExposureCalibrate), so the slider and a tuned value can never
// disagree; Tidy shows anything that rounds to zero as +0.0 (a tuned value lands exactly on 0 EV).
static float TrimToEv(float trim, float neutral)
{
    return DlssNrExposureCalibrate::Tidy(DlssNrExposureCalibrate::EvForTrim(trim, neutral));
}

static float EvToTrim(float ev, float neutral) { return DlssNrExposureCalibrate::TrimForEv(ev, neutral); }

// The one "Model input brightness" slider (and its Reset) for an exposure source's Trim. `anchorCount` is how
// many Trim anchors the ini holds for that source: they are ini-only now and take over from the slider, so
// with any present the slider is shown disabled and says why. `detectedDefault` is set for a source whose
// default is decided per game (Automatic, see DlssNr_AutoTrimDefault.h): the slider then shows it while the
// user has set nothing, and Reset goes back to it (the ini key back to auto) rather than to `neutral`.
static void RenderTrimEvSlider(CustomOptional<float>& trim, float neutral, size_t anchorCount, const char* idSuffix,
                               const char* tip, std::optional<float> detectedDefault = std::nullopt)
{
    const float minEv = TrimToEv(DlssNrTrim::kMaxTrim, neutral);
    const float maxEv = TrimToEv(DlssNrTrim::kMinTrim, neutral);
    const float shown = trim.has_value() ? trim.value() : detectedDefault.value_or(trim.value_or_default());
    float ev = std::clamp(TrimToEv(shown, neutral), minEv, maxEv);

    ImGui::BeginDisabled(anchorCount > 0);
    const std::string sliderLabel = std::string("模型输入亮度##") + idSuffix;
    if (MenuText::SliderFloat(sliderLabel.c_str(), &ev, minEv, maxEv, "%+.1f EV"))
        trim = EvToTrim(ev, neutral);

    ImGui::SameLine();

    // Keep the reset slot fixed; an explicit automatic override remains resettable even at the same value.
    const std::string resetLabel = std::string("重置##") + idSuffix;
    if (MenuText::SmallButton(resetLabel.c_str(), detectedDefault.has_value() ? trim.has_value() :
                              !NextgenSliderStyle::IsDefault(trim.value_or_default(), neutral)))
    {
        if (detectedDefault.has_value())
            trim = std::nullopt;
        else
            trim = neutral;
    }
    ImGui::EndDisabled();

    HelpMarker(tip);

    if (anchorCount > 0)
        MenuText::TextDisabled("正在使用下方 %u 个亮度校准点；存在校准点时，滑块不生效。",
                            (unsigned int) anchorCount);
}

// The brightness points of one exposure source (the ini's Trim anchors, "base white point:Trim;"): where Tune's results are
// saved. Each is the Model input brightness to use when the scene is as bright as it was at the Tune, blended in between
// and held beyond the first and last. A row per point with its own delete, and one button for them all.
static void RenderBrightnessPoints(CustomOptional<std::string>& table, float neutral, const char* idSuffix)
{
    std::string text = table.value_or_default();
    const auto points = DlssNrTrim::Parse(text);

    if (points.empty())
        return;

    ImGui::Indent();

    const bool pointsOpen = MenuText::TreeNode((std::string("亮度校准点##") + idSuffix).c_str());
    HelpMarker("自动调优为不同亮度场景保存的设置。自动模式在最近两个点之间插值。分别在明亮和昏暗场景调优；相同亮度下再次调优会替换旧点，最多 8 个点。更改测光方式后需重新调优。");
    if (pointsOpen)
    {
        size_t remove = points.size();

        for (size_t i = 0; i < points.size(); ++i)
        {
            MenuText::Text("场景亮度 %.4g：%+.1f EV", points[i].key, DlssNrExposureCalibrate::Tidy(TrimToEv(points[i].trim, neutral)));
            ImGui::SameLine();

            if (MenuText::SmallButton((std::string("删除##") + idSuffix + std::to_string(i)).c_str()))
                remove = i;
        }

        if (MenuText::SmallButton((std::string("清空所有点##") + idSuffix).c_str()))
            table = std::string();
        else if (remove < points.size())
        {
            DlssNrTrim::RemovePoint(text, remove);
            table = text;
        }

        ImGui::TreePop();
    }

    ImGui::Unindent();
}

// "Tune for this scene" (shaders/dlssnr/DlssNr_ExposureCalibrate.h), under a brightness slider: sweeps it over the scene
// on screen and offers the step where the model's output had the most detail without flicker or clipping. Indented under
// the slider it sets, a SmallButton like the other actions here. D3D12 and Vulkan. `source` is the panel's white point source
// (3 Automatic, 1 Game exposure), `trim` / `neutral` its slider. Named apart from Follow-game's "Re-learn", which is a
// different calibration.
static void RenderTuneForThisScene(uint32_t source, CustomOptional<float>& trim, float neutral,
                                   CustomOptional<std::string>& table)
{
    const auto cal = DlssNr::ExposureCalibration();
    // A result belongs to the panel it was tuned in: its EVs are in that slider's units. A Measure detail run is shown
    // under Compare instead.
    const bool mine = cal.source == source && !cal.measure;
    const bool havePoints = !DlssNrTrim::Parse(table.value_or_default()).empty();
    // Where a result goes: with brightness points the slider is not in force, so it is saved as a point; without any it is
    // applied to the slider, as before, and "Save as point" starts a table.
    static std::string pointNote;
    const auto savePoint = [&](float ev)
    {
        std::string text = table.value_or_default();
        pointNote.clear();

        if (DlssNrTrim::AddPoint(text, cal.anchorKey, EvToTrim(ev, neutral)))
            table = text;
        else
            pointNote = "校准点已满（8 个），请先删除一个。";
    };
    ImGui::Indent();
    // Running and result are different heights, and a run ends under the cursor: three lines are reserved from the moment
    // one starts so the buttons below do not jump when it ends. Idle reserves nothing, so there is no blank stretch.
    const bool tuneBusy = mine && (cal.running || cal.starting || cal.finished);
    const float tuneSlot = StatusSlotBegin();

    if ((cal.running || cal.starting) && mine)
    {
        char text[96];

        if (cal.starting)
            snprintf(text, sizeof(text), MenuText::Translate("正在启动…").c_str());
        else if (cal.stepIndex < cal.stepCount && cal.passes > 1)
            snprintf(text, sizeof(text), MenuText::Translate("调优 %+.1f EV（%u/%u，第 %u/%u 次处理）：请保持镜头静止").c_str(), cal.stepEv,
                     cal.stepIndex + 1, cal.stepCount, cal.pass + 1, cal.passes);
        else if (cal.stepIndex < cal.stepCount)
            snprintf(text, sizeof(text), MenuText::Translate("调优 %+.1f EV（%u/%u）：请保持镜头静止").c_str(), cal.stepEv,
                     cal.stepIndex + 1, cal.stepCount);
        else
            snprintf(text, sizeof(text), MenuText::Translate("正在读取结果…").c_str());

        MenuText::ProgressBar(cal.progress, ImVec2(-FLT_MIN, 0.0f), text);

        if (MenuText::SmallButton("取消##tune"))
            DlssNr::CancelExposureCalibration();
    }
    else if (cal.finished && mine)
    {
        // The long results wrap, and their buttons go on the next line: on one unwrapped line OK ran off the panel's
        // right edge, and without it the result could not be dismissed, so Tune could not be run again.
        const auto warning = [](const char* text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, NextgenUi::ReadableTextColor(ImVec4(0.9f, 0.6f, 0.25f, 1.0f)));
            MenuText::TextWrapped("%s", text);
            ImGui::PopStyleColor();
        };
        bool ownLine = false;

        if (cal.unsure)
        {
            warning("不同亮度的细节差异没有超过测量自身波动，无法确定更优设置。保留当前值。");
            ownLine = true;
        }
        else if (cal.unrepeated)
        {
            char text[192];
            snprintf(text, sizeof(text), MenuText::Translate("两次结果不一致（%+.1f EV 与 %+.1f EV），不够可靠。保留当前值，请保持镜头静止后重试。").c_str(),
                     cal.firstPassEv, cal.lastPassEv);
            warning(text);
            ownLine = true;
        }
        else if (cal.changed)
        {
            MenuText::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f), "当前场景最佳：%+.1f EV（当前 %+.1f EV）",
                               cal.resultEv, cal.currentEv);
            ImGui::SameLine();

            if (havePoints)
            {
                if (MenuText::SmallButton("保存为校准点##tune"))
                {
                    savePoint(cal.resultEv);
                    if (pointNote.empty())
                        DlssNr::DismissExposureCalibration();
                }
            }
            else
            {
                if (MenuText::SmallButton("应用##tune"))
                {
                    trim = EvToTrim(cal.resultEv, neutral);
                    DlssNr::DismissExposureCalibration();
                }

                ImGui::SameLine();

                if (MenuText::SmallButton("保存为校准点##tune"))
                {
                    savePoint(cal.resultEv);
                    if (pointNote.empty())
                        DlssNr::DismissExposureCalibration();
                }
            }

            if (ImGui::IsItemHovered())
                MenuText::SetTooltip("%s", "保存此亮度场景的结果，自动模式在已保存点之间插值。");
        }
        else
        {
            MenuText::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f), "当前场景最佳：%+.1f EV，已与当前设置一致。",
                               cal.currentEv);
        }

        if (!pointNote.empty())
            warning(pointNote.c_str());

        if (!ownLine)
            ImGui::SameLine();

        if (MenuText::SmallButton(cal.changed ? "保留##tune" : "确定##tune"))
            DlssNr::DismissExposureCalibration();

        ImGui::SameLine();
        ImGui::BeginDisabled(!cal.available);

        if (MenuText::SmallButton("重新调优##tune"))
            DlssNr::StartExposureCalibration(source); // clears this result itself

        ImGui::EndDisabled();

        // The curves and the raw measure are for checking the tuning itself, not for choosing.
        if (!cal.ev.empty() && MenuText::TreeNode("详细信息##tune"))
        {
            const int n = (int) cal.ev.size();
            const auto bandLabel = MenuText::Translate("带通##tune");
            const auto rawLabel = MenuText::Translate("原始##tune");
            ImGui::PlotLines(bandLabel.c_str(), cal.scoreBand.data(), n, 0, nullptr, FLT_MAX, FLT_MAX,
                             ImVec2(0.0f, 50.0f));
            ImGui::PlotLines(rawLabel.c_str(), cal.scoreRaw.data(), n, 0, nullptr, FLT_MAX, FLT_MAX,
                             ImVec2(0.0f, 50.0f));
            MenuText::TextDisabled("评分范围：左侧 %+.1f EV 至右侧 %+.1f EV。最优：带通 %+.1f，原始 %+.1f。",
                                cal.ev.front(), cal.ev.back(), cal.bestBandEv, cal.bestRawEv);
            // What the model does to the game's colour and shadows there (output against the game's frame).
            MenuText::TextDisabled("%+.1f EV 时：饱和度 %+.0f%%，暖色 %+.3f，阴影 %.0f%% %s，暗部截断 %.1f%%。",
                                cal.resultStepEv, 100.0f * cal.resultSaturation, cal.resultWarmth,
                                std::fabs(100.0f * cal.resultShadowDarkening),
                                cal.resultShadowDarkening >= 0.0f ? "变暗" : "提亮", 100.0f * cal.resultCrushed);

            // Not when the run was unsure or its passes disagreed: those keep the current value for either measure.
            // Nor when the passes picked different raw bests -- the number shown is the last pass's, and offering it
            // would be a single-pass answer from a run that promised two.
            ImGui::BeginDisabled(cal.unsure || cal.unrepeated || !cal.rawAgreed);

            if (MenuText::SmallButton(havePoints ? "改为保存原始结果##tune" : "改为应用原始结果##tune"))
            {
                if (havePoints)
                    savePoint(cal.bestRawEv);
                else
                    trim = EvToTrim(cal.bestRawEv, neutral);

                if (pointNote.empty())
                    DlssNr::DismissExposureCalibration();
            }

            ImGui::EndDisabled();

            ImGui::TreePop();
        }
    }
    else
    {
        ImGui::BeginDisabled(!cal.available);

        if (MenuText::SmallButton("为当前场景自动调优"))
            DlssNr::StartExposureCalibration(source);

        ImGui::EndDisabled();
        HelpMarker("寻找当前场景细节最多的模型输入亮度。保持镜头静止几秒，画面会在测试时变亮或变暗。点击应用或保存为校准点后才会改变设置。");

        if (!cal.available && !cal.unavailable.empty())
            MenuText::TextDisabled("不可用：%s", cal.unavailable.c_str());

        if (mine && !cal.startError.empty())
            MenuText::TextDisabled("无法启动：%s", cal.startError.c_str());
        else if (mine && !cal.aborted.empty())
        {
            // Wrapped: a stop now says what it measured, and an unwrapped line runs off the panel.
            ImGui::PushStyleColor(ImGuiCol_Text, NextgenUi::ReadableTextColor(ImVec4(0.9f, 0.6f, 0.25f, 1.0f)));
            MenuText::TextWrapped("已停止：%s", cal.aborted.c_str());
            ImGui::PopStyleColor();
        }
    }

    if (tuneBusy)
        StatusSlotEnd(tuneSlot, 3);
    ImGui::Unindent();
}

// "Measure detail" (Story 1 of the input canvas epic): measures NR's output on the scene on screen at the current
// settings -- detail added over the game's frame, and flicker beyond the input's -- for about a second, and shows it
// beside the previous measurement, so any setting can be A/B'd by number. Shares Tune's run (DlssNr_ExposureCalibrate.h,
// MeasureSettings); nothing is dispatched until the button is pressed.
static void RenderMeasureDetail()
{
    const auto cal = DlssNr::ExposureCalibration();

    if (cal.measure && (cal.running || cal.starting))
    {
        MenuText::ProgressBar(cal.progress, ImVec2(-FLT_MIN, 0.0f),
                           cal.starting ? "正在启动…" : "正在测量，请保持镜头静止。");

        if (MenuText::SmallButton("取消##measure"))
            DlssNr::CancelExposureCalibration();

        return;
    }

    ImGui::BeginDisabled(!cal.measureAvailable);

    if (MenuText::Button("测量细节"))
        DlssNr::StartMeasureDetail();

    ImGui::EndDisabled();
    HelpMarker("用约一秒对比 NR 和游戏原画：新增细节、闪烁（1 倍表示未增加）、颜色和阴影。\n在静止场景测量，修改一个设置后再次测量。几个百分点的差异可能只是噪声。");

    if (!cal.measureAvailable && !cal.measureUnavailable.empty())
        MenuText::TextDisabled("不可用：%s", cal.measureUnavailable.c_str());

    if (cal.measure && !cal.startError.empty())
        MenuText::TextDisabled("无法启动：%s", cal.startError.c_str());
    else if (cal.measure && !cal.aborted.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, NextgenUi::ReadableTextColor(ImVec4(0.9f, 0.6f, 0.25f, 1.0f)));
        MenuText::TextWrapped("已停止：%s", cal.aborted.c_str());
        ImGui::PopStyleColor();
    }

    if (cal.measurements == 0)
        return;

    const auto& m = cal.latest;
    MenuText::Text("第 %u 次测量", cal.measurements);
    MenuText::TextWrapped("%s", cal.detailWords.c_str());
    MenuText::TextWrapped("%s", cal.flickerWords.c_str());
    MenuText::TextWrapped("%s", cal.colourWords.c_str());
    MenuText::TextWrapped("%s", cal.shadowWords.c_str());
    MenuText::TextDisabled("新增细节 %.5f（输出 %.5f，输入 %.5f），原始 %.5f | 闪烁 %.5f（输出变化 %.5f，输入变化 %.5f）| %u 帧", m.detail, m.detailOut, m.detailIn, m.raw, m.flicker, m.flickerOut, m.flickerIn,
                        m.frames);

    if (cal.hasPrevious && !cal.comparable)
    {
        MenuText::TextDisabled("与第 %u 次测量不可比：曝光不同，请等待稳定；也可能白点来源已改变。", cal.measurements - 1);
    }
    else if (cal.hasPrevious)
    {
        MenuText::TextWrapped("对比第 %u 次：%s", cal.measurements - 1, cal.compareWords.c_str());
    }
}

// Help belongs to the setting text and control, with no extra layout item.
static void HelpMarker(const char* tip)
{
    MenuText::ItemHelp(tip);
}

static void ModelScalarHelp(const char* label)
{
    if (std::strcmp(label, "整体强度") == 0)
        HelpMarker("本次处理的强度。越高效果越强，越低越接近游戏原画。默认 1；超过 1 为实验范围。");
    else if (std::strcmp(label, "局部结构") == 0)
        HelpMarker("细节和局部对比度。越高纹理越清晰，越低越平滑。默认 1；超过 1 为实验范围。");
    else if (std::strcmp(label, "局部色调") == 0)
        HelpMarker("大范围光照变化。越高重新布光越强，越低越保留原光照。默认 1；预设 B 上限为 1，其他预设上限为 2。");
}

static MenuEdits::PendingFloats pendingSliderEdits;

void DlssNr::CommitPendingMenuEdits()
{
    pendingSliderEdits.CommitAll();
}

// Geometry controls commit on release because they change feature resources.
template <typename Option>
static bool DeferredSlider(const char* label, Option* opt, float mn, float mx,
                           float def, const char* fmt = "%.2f", bool inheritReset = false)
{
    float value = pendingSliderEdits.Value(opt, opt->has_value() ? opt->value() : def);
    bool changed = false;

    if (MenuText::SliderFloat(label, &value, mn, mx, fmt) && std::isfinite(value))
        pendingSliderEdits.Stage(opt, std::clamp(value, mn, mx), [opt, label = std::string(label)](float committed) {
            *opt = committed;
            LOG_INFO("F6 NR menu scalar commit: item={} value={} mode=deferred", label, committed);
        });

    if (ImGui::IsItemDeactivatedAfterEdit() || !ImGui::IsItemActive())
        changed = pendingSliderEdits.Commit(opt);

    ImGui::SameLine();

    const std::string resetId = std::string("重置##") + label;
    if (MenuText::SmallButton(resetId.c_str(), inheritReset ? (opt->has_value() || pendingSliderEdits.Contains(opt)) :
                              !NextgenSliderStyle::IsDefault(value, def)))
    {
        if (inheritReset)
            *opt = std::optional<float> {};
        else
            *opt = def;
        pendingSliderEdits.Discard(opt);
        changed = true;
    }

    ModelScalarHelp(label);
    return changed;
}

static bool DriverProxyProfilesLocked(const Config* config);

// The proven evaluator consumes these scalars every frame. Unknown providers keep release-to-commit
// controls, avoiding a feature recreation on every drag step. Reset preserves later-pass inheritance.
template <typename Option>
static bool ModelScalarSlider(const char* label, Option* opt, float mn, float mx,
                              float def, const char* fmt = "%.2f", bool inheritReset = false)
{
    def = std::isfinite(def) ? std::clamp(def, mn, mx) : 1.0f;
    const auto consumer = DlssNr::IsRunningVk() ? DlssNr::ModelScalars::Consumer::Vulkan
                                               : DlssNr::ModelScalars::Consumer::Dx12;
    if (DriverProxyProfilesLocked(Config::Instance()) || !DlssNr::ModelScalars::Live(consumer))
        return DeferredSlider(label, opt, mn, mx, def, fmt, inheritReset);

    pendingSliderEdits.Commit(opt); // Do not strand an edit when the consumer becomes live.
    float value = opt->has_value() ? opt->value() : def;
    bool changed = MenuText::SliderFloat(label, &value, mn, mx, fmt) && std::isfinite(value);
    if (changed)
        *opt = std::clamp(value, mn, mx);

    ImGui::SameLine();
    const std::string resetId = std::string("重置##") + label;
    if (MenuText::SmallButton(resetId.c_str(), inheritReset ? opt->has_value() :
                              !NextgenSliderStyle::IsDefault(value, def)))
    {
        if (inheritReset)
            *opt = std::optional<float> {};
        else
            *opt = def;
        changed = true;
    }
    ModelScalarHelp(label);
    return changed;
}

// Only a deliberate selection writes config. Unknown/legacy values stay visible without being
// clamped into one of the supported names merely because the menu was rendered.
static bool ProfileChoiceCombo(const char* label, uint32_t* value, bool* inherit,
                               const char* const* names, int nameCount, const unsigned* values = nullptr)
{
    NrMenuBreadcrumb("profile.preview.begin");
    const bool inherited = inherit != nullptr && *inherit;
    std::string unknown;
    const char* preview = "自动（继承第 1 次）";
    int modelIndex = -1;
    for (int i = 0; i < nameCount; ++i)
        if (*value == (values ? values[i] : unsigned(i))) modelIndex = i;
    if (!inherited)
    {
        if (modelIndex >= 0)
            preview = names[modelIndex];
        else
        {
            // Translation is UTF-8 display data, not an MSVC runtime format string.
            // Preserve the existing translation key and replace only its known value token.
            unknown = MenuText::Translate("未知／旧版值 {}（保持）");
            if (const auto token = unknown.find("{}"); token != std::string::npos)
                unknown.replace(token, 2, std::to_string(*value));
            preview = unknown.c_str();
        }
    }
    NrMenuBreadcrumb("profile.preview.end");
    std::vector<const char*> choices;
    choices.reserve(nameCount+(inherit?1:0));
    if(inherit)choices.push_back("自动（继承第 1 次）");
    for(int i=0;i<nameCount;++i)choices.push_back(names[i]);
    int selected=inherited?0:(modelIndex>=0?modelIndex+(inherit?1:0):-1);
    const bool changed=MenuText::Segmented(label,&selected,choices.data(),int(choices.size()));
    if(selected<0)MenuText::TextDisabled("%s",preview);
    if(changed){
        if(inherit)*inherit=selected==0;
        if(!inherit || selected>0) {
            const auto index = unsigned(selected-(inherit?1:0));
            *value = values ? values[index] : index;
        }
    }
    return changed;
}

// An absent later-pass setting inherits pass 1; supported values remain zero-based.
static bool InheritedProfileCombo(const char* label, CustomOptional<uint32_t, NoDefault>* opt,
                                  const char* const* names, int nameCount, const unsigned* values = nullptr)
{
    bool inherit = !opt->has_value();
    uint32_t value = opt->value_or(0u);
    if (!ProfileChoiceCombo(label, &value, &inherit, names, nameCount, values))
        return false;

    if (inherit)
        *opt = std::optional<uint32_t> {};
    else
        *opt = value;

    return true;
}

static bool DriverProxyProfilesLocked(const Config* config)
{
    // Published Proxy is positive runtime evidence, but spatial status remains Off when edge
    // compression is disabled. Also guard the requested proxy route until it publishes a frame.
    return !DlssNr::IsRunningVk() &&
           (DlssNr::EdgeCompressionStatus().status == DlssNr::Spatial::Status::Proxy ||
            config->DlssNrUseProxy.value_or_default());
}

// UI visibility follows the configured backend pass limit without changing saved layer values.
static unsigned int VisiblePassCount(const Config* config)
{
    if (DriverProxyProfilesLocked(config))
        return 1u;
    return ClampPassCount(config->DlssNrPasses.value_or_default());
}

// The effective value is captured only at an actual UI commit. No render/GPU
// owner is queried here; same-value/inheritance-only edits emit no A/B event.
static const char* const kNrModelNames[] = {
    "默认", "预设A", "预设B", "NVFP4", "NVFP4 2×Pass-in-One", "NVFP4 3×Pass-in-One",
    "FP8 2× Pass-in-One（4K）", "FP8 3× Pass-in-One（4K）"
};
static_assert(IM_ARRAYSIZE(kNrModelNames) == std::size(Models::ModelValues));

static void RenderCustomModelStatus(const Config* config, unsigned pass)
{
    const auto preset = Profiles::PassPreset(*config, pass);
    if (Fp8::WeightSet(preset))
    {
        const auto status = Fp8::StatusDx12(preset);
        if (status.empty())
            MenuText::TextDisabled("FP8 等待 NGX D3D12 评估");
        else
            MenuText::TextDisabled("%s", status.c_str());
        return;
    }
    if (!Nvfp4::IsNvfp4(preset)) return;
    HelpMarker("NVFP4 需要 RTX 50、D3D12 处理及 DLL 旁的 OptiScaler/nvfp4 权重。"
               "2×／3×Pass-in-One 是融合模型，每个已配置的 F6 层只执行一次，不会增加外部层数。"
               "缺少权重或不支持时保留原画面；切换模型会重置该层历史。");
    if (const auto problem = Nvfp4::Problem(); !problem.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f), "NVFP4 unavailable: %s", problem.c_str());
    else
        MenuText::TextDisabled(Nvfp4::Running() ? "NVFP4 kernels running" : "NVFP4 waiting for evaluation");
}

static void InheritedPresetCombo(Config* config, unsigned pass,
                                 CustomOptional<uint32_t, NoDefault>* opt,
                                 const char* const* names, int nameCount)
{
    if (InheritedProfileCombo("模型预设", opt, names, nameCount, Models::ModelValues))
    {
        Profiles::ClampConfiguredModelScalars(*config);
    }
    RenderCustomModelStatus(config, pass);
}

// Which API's Optical F5Low drivers and depth finder this game uses: a game presents with one of them. A dxvk game
// presents its D3D frames through Vulkan; by default its D3D drivers are still the ones that run (NativeDriverDx11.h),
// unless the experimental DlssNrNativeDxvkVulkan key asks for dxvk's own Vulkan calls instead.
enum class NativeApi
{
    Dx12,
    Dx11,
    Vulkan
};

static NativeApi CurrentNativeApi()
{
    const auto& state = State::Instance();

    if (VkPresentBridge::DxvkThroughVulkan())
        return NativeApi::Vulkan;

    const auto present = state.swapchainApi == API::Vulkan  ? DlssNrNativeMode::PresentApi::Vulkan
                         : state.swapchainApi == API::DX12 ? DlssNrNativeMode::PresentApi::Dx12
                         : state.swapchainApi == API::DX11 ? DlssNrNativeMode::PresentApi::Dx11
                                                           : DlssNrNativeMode::PresentApi::NotSelected;
    const auto interop = state.swapchainInteropApi == SwapchainInteropApi::VkwDx12
                             ? DlssNrNativeMode::Interop::VkwDx12
                         : state.swapchainInteropApi == SwapchainInteropApi::Dx11wDx12
                             ? DlssNrNativeMode::Interop::Dx11wDx12
                             : DlssNrNativeMode::Interop::None;

    switch (DlssNrNativeMode::GameApiFor(present, interop, state.currentD3D11Device != nullptr))
    {
    case DlssNrNativeMode::GameApi::Vulkan:
        return NativeApi::Vulkan;
    case DlssNrNativeMode::GameApi::Dx11:
        return NativeApi::Dx11;
    default:
        return NativeApi::Dx12;
    }
}

// Include Vulkan games using the D3D12 bridge, even before native NR starts.
static bool DetailReuseUnavailableOnVulkan()
{
    return DlssNr::IsRunningVk() || State::Instance().api == Vulkan ||
           CurrentNativeApi() == NativeApi::Vulkan;
}

static bool NativeGameCallsUpscaler(NativeApi api)
{
    switch (api)
    {
    case NativeApi::Dx11:
        return GenericDepthDx11::GameCallsUpscaler();
    case NativeApi::Vulkan:
        return GenericDepthVk::GameCallsUpscaler();
    default:
        return GenericDepthDx12::GameCallsUpscaler();
    }
}

static DlssNrNativeMode::Finder NativeFinder(NativeApi api, bool depthWanted)
{
    using DlssNrNativeMode::FinderFor;

    switch (api)
    {
    case NativeApi::Dx11:
        return FinderFor(depthWanted, GenericDepthDx11::Installed(), GenericDepthDx11::InstallFailed());
    case NativeApi::Vulkan:
        return FinderFor(depthWanted, GenericDepthVk::Installed(), GenericDepthVk::InstallFailed());
    default:
        return FinderFor(depthWanted, GenericDepthDx12::Installed(), GenericDepthDx12::InstallFailed());
    }
}

static void NativeDepthStatus(NativeApi api)
{
    switch (api)
    {
    case NativeApi::Dx11:
        GenericDepthDx11::DrawStatus();
        break;
    case NativeApi::Vulkan:
        GenericDepthVk::DrawStatus();
        break;
    default:
        GenericDepthDx12::DrawStatus();
        break;
    }
}

static void NativeMotionStatus(NativeApi api)
{
    switch (api)
    {
    case NativeApi::Dx11:
        NativeMotionDx11::DrawStatus();
        break;
    case NativeApi::Vulkan:
        NativeMotionVk::DrawStatus();
        break;
    default:
        NativeMotionDx12::DrawStatus();
        break;
    }
}

static bool NativeNrOnlyRunning(NativeApi api)
{
    switch (api)
    {
    case NativeApi::Dx11:
        return NativeMotionDx11::NrOnlyRunning();
    case NativeApi::Vulkan:
        return NativeMotionVk::NrOnlyRunning();
    default:
        return NativeMotionDx12::NrOnlyRunning();
    }
}

// "FG only (game's upscaler)": frame generation is fed from a Vulkan-on-D3D12 backend's evaluate
// (upscalers/IFeature_VkwDx12.cpp), so the game's Vulkan upscaler call has to run through one. (Such a feature reports
// API::DX12: its upscaler type is what says so.)
static bool VulkanFeatureIsOn12()
{
    const auto feature = State::Instance().currentFeature;
    return feature != nullptr && FeatureProvider_Vk::IsOn12(feature->GetUpscalerType());
}

// The backend frame generation only runs the game's upscaler on, and the one to go back to when the mode is left.
static std::optional<Upscaler> g_backendBeforeFrameGenerationOnly;

static void SwitchVulkanBackend(Config* config, Upscaler backend)
{
    auto& state = State::Instance();
    config->VulkanUpscaler = backend;
    state.newBackend = backend;

    // A live feature is rebuilt on the game's next evaluate (inputs/NVNGX_DLSS_Vk.cpp); a later one is made with it.
    for (auto& changeBackend : state.changeBackend)
        changeBackend.second = true;
}

static void EnterFrameGenerationOnly(Config* config)
{
    const Upscaler current = config->VulkanUpscaler.value_or_default();

    // The same DLSS on D3D12 where the game's DLSS could run, FSR otherwise (FeatureProvider_Vk::On12For). Already a
    // D3D12 one: rebuilt all the same, so it is made on the bridge's device (IFeature_VkwDx12::CreateDx12Device).
    const Upscaler target = FeatureProvider_Vk::On12For(current);

    if (target != current)
        g_backendBeforeFrameGenerationOnly = current;

    SwitchVulkanBackend(config, target);
}

static void LeaveFrameGenerationOnly(Config* config)
{
    if (!g_backendBeforeFrameGenerationOnly.has_value())
        return;

    SwitchVulkanBackend(config, g_backendBeforeFrameGenerationOnly.value());
    g_backendBeforeFrameGenerationOnly.reset();
}

static GameRouting::Identity NrPlacementGame()
{
    static const auto game = GameRouting::IdentifyExecutable(Util::ExePath().native());
    return game;
}

static void RenderV2RejectionControls()
{
    const bool english = NextgenUi::English();
    const char* title = english ? "Rejection thresholds and reasons" : "拒绝条件与原因图（高级）";
    if (!ImGui::TreeNode(title)) return;
    auto profile = NrRejection::V2::Read();
    for (size_t index = 0; index < profile.values.size(); ++index)
    {
        const auto& spec = NrRejection::V2::controls[index];
        ImGui::PushID(spec.key);
        float value = profile.values[index];
        if (ImGui::SliderFloat(english ? spec.labelEn : spec.label, &value, spec.low, spec.high, "%.3f"))
            NrRejection::V2::Update([&](auto& active) { active.Set(index, value); });
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s | %.3f", english ? "Baseline" : "基线", spec.baseline);
        ImGui::SameLine();
        if (ImGui::SmallButton(english ? "Reset" : "还原"))
            NrRejection::V2::Update([&](auto& active) { active.Set(index, spec.baseline); });
        ImGui::PopID();
    }
    if (ImGui::Button(english ? "Reset thresholds" : "恢复全部阈值"))
        NrRejection::V2::Update([](auto& active) { active.ResetThresholds(); });

    int mode = static_cast<int>(profile.mode);
    if (ImGui::Combo(english ? "Rejection view" : "拒绝原因图", &mode,
                     english ? "Off\0Overlay\0Colours only\0" : "关闭\0半透明叠色\0纯色原因图\0"))
        NrRejection::V2::Update([&](auto& active) { active.mode = static_cast<unsigned>(mode); });
    if (mode != 0)
    {
        if (mode == 1 && ImGui::SliderFloat(english ? "Opacity" : "叠色透明度", &profile.opacity, 0.0f, 1.0f))
            NrRejection::V2::Update([&](auto& active) { active.opacity = profile.opacity; });
        struct Reason { unsigned id; ImVec4 colour; const char *cn, *en; };
        static const Reason reasons[] = {
#define NR_V2_REASON(id, name, r, g, b, cn, en) { id, ImVec4(r / 255.f, g / 255.f, b / 255.f, 1.f), cn, en },
#include "NrReconstructV2Reasons.inc"
#undef NR_V2_REASON
        };
        if (ImGui::RadioButton(english ? "All reasons" : "显示全部原因", profile.focus == 0))
            NrRejection::V2::Update([](auto& active) { active.focus = 0; });
        for (const auto& reason : reasons)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, reason.colour);
            if (ImGui::RadioButton(english ? reason.en : reason.cn, profile.focus == reason.id))
                NrRejection::V2::Update([&](auto& active) { active.focus = reason.id; });
            ImGui::PopStyleColor();
        }
    }
    ImGui::TreePop();
}

static void RenderNativeMode(Config* config, bool nrEnabled, bool& finishedPicture)
{
    using namespace DlssNrNativeMode;

    const NativeApi api = CurrentNativeApi();
    const bool gameUpscaler = NativeGameCallsUpscaler(api);
    const Shown shown =
        FromKeys({ config->DlssNrNativeDepthFinder.value_or_default(), config->DlssNrNativeMotion.value_or_default(),
                   config->DlssNrNativeInput.value_or_default(), config->DlssNrNativeUpscaler.value_or_default(),
          config->DlssNrNativeFrameGenerationOnly.value_or_default() });

    struct ModeChoice
    {
        Mode mode;
        Shown shown;
        const char* label;
    };

    static constexpr ModeChoice kModes[] = {
        { Mode::Off, Shown::Off, "关闭##nativemode" },
        { Mode::NrOnly, Shown::NrOnly, "仅 NR##nativemode" },
        { Mode::NrAndFrameGeneration, Shown::NrAndFrameGeneration, "NR＋超分与插帧##nativemode" },
        { Mode::FrameGenerationOnly, Shown::FrameGenerationOnly, "仅插帧（游戏超分）##nativemode" },
    };

    // FG only feeds frame generation from the game's Vulkan upscaler call through a Vulkan-on-D3D12 backend; a dxvk
    // game's upscaler calls are D3D11 ones, so it is not offered there.
    const bool vulkan = api == NativeApi::Vulkan && !VkPresentBridge::DxvkGame();
    const char* modeHelp = "游戏没有调用超分接口时，Optical F5Low 自动估计运动，让 NR 能运行。\n仅 NR：处理最终画面，不插帧，开销最低。\nNR＋超分与插帧：通过 OptiScaler 超分稳定画面，为插帧提供输入，开销较高。\n仅插帧（Vulkan）：为自己调用 DLSS、FSR 或 XeSS 的 Vulkan 游戏插帧。\n需要启用神经渲染；Vulkan 插帧须在游戏启动前配置。";
    MenuText::TextUnformatted("模式：");
    HelpMarker(modeHelp);
    const float rowRight = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    bool firstChoice = true;

    for (const auto& choice : kModes)
    {
        if (!Offered(choice.mode, vulkan))
            continue;

        const float width = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
                            MenuText::CalcTextSize(choice.label, nullptr, true).x +
                            ImGui::GetStyle().ItemSpacing.x;

        if (firstChoice || ImGui::GetCursorScreenPos().x + width <= rowRight)
            ImGui::SameLine();
        else
            ImGui::NewLine();
        firstChoice = false;

        const bool selectable = Selectable(choice.mode, gameUpscaler, vulkan);
        ImGui::BeginDisabled(!selectable);
        const bool clicked = MenuText::RadioButton(choice.label, shown == choice.shown);
        ImGui::EndDisabled();
        HelpMarker(modeHelp);

        if (clicked && selectable)
        {
            const Change change = ForClick(choice.mode, shown, finishedPicture);

            if (change.keys.has_value())
            {
                config->DlssNrNativeDepthFinder = change.keys->depthFinder;
                config->DlssNrNativeMotion = change.keys->motion;
                config->DlssNrNativeInput = change.keys->input;
                config->DlssNrNativeUpscaler = change.keys->upscaler;
                config->DlssNrNativeFrameGenerationOnly = change.keys->frameGenerationOnly;

                if (change.keys->frameGenerationOnly)
                    EnterFrameGenerationOnly(config);
                else if (shown == Shown::FrameGenerationOnly)
                    LeaveFrameGenerationOnly(config);
            }

            if (change.retryAfterFailure)
                RetryNr();

            if (change.finishedPicture.has_value())
            {
                finishedPicture = change.finishedPicture.value();
                const auto game = NrPlacementGame();
                if (game == GameRouting::Identity::Genshin && config->DlssNrLegacyGenshinScene.ObservedValue())
                    GameRouting::SetNrPlacement(*config, game, finishedPicture ? GameRouting::NrPlacement::FinishedPicture :
                                                                                 GameRouting::NrPlacement::AfterSr);
                else
                    config->DlssNrFinishedPicture = finishedPicture;
            }
        }
    }


    if (shown == Shown::Off)
    {
        if (gameUpscaler)
            MenuText::TextWrapped(vulkan ? "游戏已调用超分，NR 使用该接口运行。插帧请选择仅插帧（游戏超分）。"
                                      : "游戏已调用超分，NR 使用该接口运行，无需此模式。");

        return;
    }

    const bool depthWanted = config->DlssNrNativeDepthFinder.value_or_default();
    const Finder finder = NativeFinder(api, depthWanted);
    const bool depthRestart = DepthRestartWarning(shown, finder);
    // A dxvk game reporting NativeApi::Vulkan (NativeDxvkVulkan) gets its frame generation from the same present bridge as
    // a native Vulkan game, on dxvk's own Vulkan swapchain.
    const bool vulkanNoBridge = api == NativeApi::Vulkan && !VkPresentBridge::IsUp();
    const Warning warning =
        WarningFor(shown, nrEnabled, finishedPicture, DlssNr::NativeInputBlockedBySwapChainInterop(), gameUpscaler,
                   vulkanNoBridge, VulkanFeatureIsOn12());
    const char* warningText = nullptr;

    switch (warning)
    {
    case Warning::GameUpscaler:
        warningText = "游戏已调用超分接口，此模式让出控制，NR 使用该调用运行。请选择关闭，或关闭游戏超分后使用此模式。";
        break;
    case Warning::Dx11FrameGeneration:
        warningText = "此 D3D11 游戏的交换链已被 OptiScaler 插帧替换，仅 NR 模式不生效。请选择 NR＋超分与插帧。";
        break;
    case Warning::VulkanNeedsRestart:
        warningText = "等待游戏为插帧创建新交换链。若无变化，可切换一次窗口模式或分辨率；仍未启动时，请配置插帧输入与输出，保存后重启游戏。";
        break;
    case Warning::NeedsGameUpscaler:
        warningText = "F6 当前未接入游戏超分调用。若游戏已启用 DLSS、FSR 或 XeSS，请检查输入接入；菜单或加载画面也可能暂停调用。";
        break;
    case Warning::NeedsOn12Backend:
        warningText = "正在切换为游戏超分的 D3D12 副本，以提供插帧输入；下次超分调用时重建。";
        break;
    case Warning::NrDisabled:
        warningText = shown == Shown::NrOnly ? "上方神经渲染开关关闭，NR 不运行。"
                                             : "神经渲染关闭，插帧仍可使用此输入，但 NR 不运行。";
        break;
    case Warning::NeedsFinishedPicture:
        warningText = "仅 NR 模式需要最终画面处理位置。再次点击仅 NR 可自动设置。";
        break;
    case Warning::None:
        break;
    }

    // Enough for a wrapped warning of each kind; the usual two status lines leave the rest blank.
    const float slot = StatusSlotBegin();
    ImGui::PushStyleColor(ImGuiCol_Text, NextgenUi::ReadableTextColor(ImVec4(0.9f, 0.6f, 0.25f, 1.0f)));

    if (warningText != nullptr)
        MenuText::TextWrapped("%s", warningText);

    if (depthRestart)
        MenuText::TextWrapped("保存设置并重启游戏后才能使用深度；在此之前 NR 仅使用运动信息。");

    ImGui::PopStyleColor();

    if (shown == Shown::FrameGenerationOnly)
    {
        if (warning == Warning::None)
        {
            const auto feature = State::Instance().currentFeature;
            MenuText::TextDisabled("使用游戏超分接口的插帧（D3D12 上为 %s）。",
                                feature != nullptr ? feature->Name().c_str() : "超分后端");
        }

        StatusSlotEnd(slot, 4);
        return;
    }

    if (!depthRestart)
        NativeDepthStatus(api);

    if (shown == Shown::MotionOnly)
        MenuText::TextDisabled("仅估计运动，目前没有功能使用该结果。");
    else if (shown == Shown::NrAndFrameGeneration || warning == Warning::None)
        NativeMotionStatus(api);

    StatusSlotEnd(slot, 4);
}

// Model-resolution drag in flight, shared by the tier presets (which clear it) and the Model resolution slider.
static int pendingScale = -1;

// What every page needs. Read after the Enable checkbox so a toggle shows up the same frame.
// Translate runtime diagnostics only for display; backend messages remain stable in logs.
static std::string NrOptionsStatusChinese(std::string value)
{
    if (NextgenUi::English()) return value;
    const std::pair<const char*, const char*> words[] = {
        { "Waiting for a new successful DLSS source picture.", "等待新的成功 DLSS 源帧。" },
        { "NR is disabled; presenting the current source picture.", "NR 已关闭；显示当前源帧。" },
        { "NR bypass: the current source has no matching guide capture.", "当前源帧缺少匹配的深度／运动；保留当前原图。" },
        { "NR bypass: the presentation endpoint is unavailable or changing.", "NR 暂停：呈现端点不可用或正在切换。" },
        { "NR bypass: the current presentation buffer could not be acquired.", "NR 暂停：无法取得当前呈现缓冲区。" },
        { "NR bypass: the FG input and current source picture do not match.", "NR 暂停：插帧输入与当前源帧不匹配；保留当前原图。" },
        { "NR bypass: the current source queue or single-write claim is unavailable.", "NR 暂停：当前源帧的队列或单次写入凭据不可用。" },
        { "NR bypass: the current picture recording could not be reset.", "NR 暂停：当前画面录制无法安全重置。" },
        { "NR bypass: the current picture could not be recorded completely.", "NR 暂停：当前画面未能完整录制；保留当前原图。" },
        { "NR bypass: the current picture recording could not be closed.", "NR 暂停：当前画面录制无法封闭。" },
        { "Present -> NR -> detail retention -> FG (current source, one write).", "呈现输入 → NR → 细节保留 → FG；当前源帧已处理并发布一次。" },
        { "Preparing NR; presenting the current unmodified source.", "正在准备 NR；显示当前未修改的源帧。" },
        { "feedback-recorded-awaiting-publication", "细节已录制；等待真实提交／完成回执" },
        { "adjacent-published-source", "上一源帧历史已接受" },
        { "no-published-history", "当前帧重新播种；暂无已发布历史" },
        { "recording-awaits-completion-and-reset", "历史资源仍在使用；本帧使用新 NR 结果" },
        { "missing-current-frame-contract", "当前深度、运动、曝光或实际队列未获证明" },
        { "current-source-or-consumer-contract", "当前源帧或指南映射尚未验证" },
        { "unknown-native-metadata", "当前指南元数据不完整" },
        { "unsupported-or-blocked-route", "当前路线无法证明深度与运动；本帧使用新 NR 结果" },
        { "source-not-adjacent", "源帧不连续；丢弃旧细节" },
        { "contract-changed", "模型、Look 或输入映射变化；重新播种" },
        { "fresh-only-settings", "持续时长或强度为零；只使用本帧细节" },
        { "history-512-MiB-budget", "历史资源达到预算；本帧使用新 NR 结果" },
        { "Waiting for DLSS-G finished-picture inputs.", "等待 DLSS-G 的最终画面输入。" },
        { "This option needs a native DirectX 12 game.", "此选项需要原生 DirectX 12 游戏。" },
        { "The graphics device changed. Restart the game to use this option.", "图形设备已更换，请重启游戏后使用此选项。" },
        { "Waiting for the previous picture to finish.", "等待上一幅画面完成。" },
        { "Could not prepare the finished-picture option.", "无法初始化最终画面处理。" },
        { "Waiting for the game's movement data.", "等待游戏运动数据。" },
        { "The game's depth or movement data is not supported.", "不支持游戏提供的深度或运动数据。" },
        { "The upscaled changes could not be saved.", "无法保存超分后的画面修改。" },
        { "The graphics queue stopped. Restart the game to retry.", "图形队列已停止，请重启游戏重试。" },
        { "This screen colour format is not supported.", "不支持此画面颜色格式。" },
        { "Skipping frames: the game's picture is still rendering when it is presented.", "已跳过：呈现时游戏画面仍在渲染。" },
        { "Could not prepare the finished picture.", "无法准备最终画面。" },
        { "Could not finish the picture. Restart the game to retry.", "无法完成画面处理，请重启游戏重试。" },
        { "NR bypass: no current capture and no safe fresh-color slot/sizing.", "NR 暂停：缺少当前捕获，且没有可安全使用的当前画面槽位或尺寸信息。" },
        { "Applying NR to current color; temporal history reset (native guides unavailable).", "正在对当前画面运行 NR；原生引导缺失，已重置跨帧历史。" },
        { "Native input needs Finished picture and Enable Neural Rendering on.", "原生输入需要同时开启最终画面模式和神经渲染。" },
        { "Native input does not support HDR10 output yet.", "原生输入暂不支持 HDR10 输出。" },
        { "DLSS-G finished-picture sizes do not match.", "DLSS-G 最终画面尺寸不匹配。" },
        { "The frame-generation input colour encoding is not supported (SDR/scRGB required).", "不支持此插帧输入颜色编码（需要 SDR 或 scRGB）。" },
        { "Could not allocate the DLSS-G finished-picture textures.", "无法分配 DLSS-G 最终画面纹理。" },
        { "waiting for GPU completion slots; clean SR frame retained", "等待 GPU 完成槽位，保留未修改的超分画面" },
        { "waiting for retired GPU work; clean SR frame retained", "等待旧 GPU 工作完成，保留未修改的超分画面" },
        { "allocation failed; clean SR frame retained", "分配失败，保留未修改的超分画面" },
        { "waiting for NR evaluation; clean SR frame retained", "等待 NR 运算，保留未修改的超分画面" },
        { "composition failed; clean frame retained", "合成失败，保留未修改画面" },
        { "private DLSS creation failed: ", "内部 DLSS 创建失败：" },
        { "private DLSS evaluation failed: ", "内部 DLSS 运算失败：" },
        { "private DLSS created; waiting for a later submission epoch", "内部 DLSS 已创建，等待下一次提交" },
        { "private exposure initialization failed", "内部曝光初始化失败" },
        { "waiting for a same-device direct queue identity", "等待同设备的直接队列标识" },
        { "GPU completion tracking is unavailable or full", "GPU 完成追踪不可用或已满" },
        { "GPU descriptor slots are still in flight; bypassing this frame", "GPU 描述符槽位仍在使用，已旁路此帧" },
        { "measuring...", "正在测量…" },
        { "disabled", "已关闭" },
        { "warming up", "正在预热" },
        { "waiting", "等待中" },

        { "native scene reuse: corresponding base frame is not verified", "原生场景复用暂停：尚未验证对应的真实基帧" },
        { "native scene reuse: current depth is not verified", "原生场景复用暂停：尚未验证当前帧深度" },
        { "native scene reuse: guide coordinate contract is not verified", "原生场景复用暂停：尚未验证运动与深度坐标约定" },
        { "native scene reuse: manual motion mapping has no verified phase", "原生场景复用暂停：手动运动翻转或反向后的采样相位尚未验证" },
        { "native scene reuse: guide jitter phase is not verified", "原生场景复用暂停：尚未验证引导纹理的抖动与采样相位" },
        { "native scene reuse: guide phase contains non-finite values", "原生场景复用暂停：引导采样相位数值无效" },
        { "unavailable in Finished Picture without Optical F5Low", "最终画面复用暂停：场景引导与当前成品画面的对应关系尚未认证（不代表模型缺少运动输入）" },
        { "unavailable while NR runs before SR", "超分之前的 NR 不支持细节复用" },
        { "off below the minimum frame rate", "真实帧率低于复用最低帧率，正在逐帧计算" },
        { "available, kept on with frame generation", "复用可用，插帧时保持开启" },
        { "available", "复用可用" },
        { "Waiting for a finished picture.", "等待最终画面输入。" },
        { "Applying NR to DLSS-G finished-picture inputs (6X compatible).", "正在处理 DLSS-G 的最终画面输入（兼容 6X，保留 HUD）。" },
        { "Preparing NR for the frame-generation input.", "正在为插帧输入准备 NR 模型。" },
        { "NR changes are hidden.", "NR 正在计算，但画面效果已隐藏。" },
        { "NR bypass: the final picture output could not be written.", "NR 已计算，但当前画面输出失败。" },
        { "not seen yet", "尚未检测到" },
        { "plain FP16", "普通 FP16" },
        { "off for this session (unexpected NR launch order)", "本次会话已关闭（NR 内核调用顺序异常）" },
        { "computed ", "重新计算 " },
        { ", reused ", " 次，复用 " },
    };
    for (const auto& word : words)
    {
        size_t pos = 0;
        while ((pos = value.find(word.first, pos)) != std::string::npos)
        {
            value.replace(pos, std::strlen(word.first), word.second);
            pos += std::strlen(word.second);
        }
    }
    return value;
}


struct NrCommon
{
    bool enabled;
    // Read early (checkbox itself is drawn down in NR Options) so the running-status block
    // can already report finished-picture-specific text.
    bool finishedPicture;
    // Either backend. The two keep separate state, and on a native Vulkan game the D3D12 side
    // is never touched -- so asking only that one reports "waiting for the upscaler" over a pass
    // that is demonstrably running.
    bool vulkan;
    bool sourceOutput;
};

static NrCommon ReadNrCommon(Config* config)
{
    const bool sourceOutput = DlssNr::UsesSourceOutput();
    return { config->DlssNrEnabled.value_or_default(),
             !sourceOutput && config->DlssNrFinishedPicture.value_or_default(),
             DlssNr::IsRunningVk(), sourceOutput };
}

static void RenderNrStatusInline(bool enabled);
static void RenderResolutionPath(const NrCommon& nr);

static void RenderEnableToggle(Config* config)
{
    bool enabled = config->DlssNrEnabled.value_or_default();
    const auto keyName = MenuStyle::ShortcutName(config->DlssNrToggleKey.value_or_default());
    const auto help = MenuText::Translate("开启 DLSS 神经渲染。需要 nvngx_dlssnr.dll 以及随附的 nvngx.dll_dlssnr.dll。") +
                      "\n" + MenuText::Format("快捷键：%s", keyName.c_str());
    if (MenuText::CheckboxInline("启用神经渲染", &enabled))
        config->DlssNrEnabled = enabled;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("%s", help.c_str());

    RenderNrStatusInline(enabled);
    RenderResolutionPath(ReadNrCommon(config));
    if (config->IsStarRailInputProfile())
    {
        const bool taaReplacement = config->TaaMode.value_or_default() == taa::Mode::Replace;
        const bool placement = config->DlssNrFinishedPicture.value_or_default() &&
            !config->DlssNrRunBeforeSr.value_or_default() && !config->DlssNrDeferredDlss.value_or_default();
        bool resident = config->StarRailForceNRResident.ObservedValue();
        ImGui::BeginDisabled(taaReplacement || !placement);
        if (MenuText::Checkbox("强制 NR 常驻（崩铁）", &resident))
            config->StarRailForceNRResident = resident;
        ImGui::EndDisabled();
        HelpMarker("仅用于成品画面 NR。DLSS 引导缺失时继续处理当前画面；不改变 SR、FG 或 NR 注入位置。");
        if (taaReplacement) MenuText::TextDisabled("TAA 模式下不支持强制常驻。");
        else if (!placement) MenuText::TextDisabled("常驻需要先选择成品画面 NR。");
    }
}

// Legacy bridge UI must not constrain genuine DLSS inputs, even in Genshin.
// Executable identity affects labels only when the bridge is enabled.


// A loaded model is not proof of current Genshin final-picture consumption or visible output.


static std::string FinishedPictureMenuStatus()
{
    auto status = DlssNr::FinishedPictureStatus();
    if (status == "Applying NR to the finished picture." ||
        status == "Applying NR to the finished picture (native input).")
        status.clear();
    return status;
}

static void RenderFinishedPictureStatus(const NrCommon& nr, const char* fallback = "")
{
    if ((!nr.finishedPicture && !nr.sourceOutput) || nr.vulkan) return;
    const auto status = FinishedPictureMenuStatus();
    if (!status.empty()) MenuText::TextWrapped("%s", NrOptionsStatusChinese(status).c_str());
    else if (fallback[0]) MenuText::TextWrapped("%s", fallback);
}

// Both menu layouts consume the same bounded completed-sample publication.
// Model residency and an old local timer are not current processing evidence.
static std::optional<double> MenuNrGpuTime(bool vulkan)
{
    if (vulkan) return DlssNr::LastGpuTimeVk();
    const auto completed = DlssNr::ReadGpuTiming();
    return completed.publishedMs != 0 ? std::optional<double>(completed.milliseconds) : std::nullopt;
}

static void RenderNrStatusInline(bool enabled)
{
    const bool vulkan = DlssNr::IsRunningVk();
    const bool ready = enabled && (vulkan || DlssNr::IsRunning());
    const auto ms = ready ? MenuNrGpuTime(vulkan) : std::nullopt;
    const char* backend = ready ? (vulkan ? "NVIDIA NGX (Vulkan)" : DlssNr::BackendName()) : "";
    const auto elapsed = ms ? std::format("{:.2f}ms", *ms) : std::string("--");
    const auto status = MenuText::Format("-%s  后端:%s", elapsed.c_str(), *backend ? backend : "--");

    ImGui::SameLine();
    const float radius = ImGui::GetFontSize() * 0.19f;
    if (ImGui::GetContentRegionAvail().x < radius * 4.0f + ImGui::CalcTextSize(status.c_str()).x)
        ImGui::NewLine();
    const auto p = ImGui::GetCursorScreenPos();
    const ImVec2 center(p.x + radius * 2.0f, p.y + ImGui::GetFrameHeight() * 0.5f);
    auto* draw = ImGui::GetWindowDrawList();
    if (ms)
    {
        draw->AddCircleFilled(center, radius * 2.0f, IM_COL32(63, 232, 140, 46));
        draw->AddCircleFilled(center, radius, IM_COL32(103, 255, 171, 255));
    }
    else
        draw->AddCircleFilled(center, radius, enabled ? IM_COL32(224, 176, 80, 255) : ImGui::GetColorU32(ImGuiCol_TextDisabled));
    ImGui::Dummy(ImVec2(radius * 3.0f, ImGui::GetFrameHeight()));
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(status.c_str());
    HelpMarker(ms ? "NR 每帧 GPU 时间，包含等待其他 GPU 工作的时间。真实开销请查看 FPS。"
                  : enabled ? "等待 NR GPU 完成样本。" : "NR 已关闭。");
}

static void RenderNrStartupStatus(Config* config, const NrCommon& nr)
{
    if (!nr.enabled || nr.vulkan)
        return;

    if (!DlssNr::IsRunning())
    {
        const auto feature = State::Instance().currentFeature;
        const bool nativeVk = feature && feature->Api() == API::Vulkan && !feature->IsWithDx12();
        const char* reason = nativeVk ? DlssNr::FailureReasonVk() : DlssNr::FailureReason();

        if (reason[0] != 0)
        {
            MenuText::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "本次会话已停用：%s。", NrOptionsStatusChinese(reason).c_str());
            ImGui::SameLine();

            if (nativeVk && !DlssNr::RetryableVk())
                MenuText::TextUnformatted("重试无法解决，请重启游戏。");
            else if (MenuText::SmallButton("重试"))
                RetryNr();
        }
        else if (feature && feature->Api() == API::DX11 && !feature->IsWithDx12())
        {
            MenuText::TextWrapped("NR 在 D3D11 上需要 D3D12 桥接，请选择标注 w/Dx12 的超分器并重启游戏。");
        }
        else if (nativeVk && config->DlssNrDeferredDlss.value_or_default())
        {
            MenuText::TextWrapped("若要使用原生 Vulkan NR，请关闭“SR 前生成、SR 后应用（DLSS）”。");
        }
        else if (nr.finishedPicture || nr.sourceOutput)
            RenderFinishedPictureStatus(nr, "等待成品画面。");
        else
            MenuText::TextUnformatted("等待超分器运行。");
    }
    else if (nr.sourceOutput)
    {
        const char* reason = DlssNr::FailureReason();
        if (reason[0] != 0)
            MenuText::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "本次会话已停用：%s。", NrOptionsStatusChinese(reason).c_str());
    }
}

// Compress screen edges (shaders/dlssnr/DlssNr_Spatial.h): what the backend that is running last published, and the
// words for it. The runtime only publishes a status code; every word is here. Grey is "not running / not available",
// green is "on", amber is "not applied" or "turned itself off" -- never red, because NR itself is still running.
static DlssNr::Spatial::Published EdgeCompressionNow(const NrCommon& nr)
{
    return nr.vulkan ? DlssNr::EdgeCompressionStatusVk() : DlssNr::EdgeCompressionStatus();
}

static void RenderResolutionPath(const NrCommon& nr)
{
    if (!nr.enabled)
        return;
    unsigned width = 0, height = 0;
    if (nr.vulkan)
        DlssNr::CurrentModelSizeVk(width, height);
    else
        DlssNr::CurrentModelSize(width, height);
    if (!width || !height)
        return;

    const auto spatial = EdgeCompressionNow(nr);
    std::string text;
    if (spatial.nativeW && spatial.nativeH && spatial.ordinaryW && spatial.ordinaryH)
    {
        text = std::format("{}x{} > {}x{}({:.0f}%)", spatial.nativeW, spatial.nativeH,
                           spatial.ordinaryW, spatial.ordinaryH, spatial.scale * 100.0f);
        if (spatial.status == Spatial::Status::Active && spatial.modelW == width && spatial.modelH == height)
        {
            const auto percent = [](float x, float y) {
                return x == y ? std::format("{:.3g}", x) : std::format("{:.3g}x{:.3g}", x, y);
            };
            text += MenuText::Format(" > %ux%u(边缘压缩%s/%s)", width, height,
                                     percent(spatial.centerX, spatial.centerY).c_str(),
                                     percent(spatial.workX, spatial.workY).c_str());
        }
        else if (spatial.ordinaryW != width || spatial.ordinaryH != height)
            text += std::format(" > {}x{}", width, height);
    }
    else
        text = std::format("{}x{}", width, height);
    text += MenuText::Format(" > %ux%u(主网络)", (width + 1) / 2, (height + 1) / 2);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

// The model resolution NR applies, as a fraction: what the layout was built for when a frame has run (Auto included),
// else the slider.
static float EdgeCompressionScale(const Config* config, const NrCommon& nr)
{
    const auto published = EdgeCompressionNow(nr);

    if (published.nativeW != 0 && std::isfinite(published.scale) && published.scale > 0.0f)
        return published.scale;

    return config->DlssNrWorkingScale.value_or_default();
}

struct EdgeCompressionLine
{
    enum class Tone { Grey, Green, Amber } tone = Tone::Grey;
    std::string text;
};

static EdgeCompressionLine EdgeCompressionText(const Config* config, const NrCommon& nr)
{
    using DlssNr::Spatial::Status;
    EdgeCompressionLine line;

    if (!nr.enabled)
    {
        line.text = "NR 已关闭。";
        return line;
    }

    const auto published = EdgeCompressionNow(nr);

    switch (published.status)
    {
    case Status::Off:
        line.text = "等待 NR 处理画面。";
        break;
    case Status::Proxy:
        line.text = "驱动代理后端不支持此功能。";
        break;
    case Status::GameFgInput:
        line.tone = EdgeCompressionLine::Tone::Amber;
        line.text = "当前 DLSS-G 或桥接呈现未通过边缘压缩的 GPU 提交顺序检查。普通 NR 继续运行。";
        break;
    case Status::Active:
        line.tone = EdgeCompressionLine::Tone::Green;
        line.text = "已应用";
        break;
    case Status::BadSettings:
        line.tone = EdgeCompressionLine::Tone::Amber;
        line.text = "未应用：布局参数超出范围。请选择布局预设或重置高级值。";
        break;
    case Status::TooSmall:
        line.tone = EdgeCompressionLine::Tone::Amber;
        line.text = "未应用：模型某一方向小于画面的四分之一。请提高模型分辨率或 NR 处理范围。";
        break;
    case Status::NothingToCompress:
        line.tone = EdgeCompressionLine::Tone::Amber;
        line.text = "未应用：处理范围已覆盖完整画面，无需压缩。";
        break;
    case Status::ThinEdge:
        line.tone = EdgeCompressionLine::Tone::Amber;
        line.text = "未应用：边缘不足一个像素。请缩小清晰中央区域或扩大 NR 处理范围。";
        break;
    case Status::TurnedOffResources:
        line.tone = EdgeCompressionLine::Tone::Amber;
        line.text = "自动关闭：无法创建着色器或纹理。NR 继续运行。";
        break;
    case Status::TurnedOffDispatch:
        line.tone = EdgeCompressionLine::Tone::Amber;
        line.text = "自动关闭：GPU 上某个压缩步骤失败。NR 继续运行，更改布局可重试。";
        break;
    case Status::TurnedOffModel:
        line.tone = EdgeCompressionLine::Tone::Amber;
        line.text = "自动关闭：NR 拒绝压缩后的画面。NR 继续运行，更改布局可重试。";
        break;
    }

    // Asked for and nothing published yet is "waiting"; anything published while it is off in the settings is stale.
    if (!config->DlssNrSpatialCompression.value_or_default())
    {
        line.tone = EdgeCompressionLine::Tone::Grey;
        line.text = "关闭。";
    }

    return line;
}

static void EdgeCompressionDrawText(const EdgeCompressionLine& line)
{
    using Tone = EdgeCompressionLine::Tone;
    const ImVec4 colour = line.tone == Tone::Green   ? ImVec4(0.45f, 0.85f, 0.45f, 1.0f)
                          : line.tone == Tone::Amber ? ImVec4(1.0f, 0.85f, 0.3f, 1.0f)
                                                     : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    MenuText::TextWrapped("%s", line.text.c_str());
    ImGui::PopStyleColor();
}

// The "Reuse detail between frames" checkbox and its help, on the multi-frame NR reuse page; the Optical F5Low page shows its
// state and links here. Returns whether it is on.
static bool RenderDetailReuseToggle(Config* config)
{
    bool detailReuse = config->DlssNrDetailReuse.value_or_default();
    if (MenuText::Checkbox("跨帧复用细节（实验功能）", &detailReuse))
        config->DlssNrDetailReuse = detailReuse;
    HelpMarker("隔帧运行完整模型，并用运动信息把上一次的细节移到中间帧，降低开销。运动或新出现的区域可能发生细节跳变。\n建议使用一次处理；不支持超分之前的 NR。可展开调试项微调。");
    return detailReuse;
}

// Scene cuts the game does not flag (shaders/dlssnr/DlssNr_SceneCut.inl), on the NR Options page. The detector runs from
// SceneCut=1, where it only counts; the checkbox is 2, where it also acts. 0 (nothing runs) is set in the ini.
static void RenderSceneCutToggle(Config* config)
{
    if (DlssNr::IsRunningVk())
    {
        MenuText::TextDisabled("补充检测镜头切换：仅支持 D3D12 游戏");
        return;
    }

    const uint32_t setting = config->DlssNrSceneCut.value_or_default();
    bool act = setting >= 2;

    ImGui::BeginDisabled(setting == 0);
    if (MenuText::Checkbox("游戏未报告镜头切换时重置NR###游戏未报告镜头切换时重置 NR（实验功能）", &act))
        config->DlssNrSceneCut = act ? 2u : 1u;
    ImGui::EndDisabled();

    HelpMarker("检测游戏未报告的镜头切换并重置 NR 历史，避免旧场景残留。\n关闭此开关时仍统计切换次数；仅支持 D3D12。");
}

void RenderLowLatencySection(Config* config)
{
    if (!MenuText::TreeNodeEx("低延迟##nativelowlatency", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    using native::lowlatency::CapOwner;
    using native::lowlatency::Decision;
    using native::lowlatency::FrameInput;
    static const char* inputs[] = { "自动", "游戏", "OptiScaler", "关闭" };
    int input = static_cast<int>(config->FramerateLowLatencyInput.value_or_default());
    if (MenuText::Segmented("输入来源##nativeLatency", &input, inputs, IM_ARRAYSIZE(inputs)))
        config->FramerateLowLatencyInput = static_cast<FrameInput>(input);
    HelpMarker("仅 SR 时也可选 OptiScaler：没有游戏标记时，在源帧边界提供标记并请求休眠。游戏已有 Reflex 或其他所有者时让出，不重复等待。");
    FramerateLatencyMenu::RenderOutput(config, static_cast<FrameInput>(input) == FrameInput::Off);
    bool boost = config->DlssNrNativeLowLatencyBoost.value_or_default();
    ImGui::BeginDisabled(static_cast<FrameInput>(input) == FrameInput::Off);
    if (MenuText::Checkbox("NVIDIA Reflex Boost##nativeLatency", &boost))
        config->DlssNrNativeLowLatencyBoost = boost;
    ImGui::EndDisabled();

    const auto status = native::lowlatency::GetStatus();

    // Run with no path yet: the first frame, before the first Reflex call went out
    const char* reason = status.decision == Decision::Run
                             ? (status.path[0] != '\0' ? status.path : "正在启动")
                             : native::lowlatency::DecisionText(status.decision, status.gameReflexFeedsXell,
                                                                status.forceReflexDisabled);

    MenuText::TextWrapped("状态：[%s]：%s", NrOptionsStatusChinese(native::lowlatency::StatusLabel(status.decision)).c_str(), NrOptionsStatusChinese(reason).c_str());
    if (status.decision == Decision::Run && status.path[0])
        MenuText::Text("当前：OptiScaler → %s", status.path);

    if (status.decision == Decision::Run || status.decision == Decision::GameRunsReflex)
    {
        const auto& sample = ReflexMonitor::Read();
        const auto& range = sample.timingData[TimingType::TimeRange];
        const auto& simulation = sample.timingData[TimingType::Simulation];
        const bool hasSourceCpuSimulation = sample.frameId && sample.markerOnly &&
            sample.simulation == ReflexMarkerTiming::Source::FirstSubmit &&
            sample.present == ReflexMarkerTiming::Source::NativeBoundary &&
            range && std::isfinite(range->length) && range->length > 0.0 &&
            simulation && simulation->length > 0.0 && simulation->length <= 1.0;
        const bool english = NextgenUi::English();
        if (const auto latency = ReflexMonitor::DriverLatencyMs(sample))
            MenuText::Text(english ? "Reflex latency: %.1f ms" : "Reflex 耗时：%.1f ms", *latency);
        else if (sample.markerOnly && sample.simulationLatencyMs)
            MenuText::Text(english ? "Simulation to Present (marker estimate): %.1f ms" : "模拟至呈现（标记估算）：%.1f ms",
                           *sample.simulationLatencyMs);
        else if (hasSourceCpuSimulation)
            MenuText::Text(english ? "Source-frame CPU simulation (estimate): %.1f ms" : "源帧 CPU 模拟（估算）：%.1f ms",
                           simulation->length * (range->length / 1000.0));
        else
            MenuText::TextDisabled("延迟：等待同一帧的有效标记");
    }

    // On NVIDIA and AMD XeLL does nothing while XeFG generates no frames (paused, off, exclusive full screen, or
    // fakenvapi's own XeLL with no XeFG)
    if (status.decision == Decision::Run && status.xellIdle)
        MenuText::TextDisabled("此 GPU 上 XeFG 未生成帧时，XeLL 不生效。");

    // Who keeps the frame cap while we run: one wait per frame (NativeLowLatencyRule.h PlanCap)
    if (const float cap = config->FramerateLimit.value_or_default();
        status.decision == Decision::Run && status.path[0] != '\0' && cap > 0.0f)
    {
        MenuText::TextDisabled("帧率上限 %.0f fps：由 %s 控制", cap,
                            status.capOwner == CapOwner::Limiter ? "OptiScaler 限帧器" : status.path);
    }

    // XeFG cannot run without XeLL (Intel), so a card that has real Reflex gets XeLL with it: say what gives Reflex.
    // Read only the GPU data discovered before the menu frame. Do not trigger DXGI/NvAPI discovery from ImGui.
    const auto gpu = IdentifyGpu::getCachedPrimaryGpu();

    if (gpu.vendorId == VendorId::Nvidia && !fakenvapi::isUsingAsMainNvapi() &&
        State::Instance().activeFgOutput == FGOutput::XeFG)
    {
        // DLSS frame generation: RTX 40 (Ada) and later
        const bool dlssFrameGeneration = gpu.nvidiaArchInfo.architecture_id >= NV_GPU_ARCHITECTURE_AD100;
        MenuText::TextWrapped(dlssFrameGeneration ? "XeFG 始终使用 XeLL；NVIDIA Reflex 请搭配 DLSS 或 FSR 插帧。"
                                               : "XeFG 始终使用 XeLL；NVIDIA Reflex 请搭配 FSR 插帧。");
    }
    else if (fakenvapi::isUsingAsMainNvapi() || State::Instance().activeFgOutput == FGOutput::XeFG ||
             status.decision == Decision::ForceReflexDisabled || status.decision == Decision::ForceXell)
    {
        MenuText::TextWrapped("低延迟方案可在 fakenvapi 设置中选择。");
    }

    ImGui::TreePop();
}

// Optical F5Low: NR for a game that makes no upscaler call of its own (the native modes). The mode selector sits at the
// top, then the Advanced settings (depth, flow tuning).
static void RenderF5LowPage(Config* config, const NrCommon& nr)
{
    MenuText::SeparatorText("Optical F5Low（实验功能）");
    MenuText::TextWrapped("在没有调用超分接口的游戏中运行 NR。");
    MenuText::TextWrapped(
        "Optical F5Low 比较前后帧来估计运动，尽量使用游戏深度、保持静止 HUD 并检测镜头切换。NR 使用这些运动信息；第二种模式还运行 OptiScaler 超分和插帧。支持 D3D11、D3D12 和 Vulkan。");

    bool finishedPicture = nr.finishedPicture;
    RenderNativeMode(config, nr.enabled, finishedPicture);

    RenderLowLatencySection(config);

    // Detail reuse on Optical F5Low's motion: shown here because this is where its saving matters most (NR on the whole
    // finished picture). Only its state: the checkbox and its fine-tuning live on the multi-frame NR reuse page.
    MenuText::SeparatorText("降低 NR 开销");
    const bool reuseVk = DetailReuseUnavailableOnVulkan();
    if (reuseVk)
        MenuText::TextWrapped(NextgenUi::English()
            ? "Multi-frame NR reuse: unsupported on Vulkan; saved settings are retained."
            : "多帧 NR 复用：Vulkan 暂未支持；已保存设置保持不变。");
    else if (!config->DlssNrDetailReuse.value_or_default() &&
             !config->DlssNrPresentedTemporalDetail.value_or_default() && !config->DlssNrReconstruction.value_or_default())
        MenuText::TextUnformatted("跨帧复用与细节持续反馈：关闭");
    else
    {
        const auto status = DlssNr::DetailReuseStatus();
        if (!status.why.empty())
            MenuText::TextWrapped("细节历史：%s", NrOptionsStatusChinese(status.why).c_str());
        else if (status.active)
            MenuText::Text("细节历史：已运行（完整 %llu | 复用 %llu%s）", status.full, status.reused,
                        status.holding ? " | 快速运动时暂停" : "");
        else
            MenuText::TextUnformatted("细节历史：等待 NR 输入");
    }
    HelpMarker(reuseVk
        ? (NextgenUi::English() ? "Multi-frame NR reuse is unsupported on Vulkan; its controls are hidden."
                               : "Vulkan 暂不支持多帧 NR 复用；相关控件已隐藏。")
        : "隔帧运行模型，约降低一半 NR 开销；Optical F5Low 会丢弃运动不可靠区域的复用细节。在多帧NR复用页面设置。");
    if (MenuText::SmallButton("前往多帧NR复用##f5lowdetailreuse"))
        MenuPages::RequestPage(MenuPages::Page::NrReuse);

    // Compress screen edges is another way to lighten NR; it works on the finished picture too. Only its state here.
    {
        const bool compress = config->DlssNrSpatialCompression.value_or_default();
        const EdgeCompressionLine line = EdgeCompressionText(config, nr);
        const std::string text = std::string("边缘压缩：") + (compress ? line.text : std::string("关闭"));
        EdgeCompressionDrawText({ compress ? line.tone : EdgeCompressionLine::Tone::Grey, text });
        HelpMarker("降低 NR 处理像素数，保持中央清晰并压缩边缘。节省 GPU 时间，边缘可能稍软。在 NR 全局页面设置。");
        if (MenuText::SmallButton("前往 NR 全局##f5lowcompress"))
            MenuPages::RequestPage(MenuPages::Page::NrStatus);
    }

    // The page is Optical F5Low's own, so every control shows and the section starts open.
    if (MenuText::TreeNodeEx("高级设置##nativeinputadvanced", ImGuiTreeNodeFlags_DefaultOpen))
    {
        bool pictures = config->DlssNrNativeDebugView.value_or_default();

        if (MenuText::Checkbox("显示运动与可信度图##nativedebugview", &pictures))
            config->DlssNrNativeDebugView = pictures;

        if (ImGui::IsItemHovered())
            MenuText::SetTooltip("%s", "在此页显示运动估计与可信度遮罩，有少量 D3D12 GPU 开销。显示深度还需开启选中深度预览并重启。");

        switch (CurrentNativeApi())
        {
        case NativeApi::Dx11:
            GenericDepthDx11::DrawAdvancedUi();
            NativeMotionDx11::DrawAdvancedUi();
            break;
        case NativeApi::Vulkan:
            GenericDepthVk::DrawAdvancedUi();
            NativeMotionVk::DrawAdvancedUi();
            break;
        default:
            GenericDepthDx12::DrawAdvancedUi();
            NativeMotionDx12::DrawAdvancedUi();
            break;
        }

        ImGui::TreePop();
    }
}

static void RenderPassCount(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);
    constexpr unsigned int passLimit = MaxPassCount;

    {
        int passes = (int) std::clamp(config->DlssNrPasses.value_or_default(), 1u,
                                      passLimit);
        const ImVec4 colour = passes <= 1   ? ImVec4(0.35f, 0.88f, 0.38f, 1.0f)
                              : passes == 2 ? ImVec4(0.95f, 0.70f, 0.20f, 1.0f)
                                            : ImVec4(0.92f, 0.30f, 0.25f, 1.0f);

        ImGui::PushStyleColor(ImGuiCol_Text, colour);
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, colour);

        if (MenuText::SliderInt("模型处理次数", &passes, 1, (int) passLimit,
                             passes == 1 ? "%d（正常）" : "%dx 模型开销"))
            config->DlssNrPasses = (uint32_t) std::clamp(passes, 1, (int) passLimit);

        ImGui::PopStyleColor(2);

        // Reset's own label stays plain text -- placed after PopStyleColor so the
        // passes-based warning colour above doesn't tint it too.
        ImGui::SameLine();
        if (MenuText::SmallButton("重置##modelpasses", !NextgenSliderStyle::IsDefault(passes, 1)))
            config->DlssNrPasses = 1u;

        HelpMarker("每个真实帧运行模型的次数。越高效果可能更强，GPU 开销越高。默认 1。");
    }

    ImGui::PopItemWidth();
}

// Feedback belongs to the reuse page; preset application helpers remain available to the product.
static void RenderPassFeedback(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    {
        // Disabled rather than hidden at Passes == 1: the control exists, it just has nothing to
        // do yet (there is no boundary between passes to damp), which is a clearer statement
        // than making it vanish and reappear as Passes changes.
        const bool noBoundary = VisiblePassCount(config) <= 1u;
        ImGui::BeginDisabled(noBoundary || DlssNr::IsRunningVk());
        float feedback = config->DlssNrPassFeedback.value_or_default();
        if (MenuText::SliderFloat("后续处理反馈", &feedback, 0.0f, 1.0f,
                               feedback >= 1.0f ? "%.2f（完整效果）" : "%.2f"))
            config->DlssNrPassFeedback = std::clamp(feedback, 0.0f, 1.0f);
        ImGui::SameLine();
        if (MenuText::SmallButton("重置##passfeedback", !NextgenSliderStyle::IsDefault(feedback, 1.0f)))
            config->DlssNrPassFeedback = 1.0f;
        ImGui::EndDisabled();

        HelpMarker(NextgenUi::English()
            ? "Controls how much of the edit reaches the next model. Native Vulkan passes its model output directly."
            : "控制前一层的修改有多少传给下一层。原生 Vulkan 直接传递模型输出，不使用此设置。");
    }

    ImGui::PopItemWidth();

}

// NR Exposure, drawn at the end of the NR Input page.
static void RenderExposureSection(Config* config, float menuResScale)
{
    MenuText::SeparatorText("NR 曝光");
    MenuText::TextDisabled("HDR 输入设置：调整交给 NR 的亮度范围。");

    {
    // Logarithmic, because the useful range is not linear. A quarter to 240: the low end because
    // a frame the game already tone mapped wants roughly 1, the high end because there is no
    // principled ceiling -- this is a divisor on an open-ended linear buffer, and how far up a
    // given game needs to go is a property of that game's exposure, not of anything we can bound.
    // One tester was still improving at 100. A linear slider over that span would spend nine
    // tenths of its travel on values nobody needs and never reach the ones they do.
    // One dropdown, because there is one answer.
    //
    // This was two checkboxes that could both be on, and every attempt to stop that was a patch
    // on a shape that should not have existed. Greying deadlocked -- each disabled the other, so
    // once both were set the only way out was a button the notice never mentioned. Clearing
    // worked but silently undid a setting somebody had made. Both were ways to stop an illegal
    // state being REACHED; a single choice cannot reach it, because there is only one value to
    // be in.
    //
    // Each option also says whether it can actually do anything in THIS game, in colour, so the
    // choice is made on what is available rather than on what sounds best.
    {
        const bool vk = DlssNr::IsRunningVk();
        const auto ex = vk ? DlssNr::GameExposureStatusVk() : DlssNr::GameExposureStatus();
        const bool haveExposure = HaveGameExposure();

        const float anchorNow = DlssNr::ExposureScan::BestValue();
        const bool haveAnchor = !DlssNr::ExposureScan::Anchors().empty();

        static const char* sourceNames[] = { "手动纸白亮度", "游戏曝光",
                                             "扫描曝光（实验功能）",
                                             "从 HDR 画面自动曝光" };

        int source = (int) config->DlssNrWhitePointSource.value_or_default();

        if (source < 0 || source > 3)
            source = 0;

        if (MenuText::Segmented("白点来源", &source, sourceNames, IM_ARRAYSIZE(sourceNames)))
        {
            config->DlssNrWhitePointSource = (uint32_t) source;

            // Nothing else to set. The scan asks the source whether it is wanted, so choosing
            // it here is the whole of switching it on -- there is no second flag to keep in
            // step, and so no way for the two to disagree.
        }

        HelpMarker("NR 亮度参考的来源。\n手动：纸白亮度。\n游戏曝光：游戏提供的数值。\n扫描曝光：从游戏缓冲区读取，需要校准。\n自动曝光：OptiScaler 自行测量画面。");

        // Availability, in colour, for the option currently chosen. Two lines at most, whichever source.
        if (MenuText::TreeNode("曝光读数##autoexposure"))
        {
            const float exposureSlot = StatusSlotBegin();
            if (source == 1)
            {
                if (!vk && ex.seenFrames == 0)
                    MenuText::TextDisabled("等待画面…");
                else if (!haveExposure)
                    MenuText::TextColored(ImVec4(0.9f, 0.6f, 0.25f, 1.0f),
                                       "游戏未提供曝光，使用手动纸白亮度。");
                else if (ex.exposure > 1e-6f)
                {
                    // Brightness points are keyed by the game's exposure in both scales; the scale only changes what
                    // the Trim multiplies. Both whites are shown so the scale can be chosen by eye.
                    const float anchorKey = DlssNrGameScale::AnchorKey(ex.preExposure, ex.exposure);
                    const auto trimAnchors =
                        DlssNrTrim::Parse(config->DlssNrGameExposureTrimAnchors.value_or_default());
                    const float trim = DlssNrTrim::TrimForKey(
                        anchorKey, config->DlssNrWhitePointTrim.value_or_default(), trimAnchors, false);
                    const bool asIs = config->DlssNrGameExposureScale.value_or_default() == DlssNrGameScale::kAsIs;
                    const float whiteAsIs =
                        DlssNrGameScale::WhiteBase(DlssNrGameScale::kAsIs, ex.preExposure, ex.exposure) * trim;
                    const float whiteWithExposure =
                        DlssNrGameScale::WhiteBase(DlssNrGameScale::kWithExposure, ex.preExposure, ex.exposure) * trim;
                    MenuText::TextColored(
                        ImVec4(0.45f, 0.8f, 0.45f, 1.0f),
                        asIs ? "游戏值 %.2f → NR 亮度 %.2f（原生外观），游戏设置模式为 %.2f%s"
                             : "游戏值 %.2f → NR 亮度 %.2f（游戏设置），原生外观模式为 %.2f%s",
                        ex.exposure, asIs ? whiteAsIs : whiteWithExposure, asIs ? whiteWithExposure : whiteAsIs,
                        ex.offeredNow ? "" : "（保持上次值：本帧缺失）");
                }
                else
                    MenuText::TextDisabled("正在读取曝光…");
            }
            else if (source == 3)
            {
                const auto autoEx = vk ? DlssNr::AutoExposureStatusVk() : DlssNr::AutoExposureStatus();

                if (autoEx.exposure > 1e-8f)
                {
                    const float baseWhitePoint = autoEx.preExposure / autoEx.exposure;
                    const auto trimAnchors =
                        DlssNrTrim::Parse(config->DlssNrAutoExposureTrimAnchors.value_or_default());
                    const float trim = DlssNrTrim::TrimForKey(
                        baseWhitePoint, DlssNr::AutoTrimEffective(*config), trimAnchors, false);
                    // Middle-grey metering, mode 13 in dlssnr.hlsl: exposure = 0.18 / (0.82 * average scene brightness).
                    MenuText::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f),
                                       "场景亮度 %.3f → 模型白点 %.2f",
                                       0.18f / (0.82f * autoEx.exposure), baseWhitePoint * trim);
                    HelpMarker("测量 NR 处理前的画面。模型白点表示被当作纯白的亮度。");
                    MenuText::TextDisabled("自动曝光 %.4f", autoEx.exposure);
                }
                else
                    MenuText::TextDisabled("正在计算自动曝光…");
            }
            else if (source == 2)
            {
                // "Nothing found" and "found several, none of them moving" are different states,
                // and this said the first for both. In GTA V the log carried eight candidates while
                // the panel claimed there were none, which reads as the scan being broken when what
                // it actually needs is for the light to change.
                if (anchorNow <= 0.0f)
                {
                    const unsigned int watching = (unsigned int) DlssNr::ExposureScan::Report().size();

                    if (watching == 0)
                        MenuText::TextColored(ImVec4(0.9f, 0.6f, 0.25f, 1.0f),
                                           "未找到候选曝光。");
                    else
                        MenuText::TextColored(ImVec4(0.9f, 0.6f, 0.25f, 1.0f),
                                           "%u 个候选值；在亮暗区域间移动以测试。",
                                           watching);
                }
                else if (!haveAnchor)
                    MenuText::TextColored(ImVec4(0.9f, 0.6f, 0.25f, 1.0f),
                                       "已找到候选曝光。调整纸白亮度后点击在此锚定。");
                // Once anchored, the scan -> white point readout sits above the sliders below; it is
                // not repeated up here.
            }
            else if (haveExposure)
            {
                MenuText::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f),
                                   "游戏曝光可用。");
            }
            StatusSlotEnd(exposureSlot, 2);
            ImGui::TreePop();
        }
    }






    // A measured suggestion for paper white used to sit here and has been withdrawn.
    //
    // It took the 90th percentile of per-tile peak luminance from the untouched frame, which is a
    // statement about scene content rather than about the buffer's scale. In Nioh 3, where the
    // right answer is about 240, it offered 8 -- because most tiles are shadow and the percentile
    // sits wherever most tiles are. The guard meant to catch that compared each tile against the
    // frame's own brightest, which is scale-free and therefore passes on a black screen: the same
    // relative-threshold mistake the white point meter was removed for, made a second time.
    //
    // A wrong number offered confidently is worse than no number, so nothing is offered. What
    // replaces it has to be a measurement of the game's own exposure rather than of its scenery:
    // the exposure texture where a game supplies one, and otherwise the ratio between the
    // scene-referred buffer and the finished frame, which is that exposure by definition.

    // Two controls, not one control with two meanings.
    //
    // These are different quantities. The manual path wants an absolute divisor on an open-ended
    // linear buffer -- Nioh 3 needs about 240 -- and the exposure path wants a multiplier on a
    // number the game already supplied, where 1 is correct and anything far from it says the read
    // is wrong rather than that somebody prefers it.
    //
    // They used to share one stored value, narrowed to 0.25..4 when the toggle was on. That kept
    // a ruinous value unreachable but left two worse problems: moving the slider in one mode
    // silently destroyed the number found in the other, and there was no way back to "just take
    // the game's answer" short of knowing that the number for it was 1. Separate values fix both.
    // Switching modes is now non-destructive in both directions.
    // The trim belongs to both automatic sources, since both end in "the game's number times a
    // little". Only the manual source gets the absolute slider.
    // One slider per source, each remembering its own number.
    //
    // A trim on the game's exposure and a trim on a buffer the scan found are trims on different
    // things, and a value found against one means nothing against the other. Sharing them meant
    // changing source silently carried a number across, so a picture that had been tuned came
    // back wrong for a reason nothing on screen explained.
    //
    // The scan before it is anchored is the exception, and it has to be: anchoring captures an
    // absolute white point, so there must be an absolute slider to set. Showing a trim there
    // asked people to "set paper white below" next to a control that was not paper white.
    const int wpSource = (int) config->DlssNrWhitePointSource.value_or_default();

    // Which anchor row the paper-white slider edits, or -1 for the live unanchored point. Menu-
    // local and not persisted; the anchor block below sets it when a row is clicked. Declared
    // here because both the slider (this block) and the table (below) read it in the same frame.
    static int selectedAnchor = -1;
    auto anchors = DlssNr::ExposureScan::Anchors();
    if (selectedAnchor >= (int) anchors.size())
        selectedAnchor = -1;

    if (wpSource == 2)
    {
        const bool editingRow = selectedAnchor >= 0 && selectedAnchor < (int) anchors.size();

        // The single scan -> white point readout, above the sliders it explains.
        if (!anchors.empty())
        {
            const float liveScan = DlssNr::ExposureScan::BestValue();

            if (liveScan > 0.0f)
            {
                const float w = DlssNr::ExposureScan::AnchoredWhitePoint(
                    liveScan, config->DlssNrScanInverted.value_or_default(),
                    config->DlssNrScanTrim.value_or_default());

                MenuText::TextColored(ImVec4(0.45f, 0.8f, 0.45f, 1.0f),
                                   "扫描值 %.5f → 白点 %.2f（%u 点%s）", liveScan, w,
                                   (unsigned) anchors.size(), anchors.size() == 1 ? "" : "s");
            }
        }

        // Paper white shows only when there is a point to set: before the first anchor, or when a
        // row is selected to edit. Once points exist and none is selected, the white point is fixed
        // by the anchors and only the trim adjusts the live picture -- so the trim takes the
        // slider's place, the same shape as the game-exposure source.
        const bool showPaperWhite = anchors.empty() || editingRow;

        if (showPaperWhite)
        {
            float pw = editingRow ? anchors[selectedAnchor].white
                                  : config->DlssNrWhitePointScale.value_or_default();

            char lbl[48];
            if (editingRow)
                snprintf(lbl, sizeof(lbl), MenuText::Translate("纸白亮度（编辑第 %d 点）").c_str(), selectedAnchor + 1);
            else
                snprintf(lbl, sizeof(lbl), MenuText::Translate("纸白亮度").c_str());

            if (MenuText::SliderFloat((std::string(lbl) + "###scan-paper-white").c_str(), &pw, 0.25f, 2000.0f, "%.2fx", ImGuiSliderFlags_Logarithmic))
            {
                if (editingRow)
                {
                    DlssNr::ExposureScan::AnchorSetWhite(selectedAnchor, pw);
                    config->DlssNrScanAnchors = DlssNr::ExposureScan::SerializeAnchors();
                }
                else
                    config->DlssNrWhitePointScale = pw;
            }

            HelpMarker("调整选中的校准点或下一个校准点。点击在此锚定可保存当前光照。");
        }

        // The trim multiplies the interpolated result, and in the steady state it is the control
        // that stands in for paper white: adjust it until the picture looks right in the current
        // light, then Anchor bakes that trimmed value into a new point and resets the trim to 1.
        if (!anchors.empty())
        {
            float trim = config->DlssNrScanTrim.value_or_default();

            if (MenuText::SliderFloat("微调（乘以扫描值）", &trim, 0.25f, 4.0f, "%.2fx",
                                   ImGuiSliderFlags_Logarithmic))
                config->DlssNrScanTrim = std::clamp(trim, 0.25f, 4.0f);

            ImGui::SameLine();

            if (MenuText::SmallButton("重置##scantrim", !NextgenSliderStyle::IsDefault(trim, 1.0f)))
                config->DlssNrScanTrim = 1.0f;

            HelpMarker("乘以校准白点。越高 NR 输入越暗，越低越亮。在此锚定会保存并将此值重置为 1。");
        }
    }
    else if (wpSource == 1)
    {
        // Up to 50x under the hood: a game's reported exposure scale can sit well below what the picture wants
        // (Marvel's Spider-Man Remastered with XeSS swapped to DLSS is one), so 4x was too tight. Shown as
        // stops around 1x, which is why the slider runs further towards darker than towards brighter.
        // Index = DlssNrGameScale value: 0 with the game's exposure, 1 as is.
        static const char* scaleNames[] = { "游戏设置", "原生外观" };
        int scale = (int) config->DlssNrGameExposureScale.value_or_default();

        if (scale < 0 || scale > 1)
            scale = 0;

        if (MenuText::Segmented("起始外观##gameexposure", &scale, scaleNames, IM_ARRAYSIZE(scaleNames)))
        {
            config->DlssNrGameExposureScale = (uint32_t) scale;
            // A Trim set on one scale means something else on the other, so the slider starts again at 0 EV.
            config->DlssNrWhitePointTrim = DlssNrExposureCalibrate::kGameExposureNeutralTrim;
        }

        HelpMarker("原生外观：类似内置 NR 的游戏，建议先试。\n游戏设置：使用游戏亮度值；原生外观过暗时可试。\n切换后输入亮度滑块重置为 0。");

        RenderTrimEvSlider(config->DlssNrWhitePointTrim, DlssNrExposureCalibrate::kGameExposureNeutralTrim,
                           DlssNrTrim::Parse(config->DlssNrGameExposureTrimAnchors.value_or_default()).size(),
                           "gameexposure",
                           "模型输入亮度，0 为上方选择的起点。值越高越亮，越低越暗。过亮会丢失高光细节，过暗会丢失阴影细节。");
        RenderTuneForThisScene(1, config->DlssNrWhitePointTrim, DlssNrExposureCalibrate::kGameExposureNeutralTrim,
                               config->DlssNrGameExposureTrimAnchors);
        RenderBrightnessPoints(config->DlssNrGameExposureTrimAnchors, DlssNrExposureCalibrate::kGameExposureNeutralTrim,
                               "gameexposure");
    }
    else if (wpSource == 3)
    {
        // The scale stays centred on a 5x Trim (0 EV), the old default from the PR this came from. The default is
        // +1.5 EV for every game; see DlssNr_AutoTrimDefault.h for the measurements. It is independent of the Game exposure Trim.
        RenderTrimEvSlider(config->DlssNrAutoExposureTrim, DlssNrExposureCalibrate::kNeutralTrim,
                           DlssNrTrim::Parse(config->DlssNrAutoExposureTrimAnchors.value_or_default()).size(),
                           "autoexposure",
                           "模型输入亮度，正值更亮，负值更暗。未调整时默认 +1.5 EV，重置恢复此值。过亮可能截断高光或改变阴影颜色，过暗会隐藏阴影细节。OptiScaler 自行测量 NR 前的线性 HDR 画面，支持 D3D12 和 Vulkan。",
                           DlssNrAutoTrim::kDefaultTrim);

        RenderTuneForThisScene(3, config->DlssNrAutoExposureTrim, DlssNrExposureCalibrate::kNeutralTrim,
                               config->DlssNrAutoExposureTrimAnchors);
        RenderBrightnessPoints(config->DlssNrAutoExposureTrimAnchors, DlssNrExposureCalibrate::kNeutralTrim,
                               "autoexposure");

        // Following the game's own exposure (DlssNr_FollowGame.h): on by default for a known unexposed game
        // (DlssNr_GameDefaults.h). Vulkan follows from the host value, a few frames behind the game.
        {
            const bool followVk = DlssNr::IsRunningVk();
            bool follow = DlssNr::FollowGameOn(*config);

            if (MenuText::Checkbox("跟随游戏曝光", &follow))
                config->DlssNrAutoExposureFollowGame = follow;

            HelpMarker("让自动曝光跟随游戏本身的曝光变化，如过场和淡入淡出。适合曝光应用前的输入，RDR2 默认开启。大多数游戏应关闭，避免重复应用曝光。");

            // Status and Re-learn only while following: off, the checkbox already says so, and a second
            // "calibrate" button next to Tune for this scene read as the same thing.
            if (follow)
            {
                const auto followStatus =
                    followVk ? DlssNr::FollowGameExposureStatusVk() : DlssNr::FollowGameExposureStatus();
                const auto& calibration = DlssNrFollowGame::Instance();
                ImGui::Indent();
                if (MenuText::TreeNode("跟随状态##autoexposure"))
                {
                    const float followSlot = StatusSlotBegin();

                    if (!followStatus.gameExposureSeen)
                        MenuText::TextDisabled("尚不可用：游戏没有提供曝光");
                    else if (!calibration.Locked())
                        MenuText::TextDisabled("正在学习校准…（%u/%u）", calibration.Readings(),
                                            DlssNrFollowGame::kWindow);
                    else
                        MenuText::TextDisabled("相对游戏曝光的校准：%+.2f EV%s", calibration.OffsetEv(),
                                            followStatus.following ? "；跟随中" : "；未跟随");

                    // The calibration eases toward Automatic when the two stay apart (DlssNr_FollowGame.h Track), so a
                    // large disagreement is usually on its way out; say which, wrapped (it ran off the panel before).
                    // The warning shows above the limit and stays until the disagreement is well under it: it changes every
                    // frame, and hovering at the limit made the warning (and everything below it) flicker.
                    static bool disagreementShown = false;
                    const float disagreement = std::fabs(followStatus.disagreementEv);
                    const float limit = DlssNrExposureCalibrate::kFollowDisagreementLimitEv;
                    disagreementShown = disagreement > limit || (disagreementShown && disagreement > 0.75f * limit);

                    if (followStatus.following && calibration.Locked() && calibration.Easing())
                    {
                        ImGui::PushTextWrapPos(0.0f);
                        MenuText::TextDisabled("正在向自动曝光自身测量值平滑校准（相差 %+.1f EV）。",
                                            followStatus.disagreementEv);
                        ImGui::PopTextWrapPos();
                    }
                    else if (disagreementShown)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, NextgenUi::ReadableTextColor(ImVec4(0.9f, 0.6f, 0.25f, 1.0f)));
                        // Easing is off in a game whose own exposure moves (DlssNr_FollowGame.h): then only Re-learn.
                        if (calibration.GameMoves())
                            MenuText::TextWrapped("与自动曝光测量值相差 %+.1f EV。画面过亮或过暗时，请在正常场景重新学习。",
                                               followStatus.disagreementEv);
                        else
                            MenuText::TextWrapped("与自动曝光测量值相差 %+.1f EV。持续偏差时会自行恢复，也可在正常场景重新学习。",
                                               followStatus.disagreementEv);
                        ImGui::PopStyleColor();
                    }

                    StatusSlotEnd(followSlot, 4);
                    ImGui::TreePop();
                }

                // Learns the calibration again from scratch.
                if (MenuText::SmallButton("重新学习##autoexposure"))
                {
                    DlssNrFollowGame::Instance().Reset();
                    LOG_INFO("DLSS-NR automatic exposure: re-learning the calibration against the game's exposure");
                }

                HelpMarker("重新学习自动曝光与游戏曝光的关系，约需 2 秒。请在正常日光场景进行，避免使用过场画面。");
                ImGui::Unindent();
            }
        }

        static const char* const meterNames[] = { "平均", "百分位（对数）" };
        int meter = std::min<int>((int) config->DlssNrAutoExposureMeter.value_or_default(), 1);

        if (MenuText::Segmented("测光方式", &meter, meterNames, IM_ARRAYSIZE(meterNames)))
            config->DlssNrAutoExposureMeter = (uint32_t) meter;

        HelpMarker("场景亮度的测量方式。\n平均：测量全画面并降低亮区权重。\n百分位：取中间亮度范围，减少灯光和天空影响。\n切换后请重新检查模型输入亮度。");

        if (meter == (int) DlssNrExposureMeter::kPercentile)
        {
            float low = config->DlssNrAutoExposureMeterLowPercent.value_or_default();
            float high = config->DlssNrAutoExposureMeterHighPercent.value_or_default();

            if (MenuText::SliderFloat("忽略最暗区域", &low, 0.0f, 50.0f, "%.0f%%"))
                config->DlssNrAutoExposureMeterLowPercent = std::clamp(low, 0.0f, 50.0f);

            HelpMarker("排除画面最暗部分的比例。越高忽略阴影越多，默认 10%。");

            if (MenuText::SliderFloat("忽略最亮区域", &high, 50.0f, 100.0f, "%.0f%%"))
                config->DlssNrAutoExposureMeterHighPercent = std::clamp(high, 50.0f, 100.0f);

            HelpMarker("排除高于该亮度的读数。越低忽略高光越多，默认 90%。");
        }
        else
        {
            float protection = config->DlssNrAutoExposureShadowProtection.value_or_default();
            if (MenuText::SliderFloat("降低高光权重", &protection, 0.0f, 100.0f, "%.0f%%"))
                config->DlssNrAutoExposureShadowProtection = std::clamp(protection, 0.0f, 100.0f);

            HelpMarker("避免天空、灯光和反射导致其余画面变暗。越高高光权重越低；0% 时同等计权。");
        }

        // DlssNr_ExposureAdapt.h: a pass of its own on D3D12 and Vulkan.
        float adaptBrighter = DlssNrExposureAdapt::Seconds(
            config->DlssNrAutoExposureAdaptBrighterSeconds.value_or_default(), DlssNrExposureAdapt::kDefaultBrighterSeconds);
        float adaptDarker = DlssNrExposureAdapt::Seconds(config->DlssNrAutoExposureAdaptDarkerSeconds.value_or_default());

        if (MenuText::SliderFloat("适应变亮的速度", &adaptBrighter, 0.0f, DlssNrExposureAdapt::kMaxSeconds,
                               adaptBrighter > 0.0f ? "%.2f s" : "关闭"))
            config->DlssNrAutoExposureAdaptBrighterSeconds =
                DlssNrExposureAdapt::Seconds(adaptBrighter, DlssNrExposureAdapt::kDefaultBrighterSeconds);

        HelpMarker("跟随场景变亮的速度。越高越慢越稳定，越低越快；关闭为立即变化。跟随游戏曝光时不使用。");

        if (MenuText::SliderFloat("适应变暗的速度", &adaptDarker, 0.0f, DlssNrExposureAdapt::kMaxSeconds,
                               adaptDarker > 0.0f ? "%.2f s" : "关闭"))
            config->DlssNrAutoExposureAdaptDarkerSeconds = DlssNrExposureAdapt::Seconds(adaptDarker);

        HelpMarker("跟随场景变暗的速度。默认较慢，避免短暂闪光令画面长时间变暗。");
    }
    else
    {
        // Logarithmic, because the useful range is not linear. A quarter to 2000: the low end
        // because a frame the game already tone mapped wants roughly 1, the high end because
        // there is no principled ceiling -- this is a divisor on an open-ended linear buffer, and
        // how far up a given game needs to go is a property of that game's exposure rather than
        // of anything that can be bounded here. One tester was still improving at 100.
        float wpScale = config->DlssNrWhitePointScale.value_or_default();

        if (MenuText::SliderFloat("纸白亮度", &wpScale, 0.25f, 2000.0f, "%.2fx",
                               ImGuiSliderFlags_Logarithmic))
            config->DlssNrWhitePointScale = wpScale;

        ImGui::SameLine();
        if (MenuText::SmallButton("重置##paperwhite", !NextgenSliderStyle::IsDefault(wpScale, 1.0f)))
            config->DlssNrWhitePointScale = 1.0f;

    HelpMarker("NR 输入的亮度参考。越高输入越暗，越低越亮。细节丢失或偏色时可调整。");
    }

    // Highlight guard, directly under the white point / trim -- it bounds the model's edit and
    // belongs with the exposure controls it works alongside.
    float maxRatio = config->DlssNrMaxRatio.value_or_default();
    if (MenuText::SliderFloat("高光保护", &maxRatio, 1.0f, MaxHighlightGuard, "%.1fx"))
        config->DlssNrMaxRatio = maxRatio;

    ImGui::SameLine();
    if (MenuText::SmallButton("重置##guard", !NextgenSliderStyle::IsDefault(maxRatio, 2.0f)))
        config->DlssNrMaxRatio = 2.0f;

    HelpMarker("限制 NR 将单个像素变亮的幅度。越低高光变化越少；替换模式中也限制变暗幅度。");

    // Directly under the white point, because that is the number it moves and the number the
    // anchor captures. It used to sit under Inspect, a whole section away from the slider it
    // reads, which left "Anchor here" looking like a control for something else entirely.
    {
        // No checkbox here any more.
        //
        // The dropdown above says whether the scan is the white point's source, and that is
        // the only reason anybody using this would want it running. A second control could
        // only agree with the dropdown or contradict it, and both were on offer: it began as
        // a redundant question and became a way to switch off the thing the chosen source
        // depended on.
        //
        // The ini key survives as a developer override for the one case a user has no reason
        // to want -- running the scan in a game that supplies a REAL exposure, so the log can
        // compare the two. That is validation, and validation does not need a widget.
        //
        // Worth keeping written down, since the panel no longer says it: the scan matches
        // buffers by SHAPE, and shape is a weak filter. In GTA V -- a game that supplies a
        // real exposure, so the right answer sat visible beside it -- the best candidate was
        // a 1x1 R32_FLOAT that climbed in a straight line for seventeen minutes while the
        // true exposure held still. Their ratio moved 14x. That is an accumulator, not an
        // eye adaptation.

            // Only where it means something. The lamp reads the scan, so offering it beside a
            // white point that comes from the game's own exposure is offering a control that
            // cannot light up.
            bool meter = config->DlssNrScanMeter.value_or_default();

            if (config->DlssNrWhitePointSource.value_or_default() == 2 &&
                MenuText::Checkbox("显示曝光仪表", &meter))
                config->DlssNrScanMeter = meter;

            HelpMarker("显示扫描曝光与颜色指示，仅用于观察。");

        // Shown when the scan is actually running, whichever way it got switched on.
        if (DlssNr::ExposureScan::Scanning())
        {
            // Anchoring: one press, then it never needs touching again.
            //
            // The absolute white point cannot come out of a buffer whose units are unknown.
            // Every value AFTER the first can: only the ratio against the anchor is used, so
            // whatever the number means, it cancels. That is why this is a button and not a
            // measurement -- the one thing a person can supply that no amount of cleverness
            // can is "this looks right to me".
            int which = 0;
            float low = 0.0f, high = 0.0f;
            const float live = DlssNr::ExposureScan::BestValue(&which, &low, &high);

            const bool isSource = config->DlssNrWhitePointSource.value_or_default() == 2;

            // Anchor captures (currentScan, currentPaperWhite) and ADDS a row -- it does not
            // replace. One row is the old single-anchor ratio law; add a second in different
            // light and the white point is interpolated between the points, so it holds across
            // the whole range instead of only near one anchor. Greyed unless the scan is the
            // chosen source and it currently has a value to capture.
            ImGui::BeginDisabled(live <= 0.0f || !isSource);

            if (MenuText::Button("在此锚定"))
            {
                // What to capture. Before the first point, the paper white above (an absolute value
                // with the wide range a fresh game needs). After that, the EFFECTIVE white point the
                // picture is showing right now -- the interpolated value times the Trim the user just
                // dialed in -- so a second point in different light captures the trimmed look, not a
                // frozen paper white (which would make two equal whites and a flat, non-tracking
                // curve). The trim is reset afterwards: the new point, which the picture now passes
                // through exactly, must not be multiplied by it a second time.
                const float captureWhite =
                    anchors.empty()
                        ? std::max(0.01f, config->DlssNrWhitePointScale.value_or_default())
                        : std::max(0.01f, DlssNr::ExposureScan::AnchoredWhitePoint(
                                              live, config->DlssNrScanInverted.value_or_default(),
                                              config->DlssNrScanTrim.value_or_default()));

                if (DlssNr::ExposureScan::AnchorAdd(live, captureWhite))
                {
                    config->DlssNrScanAnchors = DlssNr::ExposureScan::SerializeAnchors();
                    config->DlssNrScanTrim = 1.0f;
                    selectedAnchor = -1;
                }
            }

            ImGui::EndDisabled();

            HelpMarker("将当前曝光和白点保存为校准点，最多 8 个。首个点调整纸白亮度，后续点调整微调值。");

            if (!isSource)
                MenuText::TextDisabled("当前白点来源不是扫描曝光。");

            if (!anchors.empty())
            {
                // The row nearest the live scan value (in log space) is the one driving the
                // picture right now; mark it so the user can see which calibration is in effect.
                int active = 0;
                float bestDist = 1e30f;
                const float liveLog = std::log(std::max(live, 1e-6f));

                for (size_t i = 0; i < anchors.size(); ++i)
                {
                    const float d =
                        std::fabs(std::log(std::max(anchors[i].scan, 1e-6f)) - liveLog);
                    if (d < bestDist)
                    {
                        bestDist = d;
                        active = (int) i;
                    }
                }

                for (size_t i = 0; i < anchors.size(); ++i)
                {
                    ImGui::PushID((int) i);

                    // Delete first, so its click is never swallowed by the row-wide Selectable.
                    if (MenuText::SmallButton("x"))
                    {
                        DlssNr::ExposureScan::AnchorRemove((int) i);
                        config->DlssNrScanAnchors = DlssNr::ExposureScan::SerializeAnchors();
                        if (selectedAnchor == (int) i)
                            selectedAnchor = -1;
                        else if (selectedAnchor > (int) i)
                            --selectedAnchor;
                        ImGui::PopID();
                        continue;
                    }

                    ImGui::SameLine();

                    const bool sel = (int) i == selectedAnchor;
                    char row[96];
                    snprintf(row, sizeof(row), MenuText::Translate("%s 扫描值 %.4f → 白点 %.2f%s").c_str(),
                             ((int) i == active && isSource) ? ">" : "  ", anchors[i].scan,
                             anchors[i].white, sel ? "[正在编辑]" : "");

                    // Click selects the row (slider edits it); click again deselects (slider
                    // returns to the live unanchored point).
                    if (MenuText::Selectable((std::string(row) + "###scan-anchor").c_str(), sel))
                        selectedAnchor = sel ? -1 : (int) i;

                    ImGui::PopID();
                }

                MenuText::TextDisabled("点击一行选中编辑，再次点击取消选择。> 表示当前激活点。");
            }

            // The direction flag only means anything with a single point; with two or more the
            // direction the white point moves is already fixed by the data.
            if (anchors.size() == 1)
            {
                bool inverted = config->DlssNrScanInverted.value_or_default();
                if (MenuText::Checkbox("反转曝光跟踪", &inverted))
                    config->DlssNrScanInverted = inverted;

                HelpMarker("反转扫描曝光对白点的影响方向，仅在只有一个校准点时可用。");
            }

            // The scan -> white point readout is shown above the sliders now, not here.

            // Everything below is read-out rather than control: what the scan is looking at and
            // how to tell whether it found the right thing. Folded away because the two decisions
            // that matter -- anchor, and which way the number runs -- are above it.
            if (MenuText::TreeNode("高级设置"))
            {

                const auto found = DlssNr::ExposureScan::Report();
                const char* why = DlssNr::ExposureScan::Status();

                if (found.empty())
                {
                    MenuText::TextDisabled("%s", why != nullptr && why[0] != 0
                                                  ? why
                                                  : "未找到候选曝光。");
                }
                else
                {
                    for (size_t i = 0; i < found.size(); ++i)
                    {
                        const auto& c = found[i];

                        if (c.reads == 0)
                        {
                            MenuText::TextDisabled("%zu. %s —— 尚未读取", i + 1, c.shape.c_str());
                            continue;
                        }

                        // Moving is the whole signal, so it is the thing that is coloured.
                        MenuText::TextColored(c.moves ? ImVec4(0.45f, 0.8f, 0.45f, 1.0f)
                                                   : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                                           "%zu. %s = %.5f（范围 %.5f..%.5f）%s", i + 1,
                                           c.shape.c_str(), c.latest, c.lowest, c.highest,
                                           c.moves ? "有变化" : "尚无变化");
                    }

                    MenuText::TextDisabled("在明亮和昏暗区域间移动，检查曝光跟踪。");
                    MenuText::TextDisabled("只增长的数值可能是计数器。");
                }

                ImGui::TreePop();
            }
        }
    }


    }
}

// NR Options.
static void RenderSharedDlssUpsampling(Config* config, const NrCommon& nr)
{
    const bool finishedPicture = nr.finishedPicture;

    ImGui::BeginDisabled(false);
    bool beforeSr = !nr.sourceOutput && (config->DlssNrRunBeforeSr.value_or_default() ||
                    (finishedPicture && config->DlssNrDeferredDlss.value_or_default()));
    const auto activeFeature = State::Instance().currentFeature;
    const bool rayReconstruction = activeFeature && activeFeature->GetUpscalerType() == Upscaler::DLSSD;
    // Nested under Finished Picture: a second, independent axis (generate the changes at the
    // smaller pre-SR size vs. at the finished picture's own size), not a fourth top-level
    // placement -- progressive disclosure, same as every other mode-gated control in this file.
    if (finishedPicture)
    {
        if (MenuText::Checkbox("在超分辨率之前运行模型", &beforeSr))
        {
            GameRouting::ClearLegacyGenshinScene(*config, NrPlacementGame());
            config->DlssNrRunBeforeSr = beforeSr;
            config->DlssNrDeferredDlss = false;
        }
        HelpMarker("先在超分前的小图上计算模型效果，再随 DLSS 放大并应用到最终画面。实验功能，颜色可能不同；需要 DLSS 超分，不支持光线重建。");
    }

    bool deferredDlss = config->DlssNrDeferredDlss.value_or_default();
    if (!finishedPicture)
    {
        if (MenuText::Checkbox("超分前计算、超分后应用（DLSS）", &deferredDlss))
        {
            GameRouting::ClearLegacyGenshinScene(*config, NrPlacementGame());
            config->DlssNrDeferredDlss = deferredDlss;
        }
        HelpMarker("在小图计算 NR 修改，用 DLSS 放大并在超分后应用。实验功能，可能闪烁且开销较高；需要 D3D12 DLSS，不支持光线重建。关闭冻结帧、对比和调试视图。");
        if (deferredDlss && rayReconstruction)
            MenuText::TextWrapped("光线重建不支持先计算后应用；由超分前应用选项控制 NR 位置。");
        else if (deferredDlss)
            MenuText::TextWrapped("残差 DLSS：%s", NrOptionsStatusChinese(DlssNr::DeferredDlssStatus()).c_str());
    }
    else if (beforeSr)
        MenuText::TextWrapped("超分前修改：%s", NrOptionsStatusChinese(DlssNr::DeferredDlssStatus()).c_str());
    ImGui::EndDisabled();

}

static void RenderPlacementControl(Config* config, const NrCommon& nr)
{
    using GameRouting::NrPlacement;
    const auto game = NrPlacementGame();
    const bool sourceOutputGame = game == GameRouting::Identity::Genshin;
    const bool taaSourceOnly = DlssNr::TaaSourceOutputOnly();
    auto selected = DlssNr::SelectedPlacement();
    const bool deferred = config->DlssNrDeferredDlss.ObservedValue();
    const bool finishedPicture = config->DlssNrFinishedPicture.ObservedValue();
    const auto activeFeature = State::Instance().currentFeature;
    const bool rayReconstruction = activeFeature && activeFeature->GetUpscalerType() == Upscaler::DLSSD;
    const bool deferredActive = selected != NrPlacement::SourceOutput && !finishedPicture && deferred && !rayReconstruction;

    const char* placementNames[] = { "超分辨率之后", "超分辨率之前", "最终画面（呈现模式）", "场景超分输出",
                                     "旧版场景重构（B0，超分输出/HUD之前）" };
    const bool legacySelected = selected == NrPlacement::SourceOutput &&
        GameRouting::UseLegacyGenshinScene(*config, game, taaSourceOnly);
    int placement = static_cast<int>(legacySelected ? NrPlacement::LegacyGenshinScene : selected);
    const int placementCount = taaSourceOnly ? static_cast<int>(NrPlacement::SourceOutput) + 1 :
        sourceOutputGame ? IM_ARRAYSIZE(placementNames) : static_cast<int>(NrPlacement::FinishedPicture) + 1;
    ImGui::BeginDisabled(deferredActive || taaSourceOnly);
    const bool placementChanged = sourceOutputGame ?
        MenuText::Combo("NR 处理位置", &placement, placementNames, placementCount) :
        MenuText::Segmented("NR 处理位置", &placement, placementNames, placementCount);
    ImGui::EndDisabled();
    if (placementChanged && !taaSourceOnly)
    {
        GameRouting::SetNrPlacement(*config, game, static_cast<NrPlacement>(placement));
        selected = DlssNr::SelectedPlacement();
        RetryNr();
    }

    HelpMarker(sourceOutputGame ?
        "最终画面：处理游戏后期效果后的真实源帧，在插帧前运行。\n场景超分输出：在成功超分的同一次提交中处理 NR；游戏随后继续绘制后处理和 HUD，呈现与插帧不再重复运行模型。\n超分之前与普通超分之后保留各自的输入契约。\n模型分辨率、层数和效果独立设置。" :
        "NR 的处理位置。\n超分辨率之后：处理超分后的画面。\n超分辨率之前：处理较小输入，开销较低。\n最终画面：处理游戏后期效果后的画面，在插帧前运行。\n模型分辨率是独立设置；切换入口不调整模型尺寸、层数或效果。\n启用光线重建时，NR 总是在其后运行。");

    if (taaSourceOnly)
        MenuText::TextWrapped(NextgenUi::English()
            ? "The current TAA bridge only supports Scene SR Output. The saved NR placement remains unchanged."
            : "当前 TAA 桥接只支持场景超分输出；已保存的 NR 位置保持不变。");
    else if (legacySelected)
        MenuText::TextWrapped("B0 处理 HUD 合成前的超分输出，不是呈现 NR。它需要开启 NR 和重构，且输入为线性 HDR 或使用空间压缩；缺少可信场景引导时保留本帧结果。不会改动 Look。");
    if (selected == NrPlacement::SourceOutput && nr.enabled && DlssNr::IsRunning())
    {
        const auto st = FinishedPictureMenuStatus();
        if (!st.empty())
            MenuText::TextDisabled("%s", NrOptionsStatusChinese(st).c_str());
    }
    else if (selected == NrPlacement::FinishedPicture && nr.enabled)
    {
        const auto feature = State::Instance().currentFeature;
        const bool bridge = feature && feature->Api() == API::DX11 && feature->IsWithDx12() &&
                            State::Instance().swapchainInteropApi == SwapchainInteropApi::Dx11wDx12;

        if (feature && !bridge && (feature->Api() != API::DX12 || feature->IsWithDx12()))
            MenuText::TextWrapped("此选项需要原生 DirectX 12 或 DX11→DX12 桥接。");
        else if (DlssNr::IsRunning())
        {
            const auto st = FinishedPictureMenuStatus();
            if (!st.empty())
                MenuText::TextDisabled("%s", NrOptionsStatusChinese(st).c_str());
        }
    }
}

static void RenderModelPrecision(Config* config, const NrCommon& nr)
{
    int choice = config->DlssNrPrecision.value_or_default() == 4 ? 1 : 0;
    constexpr const char* precisions[] = { "NVIDIA 原版（FP8）", "实验混合精度（FP8+NVFP4）" };
    if (MenuText::Segmented("模型精度", &choice, precisions, IM_ARRAYSIZE(precisions)))
        config->DlssNrPrecision = choice == 1 ? 4u : 0u;
    HelpMarker("NVIDIA：原版 FP8 模型，默认选项。\nFP8+NVFP4：面向 RTX 50 的实验混合精度模型，输出可能稍有不同；仅支持 D3D12。");
    if (choice == 0)
        return;
    if (nr.vulkan)
        MenuText::TextDisabled("混合精度：仅支持 D3D12，Vulkan 不应用");
    else
        MenuText::TextDisabled(nr.enabled && DlssNrNative::IsActive() ? "混合精度：运行中" : "混合精度：未运行");
}

static void RenderOptionsPage(Config* config, float menuResScale, const NrCommon& nr)
{
    const bool sourceOutput = nr.sourceOutput;

    ImGui::PushItemWidth(220.0f * menuResScale);
    // Experimental proxy-curve composition mode (moved from Output page into Advanced options).
    {
        const uint32_t reversibleValue = config->DlssNrReversibleMode.value_or_default();
        const int reversible = DlssNrProxyCurve::Valid(reversibleValue) ? (int) reversibleValue : 0;
        static const char* reversibleNames[] = { "关闭（柔和高光）",          "可逆曲线＋合成",
                                                 "可逆曲线＋替换", "均衡曲线＋合成",
                                                 "均衡曲线＋替换",   "HLG 曲线＋合成",
                                                 "PQ 曲线＋合成",        "线性＋合成" };
        static_assert(IM_ARRAYSIZE(reversibleNames) == DlssNrProxyCurve::kCount, "one name per proxy curve");
        if (MenuText::BeginCombo("最终画面合成（实验功能）", reversibleNames[reversible]))
        {
            for (int i = 0; i < (int) DlssNrProxyCurve::kPickable; ++i)
            {
                const bool selected = i == reversible;
                if (MenuText::Selectable(reversibleNames[i], selected))
                    config->DlssNrReversibleMode = (uint32_t) i;
                if (selected)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        HelpMarker("实验性色域/高光合成模式。默认关闭（柔和高光）。");
    }
    ImGui::PopItemWidth();

    // Placement and deferred DLSS application are Global controls, independent of layer editors.
    if (!sourceOutput) RenderSharedDlssUpsampling(config, nr);

    const bool starRailProfile = config->IsStarRailInputProfile();
    if (starRailProfile)
        MenuText::TextDisabled("Star Rail 输入配置：三项首次默认开启，修改保存到 SR_input");
    bool invertMotionY = starRailProfile ? config->StarRailInputMotionY() : config->DlssNrMotionYInverted.value_or_default();
    if (MenuText::Checkbox("NR运动向量Y反向###NR 运动向量 Y 反向（方向修正）", &invertMotionY))
    {
        if (starRailProfile)
            config->SetStarRailInputMotionY(invertMotionY);
        else
            config->DlssNrMotionYInverted = invertMotionY;
    }
    HelpMarker("仅将 NR 使用的运动向量 Y 分量反号，供方向约定相反的游戏测试。不是把整张运动纹理上下翻转，也不会改变游戏插帧。默认关闭；不能仅凭细节跳变判断需要开启。当前原生呈现路径会暂停未验证此映射采样相位的跨帧复用，完整 NR 模型仍可运行。");
    if (!DlssNr::IsRunningVk())
    {
        bool depthFlip = starRailProfile ? config->StarRailInputDepthFlipY() : config->DlssNrDepthTextureFlipY.value_or_default();
        bool motionFlip = starRailProfile ? config->StarRailInputMotionFlipY() : config->DlssNrMotionTextureFlipY.value_or_default();
        if (MenuText::Checkbox("NR深度上下翻转###NR 深度纹理上下翻转（实际输入）", &depthFlip))
        {
            if (starRailProfile)
                config->SetStarRailInputDepthFlipY(depthFlip);
            else
                config->DlssNrDepthTextureFlipY = depthFlip;
        }
        if (MenuText::Checkbox("NR运动上下翻转###NR 运动纹理上下翻转（实际输入）", &motionFlip))
        {
            if (starRailProfile)
                config->SetStarRailInputMotionFlipY(motionFlip);
            else
                config->DlssNrMotionTextureFlipY = motionFlip;
        }
        HelpMarker("在有效区域内翻转实际 NR 输入的纹理行，供深度或运动图与当前画面上下相反时使用。独立于向量 Y 分量反号、倒置 Z、仅预览翻转；不改变颜色或历史画面的方向。切换实际映射仅清空一次 NR 历史。当前原生呈现路径会暂停未验证运动翻转采样相位的跨帧复用；深度翻转是独立选项。默认关闭。D3D12 路径专用。");

        int jitterCancelMode = static_cast<int>(std::min(config->DlssNrMotionJitterCancelMode.value_or_default(), 2u));
        const char* jitterCancelLabels[] = {
            NextgenUi::English() ? "Auto" : "自动",
            NextgenUi::English() ? "Off" : "关闭",
            NextgenUi::English() ? "Inverted" : "反号"
        };
        if (MenuText::Segmented(NextgenUi::English() ? "Jitter MV cancellation" : "Jitter MV 抵消",
                                &jitterCancelMode, jitterCancelLabels, IM_ARRAYSIZE(jitterCancelLabels)))
            config->DlssNrMotionJitterCancelMode = static_cast<uint32_t>(std::clamp(jitterCancelMode, 0, 2));
        HelpMarker(NextgenUi::English()
            ? "Controls frame-to-frame jitter delta cancellation when MVJittered is declared. Try Off or Inverted if static surfaces show micro-jitter or sharp reprojection shimmer."
            : "仅对声明了 MVJittered 的游戏生效。若静止画面出现微抖动或「锐利重投影」全屏闪烁，可切换为关闭或反号以排查。");

        int modelMvScaleMode = static_cast<int>(std::min(config->DlssNrModelMvScaleMode.value_or_default(), 1u));
        const char* mvScaleLabels[] = {
            "MVecSubrect (默认)",
            "ModelSize (工作分辨率)"
        };
        if (MenuText::Segmented(NextgenUi::English() ? "Non-spatial MVecScale units" : "非压缩 MVecScale 单位",
                                &modelMvScaleMode, mvScaleLabels, IM_ARRAYSIZE(mvScaleLabels)))
            config->DlssNrModelMvScaleMode = static_cast<uint32_t>(std::clamp(modelMvScaleMode, 0, 1));
        HelpMarker(NextgenUi::English()
            ? "Used only when Edge Compression is off: compare whether nvngx_dlssnr interprets MVecScale in MVecSubrect or Model working resolution pixels."
            : "仅在关闭边缘压缩时生效：切换 nvngx_dlssnr 接收的 MVecScale 是按运动子矩形还是模型工作尺寸解释，用于排查移动过程整屏发白。");
    }
    RenderSceneCutToggle(config);
    // Keep failure details in the log without displaying changing kernel counters in the menu.
    auto hybridStatus = DlssNrNative::Status();
    hybridStatus = hybridStatus.substr(0, hybridStatus.find(" |"));
    static std::string lastHybridWarning;
    if (hybridStatus.rfind("Restart required:", 0) == 0 || hybridStatus.find("fallback") != std::string::npos)
    {
        if (hybridStatus != lastHybridWarning)
            LOG_WARN("Hybrid: {}", hybridStatus);
        lastHybridWarning = hybridStatus;
    }
    else
        lastHybridWarning.clear();

    bool applyModel = config->DlssNrApplyModel.value_or_default();
    if (MenuText::Checkbox("应用模型效果", &applyModel))
        config->DlssNrApplyModel = applyModel;

    HelpMarker("显示或隐藏 NR 对画面的修改。取消勾选后模型仍会运行，便于对比。\n要停止计算开销，请关闭“启用神经渲染”。");


    ImGui::Spacing();
}

// A 3D LUT (.cube) graded onto the NR input image before the model sees it (dlssnr-lut-apply epic,
// Story 4). Scanned from the LUTs folder inside the OptiScaler folder; LutFile also accepts any path typed
// into the ini directly, so the combo's preview shows the current selection's filename even when it
// is not one of the scanned entries.
// Cross-frame NR reuse controls retain their exact configuration fields and backend gates.
static void RenderReusePage(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);
    MenuText::SeparatorText(NextgenUi::English() ? "Multi-frame NR reuse" : "多帧NR复用");
    RenderPassFeedback(config, menuResScale);
    if (DetailReuseUnavailableOnVulkan())
    {
        MenuText::TextWrapped(NextgenUi::English()
            ? "Multi-frame NR reuse is not supported on Vulkan in this round. Its controls are hidden; saved settings are retained."
            : "Vulkan 本轮暂不支持多帧 NR 复用。相关控件已隐藏；已保存设置保持不变。");
        MenuText::TextWrapped(NextgenUi::English()
            ? "Basic NR and the existing global Look remain available where supported."
            : "基础 NR 与原有全局 Look 仍按现有能力提供。");
        ImGui::PopItemWidth();
        return;
    }
    bool reconstruction = config->DlssNrReconstruction.value_or_default();
    if (MenuText::Checkbox("NR重构(实验性)", &reconstruction))
        config->DlssNrReconstruction = reconstruction;
    HelpMarker(NextgenUi::English()
        ? "Unified spatiotemporal NR residual reconstruction at NR model working resolution using NR's own depth and motion vectors (no optical flow). Suppresses NR generative noise, detail jumping, and broad lighting flicker while preserving sharp game edges and HUD."
        : "在 NR 模型工作分辨率下直接复用 NR 自身的深度和运动矢量进行时空残差重构（不运行光流），抑制 NR 噪点式生成、细节跳变和大尺度光照闪烁，同时保持游戏原画锐度与界面清晰。");
    if (reconstruction)
    {
        float amount = config->DlssNrReconstructionStrength.value_or_default();
        if (MenuText::SliderFloat("重构强度", &amount, 0.0f, 1.0f, "%.2f"))
            config->DlssNrReconstructionStrength = amount;
        int history = static_cast<int>(config->DlssNrReconstructionHistoryMs.value_or_default());
        if (MenuText::SliderInt("重构历史（毫秒）", &history, 16, 250, "%d ms"))
            config->DlssNrReconstructionHistoryMs = static_cast<uint32_t>(history);
        HelpMarker(NextgenUi::English()
            ? "Temporal stabilization window for NR detail edits; flat surfaces use up to 2.5x this window to suppress broad illumination flicker, with dual-history anti-lag."
            : "NR 细节时域稳定窗口；大面积平坦光照自动扩展至 2.5 倍时长以消除大尺度闪烁，并通过双历史防拖影快速响应真实光照变化。");
        GuideDiagnosticsMenu::RenderHistoryThresholds(*config, true);
        RenderV2RejectionControls();
        if (MenuText::TreeNode("重构高级参数"))
        {
            float spatial = config->DlssNrReconstructionSpatial.value_or_default();
            if (MenuText::SliderFloat("空间降噪", &spatial, 0.0f, 1.0f, "%.2f"))
                config->DlssNrReconstructionSpatial = spatial;
            HelpMarker(NextgenUi::English()
                ? "Variance-guided edge-aware A-Trous spatial residual filter strength. Suppresses NR generative speckles and disocclusion noise without blurring game edges or stable detail."
                : "方差引导保边 A-Trous 空间残差降噪强度：重点消除 NR 噪点式生成与新露区域噪点，不模糊游戏原画边缘或已稳定的细节。");
            float response = config->DlssNrReconstructionResponse.value_or_default();
            if (MenuText::SliderFloat("变化响应", &response, 0.0f, 1.0f, "%.2f"))
                config->DlssNrReconstructionResponse = response;
            HelpMarker(NextgenUi::English()
                ? "Dual-history anti-lag sensitivity. Higher values adapt faster to genuine scene/lighting changes; lower values lock down detail jumping more aggressively."
                : "双历史防拖影灵敏度：值越高，真实光影变化响应越快；值越低，对 NR 细节跳变的锁稳力度越强。");
            ImGui::TreePop();
        }
        const auto v2 = DlssNr::ReconstructV2Status();
        const auto gpu = DlssNr::ReadReconstructionGpuTiming();
        if (v2.active)
        {
            if (gpu.publishedMs)
                MenuText::Text("NR重构：%ux%u | %s | %u 步空间 | GPU %.2f ms",
                    v2.workWidth, v2.workHeight,
                    v2.hasDepth ? "NR 深度+运动" : "NR 运动",
                    v2.spatialPasses, gpu.milliseconds);
            else
                MenuText::Text("NR重构：%ux%u | %s | %u 步空间（%s）",
                    v2.workWidth, v2.workHeight,
                    v2.hasDepth ? "NR 深度+运动" : "NR 运动",
                    v2.spatialPasses, v2.historyValid ? "时域已锁稳" : "首帧种子");
        }
        else
            MenuText::TextWrapped("NR重构：等待当前 NR 输入（%s）", v2.reason ? v2.reason : "inactive");
    }
    if (MenuText::Button("打开每帧细节保留调试"))
        GuideDiagnosticsMenu::OpenHistoryWindow();
    GuideDiagnosticsMenu::RenderHistoryPreviewSelector(*config);
    if (reconstruction)
    {
        ImGui::PopItemWidth();
        return;
    }
    // One setting per kernel set: the fp8 kernels (NVIDIA's DLL and fp8-based builds) and the plain FP16 kernels (used by some modified DLSS-NR DLLs).
    // Only the one for the kernels actually running is used.
    const char* kernelSet = DlssNrNative::VitKernelSet();
    // Forced off for Vulkan games, natively and through the D3D12 bridge (DlssNrFeature_Vk.cpp, DlssNr_Dx12.cpp): shown
    // off and greyed out; the settings stay as they are for D3D12 games.
    const bool vitReuseVk = DlssNr::IsRunningVk() || State::Instance().api == Vulkan;
    ImGui::BeginDisabled(vitReuseVk);
    bool vitReuse = !vitReuseVk && config->DlssNrVitEvery.value_or_default() > 1;
    if (MenuText::Checkbox("复用瓶颈计算：FP8 内核", &vitReuse))
        config->DlssNrVitEvery = vitReuse ? 2u : 1u;
    HelpMarker("隔帧复用模型中变化较慢的瓶颈阶段，降低计算开销；快速运动时可能稍软。\n关闭后每帧重新计算该阶段。它与下方的跨帧细节复用是不同功能。");
    bool vitReusePlain = !vitReuseVk && config->DlssNrVitEveryPlain.value_or_default() > 1;
    if (MenuText::Checkbox("复用瓶颈计算：普通 FP16 内核", &vitReusePlain))
        config->DlssNrVitEveryPlain = vitReusePlain ? 2u : 1u;
    HelpMarker("作用同上，但仅在实际使用普通 FP16 内核时生效；部分修改版 NR 模型使用此内核。\nFP8 和 FP16 两个开关分别控制对应内核，并不会同时叠加。");
    ImGui::EndDisabled();
    MenuText::Text("当前计算内核：%s", NrOptionsStatusChinese(kernelSet).c_str());
    bool detailReuse = config->DlssNrDetailReuse.value_or_default();
    const bool presentedFeedback = config->DlssNrPresentedTemporalDetail.value_or_default();
    const auto detailReuseStatus = !(detailReuse || presentedFeedback) ? DlssNr::DetailReuseInfo {}
                                   : DlssNr::IsRunningVk()              ? DlssNr::DetailReuseStatusVk()
                                                                        : DlssNr::DetailReuseStatus();
    const bool detailReuseOwnsBottleneck = presentedFeedback ||
        (detailReuse && config->DlssNrDetailReuseInterval.value_or_default() > 1);
    if (vitReuseVk)
        MenuText::TextWrapped("瓶颈复用：Vulkan 游戏中关闭，避免暗处闪烁");
    else if (detailReuseOwnsBottleneck)
        MenuText::TextDisabled("瓶颈复用：跨帧细节模式下每帧计算");
    else if (DlssNrNative::VitPlainKernels() ? vitReusePlain : vitReuse)
        MenuText::TextUnformatted(("瓶颈复用：" + NrOptionsStatusChinese(DlssNrNative::VitStatus())).c_str());
    detailReuse = RenderDetailReuseToggle(config);
    bool temporal = config->DlssNrPresentedTemporalDetail.value_or_default();
    if (MenuText::Checkbox("细节持续保留（每源帧完整计算）", &temporal))
        config->DlssNrPresentedTemporalDetail = temporal;
    const bool legacyDetailReuseActive = detailReuse && !temporal;
    HelpMarker("独立于上方的跳帧复用：每个真实源帧完整计算 NR，只搬运细节残差。超分前使用同次 DLSS Evaluate 的深度、运动及真实前后 jitter 差；最终画面需要已验证的场景指南映射。缺少当前输入或完成凭据时使用本帧 NR 结果，不拿旧帧补齐。");
    ImGui::BeginDisabled(!temporal || vitReuseVk);
    int durationMs = static_cast<int>(std::min(config->DlssNrPresentedTemporalDurationMs.value_or_default(),
                                              Config::kPresentedTemporalDurationMaxMs));
    if (MenuText::SliderInt("细节反馈持续时长（毫秒）", &durationMs, 0,
                            static_cast<int>(Config::kPresentedTemporalDurationMaxMs), "%d ms"))
        config->DlssNrPresentedTemporalDurationMs = static_cast<uint32_t>(std::clamp(durationMs, 0,
            static_cast<int>(Config::kPresentedTemporalDurationMaxMs)));
    HelpMarker("正值控制旧残差按源帧实际时间衰减的速度；0 不携带旧细节。强度仍有独立上限，逐像素历史不会因融合而续期。不计生成帧。");
    int maxAgeMs = static_cast<int>(std::clamp(config->DlssNrPresentedTemporalMaxAgeMs.value_or_default(),
        Config::kPresentedTemporalMaxAgeMinMs, Config::kPresentedTemporalMaxAgeMaxMs));
    if (MenuText::SliderInt("反馈历史最长寿命（毫秒）", &maxAgeMs,
        static_cast<int>(Config::kPresentedTemporalMaxAgeMinMs),
        static_cast<int>(Config::kPresentedTemporalMaxAgeMaxMs), "%d ms"))
        config->DlssNrPresentedTemporalMaxAgeMs = static_cast<uint32_t>(maxAgeMs);
    HelpMarker("每个像素保留最老贡献的年龄，达到最长寿命后重新播种当前细节。融合不能刷新旧贡献的年龄；没有按时钟定期更新整幅画面的计时器。");
    float strength = config->DlssNrPresentedTemporalStrength.value_or_default();
    strength = std::isfinite(strength) ? std::clamp(strength, 0.0f, 0.95f) : 0.85f;
    if (MenuText::SliderFloat("历史反馈强度上限", &strength, 0.0f, 0.95f, "%.2f"))
        config->DlssNrPresentedTemporalStrength = strength;
    HelpMarker("完整模型帧融合旧细节的最大比例，默认 0.85，最高 0.95；实际比例还受衰减、剩余寿命、运动和深度信任约束。0 停止旧细节融合。");
    ImGui::EndDisabled();
    if (temporal)
    {
        const auto status = DlssNr::DetailReuseStatus();
        ImGui::BeginDisabled(vitReuseVk);
        GuideDiagnosticsMenu::RenderHistoryTuning(*config, false);
        ImGui::EndDisabled();
        if (status.active)
        {
            MenuText::TextUnformatted(status.feedbackHistoryUsable
                ? "细节持续反馈：融合已录制（不代表实际贡献）"
                : "细节持续反馈：已记录当前细节，等待相邻历史");
        }
        else
            MenuText::TextWrapped("细节持续反馈：%s", status.why.empty()
                ? "等待当前 NR 输入" : NrOptionsStatusChinese(status.why).c_str());
        if (status.modelCallCountsKnown)
            MenuText::Text("模型调用：%llu 次 | 失败 %llu 次", status.modelCalls, status.modelFailures);
        else
            MenuText::TextDisabled("模型调用：暂无当前统计");
        if (detailReuse)
            MenuText::TextDisabled("间隔复用：持续反馈期间未运行");
    }
    if (legacyDetailReuseActive)
    {
        bool gameMotion = config->DlssNrGameMotionReuse.value_or_default();
        if (MenuText::Checkbox("允许原生 DLSS-G 场景运动复用（实验功能）", &gameMotion))
            config->DlssNrGameMotionReuse = gameMotion;
        HelpMarker("仅在游戏提供无 HUD 的 DLSS-G 场景输入时使用游戏运动图保持细节。游戏后处理可能与运动数据不完全匹配；出现拖尾或细节错位时关闭。不会改变游戏插帧输入。");
        int interval = static_cast<int>(std::clamp(config->DlssNrDetailReuseInterval.value_or_default(), 1u, 8u));
        if (MenuText::SliderInt("NR 间隔", &interval, 1, 8, "%d"))
            config->DlssNrDetailReuseInterval = static_cast<unsigned>(std::clamp(interval, 1, 8));
        HelpMarker("每隔多少个真实渲染帧运行一次完整 NR。持续保留开启时每帧完整计算，此间隔只在持续保留关闭时生效。关闭持续保留后，1 表示每帧完整计算；2 到 8 表示在完整计算之间复用运动搬运的细节。快速运动或门禁触发时仍会强制完整计算。Vulkan 暂不支持跨帧细节复用。");
        int spread = std::min(config->DlssNrDetailReuseSpread.value_or_default(), 3u);
        const char* smoothing[] = { "自动", "关闭", "分 2 帧平滑", "分 3 帧平滑" };
        if (MenuText::Segmented("平滑模型帧变化", &spread, smoothing, IM_ARRAYSIZE(smoothing)))
            config->DlssNrDetailReuseSpread = static_cast<unsigned>(spread);
        HelpMarker("将新模型细节的变化分散到数帧，减少突然跳变。自动模式在每 3 帧计算时启用；运动时可能增加拖尾。");
        const auto actual = DlssNr::IsRunningVk() ? DlssNr::DetailReuseStatusVk() : DlssNr::DetailReuseStatus();
        if (actual.modelCallCountsKnown)
            MenuText::Text("模型调用：%llu 次 | 失败 %llu 次", actual.modelCalls, actual.modelFailures);
        else
            MenuText::TextDisabled("模型调用：暂无当前统计");
        HelpMarker("模型调用按各层真实调用累计，含失败；不是显示帧数或 GPU 完成数。统计随模型或配置变化重置，发布值截至本次 NR 调度开始前，可能晚一轮。下方完整/复用/回退仅计复用调度，复用未激活时可保持为零；不代表模型未运行。调度速率不是模型 GPU 耗时的倒数。");
        MenuText::Text("复用调度：完整 %llu | 复用 %llu | 回退 %llu", actual.full, actual.reused, actual.fallback);
        if (actual.baseFps > 0.0)
            MenuText::TextDisabled("NR 调度速率：%.0f 次/秒", actual.baseFps);
        else
            MenuText::TextDisabled("NR 调度速率：暂无测量");
        if (!actual.why.empty())
            MenuText::TextWrapped("细节状态：%s", NrOptionsStatusChinese(actual.why).c_str());

    }

    if (legacyDetailReuseActive)
    {
        // Debugging and A/B testing only; the defaults are the tuned values.
        if (MenuText::TreeNode("调试##detailReuse"))
        {
            bool detailReuseDebug = config->DlssNrDetailReuseDebug.value_or_default();
            if (MenuText::Checkbox("显示丢弃的细节", &detailReuseDebug))
                config->DlssNrDetailReuseDebug = detailReuseDebug;
            HelpMarker("复用帧中，洋红色表示搬运细节被丢弃，青色表示由填补功能替代。\n用于测试。");
            float fill = config->DlssNrDetailReuseFill.value_or_default();
            if (MenuText::SliderFloat("填补丢弃的细节", &fill, 0.0f, 1.0f, "%.2f"))
                config->DlssNrDetailReuseFill = std::clamp(fill, 0.0f, 1.0f);
            HelpMarker("用同一表面邻近像素的 NR 细节填补丢弃区域。越高填补越多；0 时显示游戏原画。默认 1。");
            float steady = config->DlssNrDetailReuseSteady.value_or_default();
            if (MenuText::SliderFloat("稳定完整计算帧", &steady, 0.0f, 1.0f, "%.2f"))
                config->DlssNrDetailReuseSteady = std::clamp(steady, 0.0f, 1.0f);
            HelpMarker("让完整计算帧更接近复用细节，减少两者变化。越高越稳定，但运动可能稍滞后。默认 0，即关闭。");
            MenuText::SeparatorText("搬运采样的可信范围");
            float depthTolerance = DlssNr::DetailReuseDepthToleranceEffective(*config);
            if (MenuText::SliderFloat("深度容差", &depthTolerance, 0.0f, 1.0f, "%.3f"))
                config->DlssNrDetailReuseDepthTolerance = std::clamp(depthTolerance, 0.0f, 1.0f);
            HelpMarker("允许的深度差异。越高越保留水面和玻璃细节，但可能拖影；越低丢弃越多。默认 0.051，RDR2 为 0.267。");
            float clipGamma = config->DlssNrDetailReuseClipGamma.value_or_default();
            if (MenuText::SliderFloat("颜色范围", &clipGamma, 0.0f, 10.0f, "%.2f sigma"))
                config->DlssNrDetailReuseClipGamma = std::clamp(clipGamma, 0.0f, 10.0f);
            HelpMarker("丢弃搬运细节前允许的颜色差异。越高保留复杂噪声区域的细节越多，越低丢弃越多。默认 1.25。");
            float clipFalloff = config->DlssNrDetailReuseClipFalloff.value_or_default();
            if (MenuText::SliderFloat("颜色衰减", &clipFalloff, 0.01f, 10.0f, "%.2f sigma"))
                config->DlssNrDetailReuseClipFalloff = std::clamp(clipFalloff, 0.01f, 10.0f);
            HelpMarker("超过颜色限制后可信度的衰减速度。越高越平滑，越低越接近直接丢弃，可能产生斑点。不可为 0，默认 1。");
            float sigmaFloor = config->DlssNrDetailReuseSigmaFloor.value_or_default();
            if (MenuText::SliderFloat("平坦区域下限", &sigmaFloor, 0.0f, 1.0f, "%.3f"))
                config->DlssNrDetailReuseSigmaFloor = std::clamp(sigmaFloor, 0.0f, 1.0f);
            HelpMarker("平坦区域使用的最小颜色范围，避免噪声令细节被丢弃。越高保留越多，默认 0.010。");
            bool withFg = config->DlssNrDetailReuseWithFg.value_or_default();
            if (MenuText::Checkbox("插帧时保持启用", &withFg))
                config->DlssNrDetailReuseWithFg = withFg;
            HelpMarker("插帧时继续细节复用。关闭则在插帧期间暂停复用；默认开启。");
            float minFps = config->DlssNrDetailReuseMinFps.value_or_default();
            if (MenuText::SliderFloat("最低真实帧率", &minFps, 0.0f, 120.0f, "%.0f fps"))
                config->DlssNrDetailReuseMinFps = std::clamp(minFps, 0.0f, 240.0f);
            HelpMarker("真实渲染帧率高于此值才复用；低于此值时每帧运行模型。越高越早停止复用。0 为不限，默认 0。");
            float maxDropped = config->DlssNrDetailReuseMaxDropped.value_or_default();
            if (MenuText::SliderFloat("快速运动时暂停复用", &maxDropped, 0.0f, 50.0f, "丢弃 %.0f%%"))
                config->DlssNrDetailReuseMaxDropped = std::clamp(maxDropped, 0.0f, 50.0f);
            HelpMarker("新出现画面占比超过此值时，每帧运行模型，减少快速转动造成的边缘闪烁。越低越早暂停。0 为从不暂停，默认 14%。");
            ImGui::TreePop();
        }
        const auto& status = detailReuseStatus;
        // Counters for tuning and bug reports, folded away by default so the menu is not left with a blank
        // stretch while they are hidden. The slot inside keeps the lines below still while it is open.
        if (MenuPages::Show(MenuPages::Category::Nonessential) && MenuText::TreeNode("统计##detailReuse"))
        {
            // One line while it is not running, up to four while it is, and the last three come and go with the picture's
            // motion: always four lines, so nothing below moves with the camera.
            const float reuseSlot = StatusSlotBegin();
            if (!status.why.empty())
                MenuText::TextDisabled("细节复用：%s（NR 调度 %.0f 次/秒）", NrOptionsStatusChinese(status.why).c_str(), status.baseFps);
            else
            {
                MenuText::Text("复用调度：完整 %llu | 复用 %llu | 回退 %llu | %.0f 次/秒", status.full,
                            status.reused, status.fallback, status.baseFps);
                if (status.held > 0 || status.holding)
                {
                    if (status.holding)
                        MenuText::TextUnformatted("复用：快速运动期间暂停");
                    if (status.dropped >= 0.0f)
                        MenuText::TextDisabled("上次测量画面的 %.0f%% 无可搬运细节；累计暂停 %llu 帧",
                                            100.0f * status.dropped, status.held);
                    else
                        MenuText::TextDisabled("累计暂停 %llu 帧", status.held);
                }
                if (status.heavyMs > 0.0)
                {
                    MenuText::Text("NR GPU：平均 %.2f ms（%.2f 至 %.2f）", status.averageMs,
                                status.lightMs, status.heavyMs);
                    HelpMarker("完整帧与复用帧耗时不同。运动不顺畅时，可将帧率上限设置为略低于平均值。");
                }
            }
            StatusSlotEnd(reuseSlot, 4);
            ImGui::TreePop();
        }
    }
    ImGui::PopItemWidth();
}

static std::string LutPathUtf8(const std::filesystem::path& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

static std::string LutFileName(const std::string& path)
{
    try { return LutPathUtf8(LutPathFromUtf8(path).filename()); }
    catch (const std::filesystem::filesystem_error&)
    {
        const auto separator = path.find_last_of("/\\");
        return separator == std::string::npos ? path : path.substr(separator + 1);
    }
}

static void RenderLutSection(Config* config)
{
    static std::vector<std::filesystem::path> lutFiles = ScanLutFolder();
    using PickResult = std::optional<std::string>;
    static mi::WorkLane picker;
    static std::shared_ptr<mi::WorkLane::Task<PickResult>> pick;
    static std::string importError;

    if (pick && pick->Ready())
    {
        auto ready = std::move(pick);
        try
        {
            if (auto path = ready->Take())
                config->DlssNrLutFile = std::move(*path);
        }
        catch (const std::exception& error) { importError = error.what(); }
    }

    const std::string current = config->DlssNrLutFile.value_or_default();

    ImGui::BeginDisabled(bool(pick));
    // Toolbar: Import LUT + Rescan
    if (MenuText::SmallButton("导入 LUT##lut"))
    {
        importError.clear();
        pick = picker.Submit([initial = LutFolder()]() -> PickResult {
            const COMDLG_FILTERSPEC filter { L"3D LUT (*.cube; *.lut)", L"*.cube;*.lut" };
            const auto selected = NativeFilePicker::Open(initial, &filter);
            if (!selected)
                return std::nullopt;
            auto path = LutPathUtf8(*selected);
            Lut3D lut;
            std::string error;
            if (!ParseCube(path, &lut, &error))
                throw std::runtime_error(error);
            return path;
        });
        if (!pick)
            importError = MenuText::Translate("无法打开文件选择器。");
    }
    HelpMarker("导入 3D CUBE LUT。选择后点击「保存设置」以便重启时加载。");
    ImGui::SameLine();
    if (MenuText::SmallButton("重新扫描##lut"))
        lutFiles = ScanLutFolder();

    // Searchable modern scrollable LUT browser list
    static ImGuiTextFilter lutSearch;
    const float listW = std::max(200.0f, ImGui::GetContentRegionAvail().x);
    if (lutFiles.size() > 4)
        NextgenWidgets::SearchBox("##lut-search", lutSearch,
                                  NextgenUi::English() ? "Search LUT files…" : "搜索 LUT 文件…", listW);

    const float rowH = ImGui::GetFrameHeight();
    const float visibleRows = std::clamp(static_cast<float>(lutFiles.size() + 1), 2.0f, 6.0f);
    const float listH = visibleRows * (rowH + ImGui::GetStyle().ItemSpacing.y) + ImGui::GetStyle().WindowPadding.y * 2.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    if (ImGui::BeginChild("##lut-browser", ImVec2(listW, listH),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding))
    {
        const auto drawLutRow = [&](const char* idStr, const char* displayLabel, const char* fullTip, bool selected) -> bool {
            ImGui::PushID(idStr);
            const ImVec2 rMin = ImGui::GetCursorScreenPos();
            const bool clicked = ImGui::Selectable(displayLabel, selected, ImGuiSelectableFlags_None, ImVec2(0.0f, rowH * 0.92f));
            if (selected)
            {
                const ImVec2 rMax = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(rMin.x, rMin.y + 3.0f), ImVec2(rMin.x + 3.0f, rMax.y - 3.0f),
                    ImGui::GetColorU32(ImGuiCol_CheckMark), 1.5f);
            }
            if (fullTip && *fullTip && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", fullTip);
            ImGui::PopID();
            return clicked;
        };

        const bool noneSelected = current.empty();
        if (drawLutRow("##none", NextgenUi::English() ? "  None (off)" : "  无（关闭 LUT）", nullptr, noneSelected))
            config->DlssNrLutFile = std::string();

        bool currentInList = current.empty();
        for (const auto& path : lutFiles)
        {
            const std::string pathStr = LutPathUtf8(path);
            const std::string fname = LutPathUtf8(path.filename());
            if (pathStr == current)
                currentInList = true;
            if (lutSearch.IsActive() && !lutSearch.PassFilter(fname.c_str()) && !lutSearch.PassFilter(pathStr.c_str()))
                continue;
            const std::string padded = "  " + fname;
            if (drawLutRow(pathStr.c_str(), padded.c_str(), pathStr.c_str(), pathStr == current))
                config->DlssNrLutFile = pathStr;
        }
        if (!currentInList)
        {
            const std::string padded = "  " + LutFileName(current);
            drawLutRow("##custom", padded.c_str(), current.c_str(), true);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (pick)
        MenuText::TextDisabled("等待文件选择…");
    if (!importError.empty())
        MenuText::TextWrapped("LUT 导入失败：%s", importError.c_str());

    if (!current.empty())
    {
        float strength = config->DlssNrLutStrength.value_or_default();
        if (MenuText::SliderFloat("LUT 强度", &strength, 0.0f, 1.0f, "%.2f"))
            config->DlssNrLutStrength = strength;

        ImGui::SameLine();
        if (MenuText::SmallButton("重置##lutstrength", !NextgenSliderStyle::IsDefault(strength, 1.0f)))
            config->DlssNrLutStrength = 1.0f;

        HelpMarker("LUT 调色的混合强度。0 为无效果，1 为完整应用。");
    }

    const auto lutStatus = DlssNr::ReadLutStatus();
    if (MenuText::TreeNode("状态##lut"))
    {
        const float lutSlot = StatusSlotBegin();
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        if (!lutStatus.seen)
            MenuText::TextWrapped("等待画面。");
        else if (!lutStatus.wanted)
            MenuText::TextWrapped("未加载 LUT。");
        else if (lutStatus.loaded)
            MenuText::TextWrapped("已加载：%s（%d^3）",
                               LutFileName(lutStatus.loadedPath).c_str(), lutStatus.size);
        else
            MenuText::TextWrapped("未加载 LUT。");
        ImGui::PopStyleColor();

        if (lutStatus.failed)
        {
            // Wrapped: a parse error can be longer than the menu is wide. A failed attempt does not
            // necessarily mean nothing is loaded -- a working LUT stays active if a later, different
            // path fails (DlssNr_Lut.h's documented contract) -- so this is shown alongside, not
            // instead of, the line above.
            ImGui::PushStyleColor(ImGuiCol_Text, NextgenUi::ReadableTextColor(ImVec4(1.0f, 0.85f, 0.3f, 1.0f)));
            MenuText::TextWrapped("%s: %s", LutFileName(lutStatus.attemptedPath).c_str(),
                               lutStatus.error.c_str());
            ImGui::PopStyleColor();
        }
        StatusSlotEnd(lutSlot, 5);
        ImGui::TreePop();
    }
}

// Compress screen edges, in the NR Input "Size" group after the Downscaler. The checkbox, the layout, what is happening,
// the on-screen layout, and the advanced values. The runtime rebuilds on any change (a layout change resets NR's
// history once); every edit goes through Spatial::Constrain, the same limits the runtime checks against.
static void StoreSpatialSettings(Config* config, const DlssNr::Spatial::Settings& s)
{
    config->DlssNrSpatialCenterX = s.centerX;
    config->DlssNrSpatialCenterY = s.centerY;
    config->DlssNrSpatialWorkX = s.workX;
    config->DlssNrSpatialWorkY = s.workY;
    config->DlssNrSpatialOffsetX = s.offsetX;
    config->DlssNrSpatialOffsetY = s.offsetY;
    config->DlssNrSpatialShiftX = s.shiftX;
    config->DlssNrSpatialShiftY = s.shiftY;
}

// Draws exactly the boxes the runtime published, as fractions of the frame: cyan for the sharp middle, orange for the
// part of the frame NR works on. Behind the menu, never in what the model is shown. Not saved; only while the menu is
// open (this runs from the menu).
static void DrawEdgeCompressionBoxes(const DlssNr::Spatial::Published& published, float menuResScale)
{
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* list = ImGui::GetBackgroundDrawList();
    const float thickness = std::max(1.0f, 2.0f * menuResScale);

    const auto box = [&](const DlssNr::Spatial::Rect& r, ImU32 colour)
    {
        list->AddRect(ImVec2(r.left * size.x, r.top * size.y), ImVec2(r.right * size.x, r.bottom * size.y), colour, 0.0f,
                      0, thickness);
    };

    box(published.work, IM_COL32(255, 150, 0, 230));
    box(published.center, IM_COL32(0, 230, 255, 230));
}

static void RenderEdgeCompression(Config* config, float menuResScale, const NrCommon& nr)
{
    namespace Sp = DlssNr::Spatial;

    Sp::Settings settings = Sp::ReadSettings(*config);
    const float scale = EdgeCompressionScale(config, nr);
    const int matched = Sp::MatchedLayout(settings);
    constexpr const char* layouts[] = { "关闭", "轻度", "普通", "重度", "自定义" };
    constexpr int custom = IM_ARRAYSIZE(layouts) - 1;
    const bool isCustom = config->DlssNrSpatialCustom.value_or_default() || matched < 0;
    int layoutChoice = settings.enabled ? (isCustom ? custom : matched + 1) : 0;
    if (MenuText::Segmented("压缩画面边缘", &layoutChoice, layouts, IM_ARRAYSIZE(layouts)))
    {
        CommitPendingMenuEdits();
        config->DlssNrSpatialCompression = layoutChoice != 0;
        if (layoutChoice != 0)
        {
            config->DlssNrSpatialCustom = layoutChoice == custom;
            settings = Sp::ReadSettings(*config);
            if (layoutChoice != custom)
                Sp::ApplyNamedLayout(settings, layoutChoice - 1);
            Sp::Constrain(settings, scale);
            StoreSpatialSettings(config, settings);
        }
    }
    HelpMarker("减少模型处理像素：中央保持清晰，边缘压缩后再展开。降低开销，但边缘可能变软或闪烁；不能与细节复用同时运行。");

    static bool showLayout = false;
    ImGui::BeginDisabled(layoutChoice == 0);
    MenuText::CheckboxInline("在画面中显示布局##edgecompression", &showLayout);
    HelpMarker("菜单打开时显示两条轮廓：青色为清晰中央区域，橙色为模型处理区域。橙线外不进入模型。仅用于观察，不保存，也不会进入模型输入。");
    ImGui::EndDisabled();
    if (layoutChoice == 0)
        return;

    const auto published = EdgeCompressionNow(nr);
    const bool active = nr.enabled && published.status == Sp::Status::Active;
    if (showLayout && active)
        DrawEdgeCompressionBoxes(published, menuResScale);
    const auto line = EdgeCompressionText(config, nr);
    if (line.tone == EdgeCompressionLine::Tone::Amber)
        EdgeCompressionDrawText(line);
    else if (showLayout && !active)
        MenuText::TextDisabled("无可显示内容：压缩未运行。");
    if (config->DlssNrDetailReuse.value_or_default() && active)
        MenuText::TextDisabled("应用边缘压缩时，不运行跨帧细节复用。");

    // Interactive 16:9 spatial preview & direct-manipulation pad (drag center to pan, drag corners to resize, double-click to recenter).
    {
        static NextgenWidgets::SpatialPadState padDraft {};
        if (!padDraft.dragging)
        {
            padDraft.centerX = settings.centerX;
            padDraft.centerY = settings.centerY;
            padDraft.workX = settings.workX;
            padDraft.workY = settings.workY;
            padDraft.offsetX = settings.offsetX;
            padDraft.offsetY = settings.offsetY;
        }
        const bool en = NextgenUi::English();
        const bool padCommitted = NextgenWidgets::SpatialCompressionPad(
            "##edgecompression-pad", padDraft,
            en ? "Drag cyan box to move clear center · Drag corners to resize · Double-click to recenter"
               : "拖动青色框平移清晰区域 · 拖动四角调整范围 · 双击居中归零",
            en ? "%.0f%% px" : "%.0f%% 像素");
        if (padCommitted)
        {
            CommitPendingMenuEdits();
            settings.centerX = padDraft.centerX;
            settings.centerY = padDraft.centerY;
            settings.offsetX = padDraft.offsetX;
            settings.offsetY = padDraft.offsetY;
            Sp::Constrain(settings, scale);
            StoreSpatialSettings(config, settings);
            config->DlssNrSpatialCustom = true;
            layoutChoice = custom;
        }
    }

    if (layoutChoice == custom && MenuText::TreeNode("精确数值微调###edgecompression.custom"))
    {
        ImGui::PushID("edgecompression.custom");
        const float minimumWork = Sp::MinimumWorkPercent(scale);
        bool changed = false;

        // Limits from the values as they stand; Constrain below keeps every pair consistent after an edit.
        const auto xShift = Sp::WorkShiftLimits(settings, false);
        const auto yShift = Sp::WorkShiftLimits(settings, true);
        const float xOffset = Sp::MaxCenterOffset(settings.centerX);
        const float yOffset = Sp::MaxCenterOffset(settings.centerY);
        const auto range = [](float low, float high) { return std::pair<float, float> { low, std::max(low, high) }; };

        {
            const auto r = range(1.0f, settings.workX - 0.5f);
            changed |= DeferredSlider("清晰中央宽度", &config->DlssNrSpatialCenterX, r.first, r.second, 80.0f,
                                      "%.1f%%");
            HelpMarker("完全清晰的中央宽度。越高保留越多、节省越少，越低节省越多。");
        }
        {
            const auto r = range(1.0f, settings.workY - 0.5f);
            changed |= DeferredSlider("清晰中央高度", &config->DlssNrSpatialCenterY, r.first, r.second, 80.0f,
                                      "%.1f%%");
            HelpMarker("完全清晰的中央高度。越高保留越多、节省越少，越低节省越多。");
        }
        {
            const auto r = range(std::max(minimumWork, settings.centerX + 0.5f), 100.0f);
            changed |= DeferredSlider("NR 处理宽度", &config->DlssNrSpatialWorkX, r.first, r.second, 90.0f,
                                      "%.1f%%");
            HelpMarker("NR 处理的宽度比例。越低节省越多、边缘压缩越强，越高越温和。");
        }
        {
            const auto r = range(std::max(minimumWork, settings.centerY + 0.5f), 100.0f);
            changed |= DeferredSlider("NR 处理高度", &config->DlssNrSpatialWorkY, r.first, r.second, 90.0f,
                                      "%.1f%%");
            HelpMarker("NR 处理的高度比例。越低节省越多、边缘压缩越强，越高越温和。");
        }
        {
            const auto r = range(-xOffset, xOffset);
            changed |= DeferredSlider("中央左右位置", &config->DlssNrSpatialOffsetX, r.first, r.second,
                                      0.0f, "%+.1f%%");
            HelpMarker("按画面比例水平移动清晰中央区域，负值向左、正值向右；适合主体不在中央的画面。");
        }
        {
            const auto r = range(-yOffset, yOffset);
            changed |= DeferredSlider("中央上下位置", &config->DlssNrSpatialOffsetY, r.first, r.second, 0.0f,
                                      "%+.1f%%");
            HelpMarker("按画面比例垂直移动清晰中央区域，负值向上、正值向下。");
        }
        {
            const auto r = range(xShift.first, xShift.second);
            changed |= DeferredSlider("左右边缘像素分配", &config->DlssNrSpatialShiftX, r.first, r.second, 0.0f,
                                      "%+.1f%%");
            HelpMarker("在左右边缘间分配模型像素。正值令右边更清晰、左边更软，负值相反；极端值会关闭压缩。");
        }
        {
            const auto r = range(yShift.first, yShift.second);
            changed |= DeferredSlider("上下边缘像素分配", &config->DlssNrSpatialShiftY, r.first, r.second, 0.0f,
                                      "%+.1f%%");
            HelpMarker("在上下边缘间分配模型像素。正值给下边更多像素、上边更少，负值相反。");
        }

        if (changed)
        {
            config->DlssNrSpatialCustom = true;
            Sp::Settings edited = Sp::ReadSettings(*config);
            Sp::Constrain(edited, scale);
            StoreSpatialSettings(config, edited);
        }

        ImGui::PopID();
        ImGui::TreePop();
    }
}

// NR Input.
static void RenderSharedResolution(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    // Any percentage, rather than a handful of steps somebody chose in advance. The lower bound
    // is 25%: below that the model is working on so little of the picture that its answer no
    // longer survives being enlarged onto it.
    // Applied when the handle is let go, not while it is moving.
    //
    // Every distinct value here is a different working size, and a different working size tears
    // down the scratch textures and rebuilds the model. Writing it on each pixel of a drag meant
    // dozens of rebuilds in a second, which is felt as the whole frame hitching. The slider still
    // reads live; only the commit waits.

    int scalePercent = pendingScale >= 0
                           ? pendingScale
                           : (int) lroundf(config->DlssNrWorkingScale.value_or_default() * 100.0f);

    if (MenuText::SliderInt("模型分辨率", &scalePercent, 25, 200, "%d%%"))
        pendingScale = scalePercent;

    // Captured right here, before the Reset button below becomes the new "last item" --
    // IsItemDeactivatedAfterEdit() only ever reports on whatever was most recently
    // submitted, so checking it after the button would report the button's state, not
    // the slider's release, and the commit below would never fire.
    const bool sliderReleased = ImGui::IsItemDeactivatedAfterEdit();

    ImGui::SameLine();
    if (MenuText::SmallButton("重置##modelresolution", config->DlssNrModelResolutionAuto.value_or_default() || !NextgenSliderStyle::IsDefault(scalePercent, 100)))
    {
        config->DlssNrModelResolutionAuto = false;
        config->DlssNrWorkingScale = 1.0f;
        pendingScale = -1;
    }

    if (sliderReleased && pendingScale >= 0)
    {
        config->DlssNrModelResolutionAuto = false;
        config->DlssNrWorkingScale = std::clamp(pendingScale, 25, 200) / 100.0f;
        pendingScale = -1;
        // The saved layout is not rewritten for a Model resolution: Strong at 30% would become a permanent Custom. When the
        // NR picture would be too small the status line says so and compression is not applied (Constrain is for edits to
        // the layout's own sliders).
    }

    HelpMarker("相对输入画面的模型处理尺寸。越低越快，但细节更少；超过 100% 会提高开销。游戏输出分辨率不变。");
    if (config->DlssNrModelResolutionAuto.value_or_default())
        MenuText::TextDisabled("旧配置：自动分辨率已启用；滑条显示手动设置。");

    if (scalePercent > 100)
    {
        static const char* dsNames[] = { "FSR1", "双三次", "Catmull-Rom", "Lanczos2",
                                         "Lanczos3", "Kaiser2", "Kaiser3", "MAGIC" };
        int ds = (int) config->DlssNrScalingDownscaler.value_or_default();
        if (ds < 0 || ds >= IM_ARRAYSIZE(dsNames))
            ds = (int) Scaler::Lanczos3;

        if (MenuText::Combo("缩小滤镜（NR）", &ds, dsNames, IM_ARRAYSIZE(dsNames)))
            config->DlssNrScalingDownscaler = (Scaler) ds;

        HelpMarker("模型分辨率超过 100% 时缩小结果的滤镜。\n较锐利滤镜可能在边缘产生振铃。");
    }

    ImGui::PopItemWidth();
}

static void RenderInputExtras(Config* config, float menuResScale, const NrCommon& nr)
{
    ImGui::PushItemWidth(220.0f * menuResScale);
    RenderEdgeCompression(config, menuResScale, nr);
    ImGui::PopItemWidth();
}

// HDR owns exposure interpretation and LUT presentation. The controls retain their existing
// Config fields and runtime consumers; this is only a navigation reclassification.
static void RenderHdrPage(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);
    MenuText::SeparatorText("HDR");
    RenderLutSection(config);
    ImGui::PopItemWidth();

    // Exposure controls keep the default width they always had.
    RenderExposureSection(config, menuResScale);
}

// The model resolution NR applies, as a percentage: the slider, or with Auto (post-SR only) the
// ratio the runtime derived from render:output. The same rule the Input page uses for its slider.
static float AppliedModelScale(Config* config, const NrCommon& nr)
{
    const bool beforeSr = !nr.sourceOutput && (config->DlssNrRunBeforeSr.value_or_default() ||
                          (nr.finishedPicture && config->DlssNrDeferredDlss.value_or_default()));
    const auto activeFeature = State::Instance().currentFeature;
    const bool rayReconstruction = activeFeature && activeFeature->GetUpscalerType() == Upscaler::DLSSD;
    const bool nativeVk = activeFeature && activeFeature->Api() == API::Vulkan && !activeFeature->IsWithDx12();
    const bool autoActive = activeFeature && !nativeVk && config->DlssNrModelResolutionAuto.value_or_default() && (!beforeSr || rayReconstruction);

    return autoActive ? DlssNr::CurrentModelResolutionPercent() / 100.0f : config->DlssNrWorkingScale.value_or_default();
}

static void RenderLayerResolution(Config* config, unsigned pass)
{
    if (VisiblePassCount(config) <= 1) return;
    auto& option = config->DlssNrLayerResolution[pass];
    const auto stored = option.Read();
    ImGui::PushID(static_cast<int>(pass));
    auto* storage = ImGui::GetStateStorage();
    const auto edit = ImGui::GetID("layer-resolution-edit");
    const auto seen = ImGui::GetID("layer-resolution-frame");
    const int frame = ImGui::GetFrameCount();
    const int pending = storage->GetInt(seen, -2) == frame - 1 ? storage->GetInt(edit, 0) : 0;
    storage->SetInt(seen, frame);
    const float core = 100.f * AppliedModelScale(config, ReadNrCommon(config));
    int percent = pending ? pending : static_cast<int>(stored.value_or(static_cast<unsigned>(
        std::lround(std::isfinite(core) ? std::clamp(core, 25.f, 200.f) : 100.f))));
    const bool follow = !pending && !stored.has_value();
    const char* label = NextgenUi::English() ? "Layer resolution###layer-resolution" : "本层分辨率###layer-resolution";
    const char* format = follow ? (NextgenUi::English() ? "Follow default" : "跟随默认") : "%d%%";
    const bool edited = ImGui::SliderInt(label, &percent, LayerResolution::MinPercent, LayerResolution::MaxPercent,
                                         format, ImGuiSliderFlags_NoInput);
    const int value = edited ? percent : pending;
    const bool commit = ImGui::IsItemDeactivatedAfterEdit() && value;
    if (commit) option.Store(static_cast<unsigned>(value));
    storage->SetInt(edit, commit ? 0 : value);
    ImGui::SameLine();
    if (MenuText::SmallButton("重置##layer-resolution", stored.has_value() || value))
    {
        option.Store(std::nullopt);
        storage->SetInt(edit, 0);
    }
    ImGui::PopID();
}

static void RenderSharedUpsampling(Config* config, float menuResScale, const NrCommon& nr)
{
    ImGui::PushItemWidth(220.0f * menuResScale);
    // Meaningful only when the model runs BELOW the frame's size. At 100% -- and above, where
    // supersampling composites its down-legged answer at native -- the residual collapses to the
    // model's own picture and the two modes are identical, so the control says so by going grey.
    {
        // The applied scale, not the slider: with Auto after SR the slider can say 100% while NR runs smaller.
        const bool reduced = LayerResolution::Resolve(AppliedModelScale(config, nr), VisiblePassCount(config),
                                                     config->DlssNrLayerResolution).shared < 0.999f;

        if (!reduced)
            ImGui::BeginDisabled();

        static const char* enlargeNames[] = { "传统", "匹配残差", "NVIDIA 残差" };
        int enlarge = (int) std::min(config->DlssNrTransfer.value_or_default(), 2u);

        if (MenuText::Segmented("放大模式", &enlarge, enlargeNames, IM_ARRAYSIZE(enlargeNames)))
            config->DlssNrTransfer = (uint32_t) enlarge;

        if (!reduced)
            ImGui::EndDisabled();

        HelpMarker("模型分辨率低于 100% 时如何放大结果。\n传统：放大整个输出。\n匹配残差：仅放大 NR 修改，减少模糊和偏色。\nNVIDIA 残差：按 NVIDIA 方式放大修改。");

        if (!reduced)
            ImGui::BeginDisabled();

        static const char* upscaleMethodNames[] = { "双线性（快速）", "SGSR1" };
        int upscaleMethod = (int) std::min(config->DlssNrReducedUpscaleMethod.value_or_default(), 1u);

        if (MenuText::Segmented("放大方法", &upscaleMethod, upscaleMethodNames, IM_ARRAYSIZE(upscaleMethodNames)))
            config->DlssNrReducedUpscaleMethod = (uint32_t) upscaleMethod;

        if (!reduced)
            ImGui::EndDisabled();

        HelpMarker("低于 100% 模型分辨率时的放大滤镜。双线性开销最低但较软；SGSR1 感知边缘，较锐利。");
    }

    ImGui::PopItemWidth();
}

// NR Output, including Effect strength.
static void RenderOutputPage(Config* config, float menuResScale, const NrCommon& nr)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    const uint32_t reversibleValue = config->DlssNrReversibleMode.value_or_default();
    const int reversible = DlssNrProxyCurve::Valid(reversibleValue) ? (int) reversibleValue : 0;

    if (DlssNrProxyCurve::IsReplace((uint32_t) reversible))
    {
        float replaceDetail = config->DlssNrReplaceDetailStrength.value_or_default();
        if (MenuText::SliderFloat("恢复锐度", &replaceDetail, 0.0f, 2.0f, "%.2f"))
            config->DlssNrReplaceDetailStrength = replaceDetail;

        ImGui::SameLine();
        if (MenuText::SmallButton("重置##replacedetail", !NextgenSliderStyle::IsDefault(replaceDetail, 0.5f)))
            config->DlssNrReplaceDetailStrength = 0.5f;

        HelpMarker("利用原画锐化细小边缘。越高越锐利，0 为关闭。仅在模型分辨率低于 100% 时生效，替换模式中最有用。");
    }

    ImGui::BeginDisabled(DlssNrProxyCurve::IsReplace((uint32_t) reversible));
    float transfer = config->DlssNrTransferStrength.value_or_default();
    if (MenuText::SliderFloat("细节强度", &transfer, 0.0f, 2.0f, "%.2f"))
        config->DlssNrTransferStrength = transfer;

    ImGui::SameLine();
    if (MenuText::SmallButton("重置##detail", !NextgenSliderStyle::IsDefault(transfer, 1.0f)))
        config->DlssNrTransferStrength = 1.0f;

    HelpMarker("越高 NR 细节越强，超过 1 为增强；越低越弱，0 为无效果。默认 1。");

    float colour = config->DlssNrColourStrength.value_or_default();
    if (MenuText::SliderFloat("颜色强度", &colour, 0.0f, 4.0f, "%.2f"))
        config->DlssNrColourStrength = colour;

    ImGui::SameLine();
    if (MenuText::SmallButton("重置##colour", !NextgenSliderStyle::IsDefault(colour, 1.0f)))
        config->DlssNrColourStrength = 1.0f;

    HelpMarker("越高 NR 颜色变化越强，超过 1 可能更饱和；0 保留游戏颜色。默认 1。");
    ImGui::EndDisabled();

    // Colour encoding directly on the NR Core main page as its own row.
    {
        static const char* encodingNames[] = { "自动", "线性 HDR", "色调映射后的 sRGB", "色调映射后的伽马 2.2",
                                               "PQ（HDR10）" };
        static_assert(IM_ARRAYSIZE(encodingNames) == DlssNrColourEncoding::kSettingCount);
        static_assert(DlssNrSettingsQueue::kColourEncodingCount == DlssNrColourEncoding::kSettingCount);
        int encoding = (int) config->DlssNrColourEncoding.value_or_default();
        if (encoding < 0 || encoding >= (int) DlssNrColourEncoding::kSettingCount)
            encoding = 0;
        if (MenuText::Segmented("颜色编码", &encoding, encodingNames, IM_ARRAYSIZE(encodingNames)))
        {
            if (DlssNrSettingsQueue::SubmitColourEncoding((uint32_t) encoding))
            {
                config->DlssNrColourEncoding = (uint32_t) encoding;
                LOG_INFO("DLSS-NR colour encoding queued: {}", encodingNames[encoding]);
            }
        }
        HelpMarker("NR 如何读取游戏颜色。自动默认信任游戏信息；仅在褪色、过暗或出现色带时尝试其他编码。");
    }
    RenderModelPrecision(config, nr);

    ImGui::PopItemWidth();
}

// Keep presentation choices local to the layer page; the shared Look renderer owns its controls.
static void RenderLayerLook(Config* config, unsigned layer)
{
    const bool allowIndependent = CurrentNativeApi() != NativeApi::Vulkan;
    if (!allowIndependent || !config || !config->DlssNrLayerLookMode.value_or_default()) return;
    const char* resetText = NextgenUi::English() ? "Reset" : "重置";
    const float resetWidth = ImGui::CalcTextSize(resetText).x + ImGui::GetStyle().FramePadding.x * 2.f;
    const NextgenSliderStyle::ScopedResetWidth reset(resetWidth);
    NextgenLookControls::RenderLayer(config, layer, VisiblePassCount(config), allowIndependent);
}

static void RenderGlobalLookPage(Config* config)
{
    NextgenLookControls::RenderGlobal(config,CurrentNativeApi()!=NativeApi::Vulkan);
}

// Model passes and Colour.
static void RenderFirstLayerParameters(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    static const char* styles[] = { "标准", "自然", "电影感" };
    const auto& presets = kNrModelNames;
    const bool profilesLocked = DriverProxyProfilesLocked(config);
    if (profilesLocked)
        MenuText::TextWrapped("驱动代理模式暂不支持在游戏中切换模型和预设，已锁定相关选项与多次处理预设。");

    {
        // Preserve the former TreeNode's ID scope without its title or indentation.
        ImGui::PushID(MenuText::StableLabel("第 1 次处理").c_str());
        ImGui::BeginDisabled(profilesLocked);
        uint32_t style = config->DlssNrStyle.value_or_default();
        if (ProfileChoiceCombo("风格", &style, nullptr, styles, IM_ARRAYSIZE(styles)))
            config->DlssNrStyle = style;
        ImGui::EndDisabled();
        HelpMarker("这是画面风格选择，不会切换模型文件。模型预设单独控制模型渲染提示。");
        ImGui::BeginDisabled(profilesLocked);
        uint32_t preset = config->DlssNrPreset.value_or_default();
        if (ProfileChoiceCombo("模型预设", &preset, nullptr, presets, IM_ARRAYSIZE(presets), Models::ModelValues))
        {
            config->DlssNrPreset = preset;
            Profiles::ClampConfiguredModelScalars(*config);
        }
        ImGui::EndDisabled();
        HelpMarker("切换预设时会限制整体、局部结构与局部色调的数值：预设 B 上限 1，其余上限 2。");
        RenderCustomModelStatus(config, 0u);
        const auto effective = Profiles::EffectivePassProfileFor(*config, 0u);
        const float scalarMax = Profiles::ScalarMaximum(effective.preset);
        ModelScalarSlider("整体强度", &config->DlssNrIntensity, 0.0f, scalarMax, 1.0f);
        ModelScalarSlider("局部结构", &config->DlssNrLocalStructure, 0.0f, scalarMax, 1.0f);
        ModelScalarSlider("局部色调", &config->DlssNrLocalTone, 0.0f, scalarMax, 1.0f);
        ImGui::PopID();
    }

    ImGui::PopItemWidth();
}

static void RenderSecondLayerParameters(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    static const char* styles[] = { "标准", "自然", "电影感" };
    const auto& presets = kNrModelNames;
    const bool profilesLocked = DriverProxyProfilesLocked(config);
    if (profilesLocked)
        MenuText::TextWrapped("驱动代理模式暂不支持在游戏中切换模型和预设，已锁定相关选项与多次处理预设。");

    {
        ImGui::PushID(MenuText::StableLabel("第 2 次处理").c_str());
        ImGui::BeginDisabled(profilesLocked);
        InheritedProfileCombo("风格", &config->DlssNrPass2Style, styles, IM_ARRAYSIZE(styles));
        HelpMarker("模型与预设可分别继承第 1 次处理，或为本次处理指定选项。未启用本次处理时，选择会在之后启用时使用。");
        InheritedPresetCombo(config, 1u, &config->DlssNrPass2Preset, presets, IM_ARRAYSIZE(presets));
        ImGui::EndDisabled();
        HelpMarker("模型与预设可分别继承第 1 次处理，或为本次处理指定选项。未启用本次处理时，选择会在之后启用时使用。");
        const auto effective = Profiles::EffectivePassProfileFor(*config, 1u);
        const float scalarMax = Profiles::ScalarMaximum(effective.preset);
        ModelScalarSlider("整体强度", &config->DlssNrPass2Intensity, 0.0f, scalarMax, effective.tuning.intensity, "%.2f", true);
        ModelScalarSlider("局部结构", &config->DlssNrPass2LocalStructure, 0.0f, scalarMax, effective.tuning.structure, "%.2f", true);
        ModelScalarSlider("局部色调", &config->DlssNrPass2LocalTone, 0.0f, scalarMax, effective.tuning.tone, "%.2f", true);
        ImGui::PopID();
    }

    ImGui::PopItemWidth();
}

static void RenderRemainingPasses(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    const unsigned int visiblePasses = VisiblePassCount(config);

    if (visiblePasses >= 3u)
    {
        MenuText::SeparatorText("模型与处理参数");
    }
    static const char* styles[] = { "标准", "自然", "电影感" };
    const auto& presets = kNrModelNames;
    const bool profilesLocked = DriverProxyProfilesLocked(config);
    if (visiblePasses >= 3u && profilesLocked)
        MenuText::TextWrapped("驱动代理模式暂不支持在游戏中切换模型和预设，已锁定相关选项与多次处理预设。");

    for (unsigned int pass = 3; pass < visiblePasses; ++pass)
    {
        auto& settings = config->DlssNrExtraPasses[pass - 3];
        if (!MenuText::TreeNode(std::format("Pass {}", pass + 1).c_str()))
            continue;
        RenderLayerResolution(config, pass);
        ImGui::BeginDisabled(profilesLocked);
        InheritedProfileCombo("风格", &settings.style, styles, IM_ARRAYSIZE(styles));
        ImGui::EndDisabled();
        ImGui::BeginDisabled(profilesLocked);
        InheritedPresetCombo(config, pass, &settings.preset, presets, IM_ARRAYSIZE(presets));
        ImGui::EndDisabled();
        const auto effective = Profiles::EffectivePassProfileFor(*config, pass);
        const float scalarMax = Profiles::ScalarMaximum(effective.preset);
        ModelScalarSlider("整体强度", &settings.intensity, 0.0f, scalarMax, effective.tuning.intensity, "%.2f", true);
        ModelScalarSlider("局部结构", &settings.structure, 0.0f, scalarMax, effective.tuning.structure, "%.2f", true);
        ModelScalarSlider("局部色调", &settings.tone, 0.0f, scalarMax, effective.tuning.tone, "%.2f", true);
        ImGui::TreePop();
    }

    ImGui::PopItemWidth();
}


static void RenderThirdLayerParameters(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    const unsigned int visiblePasses = VisiblePassCount(config);
    static const char* styles[] = { "标准", "自然", "电影感" };
    const auto& presets = kNrModelNames;
    const bool profilesLocked = DriverProxyProfilesLocked(config);
    if (visiblePasses >= 3u && profilesLocked)
        MenuText::TextWrapped("驱动代理模式暂不支持在游戏中切换模型和预设，已锁定相关选项与多次处理预设。");

    if (visiblePasses >= 3u)
    {
        ImGui::PushID(MenuText::StableLabel("第 3 次处理").c_str());
        ImGui::BeginDisabled(profilesLocked);
        InheritedProfileCombo("风格", &config->DlssNrPass3Style, styles, IM_ARRAYSIZE(styles));
        HelpMarker("模型与预设可分别继承第 1 次处理，或为本次处理指定选项。未启用本次处理时，选择会在之后启用时使用。");
        InheritedPresetCombo(config, 2u, &config->DlssNrPass3Preset, presets, IM_ARRAYSIZE(presets));
        ImGui::EndDisabled();
        HelpMarker("模型与预设可分别继承第 1 次处理，或为本次处理指定选项。未启用本次处理时，选择会在之后启用时使用。");
        const auto effective = Profiles::EffectivePassProfileFor(*config, 2u);
        const float scalarMax = Profiles::ScalarMaximum(effective.preset);
        ModelScalarSlider("整体强度", &config->DlssNrPass3Intensity, 0.0f, scalarMax, effective.tuning.intensity, "%.2f", true);
        ModelScalarSlider("局部结构", &config->DlssNrPass3LocalStructure, 0.0f, scalarMax, effective.tuning.structure, "%.2f", true);
        ModelScalarSlider("局部色调", &config->DlssNrPass3LocalTone, 0.0f, scalarMax, effective.tuning.tone, "%.2f", true);
        ImGui::PopID();
    }

    ImGui::PopItemWidth();
}

static void RenderSkinTargets(Config& config)
{
    std::array targets { &config.DlssNrSkinTargetRgb, &config.DlssNrExtraSkinTargets[0],
                         &config.DlssNrExtraSkinTargets[1], &config.DlssNrExtraSkinTargets[2] };
    CustomOptional<int>* freeTarget = nullptr;
    bool haveTarget = false;
    ImGui::PushID("nr.skin.targets");
    for (size_t i = 0; i < targets.size(); ++i)
    {
        auto& option = *targets[i];
        const int target = option.value_or_default();
        if (target < 0 || target > 0xFFFFFF)
        {
            if (!freeTarget)
                freeTarget = &option;
            continue;
        }
        haveTarget = true;
        float rgb[] = { ((target >> 16) & 255) / 255.f, ((target >> 8) & 255) / 255.f, (target & 255) / 255.f };
        ImGui::PushID(static_cast<int>(i));
        if (MenuText::ColorEdit3("目标颜色", rgb, ImGuiColorEditFlags_NoInputs))
        {
            const auto channel = [](float v) { return static_cast<int>(std::clamp(v, 0.f, 1.f) * 255.f + .5f); };
            option = (channel(rgb[0]) << 16) | (channel(rgb[1]) << 8) | channel(rgb[2]);
        }
        ImGui::SameLine();
        if (MenuText::SmallButton("删除"))
            option = -1;
        ImGui::PopID();
    }
    if (freeTarget && MenuText::SmallButton("添加目标颜色"))
    {
        *freeTarget = 0xE1B9B5;
        haveTarget = true;
    }
    if (haveTarget)
    {
        float range = config.DlssNrSkinTargetRange.value_or_default();
        if (MenuText::SliderFloat("选色范围", &range, .01f, .50f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
            config.DlssNrSkinTargetRange = range;
    }
    ImGui::PopID();
}

static void RenderColourAndLighting(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    NrMenuBreadcrumb("passes.colour.begin");

    {
        bool filter = config->DlssNrSkinProtection.value_or_default();
        if (MenuText::Checkbox("分别控制皮肤与环境", &filter))
            config->DlssNrSkinProtection = filter;
        HelpMarker("按颜色选择皮肤，分别调整皮肤和环境的最终 NR 效果。选择可能不准确，请检查预览。");
        ImGui::BeginDisabled(!filter);
        bool faithful = config->DlssNrSkinFaithful.value_or_default();
        if (MenuText::Checkbox("二游肤色高还原", &faithful))
            config->DlssNrSkinFaithful = faithful;
        HelpMarker("更贴近原画肤色，减弱过重的提亮与压暗。仍可调整下方滑条。暖色材质可能入选，眼白通常不在遮罩内。");
        if (faithful)
            RenderSkinTargets(*config);
        bool tone = config->DlssNrSkinToneEnabled.value_or_default();
        if (MenuText::Checkbox("允许肤色变化", &tone))
            config->DlssNrSkinToneEnabled = tone;
        HelpMarker("允许 NR 修改选中的皮肤颜色。关闭可保留原色，同时仍可改变细节。");
        const auto slider = [faithful](const char* label, auto& option, bool skin = false) {
            float v = option.value_or_default();
            if (MenuText::SliderFloat(label, &v, skin ? -1.0f : 0.0f, skin ? 20.0f : 1.0f, "%.2f",
                    ImGuiSliderFlags_AlwaysClamp) && std::isfinite(v))
                option = v;
            ImGui::SameLine();
            const std::string resetId = std::string("重置##") + label;
            if (MenuText::SmallButton(resetId.c_str(), !NextgenSliderStyle::IsDefault(v, 1.0f)))
                option = 1.0f;
            HelpMarker(skin && faithful
                ? "0 关闭这一项改动。数值越高改动越强，负值反向；高还原模式下明暗变化有上限。"
                : "此区域的 NR 强度。0 为无效果，1 为完整效果；皮肤可调 -1 至 20，负值反向，超过 1 增强。");
        };
        slider("皮肤细节／光照", config->DlssNrSkinDetail, true);
        ImGui::BeginDisabled(!tone);
        slider("皮肤颜色", config->DlssNrSkinColour, true);
        ImGui::EndDisabled();
        slider("环境细节／光照", config->DlssNrEnvironmentDetail);
        slider("环境颜色", config->DlssNrEnvironmentColour);
        bool preview = config->DlssNrShowSkinMask.value_or_default();
        if (MenuText::Checkbox("预览颜色遮罩", &preview))
            config->DlssNrShowSkinMask = preview;
        ImGui::EndDisabled();
    }

    ImGui::PopItemWidth();
}

// Process-local diagnostic capture. Only the capture API owns collection and file IO.


static void RenderDetectedColourFormat()
{
        const auto status = DlssNr::ReadColourEncodingStatus();
        // The line and the warning are wrapped and the warning comes and goes with the detected format: a fixed slot.
        if (MenuText::TreeNode("检测到的格式##colourEncoding"))
        {
            const float encodingSlot = StatusSlotBegin();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            MenuText::TextWrapped("%s", status.line.c_str());
            ImGui::PopStyleColor();
            if (!status.warning.empty())
            {
                // Wrapped: the sentence is longer than the menu is wide.
                ImGui::PushStyleColor(ImGuiCol_Text, NextgenUi::ReadableTextColor(ImVec4(1.0f, 0.85f, 0.3f, 1.0f)));
                MenuText::TextWrapped("%s", status.warning.c_str());
                ImGui::PopStyleColor();
            }
            StatusSlotEnd(encodingSlot, 5);
            ImGui::TreePop();
        }
}

// R844 diagnostic-only preview drawing: no backend textures or GPU uploads.
// Compare and Debug.
static void RenderDebugPage(Config* config, float menuResScale)
{
    ImGui::PushItemWidth(220.0f * menuResScale);

    // Keep the FG control above the long manual-capture panel and the NR-only
    // debug controls. It is a core Debug control, independent of NR enablement.
    RenderDetectedColourFormat();

    MenuText::SeparatorText("对比");

    // Freeze the frame the model works on, so a setting change re-renders it in place -- the only
    // clean way to A/B our own settings (a moving scene confounds every other comparison). See
    // design/frame-hold.md.
    bool held = config->DlssNrHoldFrame.value_or_default();
    if (MenuText::Checkbox("冻结输入帧", &held))
        config->DlssNrHoldFrame = held;

    HelpMarker("冻结 NR 输入以对比设置。HUD 可能继续更新，超分或光线重建变化不会显示。");

    if (MenuPages::Show(MenuPages::Category::Nonessential))
    {
        bool frameStats = config->DlssNrFrameStats.value_or_default();
        if (MenuText::Checkbox("记录画面亮度统计", &frameStats))
            config->DlssNrFrameStats = frameStats;

        HelpMarker("约每 2 秒将亮度统计写入 OptiScaler.log，用于诊断。");

        NrMenuBreadcrumb("debug.measure.begin");
        RenderMeasureDetail();
        NrMenuBreadcrumb("debug.measure.end");

        bool kernelProfile = config->DlssNrKernelProfile.value_or_default();
        if (MenuText::Checkbox("记录 NR 内核耗时", &kernelProfile))
            config->DlssNrKernelProfile = kernelProfile;

        HelpMarker("约每 4 秒将 NR GPU 耗时分布写入 OptiScaler.log，用于诊断。");

    }
    NrMenuBreadcrumb("debug.compare.begin");
    static const char* compareNames[] = { "关闭", "并排", "划线" };
    int compare = (int) config->DlssNrCompare.value_or_default();
    if (MenuText::Segmented("对比", &compare, compareNames, IM_ARRAYSIZE(compareNames)))
        config->DlssNrCompare = (uint32_t) compare;

    HelpMarker("比较原画与 NR 结果。并排模式容纳两张图；划线模式分隔一张全尺寸画面。");

    if (compare != 0)
    {
        bool swap = config->DlssNrCompareSwap.value_or_default();
        if (MenuText::Checkbox("交换左右", &swap))
            config->DlssNrCompareSwap = swap;
        HelpMarker("交换原画与 NR 的左右位置。");

        bool tags = config->DlssNrCompareTags.value_or_default();
        if (MenuText::Checkbox("显示两侧标签", &tags))
            config->DlssNrCompareTags = tags;

        HelpMarker("显示原画和 NR 的识别标签。");

        if (tags)
        {
            float tagScale = config->DlssNrTagScale.value_or_default();
            if (MenuText::SliderFloat("标签大小", &tagScale, 0.5f, 5.0f, "%.1fx"))
                config->DlssNrTagScale = std::clamp(tagScale, 0.5f, 5.0f);
        }

    }

    if (compare == 1)
    {
        float zoom = config->DlssNrCompareZoom.value_or_default();
        if (MenuText::SliderFloat("缩放", &zoom, 1.0f, 2.0f, "%.2f"))
            config->DlssNrCompareZoom = std::clamp(zoom, 1.0f, 2.0f);

        HelpMarker("仅并排模式使用。1 为显示完整画面，2 为填满两侧并裁剪边缘。");
    }

    if (compare == 2)
    {
        float split = config->DlssNrCompareSplit.value_or_default();
        if (MenuText::SliderFloat("分割位置", &split, 0.0f, 1.0f, "%.2f"))
            config->DlssNrCompareSplit = std::clamp(split, 0.0f, 1.0f);

        HelpMarker("分割线的位置。");
    }

    NrMenuBreadcrumb("debug.view.begin");
    static const char* debugNames[] = { "关闭", "代理输入（模型所见）", "模型原始输出",
                                        "放大的差异" };
    int debugView = (int) config->DlssNrDebugView.value_or_default();
    if (MenuText::Segmented("调试视图", &debugView, debugNames,
                            IM_ARRAYSIZE(debugNames)))
        config->DlssNrDebugView = (uint32_t) debugView;

    HelpMarker("显示模型输入、原始输出或放大 20 倍的差异；灰色表示无变化。");

    GuideDiagnosticsMenu::RenderPreviewStrip(config);

    // Independent, process-local raw preview demand on the ordinary Compare/Debug page.
    ImGui::PopItemWidth();
}

static HeaderBanner::Inputs HeaderInputs(Config* config, HeaderBanner::Feature feature, bool upscalerFiles)
{
    using namespace HeaderBanner;

    const auto& state = State::Instance();
    const NativeApi api = CurrentNativeApi();

    Inputs in;
    in.feature = feature;
    in.upscalerFiles = upscalerFiles;
    in.gameCallsUpscaler = NativeGameCallsUpscaler(api);
    in.mode = DlssNrNativeMode::FromKeys(
        { config->DlssNrNativeDepthFinder.value_or_default(), config->DlssNrNativeMotion.value_or_default(),
          config->DlssNrNativeInput.value_or_default(), config->DlssNrNativeUpscaler.value_or_default(),
          config->DlssNrNativeFrameGenerationOnly.value_or_default() });
    // Optical F5Low is for D3D11, D3D12 and Vulkan games, and only helps where NR is switched on and has not failed
    // this session.
    in.nrAvailable = config->DlssNrEnabled.value_or_default() && FailureReason()[0] == 0;
    in.f5lowNrOnlyRunning = NativeNrOnlyRunning(api);
    in.nrEnabled = config->DlssNrEnabled.value_or_default() && FailureReason()[0] == 0;
    in.frameGeneration = state.currentFG != nullptr && state.currentFG->IsActive() && !state.currentFG->IsPaused() &&
        (state.externalFrameGeneration || FGHooks::SwapchainHookStatus() == S_OK);
    return in;
}

bool RenderHeaderBanner(Config* config, HeaderBanner::Feature feature, bool upscalerFiles,
                        const std::string& upscalerNames, const std::string& backendName, const ImVec4& offerColour,
                        void (*upscalerFileChecks)())
{
    using namespace HeaderBanner;

    const NativeApi api = CurrentNativeApi();
    const Banner banner = Decide(HeaderInputs(config, feature, upscalerFiles));

    const auto hookStatus = FGHooks::SwapchainHookStatus();
    if (!State::Instance().externalFrameGeneration && config->FGEnabled.value_or_default() &&
        hookStatus != S_OK && hookStatus != HRESULT_FROM_WIN32(ERROR_NOT_READY))
        MenuText::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
            "FG 接入失败（0x%08X），需要重启后重试；NR 可继续使用。", static_cast<unsigned>(hookStatus));

    switch (banner.line)
    {
    case Line::Blank:
    case Line::Frozen:
    case Line::SelectUpscaler:
    case Line::NoFiles:
        return false; // the menu's own lines
    case Line::OfferWithFiles:
        MenuText::TextColored(
            offerColour,
            "F6 当前未接入游戏超分调用。已启用 %s 时请检查输入接入，或使用 Optical F5Low。",
            upscalerNames.c_str());
        break;
    case Line::OfferNoFiles:
        MenuText::TextColored(offerColour, "F6 尚未检测到可用的超分输入，Optical F5Low 仍可独立运行 NR。");
        break;
    case Line::F5LowNrAndFrameGen:
        MenuText::TextDisabled("Optical F5Low：对最终画面运行 NR 与插帧（%s 稳定画面）。",
                            backendName.c_str());
        break;
    case Line::F5LowNrNoFrameGen:
        MenuText::TextDisabled("Optical F5Low：对最终画面运行 NR（%s 稳定画面），插帧关闭。",
                            backendName.c_str());
        break;
    case Line::F5LowFrameGenNoNr:
        MenuText::TextDisabled("Optical F5Low：对最终画面插帧（%s 稳定画面），NR 关闭。",
                            backendName.c_str());
        break;
    case Line::F5LowStabiliser:
        MenuText::TextDisabled("Optical F5Low：%s 稳定画面，NR 与插帧均关闭。",
                            backendName.c_str());
        break;
    case Line::F5LowNrOnly:
        MenuText::TextDisabled("Optical F5Low：对最终画面运行 NR。");
        break;
    case Line::F5LowStandsAside:
        MenuText::TextDisabled("游戏已调用超分接口，Optical F5Low 让出控制。");
        break;
    case Line::F5LowStatus:
        MenuText::TextDisabled("Optical F5Low：");
        ImGui::SameLine();
        NativeMotionStatus(api);
        break;
    }

    if (banner.line == Line::OfferWithFiles || banner.line == Line::OfferNoFiles)
    {
        // File checks stay lazy and attach to the offer text itself.
        if (MenuText::ItemHelpHovered() && ImGui::BeginTooltip())
        {
            MenuText::TextUnformatted("菜单和加载画面也可能不调用超分接口，因此此状态可在那里出现。\nOptical F5Low 在最终画面上运行 NR，可与游戏超分配合，也可独立运行。");

            if (banner.line == Line::OfferWithFiles && upscalerFileChecks != nullptr)
            {
                ImGui::Spacing();
                upscalerFileChecks();
            }

            ImGui::EndTooltip();
        }
    }

    if (banner.action != Action::None)
    {
        ImGui::SameLine();

        if (MenuText::SmallButton(banner.action == Action::UseF5Low ? "启用 Optical F5Low##headerf5low"
                                                                 : "Optical F5Low 设置##headerf5low"))
            MenuPages::RequestPage(MenuPages::Page::Upscaler);
    }

    return true;
}

void RenderF5LowInUpscaler(Config* config, bool defaultOpen)
{
    if (config == nullptr)
        return;

    const auto tr = [](const char* cn, const char* en) { return NextgenUi::English() ? en : cn; };
    const ImGuiTreeNodeFlags flags = defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0;
    if (NextgenSection::Header(tr("Optical F5Low（无超分／TAA 输入时兜底）###f5low-sr",
                                   "Optical F5Low (fallback when no upscaler / TAA)###f5low-sr"), flags))
    {
        const NrCommon nr = ReadNrCommon(config);
        RenderF5LowPage(config, nr);
    }
}

void RenderF5LowUpscalerNote()
{
    MenuText::TextWrapped(
        "由 Optical F5Low 驱动：游戏未调用超分接口，此超分以相同尺寸运行来稳定画面。");

    ImGui::Spacing();
}

void RenderF5LowFrameGenHint(Config* config, bool noUpscalerFeature)
{
    using namespace HeaderBanner;

    // The same offer as the header's: only where Optical F5Low is off, NR can run and the game makes no upscaler call.
    if (!noUpscalerFeature || Decide(HeaderInputs(config, Feature::None, false)).action != Action::UseF5Low)
        return;

    MenuText::TextWrapped("游戏没有调用超分接口？Optical F5Low 的 NR＋超分与插帧模式可提供插帧输入。");

    if (MenuText::SmallButton("启用 Optical F5Low##framegenhint"))
        MenuPages::RequestPage(MenuPages::Page::Upscaler);

    ImGui::Spacing();
}

void UpdateF5LowHint(Config* config)
{
    // Star Rail input-profile state belongs in its settings page. Do not draw
    // a permanent top-right overlay; profile activation and direction flags are unchanged.

    // Once per session, and never again after it has been shown or once a game upscaler is in play.
    static bool shown = false;
    static double quietMs = 0.0;
    static double lastCallMs = 0.0;

    if (shown || !config->F5LowHint.value_or_default())
        return;

    // Real time between presents (ImGui's DeltaTime stands still while no menu frame is drawn)
    const double now = Util::MillisecondsNow();
    const double stepMs = lastCallMs > 0.0 ? now - lastCallMs : 0.0;
    lastCallMs = now;

    const auto feature = State::Instance().currentFeature;
    const bool noFeature = feature == nullptr || !feature->IsInited();

    // The header's offer: Optical F5Low off, NR available, no upscaler call from the game, and no upscaler running.
    const bool offerStands =
        noFeature && HeaderBanner::Decide(HeaderInputs(config, HeaderBanner::Feature::None, false)).action ==
                         HeaderBanner::Action::UseF5Low;

    // A minute of the game running with the offer standing (a loading stall counts little): see HeaderBanner.h
    quietMs = HeaderBanner::HintQuietAfter(quietMs, offerStands, stepMs);

    if (!HeaderBanner::HintDue(quietMs))
        return;

    shown = true;
    ImGui::InsertNotification({ ImGuiToastType::Info, 15000, "%s",
        MenuText::Translate("F6 当前未接入游戏超分调用。\n若游戏已启用超分，请检查输入接入。光学 F5Low 也可独立运行 NR：打开菜单，神经渲染，光学 F5Low。").c_str() });
}

static void RenderUnsortedPage(Config* config, float menuResScale)
{
    const auto passes = VisiblePassCount(config);
    if (passes >= 4u)
    {
        RenderRemainingPasses(config, menuResScale);
        for (unsigned pass = 3; pass < passes; ++pass)
            RenderLayerLook(config, pass);
    }
}

void RenderMenu(Config* config, float menuResScale, MenuPages::Page page)
{
    using MenuPages::Page;
    if (MenuPages::NavigationPage(page) == Page::ProFilters)
    {
        using Path = HoYoShadeControls::BeforeSrPath;
        const auto api = CurrentNativeApi();
        const auto& state = State::Instance();
        static const auto game = GameRouting::IdentifyExecutable(Util::ExePath().native());
        auto beforeSrPath = Path::Unavailable;
        if (api == NativeApi::Dx11)
            beforeSrPath = state.swapchainInteropApi == SwapchainInteropApi::Dx11wDx12 ? Path::Dx11wDx12 : Path::Dx11Native;
        else if (api == NativeApi::Dx12 && state.swapchainApi == API::DX12 &&
                 state.swapchainInteropApi == SwapchainInteropApi::None && game == GameRouting::Identity::ZenlessZoneZero)
            beforeSrPath = Path::Dx12External;
        HoYoShadeControls::Render(config, api == NativeApi::Vulkan, beforeSrPath);
        return;
    }
    static int previousFrame = -1;
    const int frame = ImGui::GetFrameCount();
    nrMenuTraceActive = false;
    if (nrMenuTraceFramesRemaining > 0 &&
        (previousFrame < 0 || frame != previousFrame + 1 || nrMenuTracePage != page ||
         ImGui::IsMouseClicked(ImGuiMouseButton_Left)))
    {
        --nrMenuTraceFramesRemaining;
        nrMenuTraceActive = true;
    }
    previousFrame = frame;
    nrMenuTracePage = page;

    if (MenuPages::NavigationPage(page) == Page::NrStatus)
        RenderEnableToggle(config);
    NrMenuBreadcrumb("common.begin");
    const NrCommon nr = ReadNrCommon(config);
    NrMenuBreadcrumb("common.end");

    switch (MenuPages::NavigationPage(page))
    {
    case Page::NrStatus:
    {
        const auto tr = [](const char* cn, const char* en) { return NextgenUi::English() ? en : cn; };
        RenderNrStartupStatus(config, nr);
        RenderPlacementControl(config, nr);
        RenderPassCount(config, menuResScale);
        RenderSharedResolution(config, menuResScale);
        RenderOutputPage(config, menuResScale, nr);
        RenderInputExtras(config, menuResScale, nr);
        RenderColourAndLighting(config, menuResScale);
        if (NextgenSection::Header(tr("高级选项与方向修正###nr-options-adv",
                                       "Advanced options & orientation###nr-options-adv")))
        {
            RenderOptionsPage(config, menuResScale, nr);
        }
        break;
    }
    case Page::NrLook:
        RenderGlobalLookPage(config);
        break;
    case Page::NrLayer1:
    {
        const auto tr = [](const char* cn, const char* en) { return NextgenUi::English() ? en : cn; };
        RenderLayerResolution(config, 0u);
        RenderFirstLayerParameters(config, menuResScale);
        RenderLayerLook(config, 0u);
        if (NextgenSection::Header(tr("上采样（所有层共享）###nr-shared-upsampling", "Upsampling (shared across layers)###nr-shared-upsampling")))
        {
            RenderSharedUpsampling(config, menuResScale, nr);
        }
        break;
    }
    case Page::NrLayer2:
        if (VisiblePassCount(config) >= 2u)
        {
            RenderLayerResolution(config, 1u);
            RenderLayerLook(config, 1u);
            NextgenNrLayers::SecondLayerControls([&] { RenderSecondLayerParameters(config, menuResScale); });
        }
        break;
    case Page::NrLayer3:
        if (VisiblePassCount(config) >= 3u)
        {
            RenderLayerResolution(config, 2u);
            RenderThirdLayerParameters(config, menuResScale);
            RenderLayerLook(config, 2u);
        }
        break;
    case Page::NrUnsorted:
        RenderUnsortedPage(config, menuResScale);
        break;
    case Page::NrReuse:
    {
        const MenuText::ScopedSeparatorOmission heading(NextgenUi::English() ? "Multi-frame NR reuse" : "多帧NR复用");
        RenderReusePage(config, menuResScale);
        break;
    }
    case Page::Hdr:
    {
        const MenuText::ScopedSeparatorOmission heading("HDR");
        RenderHdrPage(config, menuResScale);
        break;
    }
    case Page::Debug:
        RenderDebugPage(config, menuResScale);
        break;
    default:
        IM_ASSERT(false && "not a Neural Rendering page");
        break;
    }
    nrMenuTraceActive = false;
}

} // namespace DlssNr

bool NextgenNrLayers::IsVisible(unsigned int layer)
{
    const Config* config = Config::Instance();
    return config != nullptr && layer >= 1u && layer <= DlssNr::VisiblePassCount(config);
}
