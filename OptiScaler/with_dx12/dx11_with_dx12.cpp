#include <pch.h>

#include "dx11_with_dx12.h"
#include "with_dx12.h"
#include <upscalers/CallerCpuTrace.h>
#include <framegen/dlssg/DLSSG_Dx12.h>
#include <inputs/taa/TaaSharedInputsDx11.h>
#include <runtime/GuideCapture.h>
#include <runtime/FenceCompletion.h>
#include <runtime/HookCpuTiming.h>

#define ASSIGN_DESC(dest, src)                                                                                         \
    dest.Width = src.Width;                                                                                            \
    dest.Height = src.Height;                                                                                          \
    dest.MipLevels = src.MipLevels;                                                                                    \
    dest.ArraySize = src.ArraySize;                                                                                    \
    dest.Format = src.Format;                                                                                          \
    dest.SampleDesc = src.SampleDesc;                                                                                  \
    dest.Usage = src.Usage;                                                                                            \
    dest.BindFlags = src.BindFlags;                                                                                    \
    dest.CPUAccessFlags = src.CPUAccessFlags;                                                                          \
    dest.MiscFlags = src.MiscFlags;

bool TextureDescEquals(const Dx11WithDx12::D3D11_TEXTURE2D_DESC_C& a, const Dx11WithDx12::D3D11_TEXTURE2D_DESC_C& b)
{
    return a.Width == b.Width && a.Height == b.Height && a.MipLevels == b.MipLevels && a.ArraySize == b.ArraySize &&
           a.Format == b.Format && a.SampleDesc.Count == b.SampleDesc.Count &&
           a.SampleDesc.Quality == b.SampleDesc.Quality && a.Usage == b.Usage && a.BindFlags == b.BindFlags &&
           a.CPUAccessFlags == b.CPUAccessFlags && a.MiscFlags == b.MiscFlags;
}

bool D3D11DescEquals(const D3D11_TEXTURE2D_DESC& a, const D3D11_TEXTURE2D_DESC& b)
{
    return a.Width == b.Width && a.Height == b.Height && a.MipLevels == b.MipLevels && a.ArraySize == b.ArraySize &&
           a.Format == b.Format && a.SampleDesc.Count == b.SampleDesc.Count &&
           a.SampleDesc.Quality == b.SampleDesc.Quality && a.Usage == b.Usage && a.BindFlags == b.BindFlags &&
           a.CPUAccessFlags == b.CPUAccessFlags && a.MiscFlags == b.MiscFlags;
}

Dx11WithDx12::D3D11_TEXTURE2D_DESC_C CaptureDesc(const D3D11_TEXTURE2D_DESC& desc)
{
    Dx11WithDx12::D3D11_TEXTURE2D_DESC_C result = {};
    ASSIGN_DESC(result, desc);
    return result;
}

Dx11WithDx12::D3D11_UPSCALER_RESOURCE_CACHE_C& Dx11WithDx12::GetUpscalerResourceCache()
{
    return UpscalerResourceCache;
}

void Dx11WithDx12::SetUpscalerFrameIndex(UINT frameIndex)
{
    UpscalerFrameIndex = frameIndex % DX11_WITH_DX12_CACHED_FRAMES;
}

UINT Dx11WithDx12::GetUpscalerFrameIndex() { return UpscalerFrameIndex; }

UINT64 Dx11WithDx12::NextUpscalerFrameId() { return ++UpscalerLocalFrameId; }

void Dx11WithDx12::ResetUpscalerFrameId() { UpscalerLocalFrameId = 0; }

UINT64 Dx11WithDx12::GetLastPreparedUpscalerFrameId() { return LastPreparedUpscalerFrameId; }

void Dx11WithDx12::ClearLastPreparedUpscalerFrameState()
{
    LastPreparedUpscalerFrameId = 0;
    LastPreparedUpscalerMask = ResourceMask::None;
}

ID3D12Device* Dx11WithDx12::GetD3D12Device() { return Dx12Device; }

ID3D12CommandQueue* Dx11WithDx12::GetD3D12CommandQueue() { return Dx12CommandQueue; }

bool Dx11WithDx12::CanWriteUpscalerInputs() noexcept
{
    std::lock_guard lock(InputReadMutex);
    return !InputRead || InputRead->CanOverwrite();
}
interop::SharedInputReadRef Dx11WithDx12::AcquireUpscalerInputRead(ID3D12CommandQueue* queue, ID3D12Fence* fence,
    uint64_t ready, uint64_t stream, uint64_t generation, uint64_t frame) noexcept
{
    try {
        std::lock_guard lock(InputReadMutex);
        if (FgGuideWritesBlocked.load(std::memory_order_acquire) || (InputRead && !InputRead->CanOverwrite()) ||
            !queue || queue != Dx12CommandQueue || !fence || !ready || ready == UINT64_MAX ||
            !stream || !generation || !frame || !LastPreparedUpscalerFrameId ||
            LastPreparedUpscalerFrameId != UpscalerResourceCache.frameId ||
            !UpscalerResourceCache.Color.Dx12Resource || !UpscalerResourceCache.Depth.Dx12Resource) return {};
        auto input = std::make_shared<interop::SharedInputRead>(&BlockFgGuideWrites);
        input->color = UpscalerResourceCache.Color.Dx12Resource; input->depth = UpscalerResourceCache.Depth.Dx12Resource;
        input->color11 = UpscalerResourceCache.Color.SharedTexture; input->depth11 = UpscalerResourceCache.Depth.SharedTexture;
        input->sourceColor11 = UpscalerResourceCache.Color.SourceTexture; input->sourceDepth11 = UpscalerResourceCache.Depth.SourceTexture;
        input->context = Dx11DeviceContext;
        input->queue = queue; input->ready = fence; input->readyValue = ready;
        input->cacheFrame = LastPreparedUpscalerFrameId; input->stream = stream; input->generation = generation; input->frame = frame;
        InputRead = input; return input;
    } catch (...) { return {}; }
}

size_t Dx11WithDx12::PendingRetiredAllocationCount() noexcept
{
    std::lock_guard cacheLock(InputReadMutex);
    return RetiredAllocations.size();
}

void Dx11WithDx12::CollectRetiredAllocationsLocked() noexcept
{
    for (auto it = RetiredAllocations.begin(); it != RetiredAllocations.end();)
    {
        if (!it->primaryFence || !it->primaryValue || it->primaryValue == UINT64_MAX ||
            it->secondaryValue == UINT64_MAX)
        {
            ++it;
            continue;
        }
        const auto primaryDone = it->primaryFence->GetCompletedValue();
        if (primaryDone == UINT64_MAX || primaryDone < it->primaryValue)
        {
            ++it;
            continue;
        }
        if (it->secondaryFence)
        {
            if (!it->secondaryValue)
            {
                ++it;
                continue;
            }
            const auto secondaryDone = it->secondaryFence->GetCompletedValue();
            if (secondaryDone == UINT64_MAX || secondaryDone < it->secondaryValue)
            {
                ++it;
                continue;
            }
        }
        it = RetiredAllocations.erase(it);
    }
}

