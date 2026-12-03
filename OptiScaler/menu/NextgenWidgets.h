#pragma once

#include "F6Motion.h"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Modern reusable interactive ImGui widgets for OptiScaler F6.
// Header-only, theme-aware (dark/light), DPI-scaled, and state-isolated per ImGui window.
namespace NextgenWidgets
{
// Draw a subtle 6-dot vertical grip handle (:::) indicating an item can be dragged to reorder.
inline void DrawDragHandle(ImDrawList* draw, ImVec2 center, float height, ImU32 color)
{
    const float r = std::max(1.05f, height * 0.068f);
    const float dx = r * 2.5f;
    const float dy = r * 2.8f;
    for (int row = -1; row <= 1; ++row)
    {
        for (int col = -1; col <= 1; col += 2)
        {
            draw->AddCircleFilled(
                ImVec2(center.x + col * dx * 0.5f, center.y + row * dy),
                r, color, 8);
        }
    }
}

// Draw a vector magnifying glass icon inside a search box.
inline void DrawSearchIcon(ImDrawList* draw, ImVec2 center, float radius, ImU32 color)
{
    const float r = std::max(3.2f, radius);
    const ImVec2 lens(center.x - r * 0.22f, center.y - r * 0.22f);
    draw->AddCircle(lens, r * 0.72f, color, 16, std::max(1.2f, r * 0.24f));
    const float d0 = r * 0.50f;
    const float d1 = r * 1.15f;
    draw->AddLine(ImVec2(lens.x + d0, lens.y + d0), ImVec2(lens.x + d1, lens.y + d1),
                  color, std::max(1.3f, r * 0.28f));
}

// Modern search input with leading magnifying-glass icon, placeholder hint, and trailing clear 'x' button.
inline bool SearchBox(const char* id, ImGuiTextFilter& filter, const char* hint, float width = -FLT_MIN)
{
    const auto& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float frameH = ImGui::GetFrameHeight();
    const float avail = std::max(60.0f, ImGui::GetContentRegionAvail().x);
    const float boxW = (width <= 0.0f) ? avail : std::min(width, avail);
    const float iconPad = frameH * 0.85f;
    const bool hasText = filter.InputBuf[0] != '\0';
    const float clearW = hasText ? frameH : 0.0f;

    ImGui::PushID(id);
    const ImVec2 pMin = ImGui::GetCursorScreenPos();
    const ImVec2 pMax(pMin.x + boxW, pMin.y + frameH);
    const float rounding = std::max(style.FrameRounding, frameH * 0.24f);
    auto* draw = ImGui::GetWindowDrawList();

    // Recessed container background (InputText itself is rendered transparent inside).
    const ImGuiID boxId = ImGui::GetID("##box");
    const bool hoveredBox = ImGui::IsMouseHoveringRect(pMin, pMax);
    draw->AddRectFilled(pMin, pMax, ImGui::GetColorU32(ImGuiCol_FrameBg), rounding);

    // Leading search icon
    const ImU32 iconCol = ImGui::GetColorU32(hasText ? ImGuiCol_CheckMark : ImGuiCol_TextDisabled);
    DrawSearchIcon(draw, ImVec2(pMin.x + iconPad * 0.55f, pMin.y + frameH * 0.5f), font * 0.34f, iconCol);

    // InputText positioned between icon and optional clear button
    ImGui::SetCursorScreenPos(ImVec2(pMin.x + iconPad, pMin.y));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::SetNextItemWidth(std::max(24.0f, boxW - iconPad - clearW));
    bool changed = ImGui::InputText("##in", filter.InputBuf, IM_ARRAYSIZE(filter.InputBuf));
    const bool inputActive = ImGui::IsItemActive();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);

    if (changed)
        filter.Build();

    // Placeholder text when empty
    if (!hasText && hint && *hint)
    {
        const ImVec2 tPos(pMin.x + iconPad + style.FramePadding.x, pMin.y + style.FramePadding.y);
        draw->PushClipRect(ImVec2(pMin.x + iconPad, pMin.y), ImVec2(pMax.x - 4.0f, pMax.y), true);
        draw->AddText(tPos, ImGui::GetColorU32(ImGuiCol_TextDisabled), hint);
        draw->PopClipRect();
    }

    // Trailing clear ('x') circular hit target when text is present
    if (hasText)
    {
        const ImVec2 cMin(pMax.x - clearW, pMin.y);
        ImGui::SetCursorScreenPos(cMin);
        if (ImGui::InvisibleButton("##clear", ImVec2(clearW, frameH)))
        {
            filter.Clear();
            changed = true;
        }
        const bool cHov = ImGui::IsItemHovered();
        const ImVec2 cMid(cMin.x + clearW * 0.5f, cMin.y + frameH * 0.5f);
        if (cHov)
        {
            draw->AddCircleFilled(cMid, frameH * 0.30f,
                                  ImGui::GetColorU32(ImGuiCol_HeaderHovered), 16);
        }
        const float arm = font * 0.22f;
        const ImU32 xCol = ImGui::GetColorU32(cHov ? ImGuiCol_Text : ImGuiCol_TextDisabled);
        draw->AddLine(ImVec2(cMid.x - arm, cMid.y - arm), ImVec2(cMid.x + arm, cMid.y + arm), xCol, 1.4f);
        draw->AddLine(ImVec2(cMid.x + arm, cMid.y - arm), ImVec2(cMid.x - arm, cMid.y + arm), xCol, 1.4f);
    }

