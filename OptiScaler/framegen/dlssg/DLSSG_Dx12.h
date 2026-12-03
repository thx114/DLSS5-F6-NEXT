#pragma once

#include <framegen/IFGFeature_Dx12.h>
#include <framegen/DlssgStateSample.h>
#include <framegen/Dx12InputPresent.h>
#include <framegen/GuideOrientation.h>
#include "DlssgInputContinuity.h"
#include "StarRailRecoveryTrace.h"
#include "DlssgOptionsPolicy.h"
#include "ZzzFrameScope.h"
#include "FgColourJoin.h"
#include "NativeGuideListInterest.h"
#include "PassiveFgGuideReceipt.h"
#include <dlssnr/FinishedPictureOutcome.h>
#include <framegen/FinalOutputEndpoint.h>
#include <mutex>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>
#include <shaders/depth_scale/DS_Dx12.h>
#include <runtime/GuideDiagnostics.h>
#include <runtime/GuideSourceMetadata.h>
#include <runtime/SourceNrReceipt.h>
#include <optional>

#include <proxies/Streamline_Proxy.h>

class IFeature;
namespace DrawUiMask { class Frame; }

class DLSSG_Dx12 : public virtual IFGFeature_Dx12
{
    std::shared_ptr<framegen::final_output::Provider> _finalOutputProvider;
  public:
    // Observation only. Caller already holds the Present execution guard.
    dlssg::options::ProviderOwner PacingOwner() const { return CurrentProviderOwner(); }
    // Minted only alongside accepted guides. The snapshot is copied once from
    // that source; SDK/provider counters never replace its Evaluate ordinal.
    class UpscalerColourSource final
    {
        friend class DLSSG_Dx12;
        const dlssg::colour::Source key;
        const dlssg::InputOwner owner;
        const GuideDiagnostics::Snapshot snapshot;
        const D3D12_RESOURCE_DESC outputDescription;
        const uintptr_t list;
        const bool bridge;
        const std::optional<source_colour::Receipt> sourceNr;
        UpscalerColourSource(dlssg::colour::Source k, dlssg::InputOwner o,
            const GuideDiagnostics::Snapshot& s, D3D12_RESOURCE_DESC d, uintptr_t l, bool b,
            std::optional<source_colour::Receipt> nr)
            : key(k), owner(o), snapshot(s), outputDescription(d), list(l), bridge(b), sourceNr(std::move(nr)) {}
      public:
        ~UpscalerColourSource() = default;
        UINT64 Frame() const noexcept { return key.frame; }
        GuideSourceMetadata::Ptr SourceMetadata() const noexcept { return snapshot.rawSource; }
    };
    using UpscalerColourSourcePtr = std::shared_ptr<const UpscalerColourSource>;
    class UpscalerFinalColour final
    {
        friend class DLSSG_Dx12;
        const UpscalerColourSourcePtr source;
        const dlssg::colour::Endpoint endpoint;
        const dlssg::colour::Route route;
        const dlssg::colour::Mutation mutation;
        const UINT backbufferIndex;
        const D3D12_RESOURCE_DESC description;
        // Identity/order only; not a new GPU-completion or pixel certificate.
        const UINT64 nrSubmission, nrFenceValue, copyFenceValue;
        UpscalerFinalColour(UpscalerColourSourcePtr s, dlssg::colour::Endpoint e,
            dlssg::colour::Route r, dlssg::colour::Mutation m, UINT index, D3D12_RESOURCE_DESC desc,
            UINT64 submission, UINT64 fenceValue, UINT64 copyValue)
            : source(std::move(s)), endpoint(e), route(r), mutation(m), backbufferIndex(index), description(desc),
              nrSubmission(submission), nrFenceValue(fenceValue), copyFenceValue(copyValue) {}
      public:
        ~UpscalerFinalColour() = default;
    };
  private:
    inline static std::atomic<UINT64> _providerOwnerSerial{0};
    const UINT64 _providerOwnerGeneration=++_providerOwnerSerial;
    void RememberPresentQueue(IDXGISwapChain* swapchain, ID3D12CommandQueue* queue);
    uint32_t _width = 0;
    uint32_t _height = 0;
    std::optional<bool> _haveHudless = std::nullopt;

    sl::ViewportHandle viewport { 0 };

    ID3D12Fence* dlssgFence[BUFFER_COUNT] = {};
    UINT64 lastOptionFrame = 0;

