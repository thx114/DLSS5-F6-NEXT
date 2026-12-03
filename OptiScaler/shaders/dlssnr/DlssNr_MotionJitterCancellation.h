// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cmath>
#include <cstdint>

namespace DlssNr::MotionJitterCancellation
{
struct Identity
{
    uint64_t serial = 0;
    std::array<uint64_t, 3> owner {};
    uint32_t renderW = 0, renderH = 0;
    uint32_t outputW = 0, outputH = 0;
    uint32_t motionW = 0, motionH = 0;
    bool motionLowRes = false;

    bool HasOwner() const noexcept { return owner[0] != 0 || owner[1] != 0 || owner[2] != 0; }
    bool HasSerial() const noexcept { return serial != 0 && serial != UINT64_MAX; }
    bool HasDimensions() const noexcept
    {
        return renderW > 0 && renderH > 0 && motionW > 0 && motionH > 0 &&
               (motionLowRes || (outputW > 0 && outputH > 0));
    }
    bool SameContract(const Identity& o) const noexcept
    {
        return owner == o.owner && renderW == o.renderW && renderH == o.renderH &&
               outputW == o.outputW && outputH == o.outputH &&
               motionW == o.motionW && motionH == o.motionH &&
               motionLowRes == o.motionLowRes;
    }
};

struct State
{
    bool prevValid = false;
    float prevX = 0.0f, prevY = 0.0f;
    Identity prevIdentity {};

    void Reset() noexcept { *this = {}; }
};

struct Result
{
    bool active = false;
    float rawOffsetX = 0.0f, rawOffsetY = 0.0f;
};

// Removes NGX MVJittered frame-to-frame jitter delta (J_prev - J_curr) in raw MV units
// before row/sign normalization or nvngx_dlssnr.dll evaluates:
//   (rawMV + rawOffset) * rawScale = rawMV * rawScale + (J_curr - J_prev) * unitRatio
// Because NormalizeGuides adds rawOffset to the raw MV texture BEFORE guideMvScaleY reflection,
// callers must pass NGX's unnegated raw scale (frame.MvScaleX/Y), not the reflected guideMvScaleY.
// When MotionVectorsLowResolution=false (output-pixel MV), jitter delta scales by output/render.
// Only active for strictly consecutive, non-reset frames sharing complete source identity.
inline Result Compute(State& state, bool mvJitterKnown, bool mvJittered, bool pictureMotion,
                      bool currJitterKnown, float currJitterX, float currJitterY,
                      bool reset, float rawScaleX, float rawScaleY,
                      const Identity& identity) noexcept
{
    const bool currValid = currJitterKnown && std::isfinite(currJitterX) && std::isfinite(currJitterY) &&
                           std::abs(currJitterX) <= 0.5f && std::abs(currJitterY) <= 0.5f &&
                           identity.HasSerial() && identity.HasOwner() && identity.HasDimensions();
    const bool consecutive = state.prevValid && state.prevIdentity.HasSerial() &&
                             identity.HasSerial() && identity.serial == state.prevIdentity.serial + 1;
    const bool continuous = !reset && consecutive && identity.SameContract(state.prevIdentity);

    Result out {};
    if (mvJitterKnown && mvJittered && !pictureMotion && currValid && continuous &&
        std::isfinite(rawScaleX) && std::isfinite(rawScaleY) &&
        rawScaleX != 0.0f && rawScaleY != 0.0f)
    {
        const float unitRatioX = identity.motionLowRes
            ? 1.0f : static_cast<float>(identity.outputW) / static_cast<float>(identity.renderW);
        const float unitRatioY = identity.motionLowRes
            ? 1.0f : static_cast<float>(identity.outputH) / static_cast<float>(identity.renderH);
        const float dx = ((currJitterX - state.prevX) * unitRatioX) / rawScaleX;
        const float dy = ((currJitterY - state.prevY) * unitRatioY) / rawScaleY;
        if (std::isfinite(dx) && std::isfinite(dy))
        {
            out.active = true;
            out.rawOffsetX = dx;
            out.rawOffsetY = dy;
        }
    }

    if (currValid && !pictureMotion)
    {
        state.prevValid = true;
        state.prevX = currJitterX;
        state.prevY = currJitterY;
        state.prevIdentity = identity;
    }
    else
    {
        state.Reset();
    }
    return out;
}
} // namespace DlssNr::MotionJitterCancellation