    // Animated focus/hover border around the unified search container
    const float focusT = F6Motion::Approach(boxId ^ 0x4101u, inputActive ? 1.0f : (hoveredBox ? 0.45f : 0.0f),
                                            F6Motion::kHoverSpeed);
    const ImVec4 borderCol = F6Motion::LerpColor(
        ImGui::GetStyleColorVec4(ImGuiCol_Border),
        ImGui::GetStyleColorVec4(ImGuiCol_CheckMark),
        focusT);
    draw->AddRect(pMin, pMax, ImGui::GetColorU32(borderCol), rounding, 0, inputActive ? 1.3f : 1.0f);

    // Advance layout cursor cleanly past the full search box
    ImGui::SetCursorScreenPos(pMin);
    ImGui::Dummy(ImVec2(boxW, frameH));
    ImGui::PopID();
    return changed;
}

// Row of compact rounded pill chips for quick preset selection or list filtering.
// Returns the clicked index, or -1 if nothing was clicked this frame.
inline int QuickPills(const char* id, const char* const* labels, int count, int activeIndex = -1,
                      const char* leadingCaption = nullptr)
{
    if (!labels || count <= 0) return -1;
    const auto& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float pillH = std::max(ImGui::GetTextLineHeight() + style.FramePadding.y * 0.9f, font * 1.38f);
    const float padX = std::max(8.0f, font * 0.62f);
    const float gap = std::max(4.0f, font * 0.30f);
    const float rounding = pillH * 0.5f;

    int clicked = -1;
    ImGui::PushID(id);
    if (leadingCaption && *leadingCaption)
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", leadingCaption);
        ImGui::SameLine(0.0f, gap * 1.6f);
    }

    const float startX = ImGui::GetCursorScreenPos().x;
    const float maxX = startX + std::max(1.0f, ImGui::GetContentRegionAvail().x);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec4 bgBase = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
    const ImVec4 bgHover = ImGui::GetStyleColorVec4(ImGuiCol_HeaderHovered);
    const ImVec4 bgActive = ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive);
    const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
    const ImVec4 borderBase = ImGui::GetStyleColorVec4(ImGuiCol_Border);
    const ImVec4 textMain = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const ImVec4 textDim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);

    for (int i = 0; i < count; ++i)
    {
        const ImVec2 tSize = ImGui::CalcTextSize(labels[i], nullptr, true);
        const float w = std::ceil(tSize.x + padX * 2.0f);
        if (i > 0)
        {
            ImGui::SameLine(0.0f, gap);
            if (ImGui::GetCursorScreenPos().x + w > maxX && ImGui::GetCursorScreenPos().x > startX + 1.0f)
                ImGui::NewLine();
        }
        ImGui::PushID(i);
        const ImVec2 pMin = ImGui::GetCursorScreenPos();
        const ImVec2 pMax(pMin.x + w, pMin.y + pillH);
        if (ImGui::InvisibleButton("##pill", ImVec2(w, pillH)))
            clicked = i;

        const ImGuiID itemId = ImGui::GetItemID();
        const bool selected = (i == activeIndex);
        const bool hovered = ImGui::IsItemHovered();
        const float selT = F6Motion::Approach(itemId ^ 0x5201u, selected ? 1.0f : 0.0f, F6Motion::kToggleSpeed);
        const float hovT = F6Motion::Approach(itemId ^ 0x5202u, hovered ? 1.0f : 0.0f, F6Motion::kHoverSpeed);

        ImVec4 fill = F6Motion::LerpColor(bgBase, bgHover, hovT * 0.7f);
        fill = F6Motion::LerpColor(fill, bgActive, selT * 0.85f);
        const ImVec4 border = F6Motion::LerpColor(borderBase, accent, std::max(selT, hovT * 0.45f));
        const ImVec4 textCol = F6Motion::LerpColor(textDim, textMain, std::max(selT, hovT * 0.85f));

        draw->AddRectFilled(pMin, pMax, ImGui::GetColorU32(fill), rounding);
        draw->AddRect(pMin, pMax, ImGui::GetColorU32(border), rounding, 0, selT > 0.2f ? 1.25f : 0.85f);
        draw->AddText(ImVec2(pMin.x + (w - tSize.x) * 0.5f, pMin.y + (pillH - tSize.y) * 0.5f),
                      ImGui::GetColorU32(textCol), labels[i]);
        ImGui::PopID();
    }
    ImGui::PopID();
    return clicked;
}

