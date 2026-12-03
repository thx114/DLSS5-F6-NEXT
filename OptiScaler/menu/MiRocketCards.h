#pragma once

#include "F6Motion.h"
#include "MiPreviewCache.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>
#include <vector>

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <mods/gimi/MiRocketCatalog.h>

namespace MiRocketCardsDetail
{
// Compute center-cropped UV coordinates so any aspect-ratio preview image fills the
// vertical portrait frame cleanly ("object-fit: cover") without distortion.
inline void ComputeCoverUv(int imgW, int imgH, float boxW, float boxH, ImVec2& uv0, ImVec2& uv1)
{
    uv0 = ImVec2(0.0f, 0.0f);
    uv1 = ImVec2(1.0f, 1.0f);
    if (imgW <= 0 || imgH <= 0 || boxW <= 0.0f || boxH <= 0.0f)
        return;

    const float imgAspect = static_cast<float>(imgW) / static_cast<float>(imgH);
    const float boxAspect = boxW / boxH;
    if (imgAspect > boxAspect)
    {
        const float keep = boxAspect / imgAspect;
        const float pad = (1.0f - keep) * 0.5f;
        uv0.x = pad;
        uv1.x = 1.0f - pad;
    }
    else if (imgAspect < boxAspect)
    {
        const float keep = imgAspect / boxAspect;
        const float pad = (1.0f - keep) * 0.5f;
        // Favor slightly upper-center framing (35% top / 65% bottom) so character faces stay centered!
        uv0.y = pad * 0.7f;
        uv1.y = 1.0f - pad * 1.3f;
        if (uv1.y < uv0.y + 0.05f) { uv0.y = pad; uv1.y = 1.0f - pad; }
    }
}

// Extract the first UTF-8 codepoint for the minimalist fallback monogram.
inline std::string FirstGlyphUtf8(const std::string& name)
{
    if (name.empty()) return "M";
    const unsigned char c = static_cast<unsigned char>(name[0]);
    size_t len = 1;
    if ((c & 0xE0u) == 0xC0u) len = 2;
    else if ((c & 0xF0u) == 0xE0u) len = 3;
    else if ((c & 0xF8u) == 0xF0u) len = 4;
    if (len > name.size()) len = name.size();
    return name.substr(0, len);
}
} // namespace MiRocketCardsDetail

