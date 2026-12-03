#pragma once

#include "DlssNr_Spatial.h"

namespace DlssNr::Spatial
{
inline constexpr size_t NativeScenePhaseOffset = 2;
static_assert(offsetof(Constants, padding) + NativeScenePhaseOffset * sizeof(float) == 240);

inline Constants NativeSceneGuidePack(const Layout& layout, const GuideRegions& regions,
                                      float mvX, float mvY, float phaseX, float phaseY)
{
    auto constants = MakeConstants(layout, 101, regions, mvX * (float(layout.nativeW) / regions.motion.width),
                                  mvY * (float(layout.nativeH) / regions.motion.height));
    constants.padding[NativeScenePhaseOffset] = phaseX;
    constants.padding[NativeScenePhaseOffset + 1] = phaseY;
    return constants;
}

struct MotionUnitScale
{
    float x = 1.0f;
    float y = 1.0f;
};

// Under MVLowRes, raw * mvScale is authored in uncropped render-subrect pixels, not cropped
// allocation-clamped guide subrect width (e.g. a cropped 1280->1040 region still encodes 1280 units).
inline MotionUnitScale ResolveMotionToTargetScale(
    uint32_t targetW, uint32_t targetH,
    uint32_t fullResW, uint32_t fullResH,
    uint32_t renderW, uint32_t renderH,
    uint32_t fallbackMotionW, uint32_t fallbackMotionH,
    bool lowResMotion, bool motionIsPictureFlow) noexcept
{
    const bool useLowResUnits = lowResMotion && !motionIsPictureFlow;
    const uint32_t unitW = useLowResUnits ? (renderW ? renderW : fallbackMotionW) : fullResW;
    const uint32_t unitH = useLowResUnits ? (renderH ? renderH : fallbackMotionH) : fullResH;
    return {
        unitW ? (static_cast<float>(targetW) / static_cast<float>(unitW)) : 1.0f,
        unitH ? (static_cast<float>(targetH) / static_cast<float>(unitH)) : 1.0f
    };
}

inline Constants GuidePackConstants(
    const Layout& layout, const GuideRegions& regions, float mvX, float mvY,
    uint32_t fullResW, uint32_t fullResH, uint32_t renderW, uint32_t renderH,
    bool lowResMotion, bool motionIsPictureFlow,
    bool applyNativePhase = false, float phaseX = 0.0f, float phaseY = 0.0f)
{
    const bool useLowResUnits = lowResMotion && !motionIsPictureFlow;
    const auto scale = ResolveMotionToTargetScale(
        layout.nativeW, layout.nativeH, fullResW, fullResH, renderW, renderH,
        regions.motion.width, regions.motion.height, lowResMotion, motionIsPictureFlow);
    auto constants = MakeConstants(
        layout, 101, regions,
        useLowResUnits ? (mvX * scale.x) : mvX,
        useLowResUnits ? (mvY * scale.y) : mvY);
    if (applyNativePhase)
    {
        constants.padding[NativeScenePhaseOffset] = phaseX;
        constants.padding[NativeScenePhaseOffset + 1] = phaseY;
    }
    return constants;
}
}