// Reorderable card row with a 6-dot drag grip on the left, main label (+ optional hover detail),
// inline drag-and-drop insertion indicator, and a trailing remove ('x') button.
struct ReorderEvent
{
    int from = -1;
    int to = -1;
    int remove = -1;
};

inline ReorderEvent ReorderableItemList(const char* id, const char* payloadType,
                                        const std::vector<std::string>& primaryLabels,
                                        const std::vector<std::string>& tooltips,
                                        const char* dragHint,
                                        const char* removeTooltip)
{
    ReorderEvent result;
    if (primaryLabels.empty()) return result;

    const auto& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float rowH = std::max(ImGui::GetFrameHeight(), font * 1.65f);
    const float availW = std::max(120.0f, ImGui::GetContentRegionAvail().x);
    const float handleW = font * 1.35f;
    const float removeW = rowH;
    const float rounding = std::max(4.0f, style.FrameRounding);

    auto* draw = ImGui::GetWindowDrawList();
    const ImVec4 bgBase = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
    const ImVec4 bgHover = ImGui::GetStyleColorVec4(ImGuiCol_HeaderHovered);
    const ImVec4 borderCol = ImGui::GetStyleColorVec4(ImGuiCol_Border);
    const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
    const ImVec4 textCol = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const ImVec4 dimCol = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);

    ImGui::PushID(id);
    for (int i = 0; i < static_cast<int>(primaryLabels.size()); ++i)
    {
        ImGui::PushID(i);
        const ImVec2 pMin = ImGui::GetCursorScreenPos();
        const ImVec2 pMax(pMin.x + availW, pMin.y + rowH);

        // Main draggable hit surface (excluding trailing remove button)
        const float bodyW = std::max(40.0f, availW - removeW);
        ImGui::InvisibleButton("##row", ImVec2(bodyW, rowH));
        const bool rowHov = ImGui::IsItemHovered();
        const bool rowActive = ImGui::IsItemActive();

        // Drag source
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
        {
            ImGui::SetDragDropPayload(payloadType, &i, sizeof(int));
            ImGui::Text("%s: %s", dragHint ? dragHint : "Move", primaryLabels[i].c_str());
            ImGui::EndDragDropSource();
        }

        // Drop target with insertion line preview
        bool dropHighlight = false;
        float dropLineY = pMin.y;
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
                    payloadType, ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
            {
                if (payload->DataSize == sizeof(int))
                {
                    const int src = *static_cast<const int*>(payload->Data);
                    if (src != i && src >= 0 && src < static_cast<int>(primaryLabels.size()))
                    {
                        dropHighlight = true;
                        dropLineY = (src < i) ? pMax.y : pMin.y;
                        if (payload->IsDelivery())
                        {
                            result.from = src;
                            result.to = i;
                        }
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }

        // Trailing remove button
        ImGui::SetCursorScreenPos(ImVec2(pMax.x - removeW, pMin.y));
        if (ImGui::InvisibleButton("##rm", ImVec2(removeW, rowH)))
            result.remove = i;
        const bool rmHov = ImGui::IsItemHovered();
        if (rmHov && removeTooltip && *removeTooltip)
            ImGui::SetTooltip("%s", removeTooltip);

        // Draw card surface
        const float hovT = F6Motion::Approach(ImGui::GetID("##hov"), (rowHov || rowActive) ? 1.0f : 0.0f,
                                              F6Motion::kHoverSpeed);
        const ImVec4 fill = F6Motion::LerpColor(bgBase, bgHover, hovT * 0.55f);
        draw->AddRectFilled(pMin, pMax, ImGui::GetColorU32(fill), rounding);
        draw->AddRect(pMin, pMax, ImGui::GetColorU32(F6Motion::LerpColor(borderCol, accent, hovT * 0.35f)), rounding);

        // 6-dot drag grip
        DrawDragHandle(draw, ImVec2(pMin.x + handleW * 0.55f, pMin.y + rowH * 0.5f),
                       rowH, ImGui::GetColorU32(F6Motion::LerpColor(dimCol, accent, hovT * 0.85f)));

        // Priority badge number (#1, #2, ...)
        char rankBuf[12];
        std::snprintf(rankBuf, sizeof(rankBuf), "%d", i + 1);
        const ImVec2 rankSize = ImGui::CalcTextSize(rankBuf);
        const float badgeX = pMin.x + handleW + 2.0f;
        draw->AddText(ImVec2(badgeX, pMin.y + (rowH - rankSize.y) * 0.5f),
                      ImGui::GetColorU32(dimCol), rankBuf);

        // Primary label with ellipsis clipping
        const float textX = badgeX + rankSize.x + font * 0.55f;
        const float textY = pMin.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
        const ImVec2 tMin(textX, textY);
        const ImVec2 tMax(pMax.x - removeW - 4.0f, textY + ImGui::GetTextLineHeight() * 1.15f);
        draw->PushClipRect(tMin, tMax, true);
        ImGui::RenderTextEllipsis(draw, tMin, tMax, tMax.x,
                                  primaryLabels[i].c_str(), primaryLabels[i].c_str() + primaryLabels[i].size(), nullptr);
        draw->PopClipRect();

        // Trailing 'x' remove icon
        const ImVec2 rMid(pMax.x - removeW * 0.5f, pMin.y + rowH * 0.5f);
        if (rmHov)
            draw->AddCircleFilled(rMid, rowH * 0.30f, ImGui::GetColorU32(ImVec4(0.85f, 0.28f, 0.25f, 0.28f)), 16);
        const float arm = font * 0.22f;
        const ImU32 rmCol = ImGui::GetColorU32(rmHov ? ImVec4(1.0f, 0.45f, 0.40f, 1.0f) : dimCol);
        draw->AddLine(ImVec2(rMid.x - arm, rMid.y - arm), ImVec2(rMid.x + arm, rMid.y + arm), rmCol, 1.4f);
        draw->AddLine(ImVec2(rMid.x + arm, rMid.y - arm), ImVec2(rMid.x - arm, rMid.y + arm), rmCol, 1.4f);

        // Tooltip on body hover
        if (rowHov && !ImGui::GetDragDropPayload())
        {
            const char* tip = (i < static_cast<int>(tooltips.size()) && !tooltips[i].empty())
                ? tooltips[i].c_str() : primaryLabels[i].c_str();
            if (dragHint && *dragHint)
                ImGui::SetTooltip("%s\n%s", tip, dragHint);
            else
                ImGui::SetTooltip("%s", tip);
        }

        if (dropHighlight)
        {
            const ImU32 lineCol = ImGui::GetColorU32(accent);
            draw->AddLine(ImVec2(pMin.x + 2.0f, dropLineY), ImVec2(pMax.x - 2.0f, dropLineY), lineCol, 2.5f);
            draw->AddCircleFilled(ImVec2(pMin.x + 3.0f, dropLineY), 3.0f, lineCol, 10);
            draw->AddCircleFilled(ImVec2(pMax.x - 3.0f, dropLineY), 3.0f, lineCol, 10);
        }

        // Advance cursor cleanly
        ImGui::SetCursorScreenPos(pMin);
        ImGui::Dummy(ImVec2(availW, rowH));
        ImGui::PopID();
    }
    ImGui::PopID();
    return result;
}

// Interactive 16:9 spatial edge-compression visualizer & direct manipulation pad.
// Drag inside the cyan clear-center box to pan offsetX/offsetY; drag any corner handle to resize
// centerX/centerY; double-click to recenter offset to (0, 0). Returns true when values are committed on release.
struct SpatialPadState
{
    float centerX = 80.0f;
    float centerY = 80.0f;
    float workX = 90.0f;
    float workY = 90.0f;
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    bool dragging = false; // true while the user holds the pad; owners must not resync the draft meanwhile
};

inline bool SpatialCompressionPad(const char* id, SpatialPadState& state,
                                  const char* hintText = nullptr,
                                  const char* pixelBadgeFmt = "%.0f%%")
{
    const float font = ImGui::GetFontSize();
    const float availW = std::max(160.0f, ImGui::GetContentRegionAvail().x);
    const float padW = std::min(availW, std::max(240.0f, font * 22.0f));
    const float padH = std::floor(padW * 9.0f / 16.0f);

    ImGui::PushID(id);
    auto* storage = ImGui::GetStateStorage();
    const ImGuiID modeKey = ImGui::GetID("##mode"); // 0=none, 1=pan, 2=resize
    const ImGuiID startMouseXKey = ImGui::GetID("##smx");
    const ImGuiID startMouseYKey = ImGui::GetID("##smy");
    const ImGuiID startOxKey = ImGui::GetID("##sox");
    const ImGuiID startOyKey = ImGui::GetID("##soy");
    const ImGuiID startCxKey = ImGui::GetID("##scx");
    const ImGuiID startCyKey = ImGui::GetID("##scy");
    const ImGuiID cornerSignXKey = ImGui::GetID("##csx");
    const ImGuiID cornerSignYKey = ImGui::GetID("##csy");

    const ImVec2 pMin = ImGui::GetCursorScreenPos();
    const ImVec2 pMax(pMin.x + padW, pMin.y + padH);
    ImGui::InvisibleButton("##pad", ImVec2(padW, padH));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    const auto computeCenterRect = [&](const SpatialPadState& s, ImVec2& cMin, ImVec2& cMax) {
        const float cw = padW * std::clamp(s.centerX, 1.0f, 100.0f) * 0.01f;
        const float ch = padH * std::clamp(s.centerY, 1.0f, 100.0f) * 0.01f;
        const float cx = pMin.x + padW * (0.5f + s.offsetX * 0.01f);
        const float cy = pMin.y + padH * (0.5f + s.offsetY * 0.01f);
        cMin = ImVec2(std::clamp(cx - cw * 0.5f, pMin.x, pMax.x - cw),
                      std::clamp(cy - ch * 0.5f, pMin.y, pMax.y - ch));
        cMax = ImVec2(cMin.x + cw, cMin.y + ch);
    };

    ImVec2 cMin, cMax;
    computeCenterRect(state, cMin, cMax);

    bool committed = false;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float handleHitR = std::max(11.0f, font * 0.75f);
    const ImVec2 corners[4] = {
        { cMin.x, cMin.y }, { cMax.x, cMin.y },
        { cMin.x, cMax.y }, { cMax.x, cMax.y }
    };
    const float cornerSigns[4][2] = { { -1.f, -1.f }, { 1.f, -1.f }, { -1.f, 1.f }, { 1.f, 1.f } };

    int hoverCorner = -1;
    for (int k = 0; k < 4; ++k)
    {
        const float dx = mouse.x - corners[k].x;
        const float dy = mouse.y - corners[k].y;
        if (dx * dx + dy * dy <= handleHitR * handleHitR)
        {
            hoverCorner = k;
            break;
        }
    }

    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
    {
        state.offsetX = 0.0f;
        state.offsetY = 0.0f;
        committed = true;
    }
    else if (ImGui::IsItemActivated())
    {
        storage->SetFloat(startMouseXKey, mouse.x);
        storage->SetFloat(startMouseYKey, mouse.y);
        storage->SetFloat(startOxKey, state.offsetX);
        storage->SetFloat(startOyKey, state.offsetY);
        storage->SetFloat(startCxKey, state.centerX);
        storage->SetFloat(startCyKey, state.centerY);
        if (hoverCorner >= 0)
        {
            storage->SetInt(modeKey, 2);
            storage->SetFloat(cornerSignXKey, cornerSigns[hoverCorner][0]);
            storage->SetFloat(cornerSignYKey, cornerSigns[hoverCorner][1]);
        }
        else
        {
            storage->SetInt(modeKey, 1);
        }
    }

    const int mode = active ? storage->GetInt(modeKey, 0) : 0;
    if (active && mode != 0)
    {
        const float dxPct = ((mouse.x - storage->GetFloat(startMouseXKey, mouse.x)) / padW) * 100.0f;
        const float dyPct = ((mouse.y - storage->GetFloat(startMouseYKey, mouse.y)) / padH) * 100.0f;
        if (mode == 1)
        {
            const float maxOx = std::max(0.0f, (100.0f - state.centerX) * 0.5f);
            const float maxOy = std::max(0.0f, (100.0f - state.centerY) * 0.5f);
            state.offsetX = std::clamp(storage->GetFloat(startOxKey, 0.0f) + dxPct, -maxOx, maxOx);
            state.offsetY = std::clamp(storage->GetFloat(startOyKey, 0.0f) + dyPct, -maxOy, maxOy);
        }
        else if (mode == 2)
        {
            const float sx = storage->GetFloat(cornerSignXKey, 1.0f);
            const float sy = storage->GetFloat(cornerSignYKey, 1.0f);
            const float maxCx = std::max(10.0f, state.workX - 0.5f);
            const float maxCy = std::max(10.0f, state.workY - 0.5f);
            const float c0x = storage->GetFloat(startCxKey, 80.0f);
            const float c0y = storage->GetFloat(startCyKey, 80.0f);
            // The grabbed corner follows the cursor while the opposite corner stays anchored:
            // size changes by the full delta, the centre shifts by half of it.
            state.centerX = std::clamp(c0x + sx * dxPct, 10.0f, maxCx);
            state.centerY = std::clamp(c0y + sy * dyPct, 10.0f, maxCy);
            const float maxOx = std::max(0.0f, (100.0f - state.centerX) * 0.5f);
            const float maxOy = std::max(0.0f, (100.0f - state.centerY) * 0.5f);
            state.offsetX = std::clamp(storage->GetFloat(startOxKey, 0.0f) + sx * (state.centerX - c0x) * 0.5f, -maxOx, maxOx);
            state.offsetY = std::clamp(storage->GetFloat(startOyKey, 0.0f) + sy * (state.centerY - c0y) * 0.5f, -maxOy, maxOy);
        }
        computeCenterRect(state, cMin, cMax);
    }

    state.dragging = active;
    if (ImGui::IsItemDeactivated())
    {
        if (storage->GetInt(modeKey, 0) != 0)
            committed = true;
        storage->SetInt(modeKey, 0);
    }

    if (hovered || active)
    {
        if (mode == 2)
        {
            const bool nwse = (storage->GetFloat(cornerSignXKey, 1.0f) * storage->GetFloat(cornerSignYKey, 1.0f)) > 0.0f;
            ImGui::SetMouseCursor(nwse ? ImGuiMouseCursor_ResizeNWSE : ImGuiMouseCursor_ResizeNESW);
        }
        else if (mode == 0 && hoverCorner >= 0)
            ImGui::SetMouseCursor((hoverCorner == 0 || hoverCorner == 3) ? ImGuiMouseCursor_ResizeNWSE : ImGuiMouseCursor_ResizeNESW);
        else
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }

    // Render 16:9 interactive preview surface
    auto* draw = ImGui::GetWindowDrawList();
    const float rounding = std::max(5.0f, font * 0.35f);
    const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
    const ImVec4 border = ImGui::GetStyleColorVec4(ImGuiCol_Border);
    const ImVec4 textDim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    const ImVec4 cyan(0.24f, 0.82f, 0.92f, 1.0f);
    const ImVec4 amber(0.95f, 0.64f, 0.22f, 1.0f);

    draw->AddRectFilled(pMin, pMax, ImGui::GetColorU32(bg), rounding);
    // Subtle rule-of-thirds grid lines
    const ImU32 gridCol = ImGui::GetColorU32(F6Motion::WithAlpha(border, 0.35f));
    draw->AddLine(ImVec2(pMin.x + padW / 3.0f, pMin.y + 2.0f), ImVec2(pMin.x + padW / 3.0f, pMax.y - 2.0f), gridCol, 1.0f);
    draw->AddLine(ImVec2(pMin.x + padW * 2.0f / 3.0f, pMin.y + 2.0f), ImVec2(pMin.x + padW * 2.0f / 3.0f, pMax.y - 2.0f), gridCol, 1.0f);
    draw->AddLine(ImVec2(pMin.x + 2.0f, pMin.y + padH / 3.0f), ImVec2(pMax.x - 2.0f, pMin.y + padH / 3.0f), gridCol, 1.0f);
    draw->AddLine(ImVec2(pMin.x + 2.0f, pMin.y + padH * 2.0f / 3.0f), ImVec2(pMax.x - 2.0f, pMin.y + padH * 2.0f / 3.0f), gridCol, 1.0f);

    // Orange work region (NR processing envelope)
    const float ww = padW * std::clamp(state.workX, 1.0f, 100.0f) * 0.01f;
    const float wh = padH * std::clamp(state.workY, 1.0f, 100.0f) * 0.01f;
    const float wx = pMin.x + (padW - ww) * 0.5f;
    const float wy = pMin.y + (padH - wh) * 0.5f;
    const ImVec2 wMin(wx, wy), wMax(wx + ww, wy + wh);
    draw->AddRectFilled(wMin, wMax, ImGui::GetColorU32(F6Motion::WithAlpha(amber, 0.12f)), 3.0f);
    draw->AddRect(wMin, wMax, ImGui::GetColorU32(F6Motion::WithAlpha(amber, 0.85f)), 3.0f, 0, 1.3f);

    // Cyan clear-center region (directly draggable)
    draw->AddRectFilled(cMin, cMax, ImGui::GetColorU32(F6Motion::WithAlpha(cyan, active ? 0.24f : 0.15f)), 3.0f);
    draw->AddRect(cMin, cMax, ImGui::GetColorU32(F6Motion::WithAlpha(cyan, 0.95f)), 3.0f, 0, active ? 2.0f : 1.5f);

    // Center crosshair
    const ImVec2 cMid((cMin.x + cMax.x) * 0.5f, (cMin.y + cMax.y) * 0.5f);
    draw->AddLine(ImVec2(cMid.x - 5.0f, cMid.y), ImVec2(cMid.x + 5.0f, cMid.y), ImGui::GetColorU32(cyan), 1.2f);
    draw->AddLine(ImVec2(cMid.x, cMid.y - 5.0f), ImVec2(cMid.x, cMid.y + 5.0f), ImGui::GetColorU32(cyan), 1.2f);

    // Interactive corner handles on clear-center box
    const ImVec2 updatedCorners[4] = { { cMin.x, cMin.y }, { cMax.x, cMin.y }, { cMin.x, cMax.y }, { cMax.x, cMax.y } };
    for (int k = 0; k < 4; ++k)
    {
        const bool hot = (k == hoverCorner) || (mode == 2);
        draw->AddCircleFilled(updatedCorners[k], hot ? 4.2f : 3.0f, ImGui::GetColorU32(cyan), 12);
    }

    // Outer border
    draw->AddRect(pMin, pMax, ImGui::GetColorU32(border), rounding);

    // Top-right pixel budget badge
    const float pixelPct = (state.workX * state.workY) * 0.01f;
    char badge[32];
    std::snprintf(badge, sizeof(badge), pixelBadgeFmt ? pixelBadgeFmt : "%.0f%%", pixelPct);
    const ImVec2 bSize = ImGui::CalcTextSize(badge);
    const ImVec2 bMin(pMax.x - bSize.x - 12.0f, pMin.y + 6.0f);
    const ImVec2 bMax(pMax.x - 6.0f, pMin.y + bSize.y + 10.0f);
    draw->AddRectFilled(bMin, bMax, ImGui::GetColorU32(F6Motion::WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_WindowBg), 0.82f)), 4.0f);
    draw->AddText(ImVec2(bMin.x + 3.0f, bMin.y + 2.0f), ImGui::GetColorU32(amber), badge);

    // Bottom-left compact numeric readout
    char info[64];
    std::snprintf(info, sizeof(info), "%.0f×%.0f%%  (%+.0f, %+.0f)", state.centerX, state.centerY, state.offsetX, state.offsetY);
    draw->AddText(ImVec2(pMin.x + 6.0f, pMax.y - ImGui::GetTextLineHeight() - 4.0f),
                  ImGui::GetColorU32(textDim), info);

    if (hovered && !active && hintText && *hintText)
        ImGui::SetTooltip("%s", hintText);

    ImGui::PopID();
    return committed;
}

