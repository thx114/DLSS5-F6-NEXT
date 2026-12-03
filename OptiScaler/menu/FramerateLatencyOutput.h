#pragma once

#include <Config.h>
#include <menu/UiLocalization.h>
#include <misc/IdentifyGpu.h>
#include <native/LowLatencyOutputPolicy.h>
#include <nvapi/fakenvapi.h>

namespace FramerateLatencyMenu
{
inline void RenderOutput(Config* config, bool inputOff)
{
    using namespace native::lowlatency::output;

    const auto& state = State::Instance();
    const auto vendor = IdentifyGpu::getCachedPrimaryGpu().vendorId;
    const bool d3d12 = state.swapchainApi == API::DX12 && state.swapchainInteropApi == SwapchainInteropApi::None;
    const bool knownApi = state.swapchainApi == API::DX11 || state.swapchainApi == API::DX12 ||
                          state.swapchainApi == API::Vulkan;
    const bool fakenvapiMain = fakenvapi::isUsingAsMainNvapi();
    const bool externalPacer = state.externalFrameGeneration || state.rtssReflexInjection;

    Context context;
    if (vendor == VendorId::Nvidia && !fakenvapiMain)
        context.route = Route::DriverReflex;
    else if ((vendor == VendorId::Intel || vendor == VendorId::AMD) && fakenvapiMain && knownApi && !externalPacer)
        context.route = Route::FakenvapiReplacement;

    context.xefg = state.activeFgOutput == FGOutput::XeFG;
    context.standaloneXellSupported = vendor == VendorId::Intel && d3d12 && !externalPacer &&
                                     state.activeFgOutput != FGOutput::DLSSG;
    context.inputOff = inputOff;

    const bool forceXellActive = config->ForceXeLL.value_or_default() || state.activeFgInput == FGInput::ForceXeLL;
    const Flags requested { config->ForceXeLL.value_for_config().value_or(false),
                            config->FN_ForceLatencyFlex.value_for_config().value_or(false) };
    const auto selection = Select(context, forceXellActive, requested);

    const bool english = NextgenUi::English();
    const char* autoLabel = context.route == Route::DriverReflex
                                ? (english ? "Auto (prefer NVIDIA Reflex)" : "自动（优先 NVIDIA Reflex）")
                                : (english ? "Auto" : "自动");
    const char* xellLabel = context.xefg && !forceXellActive && !requested.forceXell
                                ? (english ? "XeLL (required by XeFG)" : "XeLL（XeFG 必需）")
                                : (english ? "Standalone XeLL" : "独立 XeLL");
    const char* preview = selection.shown == Choice::XeLL ? xellLabel :
                          selection.shown == Choice::LatencyFlex ? "LatencyFlex" : autoLabel;

    ImGui::BeginDisabled(!selection.autoAvailable);
    if (MenuText::BeginCombo(english ? "Low latency output###frameratelatencyoutput"
                                    : "低延迟输出###frameratelatencyoutput", preview))
    {
        const auto option = [&](Choice choice, const char* label, const char* help)
        {
            if (!selection.Allows(choice))
                return;

            const bool selected = selection.shown == choice;
            if (MenuText::Selectable(label, selected) && !selected)
            {
                const auto plan = PlanWrite(choice, forceXellActive);
                config->ForceXeLL.stage_for_config(plan.flags.forceXell);
                if (plan.stageLatencyFlex)
                    config->FN_ForceLatencyFlex.stage_for_config(plan.flags.forceLatencyFlex);
                else
                    config->FN_ForceLatencyFlex = plan.flags.forceLatencyFlex;
            }
            if (selected)
                ImGui::SetItemDefaultFocus();
            MenuText::ItemHelp(help);
        };

        option(Choice::Auto, autoLabel, english ? "Keep the existing automatic output routing."
                                               : "保留现有的自动输出路径。");
        option(Choice::XeLL, xellLabel, english ? "Uses the existing Force XeLL path without OptiScaler frame generation. Save the INI and restart."
                                               : "使用现有的强制 XeLL 路径，不启用 OptiScaler 插帧。保存 INI 并重启后生效。");
        option(Choice::LatencyFlex, "LatencyFlex", english ? "Use LatencyFlex on the existing fakenvapi route."
                                                            : "在现有 fakenvapi 路径上使用 LatencyFlex。");
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();

    if (selection.restartPending)
        MenuText::TextDisabled(english ? "Standalone XeLL changes require saving the INI and restarting."
                                       : "独立 XeLL 变更需保存 INI 并重启。");
}
}