    // Every own provider option/state call and guide stamp shares this lock. It is acquired
    // before resource locks; no code holding it acquires IFGFeature::Mutex.
    std::recursive_mutex _inputContinuityMutex;
    std::shared_ptr<framegen::DlssgPacingLifetime> _pacingLifetime =
        std::make_shared<framegen::DlssgPacingLifetime>();
    dlssg::InputContinuity<BUFFER_COUNT> _inputContinuity;
    uint64_t _inputOwnerEpoch = 1;
    framegen::input_present::Domain _inputPresentDomain;
    uint64_t _inputBufferEpoch=1;
    ULONGLONG _inputPresentSampleAt=0;
    struct InputPresentObservation
    {
        framegen::input_present::Binding binding;
        Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
        bool refused=false;
    };
    InputPresentObservation PrepareInputPresentObservation(IDXGISwapChain* chain,UINT flags);
    framegen::input_present::Binding CurrentInputPresentBinding(IDXGISwapChain* chain,ID3D12Resource* input);
    sl::Result QueryInputPresentCompletion(framegen::Dx12InputFence& fence,framegen::DlssgStateSample& sample);
    void RecordInputPresentObservation(const InputPresentObservation& observation,
        const framegen::input_present::Result& result,const framegen::DlssgStateSample& sample) noexcept;
    // Successful SDK input tags, never GPU-completion or pixel receipts. Borrowed
    // source pointers are compared as identity only after eOnlyValidNow; do not
    // late-AddRef/dereference them after the producer's recording scope expires.
    struct GuideTag
    {
        dlssg::InputOwner owner {};
        Dx12Resource input {};
        D3D12_RESOURCE_DESC description {};
        UINT64 frame=0, generation=0, nativeSerial=0;
        bool accepted=false, flipped=false;
    } _guideTags[BUFFER_COUNT][2];
    // Passive per-source observations. These never participate in admission or
    // retirement; the retained fence is the actual guide producer's timeline.
    struct GuideObservation
    {
        GuideDiagnostics::Snapshot snapshot;
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        UINT64 value=0,frame=0,sourceTick=0;
        bool submitted=false,completed=false;
    } _guideObservations[BUFFER_COUNT], _guidePendingCompletions[BUFFER_COUNT];
    // Original shared inputs survive recorded/uncertain reads and cache changes.
    // Replaced only after this UI slot passed its real fence and recording Reset.
    Microsoft::WRL::ComPtr<ID3D12Resource> _dx11GuideInputs[BUFFER_COUNT][2];
    bool _dx11GuideBorrowed[BUFFER_COUNT] {};
    UINT64 _dx11GuideSealedFrame[BUFFER_COUNT] {};
    Microsoft::WRL::ComPtr<ID3D12Resource> _dx11PassiveGuideInputs[BUFFER_COUNT][2];
    bool _dx11PassiveGuideBorrowed[BUFFER_COUNT] {};
    struct Dx11GuideSubmission
    {
        UINT64 frame=0,generation=0,value=0;
        ID3D12Fence* fence=nullptr; // identities owned by the provider, not diagnostic observations
        ID3D12CommandQueue* queue=nullptr;
    };
    Dx11GuideSubmission _dx11GuideSubmissions[BUFFER_COUNT] {};
    UpscalerColourSourcePtr _upscalerColourSources[BUFFER_COUNT];
    bool _upscalerColourSucceeded[BUFFER_COUNT]{};
    std::shared_ptr<const UpscalerFinalColour> _upscalerFinalColours[BUFFER_COUNT];
    struct PendingUpscalerHudless
    {
        UpscalerColourSourcePtr source;
        Dx12Resource input{}; // Hudfix retains its real capture allocation.
    } _upscalerPendingHudless[BUFFER_COUNT];
    struct GameHudlessSource {
        UpscalerColourSourcePtr source;
        Microsoft::WRL::ComPtr<ID3D12Resource> resource;
        D3D12_RESOURCE_STATES state=D3D12_RESOURCE_STATE_COMMON;
        bool flip=false;
    } _gameHudlessSources[BUFFER_COUNT];
    Microsoft::WRL::ComPtr<ID3D12Resource> _gameHudlessReads[BUFFER_COUNT];
    UINT64 _gameHudlessReadValues[BUFFER_COUNT]{};
    UpscalerColourSourcePtr _upscalerHudlessCapture;
    const Dx12Resource* _upscalerColourPublication=nullptr;
    UINT64 _upscalerColourSerial=0;
    bool UpscalerColourCurrent(const UpscalerColourSourcePtr& source) const;
    UINT64 _guideUiTagFrame[BUFFER_COUNT]{}, _guideUiTagGeneration[BUFFER_COUNT]{};
    dlssg::InputOwner _guideObservationOwner{};
    uint64_t _guideObservationConfiguration=0, _guideObservationFeature=0;
    void PublishGuideObservation(int slot, GuideDiagnostics::Stage stage, const char* reason) noexcept;
    void PollGuideObservations() noexcept;
    void ObserveGuideSubmission(UINT slot, ID3D12Fence* fence, UINT64 value) noexcept;
    dlssg::passive_guide::SlotReceipt _passiveGuideReceipts[BUFFER_COUNT] {};
    struct PassivePreviewSide
    {
        ID3D12Resource* resource = nullptr;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        GuideDiagnostics::Rect rect {};
    };
    PassivePreviewSide _passivePreviewSides[BUFFER_COUNT][2] {};
    uint64_t _passiveGuideScopeSerial = 0;
    dlssg::passive_guide::OwnerKey CurrentPassiveGuideOwner() const;
    bool WantsPassiveGuideToken(int slot, FG_ResourceType type) const noexcept;
    void RecordPassiveGuideTag(int slot, bool isDepth, const dlssg::passive_guide::OwnerKey& owner,
        UINT64 sourceFrame, UINT64 sourceGeneration, ID3D12GraphicsCommandList* cmdList, uint32_t token,
        const GuideDiagnostics::Resource& resource, ID3D12Resource* taggedResource,
        D3D12_RESOURCE_STATES taggedState, bool regionValid,
        const framegen::GuideOrientation& orientation, bool flipped) noexcept;
    void ObservePassiveGuideConstantsAccepted(UINT slot, UINT64 frame, UINT64 sourceGeneration,
        const sl::Constants& constData) noexcept;
    void ObservePassiveGuideSubmission(UINT slot, ID3D12Fence* fence, UINT64 value) noexcept;
    void ObservePassiveGuideTeardownSubmission(UINT slot, ID3D12CommandQueue* drainQueue,
        ID3D12Fence* fence, UINT64 value) noexcept;
    void CapturePassiveAcceptedGuides(UINT slot) noexcept;
    void CapturePassivePresentColour(UINT slot) noexcept;
    void RequestGuideHooks();
    void ResetCompletedGuideRecordings() noexcept;
    void RecordDx11GuideSubmission(UINT slot) noexcept;
    bool _guideHooksRequested=false;
    bool TryOpenGuidePreviewRecording(UINT slot) noexcept;
    void CaptureAcceptedGuides(UINT slot) noexcept;
    // Real per-provider/slot scale owners, released only after the existing
    // host drain plus SDK free, or deliberately retained by terminal quarantine.
    std::unique_ptr<DS_Dx12> _guideDepthScale[BUFFER_COUNT];
    std::unique_ptr<RF_Dx12> _guideFlip[BUFFER_COUNT][2];
    struct GuidePublication {const Dx12Resource* resource;framegen::GuideOrientation orientation;};
    const GuidePublication* _upscalerGuidePublication=nullptr; // Exact stack publication, never retained.
    bool FlipOwnedUpscalerGuide(Dx12Resource* input,const framegen::GuideOrientation& orientation);
    bool _guideContractOwned=false; // Sticky across route changes until actual drain/free.
    // StarRail only: actual successful swapchain creation queue, not a mutable
    // input queue inferred later. Used only for existing optional conversions.
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> _starRailGuidePresentQueue;
    uintptr_t _starRailGuideSwapchain=0;
    bool _starRailGuideQueueCurrent=false;
    bool OwnsDepthContract() const;
    bool GuideTagsCurrent(int slot, UINT64 frame);
    bool RefuseDepthContract(const char* stage, bool publicationStarted = true);
    // Rejection of a source is not GPU failure or physical resource retirement.
    bool _depthSourceRejected=false, _depthSourceGap=false;
    dlssg::zzz::GapOffProof _nativeGapOffProof;
    bool NativeGuideGapSafe();
    struct NativeGuideUse
    {
        Microsoft::WRL::ComPtr<ID3D12CommandList> list, nativeList;
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        Microsoft::WRL::ComPtr<ID3D12Resource> depth, motion, output;
        dlssg::NativeSource source {};
        std::shared_ptr<dlssg::zzz::Receipt> frameScope;
        dlssg::InputOwner owner {};
        FG_Constants settings {};
        sl::Constants constants {};
        // Mutable GPU state belongs to this producer recording, never to the
        // four presentation slots. Reuse requires its own Reset and fence.
        std::unique_ptr<DS_Dx12> depthScale;
        std::unique_ptr<RF_Dx12> flip[2];
        Microsoft::WRL::ComPtr<ID3D12Resource> copies[2];
        std::shared_ptr<NativeGuideUse> quarantineSelf; // Intentional process-lifetime cycle only on failed drain.
        UINT64 value=0, execution=0;
        bool closed=false, submitted=false, executing=false, signalled=false, srSucceeded=false, ordered=false;
        bool dispatched=false, presented=false;
    };
    std::vector<std::shared_ptr<NativeGuideUse>> _nativeGuideRecordings;
    NativeGuideUse* _nativeGuideFrames[BUFFER_COUNT] {}; // Borrowed exact-frame identities only.
    dlssg::NativeGuideListInterest _nativeGuideListInterest;
    std::atomic<bool> _nativeGuideTracking{false};
    bool _nativeGuideFailed=false;
    UINT64 _nativeGuideSubmissions=0, _nativeGuideSerial=0, _nativeGuideExecution=0;
    dlssg::NativeSource _nativeGuideDispatch {};
    bool BuildGuideConstants(int slot, sl::Constants& constants, bool includeCamera);
    void EvaluateStateLocked(ID3D12Device* device, FG_Constants& fgConstants);
    bool NativeGuideRetired(const NativeGuideUse& use) const;
    std::shared_ptr<NativeGuideUse> AcquireNativeGuideRecording();
    void ClearNativeGuideFrame(UINT slot);
    dlssg::NativeSource NativeGuideFrameSource(UINT slot) const;
    bool NativeGuidesRetired() const;
    bool OrderNativeGuides(UINT slot);
    std::shared_ptr<NativeGuideUse> FindNativeGuideSource(const dlssg::NativeSource& source);
    bool NativeGuideSourceCurrent(const dlssg::NativeSource& source);
    bool NativeGuideToken(const dlssg::NativeSource& source, sl::FrameToken*& token);
    UINT64 _depthContractCalls=0, _depthContractLogTick=0;
    unsigned _depthContractRows=0;
    const char* _depthContractStage=nullptr;
    sl::DLSSGOptions _lastRunningOptions {};
    dlssg::InputOwner _runningInputOwner {};
    bool _haveRunningOptions = false;
    // Shared by every self-owned input path. Reuse only known, unchanged options;
    // frame admission, guide ownership and GPU retirement stay in their adapters.
    dlssg::options::ConfigurationState _dispatchOptions;
    dlssg::options::Acknowledgement<sl::DLSSGOptions> _dlssgOptionsAck;
    dlssg::options::Acknowledgement<sl::ReflexOptions> _reflexOptionsAck;
    dlssg::options::GenerationState _generationState;
    dlssg::options::ProviderOwner _runtimeObservedOwner {};
    uint64_t _runtimeRateFloorNs = 0;
    struct OptionsCounts
    {
        UINT64 attempts=0, submitted=0, reused=0, failed=0, forced=0;
        UINT64 keepalive=0, scopeChanged=0, payloadChanged=0, invalidated=0, uncacheable=0;
    } _dispatchOptionsCounts[2];
    UINT64 _providerOptionsLifecycle=1, _optionsTelemetryCalls=0;
    bool _providerStateQueryActive=false, _dispatchActive=false;
    dlssg::options::ProviderOwner CurrentProviderOwner() const;
    dlssg::options::Scope CurrentDispatchScope(int index) const;
    void InvalidateDispatchOptions();
    void InvalidateDlssgOptions();
    void InvalidateProviderCapabilities();
    sl::Result QueryProviderState(sl::DLSSGState& state,
        framegen::DlssgStateQueryReason reason=framegen::DlssgStateQueryReason::Provider);
    void RefreshProviderCapabilities();
    template<typename Options, typename Submit>
    dlssg::options::Submission SetDispatchOptions(dlssg::options::Acknowledgement<Options>& cache,
        const dlssg::options::Scope& scope, int index, const Options& options,
        UINT64 sourceFrame, bool force, Submit&& submit);
    template<typename Options, typename Submit>
    dlssg::options::Submission SetReleaseOptions(const Options& options, Submit&& submit);
    // SDK Reflex mode ownership is independent of logical FG and GPU retirement.
    // Running includes an attempted enable: a rejected call leaves SDK state unknown.
    enum class ReflexOwnership { None, Running, ReleasePending };
    ReflexOwnership _reflexOwnership = ReflexOwnership::None;
    bool _reflexOffReported = false;
    void RetryReflexOff(); // Caller holds the existing continuity lock.
    bool _deactivationRequested = false, _unretainedOffPending = false;
    dlssg::options::ProviderOwner _deactivationOwner {};
    UINT64 _preDeactivationInputEpoch = 0;
    UINT64 _deactivationInputEpoch = 0;
    void RetryUnretainedProviderOff();
    bool _managedRetained = false;
    bool _continuityOwner = false;
    bool _ownerChanging = false;
    bool _hookRetiring = false, _hookHostFreed = false, _hookRetirementActive = false;
    bool _hookRetired = false;
    UINT64 _hookRetiredEpoch = 0;
    // Identity only; no borrowed execution lock or swapchain reference crosses hook retries.
    FGHookRetirementRequest _hookRetirementBinding {};
    bool ReleaseObjectsChecked();
    bool _teardownPending = false;
    bool _teardownOffAccepted = false;
    bool _teardownQuarantined = false;
    // R865: admission stays closed until host completion and SDK release.
    // Recursive callbacks cannot start another drain or lifecycle transition.
    bool _teardownCompleting = false;
    // Sticky at real publication, even for flipped/copied inputs: an output pin
    // is not an immutable input/reader lease. Cleared only by successful drain/free.
    bool _teardownBorrowedInputs = false;
    struct TeardownDrain
    {
        enum class Phase { Idle, Submitting, Polling, HostComplete };
        Phase phase = Phase::Idle;
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        IDXGISwapChain* swapchain = nullptr; // Identity; caller/F5 pin owns it, never a new self-pin.
        UINT64 value = 0;
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> resources;
        // Terminal quarantine only. No provider pointer or callback survives.
    };
    // Allocate before submission so terminal quarantine can detach the complete
    // owner graph without allocating or retaining a destroyed provider object.
    std::unique_ptr<TeardownDrain> _teardownDrain = std::make_unique<TeardownDrain>();
    bool WaitForTeardownTarget();
    bool CompletePendingTeardownForTermination();
    // Close failed before Execute; retain the slot until the existing host drain.
    bool _uiCloseFailed[BUFFER_COUNT] {};
    bool _scCloseFailed[BUFFER_COUNT] {};
    // F6-owned SC work only. These references belong to the exact recording /
    // submission, independently of mutable game queue and frame-resource maps.
    struct SCWork
    {
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        Microsoft::WRL::ComPtr<ID3D12Resource> backbuffer, ui, hudless;
        IDXGISwapChain* swapchain = nullptr;
        bool submitted = false, signalled = false, poisoned = false;
    } _scWork[BUFFER_COUNT];
    bool _requireZzzSCOwner = false; // Sticky: a route change cannot bypass the ZZZ owner gate.
    bool _scFailed = false;
    // Only the last GetSCCommandList's verified pending fence may defer optional SC.
    bool _scBusy = false;
    bool _scSubmitReported = false, _scReuseReported = false, _scFailureReported = false;
    UINT64 _scFenceValue = 0; // Never rewind while the existing SC fence survives.
    bool IsZzzSCOwner() const;
    bool HasSCWork() const;
    bool PollSCWork(bool* busy = nullptr);
    bool SubmitSCWork(UINT index);
    bool FailSCWork(UINT index, const char* stage, HRESULT result);
    // Admission is under the existing Inputs guard, before StartNewFrame can
    // clear a slot. UI completion is not SDK/generated-frame reader completion.
    bool _starRailUiBusy = false, _starRailUiGap = false;
    // Source pause, SDK suppression and final GPU retirement are independent.
    // Protected by continuity. No cached token/resource gets a new lifetime.
    bool _starRailRuntimeOwner = false, _starRailGapOffAccepted = false;
    uint64_t _starRailBackendRevision = 0;
    std::weak_ptr<const uint64_t> _exposureRebuild;
    struct StarRailRecovery
    {
        bool active = false, offRetried = false, resumeAttempted = false;
        UINT64 warningFrame = 0, warningGeneration = 0;
        UINT64 lastPresented = 0, presentedGeneration = 0;
        unsigned sourcePresents = 0;
        dlssg::recovery::Trace trace;
    } _starRailRecovery;
    void ReportStarRailRecovery(dlssg::recovery::Step step, int sdkResult = -1, int64_t presentResult = -1);
    bool _starRailGapSuppressing = false; // Prevent reentrant On during the Off/null-tag transaction.
    bool _starRailDispatchPending = false;
    UINT64 _starRailDispatchFrame = 0, _starRailDispatchGeneration = 0;
    // Issued only by the actual guarded source callback, never a Reflex/SDK marker.
    UINT64 _starRailRecordingFrame = 0, _starRailRecordingGeneration = 0;
    dlssg::InputOwner _starRailDispatchOwner {};
    bool IsStarRailContinuousOwner() const;
    bool IsStarRailF5DsOwner() const;
    bool ForceStarRailFgResident() const;
    int SelectStarRailF5DsFrame(UINT64& frame);
    // SDK callback cannot take the source lock while Present waits on that SDK.
    // Adopt this real observed ID only at the next guarded source entry.
    std::atomic<UINT64> _starRailF5DsMarker { UINT64_MAX };
    bool PresentStarRailInputGap();
    bool SuppressStarRailGapForPresent();
    // Continuity-owned failure survives Deactivate and route changes until a safe drain.
    bool _starRailUiFailed = false;
    bool IsStarRailUiOwner() const;
    void AdmitStarRailUiFrame();
    void FailStarRailUiFrame();
    bool WaitForStarRailF5DsUIAllocator(UINT index);
    bool WaitForUIAllocator(UINT index) override final;
    bool SubmitUICommandList(UINT index) override final;
    unsigned _inputRecordingDepth = 0;
    unsigned _presentExecutionDepth = 0;
    ID3D12Fence* _teardownFence = nullptr;
    HANDLE _teardownEvent = nullptr;
    UINT64 _teardownFenceValue = 0;
    bool DisableRetainedProvider();
    void QuarantineFailedTeardown();
    bool CanRetainForInputGap() const;
    dlssg::InputOwner CurrentInputOwner() const;
    bool SuspendForInputGap();
    bool Dispatch();

