// SPDX-License-Identifier: GPL-3.0-or-later
// Self-contained D3D12 host for Unified Spatiotemporal NR Residual Reconstructor (v2).
// Runs at NR model working resolution using NR's own depth and motion vectors.
// Zero optical flow, zero CPU waits, strict real GPU queue/fence retirement.
#pragma once

#include <d3d12.h>
#include <dxgiformat.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>

#include "precompile/dlssnr_reconstruct_v2_Shader.h"

namespace DlssNr::ReconstructV2
{

inline constexpr uint32_t kFlagHistoryValid     = 1u << 0;
inline constexpr uint32_t kFlagHasDepth         = 1u << 1;
inline constexpr uint32_t kFlagDepthInverted    = 1u << 2;
inline constexpr uint32_t kFlagFinishedPicture  = 1u << 3;
inline constexpr uint32_t kFlagFinalPass        = 1u << 4;
inline constexpr uint32_t kFlagFirstSpatialPass = 1u << 7;

struct alignas(16) ShaderParams
{
    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    uint32_t depthBaseX = 0;
    uint32_t depthBaseY = 0;

    uint32_t depthWidth = 0;
    uint32_t depthHeight = 0;
    uint32_t motionBaseX = 0;
    uint32_t motionBaseY = 0;

    uint32_t motionWidth = 0;
    uint32_t motionHeight = 0;
    uint32_t flags = 0;
    uint32_t stepSize = 1;

    float mvToUvX = 0.0f;
    float mvToUvY = 0.0f;
    float depthPhaseUvX = 0.0f;
    float depthPhaseUvY = 0.0f;

    float motionPhaseUvX = 0.0f;
    float motionPhaseUvY = 0.0f;
    float rasterOffsetUvX = 0.0f;
    float rasterOffsetUvY = 0.0f;

    float deltaSeconds = 1.0f / 60.0f;
    float historySeconds = 0.12f;
    float strength = 0.85f;
    float spatialStrength = 0.45f;

    float response = 0.65f;
    float depthTolerance = 0.035f;
    float colorTolerance = 0.10f;
    float motionTolerance = 4.0f;

    float noiseFloor = 0.01f;
    float depthSlopeScale = 2.5f;
    float contrastScale = 1.4f;
    float hudThreshold = 0.025f;

    uint32_t reasonMode = 0;
    uint32_t reasonFocus = 0;
    float reasonOpacity = 0.5f;
    float motionJumpScale = 0.50f;

    float catmullTrust = 0.75f;
    float antiLagGain = 1.00f;
    float depthEdgeFloor = 0.015f;
    float fireflyClamp = 3.50f;
};
static_assert(sizeof(ShaderParams) == 160, "ShaderParams must match HLSL cbuffer layout");

struct Inputs
{
    ID3D12Device* device = nullptr;
    ID3D12GraphicsCommandList* cmdList = nullptr;
    ID3D12CommandList* realCmdList = nullptr;      // Unwrapped command list identity for Submit/Reset matching.
    ID3D12CommandQueue* expectedQueue = nullptr;   // Optional real queue identity required on Submit.
    ID3D12Resource* rawProxy = nullptr;            // NPSR, workWidth x workHeight
    ID3D12Resource* freshAnswer = nullptr;         // NPSR, workWidth x workHeight
    ID3D12Resource* depth = nullptr;               // NPSR (optional)
    ID3D12Resource* motion = nullptr;              // NPSR (required)

    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    uint32_t depthBaseX = 0;
    uint32_t depthBaseY = 0;
    uint32_t depthWidth = 0;
    uint32_t depthHeight = 0;
    uint32_t motionBaseX = 0;
    uint32_t motionBaseY = 0;
    uint32_t motionWidth = 0;
    uint32_t motionHeight = 0;

    float mvToUvX = 0.0f;
    float mvToUvY = 0.0f;
    float depthPhaseUvX = 0.0f;
    float depthPhaseUvY = 0.0f;
    float motionPhaseUvX = 0.0f;
    float motionPhaseUvY = 0.0f;
    float jitterUvX = 0.0f;
    float jitterUvY = 0.0f;

    bool depthInverted = true;
    bool isFinishedPicture = false;
    bool isPreSrRaster = false;
    bool reset = false;

    uint64_t sourceSerial = 0; // Monotonic source ordinal; when nonzero, requires prev + 1.
    uint64_t contractHash = 0; // Changes in queue/feature/look/encoding/route reset history cleanly.
    double timestampSeconds = 0.0;