void Dx11WithDx12::RetireAllocationLocked(ID3D12Resource* dx12Resource, ID3D11Texture2D* dx11SharedTexture,
                                          HANDLE ntHandle, std::unique_ptr<DepthTransfer_Dx11> dt) noexcept
{
    if (!dx12Resource && !dx11SharedTexture && ntHandle == NULL && !dt)
        return;

    try
    {
        // Reserve the vector slot before taking ownership so OOM retains raw resources untouched.
        RetiredAllocations.reserve(RetiredAllocations.size() + 1);
    }
    catch (...)
    {
        (void)dt.release();
        return;
    }

    auto& entry = RetiredAllocations.emplace_back();
    entry.dx12Resource.Attach(dx12Resource);
    entry.dx11SharedTexture.Attach(dx11SharedTexture);
    entry.dx11NtHandle = ntHandle;
    entry.depthTransfer = std::move(dt);

    try
    {

        const auto sameQueue = [](ID3D12CommandQueue* a, ID3D12CommandQueue* b) noexcept {
            const auto ia = D3D12DeviceIdentity::ComIdentity(a);
            return ia && ia == D3D12DeviceIdentity::ComIdentity(b);
        };

        if (Dx12Device && Dx12CommandQueue && !FgGuideWritesBlocked.load(std::memory_order_acquire))
        {
            if (!RetirementFence || !D3D12DeviceIdentity::Same(RetirementFenceDevice, Dx12Device) ||
                !sameQueue(RetirementFenceQueue, Dx12CommandQueue))
            {
                RetirementFence.Reset();
                RetirementFenceDevice = nullptr;
                RetirementFenceQueue = nullptr;
                RetirementFenceValue = 0;
                Microsoft::WRL::ComPtr<ID3D12Fence> newFence;
                if (SUCCEEDED(Dx12Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&newFence))) && newFence)
                {
                    RetirementFence = std::move(newFence);
                    RetirementFenceDevice = Dx12Device;
                    RetirementFenceQueue = Dx12CommandQueue;
                }
            }

            if (RetirementFence && RetirementFenceValue < UINT64_MAX - 1 &&
                RetirementFence->GetCompletedValue() != UINT64_MAX)
            {
                const UINT64 target = ++RetirementFenceValue;
                if (SUCCEEDED(Dx12CommandQueue->Signal(RetirementFence.Get(), target)))
                {
                    entry.primaryFence = RetirementFence;
                    entry.primaryValue = target;
                }
            }

            if (auto* fg12 = dynamic_cast<IFGFeature_Dx12*>(State::Instance().currentFG))
            {
                auto* fgQueue = fg12->GetCommandQueue();
                if (fgQueue && !sameQueue(fgQueue, Dx12CommandQueue))
                {
                    Microsoft::WRL::ComPtr<ID3D12Device> fgQueueDevice;
                    const bool sameDevice = SUCCEEDED(fgQueue->GetDevice(IID_PPV_ARGS(&fgQueueDevice))) &&
                                            D3D12DeviceIdentity::Same(fgQueueDevice.Get(), Dx12Device);
                    bool secondarySignalled = false;
                    if (sameDevice)
                    {
                        if (!SecondaryRetirementFence || !D3D12DeviceIdentity::Same(SecondaryRetirementDevice, Dx12Device) ||
                            !sameQueue(SecondaryRetirementQueue, fgQueue))
                        {
                            SecondaryRetirementFence.Reset();
                            SecondaryRetirementDevice = nullptr;
                            SecondaryRetirementQueue = nullptr;
                            SecondaryRetirementValue = 0;
                            Microsoft::WRL::ComPtr<ID3D12Fence> secFence;
                            if (SUCCEEDED(Dx12Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&secFence))) &&
                                secFence)
                            {
                                SecondaryRetirementFence = std::move(secFence);
                                SecondaryRetirementDevice = Dx12Device;
                                SecondaryRetirementQueue = fgQueue;
                            }
                        }

                        if (SecondaryRetirementFence && SecondaryRetirementValue < UINT64_MAX - 1 &&
                            SecondaryRetirementFence->GetCompletedValue() != UINT64_MAX)
                        {
                            const UINT64 secTarget = ++SecondaryRetirementValue;
                            if (SUCCEEDED(fgQueue->Signal(SecondaryRetirementFence.Get(), secTarget)))
                            {
                                entry.secondaryFence = SecondaryRetirementFence;
                                entry.secondaryValue = secTarget;
                                secondarySignalled = true;
                            }
                        }
                    }
                    if (!secondarySignalled)
                        entry.secondaryValue = UINT64_MAX; // Unknown secondary reader queue state: retain permanently.
                }
            }
        }
    }
    catch (...)
    {
        // Slot is already in RetiredAllocations with primaryValue=0, so entry remains retained forever without leaking ComPtr.
    }
}

void Dx11WithDx12::ReleaseSharedResource(D3D11_TEXTURE2D_RESOURCE_C* resource)
{
    std::lock_guard cacheLock(InputReadMutex);
    if (FgGuideWritesBlocked.load(std::memory_order_acquire) || !CanWriteUpscalerInputs() || resource == nullptr)
        return;

    auto* dx12Res = std::exchange(resource->Dx12Resource, nullptr);
    auto* dx11Tex = resource->OwnsSharedTexture ? std::exchange(resource->SharedTexture, nullptr) : nullptr;
    const HANDLE ntHandle = (resource->Dx11Handle != NULL && resource->UsesNTHandle)
        ? std::exchange(resource->Dx11Handle, HANDLE{nullptr})
        : HANDLE{nullptr};

    resource->Desc = {};
    resource->SourceDesc = {};
    resource->SourceTexture = nullptr;
    resource->SharedTexture = nullptr;
    resource->Dx12Resource = nullptr;
    resource->Dx11Handle = NULL;
    resource->Dx12Handle = NULL;
    resource->OpenedDx12Device = nullptr;
    resource->OwnsSharedTexture = false;
    resource->UsesNTHandle = false;
    resource->LastPreparedFrame = 0;
    resource->LastPreparedCopy = false;
    resource->LastPreparedDepth = false;

    RetireAllocationLocked(dx12Res, dx11Tex, ntHandle, nullptr);
}

void Dx11WithDx12::ReleaseSyncResourcesLocked()
{
    if (FgGuideWritesBlocked.load(std::memory_order_acquire) || !CanWriteUpscalerInputs()) return;
    SAFE_RELEASE(Dx11FenceTextureCopy);
    SAFE_RELEASE(Dx12FenceTextureCopy);

    if (Dx11SharedHandleForTextureCopy != NULL)
    {
        CloseHandle(Dx11SharedHandleForTextureCopy);
        Dx11SharedHandleForTextureCopy = NULL;
    }

    TextureCopyFenceValue = 1;
    SyncDx11Device = nullptr;
    SyncDx12Device = nullptr;
    SyncDx12CommandQueue = nullptr;
}

void Dx11WithDx12::ReleaseSyncResources()
{
    std::lock_guard cacheLock(InputReadMutex);
    std::lock_guard<std::mutex> lock(SyncMutex);
    ReleaseSyncResourcesLocked();
}

