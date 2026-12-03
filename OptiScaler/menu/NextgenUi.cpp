#include "pch.h"
#include "F6Motion.h"
#include "NextgenUi.h"
#include "NextgenNrLayers.h"

#include <Config.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cstdio>
#include <initializer_list>
#include <string>

// NEXT nav labels are simplified Chinese; keep narrow literals UTF-8 on any system codepage.
#if defined(_MSC_VER)
#pragma execution_character_set("utf-8")
#endif

namespace NextgenUi
{
namespace
{
bool searchRequested = false;

bool QueryMatches(const char* query, std::initializer_list<const char*> fields)
{
    if (!query || !*query) return true;
    auto lowerAscii = [](const char* s)
    {
        std::string out;
        if (!s) return out;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
            out.push_back(*p < 0x80 ? static_cast<char>(std::tolower(*p)) : static_cast<char>(*p));
        return out;
    };
    const std::string needle = lowerAscii(query);
    for (const char* field : fields)
    {
        if (lowerAscii(field).find(needle) != std::string::npos)
            return true;
    }
    return false;
}

ImVec4 Alpha(ImVec4 color, float alpha)
{
    color.w = alpha;
    return color;
}

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t, float alpha = 1.0f)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, alpha);
}

// F6 brand accent: warm amber, deepened on light surfaces to keep text contrast.
ImVec4 AccentColor(bool lightTheme)
{
    return lightTheme ? ImVec4(0.64f, 0.38f, 0.04f, 1.0f) : ImVec4(0.96f, 0.71f, 0.33f, 1.0f);
}

ImVec4 AccentHoverColor(bool lightTheme)
{
    return lightTheme ? ImVec4(0.55f, 0.32f, 0.02f, 1.0f) : ImVec4(1.00f, 0.79f, 0.44f, 1.0f);
}

const char* Label(const char* chinese, const char* english)
{
    if (English())
        return english;
    for (const char* p = chinese; *p;)
    {
        unsigned int code = 0;
        const int length = ImTextCharFromUtf8(&code, p, nullptr);
        if (length <= 0 || !ImGui::GetFont()->IsGlyphInFont(static_cast<ImWchar>(code)))
            return english;
        p += length;
    }
    return chinese;
}

bool LightTheme() { return Config::Instance()->LightTheme.value_or_default(); }

float PillRounding(float width, float height) { return std::max(0.0f, std::min(width, height) * 0.5f); }

// Raised thumb inside a recessed segmented strip: lighter than the track in both themes.
ImU32 SegmentThumbColor()
{
    return ImGui::GetColorU32(LightTheme() ? ImGuiCol_PopupBg : ImGuiCol_Button);
}

bool Tab(const char* id, const char* label, bool selected, float width, float height, bool primary = false,
         bool drawStaticSelection = true, bool disabled = false)
{
    const ImVec2 low = ImGui::GetCursorScreenPos();
    const ImVec2 high(low.x + width, low.y + height);
    ImGui::BeginDisabled(disabled);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, height), ImGuiButtonFlags_EnableNav);
    const ImGuiID itemId = ImGui::GetItemID();
    const bool hovered = ImGui::IsItemHovered();
    ImGui::EndDisabled();
    const float selT = F6Motion::Approach(itemId ^ 0x4101u, selected ? 1.0f : 0.0f, F6Motion::kToggleSpeed);
    const float hovT = F6Motion::Approach(itemId ^ 0x4102u, hovered ? 1.0f : 0.0f, F6Motion::kHoverSpeed);

    auto* draw = ImGui::GetWindowDrawList();
    const float rounding = PillRounding(width, height);
    if (drawStaticSelection && selT > 0.01f)
    {
        const ImVec4 targetBg = ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive);
        draw->AddRectFilled(low, high, ImGui::GetColorU32(F6Motion::WithAlpha(targetBg, targetBg.w * selT)), rounding);
        const ImVec4 ring = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
        draw->AddRect(low, high, ImGui::GetColorU32(F6Motion::WithAlpha(ring, .45f * selT)), rounding);
    }
    if (hovT > 0.01f && !selected && !disabled)
    {
        const ImVec4 hovBg = ImGui::GetStyleColorVec4(ImGuiCol_HeaderHovered);
        draw->AddRectFilled(low, high, ImGui::GetColorU32(F6Motion::WithAlpha(hovBg, hovBg.w * hovT)), rounding);
    }

    const ImVec2 extent = ImGui::CalcTextSize(label);
    const float textBlend = disabled ? 0.0f : std::max(selT, hovT * 0.7f);
    ImVec4 textColor = F6Motion::LerpColor(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                                           ImGui::GetStyleColorVec4(ImGuiCol_Text), textBlend);
    // Primary destinations carry the accent on their label once selected.
    if (primary && !disabled)
        textColor = F6Motion::LerpColor(textColor, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), selT);
    if (disabled)
        textColor.w *= ImGui::GetStyle().DisabledAlpha;
    // Large fonts and very narrow windows must not paint over neighboring tabs.
    draw->PushClipRect(low, high, true);
    draw->AddText(ImVec2(low.x + std::max(2.0f, (width - extent.x) * 0.5f),
                         low.y + (height - extent.y) * 0.5f),
                  ImGui::GetColorU32(textColor), label);
    draw->PopClipRect();
    if (extent.x > width - 4.0f && hovered && !disabled)
        ImGui::SetTooltip("%s", label);
    return clicked && !disabled;
}