    float strength = 0.85f;
    float historySeconds = 0.12f;
    float spatialStrength = 0.45f;
    float response = 0.65f;
    float depthTolerance = 0.035f;
    float colorTolerance = 0.10f;
    float motionTolerance = 4.0f;
    float noiseFloor = 0.01f;
    float depthSlopeScale = 2.5f;
    float contrastScale = 1.4f;
    float hudThreshold = 0.025f;
    float motionJumpScale = 0.50f;
    float catmullTrust = 0.75f;
    float antiLagGain = 1.00f;
    float depthEdgeFloor = 0.015f;
    float fireflyClamp = 3.50f;
    uint32_t reasonMode = 0;
    uint32_t reasonFocus = 0;
    float reasonOpacity = 0.5f;
};

struct StatusSnapshot
{
    bool active = false;
    bool historyValid = false;
    bool hasDepth = false;
    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    uint32_t spatialPasses = 0;
    const char* reason = "inactive";
};

inline DXGI_FORMAT ReadableSrvFormat(DXGI_FORMAT fmt) noexcept
{
    switch (fmt)
    {
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_TYPELESS:
        return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:
        return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32G32_TYPELESS:
        return DXGI_FORMAT_R32G32_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R11G11B10_FLOAT:
        return DXGI_FORMAT_R11G11B10_FLOAT;
    default:
        return fmt;
    }
}

class Engine
{
    struct Pipelines
    {
        Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
        Microsoft::WRL::ComPtr<ID3D12PipelineState> temporal, spatial;
    };
    enum class Phase { Queued, Building, Ready, Failed, Closed };
    struct Ticket
    {
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        Pipelines objects;
        std::atomic<Phase> phase{Phase::Queued};
    };
    std::shared_ptr<Ticket> warmup_;

  public:
    static constexpr uint32_t kSrvCount = 9;
    static constexpr uint32_t kUavCount = 6;
    static constexpr uint32_t kDescriptorsPerSlot = kSrvCount + kUavCount;
    static constexpr uint32_t kRingSlots = 32;
    static constexpr uint32_t kCbStride = 256;
    static constexpr uint32_t kThreadSize = 16;

    // Optional lifetime hooks so production callers bind every internal resource
    // and descriptor slot to real GPU command-list / queue fence retirement.
    using RetainFn = std::function<bool(IUnknown* const*, size_t)>;
    using ParkFn = std::function<void(ID3D12Resource*&)>;
    using AcquireSlotFn = std::function<int(uint32_t slotCount, uint32_t& cursor)>;

    ~Engine() { Release(nullptr); }

    struct StartupSample { uint64_t ordinal = 0; const char* path = "cold"; double callerMs = 0; };
    StartupSample Startup() const noexcept { return startup_; }

    bool NeedsPrewarm(ID3D12Device* device) const noexcept
    {
        return device && device_ != device && (!warmup_ || warmup_->device.Get() != device);
    }

    void CancelPrewarm() noexcept
    {
        if (warmup_) warmup_->phase.store(Phase::Closed, std::memory_order_release);
        warmup_.reset();
    }

    template<class Schedule> void RequestPrewarm(ID3D12Device* device, Schedule&& schedule) noexcept
    {
        if (!NeedsPrewarm(device)) return;
        CancelPrewarm();
        try
        {
            auto ticket = std::make_shared<Ticket>();
            ticket->device = device;
            warmup_ = ticket;
            if (schedule([ticket]() noexcept {
                auto expected = Phase::Queued;
                if (!ticket->phase.compare_exchange_strong(expected, Phase::Building)) return;
                const bool ready = BuildPipelines(ticket->device.Get(), ticket->objects);
                expected = Phase::Building;
                if (!ticket->phase.compare_exchange_strong(expected, ready ? Phase::Ready : Phase::Failed))
                    ticket->objects = {};
            })) return;
        }
        catch (...) {}
        if (warmup_) warmup_->phase.store(Phase::Failed, std::memory_order_release);
    }

    void ResetHistory() noexcept
    {
        hasPublishedHistory_ = false;
        publishedIdx_ = 0;
        publishedContract_ = 0;
        publishedSourceSerial_ = 0;
        publishedTimestamp_ = 0.0;
        publishedJitterUvX_ = 0.0f;
        publishedJitterUvY_ = 0.0f;
        pending_.publishable = false;
    }

    // Publish recorded history ONLY when its exact command list actually submits on the expected queue.
    void OnSubmitted(ID3D12CommandQueue* realQueue, ID3D12CommandList* realList) noexcept
    {
        if (!realList)
            return;
        if (pending_.valid && pending_.realCmdList == realList)
        {
            if (!pending_.publishable || (pending_.expectedQueue != nullptr && realQueue != pending_.expectedQueue))
            {
                pending_ = {};
                return;
            }
            publishedIdx_ = pending_.writeIdx;
            hasPublishedHistory_ = true;
            publishedContract_ = pending_.contractHash;
            publishedSourceSerial_ = pending_.sourceSerial;
            publishedTimestamp_ = pending_.timestampSeconds;
            publishedJitterUvX_ = pending_.jitterUvX;
            publishedJitterUvY_ = pending_.jitterUvY;
            pending_ = {};
        }
    }

