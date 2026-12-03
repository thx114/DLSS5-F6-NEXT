#pragma once

#include "MenuPages.h"
#include <imgui/imgui.h>

// DLSS5 NEXT presentation layer for the unmodified F5 feature pages.
// This owns appearance and navigation only; it does not own feature state.
namespace NextgenUi
{
class StyleScope final
{
public:
    explicit StyleScope(bool lightTheme);
    ~StyleScope();

    StyleScope(const StyleScope&) = delete;
    StyleScope& operator=(const StyleScope&) = delete;

private:
    void Color(ImGuiCol idx, const ImVec4& value);
    void Var(ImGuiStyleVar idx, float value);
    void Var(ImGuiStyleVar idx, const ImVec2& value);

    int colors_ = 0;
    int vars_ = 0;
};

// Geometry-only modern look for HUD overlays (perf overlay, splash, toasts, lamps):
// rounding/padding/border; never touches colours, alpha or OverlaysUseTheme.
class OverlayStyleScope final
{
public:
    OverlayStyleScope();
    ~OverlayStyleScope();
    OverlayStyleScope(const OverlayStyleScope&) = delete;
    OverlayStyleScope& operator=(const OverlayStyleScope&) = delete;
private:
    int vars_ = 0;
};

// Readable text/icon colour drawn on top of a filled accent surface.
ImVec4 OnAccentText();
// Filled accent call-to-action (e.g. unsaved Save). Every Push must be paired with Pop.
void PushPrimaryButton();
void PopPrimaryButton();
// Soft multi-layer elevation shadow behind the current ImGui window.
void DrawWindowShadow();

// SR / NR / FG / Settings tabs with group-specific page tabs. Requests are consumed
// by the existing page owner on its next draw; rendering never changes feature state.
void RenderHeader(MenuPages::Page currentPage, MenuPages::ModAccess modAccess);
// Request the Ctrl+F quick page-jump popup to open on the next RenderHeader draw.
void RequestPageSearch();
// Footer choices edit the existing in-memory language/theme. Returns true for
// a theme change; the owner rebuilds after temporary style scopes are gone.
bool RenderFooterLanguage();
// Keep semantic status colours readable on the active light menu surfaces.
ImVec4 ReadableTextColor(const ImVec4& colour);
// Continue the footer row only when the next control fits inside its content area.
void FooterSameLineIfFits(float nextWidth, float spacing = -1.0f);
bool English();
void SetEnglish(bool english);
} // namespace NextgenUi
