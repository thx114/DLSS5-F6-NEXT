#pragma once

#include "DlssNr_Common.h"
#include <dlssnr/LayerLookProfile.h>
#include <dlssnr/ModelScalarBounds.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

// CPU-side mapping for the reviewed independent F5 final-edit shader. This does
// not change model parameters, history, feature lifetime, or provider selection.
namespace DlssNrLook
{
inline void Fill(DlssNrConstants& params, const DlssNr::LayerLook::Profile& profile)
{
    params.LookMode = profile.enabled ? 1u : 0u;
    params.LayerLookFlags = profile.protectUi ? static_cast<uint32_t>(DlssNrLayerLook_ProtectUi) : 0u;
    params.LookStrength = profile.values[0];
    params.LookBrighten = profile.values[1];
    params.LookDarken = profile.values[2];
    params.LookColour = profile.values[3];
    params.LookHue = profile.values[4];
    params.LookShadows = profile.values[5];
    params.LookMidtones = profile.values[6];
    params.LookHighlights = profile.values[7];
    params.LookMaxBrighten = profile.values[8];
    params.LookMaxDarken = profile.values[9];
    params.LookMaxColour = profile.values[10];
    params.LookTone = profile.values[11];
    params.LookDetail = profile.values[12];
    params.LookDetailRadius = profile.values[13];
    params.LookHalo = profile.values[14];
    params.LookHaloBrightSide = profile.values[15];
}

template <typename Configuration>
void Fill(DlssNrConstants& params, const Configuration& config)
{
    auto profile = DlssNr::LayerLook::Capture(config);
    profile.enabled = true; // Global Look remains always active.
    Fill(params, profile);
}

template <typename Configuration>
void FillRegions(DlssNrConstants& params, const Configuration& config)
{
    const auto strength = [](float value, float low, float high) {
        return std::isfinite(value) ? std::clamp(value, low, high) : 1.0f;
    };
    params.SkinProtection = !config.DlssNrSkinProtection.value_or_default() ? DlssNrSkinProtection_Off :
        (config.DlssNrSkinFaithful.value_or_default() ? DlssNrSkinProtection_Faithful : DlssNrSkinProtection_Classic);
    params.ShowSkinMask = config.DlssNrShowSkinMask.value_or_default();
    const auto validTarget = [](int rgb) { return rgb >= 0 && rgb <= 0xFFFFFF; };
    int target = config.DlssNrSkinTargetRgb.value_or_default();
    size_t next = 0;
    std::fill_n(params.SkinTargetExtra, std::size(params.SkinTargetExtra), 0u);
    if (params.SkinProtection == DlssNrSkinProtection_Faithful)
    {
        static_assert(std::tuple_size_v<std::remove_cvref_t<decltype(config.DlssNrExtraSkinTargets)>> ==
                      std::extent_v<decltype(DlssNrConstants::SkinTargetExtra)>);
        for (const auto& swatch : config.DlssNrExtraSkinTargets)
        {
            const int rgb = swatch.value_or_default();
            if (!validTarget(rgb))
                continue;
            if (!validTarget(target))
                target = rgb;
            else
                params.SkinTargetExtra[next++] = static_cast<uint32_t>(rgb) + 1u;
        }
    }
    const float range = config.DlssNrSkinTargetRange.value_or_default();
    params.SkinTargetRange = params.SkinProtection == DlssNrSkinProtection_Faithful && validTarget(target)
        ? (std::isfinite(range) ? std::clamp(range, .01f, .50f) : .12f) : 0.f;
    if (!params.SkinTargetRange)
        target = 0;
    params.SkinTargetR = ((target >> 16) & 255) / 255.f;
    params.SkinTargetG = ((target >> 8) & 255) / 255.f;
    params.SkinTargetB = (target & 255) / 255.f;
    params.SkinDetail = DlssNr::Profiles::BoundedSkinScalar(config.DlssNrSkinDetail.value_or_default());
    params.SkinColour = config.DlssNrSkinToneEnabled.value_or_default()
        ? DlssNr::Profiles::BoundedSkinScalar(config.DlssNrSkinColour.value_or_default()) : 0.0f;
    params.EnvironmentDetail = strength(config.DlssNrEnvironmentDetail.value_or_default(), 0.0f, 1.0f);
    params.EnvironmentColour = strength(config.DlssNrEnvironmentColour.value_or_default(), 0.0f, 1.0f);
}

// Mode 14 consumes the SAME proxy contract as encode/resolve. Copy from this
// frame's encode constants, never infer it from the game name or swapchain.
// InputEncoding and exposure belong to the outer game<->proxy boundary: Look
// operates in normalized light and must not apply those conversions twice.
inline void FillWorkingDomain(DlssNrConstants& params, const DlssNrConstants& encode)
{
    params.Passthrough = encode.Passthrough;
    params.ReversibleMode = encode.ReversibleMode;
}

template<class Configuration>
void FillFinal(DlssNrConstants& params, const Configuration& config, bool independentLookConsumed)
{
    params.TransferStrength = config.DlssNrTransferStrength.value_or_default();
    params.ColourStrength = config.DlssNrColourStrength.value_or_default();
    params.ReplaceDetailStrength = config.DlssNrReplaceDetailStrength.value_or_default();
    params.MaxRatio = std::clamp(config.DlssNrMaxRatio.value_or_default(), 1.0f, 8.0f);
    params.Transfer = config.DlssNrTransfer.value_or_default();
    params.ApplyModel = config.DlssNrApplyModel.value_or_default() ? 1u : 0u;
    FillRegions(params, config);
    if (independentLookConsumed)
        params.LookMode = 0u;
    else
        Fill(params, config);
}

// A content revision for the values actually copied into this dispatch's CBV.
// It is diagnostic identity, not a completion fence or proof of display. Hash
// only explicit scalar ranges: never the alignas(256) tail padding or exposure
// samples, whose per-frame drift would flood the log during ordinary gameplay.
inline uint64_t Revision(const DlssNrConstants& params)
{
    uint64_t revision = 14695981039346656037ull;
    const auto append = [&](const void* data, size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i)
        {
            revision ^= bytes[i];
            revision *= 1099511628211ull;
        }
    };
    constexpr size_t lookBytes = offsetof(DlssNrConstants, LookHaloBrightSide) + sizeof(float) -
                                 offsetof(DlssNrConstants, LookMode);
    static_assert(lookBytes == 17 * sizeof(uint32_t));
    // Inspecting an object's representation through unsigned char is permitted;
    // avoid pointer arithmetic from one scalar member into a different member.
    append(reinterpret_cast<const unsigned char*>(&params) + offsetof(DlssNrConstants, LookMode), lookBytes);
    append(&params.TransferStrength, sizeof(params.TransferStrength));
    append(&params.ColourStrength, sizeof(params.ColourStrength));
    append(&params.SkinProtection, sizeof(params.SkinProtection));
    append(&params.ShowSkinMask, sizeof(params.ShowSkinMask));
    append(reinterpret_cast<const unsigned char*>(&params) + offsetof(DlssNrConstants, SkinTargetR), 4 * sizeof(float));
    append(params.SkinTargetExtra, sizeof(params.SkinTargetExtra));
    append(&params.SkinDetail, sizeof(params.SkinDetail));
    append(&params.SkinColour, sizeof(params.SkinColour));
    append(&params.EnvironmentDetail, sizeof(params.EnvironmentDetail));
    append(&params.EnvironmentColour, sizeof(params.EnvironmentColour));
    append(&params.ReplaceDetailStrength, sizeof(params.ReplaceDetailStrength));
    append(&params.ApplyModel, sizeof(params.ApplyModel));
    append(&params.DebugView, sizeof(params.DebugView));
    append(&params.CompareMode, sizeof(params.CompareMode));
    return revision;
}
} // namespace DlssNrLook