void SecondaryTabs(MenuPages::Page currentPage, MenuPages::Group group, bool revealCurrent, MenuPages::ModAccess modAccess)
{
    std::array<MenuPages::Page, MenuPages::kPageCount> pages {};
    std::array<float, MenuPages::kPageCount> widths {};
    size_t count = 0;
    float textWidth = 0.0f;
    for (const auto page : MenuPages::kNavigationPages)
    {
        if (MenuPages::GroupOf(page) != group || !MenuPages::IsVisiblePage(page))
            continue;
        if (!NextgenNrLayers::IsVisiblePage(page))
            continue;
        pages[count] = page;
        widths[count] = ImGui::CalcTextSize(Label(MenuPages::Label(page), MenuPages::Info(page).english)).x;
        textWidth += widths[count++];
    }

    // Single-page groups omit the secondary strip.
    if (count <= 1) return;
    const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float font = ImGui::GetFontSize(), height = ImGui::GetFrameHeight(), gap = std::max(1.0f, font * .16f);
    const float padding = std::clamp((available - gap * (count - 1) - textWidth) / count,
                                     font * 0.35f, font * 1.2f);
    float totalWidth = gap * (count - 1);
    for (size_t i = 0; i < count; ++i)
    {
        widths[i] = std::min(available, widths[i] + padding);
        totalWidth += widths[i];
    }
    const bool overflow = totalWidth > available + 0.1f;
    if (!overflow)
    {
        const float extra = std::max(0.0f, available - totalWidth) / count;
        for (size_t i = 0; i < count; ++i) widths[i] += extra;
        totalWidth = available;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, 0));
    ImGui::SetNextWindowContentSize(ImVec2(totalWidth, height));
    ImGui::BeginChild("##secondary-strip", ImVec2(available, height + (overflow ? ImGui::GetStyle().ScrollbarSize : 0.0f)),
                       ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoBackground);
    const auto strip = ImGui::GetCursorScreenPos();
    auto* draw = ImGui::GetWindowDrawList();
    const float stripRounding = PillRounding(totalWidth, height);
    draw->AddRectFilled(strip, ImVec2(strip.x + totalWidth, strip.y + height),
                        ImGui::GetColorU32(ImGuiCol_FrameBg), stripRounding);

    // Compute selected pill geometry and glide smoothly inside the recessed strip.
    float targetLeft = 0.0f, targetWidth = widths[0];
    float cursor = 0.0f;
    for (size_t i = 0; i < count; ++i)
    {
        if (pages[i] == currentPage)
        {
            targetLeft = cursor;
            targetWidth = widths[i];
            break;
        }
        cursor += widths[i] + gap;
    }
    const ImGuiID pillLeftKey = ImGui::GetID("sub-pill-left") ^ (static_cast<ImGuiID>(group) << 4);
    const ImGuiID pillWidthKey = ImGui::GetID("sub-pill-width") ^ (static_cast<ImGuiID>(group) << 4);
    const float pillLeft = F6Motion::Approach(pillLeftKey, targetLeft, F6Motion::kTabGlideSpeed, 0.25f);
    const float pillWidth = F6Motion::Approach(pillWidthKey, targetWidth, F6Motion::kTabGlideSpeed, 0.25f);
    const float inset = std::max(1.0f, font * .10f);
    const ImVec2 pillMin(strip.x + pillLeft + inset, strip.y + inset);
    const ImVec2 pillMax(strip.x + pillLeft + pillWidth - inset, strip.y + height - inset);
    const float pillRounding = PillRounding(pillMax.x - pillMin.x, pillMax.y - pillMin.y);
    // Soft drop under the raised thumb, then the thumb and a hairline rim.
    draw->AddRectFilled(ImVec2(pillMin.x, pillMin.y + inset), ImVec2(pillMax.x, pillMax.y + inset),
                        ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, LightTheme() ? .08f : .22f)), pillRounding);
    draw->AddRectFilled(pillMin, pillMax, SegmentThumbColor(), pillRounding);
    draw->AddRect(pillMin, pillMax, ImGui::GetColorU32(ImGuiCol_Border), pillRounding);

    for (size_t i = 0; i < count; ++i)
    {
        if (i)
            ImGui::SameLine();
        ImGui::PushID(static_cast<int>(pages[i]));
        const char* tabLabel = Label(MenuPages::Label(pages[i]), MenuPages::Info(pages[i]).english);
        if (Tab("##secondary-tab", tabLabel,
                pages[i] == currentPage, widths[i], height, false, false, !modAccess.Enables(pages[i])) && pages[i] != currentPage)
            MenuPages::RequestPage(pages[i]);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("%s\n%s", tabLabel,
                              Label("Ctrl+PgUp / Ctrl+PgDn 切换，滚轮也可切换",
                                    "Ctrl+PgUp / Ctrl+PgDn or mouse wheel to switch"));
        if (revealCurrent && pages[i] == currentPage)
            ImGui::SetScrollHereX(0.5f);
        ImGui::PopID();
    }
    const float wheel = ImGui::GetIO().MouseWheel;
    if (!overflow && wheel != 0.0f && ImGui::IsWindowHovered())
    {
        const int step = wheel < 0.0f ? 1 : -1;
        int cur = -1;
        for (size_t i = 0; i < count; ++i)
            if (pages[i] == currentPage) { cur = static_cast<int>(i); break; }
        if (cur >= 0)
        {
            for (int next = cur + step; next >= 0 && next < static_cast<int>(count); next += step)
            {
                if (modAccess.Enables(pages[static_cast<size_t>(next)]))
                {
                    MenuPages::RequestPage(pages[static_cast<size_t>(next)]);
                    break;
                }
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
}

void PageSearchPopup(MenuPages::Page current, MenuPages::ModAccess modAccess, const char* const* groupLabels)
{
    if (searchRequested)
    {
        searchRequested = false;
        ImGui::OpenPopup("##page-search");
    }
    auto* win = ImGui::GetCurrentWindow();
    const float font = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImVec2(win->Pos.x + win->Size.x * .5f, win->Pos.y + win->Size.y * .16f),
                            ImGuiCond_Appearing, ImVec2(.5f, 0.f));
    ImGui::SetNextWindowSize(ImVec2(std::min(win->Size.x * .70f, font * 30.f), 0.f));
    if (!ImGui::BeginPopup("##page-search")) return;

    static char query[64] {};
    static int selection = 0;
    if (ImGui::IsWindowAppearing())
    {
        query[0] = '\0';
        selection = 0;
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##query", Label("搜索页面…", "Search pages…"), query, sizeof(query)))
        selection = 0;
    ImGui::SetItemKeyOwner(ImGuiKey_UpArrow);
    ImGui::SetItemKeyOwner(ImGuiKey_DownArrow);

    struct Entry
    {
        MenuPages::Page page;
        const char* group;
        const char* label;
        bool enabled;
    };
    std::array<Entry, MenuPages::kPageCount> entries {};
    size_t n = 0;
    for (const auto p : MenuPages::kNavigationPages)
    {
        if (!MenuPages::IsVisiblePage(p) || !NextgenNrLayers::IsVisiblePage(p))
            continue;
        const auto group = MenuPages::GroupOf(p);
        if (!modAccess.Shows(group))
            continue;
        const char* label = Label(MenuPages::Label(p), MenuPages::Info(p).english);
        const char* groupLabel = groupLabels[static_cast<size_t>(group)];
        if (!QueryMatches(query, { MenuPages::Label(p), MenuPages::Info(p).english, groupLabel }))
            continue;
        entries[n++] = { p, groupLabel, label, modAccess.Enables(p) };
    }

    const int count = static_cast<int>(n);
    if (count > 0)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) ++selection;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) --selection;
        selection = std::clamp(selection, 0, count - 1);
    }
    else
        selection = 0;

    const bool enterPressed = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
    for (int i = 0; i < count; ++i)
    {
        const auto& e = entries[i];
        ImGui::PushID(static_cast<int>(e.page));
        const bool isCurrent = e.page == current;
        if (isCurrent)
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
        char line[160];
        std::snprintf(line, sizeof(line), "%s / %s", e.group, e.label);
        const ImGuiSelectableFlags selFlags = e.enabled ? 0 : ImGuiSelectableFlags_Disabled;
        const bool clicked = ImGui::Selectable(line, i == selection, selFlags);
        if (isCurrent)
            ImGui::PopStyleColor();
        if (i == selection && !ImGui::IsItemVisible())
            ImGui::SetScrollHereY();
        if ((clicked || (enterPressed && i == selection)) && e.enabled)
        {
            MenuPages::RequestPage(modAccess.Resolve(e.page));
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopID();
    }
    if (count == 0)
        ImGui::TextDisabled("%s", Label("没有匹配的页面", "No matching pages"));
    ImGui::Separator();
    ImGui::TextDisabled("%s", Label("Up/Down 选择 | Enter 打开 | Esc 关闭", "Up/Down select | Enter open | Esc close"));
    ImGui::EndPopup();
}
} // namespace

