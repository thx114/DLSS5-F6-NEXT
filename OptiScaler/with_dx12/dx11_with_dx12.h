#pragma once

#include <shaders/depth_transfer/DT_Dx11.h>

#include <d3d12.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <cstdint>
#include <memory>
#include <mutex>
#include <atomic>
#include <string>
#include <array>
#include <utility>
#include <vector>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs.h>
#include "SharedInputRead.h"

namespace taa { class SharedInputsDx11; }

#define DX11_WITH_DX12_CACHED_FRAMES 2

class Dx11WithDx12
{
  private:
    inline static ID3D11Device5* Dx11Device = nullptr;
    inline static ID3D11DeviceContext4* Dx11DeviceContext = nullptr;
    inline static Microsoft::WRL::ComPtr<ID3D11DeviceContext4> ContextOwner;

    inline static ID3D12Device* Dx12Device = nullptr;
    inline static ID3D12CommandQueue* Dx12CommandQueue = nullptr;

    inline static std::unique_ptr<DepthTransfer_Dx11> DT = nullptr;

    inline static ID3D11Fence* Dx11FenceTextureCopy = nullptr;
    inline static ID3D12Fence* Dx12FenceTextureCopy = nullptr;
    inline static HANDLE Dx11SharedHandleForTextureCopy = NULL;
    inline static UINT64 TextureCopyFenceValue = 1;
    // A failed borrowed-guide submission cannot allow another shared upload.
    inline static std::atomic<bool> FgGuideWritesBlocked { false };
    // All cache mutations and reader acquisition share this lock. Nested
    // prepare/copy/reset helpers use the same operation, before SyncMutex.
    inline static std::recursive_mutex InputReadMutex;
    inline static bool UpscalerContextInUse = false;
    inline static interop::SharedInputReadRef InputRead;
    static bool CanWriteUpscalerInputs() noexcept;

    // Sync objects are tied to the current D3D11 device, D3D12 device and D3D12 queue.
    // Backend switching can reset resource caches while FG input is still using the bridge,
    // so fence lifetime must be protected and validated separately from texture-cache lifetime.
    inline static std::mutex SyncMutex = {};
    inline static ID3D11Device5* SyncDx11Device = nullptr;
    inline static ID3D12Device* SyncDx12Device = nullptr;
    inline static ID3D12CommandQueue* SyncDx12CommandQueue = nullptr;

    inline static D3D11_TEXTURE2D_DESC DepthTransferSourceDesc = {};
    inline static bool DepthTransferSourceDescValid = false;

    static void ReleaseSyncResources();
    static void ReleaseSyncResourcesLocked();
    static bool EnsureSyncResourcesLocked();
    static bool OrderContextChangeLocked(ID3D11DeviceContext4* nextContext);

    struct RetiredSharedAllocation
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> dx12Resource;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> dx11SharedTexture;
        HANDLE dx11NtHandle = NULL;
        std::unique_ptr<DepthTransfer_Dx11> depthTransfer;
        Microsoft::WRL::ComPtr<ID3D12Fence> primaryFence;
        UINT64 primaryValue = 0;
        Microsoft::WRL::ComPtr<ID3D12Fence> secondaryFence;
        UINT64 secondaryValue = 0;