    template <class UnwrapFn>
    void OnSubmitted(ID3D12CommandQueue* realQueue, UINT count, ID3D12CommandList* const* lists, UnwrapFn unwrap)
    {
        if (!pending_.valid || !lists) return;
        for (UINT i = 0; i < count; ++i)
            OnSubmitted(realQueue, unwrap(lists[i]));
    }

    // Discard unsubmitted history when its command list is reset before ExecuteCommandLists.
    void OnReset(ID3D12CommandList* realList) noexcept
    {
        if (pending_.valid && realList && pending_.realCmdList == realList)
            pending_ = {};
    }

    bool HasAllocatedTextures() const noexcept
    {
        return slowHist_[0] || slowHist_[1] || fastHist_[0] || fastHist_[1] ||
               rawHist_[0] || rawHist_[1] || depthHist_[0] || depthHist_[1] ||
               varTex_ || tempB_ || output_ || reasonMap_;
    }

    // Frees all working textures via real GPU fence retirement while keeping PSOs/rootSig warm.
    void ReleaseTextures(const ParkFn& park)
    {
        auto releaseRes = [&](ID3D12Resource*& res)
        {
            if (!res) return;
            if (park) park(res);
            else { res->Release(); res = nullptr; }
        };
        for (int i = 0; i < 2; ++i)
        {
            releaseRes(slowHist_[i]);
            releaseRes(fastHist_[i]);
            releaseRes(rawHist_[i]);
            releaseRes(depthHist_[i]);
        }
        releaseRes(varTex_);
        releaseRes(tempB_);
        releaseRes(output_);
        releaseRes(reasonMap_);
        workWidth_ = 0;
        workHeight_ = 0;
        hasSecondSpatial_ = false;
        ResetHistory();
        pending_ = {};
        status_ = {};
    }

    void Release(const ParkFn& park)
    {
        CancelPrewarm();
        ReleaseTextures(park);

        if (cbMapped_ && cbUpload_)
        {
            cbUpload_->Unmap(0, nullptr);
            cbMapped_ = nullptr;
        }
        cbUpload_.Reset();
        descriptorHeap_.Reset();
        temporalPso_.Reset();
        spatialPso_.Reset();
        rootSig_.Reset();
        device_ = nullptr;
        ringCursor_ = 0;
    }

    StatusSnapshot Status() const noexcept { return status_; }

