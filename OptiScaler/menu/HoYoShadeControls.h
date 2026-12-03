#pragma once
#include "HoYoShadeLocalization.h"
#include "NextgenSection.h"
#include "NextgenWidgets.h"
#include "UiLocalization.h"
#include <integration/HoYoShade.h>
#include <integration/HoYoShadeEditor.h>
#include <dlssnr/DlssNrFeature_Dx12.h>
#include <ui_mask/DrawUiMask.h>
#include <algorithm>
#include <array>
#include <limits>
#include <type_traits>

// Explicit controls publish live requests; real render owners apply them.
namespace HoYoShadeControls
{
namespace L10n = HoYoShade::Localization;

inline const char* StageLabel(unsigned stage, bool english)
{
    switch (stage)
    {
    case 1: return english ? "Before super resolution" : "超分之前";
    case 2: return english ? "Before neural rendering" : "NR 之前";
    case 3: return english ? "Final output" : "最终输出";
    default: return english ? "Unknown stage" : "未知位置";
    }
}

inline const char* ReasonLabel(HoYoShade::Reason reason, bool english)
{
    using HoYoShade::Reason;
    switch (reason)
    {
    case Reason::Disabled: return english ? "F6 filter processing is off" : "F6 滤镜处理已关闭";
    case Reason::CorePending: return english ? "Waiting for HoYoShade" : "等待 HoYoShade";
    case Reason::CoreMissing: return english ? "HoYoShade core was not loaded" : "未加载 HoYoShade 核心";
    case Reason::NoRuntime: return english ? "Waiting for an effect runtime" : "等待滤镜运行环境";
    case Reason::SelectionUnavailable:
    case Reason::SelectionPending: return english ? "Selected effects are not ready" : "所选滤镜尚未就绪";
    case Reason::UnsupportedApi: return english ? "This rendering path is unavailable" : "此渲染路径暂不可用";
    case Reason::AmbiguousRuntime:
    case Reason::NaturalUnavailable: return english ? "Effect source could not be identified" : "无法确定滤镜来源";
    case Reason::UnsupportedFormat: return english ? "Unsupported input format" : "不支持此输入格式";
    case Reason::ColorSpaceUnknown: return english ? "Input colour encoding could not be verified" : "输入颜色编码未经确认";
    case Reason::RequiredDepthUnavailable: return english ? "No usable depth for this frame" : "本帧没有可用的深度";
    case Reason::EffectOrderInvalid: return english ? "Effect dependency or order is invalid" : "滤镜依赖或顺序不正确";
    case Reason::EffectInputsPending: return english ? "Preparing MXAO inputs" : "正在预热 MXAO 输入";
    case Reason::OtherStage: return english ? "A different placement is selected" : "当前选择了其他位置";
    case Reason::DuplicateFrame: return english ? "This source frame was already processed" : "此来源帧已处理";
    case Reason::ExecutionUnverified: return english ? "Stage execution has not been verified" : "尚未验证此阶段的执行";
    case Reason::ProducerUnsubmitted: return english ? "Waiting for the source queue submission" : "等待来源队列提交";
    case Reason::EffectBatchPending: return english ? "Waiting for the previous effect batch" : "等待上一批滤镜处理完成";
    case Reason::ListUnobserved: return english ? "Source command list not verified" : "尚未确认来源命令列表";
    case Reason::UnknownFrame: return english ? "Source frame not identified" : "尚未识别来源帧";
    case Reason::StateUnknown: return english ? "Input colour resource state unknown" : "输入颜色资源状态未知";
    case Reason::EffectsInactive: return english ? "No active filter; input unchanged" : "没有启用的滤镜，输入保持原样";
    case Reason::ExternalResetPending: return english ? "Waiting for the game command list to reset" : "等待游戏命令列表重置";
    case Reason::ExternalBindingsUnknown: return english ? "Filter skipped: game command-list bindings cannot be restored" : "已跳过滤镜：无法还原游戏命令列表的绑定";
    case Reason::ExternalRenderPass: return english ? "Filter skipped inside a game render pass" : "游戏渲染通道内已跳过滤镜";
    case Reason::ExternalQuery: return english ? "Filter skipped inside a game query" : "游戏查询期间已跳过滤镜";
    default: return HoYoShade::Text(reason);
    }
}

inline const char* MaskLabel(DrawUiMask::Lifecycle state,bool english)
{
    using DrawUiMask::Lifecycle;
    switch(state) {
    case Lifecycle::Pending:return english?"Pending submission (recorded)":"等待提交（已记录命令）";
    case Lifecycle::Submitted:return english?"Submitted; GPU completion pending":"已提交，等待 GPU 完成";
    case Lifecycle::Completed:return english?"GPU use completed":"GPU 消费已完成";
    case Lifecycle::Quarantined:return english?"Quarantined; completion unknown":"已隔离，完成未知";
    default:return english?"Completion unknown":"完成未知";
    }
}
inline void RenderMaskStatus(bool english)
{
    const auto tr=[english](const char* cn,const char* en){return english?en:cn;};
    const auto status=DrawUiMask::ReadLifecycle();
    MenuText::SeparatorText(tr("真实 UI 遮罩消费","Real UI mask consumers"));
    if(!status.readable) {
        MenuText::TextWrapped("%s",tr("消费状态暂不可读。","Consumer observations are temporarily unavailable."));return;
    }
    if(!status.enabled) {
        MenuText::TextWrapped("%s",tr("遮罩未启用或当前来源不受支持。","Mask disabled or current source unsupported."));return;
    }
    const char* labels[]={"NR",english?"Filters":"滤镜"};
    for(unsigned i=0;i<status.consumers.size();++i) {
        const auto& h=status.consumers[i];const auto& r=h.latest;
        if(!r.capture || r.configuration!=status.configuration) {
            MenuText::TextWrapped("%s: %s",labels[i],tr("暂无当前设置的消费回执","No use receipt for current settings"));continue;
        }
        MenuText::TextWrapped("%s: %s",labels[i],MaskLabel(r.state,english));
        // These scalar IDs describe this observation, never a resource address
        // to inspect or readiness authority. Older completion has its own row.
        MenuText::TextWrapped(tr("捕获 %llu / 帧 %llu / 来源周期 %llu / 提交 %llu",
                                "Capture %llu / frame %llu / source epoch %llu / submission %llu"),
            (unsigned long long)r.capture,(unsigned long long)r.frame,(unsigned long long)r.epoch,(unsigned long long)r.submission);
        if(h.completed.capture && h.completed.configuration==r.configuration &&
           h.completed.context==r.context && h.completed.capture!=r.capture)
            MenuText::TextWrapped(tr("最近确认完成：捕获 %llu / 帧 %llu","Last confirmed complete: capture %llu / frame %llu"),
                (unsigned long long)h.completed.capture,(unsigned long long)h.completed.frame);
        if(h.quarantined.capture && h.quarantined.configuration==r.configuration &&
           h.quarantined.context==r.context && h.quarantined.capture!=r.capture)
            MenuText::TextWrapped(tr("最近隔离：捕获 %llu / 帧 %llu（完成未知）","Last quarantine: capture %llu / frame %llu (completion unknown)"),
                (unsigned long long)h.quarantined.capture,(unsigned long long)h.quarantined.frame);
    }
    MenuText::TextWrapped("%s",tr("回执仅指对应消费者的资源使用完成；画面正确性仍需实测。",
        "Receipts cover that consumer's resource use; image correctness still needs in-game observation."));
}

enum class BeforeSrPath { Unavailable, Dx11Native, Dx11wDx12, Dx12External };

inline bool EditUniform(const HoYoShade::Editor::Uniform& uniform, const L10n::Text* localized,
                        HoYoShade::Editor::Value& value)
{
    const char* label = L10n::Label(localized, uniform.label.empty() ? uniform.name.c_str() : uniform.label.c_str());
    const auto key = std::string(label) + "###value";
    return std::visit([&](auto& values) {
        using T = typename std::decay_t<decltype(values)>::value_type;
        if constexpr (std::is_same_v<T, uint8_t>) {
            bool changed = false;
            for (size_t i = 0; i < values.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                const auto title = values.size() == 1 ? key : std::string(label) + " [" + std::to_string(i) + "]###value";
                bool flag = values[i] != 0;
                if (ImGui::Checkbox(title.c_str(), &flag)) { values[i] = flag; changed = true; }
                ImGui::PopID();
            }
            return changed;
        } else {
            if constexpr (!std::is_same_v<T, float>) {
                if (values.size() == 1 && !uniform.choices.empty() && (uniform.widget == "combo" || uniform.widget == "radio" || uniform.widget == "list")) {
                    const size_t current = static_cast<size_t>(values[0]);
                    const auto labelFor = [&](size_t i) {
                        const auto& choice = uniform.choices[i];
                        return L10n::Label(localized ? L10n::Find(L10n::Choices, choice) : nullptr, choice.c_str());
                    };
                    bool changed = false;
                    if (ImGui::BeginCombo(key.c_str(), current < uniform.choices.size() ? labelFor(current) : "?")) {
                        for (size_t i = 0; i < uniform.choices.size(); ++i) {
                            ImGui::PushID(static_cast<int>(i));
                            const auto option = std::string(labelFor(i)) + "###option";
                            if (ImGui::Selectable(option.c_str(), i == current)) {
                                values[0] = static_cast<T>(i); changed = true;
                            }
                            ImGui::PopID();
                        }
                        ImGui::EndCombo();
                    }
                    return changed;
                }
            }
            if constexpr (std::is_same_v<T, float>) {
                if (uniform.widget == "color" && values.size() == 3) return ImGui::ColorEdit3(key.c_str(), values.data());
                if (uniform.widget == "color" && values.size() == 4) return ImGui::ColorEdit4(key.c_str(), values.data());
            }
            constexpr auto type = std::is_same_v<T, float> ? ImGuiDataType_Float :
                std::is_same_v<T, int32_t> ? ImGuiDataType_S32 : ImGuiDataType_U32;
            const auto limit = [](double v) { return static_cast<T>(std::clamp(v,
                double((std::numeric_limits<T>::lowest)()), double((std::numeric_limits<T>::max)()))); };
            const T low = limit(uniform.min.value_or(0)), high = limit(uniform.max.value_or(0));
            const bool bounded = uniform.min && uniform.max && low < high;
            // ImGui's slider arithmetic requires 32-bit bounds within half of the type's range.
            const bool slider = bounded && (uniform.widget == "slider" || uniform.widget == "drag") &&
                low >= (std::numeric_limits<T>::lowest)() / T(2) && high <= (std::numeric_limits<T>::max)() / T(2);
            const float step = static_cast<float>(uniform.step.value_or(std::is_same_v<T, float> ? 0.01 : 1.0));
            bool changed = false;
            if (!uniform.rows) return false;
            const size_t width = (std::min)(size_t(uniform.rows), size_t(4));
            for (size_t i = 0; i < values.size(); i += width) {
                ImGui::PushID(static_cast<int>(i));
                const auto title = values.size() <= width ? key : std::string(label) + " [" + std::to_string(i) + "]###value";
                const int n = static_cast<int>((std::min)(width, values.size() - i));
                const auto ptr = values.data() + i;
                if (slider)
                    changed |= ImGui::SliderScalarN(title.c_str(), type, ptr, n, &low, &high, nullptr);
                else if (uniform.widget == "drag")
                    changed |= ImGui::DragScalarN(title.c_str(), type, ptr, n, step > 0 ? step : 1.0f,
                        bounded ? &low : nullptr, bounded ? &high : nullptr);
                else changed |= ImGui::InputScalarN(title.c_str(), type, ptr, n);
                ImGui::PopID();
            }
            return changed;
        }
    }, value);
}

inline void RenderEditor(bool english, const HoYoShade::StatusSnapshot& runtime)
{
    namespace HE = HoYoShade::Editor;
    const auto tr = [english](const char* cn, const char* en) { return english ? en : cn; };
    const auto status = HE::Read();
    if (!status.available) {
        MenuText::TextWrapped("%s", status.managed ? tr("此会话没有 F6 滤镜预设。", "F6 preset unavailable in this session.") :
            tr("等待 F6 托管核心。外部注入的滤镜仍由 ReShade 面板控制。", "Waiting for the F6-managed core. An external core uses its ReShade overlay."));
        return;
    }
    static bool rejected = false;
    const auto* view = status.view.get();
    const auto send = [&](HE::Action action, const char* effect = "", const char* name = "", const char* text = "",
                          bool enabled = false, int direction = 0, HE::Value value = {}) {
        const bool current = view && action != HE::Action::EnableMxao && action != HE::Action::LoadAll && action != HE::Action::Reload;
        rejected = !HE::Request({action, current ? view->lifetime : 0, current ? view->topology : 0,
            effect, name, text, std::move(value), direction, enabled});
        return !rejected;
    };

    // Quick toolbar row
    ImGui::BeginDisabled(status.busy);
    if (MenuText::Button(tr("启用 iMMERSE MXAO###mxao", "Enable iMMERSE MXAO###mxao"))) send(HE::Action::EnableMxao);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("启用 Launchpad 和 MXAO，并为原神选择 RGBA8 源数值。",
        "Enables Launchpad and MXAO, and selects RGBA8 source values for Genshin."));
    ImGui::SameLine();
    if (MenuText::Button(tr("加载全部滤镜###all", "Load all effects###all"))) send(HE::Action::LoadAll);
    ImGui::EndDisabled();
    if (view && !view->preset.empty()) {
        ImGui::SameLine();
        if (MenuText::Button(tr("保存滤镜预设###save", "Save effect preset###save"))) HE::SavePreset();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", view->preset.c_str());
    }