// Interactive 16:9 screen position drag pad (e.g. for Magnifier static position).
inline bool ScreenPositionPad(const char* id, float& posXPercent, float& posYPercent, float boxSizePercent,
                              const char* hintText = nullptr)
{
    const float font = ImGui::GetFontSize();
    const float availW = std::max(150.0f, ImGui::GetContentRegionAvail().x);
    const float padW = std::min(availW, std::max(210.0f, font * 18.0f));
    const float padH = std::floor(padW * 9.0f / 16.0f);

    ImGui::PushID(id);
    const ImVec2 pMin = ImGui::GetCursorScreenPos();
    const ImVec2 pMax(pMin.x + padW, pMin.y + padH);
    ImGui::InvisibleButton("##pospad", ImVec2(padW, padH));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    bool changed = false;
    if (active)
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const float nx = std::clamp((mouse.x - pMin.x) / padW, 0.0f, 1.0f) * 100.0f;
        const float ny = std::clamp((mouse.y - pMin.y) / padH, 0.0f, 1.0f) * 100.0f;
        if (std::fabs(nx - posXPercent) > 0.05f || std::fabs(ny - posYPercent) > 0.05f)
        {
            posXPercent = nx;
            posYPercent = ny;
            changed = true;
        }
    }
    if (hovered || active)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    auto* draw = ImGui::GetWindowDrawList();
    const float rounding = std::max(5.0f, font * 0.35f);
    const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
    const ImVec4 border = ImGui::GetStyleColorVec4(ImGuiCol_Border);
    const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
    const ImVec4 textDim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);

    draw->AddRectFilled(pMin, pMax, ImGui::GetColorU32(bg), rounding);
    // Center cross guides
    const ImU32 guideCol = ImGui::GetColorU32(F6Motion::WithAlpha(border, 0.45f));
    draw->AddLine(ImVec2(pMin.x + padW * 0.5f, pMin.y + 3.0f), ImVec2(pMin.x + padW * 0.5f, pMax.y - 3.0f), guideCol, 1.0f);
    draw->AddLine(ImVec2(pMin.x + 3.0f, pMin.y + padH * 0.5f), ImVec2(pMax.x - 3.0f, pMin.y + padH * 0.5f), guideCol, 1.0f);

    // Magnifier box representation
    const float side = std::clamp(boxSizePercent, 5.0f, 50.0f) * 0.01f * padH;
    const float half = side * 0.5f;
    const float cx = std::clamp(pMin.x + padW * (posXPercent * 0.01f), pMin.x + half, pMax.x - half);
    const float cy = std::clamp(pMin.y + padH * (posYPercent * 0.01f), pMin.y + half, pMax.y - half);
    const ImVec2 bMin(cx - half, cy - half);
    const ImVec2 bMax(cx + half, cy + half);
    draw->AddRectFilled(bMin, bMax, ImGui::GetColorU32(F6Motion::WithAlpha(accent, active ? 0.34f : 0.20f)), 3.0f);
    draw->AddRect(bMin, bMax, ImGui::GetColorU32(accent), 3.0f, 0, active ? 2.0f : 1.4f);
    draw->AddCircleFilled(ImVec2(cx, cy), 2.5f, ImGui::GetColorU32(accent), 10);

    draw->AddRect(pMin, pMax, ImGui::GetColorU32(border), rounding);

    char coord[32];
    std::snprintf(coord, sizeof(coord), "X %.0f%%  Y %.0f%%", posXPercent, posYPercent);
    draw->AddText(ImVec2(pMin.x + 6.0f, pMax.y - ImGui::GetTextLineHeight() - 3.0f),
                  ImGui::GetColorU32(textDim), coord);

    if (hovered && !active && hintText && *hintText)
        ImGui::SetTooltip("%s", hintText);

    ImGui::PopID();
    return changed;
}