inline const gimi::RocketPackage* DrawMiRocketCards(
    const std::vector<gimi::RocketPackage>& packages,
    const gimi::runtime::Selection& selection,
    const char* groupId = "###mi.rocket.cards",
    const ImGuiTextFilter* searchFilter = nullptr,
    float maxHeight = 0.0f,
    const char* coverLabel = nullptr,
    const gimi::RocketPackage** coverRequested = nullptr,
    const char* addCoverLabel = nullptr)
{
    if (packages.empty()) return nullptr;

    static thread_local std::string lastSelection;
    static thread_local std::vector<std::string> selectedPaths;
    if (lastSelection != selection.ini) {
        selectedPaths.clear();
        for (const auto& path : gimi::ParsePackagePaths(selection.ini)) selectedPaths.push_back(gimi::CatalogPathKey(path));
        lastSelection = selection.ini;
    }

    std::vector<size_t> visibleIndices;
    visibleIndices.reserve(packages.size());
    for (size_t i = 0; i < packages.size(); ++i)
    {
        if (searchFilter && searchFilter->IsActive())
        {
            if (!searchFilter->PassFilter(packages[i].name.c_str()) &&
                !searchFilter->PassFilter(packages[i].selection.ini.c_str()))
                continue;
        }
        visibleIndices.push_back(i);
    }
    if (visibleIndices.empty()) return nullptr;

    const gimi::RocketPackage* clicked = nullptr;
    const auto& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float availW = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float gap = std::max(8.0f, font * 0.65f);

    // Responsive portrait card grid: 1..5 columns depending on available width.
    const float targetCardW = std::clamp(font * 10.8f, 142.0f, 196.0f);
    int columns = std::max(1, static_cast<int>(std::floor((availW + gap) / (targetCardW + gap))));
    columns = std::min(columns, 5);
    if (visibleIndices.size() == 1)
        columns = std::min(columns, 4);

    const float scrollbarReserve = visibleIndices.size() > static_cast<size_t>(columns * 2) ? style.ScrollbarSize + 4.0f : 0.0f;
    const float gridW = std::max(1.0f, availW - scrollbarReserve);
    const float cardW = std::max(80.0f, std::floor((gridW - gap * (columns - 1)) / static_cast<float>(columns)));
    const float previewH = std::floor(cardW * 1.15f);
    const float footerH = ImGui::GetTextLineHeight() + style.FramePadding.y * 1.9f;
    const float cardH = previewH + footerH;
    const bool hasCoverAction = addCoverLabel && coverRequested;
    const float rowH = cardH + (hasCoverAction ? style.ItemSpacing.y + ImGui::GetFrameHeight() : 0.0f);
    const int totalRows = static_cast<int>((visibleIndices.size() + columns - 1) / columns);
    const float contentH = totalRows * rowH + std::max(0, totalRows - 1) * gap;

    float childH = contentH;
    if (maxHeight > 0.0f)
        childH = std::min(contentH, maxHeight);
    else if (totalRows > 2)
        childH = std::min(contentH, rowH * 2.15f + gap * 2.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    if (ImGui::BeginChild(groupId, ImVec2(0.0f, childH), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground))
    {
        auto* draw = ImGui::GetWindowDrawList();
        const float rounding = std::max(5.0f, font * 0.40f);
        const ImVec4 bgBase = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
        const ImVec4 bgActive = ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive);
        const ImVec4 bgHover = ImGui::GetStyleColorVec4(ImGuiCol_HeaderHovered);
        const ImVec4 borderBase = ImGui::GetStyleColorVec4(ImGuiCol_Border);
        const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
        const ImVec4 textMain = ImGui::GetStyleColorVec4(ImGuiCol_Text);
        const ImVec4 textDim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        const ImVec4 winBg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);

        ImGuiListClipper clipper;
        clipper.Begin(totalRows, rowH + gap);
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            {
                const ImVec2 rowStart = ImGui::GetCursorScreenPos();
                for (int col = 0; col < columns; ++col)
                {
                    const size_t idxInVisible = static_cast<size_t>(row * columns + col);
                    if (idxInVisible >= visibleIndices.size())
                        break;

                    const auto& package = packages[visibleIndices[idxInVisible]];
                    const auto pathKey = gimi::CatalogPathKey(std::filesystem::u8path(package.selection.ini));
                    const bool isSelected = std::find(selectedPaths.begin(), selectedPaths.end(), pathKey) != selectedPaths.end();

                    ImGui::SetCursorScreenPos(ImVec2(rowStart.x + col * (cardW + gap), rowStart.y));

                    ImGui::PushID(package.selection.ini.c_str());
                    const ImVec2 pMin = ImGui::GetCursorScreenPos();
                    const ImVec2 pMax(pMin.x + cardW, pMin.y + cardH);
                    if (ImGui::InvisibleButton("##modcard", ImVec2(cardW, cardH), ImGuiButtonFlags_EnableNav))
                        clicked = &package;

                    const ImGuiID itemId = ImGui::GetItemID();
                    const bool hovered = ImGui::IsItemHovered();
                    const bool focused = ImGui::IsItemFocused();
                    const float hovT = F6Motion::Approach(itemId ^ 0x8101u, hovered ? 1.0f : 0.0f, F6Motion::kHoverSpeed);
                    const float selT = F6Motion::Approach(itemId ^ 0x8102u, isSelected ? 1.0f : 0.0f, F6Motion::kToggleSpeed);

                    // Card surface + subtle animated hover/selected tint
                    ImVec4 cardFill = F6Motion::LerpColor(bgBase, bgHover, hovT * 0.65f);
                    cardFill = F6Motion::LerpColor(cardFill, bgActive, selT * 0.55f);
                    draw->AddRectFilled(pMin, pMax, ImGui::GetColorU32(cardFill), rounding);

                    // Top portrait preview region
                    const ImVec2 imgMin(pMin.x + 1.0f, pMin.y + 1.0f);
                    const ImVec2 imgMax(pMax.x - 1.0f, pMin.y + previewH);
                    const ImVec4 placeholderBg = F6Motion::LerpColor(winBg, bgBase, 0.45f);
                    draw->AddRectFilled(imgMin, imgMax, ImGui::GetColorU32(placeholderBg),
                                        rounding - 1.0f, ImDrawFlags_RoundCornersTop);

                    const auto preview = MiPreviewCache::Get(package.selection.ini);
                    if (preview.state == MiPreviewCache::LookupResult::State::Ready)
                    {
                        const float imgAlpha = F6Motion::Approach(itemId ^ 0x8103u, 1.0f, 12.0f);
                        ImVec2 uv0, uv1;
                        MiRocketCardsDetail::ComputeCoverUv(preview.width, preview.height,
                                                            imgMax.x - imgMin.x, imgMax.y - imgMin.y, uv0, uv1);
                        draw->AddImageRounded(preview.texture, imgMin, imgMax, uv0, uv1,
                                              ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, imgAlpha)),
                                              rounding - 1.0f, ImDrawFlags_RoundCornersTop);
                    }
                    else
                    {
                        // Minimalist editorial monogram placeholder when loading or no preview image exists
                        const std::string glyph = preview.state == MiPreviewCache::LookupResult::State::Loading
                            ? "..." : MiRocketCardsDetail::FirstGlyphUtf8(package.name);
                        const float monoScale = preview.state == MiPreviewCache::LookupResult::State::Loading ? 1.2f : 2.2f;
                        const float monoSize = font * monoScale;
                        const ImVec2 gSize = ImGui::GetFont()->CalcTextSizeA(monoSize, FLT_MAX, 0.0f, glyph.c_str());
                        const ImVec2 center((imgMin.x + imgMax.x) * 0.5f, (imgMin.y + imgMax.y) * 0.5f);
                        const float ringR = std::min(cardW, previewH) * 0.22f;
                        draw->AddCircle(center, ringR,
                                        ImGui::GetColorU32(F6Motion::WithAlpha(accent, 0.22f + 0.18f * selT)), 28, 1.2f);
                        draw->AddText(ImGui::GetFont(), monoSize,
                                      ImVec2(center.x - gSize.x * 0.5f, center.y - gSize.y * 0.5f),
                                      ImGui::GetColorU32(F6Motion::LerpColor(textDim, accent, 0.35f + 0.45f * selT)),
                                      glyph.c_str());
                    }

                    // Subtle bottom divider between preview and caption
                    draw->AddLine(ImVec2(pMin.x + 1.0f, pMin.y + previewH),
                                  ImVec2(pMax.x - 1.0f, pMin.y + previewH),
                                  ImGui::GetColorU32(F6Motion::WithAlpha(borderBase, 0.65f)), 1.0f);

                    // Top-right active indicator pill when applied
                    if (selT > 0.05f)
                    {
                        const float dotR = std::max(3.5f, font * 0.24f);
                        const float pad = font * 0.45f;
                        const ImVec2 badgeMax(imgMax.x - pad, imgMin.y + pad + dotR * 2.8f);
                        const ImVec2 badgeMin(badgeMax.x - dotR * 2.8f, imgMin.y + pad);
                        draw->AddRectFilled(badgeMin, badgeMax,
                                            ImGui::GetColorU32(F6Motion::WithAlpha(winBg, 0.82f * selT)), dotR * 1.4f);
                        draw->AddCircleFilled(ImVec2((badgeMin.x + badgeMax.x) * 0.5f, (badgeMin.y + badgeMax.y) * 0.5f),
                                              dotR, ImGui::GetColorU32(F6Motion::WithAlpha(accent, selT)), 16);
                    }

                    // Minimalist single-line title footer (no redundant action subtitle)
                    const float textPadX = style.FramePadding.x * 1.1f;
                    const float textH = ImGui::GetTextLineHeight();
                    const float titleY = pMin.y + previewH + (footerH - textH) * 0.5f;
                    const ImVec2 titleMin(pMin.x + textPadX, titleY);
                    const ImVec2 titleMax(pMax.x - textPadX, titleY + textH * 1.15f);
                    draw->PushClipRect(titleMin, titleMax, true);
                    ImGui::RenderTextEllipsis(draw, titleMin, titleMax, titleMax.x,
                                              package.name.c_str(), package.name.c_str() + package.name.size(), nullptr);
                    draw->PopClipRect();

                    // Card border (smoothly highlights on hover/selection)
                    const ImVec4 borderCol = F6Motion::LerpColor(
                        F6Motion::LerpColor(borderBase, accent, hovT * 0.45f),
                        accent, selT);
                    const float borderThick = 1.0f + 0.6f * selT;
                    draw->AddRect(pMin, pMax, ImGui::GetColorU32(borderCol), rounding, 0, borderThick);

                    if (focused)
                        draw->AddRect(pMin, pMax, ImGui::GetColorU32(ImGuiCol_NavCursor), rounding, 0, 1.5f);

                    if (coverLabel && coverRequested && ImGui::BeginPopupContextItem("##mod-cover"))
                    {
                        if (ImGui::MenuItem(coverLabel)) *coverRequested = &package;
                        ImGui::EndPopup();
                    }
                    else if (hovered)
                    {
                        if (!preview.sourceFilename.empty())
                            ImGui::SetTooltip("%s\n%s\n[%s]", package.name.c_str(),
                                              package.selection.ini.c_str(), preview.sourceFilename.c_str());
                        else
                            ImGui::SetTooltip("%s\n%s", package.name.c_str(), package.selection.ini.c_str());
                    }
                    if (hasCoverAction && preview.state == MiPreviewCache::LookupResult::State::None)
                    {
                        ImGui::SetCursorScreenPos(ImVec2(pMin.x, pMax.y + style.ItemSpacing.y));
                        ImGui::BeginDisabled(!coverLabel);
                        if (ImGui::Button(addCoverLabel, ImVec2(cardW, 0.0f))) *coverRequested = &package;
                        ImGui::EndDisabled();
                    }
                    ImGui::PopID();
                }
                const float rowGap = row + 1 < totalRows ? gap : 0.0f;
                ImGui::SetCursorScreenPos(ImVec2(rowStart.x, rowStart.y + rowH + rowGap - style.ItemSpacing.y));
                ImGui::Dummy(ImVec2(0.0f, 0.0f));
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    return clicked;
}