  protected:
    void ReleaseObjects() override final;
    void CreateObjects(ID3D12Device* InDevice) override final;

  public:
    // IFGFeature
    const char* Name() override final { return "DLSSG"; };
    feature_version Version() override final;
    HWND Hwnd() override final;

    // IFGFeature_Dx12
    bool CreateSwapchain(IDXGIFactory* factory, ID3D12CommandQueue* cmdQueue, DXGI_SWAP_CHAIN_DESC* desc,
                         IDXGISwapChain** swapChain, bool readyToRelease) override final;
    bool CreateSwapchain1(IDXGIFactory* factory, ID3D12CommandQueue* cmdQueue, HWND hwnd, DXGI_SWAP_CHAIN_DESC1* desc,
                          DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc, IDXGISwapChain1** swapChain,
                          bool readyToRelease) override final;

    bool ReleaseSwapchain(HWND hwnd) override final;
    FGHookRetirementReceipt RetireSwapchainForHook(const FGHookRetirementRequest&) override final;

    void CreateContext(ID3D12Device* device, FG_Constants& fgConstants) override final;
    UINT64 StartNewFrame() override final;
    // Reflex markers still forward; this provider owns permission to change its clock.
    void SetFrameCountFromReflex(UINT64 frameId);
    void ObserveStarRailF5DsMarker(UINT64 frameId) noexcept
    {
        _starRailF5DsMarker.store(frameId, std::memory_order_release);
    }
    void Activate() override final;
    void Deactivate() override final;
    void DestroyFGContext() override final;
    bool Shutdown() override final;

