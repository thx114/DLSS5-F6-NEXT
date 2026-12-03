#pragma once

#include <d3d11.h>
#include <cstdint>

namespace gimi::runtime
{
enum class CaptureSource : std::uint32_t { DeviceCreation, PresentOwner, DeviceAdoption };

struct CaptureDiagnostics
{
    std::uint32_t size = sizeof(CaptureDiagnostics), version = 1;
    std::uint32_t pid = 0, thread = 0;
    std::uint32_t enabled = 0, captured = 0, contextCoverage = 0, futureCreationCoverage = 0;
    CaptureSource firstSource = CaptureSource::DeviceAdoption;
    std::uint32_t coverageLost = 0, opaque = 0, exhausted = 0;
    std::uint64_t deviceGeneration = 0, creationRevision = 0;
    std::int32_t creationResult = 0;
    std::uint32_t shaderKnown = 0, bufferKnown = 0, bufferContentKnown = 0;
    std::uint64_t shaderHash = 0, shaderObject = 0, shaderDeviceGeneration = 0;
    std::uint64_t bufferObject = 0, bufferDeviceGeneration = 0;
    std::uint32_t bufferHash = 0, bufferDataHash = 0;
    std::uint64_t matched = 0, executed = 0, unknown = 0, busy = 0;
    std::uint32_t pending = 0, quarantined = 0;
    std::uint32_t lastExecution = 0, lastAction = 0, lastRasterCalls = 0, lastPrepare = 0;
    char message[768]{};
};

bool ReadCaptureAtQuiescentPoint(ID3D11Device*, ID3D11DeviceChild*, ID3D11Buffer*, CaptureDiagnostics&) noexcept;
using ReadCaptureAtQuiescentPointV1 = BOOL(WINAPI*)(ID3D11Device*, ID3D11DeviceChild*, ID3D11Buffer*, CaptureDiagnostics*);

// Thread-local physical-operation counters. Read on the render thread at a
// quiescent point; neither a counter nor a CPU return proves GPU completion.
struct RasterDiagnostics
{
    std::uint32_t size = sizeof(RasterDiagnostics), version = 1;
    std::uint32_t pid = 0, thread = 0;
    std::uint64_t scene = 0, miScene = 0, miOverlay = 0;
    std::uint64_t observed = 0, observationReturns = 0, miObserved = 0, miObservationReturns = 0;
    std::uint64_t depth = 0, miDepth = 0;
    std::uint32_t lastKind = 0, lastCount = 0, lastFirst = 0;
    std::int32_t lastBase = 0;
    std::uint32_t lastInstances = 0, lastFirstInstance = 0;
};
using ReadRasterAtQuiescentPointV1 = BOOL(WINAPI*)(RasterDiagnostics*);
}
