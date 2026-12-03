#pragma once
#include <wrapped/SwapchainHookBoundary.h>

#include "SysUtils.h"
#include <Config.h>

#include "dxgi1_6.h"
#include "d3d11_4.h"
#include "d3d12.h"

#include <native/MsaaPictureDx11.h>
#include "Dx11InteropSwapchainPolicy.h"
#include <framegen/FrameLatencyOwnership.h>
#include <optional>

#include <atomic>
#include <vector>
#include <memory>
#include <mutex>

using Microsoft::WRL::ComPtr;
namespace gimi::runtime { class NativePresentScope; }

class DECLSPEC_UUID("23b064bb-482d-416c-93b1-829acedfb3d0") Dx11wDx12SC final : public SwapchainHookBoundary
{
  public:
    Dx11wDx12SC(IDXGISwapChain* real, IDXGISwapChain4* fgSC, ID3D11Device* pDevice, HWND hWnd, UINT flags,
                  bool sourceFrameLatencyOwner = false, std::optional<UINT> applicationFlags = std::nullopt);
    virtual ~Dx11wDx12SC();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID Name, UINT DataSize, const void* pData) override;
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID Name, const IUnknown* pUnknown) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID Name, UINT* pDataSize, void* pData) override;
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) override;

    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppDevice) override;

    HRESULT STDMETHODCALLTYPE Present(UINT SyncInterval, UINT Flags) override;
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT Buffer, REFIID riid, void** ppSurface) override;
    HRESULT STDMETHODCALLTYPE HookSetFullscreenState(BOOL Fullscreen, IDXGIOutput* pTarget);
    HRESULT STDMETHODCALLTYPE HookGetFullscreenState(BOOL* pFullscreen, IDXGIOutput** ppTarget);
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE HookResizeBuffers(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat,
                                            UINT SwapChainFlags);
    HRESULT STDMETHODCALLTYPE HookResizeTarget(const DXGI_MODE_DESC* pNewTargetParameters);
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** ppOutput) override;
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* pStats) override;
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* pLastPresentCount) override;

    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* pDesc) override;
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc) override;
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND* pHwnd) override;
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID refiid, void** ppUnk) override;
    HRESULT STDMETHODCALLTYPE Present1(UINT SyncInterval, UINT PresentFlags,
                                       const DXGI_PRESENT_PARAMETERS* pPresentParameters) override;
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported(void) override;
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** ppRestrictToOutput) override;
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* pColor) override;
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* pColor) override;
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION Rotation) override;
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* pRotation) override;

    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT Width, UINT Height) override;
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* pWidth, UINT* pHeight) override;
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT MaxLatency) override;
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* pMaxLatency) override;
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject(void) override;
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* pMatrix) override;
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* pMatrix) override;

    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex(void) override;
    HRESULT STDMETHODCALLTYPE HookCheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE ColorSpace,
                                                     UINT* pColorSpaceSupport);
    HRESULT STDMETHODCALLTYPE HookSetColorSpace1(DXGI_COLOR_SPACE_TYPE ColorSpace);
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT Format,
                                             UINT SwapChainFlags, const UINT* pCreationNodeMask,
                                             IUnknown* const* ppPresentQueue) override;

    HRESULT STDMETHODCALLTYPE HookSetHDRMetaData(DXGI_HDR_METADATA_TYPE Type, UINT Size, void* pMetaData);

  private:
    struct GameHudlessCopies;
    std::unique_ptr<GameHudlessCopies> _gameHudlessCopies;
    void _CopyGameHudlessDx11(UINT slot);
    void _CopyGameHudlessDx12(UINT slot,ID3D12GraphicsCommandList* list);
    framegen::latency::Flags _frameLatencyFlags;
    std::mutex _frameLatencyMutex;
    void _RefreshFrameLatencyFlags();
    framegen::latency::Target _SelectFrameLatencyTarget(void* returnAddress);
    struct NativeCall final {
        Dx11wDx12SC& owner;
        explicit NativeCall(Dx11wDx12SC& value):owner(value){owner.AddRef();}
        ~NativeCall(){owner.Release();}
    };
    // R807: the admitted StarRail source wrapper keeps its native11 latency owner
    // for its lifetime, including FG Off/resize. Qualification arrives from the
    // successful FG factory while its provider lifetime lock is held.
    const bool _sourceFrameLatencyOwner;
    std::atomic_flag _sourceOperation = ATOMIC_FLAG_INIT;
    std::atomic<int> _reportedSourceTransport{-1};
    // Resolve the committed provider for this source device at each CPU entry.
    // Swapchains can be created before any upscaler; a construction-time false
    // must not freeze the later DLSS route. No raw feature pointer is followed.
    bool StarRailF5DsTransport() const;
    // A removed source device cannot be healed by successful child/FG Presents.
    // Keep pending GPU owners; a new source wrapper starts with a fresh result.
    std::atomic<HRESULT> _sourceDeviceFailure{S_OK};
    bool _InitInteropObjects();
    bool _RequestSharedBackBuffer(UINT index);
    // Interop slot admission begin
    // Call-local proof of an allocator retired on CPU and a texture reader
    // ordered before the DX11 write. Neither grants source/provider authority.
    class CopySlotAdmission final
    {
        const void* owner_ = nullptr;
        const void* ring_ = nullptr;
        ID3D12Fence* fence_ = nullptr;
        ID3D12CommandAllocator* allocator_ = nullptr;
        UINT slot_ = 0;
        UINT64 pending_ = 0;
        UINT textureSlot_ = 0;
        UINT64 reader_ = 0;

      public:
        CopySlotAdmission() = default;
        CopySlotAdmission(const CopySlotAdmission&) = delete;
        CopySlotAdmission& operator=(const CopySlotAdmission&) = delete;
        void Clear() noexcept { owner_ = ring_ = nullptr; fence_ = nullptr; allocator_ = nullptr; }
        UINT RecordingSlot() const noexcept { return slot_; }
        void Record(const void* owner, const void* ring, ID3D12Fence* fence,
                    ID3D12CommandAllocator* allocator, UINT slot, UINT64 pending,
                    UINT textureSlot, UINT64 reader) noexcept
        {
            owner_ = owner; ring_ = ring; fence_ = fence; allocator_ = allocator;
            slot_ = slot; pending_ = pending; textureSlot_ = textureSlot; reader_ = reader;
        }
        bool Consume(const void* owner, const void* ring, ID3D12Fence* fence,
                     ID3D12CommandAllocator* allocator, UINT slot, UINT64 pending,
                    UINT textureSlot, UINT64 reader) noexcept
        {
            const bool matches = owner && ring && fence && allocator && pending != UINT64_MAX &&
                owner_ == owner && ring_ == ring && fence_ == fence && allocator_ == allocator &&
                slot_ == slot && pending_ == pending && textureSlot_ == textureSlot &&
                reader_ == reader && reader != UINT64_MAX;
            Clear(); // A mismatch also revokes the proof; never fall back to a late wait.
            return matches;
        }
    };
    // Interop slot admission end
    bool _PrepareSharedWriter(UINT textureSlot, CopySlotAdmission& admission);
    bool _CopyDx11BackBufferToShared(UINT index, CopySlotAdmission& admission);
    bool _WaitDx11ThenDx12();
    bool _CopyDx11SharedToDx12FGBackBuffer(UINT dx11Index, CopySlotAdmission& admission,
                                        ID3D12Resource** copiedColour=nullptr);
    // Copies native input's processed picture (NativeMotionDx11::OnFGPresent) over the FG back buffer this same
    // Present already put the raw one into, when that option is on. A no-op, not a failure, when it is off or there
    // is nothing to apply this frame; never fails the surrounding Present.
    void _ApplyNativeInputToFGBackBuffer();
    // Lazily creates _nrCopyAllocators/_nrCopyCommandLists the first time native input actually has a frame to
    // composite, so D3D11+FG-interop users who never enable native input never pay for this ring or its failure
    // path.
    bool _EnsureNativeInputCopyRing();
    bool _WaitForCopyQueueIdle();
    bool _WaitForCopyAllocator(UINT slot, std::vector<UINT64>& fenceValues);
    void _ReportCopyFenceFault(const char* phase,UINT slot,UINT64 target,UINT64 completed,DWORD waitResult) noexcept;
    std::atomic<bool> _copyFenceFaultReported{false},_copyDeviceFaultReported{false};
    std::atomic<HRESULT> _copyDeviceFailure{S_OK};
    bool _WaitForCopyAllocator(UINT slot, std::vector<UINT64>& fenceValues, CopySlotAdmission& admission);
    void _ReleaseInteropBackBuffers();
    bool _ReleaseInteropObjects();
    void _RefreshCachedSwapchainDesc();
    UINT _GetDx11BackBufferIndexForPresent() const;
    void _AdvanceFakeBackBufferIndex();
    bool _WaitForInteropCopyOnPresentQueue();

    IDXGISwapChain* _real = nullptr;
    IDXGISwapChain1* _real1 = nullptr;
    IDXGISwapChain2* _real2 = nullptr;
    IDXGISwapChain3* _real3 = nullptr;
    IDXGISwapChain4* _real4 = nullptr;

    IDXGISwapChain4* _fgSwapChain = nullptr;
    Dx11InteropSwapchain::ResizeStatus _fgResizeStatus;

    int _id = 0;
    LONG _refcount = 1;
    bool _modSourceRegistered = false;
    HRESULT PresentImpl(UINT sync, UINT flags, bool present1);
    HRESULT PresentFrame(UINT sync, UINT flags, bool present1, gimi::runtime::NativePresentScope&);
    UINT _lastFlags = 0;

    IFGFeature_Dx12* _fg = nullptr;

    ID3D11Device* _dx11Device = nullptr;
    ID3D11Device5* _dx11Device5 = nullptr;
    ID3D11DeviceContext* _dx11Context = nullptr;
    native::MsaaPictureDx11 _msaaResolve; // resolves a multisampled game back buffer into the single-sample shared copy
    ID3D11DeviceContext4* _dx11Context4 = nullptr;

    ID3D12Device* _dx12Device = nullptr;
    ID3D12CommandQueue* _dx12CommandQueue = nullptr;
    std::vector<ID3D12CommandAllocator*> _copyAllocators;
    std::vector<ID3D12GraphicsCommandList*> _copyCommandLists;

    // A second ring, same sizing/lifetime as the one above, for _ApplyNativeInputToFGBackBuffer's copy: it runs after
    // _CopyDx11SharedToDx12FGBackBuffer's own command list has already closed and been submitted for this frame, so it
    // cannot reuse that one's allocator (not safe to Reset while still in flight) -- shares _copyFence/_copyFenceEvent,
    // a plain monotonic counter either ring can bump.
    std::vector<ID3D12CommandAllocator*> _nrCopyAllocators;
    std::vector<ID3D12GraphicsCommandList*> _nrCopyCommandLists;
    std::vector<UINT64> _nrCopyAllocatorFenceValues;

    UINT64 _lastInteropCopyFenceValue = 0;

    std::vector<UINT64> _copyAllocatorFenceValues;
    UINT _nextCopyAllocator = 0;
    // Shared texture readers are separate from the reusable recording ring and
    // from the final (possibly native NR overwrite) Present output receipt.
    std::vector<UINT64> _sharedTextureReaderValues;
    ID3D11Fence* _dx11CopyReaderFence = nullptr;
    HANDLE _copyReaderFenceHandle = nullptr;
    // Submitted interop color work without a valid completion receipt
    // retains the real wrapper/rings; no later idle/resize/Release may clear it.
    std::atomic<bool> _sourceCopyUncertain { false };
    HANDLE _copyFenceEvent = nullptr;

    ID3D12Fence* _copyFence = nullptr;
    UINT64 _copyFenceValue = 1;
    // Retain the actual queue that may have accepted an interop wait even when
    // a later call failed. It is drained on a separate fence before release.
    ComPtr<ID3D12CommandQueue> _interopPresentQueue;
    ID3D12Fence* _presentRetirementFence = nullptr;
    HANDLE _presentRetirementEvent = nullptr;
    UINT64 _presentRetirementValue = 0;

    ID3D11Fence* _dx11Fence = nullptr;
    ID3D12Fence* _dx12SharedFence = nullptr;
    HANDLE _sharedFenceHandle = nullptr;
    UINT64 _sharedFenceValue = 1;

    std::vector<ID3D11Texture2D*> _sharedDx11BackBufferCopies;
    std::vector<ID3D12Resource*> _openedDx11BackBuffers;
    std::vector<HANDLE> _sharedBackBufferHandles;
    std::vector<D3D12_RESOURCE_STATES> _openedDx11BackBufferStates;

    UINT _bufferCount = 0;
    UINT _currentFakeIndex = 0;
    bool _interopInitialized = false;

    // Set once OpenSharedHandle first reports the D3D12 device gone; logs the real removed-reason a single time
    // instead of once per frame forever, since a removed device never recovers on its own.
    bool _deviceRemovedLogged = false;

    HWND _handle = nullptr;
};
