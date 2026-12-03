#pragma once

#include "GimiShaderSource.h"

namespace gimi
{
enum class PipelineFailureStage : std::uint8_t { Contract, Layout, Geometry, Vertex, Pixel };
inline const char* PipelineFailureStageName(PipelineFailureStage stage) noexcept
{
    switch (stage)
    {
    case PipelineFailureStage::Layout: return "IA";
    case PipelineFailureStage::Geometry: return "GS";
    case PipelineFailureStage::Vertex: return "VS";
    case PipelineFailureStage::Pixel: return "PS";
    default: return "contract";
    }
}

enum class PipelineRefusalKind : std::uint8_t { Preparation, MissingIdentity, CaptureGenerationMismatch, ColdBirthRejected };
inline const char* PipelineRefusalKindName(PipelineRefusalKind kind) noexcept
{
    switch (kind)
    {
    case PipelineRefusalKind::MissingIdentity: return "missing-identity";
    case PipelineRefusalKind::CaptureGenerationMismatch: return "capture-generation-mismatch";
    case PipelineRefusalKind::ColdBirthRejected: return "cold-birth-rejected";
    default: return "preparation-refused";
    }
}

struct PipelineDrawFailure
{
    std::uint64_t frame = 0, draw = 0;
    ShaderIdentity vertex, pixel;
    ShaderSourceStatus vertexSource = ShaderSourceStatus::Unknown, pixelSource = ShaderSourceStatus::Unknown;
    PipelineFailureStage stage = PipelineFailureStage::Contract;
    PipelineRefusalKind kind = PipelineRefusalKind::Preparation;
};

struct PipelineDrawFailures
{
    std::uint64_t preparation = 0, identity = 0;
    PipelineDrawFailure firstPreparation, firstIdentity;
    bool pendingPreparation = false, pendingIdentity = false;

    bool Record(const PipelineDrawFailure& failure) noexcept
    {
        if (failure.kind == PipelineRefusalKind::Preparation)
        {
            if (++preparation == 1) { firstPreparation = failure; pendingPreparation = true; return true; }
        }
        else if (++identity == 1) { firstIdentity = failure; pendingIdentity = true; return true; }
        return false;
    }
};
}
