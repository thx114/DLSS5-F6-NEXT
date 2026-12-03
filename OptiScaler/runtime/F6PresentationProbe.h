// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Only the opt-in fixture DLL contains this ABI. It borrows the very resource
// passed to FG; it never locates private members or calls the wrapper GetBuffer.
#include <d3d12.h>
#include <dxgi1_5.h>
#include <cstdint>

namespace F6PresentationProbe
{
enum class Stage : uint32_t { RawCopy, AfterNr, FgInput, SourceOutput };
struct Sample
{
    Stage stage;
    IDXGISwapChain4* chain;
    ID3D12Resource* color;
    ID3D12CommandQueue* queue;
    ID3D12Fence* fence;
    uint64_t value;
    uint32_t dx11Index, fgIndex, nrResult;
};
using Observe = void (WINAPI*)(const Sample*);
using Install = void (WINAPI*)(Observe);
enum class StarRailFault : uint32_t { Capability, RetainedOff, ReleaseOff, TeardownOff };
using InjectStarRailFault = BOOL (WINAPI*)(StarRailFault, uint64_t);
#if defined(F6_PRESENTATION_PROBE)
inline Observe observer = nullptr;
inline InjectStarRailFault starRailFault = nullptr;
#endif
}