    // Runs temporal + 1 or 2 A-Trous spatial passes at workWidth x workHeight.
    // On success returns output texture (in D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE).
    ID3D12Resource* Execute(const Inputs& in,
                            const RetainFn& retain = nullptr,
                            const ParkFn& park = nullptr,
                            const AcquireSlotFn& acquireSlot = nullptr)
    {
        status_ = {};
        if (pending_.valid)
        {
            status_.active = false;
            status_.historyValid = hasPublishedHistory_;
            status_.hasDepth = in.depth != nullptr && in.depthWidth > 0 && in.depthHeight > 0;
            status_.workWidth = in.workWidth;
            status_.workHeight = in.workHeight;
            status_.spatialPasses = 0;
            status_.reason = "pending-submission-active";
            return nullptr;
        }
        if (!in.device || !in.cmdList || !in.rawProxy || !in.freshAnswer || !in.motion ||
            in.workWidth == 0 || in.workHeight == 0 || in.workWidth > 16384 || in.workHeight > 16384 ||
            in.motionWidth == 0 || in.motionHeight == 0 ||
            !std::isfinite(in.strength) || in.strength <= 0.0f)
        {
            status_.reason = !in.freshAnswer ? "missing-fresh-answer"
                           : !in.motion ? "missing-motion"
                           : "invalid-or-zero-strength";
            ResetHistory();
            return nullptr;
        }

        const bool wantTwoSpatial = (std::clamp(in.spatialStrength, 0.0f, 1.0f) > 0.35f);
        const bool wantReasonMap  = in.reasonMode != 0u;

        if (!EnsurePipelines(in.device, park))
        {
            status_.reason = "pipeline-init-failed";
            ResetHistory();
            return nullptr;
        }

        if (!EnsureTextures(in.device, in.workWidth, in.workHeight, wantTwoSpatial, wantReasonMap, park))
        {
            status_.reason = "resource-alloc-failed";
            ResetHistory();
            return nullptr;
        }

        // Retain all internal and external D3D12 objects on the active command recording.
        if (retain)
        {
            IUnknown* pinned[24] {};
            size_t n = 0;
            auto add = [&](IUnknown* r) { if (r && n < std::size(pinned)) pinned[n++] = r; };
            add(in.rawProxy);
            add(in.freshAnswer);
            add(in.depth);
            add(in.motion);
            add(slowHist_[0]); add(slowHist_[1]);
            add(fastHist_[0]); add(fastHist_[1]);
            add(rawHist_[0]);  add(rawHist_[1]);
            add(depthHist_[0]); add(depthHist_[1]);
            add(varTex_);
            add(tempB_);
            add(output_);
            add(reasonMap_);
            add(cbUpload_.Get());
            add(descriptorHeap_.Get());
            add(rootSig_.Get());
            add(temporalPso_.Get());
            add(spatialPso_.Get());
            if (!retain(pinned, n))
            {
                status_.reason = "recording-retain-failed";
                ResetHistory();
                return nullptr;
            }
        }

        const bool serialContinuous = (in.sourceSerial == 0)
            ? (publishedSourceSerial_ == 0)
            : (in.sourceSerial != UINT64_MAX && publishedSourceSerial_ != 0 &&
               in.sourceSerial == publishedSourceSerial_ + 1);
        const bool sameContract = hasPublishedHistory_ && !in.reset && in.contractHash != 0 &&
                                  in.contractHash == publishedContract_ && serialContinuous;
        double dt = 1.0 / 60.0;
        bool historyUsable = false;
        if (sameContract && std::isfinite(in.timestampSeconds) && in.timestampSeconds > publishedTimestamp_)
        {
            dt = in.timestampSeconds - publishedTimestamp_;
            const double maxGap = std::clamp(static_cast<double>(in.historySeconds) * 2.5, 0.15, 0.75);
            if (dt > 1e-5 && dt <= maxGap)
                historyUsable = true;
        }

        const uint32_t prevIdx = publishedIdx_;
        const uint32_t currIdx = publishedIdx_ ^ 1u;

        const bool hasDepth = in.depth != nullptr && in.depthWidth > 0 && in.depthHeight > 0;
        uint32_t baseFlags = 0u;
        if (historyUsable) baseFlags |= kFlagHistoryValid;
        if (hasDepth) baseFlags |= kFlagHasDepth;
        if (in.depthInverted) baseFlags |= kFlagDepthInverted;
        if (in.isFinishedPicture) baseFlags |= kFlagFinishedPicture;

        ShaderParams params {};
        params.workWidth = in.workWidth;
        params.workHeight = in.workHeight;
        params.depthBaseX = in.depthBaseX;
        params.depthBaseY = in.depthBaseY;
        params.depthWidth = in.depthWidth;
        params.depthHeight = in.depthHeight;
        params.motionBaseX = in.motionBaseX;
        params.motionBaseY = in.motionBaseY;
        params.motionWidth = in.motionWidth;
        params.motionHeight = in.motionHeight;
        params.flags = baseFlags;
        params.stepSize = 1;
        params.mvToUvX = std::isfinite(in.mvToUvX) ? in.mvToUvX : 0.0f;
        params.mvToUvY = std::isfinite(in.mvToUvY) ? in.mvToUvY : 0.0f;
        params.depthPhaseUvX = std::isfinite(in.depthPhaseUvX) ? in.depthPhaseUvX : 0.0f;
        params.depthPhaseUvY = std::isfinite(in.depthPhaseUvY) ? in.depthPhaseUvY : 0.0f;
        params.motionPhaseUvX = std::isfinite(in.motionPhaseUvX) ? in.motionPhaseUvX : 0.0f;
        params.motionPhaseUvY = std::isfinite(in.motionPhaseUvY) ? in.motionPhaseUvY : 0.0f;
        if (historyUsable && in.isPreSrRaster)
        {
            params.rasterOffsetUvX = publishedJitterUvX_ - in.jitterUvX;
            params.rasterOffsetUvY = publishedJitterUvY_ - in.jitterUvY;
        }
        params.deltaSeconds = static_cast<float>(std::clamp(dt, 0.001, 0.25));
        params.historySeconds = std::clamp(in.historySeconds, 0.016f, 0.50f);
        params.strength = std::clamp(in.strength, 0.0f, 1.0f);
        params.spatialStrength = std::clamp(in.spatialStrength, 0.0f, 1.0f);
        params.response = std::clamp(in.response, 0.0f, 1.0f);
        params.depthTolerance = std::clamp(in.depthTolerance, 0.005f, 0.25f);
        params.colorTolerance = std::clamp(in.colorTolerance, 0.015f, 0.50f);
        params.motionTolerance = std::clamp(in.motionTolerance, 0.5f, 64.0f);
        params.noiseFloor = std::clamp(in.noiseFloor, 0.002f, 0.10f);
        params.depthSlopeScale = std::clamp(in.depthSlopeScale, 0.0f, 6.0f);
        params.contrastScale = std::clamp(in.contrastScale, 0.0f, 4.0f);
        params.hudThreshold = std::clamp(in.hudThreshold, 0.0f, 0.10f);
        params.reasonMode = (wantReasonMap && reasonMap_) ? std::min(in.reasonMode, 2u) : 0u;
        params.reasonFocus = in.reasonFocus;
        params.reasonOpacity = std::clamp(in.reasonOpacity, 0.0f, 1.0f);
        params.motionJumpScale = std::clamp(in.motionJumpScale, 0.0f, 2.0f);
        params.catmullTrust = std::clamp(in.catmullTrust, 0.10f, 1.00f);
        params.antiLagGain = std::clamp(in.antiLagGain, 0.25f, 3.0f);
        params.depthEdgeFloor = std::clamp(in.depthEdgeFloor, 0.002f, 0.10f);
        params.fireflyClamp = std::clamp(in.fireflyClamp, 1.0f, 8.0f);

        const uint32_t groupsX = (in.workWidth + kThreadSize - 1u) / kThreadSize;
        const uint32_t groupsY = (in.workHeight + kThreadSize - 1u) / kThreadSize;

        const bool twoSpatial = wantTwoSpatial && tempB_ != nullptr;
        const int slotTemporal = NextSlot(acquireSlot);
        const int slotSp1 = slotTemporal >= 0 && twoSpatial ? NextSlot(acquireSlot) : -1;
        const int slotFinal = slotTemporal >= 0 && (!twoSpatial || slotSp1 >= 0) ? NextSlot(acquireSlot) : -1;
        if (slotFinal < 0)
        {
            status_.reason = "descriptor-ring-busy";
            ResetHistory();
            return nullptr;
        }

        ID3D12DescriptorHeap* heaps[] = { descriptorHeap_.Get() };
        in.cmdList->SetDescriptorHeaps(1, heaps);
        in.cmdList->SetComputeRootSignature(rootSig_.Get());

        const bool useReason = params.reasonMode != 0u && reasonMap_ != nullptr;

        // Transition current-frame write targets from resting NPSR -> UAV.
        TransitionBatch(in.cmdList, { slowHist_[currIdx], fastHist_[currIdx], rawHist_[currIdx],
                                      depthHist_[currIdx], varTex_, useReason ? reasonMap_ : nullptr },
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        BindAndDispatch(in.cmdList, temporalPso_.Get(), static_cast<uint32_t>(slotTemporal), params,
                        { in.rawProxy, in.freshAnswer,
                          hasDepth ? in.depth : in.rawProxy, in.motion,
                          slowHist_[prevIdx], fastHist_[prevIdx], rawHist_[prevIdx], depthHist_[prevIdx],
                          nullptr },
                        { slowHist_[currIdx], fastHist_[currIdx], rawHist_[currIdx],
                          depthHist_[currIdx], varTex_, useReason ? reasonMap_ : nullptr },
                        groupsX, groupsY);

        // Transition Pass 1 outputs back to resting NPSR so Pass 2 and next frame can read them.
        TransitionBatch(in.cmdList, { slowHist_[currIdx], fastHist_[currIdx], rawHist_[currIdx],
                                      depthHist_[currIdx], varTex_, useReason ? reasonMap_ : nullptr },
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        // --- Pass 2 (and optional Pass 3): LDS-Tiled Variance-Guided A-Trous Spatial + Final Compose ---
        ID3D12Resource* spatialInput = slowHist_[currIdx];
        if (twoSpatial)
        {
            ShaderParams sp1 = params;
            sp1.flags = baseFlags | kFlagFirstSpatialPass; // reads slowHist_.rgb + varTex_.r
            sp1.stepSize = 1;
            sp1.reasonMode = 0;

            TransitionOne(in.cmdList, tempB_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            BindAndDispatch(in.cmdList, spatialPso_.Get(), static_cast<uint32_t>(slotSp1), sp1,
                            { in.rawProxy, in.freshAnswer, slowHist_[currIdx], rawHist_[currIdx],
                              slowHist_[currIdx], varTex_, nullptr, depthHist_[currIdx], nullptr },
                            { tempB_, nullptr, nullptr, nullptr, nullptr, nullptr },
                            groupsX, groupsY);
            TransitionOne(in.cmdList, tempB_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            spatialInput = tempB_;
        }

        ShaderParams spFinal = params;
        spFinal.flags = baseFlags | kFlagFinalPass | (twoSpatial ? 0u : kFlagFirstSpatialPass);
        spFinal.stepSize = twoSpatial ? 2u : 1u;

        TransitionOne(in.cmdList, output_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        BindAndDispatch(in.cmdList, spatialPso_.Get(), static_cast<uint32_t>(slotFinal), spFinal,
                        { in.rawProxy, in.freshAnswer,
                          slowHist_[currIdx], rawHist_[currIdx],
                          spatialInput, twoSpatial ? nullptr : varTex_, nullptr, depthHist_[currIdx],
                          useReason ? reasonMap_ : nullptr },
                        { output_, nullptr, nullptr, nullptr, nullptr, nullptr },
                        groupsX, groupsY);
        TransitionOne(in.cmdList, output_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        // Stage pending history: ONLY OnSubmitted(realQueue, realCmdList) may publish it!
        pending_.realCmdList = in.realCmdList ? in.realCmdList : static_cast<ID3D12CommandList*>(in.cmdList);
        pending_.expectedQueue = in.expectedQueue;
        pending_.writeIdx = currIdx;
        pending_.contractHash = in.contractHash;
        pending_.sourceSerial = (in.sourceSerial != UINT64_MAX) ? in.sourceSerial : 0;
        pending_.timestampSeconds = in.timestampSeconds;
        pending_.jitterUvX = in.jitterUvX;
        pending_.jitterUvY = in.jitterUvY;
        pending_.valid = true;
        pending_.publishable = true;

        status_.active = true;
        status_.historyValid = historyUsable;
        status_.hasDepth = hasDepth;
        status_.workWidth = in.workWidth;
        status_.workHeight = in.workHeight;
        status_.spatialPasses = twoSpatial ? 2u : 1u;
        status_.reason = !historyUsable ? "seeded-awaiting-submit" : "active-temporal-spatial";
        return output_;
    }

  private:
    int NextSlot(const AcquireSlotFn& acquireSlot)
    {
        if (acquireSlot)
            return acquireSlot(kRingSlots, ringCursor_);
        const uint32_t slot = ringCursor_;
        ringCursor_ = (ringCursor_ + 1u) % kRingSlots;
        return static_cast<int>(slot);
    }

    static bool BuildPipelines(ID3D12Device* device, Pipelines& objects) noexcept
    {
        D3D12_DESCRIPTOR_RANGE ranges[2] {};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = kSrvCount;
        ranges[0].BaseShaderRegister = 0;
        ranges[0].OffsetInDescriptorsFromTableStart = 0;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors = kUavCount;
        ranges[1].BaseShaderRegister = 0;
        ranges[1].OffsetInDescriptorsFromTableStart = kSrvCount;

        D3D12_ROOT_PARAMETER rootParams[2] {};
        rootParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rootParams[0].DescriptorTable = { 2, ranges };
        rootParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rootParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rootParams[1].Descriptor = { 0, 0 };
        rootParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_STATIC_SAMPLER_DESC sampler {};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc {};
        rsDesc.NumParameters = 2;
        rsDesc.pParameters = rootParams;
        rsDesc.NumStaticSamplers = 1;
        rsDesc.pStaticSamplers = &sampler;

        Microsoft::WRL::ComPtr<ID3DBlob> blob;
        if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_PPV_ARGS(&objects.root))))
            return false;

        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc {};
        psoDesc.pRootSignature = objects.root.Get();
        psoDesc.CS = { dlssnr_reconstruct_v2_temporal_cso, sizeof(dlssnr_reconstruct_v2_temporal_cso) };
        if (FAILED(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&objects.temporal))))
            return false;

        psoDesc.CS = { dlssnr_reconstruct_v2_spatial_cso, sizeof(dlssnr_reconstruct_v2_spatial_cso) };
        return SUCCEEDED(device->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&objects.spatial)));
    }

