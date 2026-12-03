#pragma once
#include "F6Motion.h"
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

// Shared switch visuals and the compact header hit target. This header has no
// slider/row dependency so disclosure headers and full rows can share it.
namespace SettingsUi
{
// Visual size follows the current font/DPI; the keyboard/click row keeps its
// full frame height. Shared by standalone rows and disclosure headers.
inline ImVec2 ToggleSize()
{
    const float height = ImGui::GetFontSize() * 0.86f;
    return ImVec2(height * 1.90f, height);
}
inline float ToggleGap()
{
    return ImMax(ImGui::GetFontSize() * 0.6f, ImGui::GetStyle().ItemSpacing.x);
}
inline bool SurfaceIsLight()
{
    const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    return bg.x * 0.2126f + bg.y * 0.7152f + bg.z * 0.0722f > 0.5f;
}
inline void DrawToggle(ImDrawList* draw, const ImVec2& origin, float width, float height, bool enabled)
{
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const bool light = SurfaceIsLight();
    const ImGuiID baseId = ImGui::GetItemID();
    const float t = F6Motion::Approach(baseId ^ 0x51A7u, enabled ? 1.0f : 0.0f, F6Motion::kToggleSpeed);
    const float press = F6Motion::Approach(baseId ^ 0x51A8u, active ? 1.0f : 0.0f, 24.0f);

    const ImVec4 offTrack = ImGui::GetStyleColorVec4(active ? ImGuiCol_FrameBgActive
                                                           : hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg);
    const ImVec4 onTrack = ImGui::GetStyleColorVec4(active || hovered ? ImGuiCol_SliderGrabActive : ImGuiCol_CheckMark);
    const ImVec4 trackCol = F6Motion::LerpColor(offTrack, onTrack, t);
    const ImVec4 offBorder = F6Motion::WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_Text), light ? 0.22f : 0.18f);
    const ImVec4 borderCol = F6Motion::LerpColor(offBorder, onTrack, t * 0.85f);

    draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height),
                        ImGui::GetColorU32(trackCol), height * 0.5f);
    draw->AddRect(origin, ImVec2(origin.x + width, origin.y + height),
                  ImGui::GetColorU32(borderCol), height * 0.5f);

    const float radius = height * 0.36f;
    const float stretch = radius * 0.32f * press;
    const float travel = std::max(0.0f, width - height);
    const float cx = origin.x + height * 0.5f + travel * t;
    const float cy = origin.y + height * 0.5f;
    const ImVec4 offKnob = light ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                 : F6Motion::WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), 1.0f);
    const ImVec4 onKnob(1.0f, 1.0f, 1.0f, 1.0f);
    const ImVec4 knobCol = F6Motion::LerpColor(offKnob, onKnob, t);
    const ImU32 shadowCol = ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, light ? 0.12f : 0.30f));
    const float shadowY = cy + radius * 0.18f;
    if (stretch > 0.25f)
    {
        draw->AddRectFilled(ImVec2(cx - radius - stretch * 0.5f, shadowY - radius),
                            ImVec2(cx + radius + stretch * 0.5f, shadowY + radius),
                            shadowCol, radius);
        draw->AddRectFilled(ImVec2(cx - radius - stretch * 0.5f, cy - radius),
                            ImVec2(cx + radius + stretch * 0.5f, cy + radius),
                            ImGui::GetColorU32(knobCol), radius);
        if (light && t < 0.5f)
        {
            const ImU32 rimCol = ImGui::GetColorU32(F6Motion::WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_Text), 0.15f));
            draw->AddRect(ImVec2(cx - radius - stretch * 0.5f, cy - radius),
                          ImVec2(cx + radius + stretch * 0.5f, cy + radius), rimCol, radius);
        }
    }
    else
    {
        draw->AddCircleFilled(ImVec2(cx, shadowY), radius, shadowCol, 20);
        draw->AddCircleFilled(ImVec2(cx, cy), radius, ImGui::GetColorU32(knobCol), 20);
        if (light && t < 0.5f)
        {
            const ImU32 rimCol = ImGui::GetColorU32(F6Motion::WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_Text), 0.15f));
            draw->AddCircle(ImVec2(cx, cy), radius, rimCol, 20);
        }
    }
}

inline bool ToggleSwitch(const char* stable, bool* value)
{
    if (ImGui::GetCurrentWindow()->SkipItems) return false;
    const float height = ImGui::GetFrameHeight();
    const auto visual = ToggleSize();
    const float width = visual.x;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const bool changed = ImGui::InvisibleButton(stable, ImVec2(width, height), ImGuiButtonFlags_EnableNav);
    if (changed)
    {
        *value = !*value;
        ImGui::MarkItemEdited(ImGui::GetItemID());
    }
    auto* draw = ImGui::GetWindowDrawList();
    if (ImGui::IsItemFocused())
        draw->AddRect(origin, ImVec2(origin.x + width, origin.y + height),
                      ImGui::GetColorU32(ImGuiCol_NavCursor), height * 0.5f);
    DrawToggle(draw, ImVec2(origin.x, origin.y + (height - visual.y) * 0.5f), width, visual.y, *value);
    return changed;
}
}