// Visual 2x2 miniature monitor corner selector for HUD overlay placement (0=TL, 1=TR, 2=BL, 3=BR).
inline bool ScreenCornerPicker(const char* id, int& corner, bool horizontalHud, const char* const cornerLabels[4])
{
    const float font = ImGui::GetFontSize();
    const float availW = std::max(140.0f, ImGui::GetContentRegionAvail().x);
    const float screenW = std::min(availW, std::max(180.0f, font * 14.0f));
    const float screenH = std::floor(screenW * 9.0f / 16.0f);
    const float gap = 4.0f;
    const float pad = 5.0f;
    const float cellW = (screenW - pad * 2.0f - gap) * 0.5f;
    const float cellH = (screenH - pad * 2.0f - gap) * 0.5f;

    bool changed = false;
    ImGui::PushID(id);
    const ImVec2 pMin = ImGui::GetCursorScreenPos();
    const ImVec2 pMax(pMin.x + screenW, pMin.y + screenH);
    auto* draw = ImGui::GetWindowDrawList();
    const float rounding = std::max(5.0f, font * 0.38f);
    const ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
    const ImVec4 hoverBg = ImGui::GetStyleColorVec4(ImGuiCol_HeaderHovered);
    const ImVec4 activeBg = ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive);
    const ImVec4 border = ImGui::GetStyleColorVec4(ImGuiCol_Border);
    const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
    const ImVec4 textMain = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const ImVec4 textDim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);

    draw->AddRectFilled(pMin, pMax, ImGui::GetColorU32(bg), rounding);
    draw->AddRect(pMin, pMax, ImGui::GetColorU32(border), rounding);

    for (int i = 0; i < 4; ++i)
    {
        const int col = i % 2;
        const int row = i / 2;
        const ImVec2 cMin(pMin.x + pad + col * (cellW + gap), pMin.y + pad + row * (cellH + gap));
        const ImVec2 cMax(cMin.x + cellW, cMin.y + cellH);

        ImGui::SetCursorScreenPos(cMin);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##corner", ImVec2(cellW, cellH)) && corner != i)
        {
            corner = i;
            changed = true;
        }
        const bool selected = (corner == i);
        const bool hovered = ImGui::IsItemHovered();
        const ImGuiID itemId = ImGui::GetItemID();
        const float selT = F6Motion::Approach(itemId ^ 0x6101u, selected ? 1.0f : 0.0f, F6Motion::kToggleSpeed);
        const float hovT = F6Motion::Approach(itemId ^ 0x6102u, hovered ? 1.0f : 0.0f, F6Motion::kHoverSpeed);

        ImVec4 cellFill = F6Motion::LerpColor(ImVec4(0, 0, 0, 0), hoverBg, hovT * 0.55f);
        cellFill = F6Motion::LerpColor(cellFill, activeBg, selT * 0.65f);
        if (cellFill.w > 0.01f)
            draw->AddRectFilled(cMin, cMax, ImGui::GetColorU32(cellFill), 3.5f);
        if (selT > 0.1f)
            draw->AddRect(cMin, cMax, ImGui::GetColorU32(F6Motion::WithAlpha(accent, selT)), 3.5f, 0, 1.2f);

        // Mini HUD pill icon anchored in the actual corner (horizontal or vertical bar preview)
        const float hudW = horizontalHud ? cellW * 0.42f : cellW * 0.18f;
        const float hudH = horizontalHud ? cellH * 0.22f : cellH * 0.46f;
        const float inset = 4.0f;
        const float hx = (col == 0) ? (cMin.x + inset) : (cMax.x - inset - hudW);
        const float hy = (row == 0) ? (cMin.y + inset) : (cMax.y - inset - hudH);
        const ImVec4 hudCol = F6Motion::LerpColor(F6Motion::WithAlpha(textDim, 0.35f), accent, selT);
        draw->AddRectFilled(ImVec2(hx, hy), ImVec2(hx + hudW, hy + hudH), ImGui::GetColorU32(hudCol), 2.0f);

        if (cornerLabels && cornerLabels[i])
        {
            const ImVec2 tSize = ImGui::CalcTextSize(cornerLabels[i]);
            draw->AddText(ImVec2(cMin.x + (cellW - tSize.x) * 0.5f, cMin.y + (cellH - tSize.y) * 0.5f),
                          ImGui::GetColorU32(F6Motion::LerpColor(textDim, textMain, std::max(selT, hovT * 0.8f))),
                          cornerLabels[i]);
        }
        ImGui::PopID();
    }

    ImGui::SetCursorScreenPos(pMin);
    ImGui::Dummy(ImVec2(screenW, screenH));
    ImGui::PopID();
    return changed;
}
} // namespace NextgenWidgets