StyleScope::StyleScope(bool lightTheme)
{
    // Font-relative rhythm applies to the real pages while retaining the user's light/dark choice.
    // Layering (low -> high): translucent window, inset fields, neutral controls, opaque popups.
    // The warm F6 accent is reserved for selection, focus and primary actions.
    const ImVec4 accent = AccentColor(lightTheme);
    const ImVec4 accentHover = AccentHoverColor(lightTheme);

    const auto base = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    const auto text = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const ImVec4 field = Mix(base, text, lightTheme ? .050f : .060f, base.w);
    const ImVec4 control = Mix(base, text, lightTheme ? .085f : .105f, std::max(base.w, .92f));
    const ImVec4 popup = Mix(base, text, lightTheme ? .015f : .045f, std::max(base.w, .975f));

    Color(ImGuiCol_FrameBg, field);
    Color(ImGuiCol_PopupBg, popup);
    Color(ImGuiCol_Border, Alpha(text, lightTheme ? .15f : .10f));
    Color(ImGuiCol_Header, Alpha(text, lightTheme ? .060f : .070f));
    Color(ImGuiCol_HeaderHovered, Alpha(accentHover, lightTheme ? .12f : .14f));
    Color(ImGuiCol_HeaderActive, Alpha(accent, lightTheme ? .20f : .24f));
    Color(ImGuiCol_Button, control);
    Color(ImGuiCol_ButtonHovered, Alpha(accentHover, lightTheme ? .22f : .28f));
    Color(ImGuiCol_ButtonActive, Alpha(accent, lightTheme ? .36f : .44f));
    Color(ImGuiCol_FrameBgHovered, Mix(field, accentHover, lightTheme ? .10f : .12f, std::max(field.w, .85f)));
    Color(ImGuiCol_FrameBgActive, Mix(field, accent, lightTheme ? .18f : .22f, std::max(field.w, .90f)));
    Color(ImGuiCol_CheckMark, accent);
    Color(ImGuiCol_SliderGrab, Alpha(accent, .95f));
    Color(ImGuiCol_SliderGrabActive, accentHover);
    Color(ImGuiCol_Separator, Alpha(text, lightTheme ? .12f : .09f));
    // Native widgets nested inside custom sheets must use the same palette:
    // combo menus, tooltips, tab bars, table headers and keyboard selection.
    Color(ImGuiCol_Tab, field);
    Color(ImGuiCol_TabHovered, Alpha(accentHover, lightTheme ? .18f : .24f));
    Color(ImGuiCol_TabSelected, Alpha(accent, lightTheme ? .16f : .22f));
    Color(ImGuiCol_TabSelectedOverline, accent);
    Color(ImGuiCol_TabDimmed, field);
    Color(ImGuiCol_TabDimmedSelected, Alpha(accent, lightTheme ? .10f : .14f));
    Color(ImGuiCol_TabDimmedSelectedOverline, Alpha(accent, .55f));
    Color(ImGuiCol_TableHeaderBg, field);
    Color(ImGuiCol_TableBorderStrong, Alpha(text, lightTheme ? .14f : .10f));
    Color(ImGuiCol_TableBorderLight, Alpha(text, lightTheme ? .08f : .06f));
    Color(ImGuiCol_TableRowBgAlt, Alpha(text, lightTheme ? .025f : .022f));
    Color(ImGuiCol_TextSelectedBg, Alpha(accent, lightTheme ? .22f : .30f));
    Color(ImGuiCol_NavCursor, accentHover);
    Color(ImGuiCol_InputTextCursor, accentHover);
    Color(ImGuiCol_TextLink, accentHover);
    // Minimal overlay scrollbars: no track, a neutral thumb that warms up on interaction.
    Color(ImGuiCol_ScrollbarBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    Color(ImGuiCol_ScrollbarGrab, Alpha(text, lightTheme ? .22f : .18f));
    Color(ImGuiCol_ScrollbarGrabHovered, Alpha(accentHover, .60f));
    Color(ImGuiCol_ScrollbarGrabActive, accentHover);
    Color(ImGuiCol_SeparatorHovered, Alpha(accentHover, .65f));
    Color(ImGuiCol_SeparatorActive, accentHover);
    Color(ImGuiCol_ResizeGrip, Alpha(text, lightTheme ? .10f : .08f));
    Color(ImGuiCol_ResizeGripHovered, Alpha(accentHover, .65f));
    Color(ImGuiCol_ResizeGripActive, accentHover);
    Color(ImGuiCol_TreeLines, Alpha(text, lightTheme ? .18f : .20f));
    Color(ImGuiCol_PlotLines, Alpha(accent, .90f));
    Color(ImGuiCol_PlotLinesHovered, accentHover);
    Color(ImGuiCol_PlotHistogram, Alpha(accent, .85f));
    Color(ImGuiCol_PlotHistogramHovered, accentHover);

    const float font = ImGui::GetFontSize();
    Var(ImGuiStyleVar_WindowRounding, font * .70f);
    Var(ImGuiStyleVar_ChildRounding, font * .45f);
    Var(ImGuiStyleVar_PopupRounding, font * .45f);
    Var(ImGuiStyleVar_FrameRounding, font * .38f);
    Var(ImGuiStyleVar_GrabRounding, font * .38f);
    Var(ImGuiStyleVar_TabRounding, font * .38f);
    Var(ImGuiStyleVar_ScrollbarRounding, font);
    Var(ImGuiStyleVar_FramePadding, ImVec2(font * .58f, font * .30f));
    Var(ImGuiStyleVar_ItemSpacing, ImVec2(font * .58f, font * .40f));
    Var(ImGuiStyleVar_WindowPadding, ImVec2(font * .95f, font * .75f));
    Var(ImGuiStyleVar_ItemInnerSpacing, ImVec2(font * .38f, font * .26f));
    Var(ImGuiStyleVar_CellPadding, ImVec2(font * .42f, font * .22f));
    Var(ImGuiStyleVar_IndentSpacing, font * .90f);
    Var(ImGuiStyleVar_ScrollbarSize, font * .50f);
    Var(ImGuiStyleVar_GrabMinSize, font * .55f);
    Var(ImGuiStyleVar_FrameBorderSize, 0.0f);
    Var(ImGuiStyleVar_PopupBorderSize, 1.0f);
    Var(ImGuiStyleVar_SeparatorTextBorderSize, std::max(1.0f, font * .06f));
}

StyleScope::~StyleScope()
{
    ImGui::PopStyleVar(vars_);
    ImGui::PopStyleColor(colors_);
}

void StyleScope::Color(ImGuiCol idx, const ImVec4& value)
{
    ImGui::PushStyleColor(idx, value);
    ++colors_;
}

void StyleScope::Var(ImGuiStyleVar idx, float value)
{
    ImGui::PushStyleVar(idx, value);
    ++vars_;
}

void StyleScope::Var(ImGuiStyleVar idx, const ImVec2& value)
{
    ImGui::PushStyleVar(idx, value);
    ++vars_;
}

OverlayStyleScope::OverlayStyleScope()
{
    const float font = ImGui::GetFontSize();
    auto push = [&](ImGuiStyleVar idx, auto value)
    {
        ImGui::PushStyleVar(idx, value);
        ++vars_;
    };
    push(ImGuiStyleVar_WindowRounding, font * .55f);
    push(ImGuiStyleVar_ChildRounding, font * .35f);
    push(ImGuiStyleVar_PopupRounding, font * .45f);
    push(ImGuiStyleVar_FrameRounding, font * .35f);
    push(ImGuiStyleVar_WindowBorderSize, 0.0f);
    push(ImGuiStyleVar_WindowPadding, ImVec2(font * .75f, font * .50f));
}

OverlayStyleScope::~OverlayStyleScope()
{
    ImGui::PopStyleVar(vars_);
}

ImVec4 OnAccentText()
{
    // Dark ink on the bright dark-theme amber; white on the deeper light-theme amber.
    return Config::Instance()->LightTheme.value_or_default() ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                                             : ImVec4(0.10f, 0.07f, 0.03f, 1.0f);
}

void PushPrimaryButton()
{
    const bool light = Config::Instance()->LightTheme.value_or_default();
    const ImVec4 accent = AccentColor(light);
    ImGui::PushStyleColor(ImGuiCol_Button, accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, AccentHoverColor(light));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Mix(accent, ImVec4(0, 0, 0, 1), .18f));
    ImGui::PushStyleColor(ImGuiCol_Text, OnAccentText());
}