    void EvaluateState(ID3D12Device* device, FG_Constants& fgConstants) override final;
    // Queue explicit user re-enable for the normal FG state boundary. Only
    // its warm-up delay is removed; teardown and fresh-input gates remain.
    // CPU refusal classification, never a resource-retirement or budget receipt.

    bool Present() override final;
    // Sample the real SDK boundary, outside its CPU timer and before teardown.
    // Same-queue behavior remains; a sample grants no production reuse/retirement.
    template<class Present>
    HRESULT ObserveInputPresent(IDXGISwapChain* chain,UINT flags,framegen::input_present::Api api,Present&& present)
    {
        struct ErrorBoundary {DWORD error=GetLastError();~ErrorBoundary(){SetLastError(error);}} boundary;
        const auto forward=[&]() -> HRESULT {
            try
            {
                const auto result=std::forward<Present>(present)();
                boundary.error=GetLastError();
                return result;
            }
            catch (...) {boundary.error=GetLastError();throw;}
        };
        {
            auto observation=PrepareInputPresentObservation(chain,flags);
            SetLastError(boundary.error);
            if (observation.refused) return DXGI_ERROR_WAS_STILL_DRAWING;
            if (!observation.buffer)
            {
                return forward();
            }
            framegen::DlssgStateSample sample;
            // Detect reentry throughout Present+query. Only the actual SDK
            // Present phase can consume the one opposite-entry forwarding ticket.
            framegen::input_present::Forwarding forwarding(_inputPresentDomain,observation.binding.chain,api);
            const auto invokeRaw=[&]() -> HRESULT {
                auto phase=forwarding.EnterPresent();
                return forward();
            };
            auto result=framegen::input_present::Invoke(_inputPresentDomain,observation.binding,observation.buffer.Get(),
                invokeRaw,
                [&]{return CurrentInputPresentBinding(chain,observation.buffer.Get());},
                [&](auto& fence,auto& queried) {
                    const auto status=QueryInputPresentCompletion(fence,queried);
                    sample=queried;
                    return status;
                });
            if (!result.forwarded)
            {
                // Sampling preflight cannot swallow the caller's real Present.
                // It produced no receipt, so forward once without a query join.
                SetLastError(boundary.error);
                result.presentResult=invokeRaw();
                result.forwarded=true;
            }
            RecordInputPresentObservation(observation,result,sample);
            return result.presentResult;
        }
    }
    // Called before an actual proxy-buffer rebuild attempt, even if it fails.
    bool BeginInputBufferRebuild();
    ID3D12GraphicsCommandList* GetSCCommandList(int index = -1) override final;
    FGExecutionGuard GuardExecution(FGExecutionScope scope) override final;
    bool CanSubmitInputs() override final;
    std::shared_ptr<framegen::DlssgPacingLifetime> PacingLifetime() override final;
    ID3D12Device* SourceSimulationDevice(UINT64 frame) const;
    enum class StarRailPresent { Proceed, NativeFallback, Failed };
    // Early call chooses independent current-picture NR. Final admission consumes
    // one real Dispatch; the first missing source sends Off+retain.
    // Failed vetoes SDK Present until the existing safe teardown boundary.
    // Final admission returns that successful Dispatch's exact source frame for
    // PresentStart/End/Sleep, never a later FrameCount read after callbacks.
    StarRailPresent PrepareStarRailPresent(bool beforeSdkPresent = false, UINT64* dispatchedFrame = nullptr);
    bool HoldExposureRebuild(const std::shared_ptr<const uint64_t>& revision);
    struct StarRailRecoveryPresent
    {
        dlssg::options::ProviderOwner provider;
        dlssg::InputOwner input;
        UINT64 frame = 0, generation = 0;
        bool base = false;
    };
    StarRailRecoveryPresent CaptureStarRailRecoveryPresent(IDXGISwapChain* chain, UINT flags,
        bool base, UINT64 dispatchedFrame);
    void CompleteStarRailRecoveryPresent(const StarRailRecoveryPresent& present, HRESULT result);
    // Caller holds the existing Present execution guard.
    bool UsesStarRailF5DsScheduling() const { return IsStarRailF5DsOwner(); }
    bool CompletePendingTeardown() override final;
    bool ReflexReleasedForNativePacing();
    // Hook retries may finish an EXISTING drain before advisory COM ref probes.
    // Does not request teardown of an otherwise active provider.
    FGHookRetirementResult CompletePendingTeardownForHook(bool terminal);
    bool PrepareForSwapchainChange(bool terminal = false) override final;
    bool CompletePendingSwapchainResize(IDXGISwapChain* chain) override final;