    if (rejected || status.result == HE::Result::Rejected) MenuText::TextWrapped("%s", tr("滤镜请求未生效。", "Effect request was not applied."));
    else if (status.result == HE::Result::IoError) MenuText::TextWrapped("%s", tr("读写滤镜预设失败。", "Could not read or write the effect preset."));
    else if (status.result == HE::Result::Stale) MenuText::TextWrapped("%s", tr("滤镜列表已刷新，请重试。", "Effect list changed; try again."));
    else if (status.result == HE::Result::NoEffects) MenuText::TextWrapped("%s", tr("找不到所选滤镜，或编译失败。", "The requested effects were missing or did not compile."));
    else if (status.result == HE::Result::LoadTimeout) MenuText::TextWrapped("%s", tr("滤镜加载超时。", "Effect loading timed out."));
    else if (status.result == HE::Result::Loading) MenuText::TextWrapped("%s", tr("正在加载滤镜…", "Loading effects…"));
    else if (status.result == HE::Result::Pending && !status.uniformEdit) {
        const auto& stage = runtime.latest;
        const bool observed = runtime.read == HoYoShade::StatusRead::Ready && stage.known &&
            stage.stage == HoYoShade::Stage::BeforeSr && GetTickCount64() - stage.observedAt < 2000;
        MenuText::TextWrapped("%s", observed ? ReasonLabel(stage.reason, english) :
            tr("等待超分输入…", "Waiting for super resolution input…"));
    }
    if (const char* feedback = L10n::PresetSaveMessage(HE::ReadPresetSave(), english))
        ImGui::TextWrapped("%s", feedback);
    if (view && view->mxaoSelected && (!status.busy || status.uniformEdit))
        ImGui::TextDisabled("%s", tr("Launchpad 和 MXAO 已选中。", "Launchpad and MXAO selected."));
    if (!view || !view->catalogReady) return;