void PopPrimaryButton() { ImGui::PopStyleColor(4); }

void DrawWindowShadow()
{
    auto* window = ImGui::GetCurrentWindow();
    if (!window) return;
    const ImVec2 min = window->Pos, max(window->Pos.x + window->Size.x, window->Pos.y + window->Size.y);
    const float font = ImGui::GetFontSize();
    const float rounding = ImGui::GetStyle().WindowRounding;
    auto* draw = ImGui::GetBackgroundDrawList(window->Viewport);
    const float spread = font * 1.1f, offsetY = font * .25f;
    constexpr int kLayers = 8;
    const float peak = LightTheme() ? .045f : .085f;
    for (int i = kLayers; i >= 1; --i)
    {
        const float t = float(i) / kLayers;            // outer layers faint
        const float grow = spread * t;
        const float alpha = peak * (1.0f - t) * (1.0f - t) + peak * .15f;
        draw->AddRectFilled(ImVec2(min.x - grow, min.y - grow + offsetY), ImVec2(max.x + grow, max.y + grow + offsetY),
                            ImGui::GetColorU32(ImVec4(0, 0, 0, alpha)), rounding + grow);
    }
}

void RenderHeader(MenuPages::Page currentPage, MenuPages::ModAccess modAccess)
{
    using MenuPages::Group;
    using MenuPages::Page;
    if (!NextgenNrLayers::IsVisiblePage(currentPage))
    {
        currentPage = Page::NrStatus;
        MenuPages::RequestPage(currentPage);
    }
    const float available = ImGui::GetContentRegionAvail().x;
    const Group selected = MenuPages::GroupOf(currentPage);
    ImGui::PushID("nextgen-navigation");
    // Window-owned state avoids sharing remembered pages across ImGui contexts/windows.
    auto* storage = ImGui::GetStateStorage();
    const char* keys[] = { "last-sr", "last-nr", "last-fg", "last-mod", "last-filter", "last-settings" };
    static_assert(IM_ARRAYSIZE(keys) == MenuPages::kGroupCount);
    std::array<ImGuiID, MenuPages::kGroupCount> rememberedKeys {};
    for (size_t i = 0; i < rememberedKeys.size(); ++i)
        rememberedKeys[i] = ImGui::GetID(keys[i]);
    storage->SetInt(rememberedKeys[static_cast<size_t>(selected)], static_cast<int>(currentPage));
    const ImGuiID pageKey = ImGui::GetID("last-page");
    const ImGuiID widthKey = ImGui::GetID("last-width");
    const ImGuiID fontKey = ImGui::GetID("last-font");
    const ImGuiID languageKey = ImGui::GetID("last-language");
    const bool revealCurrent = storage->GetInt(pageKey, -1) != static_cast<int>(currentPage) ||
                               storage->GetFloat(widthKey, -1.0f) != available ||
                               storage->GetFloat(fontKey, -1.0f) != ImGui::GetFontSize() ||
                               storage->GetInt(languageKey, -1) != static_cast<int>(English());
    storage->SetInt(pageKey, static_cast<int>(currentPage));
    storage->SetFloat(widthKey, available);
    storage->SetFloat(fontKey, ImGui::GetFontSize());
    storage->SetInt(languageKey, static_cast<int>(English()));

    const char* labels[] = { "SR", "NR", "FG", "MOD", Label("滤镜", "Filters"), Label("设置", "Settings") };
    static_assert(IM_ARRAYSIZE(labels) == MenuPages::kGroupCount);
    auto activateGroup = [&](size_t i)
    {
        const Group group = static_cast<Group>(i);
        Page target = static_cast<Page>(storage->GetInt(rememberedKeys[i], static_cast<int>(MenuPages::DefaultPage(group))));
        if (static_cast<size_t>(target) >= MenuPages::kPageCount || MenuPages::GroupOf(target) != group ||
            !MenuPages::IsVisiblePage(target) || !NextgenNrLayers::IsVisiblePage(target))
            target = MenuPages::DefaultPage(group);
        MenuPages::RequestPage(modAccess.Resolve(target));
    };

    std::array<size_t, MenuPages::kGroupCount> visibleGroups {};
    size_t visibleCount = 0;
    size_t selectedIndex = 0;
    for (size_t i = 0; i < MenuPages::kGroupCount; ++i)
    {
        const Group group = static_cast<Group>(i);
        if (!modAccess.Shows(group)) continue;
        if (group == selected) selectedIndex = visibleCount;
        visibleGroups[visibleCount++] = i;
    }

    std::array<Page, MenuPages::kPageCount> groupPages {};
    size_t groupCount = 0;
    size_t currentGroupPageIdx = 0;
    for (const auto p : MenuPages::kNavigationPages)
    {
        if (MenuPages::GroupOf(p) != selected || !MenuPages::IsVisiblePage(p) ||
            !NextgenNrLayers::IsVisiblePage(p) || !modAccess.Enables(p))
            continue;
        if (p == currentPage) currentGroupPageIdx = groupCount;
        groupPages[groupCount++] = p;
    }

    const bool windowFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (windowFocused)
    {
        for (size_t k = 0; k < visibleCount && k < 6; ++k)
        {
            const ImGuiKey key = static_cast<ImGuiKey>(ImGuiKey_1 + static_cast<int>(k));
            if (ImGui::Shortcut(ImGuiMod_Ctrl | key, ImGuiInputFlags_RouteGlobal) &&
                static_cast<Group>(visibleGroups[k]) != selected)
                activateGroup(visibleGroups[k]);
        }
        if (groupCount > 1)
        {
            if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_PageDown, ImGuiInputFlags_RouteGlobal))
                MenuPages::RequestPage(modAccess.Resolve(groupPages[(currentGroupPageIdx + 1) % groupCount]));
            if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_PageUp, ImGuiInputFlags_RouteGlobal))
                MenuPages::RequestPage(modAccess.Resolve(groupPages[(currentGroupPageIdx + groupCount - 1) % groupCount]));
        }
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_F, ImGuiInputFlags_RouteGlobal))
            searchRequested = true;
    }

    const float font = ImGui::GetFontSize();
    const float barPad = std::max(2.0f, font * .16f);
    const float gap = std::max(1.0f, font * .20f);
    const float innerAvailable = std::max(1.0f, available - 2.0f * barPad);
    const float width = std::max(1.0f, (innerAvailable - gap * (std::max<size_t>(1, visibleCount) - 1)) /
                                           std::max<size_t>(1, visibleCount));
    const float tabHeight = font * 1.75f;
    const ImVec2 barOrigin = ImGui::GetCursorScreenPos();
    const ImVec2 barMax(barOrigin.x + available, barOrigin.y + tabHeight + 2.0f * barPad);
    const float barRounding = PillRounding(available, barMax.y - barOrigin.y);
    auto* headerDraw = ImGui::GetWindowDrawList();
    headerDraw->AddRectFilled(barOrigin, barMax, ImGui::GetColorU32(ImGuiCol_FrameBg), barRounding);

    // Gliding raised thumb behind the active destination: drawn before the labels so text stays on top.
    const float targetThumbX = barPad + static_cast<float>(selectedIndex) * (width + gap);
    const float thumbX = F6Motion::Approach(ImGui::GetID("primary-thumb-x"), targetThumbX, F6Motion::kTabGlideSpeed, 0.25f);
    const float thumbW = F6Motion::Approach(ImGui::GetID("primary-thumb-w"), width, F6Motion::kTabGlideSpeed, 0.25f);
    const ImVec2 thumbMin(barOrigin.x + thumbX, barOrigin.y + barPad);
    const ImVec2 thumbMax(thumbMin.x + thumbW, thumbMin.y + tabHeight);
    const float thumbRounding = PillRounding(thumbW, tabHeight);
    const float drop = std::max(1.0f, font * .08f);
    headerDraw->AddRectFilled(ImVec2(thumbMin.x, thumbMin.y + drop), ImVec2(thumbMax.x, thumbMax.y + drop),
                              ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, LightTheme() ? .08f : .24f)), thumbRounding);
    headerDraw->AddRectFilled(thumbMin, thumbMax, SegmentThumbColor(), thumbRounding);
    headerDraw->AddRectFilled(thumbMin, thumbMax, ImGui::GetColorU32(ImGuiCol_HeaderActive, .55f), thumbRounding);
    headerDraw->AddRect(thumbMin, thumbMax, ImGui::GetColorU32(ImGuiCol_CheckMark, .40f), thumbRounding);

    ImGui::SetCursorScreenPos(ImVec2(barOrigin.x + barPad, barOrigin.y + barPad));
    size_t visibleIndex = 0;
    for (size_t i = 0; i < MenuPages::kGroupCount; ++i)
    {
        const Group group = static_cast<Group>(i);
        if (!modAccess.Shows(group)) continue;
        if (visibleIndex)
            ImGui::SameLine(0, gap);
        ImGui::PushID(static_cast<int>(i));
        if (Tab("##primary-tab", labels[i], selected == group, width, tabHeight, true, false) && selected != group)
            activateGroup(i);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("%s  (Ctrl+%d)", labels[i], static_cast<int>(visibleIndex) + 1);
        ImGui::PopID();
        ++visibleIndex;
    }
    const float wheel = ImGui::GetIO().MouseWheel;
    if (wheel != 0.0f && visibleCount > 1 &&
        ImGui::IsMouseHoveringRect(barOrigin, barMax) &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
    {
        const int step = wheel < 0.0f ? 1 : -1;
        const int nextIdx = static_cast<int>(selectedIndex) + step;
        if (nextIdx >= 0 && nextIdx < static_cast<int>(visibleCount))
            activateGroup(visibleGroups[static_cast<size_t>(nextIdx)]);
    }
    ImGui::SetCursorScreenPos(ImVec2(barOrigin.x, barMax.y + font * .30f));

    SecondaryTabs(currentPage, selected, revealCurrent, modAccess);
    PageSearchPopup(currentPage, modAccess, labels);
    ImGui::PopID();
    ImGui::Dummy(ImVec2(0, font * .12f));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, font * .10f));
}