        RetiredSharedAllocation() = default;
        RetiredSharedAllocation(const RetiredSharedAllocation&) = delete;
        RetiredSharedAllocation& operator=(const RetiredSharedAllocation&) = delete;
        RetiredSharedAllocation(RetiredSharedAllocation&& other) noexcept
            : dx12Resource(std::move(other.dx12Resource)),
              dx11SharedTexture(std::move(other.dx11SharedTexture)),
              dx11NtHandle(std::exchange(other.dx11NtHandle, HANDLE{nullptr})),
              depthTransfer(std::move(other.depthTransfer)),
              primaryFence(std::move(other.primaryFence)),
              primaryValue(std::exchange(other.primaryValue, 0)),
              secondaryFence(std::move(other.secondaryFence)),
              secondaryValue(std::exchange(other.secondaryValue, 0))
        {
        }
        RetiredSharedAllocation& operator=(RetiredSharedAllocation&& other) noexcept
        {
            if (this != &other)
            {
                if (dx11NtHandle != NULL)
                    CloseHandle(dx11NtHandle);
                dx12Resource = std::move(other.dx12Resource);
                dx11SharedTexture = std::move(other.dx11SharedTexture);
                dx11NtHandle = std::exchange(other.dx11NtHandle, HANDLE{nullptr});
                depthTransfer = std::move(other.depthTransfer);
                primaryFence = std::move(other.primaryFence);
                primaryValue = std::exchange(other.primaryValue, 0);
                secondaryFence = std::move(other.secondaryFence);
                secondaryValue = std::exchange(other.secondaryValue, 0);
            }
            return *this;
        }
        ~RetiredSharedAllocation()
        {
            if (dx11NtHandle != NULL)
                CloseHandle(dx11NtHandle);
        }
    };

    inline static Microsoft::WRL::ComPtr<ID3D12Fence> RetirementFence;
    inline static ID3D12Device* RetirementFenceDevice = nullptr;
    inline static ID3D12CommandQueue* RetirementFenceQueue = nullptr;
    inline static UINT64 RetirementFenceValue = 0;
    inline static Microsoft::WRL::ComPtr<ID3D12Fence> SecondaryRetirementFence;
    inline static ID3D12Device* SecondaryRetirementDevice = nullptr;
    inline static ID3D12CommandQueue* SecondaryRetirementQueue = nullptr;
    inline static UINT64 SecondaryRetirementValue = 0;
    inline static std::vector<RetiredSharedAllocation> RetiredAllocations;

    static void CollectRetiredAllocationsLocked() noexcept;
    static void RetireAllocationLocked(ID3D12Resource* dx12Resource, ID3D11Texture2D* dx11SharedTexture,
                                       HANDLE ntHandle, std::unique_ptr<DepthTransfer_Dx11> dt) noexcept;

  public:
    class UpscalerContextUse
    {
        friend class Dx11WithDx12;
        bool active = false;

      public:
        UpscalerContextUse() = default;
        UpscalerContextUse(const UpscalerContextUse&) = delete;
        UpscalerContextUse& operator=(const UpscalerContextUse&) = delete;
        ~UpscalerContextUse();
    };

    static bool IsImmediateContextForDevice(ID3D11DeviceContext* context, ID3D11Device* device);
    static bool BindUpscalerContext(ID3D11Device5* device, ID3D11DeviceContext4* context,
                                    ID3D12Device* workDevice, ID3D12CommandQueue* queue, UpscalerContextUse& use,
                                    ID3D12Fence* featureFence = nullptr, UINT64 featureTarget = 0);

    enum class ResourceMask : uint32_t
    {
        None = 0,
        Color = 1 << 0,
        Mv = 1 << 1,
        Depth = 1 << 2,
        Output = 1 << 3,
        Exposure = 1 << 4,
        Reactive = 1 << 5,
    };

    using PrepareResourcesResult = struct PrepareResourcesResult
    {
        bool Success = false;
        bool MissingColor = false;
        bool MissingMv = false;
        bool MissingDepth = false;
        bool MissingOutput = false;
        bool MissingExposure = false;
        bool MissingReactive = false;
    };

    // Dx11w12 part
    using D3D11_TEXTURE2D_DESC_C = struct D3D11_TEXTURE2D_DESC_C
    {
        UINT Width = 0;
        UINT Height = 0;
        UINT MipLevels = 0;
        UINT ArraySize = 0;
        DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
        DXGI_SAMPLE_DESC SampleDesc = {};
        D3D11_USAGE Usage = D3D11_USAGE_DEFAULT;
        UINT BindFlags = 0;
        UINT CPUAccessFlags = 0;
        UINT MiscFlags = 0;
    };

    using D3D11_TEXTURE2D_RESOURCE_C = struct D3D11_TEXTURE2D_RESOURCE_C
    {
        D3D11_TEXTURE2D_DESC_C Desc = {};
        D3D11_TEXTURE2D_DESC_C SourceDesc = {};

        ID3D11Texture2D* SourceTexture = nullptr;

        ID3D11Texture2D* SharedTexture = nullptr;
        ID3D12Resource* Dx12Resource = nullptr;

        HANDLE Dx11Handle = NULL;
        HANDLE Dx12Handle = NULL;
        ID3D12Device* OpenedDx12Device = nullptr;

        bool OwnsSharedTexture = false;
        bool UsesNTHandle = false;

        UINT64 LastPreparedFrame = 0;
        bool LastPreparedCopy = false;
        bool LastPreparedDepth = false;
    };

    using D3D11_UPSCALER_RESOURCE_CACHE_C = struct D3D11_UPSCALER_RESOURCE_CACHE_C
    {
        D3D11_TEXTURE2D_RESOURCE_C Color = {};
        D3D11_TEXTURE2D_RESOURCE_C Mv = {};
        D3D11_TEXTURE2D_RESOURCE_C Depth = {};
        D3D11_TEXTURE2D_RESOURCE_C Reactive = {};
        D3D11_TEXTURE2D_RESOURCE_C Exposure = {};
        D3D11_TEXTURE2D_RESOURCE_C Output[DX11_WITH_DX12_CACHED_FRAMES] = {};
        ID3D11Resource* ParamOutput[DX11_WITH_DX12_CACHED_FRAMES] = {};
        UINT64 frameId = 0;
        bool DirectTaaInputs = false;
    };

    inline static D3D11_UPSCALER_RESOURCE_CACHE_C UpscalerResourceCache = {};
    // Retain the upload cache when a TAA slot temporarily supplies its inputs.
    inline static std::array<D3D11_TEXTURE2D_RESOURCE_C, 3> StagedInputs;
    inline static UINT UpscalerFrameIndex = 0;
    inline static UINT64 UpscalerLocalFrameId = 0;
    inline static UINT64 LastPreparedUpscalerFrameId = 0;
    inline static ResourceMask LastPreparedUpscalerMask = ResourceMask::None;

    static bool CopyTextureFrom11To12(ID3D11Resource* InResource, D3D11_TEXTURE2D_RESOURCE_C* OutResource, bool InCopy,
                                      bool InDepth, bool InDontUseNTShared, bool forcePrivateCopy = false);

    static bool OpenHandle(std::string name, ID3D12Device* dx12Device, ID3D11Resource* resource,
                           D3D11_TEXTURE2D_RESOURCE_C* shared);

    static bool PrepareTextureFrom11To12(const std::string& name, ID3D12Device* dx12Device, ID3D11Resource* resource,
                                         D3D11_TEXTURE2D_RESOURCE_C* shared, bool copy, bool depth,
                                         bool dontUseNTShared, UINT64 frameId, bool forcePrivateCopy = false);

    static D3D11_UPSCALER_RESOURCE_CACHE_C& GetUpscalerResourceCache();

    static void SetUpscalerFrameIndex(UINT frameIndex);
    static UINT GetUpscalerFrameIndex();

    static UINT64 NextUpscalerFrameId();
    static void ResetUpscalerFrameId();

    static void ReleaseSharedResource(D3D11_TEXTURE2D_RESOURCE_C* resource);
    static size_t PendingRetiredAllocationCount() noexcept;
    static bool ResetUpscalerResourceCache(bool releaseSyncResources = false);
    static interop::SharedInputReadRef AcquireUpscalerInputRead(ID3D12CommandQueue*, ID3D12Fence*, uint64_t ready,
        uint64_t stream, uint64_t generation, uint64_t frame) noexcept;
    static bool ReturnUpscalerInputReadToDx11(const interop::SharedInputReadRef&);

    static bool SyncDx11ToDx12();
    static bool SyncDx12ToDx11(ID3D12CommandQueue* completedReaderQueue = nullptr);
    static void BlockFgGuideWrites() noexcept { FgGuideWritesBlocked.store(true, std::memory_order_release); }
    static bool SharedWritesBlocked() noexcept { return FgGuideWritesBlocked.load(std::memory_order_acquire); }
    // Frozen after this call's successful preparation. Borrowed only until its
    // synchronous copy returns; this is neither a resource owner nor a fence.
    struct OutputCopy
    {
        UINT slot = 0;
        UINT64 cacheFrame = 0;
        ID3D11DeviceContext4* context = nullptr;
        ID3D12CommandQueue* queue = nullptr;
        ID3D11Resource* target = nullptr;
        ID3D11Texture2D* shared = nullptr;
        ID3D12Resource* source = nullptr;
    };
    static bool CopyUpscalerOutputToDx11(const OutputCopy& expected, bool writeTarget);

    static bool CheckMask(ResourceMask mask, ResourceMask resource);

    static UINT64 GetLastPreparedUpscalerFrameId();

    static void ClearLastPreparedUpscalerFrameState();
    static bool HasPreparedUpscalerResources(ResourceMask mask, UINT64 frameId = 0);

    static PrepareResourcesResult PrepareUpscalerResources(const NVSDK_NGX_Parameter* parameters, ResourceMask mask,
                                                           UINT frameIndex, UINT64 frameId, bool dontUseNTShared,
                                                           bool reactiveRequired, bool syncAfterPrepare,
                                                           bool taaInput = false, const taa::SharedInputsDx11* taaSlot = nullptr,
                                                           const UpscalerContextUse* use = nullptr);

    static ID3D12Device* GetD3D12Device();
    static ID3D12CommandQueue* GetD3D12CommandQueue();

    static bool Init(ID3D11Device* dx11Device, ID3D11DeviceContext* dx11Context);
    static bool Init(ID3D11Device* dx11Device, ID3D11DeviceContext* dx11Context, ID3D12Device* dx12Device,
                     ID3D12CommandQueue* dx12CommandQueue);
};

inline Dx11WithDx12::ResourceMask operator|(Dx11WithDx12::ResourceMask a, Dx11WithDx12::ResourceMask b)
{
    return static_cast<Dx11WithDx12::ResourceMask>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline Dx11WithDx12::ResourceMask operator&(Dx11WithDx12::ResourceMask a, Dx11WithDx12::ResourceMask b)
{
    return static_cast<Dx11WithDx12::ResourceMask>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

inline Dx11WithDx12::ResourceMask& operator|=(Dx11WithDx12::ResourceMask& a, Dx11WithDx12::ResourceMask b)
{
    a = a | b;
    return a;
}