    ImGui::Spacing();
    const float availW = ImGui::GetContentRegionAvail().x;
    const float font = ImGui::GetFontSize();
    const bool twoCol = availW >= font * 32.0f;
    const float diagReserve = ImGui::GetFrameHeightWithSpacing() * 2.2f;
    const float paneHeight = (std::max)(ImGui::GetTextLineHeightWithSpacing() * 14.0f,
                                        ImGui::GetContentRegionAvail().y - diagReserve);

    auto renderListPane = [&](float width, float height) {
        static ImGuiTextFilter filter;
        static int filterTab = 0; // 0 = all, 1 = enabled only
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
        if (ImGui::BeginChild("##filter-list-pane", ImVec2(width, height),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
            NextgenWidgets::SearchBox("##filter-search", filter, tr("搜索滤镜…", "Search effects..."));
            int enabledCount = 0;
            for (const auto& item : view->techniques)
                if (item.enabled) ++enabledCount;
            char enabledPill[40];
            std::snprintf(enabledPill, sizeof(enabledPill), "%s (%d)", tr("已启用", "Active"), enabledCount);
            const char* pillLabels[2] = { tr("全部", "All"), enabledPill };
            if (const int picked = NextgenWidgets::QuickPills("##filter-tab", pillLabels, 2, filterTab); picked >= 0)
                filterTab = picked;
            ImGui::Spacing();
            ImGui::BeginDisabled(status.busy);
            if (ImGui::BeginChild("techniques", ImVec2(0, 0), ImGuiChildFlags_None)) {
                struct DragMovePayload {
                    uint64_t lifetime, topology;
                    int enabledRank;
                    int techIndex;
                };
                constexpr const char* kDragType = "F6_HS_TECH_MOVE";
                const float handleW = font * 0.95f;
                int enabledRank = 0;
                for (int techIndex = 0; techIndex < static_cast<int>(view->techniques.size()); ++techIndex) {
                    const auto& item = view->techniques[techIndex];
                    const int itemEnabledRank = item.enabled ? enabledRank++ : -1;
                    if (filterTab == 1 && !item.enabled) continue;
                    const auto* effect = english ? nullptr : L10n::FindEffect(item.effect);
                    const auto* localized = effect ? L10n::Find(effect->techniques, item.name) : nullptr;
                    const char* label = L10n::Label(localized, item.label.empty() ? item.name.c_str() : item.label.c_str());
                    if (filter.IsActive()) {
                        const auto searchable = item.effect + '\n' + item.name + '\n' + item.label + '\n' + label;
                        if (!filter.PassFilter(searchable.c_str())) continue;
                    }
                    ImGui::PushID(item.effect.c_str()); ImGui::PushID(item.name.c_str());
                    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
                    const float rowH = ImGui::GetFrameHeight();
                    if (item.enabled && item.editable) {
                        NextgenWidgets::DrawDragHandle(
                            ImGui::GetWindowDrawList(),
                            ImVec2(rowStart.x + handleW * 0.45f, rowStart.y + rowH * 0.5f),
                            rowH, ImGui::GetColorU32(ImGuiCol_TextDisabled));
                    }
                    ImGui::SetCursorScreenPos(ImVec2(rowStart.x + handleW, rowStart.y));
                    bool enabled = item.enabled;
                    ImGui::BeginDisabled(!item.editable);
                    if (ImGui::Checkbox("##enabled", &enabled)) send(HE::Action::Toggle, item.effect.c_str(), item.name.c_str(), "", enabled);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    const bool selected = item.effect == view->effect;
                    const auto name = std::string(label) + "###parameters";
                    if (ImGui::Selectable(name.c_str(), selected)) send(HE::Action::SelectEffect, item.effect.c_str());
                    if (enabled && item.editable) {
                        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
                            const DragMovePayload payload { view->lifetime, view->topology, itemEnabledRank, techIndex };
                            ImGui::SetDragDropPayload(kDragType, &payload, sizeof(payload), ImGuiCond_Once);
                            ImGui::Text("%s: %s", tr("拖动排序", "Reorder"), label);
                            ImGui::EndDragDropSource();
                        }
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* preview = ImGui::AcceptDragDropPayload(
                                    kDragType, ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                                if (preview->DataSize == sizeof(DragMovePayload)) {
                                    const auto* src = static_cast<const DragMovePayload*>(preview->Data);
                                    const bool current = src->lifetime == view->lifetime && src->topology == view->topology;
                                    if (current && src->enabledRank != itemEnabledRank) {
                                        const auto rMin = ImGui::GetItemRectMin();
                                        const auto rMax = ImGui::GetItemRectMax();
                                        const float lineY = src->enabledRank < itemEnabledRank ? rMax.y : rMin.y;
                                        const ImU32 lineCol = ImGui::GetColorU32(ImGuiCol_CheckMark);
                                        auto* dl = ImGui::GetWindowDrawList();
                                        dl->AddLine(ImVec2(rowStart.x, lineY), ImVec2(rMax.x, lineY), lineCol, 2.5f);
                                        dl->AddCircleFilled(ImVec2(rowStart.x + 2.0f, lineY), 3.0f, lineCol, 10);
                                        dl->AddCircleFilled(ImVec2(rMax.x - 2.0f, lineY), 3.0f, lineCol, 10);
                                    }
                                    if (current && preview->IsDelivery() && src->enabledRank != itemEnabledRank &&
                                        src->techIndex >= 0 && src->techIndex < static_cast<int>(view->techniques.size())) {
                                        const auto& srcItem = view->techniques[src->techIndex];
                                        const int delta = itemEnabledRank - src->enabledRank;
                                        send(HE::Action::Move, srcItem.effect.c_str(), srcItem.name.c_str(), "", true, delta);
                                    }
                                }
                            }
                            ImGui::EndDragDropTarget();
                        }
                    }
                    const char* tip = localized && localized->tooltip ? localized->tooltip : item.tooltip.c_str();
                    if (ImGui::IsItemHovered() && !ImGui::GetDragDropPayload()) {
                        if (enabled && item.editable)
                            ImGui::SetTooltip("%s%s%s\n%s", item.effect.c_str(), *tip ? "\n" : "", tip,
                                              tr("按住鼠标上下拖动可调整顺序", "Drag up/down to reorder"));
                        else
                            ImGui::SetTooltip("%s%s%s", item.effect.c_str(), *tip ? "\n" : "", tip);
                    }
                    ImGui::PopID(); ImGui::PopID();
                }
            }
            ImGui::EndChild();
            ImGui::EndDisabled();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    };

