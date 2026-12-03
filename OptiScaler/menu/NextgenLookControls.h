#pragma once
#include "UiLocalization.h"
#include <dlssnr/LayerLookProfile.h>
#include <algorithm>
#include <cmath>

// UI-only allowlist. Config remains owned by F5 and the existing Live Look consumer.
// A template lets the headless fixture compile this exact renderer without GPU/provider headers.
namespace NextgenLookControls
{
// Raw input/model/difference views return before the final Look resolve. A
// deliberate Look edit should show its result; merely visiting a page must not
// change the selected diagnostic view or enable NR.
template<class ConfigType, class Option, class Value>
inline void CommitEdit(ConfigType* config, Option& option, const Value& value)
{
    option = value;
    config->DlssNrDebugView = uint32_t{0};
}

template<class ConfigType> inline void RenderPreviewNotice(ConfigType* config)
{
    if (config->DlssNrDebugView.value_or_default() == 0u) return;
    const auto tr = [](const char* cn, const char* en) { return NextgenUi::English() ? en : cn; };
    MenuText::TextWrapped("%s", tr("当前显示 NR 诊断预览，最终 Look 不可见。调整 Look 参数时会返回最终效果。",
        "An NR diagnostic view is active; final Look is hidden. Editing Look returns to the final result."));
    if (MenuText::SmallButton(tr("查看最终效果###lookFinalView", "Show final result###lookFinalView")))
        config->DlssNrDebugView = uint32_t{0};
}

inline bool EnableCheckbox(const char* label, bool* enabled)
{
    const std::string stable = std::string(label) + "###f5LookEnabled";
    return MenuText::Checkbox(stable.c_str(), enabled);
}

template<class ConfigType> inline void RenderFinalParameters(ConfigType* config)
{
    if (!config) return;
    const auto tr = [](const char* cn, const char* en) { return NextgenUi::English() ? en : cn; };
    const bool open = ImGui::CollapsingHeader(tr("最终 Look 参数###f5Look", "Final Look parameters###f5Look"),
        ImGuiTreeNodeFlags_DefaultOpen);
    MenuText::ItemHelp(ImGui::IsItemHovered(), tr("拖动滑条调整常用范围，点击数值可输入超出范围的值。",
        "Drag within the usual range, or click the number to enter values outside it."));
    if (!open) return;
    DlssNr::LayerLook::Visit(*config, [&](unsigned i, auto& option) {
        const auto& p = DlssNr::LayerLook::Parameters[i];
        const std::string id = std::string("Look") + p.key;
        ImGui::PushID(id.c_str());
        float value = option.value_or_default();
        const std::string label = std::string(tr(p.cn, p.en)) + "###value";
        if (MenuText::SliderFloat(label.c_str(), &value, p.low, p.high, "%.2f", 0,
                i >= 8u && i <= 10u ? tr("不限", "Unlimited") : nullptr) && std::isfinite(value))
            CommitEdit(config, option, value);
        ImGui::SameLine();
        if (MenuText::SmallButton(tr("重置###reset", "Reset###reset"), !NextgenSliderStyle::IsDefault(value, p.neutral)))
            CommitEdit(config, option, p.neutral);
        ImGui::PopID();
    });
}

template<class ConfigType> inline void RenderLayer(ConfigType* config, unsigned layer, unsigned activePassCount, bool allowIndependent = true)
{
    if (!config || layer >= std::min(activePassCount, DlssNr::MaxPassCount)) return;
    if (!allowIndependent || !config->DlssNrLayerLookMode.value_or_default())
        return;
    const auto tr = [](const char* cn, const char* en) { return NextgenUi::English() ? en : cn; };
    RenderPreviewNotice(config);
    ImGui::PushID("globalLayerLook"); ImGui::PushID(static_cast<int>(layer));
    const std::string title=(NextgenUi::English()?"Layer "+std::to_string(layer+1)+" Look":
        "第 "+std::to_string(layer+1)+" 层 Look")+"###layerLook";
    if (ImGui::CollapsingHeader(title.c_str(),layer==0?ImGuiTreeNodeFlags_DefaultOpen:0))
    {
        auto& storage=config->DlssNrLayerLooks[layer];
        if (layer!=0)
        {
            bool enabled=storage.DlssNrLookMode.value_or_default();
            if (EnableCheckbox(tr("启用本层 Look", "Enable Look for this layer"),&enabled))
                CommitEdit(config, storage.DlssNrLookMode, enabled);
        }
        unsigned inherit=std::min(storage.inherit.value_or_default(),2u);
        if (layer>0)
        {
            int source=static_cast<int>(inherit);
            const char* sourceItems[] = {
                tr("本层独立参数", "Local"),
                tr("继承第一层参数", "Inherit layer 1"),
                tr("继承上一层参数", "Inherit previous layer"),
            };
            if (MenuText::Combo(tr("参数来源","Parameter source"),&source, sourceItems, 3))
                CommitEdit(config, storage.inherit, inherit=static_cast<unsigned>(source));
            MenuText::ItemHelp(ImGui::IsItemHovered(), tr("勾选独立调整可覆盖单项，其余跟随来源；重置恢复继承并保留本地值。",
                "Override individual parameters; the rest follow the source. Reset restores inheritance and keeps local values."));
        }
        MenuText::SeparatorText(tr("本层 Look 的 UI 遮罩请求", "UI mask request for this Look"));
        unsigned uiMask = DlssNr::LayerLook::BoundUiMask(storage.uiMask.value_or_default());
        const char* maskLabels[] = { tr("不使用遮罩", "No mask"), tr("保护真实 UI", "Protect real UI"),
            tr("继承第一层", "Inherit layer 1"), tr("继承上一层", "Inherit previous layer") };
        ImGui::PushID("lookUiMask");
        for (unsigned choice = 0; choice < (layer == 0 ? 2u : 4u); ++choice)
        {
            if (choice != 0) ImGui::SameLine();
            if (MenuText::RadioButton(maskLabels[choice], uiMask == choice))
                CommitEdit(config, storage.uiMask, uiMask = choice);
        }
        ImGui::PopID();
        const bool protectsUi = DlssNr::LayerLook::ResolveUiMask(*config, layer);
        MenuText::TextWrapped("%s", protectsUi
            ? tr("有效请求：仅保护本层 Look 的真实 UI；不更改 NR 模型的全局遮罩。",
                 "Effective request: protect real UI from this Look only; the NR model's global mask is unchanged.")
            : tr("有效请求：本层 Look 不使用 UI 遮罩。", "Effective request: this Look uses no UI mask."));
        MenuText::ItemHelp(ImGui::IsItemHovered(), tr("请求不代表保护完成。需要已启用的滤镜遮罩订阅、同帧真实 draw 遮罩与原生像素坐标；缺少资源、shader 支持或兼容契约时拒绝本帧处理链。",
            "A request is not completed protection. It requires the enabled filter-mask subscription, a real same-frame draw mask and native pixel coordinates. Missing resources, shader support or a compatible contract refuse this frame's chain."));
        const bool inherited = layer > 0 && inherit != 0;
        uint32_t overrides = DlssNr::LayerLook::Overrides(storage);
        if (MenuText::Button(tr("重置本层参数","Reset layer parameters")))
        {
            CommitEdit(config, storage.overrides, overrides = 0u);
            if (!inherited)
                DlssNr::LayerLook::Visit(storage, [](unsigned i, auto& option) {
                    option = DlssNr::LayerLook::Parameters[i].neutral;
                });
        }
        auto effective = DlssNr::LayerLook::Resolve(*config, layer);
        DlssNr::LayerLook::Visit(storage, [&](unsigned i, auto& option) {
            const auto& p = DlssNr::LayerLook::Parameters[i];
            const uint32_t bit = uint32_t{1} << i;
            ImGui::PushID(static_cast<int>(i));
            bool local = !inherited || (overrides & bit) != 0;
            if (inherited)
            {
                if (MenuText::CheckboxInline(tr("独立调整###override", "Override###override"), &local))
                {
                    // Start from the current inherited answer: enabling an override
                    // alone must not jump to a dormant/default local value.
                    if (local) option = effective.values[i];
                    overrides = local ? overrides | bit : overrides & ~bit;
                    CommitEdit(config, storage.overrides, overrides);
                    effective = DlssNr::LayerLook::Resolve(*config, layer);
                }
                ImGui::SameLine();
            }
            ImGui::BeginDisabled(!local);
            float value = effective.values[i];
            if (MenuText::SliderFloat(tr(p.cn,p.en),&value,p.low,p.high,"%.2f",0) && std::isfinite(value))
                CommitEdit(config, option, value);
            ImGui::EndDisabled();
            ImGui::SameLine();
            const bool canReset = inherited ? ((overrides & bit) != 0) : !NextgenSliderStyle::IsDefault(value, p.neutral);
            if (MenuText::SmallButton(tr("重置","Reset"), canReset))
            {
                if (inherited)
                {
                    overrides &= ~bit;
                    CommitEdit(config, storage.overrides, overrides);
                }
                else CommitEdit(config, option, p.neutral);
            }
            ImGui::PopID();
        });
    }
    ImGui::PopID(); ImGui::PopID();
}

template<class ConfigType> inline void RenderGlobal(ConfigType* config, bool allowIndependent)
{
    if (!config) return;
    RenderPreviewNotice(config);
    const auto tr=[](const char* cn,const char* en){return NextgenUi::English()?en:cn;};
    MenuText::SeparatorText(tr("Look 设置","Look settings"));
    bool independent=allowIndependent && config->DlssNrLayerLookMode.value_or_default();
    if (allowIndependent && MenuText::Checkbox(tr("逐层独立 Look###globalLayerMode","Independent per-layer Look###globalLayerMode"),&independent))
        CommitEdit(config, config->DlssNrLayerLookMode, independent);
    if (allowIndependent)
        MenuText::ItemHelp(ImGui::IsItemHovered(), tr("各处理层编辑自己的 Look，最终合成不再叠加全局 Look。",
            "Each active layer owns its Look. Final composition does not add a global Look."));
    if (!independent)
        RenderFinalParameters(config);
}
} // namespace NextgenLookControls
