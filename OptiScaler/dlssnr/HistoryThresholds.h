#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace DlssNr::HistoryThresholds
{
inline constexpr float ReconstructionDepthMax = 1.60f;
inline constexpr float ReconstructionMotionMax = 256.f;
inline constexpr float ReconstructionColourMax = 2.0f;
inline constexpr float MotionMin = .05f;
inline constexpr float ColourMin = .005f;

inline float Effective(std::optional<float> value, float legacy, float minimum, float maximum)
{
    return std::clamp(value && std::isfinite(*value) ? *value : legacy, minimum, maximum);
}

template<class Config>
float Depth(const Config& config)
{
    const auto legacy = config.DlssNrPresentedTemporalDepthTolerance.value_or_default();
    return config.DlssNrReconstruction.value_or_default() ?
        Effective(config.DlssNrReconstructionDepthTolerance, legacy, 0.f, ReconstructionDepthMax) : legacy;
}

template<class Config>
float Motion(const Config& config)
{
    const auto legacy = config.DlssNrPresentedTemporalMotionTolerance.value_or_default();
    return config.DlssNrReconstruction.value_or_default() ?
        Effective(config.DlssNrReconstructionMotionTolerance, legacy, MotionMin, ReconstructionMotionMax) : legacy;
}

template<class Config>
float Colour(const Config& config)
{
    const auto legacy = config.DlssNrPresentedTemporalColourTolerance.value_or_default();
    return config.DlssNrReconstruction.value_or_default() ?
        Effective(config.DlssNrReconstructionColourTolerance, legacy, ColourMin, ReconstructionColourMax) : legacy;
}
}