bool Dx11WithDx12::EnsureSyncResourcesLocked()
{
    if (FgGuideWritesBlocked.load(std::memory_order_acquire)) return false;
    if (Dx11Device == nullptr || Dx11DeviceContext == nullptr)
    {
        LOG_ERROR("Dx11WithDx12 sync called without resolved D3D11 device/context");
        return false;
    }

    if (Dx12Device == nullptr || Dx12CommandQueue == nullptr)
    {
        LOG_ERROR("Dx11WithDx12 sync called without resolved D3D12 device/queue");
        return false;
    }

    if (SyncDx11Device != nullptr &&
        (SyncDx11Device != Dx11Device || SyncDx12Device != Dx12Device || SyncDx12CommandQueue != Dx12CommandQueue))
    {
        LOG_INFO("Dx11WithDx12 sync objects belong to an old device/queue; recreating them");
        ReleaseSyncResourcesLocked();
    }

    HRESULT result = S_OK;

    if (Dx11FenceTextureCopy == nullptr)
    {
        result = Dx11Device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&Dx11FenceTextureCopy));

        if (result != S_OK || Dx11FenceTextureCopy == nullptr)
        {
            LOG_ERROR("Can't create Dx11WithDx12 texture copy fence: {:X}", (UINT) result);
            ReleaseSyncResourcesLocked();
            return false;
        }
    }

    if (Dx11SharedHandleForTextureCopy == NULL)
    {
        result =
            Dx11FenceTextureCopy->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &Dx11SharedHandleForTextureCopy);

        if (result != S_OK || Dx11SharedHandleForTextureCopy == NULL)
        {
            LOG_ERROR("Can't create shared handle for Dx11WithDx12 texture copy fence: {:X}", (UINT) result);
            ReleaseSyncResourcesLocked();
            return false;
        }
    }

    if (Dx12FenceTextureCopy == nullptr)
    {
        result = Dx12Device->OpenSharedHandle(Dx11SharedHandleForTextureCopy, IID_PPV_ARGS(&Dx12FenceTextureCopy));

        if (result != S_OK || Dx12FenceTextureCopy == nullptr)
        {
            LOG_ERROR("Can't open Dx11WithDx12 texture copy fence on D3D12: {:X}, device: {:X}, queue: {:X}",
                      (UINT) result, (size_t) Dx12Device, (size_t) Dx12CommandQueue);
            ReleaseSyncResourcesLocked();
            return false;
        }
    }

    if (Dx12FenceTextureCopy == nullptr)
    {
        LOG_ERROR("Dx11WithDx12 D3D12 fence is null before sync");
        ReleaseSyncResourcesLocked();
        return false;
    }

    SyncDx11Device = Dx11Device;
    SyncDx12Device = Dx12Device;
    SyncDx12CommandQueue = Dx12CommandQueue;
    return true;
}

bool Dx11WithDx12::SyncDx11ToDx12()
{
    std::lock_guard cacheLock(InputReadMutex);
    // Fence lifetime is protected by SyncMutex; do not sample it before acquiring the lock.
    CallerCpuTrace::Scope mutexCpu(CallerCpuTrace::Op::SrSyncMutex, Dx11DeviceContext, 0,
                                   UpscalerResourceCache.frameId);
    std::lock_guard<std::mutex> lock(SyncMutex);
    mutexCpu.Finish();

    if (!EnsureSyncResourcesLocked())
        return false;

    const auto fenceValue = TextureCopyFenceValue++;

    CallerCpuTrace::Scope signalCpu(CallerCpuTrace::Op::SrSyncSignal, Dx11DeviceContext,
                                    reinterpret_cast<uint64_t>(Dx11FenceTextureCopy), UpscalerResourceCache.frameId,
                                    UINT64_MAX, fenceValue);
    auto result = Dx11DeviceContext->Signal(Dx11FenceTextureCopy, fenceValue);
    signalCpu.Finish(static_cast<uint32_t>(result), true);
    if (result != S_OK)
    {
        LOG_ERROR("Dx11WithDx12 Dx11 signal failed for fence {}: {:X}", fenceValue, (UINT) result);
        return false;
    }

    CallerCpuTrace::Scope flushCpu(CallerCpuTrace::Op::SrSyncFlush, Dx11DeviceContext,
                                   reinterpret_cast<uint64_t>(Dx11FenceTextureCopy), UpscalerResourceCache.frameId,
                                   UINT64_MAX, fenceValue);
    Dx11DeviceContext->Flush();
    flushCpu.Finish();

    CallerCpuTrace::Scope queueWaitCpu(CallerCpuTrace::Op::SrSyncQueueWait, Dx12CommandQueue,
                                       reinterpret_cast<uint64_t>(Dx12FenceTextureCopy), UpscalerResourceCache.frameId,
                                       UINT64_MAX, fenceValue);
    result = Dx12CommandQueue->Wait(Dx12FenceTextureCopy, fenceValue);
    queueWaitCpu.Finish(static_cast<uint32_t>(result), true);
    if (result != S_OK)
    {
        LOG_ERROR("Dx11WithDx12 Dx12 wait failed for fence {}: {:X}", fenceValue, (UINT) result);
        ReleaseSyncResourcesLocked();
        return false;
    }

    return true;
}

bool Dx11WithDx12::SyncDx12ToDx11(ID3D12CommandQueue* completedReaderQueue)
{
    std::lock_guard cacheLock(InputReadMutex);
    std::lock_guard<std::mutex> lock(SyncMutex);
    if (FgGuideWritesBlocked.load(std::memory_order_acquire) ||
        !TextureCopyFenceValue || TextureCopyFenceValue >= UINT64_MAX-1) return false;

    if (completedReaderQueue)
    {
        // The borrowed read already belongs to this existing shared-fence
        // domain. Never re-resolve State or recreate its fence after Execute.
        Microsoft::WRL::ComPtr<IUnknown> expected, actual;
        if (!Dx11DeviceContext || !Dx11FenceTextureCopy || !Dx12FenceTextureCopy ||
            SyncDx11Device != Dx11Device || SyncDx12Device != Dx12Device || !SyncDx12CommandQueue ||
            FAILED(completedReaderQueue->QueryInterface(IID_PPV_ARGS(&expected))) ||
            FAILED(SyncDx12CommandQueue->QueryInterface(IID_PPV_ARGS(&actual))) || expected != actual)
            return false;
    }
    else if (!EnsureSyncResourcesLocked()) return false;

    const auto fenceValue = TextureCopyFenceValue++;

    auto* signalQueue = completedReaderQueue ? completedReaderQueue : Dx12CommandQueue;
    auto result = signalQueue->Signal(Dx12FenceTextureCopy, fenceValue);
    if (result != S_OK)
    {
        LOG_ERROR("Dx11WithDx12 Dx12 signal failed for fence {}: {:X}", fenceValue, (UINT) result);
        if (completedReaderQueue) BlockFgGuideWrites();
        else ReleaseSyncResourcesLocked();
        return false;
    }

    result = Dx11DeviceContext->Wait(Dx11FenceTextureCopy, fenceValue);
    if (result != S_OK)
    {
        LOG_ERROR("Dx11WithDx12 Dx11 wait failed for fence {}: {:X}", fenceValue, (UINT) result);
        if (completedReaderQueue) BlockFgGuideWrites();
        else ReleaseSyncResourcesLocked();
        return false;
    }

    return true;
}

bool Dx11WithDx12::ResetUpscalerResourceCache(bool releaseSyncResources)
{
    std::lock_guard cacheLock(InputReadMutex);
    if (UpscalerContextInUse || FgGuideWritesBlocked.load(std::memory_order_acquire) || !CanWriteUpscalerInputs()) return false;
    ReleaseSharedResource(&UpscalerResourceCache.Color);
    ReleaseSharedResource(&UpscalerResourceCache.Mv);
    ReleaseSharedResource(&UpscalerResourceCache.Depth);
    for (auto& entry : StagedInputs) ReleaseSharedResource(&entry);
    UpscalerResourceCache.DirectTaaInputs = false;
    ReleaseSharedResource(&UpscalerResourceCache.Reactive);
    ReleaseSharedResource(&UpscalerResourceCache.Exposure);

    for (UINT i = 0; i < DX11_WITH_DX12_CACHED_FRAMES; ++i)
    {
        ReleaseSharedResource(&UpscalerResourceCache.Output[i]);
        UpscalerResourceCache.ParamOutput[i] = nullptr;
    }

    ClearLastPreparedUpscalerFrameState();

    if (releaseSyncResources)
        ReleaseSyncResources();

    ClearLastPreparedUpscalerFrameState();
    ResetUpscalerFrameId();
    InputRead.reset();
    CollectRetiredAllocationsLocked();
    return true;
}