    auto renderParamPane = [&](float width, float height) {
        if (ImGui::BeginChild("##filter-param-pane", ImVec2(width, height),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
            if (view->effect.empty()) {
                ImGui::TextDisabled("%s", tr("请在左侧点击滤镜名称以调整参数。",
                                             "Select an effect on the left to edit its parameters."));
            } else {
                const auto* effect = english ? nullptr : L10n::FindEffect(view->effect);
                ImGui::SeparatorText(effect ? effect->techniques.front().label : view->effect.c_str());
                ImGui::PushID(view->effect.c_str());
                std::string_view category;
                for (const auto& item : view->uniforms) {
                    const auto* uniform = &item;
                    if (category != uniform->category) {
                        category = uniform->category;
                        if (!category.empty()) {
                            const auto* localized = effect ? L10n::Find(L10n::Categories, category) : nullptr;
                            ImGui::SeparatorText(L10n::Label(localized, uniform->category.c_str()));
                        }
                    }
                    const auto* localized = effect ? L10n::Find(effect->uniforms, uniform->name) : nullptr;
                    if (!uniform->help.empty()) {
                        ImGui::TextWrapped("%s", localized && localized->help ? localized->help : uniform->help.c_str());
                        continue;
                    }
                    ImGui::PushID(uniform->name.c_str());
                    const auto& edit = status.uniformEdit;
                    const bool currentEdit = edit && edit->lifetime == view->lifetime && edit->topology == view->topology &&
                        edit->effect == view->effect && edit->name == uniform->name;
                    auto value = currentEdit ? edit->value : uniform->value;
                    ImGui::BeginDisabled(status.busy);
                    if (ImGui::ArrowButton("reset", ImGuiDir_Left)) send(HE::Action::Reset, view->effect.c_str(), uniform->name.c_str());
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("恢复默认值", "Reset to default"));
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.56f);
                    ImGui::BeginDisabled(status.busy && !currentEdit);
                    if (EditUniform(*uniform, localized, value)) send(HE::Action::Set, view->effect.c_str(), uniform->name.c_str(), "", false, 0, std::move(value));
                    const char* tip = localized && localized->tooltip ? localized->tooltip : uniform->tooltip.c_str();
                    if (ImGui::IsItemHovered() && *tip) ImGui::SetTooltip("%s", tip);
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::BeginDisabled(status.busy);
                if (!view->definitions.empty() && NextgenSection::Header(tr("编译定义###definitions", "Preprocessor definitions###definitions"))) {
                    for (const auto& def : view->definitions) {
                        ImGui::PushID(def.name.c_str());
                        const auto* localized = english ? nullptr : L10n::Find(L10n::Definitions, def.name);
                        const auto label = std::string(L10n::Label(localized, def.name.c_str())) + "###definition";
                        const auto& inherited = def.inheritedValue ? def.inheritedValue : def.defaultValue;
                        std::array<char, 1025> value{};
                        if (def.overrideValue) def.overrideValue->copy(value.data(), value.size() - 1);
                        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.54f);
                        const bool submitted = ImGui::InputTextWithHint(label.c_str(), inherited ? inherited->c_str() : "",
                            value.data(), value.size(), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
                        if ((submitted || ImGui::IsItemDeactivatedAfterEdit()) && def.overrideValue.value_or("") != value.data())
                            send(HE::Action::SetDefinition, view->effect.c_str(), def.name.c_str(), value.data());
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s%s%s", def.name.c_str(),
                            localized && localized->tooltip ? "\n" : "", localized && localized->tooltip ? localized->tooltip : "");
                        ImGui::PopID();
                    }
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    };

    if (twoCol) {
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float leftW = std::clamp(availW * 0.36f, font * 14.0f, font * 22.0f);
        const float rightW = (std::max)(1.0f, availW - leftW - gap);
        renderListPane(leftW, paneHeight);
        ImGui::SameLine(0.0f, gap);
        renderParamPane(rightW, paneHeight);
    } else {
        renderListPane(0.0f, ImGui::GetTextLineHeightWithSpacing() * 11.0f);
        ImGui::Spacing();
        renderParamPane(0.0f, ImGui::GetTextLineHeightWithSpacing() * 14.0f);
    }
}

template<class ConfigType>
inline void Render(ConfigType* config, bool vulkan, BeforeSrPath beforeSrPath)
{
    const bool english = NextgenUi::English();
    const auto tr = [english](const char* cn, const char* en) { return english ? en : cn; };
    ImGui::PushID("hoyoFilters");
    unsigned requestedStage = static_cast<unsigned>(config->HoYoShadeStage.value_or_default());
    const auto enabledSetting = config->HoYoShadeEnabled.ReadObserved();
    bool enabled = HoYoShade::ResolveEnabled(enabledSetting, requestedStage);
    bool enabledChanged = false;
    bool stageChanged = false;
    ImGui::BeginDisabled(vulkan);
    const char* stages[] = {
        tr("关闭", "Off"),
        tr("超分前", "Before SR"),
        tr("NR前", "Before NR"),
        tr("最终输出", "Final output"),
    };
    const bool sourceNr = DlssNr::UsesSourceOutput();
    const bool stagesEnabled[] = { true, beforeSrPath != BeforeSrPath::Unavailable, !sourceNr, true };
    int filterChoice = !enabled ? 0 : (requestedStage >= 1 && requestedStage <= 3 ? int(requestedStage) : 0);
    if (MenuText::Segmented(tr("滤镜###placement", "Filters###placement"), &filterChoice, stages, 4, stagesEnabled))
    {
        if (filterChoice == 0)
        {
            enabledChanged = enabled;
            enabled = false;
        }
        else
        {
            enabledChanged = !enabled;
            enabled = true;
            stageChanged = (requestedStage != unsigned(filterChoice));
            requestedStage = unsigned(filterChoice);
        }
    }
    bool depthFlip = config->HoYoShadeDepthFlipY.ObservedValue();
    if (ImGui::Checkbox(tr("上下翻转滤镜深度###DepthFlipY", "Flip filter depth vertically###DepthFlipY"), &depthFlip))
        config->HoYoShadeDepthFlipY = depthFlip;
    ImGui::EndDisabled();
    static bool requestRejected = false;
    if (enabledChanged || stageChanged)
    {
        requestRejected = !HoYoShade::Reconfigure(enabled, requestedStage);
        if (!requestRejected)
        {
            // Preserve untouched auto/optional values. SaveIni stays explicit.
            if (enabledChanged) config->HoYoShadeEnabled = enabled;
            if (stageChanged) config->HoYoShadeStage = static_cast<int>(requestedStage);
        }
    }
    if (requestRejected)
        MenuText::TextWrapped("%s", tr("实时请求未接受；设置未写入。", "Live request was rejected; settings were not changed."));
    if (enabled && sourceNr && requestedStage == 2)
        MenuText::TextWrapped("%s", tr("场景超分输出 NR 不支持独立的 NR 前滤镜；请选择超分之前或最终输出。",
            "Scene-output NR supports effects before super resolution or at final output."));
    if (vulkan)
        MenuText::TextWrapped("%s", tr("Vulkan 暂不支持滤镜位置控制。", "Filter placement is unavailable on Vulkan."));
    else if (beforeSrPath == BeforeSrPath::Unavailable)
        MenuText::TextWrapped("%s", tr("此路径暂不支持超分之前。", "Before super resolution is unavailable on this path."));
    else if (beforeSrPath == BeforeSrPath::Dx11Native)
        MenuText::TextWrapped("%s", tr("原生 DX11 的超分前滤镜需要由 F6 加载核心；已由外部加载的核心暂不支持此路径。",
            "Native DX11 effects before super resolution require F6 to load the core; an externally loaded core does not yet support this path."));

    const auto live = HoYoShade::ReadLiveSettings();
    const auto status = HoYoShade::ReadStatus();

    if (!vulkan && requestedStage == 1 && enabled)
    {
        ImGui::Spacing();
        RenderEditor(english, status);
    }

    ImGui::Spacing();
    if (NextgenSection::Header(tr("运行状态与 UI 遮罩诊断###hoyo-diag", "Runtime status & UI mask diagnostics###hoyo-diag")))
    {
        if (!vulkan) RenderMaskStatus(english);
        MenuText::SeparatorText(tr("本次运行", "This session"));
        MenuText::TextWrapped("%s: %s · %s", tr("请求", "Requested"),
                              live.desiredEnabled ? tr("开启", "On") : tr("关闭", "Off"),
                              StageLabel(live.desiredStage, english));
        if (live.appliedKnown)
            MenuText::TextWrapped("%s: %s · %s", tr("渲染侧设置", "Render settings"),
                                  live.appliedEnabled ? tr("开启", "On") : tr("关闭", "Off"),
                                  StageLabel(live.appliedStage, english));
        if (status.read != HoYoShade::StatusRead::Ready)
        {
            MenuText::TextWrapped("%s", tr("滤镜观测状态暂不可读。", "Effect observations are temporarily unavailable."));
        }
        else
        {
            MenuText::TextWrapped("%s: %s", tr("核心", "Core"),
                                  status.accepted ? tr("接口已注册", "Interface registered") : ReasonLabel(status.coreReason, english));
            const auto& natural = status.natural;
            if (natural.status == HoYoShade::NaturalStatus::UniqueLive)
            {
                if (natural.presetKnown)
                    MenuText::TextWrapped("%s: %s", tr("来源预设", "Source preset"), natural.presetPath.data());
                if (natural.countsKnown)
                    MenuText::TextWrapped("%s: %llu / %llu", tr("已选滤镜", "Selected effects"),
                                          static_cast<unsigned long long>(natural.enabledTechniques),
                                          static_cast<unsigned long long>(natural.totalTechniques));
            }
            if (status.latest.known)
            {
                MenuText::TextWrapped("stage=%s result=%s submission=%u techniques=%llu",
                                      HoYoShade::Text(status.latest.stage), HoYoShade::Text(status.latest.reason),
                                      static_cast<unsigned>(status.latest.submission),
                                      static_cast<unsigned long long>(status.latest.techniques));
            }
        }
    }
    ImGui::PopID();
}
}