    // Called only after same-present ticket/depth/MV/final-color authentication.
    // Ordinary selected-SR guides. Genshin cannot enter this API; its sealed
    // FinishedPicture/Present transaction remains the only guide authority.
    bool OwnsUpscalerDepthContract() const;
    bool OwnsNativeZzzSource() const;
    uint32_t NativeZzzViewport() const { return static_cast<uint32_t>(viewport); }
    void ObservePresentReturned(IDXGISwapChain* chain, UINT flags, HRESULT result) override final;
    FGExecutionGuard BeginNativeUpscalerInputs(ID3D12Device* device, FG_Constants& fgConstants);
    bool NativeGuidePresentToken(sl::FrameToken*& token, dlssg::NativeSource& source);
    dlssg::NativeSource DispatchedNativeGuideSource();
    bool BeginNativeGuidePresent(const dlssg::NativeSource& source);
    bool NativeGuideBasePresentSafe();
    bool PrepareNativeGuideGapPresent();
    // The selected caller supplies the actual feature; global currentFeature
    // can use another base address or change during nested backend calls.
    enum class GuideTransport { NativeDx12, SharedDx11 };
    bool SetUpscalerGuidePair(IFeature* selectedFeature, ID3D12GraphicsCommandList* list,
        const NVSDK_NGX_Parameter* parameters,
        ID3D12Resource* depth, ID3D12Resource* motion, UINT width, UINT height, UINT mvWidth, UINT mvHeight,
        D3D12_RESOURCE_STATES depthState, D3D12_RESOURCE_STATES motionState,
        uintptr_t evaluatedOutput=0, std::optional<source_colour::Receipt> sourceNr = std::nullopt,
        GuideTransport transport=GuideTransport::NativeDx12);
    // Called in the same Inputs guard after the actual shared-cache pair.
    bool SealDx11GuideInputs(bool tagsAccepted, ID3D12CommandQueue* sourceQueue);
    void MarkPassiveDx11GuideBorrow(UINT slot, ID3D12Resource* depth, ID3D12Resource* motion) noexcept;
    bool SealPassiveDx11GuideInputs(ID3D12CommandQueue* sourceQueue);
    UpscalerColourSourcePtr CurrentUpscalerColourSource();
    static bool AllowsHudless();
    void StageGameHudless(const UpscalerColourSourcePtr& source, ID3D12Resource* resource,
        D3D12_RESOURCE_STATES state, bool flip);
    bool CaptureGameHudless(const UpscalerColourSourcePtr& source, ID3D12GraphicsCommandList* list,
        ID3D12Resource* resource, D3D12_RESOURCE_STATES state, bool flip);
    void CaptureUpscalerHudless(const UpscalerColourSourcePtr& source,
        ID3D12GraphicsCommandList* list, ID3D12Resource* output, D3D12_RESOURCE_STATES state);
    // Called on the real source Present stack after the actual NR endpoint.
    // The DX11 route additionally supplies the exact successful interop copy.
    void JoinUpscalerFinalColour(const UpscalerColourSourcePtr& source, IDXGISwapChain* swapchain,
        ID3D12CommandQueue* queue, const DlssNr::FinishedPictureOutcome& outcome,
        ID3D12Resource* copiedColour=nullptr, ID3D12Fence* copyFence=nullptr, UINT64 copyValue=0);
    void RejectUpscalerGuideSource(const char* stage);
    // Called inside the existing Inputs guard with the actual Evaluate/cache
    // ordinal. The provider/SDK ordinal is stored separately, never relabelled.
    void ObserveUpscalerGuideSource(IFeature* feature, const NVSDK_NGX_Parameter* parameters,
        UINT64 sourceFrame, const GuideDiagnostics::Resource& colour = {},
        std::shared_ptr<const GuideSourceMetadata::Descriptor> rawSource = {});
    uint64_t BeginPassiveUpscalerGuideObservation(IFeature* feature, const NVSDK_NGX_Parameter* parameters,
        UINT64 sourceFrame, ID3D12GraphicsCommandList* cmdList) noexcept;
    void EndPassiveUpscalerGuideObservation(uint64_t scopeSerial, int slot) noexcept;
    // Existing native Execute/Reset hooks only; no alternate producer or queue.
    bool TracksNativeGuides() const noexcept { return _nativeGuideTracking.load(std::memory_order_acquire); }
    UINT64 NativeGuidesSubmitting(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists);
    void NativeGuidesSubmitted(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
                              UINT64 execution);
    void NativeGuidesReset(ID3D12CommandList* list);
    dlssg::NativeSource NativeGuideSource(ID3D12CommandList* list);
    void CompleteNativeGuideSource(ID3D12CommandList* list, const dlssg::NativeSource& source,
        ID3D12Resource* output, bool succeeded);
    bool SetResource(Dx12Resource* inputResource) override final;
    void SetCommandQueue(FG_ResourceType type, ID3D12CommandQueue* queue) override final;

    void* FrameGenerationContext() override final;
    void* SwapchainContext() override final;

    static DLSSG_Dx12* Create();
    DLSSG_Dx12();

    ~DLSSG_Dx12();

    // Inherited via IFGFeature_Dx12
    bool SetInterpolatedFrameCount(UINT interpolatedFrameCount) override;
};