void RequestPageSearch() { searchRequested = true; }

void FooterSameLineIfFits(float nextWidth, float spacing)
{
    const float gap = spacing < 0.0f ? ImGui::GetStyle().ItemSpacing.x : spacing;
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + gap + nextWidth <= right)
        ImGui::SameLine(0.0f, gap);
}

bool RenderFooterLanguage()
{
    // Compact language names keep both theme choices inside the second footer
    // row at the supported minimum width. Original zh/en identities are retained.
    const char* labels[] = { "CN###zh", "EN###en" };
    bool themeChanged = false;
    ImGui::PushID("nextgen-footer-language");
    ImGui::BeginGroup();
    // Keep the variant visible with the menu open, without changing any window/key IDs.
    {
        // Brand badge: filled accent pill sized to the footer controls.
        const float frame = ImGui::GetFrameHeight();
        const ImVec2 textSize = ImGui::CalcTextSize("F6");
        const ImVec2 badgeSize(std::max(frame * 1.25f, textSize.x + frame * 0.7f), frame);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy(badgeSize);
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin, ImVec2(origin.x + badgeSize.x, origin.y + badgeSize.y),
                            ImGui::GetColorU32(ImGuiCol_CheckMark), PillRounding(badgeSize.x, badgeSize.y));
        draw->AddText(ImVec2(origin.x + (badgeSize.x - textSize.x) * 0.5f, origin.y + (badgeSize.y - textSize.y) * 0.5f),
                      ImGui::GetColorU32(OnAccentText()), "F6");
    }
    {
        const float side = ImGui::GetFrameHeight();
        FooterSameLineIfFits(side);
        if (ImGui::InvisibleButton("##page-search-btn", ImVec2(side, side), ImGuiButtonFlags_EnableNav))
            RequestPageSearch();
        const bool searchHovered = ImGui::IsItemHovered();
        const ImVec2 low = ImGui::GetItemRectMin();
        const float cx = low.x + side * 0.5f;
        const float cy = low.y + side * 0.5f;
        auto* draw = ImGui::GetWindowDrawList();
        if (searchHovered)
            draw->AddCircleFilled(ImVec2(cx, cy), side * 0.5f, ImGui::GetColorU32(ImGuiCol_HeaderHovered), 24);
        const ImU32 iconCol = ImGui::GetColorU32(searchHovered ? ImGuiCol_Text : ImGuiCol_TextDisabled);
        const float r = side * 0.20f;
        const float lx = cx - side * 0.06f;
        const float ly = cy - side * 0.06f;
        const float stroke = std::max(1.0f, side * 0.07f);
        draw->AddCircle(ImVec2(lx, ly), r, iconCol, 16, stroke);
        const float offset = r * 0.7071f;
        const float handle = side * 0.16f;
        draw->AddLine(ImVec2(lx + offset, ly + offset),
                      ImVec2(lx + offset + handle, ly + offset + handle), iconCol, stroke);
        if (searchHovered)
            ImGui::SetTooltip("%s", Label("搜索并跳转页面（Ctrl+F）", "Search and jump to a page (Ctrl+F)"));
    }
    for (int i = 0; i < IM_ARRAYSIZE(labels); ++i)
    {
        const float width = ImGui::CalcTextSize(labels[i], nullptr, true).x +
                            2.0f * ImGui::GetStyle().FramePadding.x;
        FooterSameLineIfFits(width);
        const bool selected = English() == (i == 1);
        const char* text = i == 0 ? "CN" : "EN";
        if (Tab(labels[i], text, selected, width, ImGui::GetFrameHeight()) && !selected)
            SetEnglish(i == 1);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Label("切换整个 F6 的显示语言；点击保存设置后记住选择。",
                                        "Change the F6 display language. Use Save Settings to remember the choice."));
    }
    auto* config = Config::Instance();
    for (int i = 0; i < 2; ++i)
    {
        const char* text = i == 0 ? Label("深色", "Dark") : Label("浅色", "Light");
        const float width = ImGui::CalcTextSize(text).x + 2.0f * ImGui::GetStyle().FramePadding.x;
        FooterSameLineIfFits(width);
        const bool selected = config->LightTheme.value_or_default() == (i == 1);
        if (Tab(i == 0 ? "##dark-theme" : "##light-theme", text, selected, width, ImGui::GetFrameHeight()) && !selected)
        {
            config->LightTheme = i == 1;
            themeChanged = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Label("立即切换浅色／深色；点击保存设置后记住选择。",
                                        "Change light/dark appearance now. Use Save Settings to remember the choice."));
    }
    ImGui::EndGroup();
    ImGui::PopID();
    return themeChanged;
}

ImVec4 ReadableTextColor(const ImVec4& colour)
{
    if (!Config::Instance()->LightTheme.value_or_default()) return colour;
    const auto background = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    if (background.x * .2126f + background.y * .7152f + background.z * .0722f <= .5f)
        return colour; // Explicitly dark overlays retain their bright status text.
    // Existing status hues were chosen for dark backgrounds. Lower their
    // luminance for light cards, popups and disabled text without changing hue
    // or caller alpha; dark mode and non-text graphics keep their own palette.
    const float luminance = colour.x * .2126f + colour.y * .7152f + colour.z * .0722f;
    const float scale = luminance > .28f ? .28f / luminance : 1.0f;
    return ImVec4(colour.x * scale, colour.y * scale, colour.z * scale, colour.w);
}

bool English()
{
    return Config::Instance()->MenuLanguage.value_or_default() == "en";
}

void SetEnglish(bool english)
{
    Config::Instance()->MenuLanguage = std::string(english ? "en" : "zh");
}
} // namespace NextgenUi
