#pragma once
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include "F6Motion.h"
#include "NextgenUi.h"
#include <algorithm>
namespace NextgenSection
{
struct BulkRequest { ImGuiID window = 0; int from = -1, to = -1; bool open = false; };
inline BulkRequest& Bulk() { static BulkRequest r; return r; }
inline void ApplyBulk()
{
    const auto& r = Bulk();
    const int f = ImGui::GetFrameCount();
    if (r.window == ImGui::GetCurrentWindow()->ID && f >= r.from && f <= r.to) ImGui::SetNextItemOpen(r.open);
}
inline void ContextMenu()
{
    const ImGuiID owner = ImGui::GetCurrentWindow()->ID;
    if (!ImGui::BeginPopupContextItem("##section-bulk")) return;
    const bool en = NextgenUi::English();
    const int f = ImGui::GetFrameCount();
    if (ImGui::Selectable(en ? "Expand all sections on this page" : "展开本页全部分区")) Bulk() = { owner, f + 1, f + 3, true };
    if (ImGui::Selectable(en ? "Collapse all sections on this page" : "折叠本页全部分区")) Bulk() = { owner, f + 1, f + 3, false };
    ImGui::EndPopup();
}
// Slim accent marker ahead of the disclosure arrow of the item just drawn (a framed header).
inline void Marker(bool open)
{
    const float t = F6Motion::Approach(ImGui::GetItemID() ^ 0x5EC7u, open ? 1.0f : 0.0f, F6Motion::kToggleSpeed);
    if (t <= 0.01f) return;
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const float font = ImGui::GetFontSize();
    const float width = std::max(2.0f, font * .12f);
    const float inset = (max.y - min.y) * (0.5f - 0.26f * t);
    const float x = min.x + font * .16f;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(x, min.y + inset), ImVec2(x + width, max.y - inset),
        ImGui::GetColorU32(F6Motion::WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), t)), width * 0.5f);
}
inline bool Header(const char* label, ImGuiTreeNodeFlags flags = 0)
{
    ApplyBulk();
    const bool open = ImGui::CollapsingHeader(label, flags);
    Marker(open);
    ContextMenu();
    return open;
}
}
