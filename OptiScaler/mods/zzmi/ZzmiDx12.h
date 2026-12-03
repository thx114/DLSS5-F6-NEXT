#pragma once

#include <mods/gimi/GimiSelection.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <atomic>
#include <mutex>
#include <string>

namespace OptiInput { struct KeyboardFrame; }
namespace zzmi
{
struct CaptureReport;
struct CpuTimingReport;
struct DrawIdentity;
bool RequestCapture(UINT indexCount) noexcept;
CaptureReport ObserveCapture() noexcept;
bool SetDrawHidden(UINT64 sequence, unsigned row, bool hide) noexcept;
bool HasOriginalRanges(const DrawIdentity&) noexcept;
bool SetOriginalRanges(UINT64 sequence, unsigned row, bool enable) noexcept;
inline std::atomic<bool> requested{false};
bool NeedsPresent() noexcept;
void Configure(const gimi::runtime::Selection&);
using CaptureSink = void (*)(const CaptureReport&) noexcept;
void DeviceCreated(ID3D12Device*, CaptureSink = nullptr) noexcept;
void Present(ID3D12Device*, ID3D12CommandQueue*, HWND sourceWindow = nullptr) noexcept;
CpuTimingReport ObserveCpuTiming() noexcept;
bool DrawOverlay(IDXGISwapChain*, ID3D12CommandQueue*, HWND) noexcept;
class OverlayResize
{
    std::unique_lock<std::recursive_mutex> lock_;
    HRESULT result_ = S_OK;
public:
    explicit OverlayResize(IDXGISwapChain*) noexcept;
    HRESULT Result() const noexcept { return result_; }
};
void InputFrame(const OptiInput::KeyboardFrame&, bool accepting) noexcept;
void NoteBuffer(ID3D12Resource*, D3D12_HEAP_TYPE, bool placed) noexcept;
void NoteRootSignature(ID3D12RootSignature*, const D3D12_VERSIONED_ROOT_SIGNATURE_DESC*) noexcept;
struct Status
{
    bool nativeSource = false, ready = false;
    std::string message;
    std::uint64_t recorded = 0, submitted = 0, completed = 0, materialMisses = 0, posedDraws = 0;
    std::uint64_t retirementSignals = 0;
    unsigned retainedEpochs = 0;
};
Status Observe();
}