    bool EnsurePipelines(ID3D12Device* device, const ParkFn& park)
    {
        if (device_ == device && rootSig_ &&
            temporalPso_ && spatialPso_ && descriptorHeap_ && cbUpload_)
            return true;
        auto ticket = std::move(warmup_);
        const auto phase = ticket ? ticket->phase.exchange(Phase::Closed) : Phase::Closed;
        if (device_ != nullptr && device_ != device) Release(park);
        const auto begin = std::chrono::steady_clock::now();
        Pipelines objects;
        const bool sameDevice = ticket && ticket->device.Get() == device;
        const bool adopted = sameDevice && phase == Phase::Ready;
        if (adopted) objects = std::move(ticket->objects);
        if (sameDevice) warmup_ = std::move(ticket);
        const bool ready = adopted || BuildPipelines(device, objects);
        startup_ = { startup_.ordinal + 1, adopted ? "prewarmed" : !sameDevice ? "cold" :
            phase == Phase::Failed ? "sync-after-failure" : "sync-not-ready",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() };
        if (!ready)
            return false;
        rootSig_ = std::move(objects.root);
        temporalPso_ = std::move(objects.temporal);
        spatialPso_ = std::move(objects.spatial);

        D3D12_DESCRIPTOR_HEAP_DESC heapDesc {};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.NumDescriptors = kRingSlots * kDescriptorsPerSlot;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&descriptorHeap_))))
            return false;

        D3D12_HEAP_PROPERTIES uploadHeap {};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC cbDesc {};
        cbDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        cbDesc.Width = static_cast<UINT64>(kRingSlots) * kCbStride;
        cbDesc.Height = 1;
        cbDesc.DepthOrArraySize = 1;
        cbDesc.MipLevels = 1;
        cbDesc.Format = DXGI_FORMAT_UNKNOWN;
        cbDesc.SampleDesc = { 1, 0 };
        cbDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &cbDesc,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&cbUpload_))))
            return false;

        const D3D12_RANGE noRead {};
        if (FAILED(cbUpload_->Map(0, &noRead, reinterpret_cast<void**>(&cbMapped_))))
            return false;

        descriptorStride_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        device_ = device;
        warmup_.reset();
        return true;
    }

    static ID3D12Resource* CreateTexture(ID3D12Device* device, DXGI_FORMAT format, uint32_t w, uint32_t h)
    {
        D3D12_HEAP_PROPERTIES heap {};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = w;
        desc.Height = h;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = format;
        desc.SampleDesc = { 1, 0 };
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

        ID3D12Resource* res = nullptr;
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                   nullptr, IID_PPV_ARGS(&res))))
            return nullptr;
        return res;
    }

    bool EnsureTextures(ID3D12Device* device, uint32_t w, uint32_t h, bool needTempB,
                        bool needReasonMap, const ParkFn& park)
    {
        auto releaseRes = [&](ID3D12Resource*& res)
        {
            if (!res) return;
            if (park) park(res);
            else { res->Release(); res = nullptr; }
        };

        if (!needReasonMap && reasonMap_)
            releaseRes(reasonMap_);

        if (workWidth_ == w && workHeight_ == h && slowHist_[0] && slowHist_[1] &&
            fastHist_[0] && fastHist_[1] && rawHist_[0] && rawHist_[1] &&
            depthHist_[0] && depthHist_[1] && varTex_ && output_ &&
            (!needTempB || tempB_ != nullptr) &&
            (!needReasonMap || reasonMap_ != nullptr))
            return true;

        if (workWidth_ == w && workHeight_ == h && slowHist_[0] && varTex_ && output_)
        {
            if (needTempB && !tempB_)
            {
                tempB_ = CreateTexture(device, DXGI_FORMAT_R16G16B16A16_FLOAT, w, h);
                hasSecondSpatial_ = (tempB_ != nullptr);
            }
            if (needReasonMap && !reasonMap_)
                reasonMap_ = CreateTexture(device, DXGI_FORMAT_R8_UINT, w, h);
            return true; // Even if optional tempB/reasonMap fails, primary reconstruction keeps working.
        }

        ReleaseTextures(park);

        constexpr DXGI_FORMAT kHalf4  = DXGI_FORMAT_R16G16B16A16_FLOAT;
        constexpr DXGI_FORMAT kHalf1  = DXGI_FORMAT_R16_FLOAT;
        constexpr DXGI_FORMAT kFloat1 = DXGI_FORMAT_R32_FLOAT;

        for (int i = 0; i < 2; ++i)
        {
            slowHist_[i]  = CreateTexture(device, kHalf4, w, h);
            fastHist_[i]  = CreateTexture(device, kHalf4, w, h);
            rawHist_[i]   = CreateTexture(device, kHalf4, w, h);
            depthHist_[i] = CreateTexture(device, kFloat1, w, h);
        }
        varTex_ = CreateTexture(device, kHalf1, w, h);
        output_ = CreateTexture(device, kHalf4, w, h);
        if (needTempB)
            tempB_ = CreateTexture(device, kHalf4, w, h);
        if (needReasonMap)
            reasonMap_ = CreateTexture(device, DXGI_FORMAT_R8_UINT, w, h);

        if (!slowHist_[0] || !slowHist_[1] || !fastHist_[0] || !fastHist_[1] ||
            !rawHist_[0] || !rawHist_[1] || !depthHist_[0] || !depthHist_[1] ||
            !varTex_ || !output_)
        {
            ReleaseTextures(park);
            return false;
        }

        workWidth_ = w;
        workHeight_ = h;
        hasSecondSpatial_ = (tempB_ != nullptr);
        return true;
    }

    void BindAndDispatch(ID3D12GraphicsCommandList* cmdList, ID3D12PipelineState* pso, uint32_t slot,
                         const ShaderParams& params,
                         const std::array<ID3D12Resource*, kSrvCount>& srvs,
                         const std::array<ID3D12Resource*, kUavCount>& uavs,
                         uint32_t groupsX, uint32_t groupsY)
    {
        std::memcpy(cbMapped_ + static_cast<size_t>(slot) * kCbStride, &params, sizeof(params));

        const uint32_t baseDesc = slot * kDescriptorsPerSlot;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = descriptorHeap_->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(baseDesc) * descriptorStride_;
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = descriptorHeap_->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += static_cast<UINT64>(baseDesc) * descriptorStride_;

        for (uint32_t i = 0; i < kSrvCount; ++i)
        {
            ID3D12Resource* res = srvs[i];
            D3D12_SHADER_RESOURCE_VIEW_DESC desc {};
            desc.Format = res ? ReadableSrvFormat(res->GetDesc().Format)
                              : (i == 7 ? DXGI_FORMAT_R32_FLOAT
                                        : (i == 8 ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16G16B16A16_FLOAT));
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2D.MipLevels = 1;
            device_->CreateShaderResourceView(res, &desc, cpu);
            cpu.ptr += descriptorStride_;
        }

        for (uint32_t i = 0; i < kUavCount; ++i)
        {
            ID3D12Resource* res = uavs[i];
            D3D12_UNORDERED_ACCESS_VIEW_DESC desc {};
            desc.Format = res ? res->GetDesc().Format
                              : (i == 3 ? DXGI_FORMAT_R32_FLOAT
                                        : (i == 4 ? DXGI_FORMAT_R16_FLOAT
                                                  : (i == 5 ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R16G16B16A16_FLOAT)));
            desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device_->CreateUnorderedAccessView(res, nullptr, &desc, cpu);
            cpu.ptr += descriptorStride_;
        }

        cmdList->SetPipelineState(pso);
        cmdList->SetComputeRootDescriptorTable(0, gpu);
        cmdList->SetComputeRootConstantBufferView(1, cbUpload_->GetGPUVirtualAddress() +
                                                         static_cast<UINT64>(slot) * kCbStride);
        cmdList->Dispatch(groupsX, groupsY, 1);
    }

    static void TransitionOne(ID3D12GraphicsCommandList* cmd, ID3D12Resource* res,
                              D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        if (!res || before == after) return;
        D3D12_RESOURCE_BARRIER b {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = { res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
        cmd->ResourceBarrier(1, &b);
    }

    static void TransitionBatch(ID3D12GraphicsCommandList* cmd, std::initializer_list<ID3D12Resource*> list,
                                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        D3D12_RESOURCE_BARRIER barriers[8] {};
        UINT count = 0;
        for (ID3D12Resource* res : list)
        {
            if (!res || count >= std::size(barriers)) continue;
            barriers[count].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barriers[count].Transition = { res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
            ++count;
        }
        if (count > 0)
            cmd->ResourceBarrier(count, barriers);
    }

    StartupSample startup_ {};
    ID3D12Device* device_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSig_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> temporalPso_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> spatialPso_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptorHeap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> cbUpload_;
    uint8_t* cbMapped_ = nullptr;
    uint32_t descriptorStride_ = 0;
    uint32_t ringCursor_ = 0;

    ID3D12Resource* slowHist_[2] {};
    ID3D12Resource* fastHist_[2] {};
    ID3D12Resource* rawHist_[2] {};
    ID3D12Resource* depthHist_[2] {};
    ID3D12Resource* varTex_ = nullptr;
    ID3D12Resource* tempB_ = nullptr;
    ID3D12Resource* output_ = nullptr;
    ID3D12Resource* reasonMap_ = nullptr;

    uint32_t workWidth_ = 0;
    uint32_t workHeight_ = 0;
    bool hasSecondSpatial_ = false;

    uint32_t publishedIdx_ = 0;
    bool hasPublishedHistory_ = false;
    uint64_t publishedContract_ = 0;
    uint64_t publishedSourceSerial_ = 0;
    double publishedTimestamp_ = 0.0;
    float publishedJitterUvX_ = 0.0f;
    float publishedJitterUvY_ = 0.0f;

    struct PendingRecord
    {
        ID3D12CommandList* realCmdList = nullptr;
        ID3D12CommandQueue* expectedQueue = nullptr;
        uint32_t writeIdx = 0;
        uint64_t contractHash = 0;
        uint64_t sourceSerial = 0;
        double timestampSeconds = 0.0;
        float jitterUvX = 0.0f;
        float jitterUvY = 0.0f;
        bool valid = false;
        bool publishable = false;
    };
    PendingRecord pending_ {};

    StatusSnapshot status_ {};
};

} // namespace DlssNr::ReconstructV2