Dx11WithDx12::UpscalerContextUse::~UpscalerContextUse()
{
    if (active)
    {
        std::lock_guard cacheLock(InputReadMutex);
        UpscalerContextInUse = false;
    }
}

bool Dx11WithDx12::IsImmediateContextForDevice(ID3D11DeviceContext* context, ID3D11Device* device)
{
    if (!context || !device || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
    Microsoft::WRL::ComPtr<ID3D11Device> owner;
    context->GetDevice(&owner);
    const auto expected = D3D12DeviceIdentity::ComIdentity(device);
    return expected && expected == D3D12DeviceIdentity::ComIdentity(owner.Get());
}

bool Dx11WithDx12::OrderContextChangeLocked(ID3D11DeviceContext4* nextContext)
{
    std::lock_guard syncLock(SyncMutex);
    if (!Dx11FenceTextureCopy && !Dx12FenceTextureCopy) return true;
    if (!Dx11FenceTextureCopy || !Dx12FenceTextureCopy || SyncDx11Device != Dx11Device ||
        SyncDx12Device != Dx12Device || SyncDx12CommandQueue != Dx12CommandQueue ||
        !TextureCopyFenceValue || TextureCopyFenceValue >= UINT64_MAX - 1 ||
        Dx12FenceTextureCopy->GetCompletedValue() == UINT64_MAX) return false;

    const auto value = TextureCopyFenceValue;
    using namespace HookCpuTiming;
    if (Call(Stage::Dx11ContextSignal, [&] { return Dx11DeviceContext->Signal(Dx11FenceTextureCopy, value); },
             ResultKind::Hresult) != S_OK) return false;
    ++TextureCopyFenceValue;
    Call(Stage::Dx11ContextFlush, [&] { Dx11DeviceContext->Flush(); });
    return Call(Stage::Dx11ContextEnqueueWait, [&] { return nextContext->Wait(Dx11FenceTextureCopy, value); },
                ResultKind::Hresult) == S_OK;
}

bool Dx11WithDx12::BindUpscalerContext(ID3D11Device5* device, ID3D11DeviceContext4* context,
                                     ID3D12Device* workDevice, ID3D12CommandQueue* queue, UpscalerContextUse& use,
                                     ID3D12Fence* featureFence, UINT64 featureTarget)
{
    const auto canBind = [&] {
        return !UpscalerContextInUse && !FgGuideWritesBlocked.load(std::memory_order_acquire) &&
            device && context && workDevice && queue && Dx11Device == device && Dx11DeviceContext &&
            Dx12Device == workDevice && Dx12CommandQueue == queue && CanWriteUpscalerInputs();
    };
    const auto acquire = [&] {
        UpscalerContextInUse = true;
        use.active = true;
        return true;
    };
    {
        std::lock_guard cacheLock(InputReadMutex);
        if (!canBind()) return false;
        if (Dx11DeviceContext == context) return acquire();
    }

    if (!IsImmediateContextForDevice(context, device)) return false;
    auto* guideOwner = dynamic_cast<DLSSG_Dx12*>(State::Instance().currentFG);
    if (guideOwner && !guideOwner->OwnsUpscalerDepthContract()) guideOwner = nullptr;
    auto readerGuard = guideOwner ? guideOwner->GuardExecution(FGExecutionScope::Lifecycle) : FGExecutionGuard{};
    std::lock_guard cacheLock(InputReadMutex);
    if (!canBind()) return false;
    if (Dx11DeviceContext != context)
    {
        using namespace HookCpuTiming;
        Scope timing(Stage::Dx11ContextChange);
        if (featureFence && FramePipeline::ObserveFence(featureFence->GetCompletedValue(), featureTarget) !=
            FramePipeline::FenceCompletion::Complete) return timing.Return(false, ResultKind::Boolean);
        if (guideOwner && !guideOwner->SealDx11GuideInputs(true, queue)) return timing.Return(false, ResultKind::Boolean);
        if (FgGuideWritesBlocked.load(std::memory_order_acquire) || !OrderContextChangeLocked(context))
            return timing.Return(false, ResultKind::Boolean);
        const auto previousContext = reinterpret_cast<uintptr_t>(Dx11DeviceContext);
        ContextOwner = context;
        Dx11DeviceContext = context;
        ClearLastPreparedUpscalerFrameState();
        static uint64_t bindingGeneration = 0;
        static uint64_t observedChanges = 0;
        ++bindingGeneration;
        timing.Returned(true, ResultKind::Boolean);
        timing.Finish();
        if (Enabled() && (++observedChanges & (Stride - 1)) == 1)
        {
            try {
                LOG_INFO("F6 DX11 context handoff: pid={} tid={} binding_generation={} old_context=0x{:x} new_context=0x{:x}",
                         GetCurrentProcessId(), GetCurrentThreadId(), bindingGeneration, previousContext,
                         reinterpret_cast<uintptr_t>(context));
            } catch (...) {}
        }
    }
    return acquire();
}

bool Dx11WithDx12::Init(ID3D11Device* dx11Device, ID3D11DeviceContext* dx11Context)
{
    return Init(dx11Device, dx11Context, nullptr, nullptr);
}

bool Dx11WithDx12::Init(ID3D11Device* dx11Device, ID3D11DeviceContext* dx11Context, ID3D12Device* dx12Device,
                        ID3D12CommandQueue* dx12CommandQueue)
{
    if (!dx11Context) return false;
    Microsoft::WRL::ComPtr<ID3D11Device> owner;
    if (!dx11Device)
    {
        dx11Context->GetDevice(&owner);
        dx11Device = owner.Get();
    }
    if (!IsImmediateContextForDevice(dx11Context, dx11Device)) return false;

    Microsoft::WRL::ComPtr<ID3D11Device5> newDx11Device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> newDx11Context;
    if (FAILED(dx11Device->QueryInterface(IID_PPV_ARGS(&newDx11Device))) || !newDx11Device ||
        FAILED(dx11Context->QueryInterface(IID_PPV_ARGS(&newDx11Context))) || !newDx11Context) return false;

    std::unique_lock cacheLock(InputReadMutex);
    if (UpscalerContextInUse || FgGuideWritesBlocked.load(std::memory_order_acquire) || !CanWriteUpscalerInputs()) return false;

    if (dx12Device == nullptr || dx12CommandQueue == nullptr)
    {
        if (!WithDx12::PrepareD3D12ForD3D11(dx11Device, D3D_FEATURE_LEVEL_11_0))
        {
            LOG_ERROR("Dx11WithDx12::Init called without resolved D3D12 device/queue");
            return false;
        }

        dx12Device = WithDx12::GetD3D12Device();
        dx12CommandQueue = WithDx12::GetD3D12CommandQueue();
    }

    const bool dx11Changed = newDx11Device.Get() != Dx11Device;
    const bool dx12Changed = dx12Device != Dx12Device || dx12CommandQueue != Dx12CommandQueue;

    if (!dx11Changed && !dx12Changed)
    {
        if (newDx11Context.Get() == Dx11DeviceContext) return true;
        cacheLock.unlock();
        UpscalerContextUse use;
        return BindUpscalerContext(newDx11Device.Get(), newDx11Context.Get(), dx12Device, dx12CommandQueue, use);
    }

    Microsoft::WRL::ComPtr<ID3D12Device> queueDevice;
    if (!dx12Device || !dx12CommandQueue || FAILED(dx12CommandQueue->GetDevice(IID_PPV_ARGS(&queueDevice))) ||
        !D3D12DeviceIdentity::Same(dx12Device, queueDevice.Get())) return false;

    auto depthTransfer = std::make_unique<DepthTransfer_Dx11>("DT", newDx11Device.Get());
    if (!ResetUpscalerResourceCache(true)) return false;
    if (DT)
        RetireAllocationLocked(nullptr, nullptr, NULL, std::move(DT));
    DT = std::move(depthTransfer);
    DepthTransferSourceDesc = {};
    DepthTransferSourceDescValid = false;
    ContextOwner = newDx11Context;
    Dx11DeviceContext = ContextOwner.Get();
    Dx11Device = newDx11Device.Get();
    Dx12Device = dx12Device;
    Dx12CommandQueue = dx12CommandQueue;
    return true;
}

bool Dx11WithDx12::CopyTextureFrom11To12(ID3D11Resource* InResource, D3D11_TEXTURE2D_RESOURCE_C* OutResource,
                                         bool InCopy, bool InDepth, bool InDontUseNTShared, bool forcePrivateCopy)
{
    std::lock_guard cacheLock(InputReadMutex);
    if (FgGuideWritesBlocked.load(std::memory_order_acquire) || !CanWriteUpscalerInputs() ||
        InResource == nullptr || OutResource == nullptr || Dx11Device == nullptr || Dx11DeviceContext == nullptr)
        return false;

    ID3D11Texture2D* originalTexture = nullptr;
    D3D11_TEXTURE2D_DESC sourceDesc = {};

    auto result = InResource->QueryInterface(IID_PPV_ARGS(&originalTexture));

    if (result != S_OK || originalTexture == nullptr)
        return false;

    originalTexture->GetDesc(&sourceDesc);
    const auto sourceDescCache = CaptureDesc(sourceDesc);

    const bool sourceHasLegacyShared = !forcePrivateCopy && (sourceDesc.MiscFlags & D3D11_RESOURCE_MISC_SHARED) != 0;
    const bool sourceHasNTShared = !forcePrivateCopy && (sourceDesc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) != 0;

    if (!sourceHasLegacyShared && !sourceHasNTShared && !InDontUseNTShared)
    {
        D3D11_TEXTURE2D_DESC sharedDesc = sourceDesc;
        sharedDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        sharedDesc.Usage = D3D11_USAGE_DEFAULT;
        sharedDesc.CPUAccessFlags = 0;

        const auto sharedDescCache = CaptureDesc(sharedDesc);
        const bool sharedTextureMatches = TextureDescEquals(OutResource->Desc, sharedDescCache) &&
                                          OutResource->SharedTexture != nullptr && OutResource->Dx11Handle != NULL &&
                                          OutResource->LastPreparedCopy == InCopy &&
                                          OutResource->LastPreparedDepth == InDepth &&
                                          (OutResource->Desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) != 0;

        if (!sharedTextureMatches)
        {
            ReleaseSharedResource(OutResource);
            OutResource->Desc = sharedDescCache;

            result = Dx11Device->CreateTexture2D(&sharedDesc, nullptr, &OutResource->SharedTexture);

            if (result != S_OK || OutResource->SharedTexture == nullptr)
            {
                LOG_ERROR("CreateTexture2D error: {0:x}", result);
                originalTexture->Release();
                return false;
            }

            OutResource->OwnsSharedTexture = true;
            OutResource->UsesNTHandle = true;

            IDXGIResource1* resource = nullptr;
            result = OutResource->SharedTexture->QueryInterface(IID_PPV_ARGS(&resource));

            if (result != S_OK || resource == nullptr)
            {
                LOG_ERROR("QueryInterface(resource) error: {0:x}", result);
                originalTexture->Release();
                return false;
            }

            // Input colors may be written back by the owned BeforeSR stage;
            // copy direction does not determine shared-handle access rights.
            DWORD access = DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE;

            result = resource->CreateSharedHandle(NULL, access, NULL, &OutResource->Dx11Handle);
            resource->Release();

            if (result != S_OK || OutResource->Dx11Handle == NULL)
            {
                LOG_ERROR("CreateSharedHandle error: {0:x}", result);
                originalTexture->Release();
                return false;
            }
        }

        if (InCopy && OutResource->SharedTexture != nullptr)
            Dx11DeviceContext->CopyResource(OutResource->SharedTexture, InResource);
    }
    else if (!sourceHasLegacyShared && InDontUseNTShared)
    {
        if (InDepth &&
            (sourceDesc.Format == DXGI_FORMAT_R24G8_TYPELESS || sourceDesc.Format == DXGI_FORMAT_R32G8X24_TYPELESS))
        {
            const bool depthTransferDescChanged =
                !DepthTransferSourceDescValid || !D3D11DescEquals(DepthTransferSourceDesc, sourceDesc);

            if (depthTransferDescChanged)
            {
                if (DT != nullptr && OutResource->SharedTexture == DT->Buffer())
                    ReleaseSharedResource(OutResource);

                if (DT)
                    RetireAllocationLocked(nullptr, nullptr, NULL, std::move(DT));
                DepthTransferSourceDesc = sourceDesc;
                DepthTransferSourceDescValid = true;
            }

            if (DT == nullptr || DT.get() == nullptr)
                DT = std::make_unique<DepthTransfer_Dx11>("DT", Dx11Device);

            if (DT->Buffer() == nullptr)
                DT->CreateBufferResource(Dx11Device, InResource);

            auto* transferTexture = DT->Buffer();
            if (transferTexture == nullptr)
            {
                LOG_ERROR("DepthTransfer_Dx11 buffer creation failed");
                originalTexture->Release();
                return false;
            }

            if (!DT->Dispatch(Dx11Device, Dx11DeviceContext, originalTexture, transferTexture))
            {
                LOG_ERROR("DepthTransfer_Dx11 dispatch failed");
                originalTexture->Release();
                return false;
            }

            const bool hasTransferHandle = OutResource->SharedTexture == transferTexture && OutResource->Dx11Handle &&
                !OutResource->OwnsSharedTexture && !OutResource->UsesNTHandle &&
                OutResource->Desc.Format == DXGI_FORMAT_R32_FLOAT && OutResource->Desc.Width == sourceDesc.Width &&
                OutResource->Desc.Height == sourceDesc.Height && OutResource->Desc.MiscFlags == D3D11_RESOURCE_MISC_SHARED;
            if (!hasTransferHandle)
            {
                ReleaseSharedResource(OutResource);

                Microsoft::WRL::ComPtr<IDXGIResource1> resource;
                result = transferTexture->QueryInterface(IID_PPV_ARGS(&resource));
                if (result != S_OK || !resource)
                {
                    LOG_ERROR("QueryInterface(resource) error: {0:x}", result);
                    originalTexture->Release();
                    return false;
                }

                HANDLE transferHandle = nullptr;
                result = resource->GetSharedHandle(&transferHandle);
                if (result != S_OK || transferHandle == nullptr)
                {
                    LOG_ERROR("GetSharedHandle error: {0:x}", result);
                    originalTexture->Release();
                    return false;
                }

                D3D11_TEXTURE2D_DESC transferDesc = {};
                transferTexture->GetDesc(&transferDesc);
                OutResource->Desc = CaptureDesc(transferDesc);
                OutResource->SharedTexture = transferTexture;
                OutResource->Dx11Handle = transferHandle;
            }
        }
        else
        {
            D3D11_TEXTURE2D_DESC sharedDesc = sourceDesc;

            if (sharedDesc.Format == DXGI_FORMAT_R24G8_TYPELESS)
                sharedDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            sharedDesc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
            sharedDesc.Usage = D3D11_USAGE_DEFAULT;
            sharedDesc.CPUAccessFlags = 0;

            const auto sharedDescCache = CaptureDesc(sharedDesc);
            const bool sharedTextureMatches =
                TextureDescEquals(OutResource->Desc, sharedDescCache) && OutResource->SharedTexture != nullptr &&
                OutResource->Dx11Handle != NULL && OutResource->LastPreparedCopy == InCopy &&
                OutResource->LastPreparedDepth == InDepth &&
                (OutResource->Desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) == 0;

            if (!sharedTextureMatches)
            {
                ReleaseSharedResource(OutResource);
                OutResource->Desc = sharedDescCache;

                result = Dx11Device->CreateTexture2D(&sharedDesc, nullptr, &OutResource->SharedTexture);
                if (result != S_OK || OutResource->SharedTexture == nullptr)
                {
                    LOG_ERROR("CreateTexture2D error: {0:x}", result);
                    originalTexture->Release();
                    return false;
                }

                OutResource->OwnsSharedTexture = true;
                OutResource->UsesNTHandle = false;

                IDXGIResource1* resource = nullptr;
                result = OutResource->SharedTexture->QueryInterface(IID_PPV_ARGS(&resource));

                if (result != S_OK || resource == nullptr)
                {
                    LOG_ERROR("QueryInterface(resource) error: {0:x}", result);
                    originalTexture->Release();
                    return false;
                }

                result = resource->GetSharedHandle(&OutResource->Dx11Handle);
                resource->Release();

                if (result != S_OK || OutResource->Dx11Handle == NULL)
                {
                    LOG_ERROR("GetSharedHandle error: {0:x}", result);
                    originalTexture->Release();
                    return false;
                }
            }

            if (InCopy && OutResource->SharedTexture != nullptr)
                Dx11DeviceContext->CopyResource(OutResource->SharedTexture, InResource);
        }
    }
    else
    {
        // Source is already shared
        const bool accessModeChanged =
            OutResource->LastPreparedCopy != InCopy || OutResource->LastPreparedDepth != InDepth;
        const bool sourceDescChanged = !TextureDescEquals(OutResource->SourceDesc, sourceDescCache);

        if (OutResource->SharedTexture != originalTexture || accessModeChanged || sourceDescChanged ||
            OutResource->Dx11Handle == NULL)
        {
            ReleaseSharedResource(OutResource);

            IDXGIResource1* resource = nullptr;
            result = originalTexture->QueryInterface(IID_PPV_ARGS(&resource));

            if (result != S_OK || resource == nullptr)
            {
                LOG_ERROR("QueryInterface(resource) error: {0:x}", result);
                originalTexture->Release();
                return false;
            }

            if (sourceHasNTShared)
            {
                DWORD access = DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE;

                result = resource->CreateSharedHandle(NULL, access, NULL, &OutResource->Dx11Handle);
                OutResource->UsesNTHandle = true;
            }
            else
            {
                result = resource->GetSharedHandle(&OutResource->Dx11Handle);
                OutResource->UsesNTHandle = false;
            }

            resource->Release();

            if (result != S_OK || OutResource->Dx11Handle == NULL)
            {
                LOG_ERROR("GetSharedHandle/CreateSharedHandle error: {0:x}", result);
                originalTexture->Release();
                return false;
            }

            OutResource->Desc = sourceDescCache;
            OutResource->SharedTexture = originalTexture;
            OutResource->OwnsSharedTexture = false;
        }
    }

    OutResource->SourceTexture = originalTexture;
    OutResource->SourceDesc = sourceDescCache;

    originalTexture->Release();
    return true;
}

bool Dx11WithDx12::PrepareTextureFrom11To12(const std::string& name, ID3D12Device* dx12Device, ID3D11Resource* resource,
                                            D3D11_TEXTURE2D_RESOURCE_C* shared, bool copy, bool depth,
                                            bool dontUseNTShared, UINT64 frameId, bool forcePrivateCopy)
{
    std::lock_guard cacheLock(InputReadMutex);
    if (FgGuideWritesBlocked.load(std::memory_order_acquire) || !CanWriteUpscalerInputs()) return false;
    if (resource == nullptr || shared == nullptr || dx12Device == nullptr)
        return false;

    const bool sameFrame = frameId != 0 && shared->LastPreparedFrame == frameId;
    const bool sameUsage = shared->LastPreparedCopy == copy && shared->LastPreparedDepth == depth;
    const bool sameDx12Device = shared->OpenedDx12Device == dx12Device;
    const bool hasOpenDx12Resource = shared->Dx12Resource != nullptr && shared->Dx12Handle == shared->Dx11Handle;

    if (sameFrame && sameUsage && sameDx12Device && hasOpenDx12Resource)
    {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        const auto result = resource->QueryInterface(IID_PPV_ARGS(&texture));
        if (result != S_OK || !texture)
        {
            LOG_ERROR("{} is not a D3D11 texture: {:X}", name, (UINT) result);
            return false;
        }

        if (shared->SourceTexture == texture.Get())
        {
            D3D11_TEXTURE2D_DESC sourceDesc = {};
            texture->GetDesc(&sourceDesc);
            if (TextureDescEquals(shared->SourceDesc, CaptureDesc(sourceDesc)))
            {
                LOG_TRACE("{} cache hit for frame {}", name, frameId);
                return true;
            }
        }
    }

    if (!CopyTextureFrom11To12(resource, shared, copy, depth, dontUseNTShared, forcePrivateCopy))
    {
        LOG_ERROR("{} D3D11 to D3D12 copy/prepare failed", name);
        return false;
    }

    if (!OpenHandle(name, dx12Device, resource, shared))
    {
        LOG_ERROR("{} D3D12 shared handle open failed", name);
        return false;
    }

    // mark resource info
    shared->LastPreparedFrame = frameId;
    shared->LastPreparedCopy = copy;
    shared->LastPreparedDepth = depth;

    return true;
}

bool Dx11WithDx12::OpenHandle(std::string name, ID3D12Device* dx12Device, ID3D11Resource* resource,
                              D3D11_TEXTURE2D_RESOURCE_C* shared)
{
    std::lock_guard cacheLock(InputReadMutex);
    if (FgGuideWritesBlocked.load(std::memory_order_acquire) || !CanWriteUpscalerInputs()) return false;
    if (resource == nullptr || shared == nullptr || dx12Device == nullptr)
        return false;

    if (shared->Dx11Handle == NULL)
    {
        LOG_ERROR("{} shared handle is null", name);
        return false;
    }

    if (shared->Dx12Resource == nullptr || shared->Dx12Handle != shared->Dx11Handle ||
        shared->OpenedDx12Device != dx12Device)
    {
        if (shared->Dx12Resource != nullptr)
            RetireAllocationLocked(std::exchange(shared->Dx12Resource, nullptr), nullptr, NULL, nullptr);
        shared->Dx12Handle = NULL;
        shared->OpenedDx12Device = nullptr;

        CallerCpuTrace::Scope openCpu(CallerCpuTrace::Op::SrSharedOpen, shared,
                                      reinterpret_cast<uint64_t>(shared->Dx11Handle), UpscalerResourceCache.frameId);
        auto result = dx12Device->OpenSharedHandle(shared->Dx11Handle, IID_PPV_ARGS(&shared->Dx12Resource));
        openCpu.Finish(static_cast<uint32_t>(result), true);

        if (result != S_OK || shared->Dx12Resource == nullptr)
        {
            LOG_ERROR("{} OpenSharedHandle error: {:X}", name, result);
            shared->Dx12Handle = NULL;
            shared->OpenedDx12Device = nullptr;
            return false;
        }

        // Do not close Dx12Handle
        // Close Dx11Handle only when UsesNTHandle is true.
        shared->Dx12Handle = shared->Dx11Handle;
        shared->OpenedDx12Device = dx12Device;
    }

    return true;
}

bool Dx11WithDx12::CheckMask(ResourceMask mask, ResourceMask resource)
{
    return (mask & resource) != ResourceMask::None;
}

bool Dx11WithDx12::HasPreparedUpscalerResources(ResourceMask mask, UINT64 frameId)
{
    const auto currentFrameId = frameId != 0 ? frameId : LastPreparedUpscalerFrameId;

    if (currentFrameId == 0)
        return false;

    if ((LastPreparedUpscalerMask & mask) != mask)
        return false;

    auto& cache = GetUpscalerResourceCache();
    const auto outputIndex = UpscalerFrameIndex % DX11_WITH_DX12_CACHED_FRAMES;

    if (CheckMask(mask, ResourceMask::Color) &&
        (cache.Color.Dx12Resource == nullptr || cache.Color.LastPreparedFrame != currentFrameId))
    {
        return false;
    }

    if (CheckMask(mask, ResourceMask::Mv) &&
        (cache.Mv.Dx12Resource == nullptr || cache.Mv.LastPreparedFrame != currentFrameId))
    {
        return false;
    }

    if (CheckMask(mask, ResourceMask::Depth) &&
        (cache.Depth.Dx12Resource == nullptr || cache.Depth.LastPreparedFrame != currentFrameId))
    {
        return false;
    }

    if (CheckMask(mask, ResourceMask::Output) && (cache.Output[outputIndex].Dx12Resource == nullptr ||
                                                  cache.Output[outputIndex].LastPreparedFrame != currentFrameId))
    {
        return false;
    }

    if (CheckMask(mask, ResourceMask::Exposure) &&
        (cache.Exposure.Dx12Resource == nullptr || cache.Exposure.LastPreparedFrame != currentFrameId))
    {
        return false;
    }

    if (CheckMask(mask, ResourceMask::Reactive) &&
        (cache.Reactive.Dx12Resource == nullptr || cache.Reactive.LastPreparedFrame != currentFrameId))
    {
        return false;
    }

    return true;
}

namespace
{
bool GetNgxD3D11Resource(const NVSDK_NGX_Parameter* parameters, const char* paramName, ID3D11Resource** outResource)
{
    if (parameters == nullptr || paramName == nullptr || outResource == nullptr)
        return false;

    *outResource = nullptr;

    if (parameters->Get(paramName, outResource) != NVSDK_NGX_Result_Success)
        parameters->Get(paramName, (void**) outResource);

    return *outResource != nullptr;
}

bool PrepareCachedResource(const char* name, CallerCpuTrace::Op prepareOp,
                           const NVSDK_NGX_Parameter* parameters, const char* paramName,
                           Dx11WithDx12::D3D11_TEXTURE2D_RESOURCE_C* cacheEntry, bool copy, bool depth, bool required,
                           bool dontUseNTShared, UINT64 frameId, ID3D12Device* dx12Device, bool* missing,
                           UINT64 slot = UINT64_MAX, bool forcePrivateCopy = false)
{
    if (missing != nullptr)
        *missing = false;

    if (name == nullptr || parameters == nullptr || paramName == nullptr || cacheEntry == nullptr ||
        dx12Device == nullptr)
    {
        return false;
    }

    ID3D11Resource* resource = nullptr;
    if (!GetNgxD3D11Resource(parameters, paramName, &resource))
    {
        if (missing != nullptr)
            *missing = true;

        if (required)
            LOG_ERROR("{} D3D11 resource is missing", name);
        else
            LOG_TRACE("{} optional D3D11 resource is missing", name);

        return !required;
    }

    // The entry handle may be replaced during prepare; SrSharedOpen records the actual opened handle.
    CallerCpuTrace::Scope prepareCpu(prepareOp, cacheEntry, reinterpret_cast<uint64_t>(cacheEntry->Dx11Handle),
                                     frameId, slot);
    const bool prepared = Dx11WithDx12::PrepareTextureFrom11To12(name, dx12Device, resource, cacheEntry, copy, depth,
                                                               dontUseNTShared, frameId, forcePrivateCopy);
    prepareCpu.Finish(prepared, true);
    return prepared;
}
} // namespace

Dx11WithDx12::PrepareResourcesResult Dx11WithDx12::PrepareUpscalerResources(const NVSDK_NGX_Parameter* parameters,
                                                                            ResourceMask mask, UINT frameIndex,
                                                                            UINT64 frameId, bool dontUseNTShared,
                                                                            bool reactiveRequired,
                                                                            bool syncAfterPrepare, bool taaInput,
                                                                            const taa::SharedInputsDx11* taaSlot,
                                                                            const UpscalerContextUse* use)
{
    PrepareResourcesResult result = {};
    // FG owns the outer execution interval everywhere it can call shared-input
    // synchronization. Keep that same FG -> cache -> sync order for writers.
    auto* guideOwner=dynamic_cast<DLSSG_Dx12*>(State::Instance().currentFG);
    auto* passiveGuideOwner = (guideOwner && !guideOwner->OwnsUpscalerDepthContract()) ? guideOwner : nullptr;
    if (guideOwner && !guideOwner->OwnsUpscalerDepthContract()) guideOwner=nullptr;
    auto readerGuard=guideOwner ? guideOwner->GuardExecution(FGExecutionScope::Lifecycle) :
        (passiveGuideOwner ? passiveGuideOwner->GuardExecution(FGExecutionScope::Lifecycle) : FGExecutionGuard{});
    std::lock_guard cacheLock(InputReadMutex);

    if (UpscalerContextInUse != (use && use->active) ||
        FgGuideWritesBlocked.load(std::memory_order_acquire) || !CanWriteUpscalerInputs()) return result;
    if (parameters == nullptr)
    {
        LOG_ERROR("PrepareUpscalerResources called with null parameters");
        return result;
    }

    if (Dx12Device == nullptr || Dx12CommandQueue == nullptr)
    {
        LOG_ERROR("PrepareUpscalerResources called without resolved D3D12 device/queue");
        return result;
    }

    // A game can Evaluate again without Present. Seal the previous source's
    // actual FG reads before any shared cache entry is replaced or written.
    // Lifecycle locks serialization only; Inputs would advance StarRail's
    // admission before the old borrowed recording has been handed back.
    if (guideOwner && !guideOwner->SealDx11GuideInputs(true,Dx12CommandQueue)) return result;
    if (passiveGuideOwner && !passiveGuideOwner->SealPassiveDx11GuideInputs(Dx12CommandQueue)) return result;
    CollectRetiredAllocationsLocked();

    auto& cache = GetUpscalerResourceCache();
    const auto outputIndex = frameIndex % DX11_WITH_DX12_CACHED_FRAMES;
    cache.frameId = frameId;
    bool ok = true;
    bool missing = false;

    using Shared = taa::SharedInputsDx11;
    const auto exactInput = [&](const char* key, Shared::Index index) {
        ID3D11Resource* resource = nullptr;
        return GetNgxD3D11Resource(parameters, key, &resource) && resource == (*taaSlot)[index].producer.Get();
    };
    // The normal DLSSG guide owner gives the slot back to this exact context.
    // Other FG consumers and capture modes keep the independent upload cache.
    const auto& state = State::Instance();
    const bool directTaa = taaInput && taaSlot && taaSlot->Matches(Dx12Device) &&
        CheckMask(mask, ResourceMask::Color) && CheckMask(mask, ResourceMask::Depth) && CheckMask(mask, ResourceMask::Mv) &&
        (!state.currentFG || state.activeFgInput != FGInput::Upscaler ||
            (guideOwner && !GuideCapture::NeedsOpenFgGuideRecording())) &&
        exactInput(NVSDK_NGX_Parameter_Color, Shared::Color) &&
        exactInput(NVSDK_NGX_Parameter_Depth, Shared::Depth) &&
        exactInput(NVSDK_NGX_Parameter_MotionVectors, Shared::Motion);
    if (cache.DirectTaaInputs != directTaa) {
        D3D11_TEXTURE2D_RESOURCE_C* entries[] { &cache.Color, &cache.Depth, &cache.Mv };
        for (unsigned i = 0; i < StagedInputs.size(); ++i) {
            if (!directTaa) ReleaseSharedResource(entries[i]); // The pass still owns these views.
            std::swap(*entries[i], StagedInputs[i]);
        }
        cache.DirectTaaInputs = directTaa;
    }
    if (directTaa) {
        const auto bind = [&](D3D11_TEXTURE2D_RESOURCE_C& entry, Shared::Index index) {
            const auto& pair = (*taaSlot)[index];
            if (entry.Dx12Resource != pair.consumer.Get()) {
                ReleaseSharedResource(&entry);
                entry.SharedTexture = entry.SourceTexture = pair.producer.Get();
                entry.Dx12Resource = pair.consumer.Get();
                entry.Dx12Resource->AddRef();
                entry.Desc = entry.SourceDesc = CaptureDesc(pair.desc);
                entry.OpenedDx12Device = Dx12Device;
            }
            entry.LastPreparedFrame = frameId;
        };
        bind(cache.Color, Shared::Color);
        bind(cache.Depth, Shared::Depth);
        bind(cache.Mv, Shared::Motion);
    }

    if (!directTaa && CheckMask(mask, ResourceMask::Color))
    {
        missing = false;
        ok &= PrepareCachedResource("Color", CallerCpuTrace::Op::SrPrepareColor, parameters, NVSDK_NGX_Parameter_Color,
                                    &cache.Color, true, false, true, dontUseNTShared, frameId, Dx12Device, &missing,
                                    UINT64_MAX, taaSlot != nullptr);
        result.MissingColor = missing;
    }

    if (!directTaa && CheckMask(mask, ResourceMask::Mv))
    {
        missing = false;
        ok &= PrepareCachedResource("MotionVectors", CallerCpuTrace::Op::SrPrepareMv, parameters,
                                    NVSDK_NGX_Parameter_MotionVectors, &cache.Mv, true, false, true, dontUseNTShared || taaInput,
                                    frameId, Dx12Device, &missing, UINT64_MAX, taaSlot != nullptr);
        result.MissingMv = missing;
    }

    if (!directTaa && CheckMask(mask, ResourceMask::Depth))
    {
        missing = false;
        ok &= PrepareCachedResource("Depth", CallerCpuTrace::Op::SrPrepareDepth, parameters, NVSDK_NGX_Parameter_Depth,
                                    &cache.Depth, true, true, true, dontUseNTShared, frameId, Dx12Device, &missing,
                                    UINT64_MAX, taaSlot != nullptr);
        result.MissingDepth = missing;
    }

    if (CheckMask(mask, ResourceMask::Output))
    {
        ID3D11Resource* paramOutput = nullptr;
        if (GetNgxD3D11Resource(parameters, NVSDK_NGX_Parameter_Output, &paramOutput))
            cache.ParamOutput[outputIndex] = paramOutput;

        missing = false;
        ok &= PrepareCachedResource("Output", CallerCpuTrace::Op::SrPrepareOutput, parameters,
                                    NVSDK_NGX_Parameter_Output, &cache.Output[outputIndex], false, false, true,
                                    dontUseNTShared, frameId, Dx12Device, &missing, outputIndex);
        result.MissingOutput = missing;
    }

    if (CheckMask(mask, ResourceMask::Exposure))
    {
        missing = false;
        ok &= PrepareCachedResource("Exposure", CallerCpuTrace::Op::SrPrepareExposure, parameters,
                                    NVSDK_NGX_Parameter_ExposureTexture, &cache.Exposure, true, false, true,
                                    dontUseNTShared, frameId, Dx12Device, &missing);
        result.MissingExposure = missing;
    }

    if (CheckMask(mask, ResourceMask::Reactive))
    {
        missing = false;
        ok &= PrepareCachedResource("ReactiveMask", CallerCpuTrace::Op::SrPrepareReactive, parameters,
                                    NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask,
                                    &cache.Reactive, true, false, reactiveRequired, dontUseNTShared, frameId,
                                    Dx12Device, &missing);
        result.MissingReactive = missing;
    }

    if (ok && syncAfterPrepare && !SyncDx11ToDx12())
    {
        LOG_ERROR("PrepareUpscalerResources sync failed");
        ok = false;
    }

    result.Success = ok;

    if (ok)
    {
        UpscalerFrameIndex = outputIndex;
        LastPreparedUpscalerFrameId = frameId;
        LastPreparedUpscalerMask = mask;
        if (taaInput) {
            static unsigned reported = 0;
            const unsigned mode = directTaa ? 2 : 1;
            if (reported != mode) {
                reported = mode;
                LOG_INFO("TAA DX11 bridge inputs: mode={} copies={} frame={}",
                    directTaa ? "shared-slot" : "staged", directTaa ? 0 : 3, frameId);
            }
        }
    }

    return result;
}

bool Dx11WithDx12::ReturnUpscalerInputReadToDx11(const interop::SharedInputReadRef& read)
{
    std::lock_guard cacheLock(InputReadMutex);
    if (!read || InputRead != read || !read->Current() || !read->context || !read->queue ||
        Dx11DeviceContext != read->context.Get() || Dx12CommandQueue != read->queue.Get() ||
        UpscalerResourceCache.frameId != read->cacheFrame ||
        !SyncDx12ToDx11(read->queue.Get())) return false;
    read->context->Flush();
    return read->ReturnedAfterGpuWait();
}

bool Dx11WithDx12::CopyUpscalerOutputToDx11(const OutputCopy& expected, bool writeTarget)
{
    std::lock_guard cacheLock(InputReadMutex);
    if (!expected.context || !expected.queue || !expected.target || !expected.shared || !expected.source ||
        !expected.cacheFrame || expected.cacheFrame == UINT64_MAX || expected.slot >= DX11_WITH_DX12_CACHED_FRAMES ||
        Dx11DeviceContext != expected.context || Dx12CommandQueue != expected.queue)
    {
        LOG_ERROR("CopyUpscalerOutputToDx11 rejected an incomplete or changed execution domain");
        return false;
    }

    auto& cache = GetUpscalerResourceCache();
    const auto outputIndex = expected.slot;
    const auto& output = cache.Output[outputIndex];

    if (cache.frameId != expected.cacheFrame || LastPreparedUpscalerFrameId != expected.cacheFrame ||
        UpscalerFrameIndex != outputIndex || !CheckMask(LastPreparedUpscalerMask, ResourceMask::Output) ||
        output.LastPreparedFrame != expected.cacheFrame || output.Dx12Resource != expected.source ||
        output.SharedTexture != expected.shared || cache.ParamOutput[outputIndex] != expected.target)
    {
        LOG_ERROR("CopyUpscalerOutputToDx11 rejected a changed output binding for frame {}", expected.cacheFrame);
        return false;
    }

    // Signal the exact queue which executed this provider, then enqueue the
    // shared-fence wait and target copy on the authenticated caller context.
    if (!SyncDx12ToDx11(expected.queue))
    {
        LOG_ERROR("CopyUpscalerOutputToDx11 sync failed for frame {}", outputIndex);
        return false;
    }

    if (writeTarget) Dx11DeviceContext->CopyResource(expected.target, expected.shared);
    Dx11DeviceContext->Flush();
    return true;
}
