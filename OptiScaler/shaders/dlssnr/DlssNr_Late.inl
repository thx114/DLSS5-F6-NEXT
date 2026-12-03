// Included inside namespace DlssNr. All entry points share g_nrMutex.
// The private helper must declare its integration dependencies at global scope.
} // namespace DlssNr (resumed below)
#include <runtime/ComIdentity.h>
#include <native/NrConsumerFilter.h>
#include <runtime/NrResident.h>
#include <runtime/F6InputPolicy.h>
#include <runtime/SourcePresent.h>
namespace DlssNr
{
namespace Late
{
using Microsoft::WRL::ComPtr;
struct Slot
{
    ComPtr<ID3D12Resource> depth, motion, linear, encoded, residual, zeroMotionUpload;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    native::nrfilter::PresentTransaction nrFilter; // no source/backbuffer retained across calls
    native::nrfilter::depth::Region filterDepthRegion; // actual depth fields, independent of motion/jitter knownness
    ComPtr<ID3D12CommandQueue> producerQueue; // real queue that signals `ready`; held so its identity stays valid
    ID3D12CommandList* producer = nullptr; // identity only; never dereferenced
    DlssNrFrameInfo frame {};
    // Ordinary ZZZ receipt metadata is independent of Present and model epochs.
    uint64_t zzzAttempt = 0, zzzOrdinal = 0;
    UpscaleSource zzzSource {};
    ComPtr<ID3D12Resource> zzzOutput;
    ComPtr<ID3D12CommandList> zzzProducer;
    DlssNrGpuLifetime::Use guideCopy;
    uint64_t ready = 0, done = 0, serial = 0, nativeCaptureAttempt = 0, sourceEpoch = 0;
    uintptr_t bridgeHistoryOwner = 0; // history owner at capture; identity only
    uintptr_t backBufferIdentity = 0; // bound by this private recording; identity only, never dereferenced
    bool pending = false, submitted = false, residualOnly = false, sceneLinear = true;
    bool dx11Bridge = false, bridgeOutputHandoff = false, quarantined = false;
};
std::array<Slot, 4> slots;
DlssNrGpuLifetime::Registry guideCopies;
// Separate from capture slots: no stale capture content or producer fence is borrowed.
std::array<Slot, 4> freshColorSlots;
FramePipeline::NrResident::Recovery residentRecovery;
struct NativeSizing
{
    bool valid = false;
    DlssNrFrameInfo frame {}; // sizing/encoding scalars only; no game resource pointers
    D3D12_RESOURCE_DESC motion {};
    uintptr_t owner = 0;
    DXGI_FORMAT colorFormat = DXGI_FORMAT_UNKNOWN;
};
NativeSizing nativeSizing;
bool freshColorActive = false;
ComPtr<ID3D12Device> device;
uint64_t serial = 0, lateCaptureAttempt = 0, successes = 0, stillRendering = 0;
uint64_t sourceDiagnosticGeneration = 1; // passive calibration isolation across same-size resize attempts
uint64_t nativeCaptureAttempt = 0, nativeCaptureAttemptEpoch = 0;
bool loggedCrossQueue = false;
inline constexpr const char* pausedForGameFg = "Paused while the game's own frame generation is on.";

FinishedPictureOutcome finishedPictureOutcome{};
uint64_t finishedPictureEndpointSerial=0;

// Native DLSS-G consumes the finished picture before Present. That evaluate owns
// the status and history while mode 1 is active; Present must not cancel it.
inline bool ComposeOnGameFg()
{
    const Config& cfg = *Config::Instance();
    return cfg.DlssNrEnabled.value_or_default() && cfg.DlssNrFinishedPicture.value_or_default() &&
           !cfg.DlssNrRunBeforeSr.value_or_default() && !cfg.DlssNrDeferredDlss.value_or_default();
}
std::string status = "Waiting for a finished picture.";
bool reset = true;
std::atomic<bool> tracking { false };

void Say(const char* message)
{
    if (status != message)
    {
        status = message;
        LOG_INFO("DLSS-NR finished picture: {}", message);
    }
}

bool Finished(const Slot& slot)
{
    if (!slot.nrFilter.DepthSourceFinished()) return false;
    if (!slot.fence) return true;
    const auto completed = slot.fence->GetCompletedValue();
    return completed != UINT64_MAX && completed >= slot.done;
}

void CollectOutputIdentity(Slot& slot)
{
    if (slot.zzzOutput && !slot.pending && !slot.quarantined && Finished(slot) &&
        (!slot.guideCopy || slot.guideCopy->Complete()))
        slot.zzzOutput.Reset();
}

// One final-colour history, shared across capture slots. Never sample NR-modified colour.
std::unique_ptr<OpticalFlowDx12> pictureFlow;
std::unique_ptr<TrustMaskDx12> pictureTrust;
ComPtr<ID3D12CommandQueue> pictureQueue;
// Allocation identity is separate from the last endpoint: route changes must
// not relabel old flow textures as belonging to a new shape/queue.
ComPtr<ID3D12CommandQueue> pictureFlowQueue;
D3D12_RESOURCE_DESC pictureFlowDesc {};
bool pictureFlowFinishedVariant = false;
uint64_t pictureFlowSourceEpoch = 0;
uintptr_t pictureFlowOwner = 0;
uint32_t pictureFlowEncoding = 0;
struct PictureCompletion
{
    ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;
    uint64_t debugSource = 0, debugOwner = 0, debugConfiguration = 0;
    ID3D12CommandList* debugList = nullptr;
    mutable bool debugFenceObserved = false;
};
std::array<PictureCompletion, PresentFb16::Pass::RecordingCount> pictureCompletion;
uint64_t pictureSequence = 0;
UINT64 pictureWidth = 0;
UINT pictureHeight = 0;
DXGI_FORMAT pictureFormat = DXGI_FORMAT_UNKNOWN;
bool pictureQuarantined = false;
uint64_t bridgePresentSequence = 0, pictureLastBridgePresent = 0;
uintptr_t pictureOwner = 0; // identity only; never retain or dereference a swapchain
DlssNrPresentSubmission::Clock bridgeSubmission;

// A committed StarRail final-picture endpoint covers older capture recordings too.
// Serial AND source epoch must agree: a future/raced epoch is never retired as covered.
// This is metadata only; pending GPU resources retain their original fences.
struct BridgeCoverage
{
    bool valid = false;
    uint64_t serial = 0, epoch = 0;
    uintptr_t owner = 0;
    unsigned width = 0, height = 0;
};
BridgeCoverage bridgeCoverage;
uint64_t coveredRetireEvents = 0, uncoveredRetireEvents = 0, explicitResetEvents = 0, endpointGapEvents = 0;

void TraceResetReason(const char* reason, uint64_t& count, const Slot& slot)
{
    ++count;
    if (count <= 3 || count % 120 == 0)
        LOG_INFO("DLSS-NR Late reason={} count={} captureSerial={} sourceEpoch={} captureOwner={:X} coveredSerial={} coveredEpoch={} coveredOwner={:X}",
                 reason, count, slot.serial, slot.sourceEpoch, slot.bridgeHistoryOwner,
                 bridgeCoverage.serial, bridgeCoverage.epoch, bridgeCoverage.owner);
}

bool CoveredBySuccessfulBridge(const Slot& slot, uint64_t now, uintptr_t owner)
{
    return bridgeCoverage.valid && owner && owner == bridgeCoverage.owner && slot.bridgeHistoryOwner == owner &&
           slot.dx11Bridge && !slot.residualOnly &&
           now >= bridgeCoverage.epoch && slot.serial <= bridgeCoverage.serial &&
           slot.sourceEpoch <= bridgeCoverage.epoch &&
           slot.frame.OutputWidth == bridgeCoverage.width && slot.frame.OutputHeight == bridgeCoverage.height;
}

void RetireCapture(Slot& slot, uint64_t now, uintptr_t owner)
{
    if (CoveredBySuccessfulBridge(slot, now, owner))
        TraceResetReason("covered-capture-retired", coveredRetireEvents, slot);
    else
    {
        TraceResetReason("capture-discard-needs-reset", uncoveredRetireEvents, slot);
        reset = true;
    }
    slot.pending = false;
    CollectOutputIdentity(slot);
}

void CommitBridgeCoverage(const Slot& slot, bool persistentBridge, bool ran, bool pictureUpdated, uintptr_t owner)
{
    if (!persistentBridge) return;
    bridgeCoverage = {};
    if (ran && pictureUpdated && owner)
        bridgeCoverage = { true, slot.serial, slot.sourceEpoch, owner,
                           slot.frame.OutputWidth, slot.frame.OutputHeight };
}

bool IsStarRailProcess()
{
    static const bool starRail = [] {
        wchar_t path[32768] {};
        const auto size = GetModuleFileNameW(nullptr, path, (DWORD) std::size(path));
        if (!size || size >= std::size(path)) return false;
        const auto* name = wcsrchr(path, L'\\');
        return _wcsicmp(name ? name + 1 : path, L"StarRail.exe") == 0;
    }();
    return starRail;
}

bool ForceNRResident()
{
    const auto& cfg = *Config::Instance();
    return FramePipeline::NrResident::Requested(IsStarRailProcess(), cfg.StarRailForceNRResident.ObservedValue(),
        cfg.DlssNrEnabled.ObservedValue(), native::OpticalFgNrEnabled()) &&
        FramePipeline::NrResident::PlacementSupported(cfg.DlssNrFinishedPicture.ObservedValue(),
            cfg.DlssNrRunBeforeSr.ObservedValue(), cfg.DlssNrDeferredDlss.ObservedValue());
}

bool IsZzzProcess()
{
    static const bool zzz = [] {
        wchar_t path[32768] {};
        const auto size = GetModuleFileNameW(nullptr, path, (DWORD) std::size(path));
        if (!size || size >= std::size(path)) return false;
        const auto* name = wcsrchr(path, L'\\');
        return _wcsicmp(name ? name + 1 : path, L"ZenlessZoneZero.exe") == 0;
    }();
    return zzz;
}

bool NativeDisplayReceiptSelected()
{
    return IsZzzProcess() ||
        (ZzzFinishedResidual::SelectedRoute() == ZzzFinishedResidual::Route::NativeDx12 &&
         Config::Instance()->DlssNrReconstruction.value_or_default());
}

// CPU admission only: source callbacks are not GPU completions or loading-screen signals.
// All state below is protected by g_nrMutex, including source and endpoint calls.
struct ZzzPreparation
{
    static constexpr unsigned stableSourceCallbacks = 30;
    UpscaleSource source {};
    uintptr_t endpoint = 0, queue = 0;
    unsigned renderWidth = 0, renderHeight = 0, samples = 0;
    D3D12_RESOURCE_DESC output {}, motion {}, depth {}, target {};
    bool sourceKnown = false, endpointKnown = false, rayReconstruction = false;

    static bool SameShape(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b)
    {
        return a.Dimension == b.Dimension && a.Width == b.Width && a.Height == b.Height &&
               a.DepthOrArraySize == b.DepthOrArraySize && a.MipLevels == b.MipLevels &&
               a.Format == b.Format && a.SampleDesc.Count == b.SampleDesc.Count &&
               a.SampleDesc.Quality == b.SampleDesc.Quality && a.Layout == b.Layout && a.Flags == b.Flags;
    }

    void Restart() { samples = 0; }

    bool Observe(NVSDK_NGX_Parameter* params, ID3D12Resource* color, ID3D12Resource* vectors,
                 ID3D12Resource* guide, bool rr, UpscaleSource currentSource)
    {
        const bool knownSource = currentSource.ngxHandle != 0 ||
            (currentSource.virtualContext && currentSource.virtualGeneration != 0);
        if (!params || !color || !knownSource)
        {
            sourceKnown = false;
            Restart();
            return false;
        }
        const auto colorDesc = color->GetDesc();
        const auto motionDesc = vectors ? vectors->GetDesc() : D3D12_RESOURCE_DESC {};
        const auto depthDesc = guide ? guide->GetDesc() : D3D12_RESOURCE_DESC {};
        if (!colorDesc.Width || !colorDesc.Height ||
            colorDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || colorDesc.SampleDesc.Count != 1)
        {
            sourceKnown = false;
            Restart();
            return false;
        }
        unsigned width = 0, height = 0, gameReset = 0;
        params->Get(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, &width);
        params->Get(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, &height);
        params->Get(NVSDK_NGX_Parameter_Reset, &gameReset);
        if (!sourceKnown || source != currentSource ||
            renderWidth != width || renderHeight != height || rayReconstruction != rr ||
            !SameShape(output, colorDesc) || !SameShape(motion, motionDesc) || !SameShape(depth, depthDesc))
        {
            source = currentSource;
            output = colorDesc; motion = motionDesc; depth = depthDesc;
            renderWidth = width; renderHeight = height; rayReconstruction = rr;
            sourceKnown = true;
            Restart();
        }
        if (gameReset)
        {
            Restart();
            return false;
        }
        // Count real source calls under the NR lock. Physical/generated Presents
        // cannot increment this counter; no global Present clock or GPU fence is a source ordinal.
        if (samples < stableSourceCallbacks) ++samples;
        return samples >= stableSourceCallbacks;
    }

    bool AtEndpoint(uintptr_t owner, ID3D12CommandQueue* presentQueue, const D3D12_RESOURCE_DESC& desc)
    {
        const auto currentQueue = reinterpret_cast<uintptr_t>(presentQueue);
        if (!endpointKnown || endpoint != owner || queue != currentQueue || !SameShape(target, desc))
        {
            // Initial binding consumes the observed source window. A changed
            // real endpoint/queue restarts only CPU admission, never GPU ownership.
            if (endpointKnown) Restart();
            endpoint = owner; queue = currentQueue; target = desc;
            endpointKnown = true;
        }
        return sourceKnown && samples >= stableSourceCallbacks;
    }
};
ZzzPreparation zzzPreparation;

struct ZzzSourceClock
{
    uint64_t attempt = 0, completedAttempt = 0, ordinal = 0, claimedAttempt = 0;
    bool succeeded = false, routeActive = false;
};
ZzzSourceClock zzzSource;

bool ReconstructionFilterEnabled(const Config& cfg)
{
    return !cfg.DlssNrHoldFrame.value_or_default() && ZzzFinishedResidual::WantsFilter(
        cfg.DlssNrReconstruction.value_or_default(), cfg.DlssNrApplyModel.value_or_default(),
        cfg.DlssNrCompare.value_or_default() || cfg.DlssNrDebugView.value_or_default() ||
            cfg.DlssNrShowSkinMask.value_or_default(), cfg.DlssNrReconstructionStrength.value_or_default(),
        cfg.DlssNrReconstructionHistoryMs.value_or_default());
}

struct ReconstructionTiming
{
    std::unique_ptr<DlssNrGpuTime> timer;
    PublishedNrGpuTiming published;
    ZzzFinishedResidual::Source source;
    uint64_t eligible = 0;

    void Clear()
    {
        if (!source.ordinal) return;
        source = {};
        if (timer) timer->ClearLast();
        published.Store(std::nullopt);
    }

    bool Track(const ZzzFinishedResidual::Source& current)
    {
        if (!current.AdjacentTo(source)) Clear();
        source = current;
        ++eligible;
        return eligible <= 3 || eligible % 64 == 0;
    }

    void Poll()
    {
        if (!timer || !source.ordinal) return;
        timer->ReadGpuTime(nullptr);
        const auto fresh = timer->TakeFreshEvidence();
        const auto& latest = timer->LatestEvidence();
        if (fresh.empty() || !latest || fresh.back().sequence != latest->sequence) return;
        const auto now = GetTickCount64();
        if (latest->recordedMs && now >= latest->recordedMs && now - latest->recordedMs <= PublishedNrGpuTiming::MaxAgeMs)
            published.Store(latest->milliseconds, latest->dispatch);
    }
} reconstructionTiming;

struct ReconstructionTimingAttempt
{
    bool invalidate = false;
    ~ReconstructionTimingAttempt() { if (invalidate) reconstructionTiming.Clear(); }
};

struct NativeFb16Observation
{
    bool publish = false, packed = false;
    uintptr_t endpoint = 0, queue = 0;
    ZzzFinishedResidual::PresentReason reason = ZzzFinishedResidual::PresentReason::InputUnavailable;
    ~NativeFb16Observation()
    {
        using namespace ZzzFinishedResidual;
        if (!publish) return;
        static uintptr_t lastEndpoint = 0, lastQueue = 0;
        const auto last = endpoint == lastEndpoint && queue == lastQueue ?
            PresentObservation::Decode(nativePresentObservation.load(std::memory_order_relaxed)) : PresentObservation{};
        lastEndpoint = endpoint;
        lastQueue = queue;
        nativePresentObservation.store(last.WithResult(reason, packed).Encode(), std::memory_order_relaxed);
    }
};
struct ZzzPictureHistory
{
    UpscaleSource source {};
    uintptr_t owner = 0;
    uint64_t ordinal = 0, guideEpoch = 1;
    uint32_t encoding = 0;
} zzzPicture;

bool PictureComplete(const PictureCompletion& completion);

struct ZzzDisplayHistory
{
    std::array<ComPtr<ID3D12Resource>, 2> raw;
    PresentFb16::Pass bucket;
    ZzzFinishedResidual::Source published;
    unsigned index = 0;
    UINT64 failedWidth = 0;
    UINT failedHeight = 0;
    DXGI_FORMAT failedFormat = DXGI_FORMAT_UNKNOWN;
    PresentFb16::Pass::Variant failedVariant = PresentFb16::Pass::Variant::Legacy;

    bool Prepare(ID3D12Resource* color, PresentFb16::Pass::Variant variant)
    {
        if (!color) return false;
        const auto desc = color->GetDesc();
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1 ||
            desc.MipLevels != 1 || desc.SampleDesc.Count != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ||
            !desc.Width || !desc.Height || desc.Width > 16384 || desc.Height > 16384 ||
            desc.Width * desc.Height > 8'388'608ull) return false;
        if (auto* corrected = bucket.Corrected())
        {
            const auto old = corrected->GetDesc();
            if (old.Width == desc.Width && old.Height == desc.Height && old.Format == desc.Format &&
                bucket.ShaderVariant() == variant) return true;
            for (const auto& last : pictureCompletion)
                if (!PictureComplete(last)) return false;
        }
        if (failedWidth == desc.Width && failedHeight == desc.Height && failedFormat == desc.Format && failedVariant == variant) return false;
        failedWidth = desc.Width; failedHeight = desc.Height; failedFormat = desc.Format; failedVariant = variant;
        ZzzDisplayHistory replacement;
        const auto width = static_cast<unsigned>(desc.Width);
        if (!replacement.bucket.Prepare(device.Get(), width, desc.Height, desc.Format, variant)) return false;
        for (auto& picture : replacement.raw)
        {
            picture.Attach(CreateScratch(device.Get(), desc.Format, width, desc.Height));
            if (!picture) return false;
        }
        *this = std::move(replacement);
        return true;
    }
} zzzDisplay;

void CaptureZzzFinishedHistory(ID3D12GraphicsCommandList* cmd,
    const DlssNrDetailReuseConstants& constants, const ZzzFinishedResidual::Source& source,
    ID3D12Resource* fresh, ID3D12Resource* motion)
{
    const bool offline = GuideCapture::OfflineSampleDue(GuideCapture::Stream::History);
    GuideCapture::SampleToken token;
    const bool preview = GuideCapture::TryBeginSample(GuideCapture::Stream::History, token);
    if (!offline && !preview) return;
    struct Cancel { GuideCapture::SampleToken& token; ~Cancel() { GuideCapture::CancelSample(token); } } cancel{token};
    auto* real = static_cast<ID3D12GraphicsCommandList*>(DetailReuse::RealTemporalCommands(cmd));
    if (!real || !source.ordinal) return;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const GuideDiagnostics::Rect rect{0, 0, constants.WorkWidth, constants.WorkHeight};
    GuideDiagnostics::Snapshot stamp;
    stamp.source = source.ordinal; stamp.epoch = source.guideEpoch; stamp.picture = source.ordinal;
    stamp.owner = source.endpoint; stamp.feature = source.endpoint; stamp.configuration = source.configuration;
    stamp.tick = GuideDiagnostics::Now(); stamp.stage = GuideDiagnostics::Stage::Recorded;
    stamp.historyAvailable = constants.FeedbackHistoryValid != 0;
    stamp.historySource = stamp.historyAvailable ? zzzDisplay.published.ordinal : 0;
    stamp.accepted = true; stamp.modelSuccess = true; stamp.fusionRecorded = stamp.historyAvailable;
    stamp.colour = DlssNrGuideObservation::Resource(fresh, rect);
    stamp.motion = DlssNrGuideObservation::Resource(motion, rect);
    stamp.opticalFlow = true;
    stamp.reason = "Presented FB16: same-source corrected versus fresh before final writeback";
    GuideCapture::Inputs compare;
    compare.independentRecording = true;
    compare.colour = zzzDisplay.bucket.Corrected(); compare.colourState = uav; compare.colourRect = rect;
    compare.contribution = fresh; compare.contributionState = srv; compare.contributionRect = rect;
    compare.compareFreshAnswer = true;
    if (offline && GuideCapture::RecordOffline(GuideCapture::Stream::History, real, compare, stamp))
        DlssNrWatchedLists::Add(real);
    if (!preview) return;
    if (token.historyView == 0)
    {
        if (GuideCapture::TryRecord(token, real, compare, stamp)) DlssNrWatchedLists::Add(real);
        return;
    }
    GuideCapture::Inputs image;
    image.independentRecording = true; image.historyDiagnostic = true;
    image.historyView = token.historyView; image.colourRect = rect;
    if (token.historyView == 4 || token.historyView == 5)
    {
        image.colour = token.historyView == 4 ? fresh : zzzDisplay.bucket.Corrected();
        image.colourState = token.historyView == 4 ? srv : uav;
        image.colourHdr = (constants.SceneColourContract & 1u) != 0u;
    }
    else
    {
        GuideCapture::PreviewUnavailable("Selected view is not produced by Presented FB16");
        return;
    }
    if (GuideCapture::TryRecord(token, real, image, stamp)) DlssNrWatchedLists::Add(real);
}
// Only the immediately enclosing live NGX call can attach the before-SR capture.
// A concurrent or nested newer call invalidates the older endpoint association.
struct ZzzSourceCall
{
    uint64_t attempt = 0;
    ID3D12CommandList* commands = nullptr; // comparison only
    NVSDK_NGX_Parameter* params = nullptr; // comparison only
    UpscaleSource source {};
    ID3D12Resource* expectedOutput = nullptr;
    ID3D12Resource* gateDepth = nullptr;
    ID3D12Resource* gateMotion = nullptr;
};
thread_local ZzzSourceCall zzzSourceCall;

void InvalidateZzzSource()
{
    // Revoke CPU admission only. Attempts/ordinals never restart or alias a live
    // call, and no recording/resource/queue/fence owner is released here.
    zzzSource.routeActive = zzzSource.succeeded = false;
    zzzSource.completedAttempt = 0;
    zzzSourceCall = {};
    zzzPicture.ordinal = 0;
    zzzDisplay.published = {};
    reconstructionTiming.Clear();
    ZzzFinishedResidual::status.store(ZzzFinishedResidual::Status::Off, std::memory_order_relaxed);
}

bool DirectDlssSceneBridgeEnabled()
{
    // The F6 input policy admits only real NGX Evaluate calls. The optional
    // optical producer has its own explicit picture-flow contract.
    return F6InputPolicy::DirectDlssInputs &&
        !native::OpticalFgNrEnabled();
}

bool BridgeContinuationEnabled()
{
    return DirectDlssSceneBridgeEnabled() || (IsStarRailProcess() && !native::OpticalFgNrEnabled());
}

// Physical/generated Presents cannot identify an NGX source picture; some
// interop routes never advance the global DX12 clock. Only the actual source
// bridge endpoint consumes a source epoch. Keep it separate
// from frame.SubmissionEpoch, filter endpoint epochs and real GPU fences.
uint64_t bridgeSourceEpoch = 1;
uint64_t CaptureEpoch(bool dx11Bridge)
{
    if (!dx11Bridge && IsZzzProcess() && ComposeOnGameFg() && zzzSource.routeActive) return zzzSource.ordinal;
    return dx11Bridge && BridgeContinuationEnabled() ? bridgeSourceEpoch : State::Instance().frameCount;
}

bool PictureComplete(const PictureCompletion& c)
{
    if (!c.fence) return true;
    const auto value = c.fence->GetCompletedValue();
    const bool complete = value != UINT64_MAX && value >= c.value;
    if ((complete || value == UINT64_MAX) && c.debugSource && !c.debugFenceObserved)
    {
        NrHistoryDebug::Lifecycle(c.debugSource, c.debugOwner, c.debugConfiguration, false, complete, false, !complete);
        c.debugFenceObserved = true;
    }
    return complete;
}

bool PictureHistoryReady(ID3D12CommandQueue* queue, const D3D12_RESOURCE_DESC& desc, bool finishedVariant = false)
{
    if (pictureQuarantined) return false;
    const bool changed = pictureFlowQueue.Get() != queue || pictureFlowDesc.Width != desc.Width ||
                         pictureFlowDesc.Height != desc.Height || pictureFlowDesc.Format != desc.Format ||
                         pictureFlowFinishedVariant != finishedVariant;
    if (changed)
    {
        // Shape/queue changes cannot release any texture still read by a submitted list.
        for (const auto& c : pictureCompletion)
            if (!PictureComplete(c)) return false; // defer, never stall Present on a shape change
        pictureFlow.reset(); pictureTrust.reset();
        pictureFlowQueue = queue; pictureFlowDesc = desc;
        pictureFlowFinishedVariant = finishedVariant;
        pictureFlowSourceEpoch = 0; pictureFlowOwner = 0;
        pictureQueue = queue; pictureWidth = desc.Width; pictureHeight = desc.Height; pictureFormat = desc.Format;
        pictureCompletion = {}; pictureSequence = 0;
    }
    // Both shader modules use an eight-frame descriptor ring; cap this owner at four completed slots.
    if (!PictureComplete(pictureCompletion[pictureSequence % pictureCompletion.size()])) return false;
    if (!pictureFlow)
    {
        auto flow = std::make_unique<OpticalFlowDx12>();
        auto trust = std::make_unique<TrustMaskDx12>();
        if (!(finishedVariant ? flow->InitForFinishedPicture(device.Get(), true) : flow->Init(device.Get())) ||
            !trust->Init(device.Get())) return false;
        pictureFlow = std::move(flow); pictureTrust = std::move(trust);
    }
    return true;
}

ID3D12CommandQueue* RealQueue(ID3D12CommandQueue* queue)
{
    ID3D12CommandQueue* real = nullptr;
    return Util::CheckForRealObject(__FUNCTION__, queue, (IUnknown**) &real) ? real : queue;
}

native::nrfilter::depth::Capture FilterDepthCapture(const Slot& slot, bool captured = true)
{
    // Freeze capture identity before a consumer derives its own presentation /
    // model epoch. Those clocks cannot authenticate the original guide copy.
    return {(captured && slot.frame.SourceCaptureSerial == slot.serial &&
             slot.frame.SourceCaptureEpoch == slot.frame.SubmissionEpoch) ? slot.depth.Get() : nullptr,
            slot.producerQueue.Get(), slot.fence.Get(), slot.ready, slot.serial, slot.frame.SourceCaptureEpoch,
            slot.filterDepthRegion, slot.frame.NativeFeatureFlagsKnown, slot.frame.DepthInverted};
}

// Both callers already split on OptiScaler's FG (the swapchain Present when it is off, FG_Hooks when it
// runs); the check is repeated so capture, which has no such caller, decides the same way.
bool PausedForGameFrameGeneration()
{
    auto& state = State::Instance();
    auto* fg = state.currentFG;
    return GameFrameGenerationOn(fg && fg->IsActive() && !fg->IsPaused(),
                                 state.activeFgInput == FGInput::DLSSG, state.activeFgOutput == FGOutput::DLSSG,
                                 state.dlssgLastSetMode != sl::DLSSGMode::eOff,
                                 PresentsSince(state.frameCount, state.dlssgLastEvaluateFrame));
}

bool ZzzGameFrameGenerationStale()
{
    if (!IsZzzProcess()) return false;
    const auto& state = State::Instance();
    // The last SetOptions(On) is not perpetual evidence of produced frames.
    // A new DLSSG Evaluate revokes this exception on the next present.
    return PresentsSince(state.frameCount, state.dlssgLastEvaluateFrame) > DlssgEvaluateWindow;
}

void Cancel(bool resetHistory = true)
{
    InvalidateZzzSource();
    // Submitted copies may still be in flight; their fences still protect reuse.
    for (auto* group : { &slots, &freshColorSlots })
        for (auto& slot : *group)
        {
            slot.nrFilter.CollectDepth(); // poll; Cancel cannot erase either GPU reader
            if (slot.submitted && !slot.quarantined)
                slot.pending = false;
            CollectOutputIdentity(slot);
        }
    nativeSizing.valid = false;
    freshColorActive = false;
    if (resetHistory)
    {
        reset = true;
        bridgeCoverage = {};
    }
}

bool FreshColorSafeToRelease()
{
    // Shutdown also owns capture-slot filter snapshots. A signalled unused
    // offer is reclaimable after its actual copy, not a permanent quarantine.
    for (auto* group : { &slots, &freshColorSlots })
        for (auto& slot : *group)
            if (!slot.nrFilter.DepthSafeToRelease()) return false;
    for (const auto& slot : freshColorSlots)
        if (slot.quarantined || (slot.submitted && !Finished(slot))) return false;
    if (pictureQuarantined) return false;
    for (const auto& completion : pictureCompletion)
        if (!PictureComplete(completion)) return false;
    return true;
}

bool Clone(ComPtr<ID3D12Resource>& copy, ID3D12Resource* source)
{
    const auto want = source->GetDesc();
    if (want.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || want.SampleDesc.Count != 1 ||
        want.DepthOrArraySize != 1 || want.MipLevels != 1)
        return false;
    if (copy)
    {
        const auto have = copy->GetDesc();
        if (have.Width != want.Width || have.Height != want.Height ||
            have.Format != TypedGuideFormat(want.Format))
            copy.Reset(); // caller checked the previous GPU fence
    }
    if (!copy)
        copy.Attach(CreateGuideClone(device.Get(), source));
    return copy != nullptr;
}

bool EnsureSlotObjects(Slot& slot)
{
    if (!slot.commands)
    {
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&slot.fence))) ||
            FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator))) ||
            FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                            IID_PPV_ARGS(&slot.commands))) || FAILED(slot.commands->Close()))
        {
            slot.commands.Reset(); slot.allocator.Reset(); slot.fence.Reset();
            Say("Could not prepare the finished-picture option.");
            return false;
        }
    }
    return true;
}

void RememberNativeSizing(const Slot& slot, uintptr_t owner, DXGI_FORMAT colorFormat)
{
    // Reconstruct rather than copying frame: exposure/history pointers and all guide
    // identity/authority fields remain empty. The previous guides are never read.
    auto& saved = nativeSizing;
    saved = {};
    saved.valid = slot.motion != nullptr;
    if (!saved.valid) return;
    saved.owner = owner;
    saved.colorFormat = colorFormat;
    saved.motion = slot.motion->GetDesc();
    auto& f = saved.frame;
    f.RenderSubrectWidth = slot.frame.RenderSubrectWidth;
    f.RenderSubrectHeight = slot.frame.RenderSubrectHeight;
    f.OutputWidth = slot.frame.OutputWidth; f.OutputHeight = slot.frame.OutputHeight;
    f.MotionSubrectBaseX = slot.frame.MotionSubrectBaseX;
    f.MotionSubrectBaseY = slot.frame.MotionSubrectBaseY;
    f.MotionVectorsLowResolution = slot.frame.MotionVectorsLowResolution;
    f.MvScaleX = slot.frame.MvScaleX; f.MvScaleY = slot.frame.MvScaleY;
    f.DepthInverted = slot.frame.DepthInverted;
    f.RayReconstruction = slot.frame.RayReconstruction;
    f.IndependentCommands = true; f.FinishedPicture = true;
    f.OutputArrivalState = D3D12_RESOURCE_STATE_PRESENT;
    f.NativeSceneRoute = true; f.Reset = true; f.FreshColorResetFallback = true;
}

bool EnsureZeroMotion(Slot& slot, D3D12_RESOURCE_DESC want)
{
    // Float zero is unambiguous. In particular UNORM encodings may use 0.5 for
    // stationary motion; all-zero bits would fabricate motion on that route.
    if (want.Format != DXGI_FORMAT_R16G16_FLOAT && want.Format != DXGI_FORMAT_R32G32_FLOAT)
        return false;
    if (want.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || want.SampleDesc.Count != 1 ||
        want.DepthOrArraySize != 1 || want.MipLevels != 1 || !want.Width || !want.Height)
        return false;
    if (slot.motion)
    {
        const auto have = slot.motion->GetDesc();
        if (have.Width != want.Width || have.Height != want.Height || have.Format != want.Format)
        { slot.motion.Reset(); slot.zeroMotionUpload.Reset(); } // completed owner fence checked below
    }
    if (slot.motion && slot.zeroMotionUpload) return true;
    slot.motion.Reset(); slot.zeroMotionUpload.Reset();
    want.Flags = D3D12_RESOURCE_FLAG_NONE;
    D3D12_HEAP_PROPERTIES heap {}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &want,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&slot.motion)))) return false;
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&want, 0, 1, 0, nullptr, nullptr, nullptr, &bytes);
    if (!bytes || bytes == UINT64_MAX || bytes > SIZE_MAX) { slot.motion.Reset(); return false; }
    D3D12_RESOURCE_DESC upload {}; upload.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload.Width = bytes; upload.Height = 1; upload.DepthOrArraySize = 1; upload.MipLevels = 1;
    upload.SampleDesc.Count = 1; upload.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &upload,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&slot.zeroMotionUpload))))
    { slot.motion.Reset(); return false; }
    void* data = nullptr;
    const D3D12_RANGE readNone { 0, 0 };
    if (FAILED(slot.zeroMotionUpload->Map(0, &readNone, &data)))
    { slot.motion.Reset(); slot.zeroMotionUpload.Reset(); return false; }
    memset(data, 0, static_cast<size_t>(bytes));
    slot.zeroMotionUpload->Unmap(0, nullptr);
    return true;
}

Slot* AcquireFreshColor(uintptr_t owner, const D3D12_RESOURCE_DESC& desc, ID3D12CommandQueue* queue, bool dx11Bridge,
                        bool allowStandalone)
{
    const NativeSizing* sizing = &nativeSizing;
    NativeSizing standalone {};
    if (pictureQueue.Get() != queue || !nativeSizing.valid || nativeSizing.owner != owner ||
        nativeSizing.colorFormat != desc.Format || nativeSizing.frame.OutputWidth != desc.Width ||
        nativeSizing.frame.OutputHeight != desc.Height)
    {
        if (!allowStandalone) return nullptr;
        // DLSSG's normal NR path need not have visited the ordinary Present
        // endpoint before dialogue rendering stops submitting guides. Build a
        // self-owned ABI fallback from the real endpoint, not stale DLSS data.
        standalone.valid = true;
        standalone.owner = owner;
        standalone.colorFormat = desc.Format;
        auto& motion = standalone.motion;
        motion.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        motion.Width = desc.Width; motion.Height = desc.Height;
        motion.DepthOrArraySize = 1; motion.MipLevels = 1;
        motion.Format = DXGI_FORMAT_R16G16_FLOAT;
        motion.SampleDesc.Count = 1;
        auto& frame = standalone.frame;
        frame.RenderSubrectWidth = frame.OutputWidth = (unsigned) desc.Width;
        frame.RenderSubrectHeight = frame.OutputHeight = (unsigned) desc.Height;
        frame.MvScaleX = frame.MvScaleY = 1.0f;
        frame.IndependentCommands = true; frame.FinishedPicture = true;
        frame.OutputArrivalState = D3D12_RESOURCE_STATE_PRESENT;
        frame.NativeSceneRoute = true; frame.Reset = true; frame.FreshColorResetFallback = true;
        sizing = &standalone;
    }
    for (auto& slot : freshColorSlots)
    {
        if (slot.pending || slot.quarantined || !Finished(slot)) continue; // poll only: no CPU/GPU wait or allocator race
        if (!EnsureSlotObjects(slot) || !EnsureZeroMotion(slot, sizing->motion)) return nullptr;
        slot.frame = sizing->frame;
        slot.ready = slot.done; // no producer capture or producer wait on this endpoint
        slot.residualOnly = false; slot.dx11Bridge = dx11Bridge;
        return &slot;
    }
    return nullptr;
}

void RecordZeroMotion(Slot& slot)
{
    D3D12_TEXTURE_COPY_LOCATION source {}; source.pResource = slot.zeroMotionUpload.Get();
    source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    const auto desc = slot.motion->GetDesc();
    device->GetCopyableFootprints(&desc, 0, 1, 0, &source.PlacedFootprint, nullptr, nullptr, nullptr);
    D3D12_TEXTURE_COPY_LOCATION target {}; target.pResource = slot.motion.Get();
    target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    slot.commands->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
}

Slot* Acquire(ID3D12GraphicsCommandList* cmd, bool dx11Bridge = false)
{
    const auto api = State::Instance().swapchainInteropApi;
    if (!cmd || (dx11Bridge ? api != SwapchainInteropApi::Dx11wDx12 : api != SwapchainInteropApi::None))
    { Say("This option needs a native DirectX 12 game."); return nullptr; }
    if (!dx11Bridge && PausedForGameFrameGeneration() && !ZzzGameFrameGenerationStale())
    {
        if (!ComposeOnGameFg()) Say(pausedForGameFg);
        return nullptr;
    }
    ComPtr<ID3D12Device> currentDevice;
    if (FAILED(cmd->GetDevice(IID_PPV_ARGS(&currentDevice))))
        return nullptr;
    if (device && device != currentDevice)
    {
        if (IsZzzProcess()) InvalidateZzzSource();
        Say("The graphics device changed. Restart the game to use this option.");
        return nullptr;
    }
    device = currentDevice;
    tracking.store(true);
    // Only the lightweight submission hook is needed, including when FG is disabled.
    ResTrack_Dx12::HookLateNrQueue(device.Get());
    Slot* next = nullptr;
    for (auto& slot : slots)
    {
        slot.nrFilter.CollectDepth(); // retire completed Readers; stable GPU pool entries stay cached
        if (!slot.pending && !slot.quarantined && Finished(slot))
        {
            next = &slot;
            break;
        }
    }
    if (!next)
    {
        // This frame gets no capture: an older frame's pending one must not be composed onto its picture.
        // Captures of this frame (a game may evaluate more than once) stay.
        const auto now = CaptureEpoch(dx11Bridge);
        for (auto& slot : slots)
            if (slot.submitted && slot.pending && slot.sourceEpoch < now) RetireCapture(slot, now, pictureOwner);
        Say("Waiting for the previous picture to finish.");
        return nullptr;
    }
    auto& slot = *next;
    if (!EnsureSlotObjects(slot)) return nullptr;
    return next;
}

void Arm(Slot& slot, ID3D12GraphicsCommandList* cmd)
{
    static bool loggedArm = false;
    if (!loggedArm)
    {
        loggedArm = true;
        LOG_INFO("DLSS-NR FG path: first capture armed, epoch {} dims {}x{}", slot.frame.SubmissionEpoch,
                 slot.frame.OutputWidth, slot.frame.OutputHeight);
    }
    slot.producer = cmd;
    ID3D12GraphicsCommandList* real = nullptr;
    if (Util::CheckForRealObject(__FUNCTION__, cmd, (IUnknown**) &real)) slot.producer = real;
    DlssNrWatchedLists::Add(slot.producer); // the submit/reset hooks must hear about this list
    slot.serial = ++serial;
    slot.sourceEpoch = slot.dx11Bridge && !slot.residualOnly && BridgeContinuationEnabled()
        ? bridgeSourceEpoch : slot.frame.SubmissionEpoch;
    slot.frame.SourceCaptureSerial = slot.serial;
    slot.frame.SourceCaptureEpoch = slot.frame.SubmissionEpoch;
    slot.bridgeHistoryOwner = slot.dx11Bridge ? pictureOwner : 0;
    if (slot.frame.Reset) TraceResetReason("capture-explicit-reset", explicitResetEvents, slot);
    if (!slot.serial || slot.frame.Reset) bridgeCoverage = {};
    slot.ready = slot.done + 1;
    slot.done = slot.ready;
    slot.submitted = false;
    slot.pending = true;
}

bool NativeRegionFits(ID3D12Resource* resource, unsigned x, unsigned y, unsigned width, unsigned height)
{
    if (!resource || !width || !height) return false;
    const auto desc = resource->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1 &&
           desc.DepthOrArraySize == 1 && desc.MipLevels == 1 &&
           (uint64_t) x + width <= desc.Width && (uint64_t) y + height <= desc.Height;
}

bool NativeCaptureIdentityMatches(const Slot& slot, uint64_t epoch, bool bridgeOrdered)
{
    return epoch != UINT64_MAX && slot.submitted && slot.dx11Bridge && !slot.residualOnly && slot.serial != 0 &&
           slot.frame.SourceCaptureSerial == slot.serial &&
           slot.frame.SourceCaptureEpoch == slot.frame.SubmissionEpoch &&
           slot.sourceEpoch == epoch && bridgeOrdered && nativeCaptureAttemptEpoch == epoch &&
           nativeCaptureAttempt != 0 && slot.nativeCaptureAttempt == nativeCaptureAttempt;
}

void PopulateNativeSceneContract(DlssNrFrameInfo& frame, const Slot& slot, uint64_t epoch,
                                 const D3D12_RESOURCE_DESC& desc, ID3D12CommandQueue* presentQueue,
                                 ID3D12CommandQueue* orderedProducer)
{
    frame.SourceCaptureSerial = slot.serial;
    frame.SourceAttemptSerial = slot.frame.SourceAttemptSerial;
    frame.SourceCaptureEpoch = slot.frame.SubmissionEpoch;
    frame.NativePresentQueueIdentity = presentQueue;
    frame.NativeBaseIdentityVerified = NativeCaptureIdentityMatches(slot, epoch,
        BridgeProducerOrdered(slot.dx11Bridge, slot.bridgeOutputHandoff, orderedProducer != nullptr,
                              slot.producerQueue.Get() == orderedProducer)) &&
        slot.frame.OutputWidth == desc.Width && slot.frame.OutputHeight == desc.Height;
    frame.NativeCurrentDepthVerified = frame.NativeBaseIdentityVerified && frame.NativeFeatureFlagsKnown &&
        NativeRegionFits(slot.depth.Get(), frame.DepthSubrectBaseX, frame.DepthSubrectBaseY,
                         frame.RenderSubrectWidth, frame.RenderSubrectHeight);
    // NVIDIA DLSS guide 3.6 defines current-to-previous, upper-left, pixel MV
    // after the submitted scales. This is an API scene contract, not a claim
    // that game postprocessing/HUD obey the scene field at every final pixel.
    frame.NativeRouteConventionVerified = frame.NativeBaseIdentityVerified && frame.NativeGuideMetadataKnown;
    // Guide 3.7.3 declares jitter in render pixels in the same canonical upper-left
    // coordinates as the SDK motion convention. Thus native raster p = final p + j:
    // query either low-resolution guide at uv + j/renderSize. MV scales decode raw
    // vector units/direction; they do not scale pixel-space jitter a second time.
    // Depth row normalization happens upstream; it must not negate this canonical
    // phase again. Extra motion row/sign overrides have no proven phase contract.
    const auto& cfg = *Config::Instance();
    frame.NativeGuidePhaseVerified = frame.NativeCurrentJitterKnown && frame.NativeMotionJitterKnown &&
        !frame.NativeMotionVectorsJittered && frame.MotionVectorsLowResolution && frame.NativeGuideMetadataKnown &&
        std::abs(frame.NativeJitterX) <= 0.5f && std::abs(frame.NativeJitterY) <= 0.5f &&
        !cfg.DlssNrMotionTextureFlipY.value_or_default() && !cfg.DlssNrMotionYInverted.value_or_default();
    if (frame.NativeGuidePhaseVerified)
    {
        frame.NativeMotionPhaseUvX = frame.NativeDepthPhaseUvX = frame.NativeJitterX / frame.RenderSubrectWidth;
        frame.NativeMotionPhaseUvY = frame.NativeDepthPhaseUvY = frame.NativeJitterY / frame.RenderSubrectHeight;
        frame.NativeMotionJitterCancelUvX = frame.NativeMotionJitterCancelUvY = 0.0f; // declared nonjittered MV
    }
    frame.NativeGuideContractVerified = frame.NativeBaseIdentityVerified && frame.NativeCurrentDepthVerified &&
        frame.NativeGuideMetadataKnown && frame.NativeMotionJitterKnown && frame.NativeCurrentJitterKnown &&
        frame.NativeRouteConventionVerified && frame.NativeGuidePhaseVerified;
    // Same scene capture is not a claim about HUD/postprocessing motion.
    frame.MotionMatchesPicture = false;
    frame.MotionIsPictureFlow = false;
}

void Capture(ID3D12GraphicsCommandList* cmd, NVSDK_NGX_Parameter* params, bool rr, bool dx11Bridge = false,
             unsigned retainedFlags = 0, bool retainedFlagsKnown = false, UpscaleSource source = {})
{
    const uint64_t lateAttempt = ++lateCaptureAttempt;
    const bool nativeCapture = dx11Bridge && (DirectDlssSceneBridgeEnabled() || IsStarRailProcess());
    const auto attempt = nativeCapture ? ++nativeCaptureAttempt : 0;
    if (nativeCapture) nativeCaptureAttemptEpoch = CaptureEpoch(dx11Bridge);
    if (!params) return;
    auto* depth = GetResource(params, NVSDK_NGX_Parameter_Depth, "DLSSD.Depth");
    auto* motion = GetResource(params, NVSDK_NGX_Parameter_MotionVectors, "DLSSD.MotionVectors");
    auto* output = GetResource(params, NVSDK_NGX_Parameter_Output, "DLSSD.Output");
    // Defer before capture-slot allocation, guide copies or any NR recording.
    if (!dx11Bridge && IsZzzProcess() && !zzzPreparation.Observe(params, output, motion, depth, rr, source))
    {
        reconstructionTiming.Clear();
        Say("Deferring ZZZ NR preparation until the SR source is stable.");
        return;
    }
    // Depth is optional: NR runs without it.
    if (!motion || !output)
    {
        // Missing SR guides revoke capture admission, not independently measured
        // raw-picture flow or the resident model/scratch allocation.
        if (!dx11Bridge || !ForceNRResident()) Cancel();
        Say("Waiting for the game's movement data.");
        return;
    }
    auto* next = Acquire(cmd, dx11Bridge);
    if (!next) return;
    auto& slot = *next;
    slot.nativeCaptureAttempt = attempt;
    if (slot.guideCopy && !slot.guideCopy->Complete())
    {
        slot.depth.Reset();
        slot.motion.Reset();
    }
    slot.guideCopy.reset();
    if (!depth) slot.depth.Reset(); // no stale depth from an earlier frame
    if ((depth && !Clone(slot.depth, depth)) || !Clone(slot.motion, motion))
    { Say("The game's depth or movement data is not supported."); return; }
    slot.residualOnly = false;
    slot.dx11Bridge = dx11Bridge;
    slot.bridgeOutputHandoff = false;
    if (!dx11Bridge && IsZzzProcess() && Config::Instance()->DlssNrReconstruction.value_or_default())
    {
        auto* list = DetailReuse::RealSubmittedCommands(cmd);
        slot.guideCopy = guideCopies.Recording(device.Get(), list);
        if (!DlssNrGpuLifetime::Retain(slot.guideCopy, {depth, motion, slot.depth.Get(), slot.motion.Get()})) return;
        DlssNrWatchedLists::Add(list);
    }
    // Copy at the NGX seam, where guide states and lifetimes are defined. Keep typed,
    // shader-readable copies until both the producing queue and NR have finished.
    for (auto pair : { std::pair { depth, slot.depth.Get() }, std::pair { motion, slot.motion.Get() } })
    {
        if (!pair.first) continue;
        const auto sourceState = dx11Bridge ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        Barrier(cmd, pair.first, sourceState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->CopyResource(pair.second, pair.first);
        Barrier(cmd, pair.first, D3D12_RESOURCE_STATE_COPY_SOURCE, sourceState);
        // The copy returns to COPY_DEST after the late dispatch.
    }
    slot.frame = {};
    auto& frame = slot.frame;
    frame.SourceAttemptSerial = lateAttempt;
    frame.GuideObservationTick=GuideDiagnostics::Now();
    frame.SceneGuideOwner[0] = source.ngxHandle;
    frame.SceneGuideOwner[1] = reinterpret_cast<uintptr_t>(source.virtualContext);
    frame.SceneGuideOwner[2] = source.virtualGeneration;
    // Only facts made at this producer boundary, never a diagnostic Store
    // snapshot or another feature's retained interpretation.
    const bool rawBoundary=source.rawMetadata&&
        source.rawMetadata->feature==source.ngxHandle&&
        source.rawMetadata->context==reinterpret_cast<uintptr_t>(source.virtualContext)&&
        source.rawMetadata->generation==source.virtualGeneration&&
        source.rawMetadata->translatedDepth==reinterpret_cast<uintptr_t>(depth)&&
        source.rawMetadata->translatedMotion==reinterpret_cast<uintptr_t>(motion)&&
        source.rawMetadata->rr==rr;
    if(rawBoundary)frame.RawSourceMetadata=source.rawMetadata;
    if(rawBoundary)
    {
        const auto& raw=*source.rawMetadata;
        frame.GuideObservationTick=raw.tick;frame.GuideProvenance=raw.provenance;
        frame.NativeFeatureFlags=raw.flags;frame.NativeFeatureFlagsKnown=raw.flagsKnown;
        frame.NativeMotionJitterKnown=raw.flagsKnown;frame.NativeMotionVectorsJittered=raw.jittered;
        frame.NativeCurrentJitterKnown=raw.jitterKnown;
        frame.NativeJitterX=raw.jitterX;frame.NativeJitterY=raw.jitterY;
        frame.DepthInverted=raw.depthInverted;frame.MotionVectorsLowResolution=raw.lowRes;
        frame.RayReconstruction=raw.rr;
        frame.OutputWidth=raw.outputWidth;frame.OutputHeight=raw.outputHeight;
        frame.RenderSubrectWidth=raw.renderWidth;frame.RenderSubrectHeight=raw.renderHeight;
        frame.DepthSubrectBaseX=raw.depth.region.x;frame.DepthSubrectBaseY=raw.depth.region.y;
        frame.MotionSubrectBaseX=raw.motion.region.x;frame.MotionSubrectBaseY=raw.motion.region.y;
        frame.MvScaleX=raw.scaleX;frame.MvScaleY=raw.scaleY;
        // Preserve NR's original metadata gate; the descriptor itself grants no
        // route, phase, recording or retirement authority. Jitter is separate.
        frame.NativeGuideMetadataKnown=raw.flagsKnown;
        for(unsigned i=0;i<raw.provenance.fields.size();++i) {
            if(i==static_cast<unsigned>(GuideMetadata::Field::JitterX)||
               i==static_cast<unsigned>(GuideMetadata::Field::JitterY))continue;
            frame.NativeGuideMetadataKnown &= raw.provenance.fields[i].valid;
        }
        frame.NativeGuideMetadataKnown &=
            raw.provenance.fields[static_cast<unsigned>(GuideMetadata::Field::DepthBounds)].value==1 &&
            raw.provenance.fields[static_cast<unsigned>(GuideMetadata::Field::MotionBounds)].value==1;
        const auto known=[&](GuideMetadata::Field field){return raw.provenance.fields[static_cast<unsigned>(field)].valid;};
        slot.filterDepthRegion={frame.DepthSubrectBaseX,frame.DepthSubrectBaseY,
            frame.RenderSubrectWidth,frame.RenderSubrectHeight,known(GuideMetadata::Field::RenderWidth)&&
            known(GuideMetadata::Field::RenderHeight)&&known(GuideMetadata::Field::DepthX)&&known(GuideMetadata::Field::DepthY)};
        unsigned gameReset=0;params->Get(NVSDK_NGX_Parameter_Reset,&gameReset);frame.Reset=gameReset!=0;
    }
    else
    {
    unsigned flags = 0, gameReset = 0;
    int parameterFlags = 0; // same parameter type used by IFeature::SetInitParameters
    // The bridge passes the retained create flags, not an invented evaluate-time zero.
    // The producer separately retains whether its create-time Get succeeded. Evaluate
    // blocks need not carry create flags, and an absent flag must not turn into known zero.
    const bool parameterFlagsKnown = params->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
                                                  &parameterFlags) == NVSDK_NGX_Result_Success;
    const bool sourceFlagsKnown = source.featureFlagsKnown;
    flags = dx11Bridge ? retainedFlags : sourceFlagsKnown ? source.featureFlags : (unsigned) parameterFlags;
    frame.NativeFeatureFlags = flags;
    frame.NativeFeatureFlagsKnown = dx11Bridge ? retainedFlagsKnown : (sourceFlagsKnown || parameterFlagsKnown);
    frame.NativeMotionJitterKnown = frame.NativeFeatureFlagsKnown;
    frame.NativeMotionVectorsJittered = (flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
    float jitterX = 0.0f, jitterY = 0.0f;
    const bool jitterXKnown = params->Get(NVSDK_NGX_Parameter_Jitter_Offset_X, &jitterX) == NVSDK_NGX_Result_Success;
    const bool jitterYKnown = params->Get(NVSDK_NGX_Parameter_Jitter_Offset_Y, &jitterY) == NVSDK_NGX_Result_Success;
    frame.NativeCurrentJitterKnown = jitterXKnown && jitterYKnown && std::isfinite(jitterX) && std::isfinite(jitterY);
    if (frame.NativeCurrentJitterKnown) { frame.NativeJitterX = jitterX; frame.NativeJitterY = jitterY; }
    params->Get(NVSDK_NGX_Parameter_Reset, &gameReset);
    frame.Reset = gameReset != 0;
    frame.DepthInverted = (flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
    frame.MotionVectorsLowResolution = (flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
    frame.RayReconstruction = rr;
    frame.OutputWidth = (unsigned) output->GetDesc().Width;
    frame.OutputHeight = output->GetDesc().Height;
    // Read every field independently: an early failure must not skip the other Get calls.
    const bool widthKnown = params->Get(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, &frame.RenderSubrectWidth) == NVSDK_NGX_Result_Success;
    const bool heightKnown = params->Get(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, &frame.RenderSubrectHeight) == NVSDK_NGX_Result_Success;
    const bool depthXKnown = params->Get(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, &frame.DepthSubrectBaseX) == NVSDK_NGX_Result_Success;
    const bool depthYKnown = params->Get(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, &frame.DepthSubrectBaseY) == NVSDK_NGX_Result_Success;
    using MetadataField = GuideMetadata::Field;
    using MetadataOrigin = GuideMetadata::Origin;
    auto& provenance = frame.GuideProvenance;
    provenance.Set(MetadataField::CreateFlags, flags, frame.NativeFeatureFlagsKnown,
        dx11Bridge || sourceFlagsKnown ? MetadataOrigin::RetainedFeature : MetadataOrigin::Evaluate);
    const bool extentKnown = GuideMetadata::RenderExtent(frame.RenderSubrectWidth, frame.RenderSubrectHeight,
        widthKnown, heightKnown, source.renderWidth, source.renderHeight, source.renderExtentKnown);
    const auto extentOrigin = widthKnown && heightKnown ? MetadataOrigin::Evaluate : MetadataOrigin::RetainedFeature;
    provenance.Set(MetadataField::RenderWidth, frame.RenderSubrectWidth, extentKnown, extentOrigin);
    provenance.Set(MetadataField::RenderHeight, frame.RenderSubrectHeight, extentKnown, extentOrigin);
    const bool resolvedDepthX = GuideMetadata::OptionalBase(frame.DepthSubrectBaseX, depthXKnown, rr);
    const bool resolvedDepthY = GuideMetadata::OptionalBase(frame.DepthSubrectBaseY, depthYKnown, rr);
    provenance.Set(MetadataField::DepthX, frame.DepthSubrectBaseX, resolvedDepthX,
        depthXKnown ? MetadataOrigin::Evaluate : MetadataOrigin::ApiDefault);
    provenance.Set(MetadataField::DepthY, frame.DepthSubrectBaseY, resolvedDepthY,
        depthYKnown ? MetadataOrigin::Evaluate : MetadataOrigin::ApiDefault);
    provenance.Set(MetadataField::JitterX, jitterX, jitterXKnown && std::isfinite(jitterX), MetadataOrigin::Evaluate);
    provenance.Set(MetadataField::JitterY, jitterY, jitterYKnown && std::isfinite(jitterY), MetadataOrigin::Evaluate);
    // Preserve only the Get results already needed by NR. Bounds/descriptor
    // work for the filter remains lazy inside its selected snapshot path.
    const bool depthRegionKnown = extentKnown && resolvedDepthX && resolvedDepthY;
    slot.filterDepthRegion = {frame.DepthSubrectBaseX, frame.DepthSubrectBaseY,
                             frame.RenderSubrectWidth, frame.RenderSubrectHeight, depthRegionKnown};
    const bool motionXKnown = params->Get(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, &frame.MotionSubrectBaseX) == NVSDK_NGX_Result_Success;
    const bool motionYKnown = params->Get(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, &frame.MotionSubrectBaseY) == NVSDK_NGX_Result_Success;
    const bool resolvedMotionX = GuideMetadata::OptionalBase(frame.MotionSubrectBaseX, motionXKnown, rr);
    const bool resolvedMotionY = GuideMetadata::OptionalBase(frame.MotionSubrectBaseY, motionYKnown, rr);
    provenance.Set(MetadataField::MotionX, frame.MotionSubrectBaseX, resolvedMotionX,
        motionXKnown ? MetadataOrigin::Evaluate : MetadataOrigin::ApiDefault);
    provenance.Set(MetadataField::MotionY, frame.MotionSubrectBaseY, resolvedMotionY,
        motionYKnown ? MetadataOrigin::Evaluate : MetadataOrigin::ApiDefault);
    const bool regionsKnown = extentKnown && resolvedDepthX && resolvedDepthY && resolvedMotionX && resolvedMotionY;
    const bool scaleXKnown = params->Get(NVSDK_NGX_Parameter_MV_Scale_X, &frame.MvScaleX) == NVSDK_NGX_Result_Success;
    const bool scaleYKnown = params->Get(NVSDK_NGX_Parameter_MV_Scale_Y, &frame.MvScaleY) == NVSDK_NGX_Result_Success;
    const bool scalesKnown = scaleXKnown && scaleYKnown && std::isfinite(frame.MvScaleX) && std::isfinite(frame.MvScaleY) &&
                             frame.MvScaleX != 0.0f && frame.MvScaleY != 0.0f;
    const auto motionWidth = frame.MotionVectorsLowResolution ? frame.RenderSubrectWidth : frame.OutputWidth;
    const auto motionHeight = frame.MotionVectorsLowResolution ? frame.RenderSubrectHeight : frame.OutputHeight;
    provenance.Set(MetadataField::ScaleX, frame.MvScaleX, scaleXKnown && std::isfinite(frame.MvScaleX) && frame.MvScaleX!=0, MetadataOrigin::Evaluate);
    provenance.Set(MetadataField::ScaleY, frame.MvScaleY, scaleYKnown && std::isfinite(frame.MvScaleY) && frame.MvScaleY!=0, MetadataOrigin::Evaluate);
    const bool depthBounds = NativeRegionFits(slot.depth.Get(), frame.DepthSubrectBaseX, frame.DepthSubrectBaseY,
                         frame.RenderSubrectWidth, frame.RenderSubrectHeight);
    const bool motionBounds = NativeRegionFits(slot.motion.Get(), frame.MotionSubrectBaseX, frame.MotionSubrectBaseY, motionWidth, motionHeight);
    provenance.Set(MetadataField::DepthBounds, depthBounds, true, MetadataOrigin::ActualCall);
    provenance.Set(MetadataField::MotionBounds, motionBounds, true, MetadataOrigin::ActualCall);
    frame.NativeGuideMetadataKnown = frame.NativeFeatureFlagsKnown && regionsKnown && scalesKnown && depthBounds && motionBounds;
    }
    const auto motionWidth=frame.MotionVectorsLowResolution?frame.RenderSubrectWidth:frame.OutputWidth;
    const auto motionHeight=frame.MotionVectorsLowResolution?frame.RenderSubrectHeight:frame.OutputHeight;
    // Route/phase permission is established only after matching this capture to the real base.
    frame.ColourIsLinearHdr = false;
    frame.IndependentCommands = true;
    frame.FinishedPicture = true;
    frame.FrameGenerationInput = dx11Bridge; // preserve the spatial/FG safety gate
    frame.OutputArrivalState = D3D12_RESOURCE_STATE_PRESENT;
    // The DX11 interop source need not enter a wrapped DX12 source Present.
    // Physical/generated output clocks cannot certify its current NGX capture.
    frame.SubmissionEpoch = dx11Bridge ? CaptureEpoch(true) : State::Instance().frameCount;
    Arm(slot, cmd);
    const auto& warmConfig = *Config::Instance();
    if (g_reconstructV2.NeedsPrewarm(device.Get()) && warmConfig.DlssNrReconstruction.value_or_default() && ComposeOnGameFg() &&
        warmConfig.DlssNrApplyModel.value_or_default() && !warmConfig.DlssNrHoldFrame.value_or_default() &&
        State::Instance().api != Vulkan && State::Instance().swapchainApi != Vulkan &&
        State::Instance().swapchainInteropApi != SwapchainInteropApi::VkwDx12)
        g_reconstructV2.RequestPrewarm(device.Get(), [](auto work) {
            if (!ModuleLifetime::CleanupAllowed()) return false;
            return DlssNr::CpuJobs::Submit([work = std::move(work)]() noexcept {
                if (!ModuleLifetime::CleanupAllowed()) return;
                PrivateGraphics::Scope scope;
                work();
            });
        });
    GuideDiagnostics::ObserveConsumers([&] {
    auto observation=DlssNrGuideObservation::Source(frame);
    observation.colour=DlssNrGuideObservation::Resource(output,{0,0,frame.OutputWidth,frame.OutputHeight});
    observation.depth=DlssNrGuideObservation::Resource(slot.depth.Get(),
        {frame.DepthSubrectBaseX,frame.DepthSubrectBaseY,frame.RenderSubrectWidth,frame.RenderSubrectHeight});
    observation.motion=DlssNrGuideObservation::Resource(slot.motion.Get(),
        {frame.MotionSubrectBaseX,frame.MotionSubrectBaseY,motionWidth,motionHeight});
    observation.colourChoice="upscaler scene output (capture received)";
    GuideDiagnostics::Publish(GuideDiagnostics::Consumer::NrModel,observation);
    });
    slot.zzzAttempt = slot.zzzOrdinal = 0;
    slot.zzzSource = nativeCapture && source.ngxHandle && source.virtualContext && source.virtualGeneration ? source : UpscaleSource {};
    slot.zzzOutput.Reset();
    slot.zzzProducer.Reset();
    if (!dx11Bridge && NativeDisplayReceiptSelected() && zzzSourceCall.attempt &&
        zzzSourceCall.attempt == zzzSource.attempt && zzzSourceCall.params == params &&
        zzzSourceCall.source == source && zzzSourceCall.commands == slot.producer)
    {
        slot.zzzAttempt = zzzSourceCall.attempt;
        slot.zzzSource = source;
        slot.zzzOutput = output;
        slot.zzzProducer = slot.producer;
        if (IsZzzProcess() && depth && zzzSourceCall.gateDepth == depth && zzzSourceCall.gateMotion == motion &&
            zzzSourceCall.expectedOutput == output && source.virtualContext && source.virtualGeneration)
        {
            try
            {
                auto raw = std::make_shared<GuideSourceMetadata::Descriptor>();
                raw->feature = source.ngxHandle; raw->context = reinterpret_cast<uintptr_t>(source.virtualContext);
                raw->generation = source.virtualGeneration; raw->evaluateFrame = slot.zzzAttempt;
                raw->tick = frame.GuideObservationTick; raw->provenance = frame.GuideProvenance;
                raw->inputDepth = raw->translatedDepth = reinterpret_cast<uintptr_t>(depth);
                raw->inputMotion = raw->translatedMotion = reinterpret_cast<uintptr_t>(motion);
                raw->depth = DlssNrGuideObservation::Resource(depth, {frame.DepthSubrectBaseX,frame.DepthSubrectBaseY,
                    frame.RenderSubrectWidth,frame.RenderSubrectHeight});
                raw->motion = DlssNrGuideObservation::Resource(motion, {frame.MotionSubrectBaseX,frame.MotionSubrectBaseY,
                    motionWidth,motionHeight});
                raw->renderWidth = frame.RenderSubrectWidth; raw->renderHeight = frame.RenderSubrectHeight;
                raw->outputWidth = frame.OutputWidth; raw->outputHeight = frame.OutputHeight;
                raw->flags = frame.NativeFeatureFlags; raw->flagsKnown = frame.NativeFeatureFlagsKnown;
                raw->jitterKnown = frame.NativeCurrentJitterKnown; raw->jittered = frame.NativeMotionVectorsJittered;
                raw->lowRes = frame.MotionVectorsLowResolution; raw->depthInverted = frame.DepthInverted; raw->rr = rr;
                raw->scaleX = frame.MvScaleX; raw->scaleY = frame.MvScaleY;
                raw->jitterX = frame.NativeJitterX; raw->jitterY = frame.NativeJitterY;
                frame.ZzzGateObservation = std::move(raw);
            }
            catch (const std::bad_alloc&) {}
        }
        slot.sourceEpoch = 0; // not a successful source until the real SR returns
    }
}

bool CaptureResidual(ID3D12GraphicsCommandList* cmd, ID3D12Resource* clean, ID3D12Resource* residual,
                     float scale, bool sceneLinear)
{
    auto* next = Acquire(cmd);
    if (!next) return false;
    auto& slot = *next;
    if (!Clone(slot.residual, residual))
    { Say("The upscaled changes could not be saved."); return false; }
    Barrier(cmd, residual, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd->CopyResource(slot.residual.Get(), residual);
    Barrier(cmd, residual, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    slot.frame = {};
    slot.frame.OutputWidth = (unsigned) clean->GetDesc().Width;
    slot.frame.OutputHeight = clean->GetDesc().Height;
    slot.frame.PreExposure = scale;
    slot.frame.SubmissionEpoch = State::Instance().frameCount;
    slot.residualOnly = true;
    slot.dx11Bridge = false;
    slot.sceneLinear = sceneLinear;
    Arm(slot, cmd);
    return true;
}

} // namespace Late

uint64_t BeginZzzFinishedPictureSource(ID3D12GraphicsCommandList* cmd, NVSDK_NGX_Parameter* params,
                                      UpscaleSource source)
{
    if (!Late::NativeDisplayReceiptSelected()) return 0;
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    const auto& cfg = *Config::Instance();
    if (!cmd || !params || !source.ngxHandle || UsesSourceOutput() || !cfg.DlssNrEnabled.value_or_default() ||
        !cfg.DlssNrFinishedPicture.value_or_default() || cfg.DlssNrRunBeforeSr.value_or_default() ||
        cfg.DlssNrDeferredDlss.value_or_default() ||
        State::Instance().swapchainInteropApi != SwapchainInteropApi::None)
    {
        Late::InvalidateZzzSource();
        return 0;
    }
    auto& clock = Late::zzzSource;
    if (clock.attempt == UINT64_MAX || clock.ordinal == UINT64_MAX)
    { Late::InvalidateZzzSource(); return 0; } // never wrap identities
    const auto attempt = ++clock.attempt;
    clock.completedAttempt = 0;
    clock.succeeded = false;
    clock.routeActive = true;
    Late::zzzSourceCall = {attempt, DetailReuse::RealSubmittedCommands(cmd), params, source};
    if (Late::IsZzzProcess() && GuideCapture::OfflineSampleDue(GuideCapture::Stream::SceneGates))
    {
        Late::zzzSourceCall.expectedOutput = GetResource(params, NVSDK_NGX_Parameter_Output, "DLSSD.Output");
        Late::zzzSourceCall.gateDepth = GetResource(params, NVSDK_NGX_Parameter_Depth, "DLSSD.Depth");
        Late::zzzSourceCall.gateMotion = GetResource(params, NVSDK_NGX_Parameter_MotionVectors, "DLSSD.MotionVectors");
    }
    return attempt;
}

void CompleteZzzFinishedPictureSource(uint64_t attempt, ID3D12GraphicsCommandList* cmd,
                                     NVSDK_NGX_Parameter* params, UpscaleSource source, bool succeeded)
{
    if (!attempt) return;
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    const auto call = Late::zzzSourceCall;
    Late::zzzSourceCall = {};
    auto& clock = Late::zzzSource;
    if (!clock.routeActive) return; // Cancel/resize/config/device revoked the enclosing call
    if (attempt != clock.attempt || call.attempt != attempt || call.params != params ||
        call.commands != DetailReuse::RealSubmittedCommands(cmd) || call.source != source)
    {
        // Overlapping/nested source order is unknown; do not borrow a previous success.
        clock.succeeded = false;
        Late::reconstructionTiming.Clear();
        Late::reset = true;
        return;
    }
    clock.completedAttempt = attempt;
    clock.succeeded = succeeded;
    if (!succeeded) { Late::reconstructionTiming.Clear(); Late::reset = true; return; }
    ++clock.ordinal; // successful SR only; capture readiness/Present cannot increment it
    auto* output = GetResource(params, NVSDK_NGX_Parameter_Output, "DLSSD.Output");
    const auto desc = output ? output->GetDesc() : D3D12_RESOURCE_DESC {};
    for (auto& slot : Late::slots)
        if (slot.pending && slot.zzzAttempt == attempt && slot.zzzSource == source &&
            slot.producer == call.commands && slot.zzzOutput.Get() == output &&
            slot.frame.OutputWidth == desc.Width && slot.frame.OutputHeight == desc.Height)
        {
            slot.zzzOrdinal = clock.ordinal;
            slot.sourceEpoch = clock.ordinal;
        }
}

void FinishedPictureResetCommandList(ID3D12CommandList* cmd)
{
    // Nearly every reset is of a list NR never recorded on: no lock for those (DlssNr_WatchedLists.h)
    cmd = DetailReuse::RealSubmittedCommands(cmd); // match the canonical recording generation
    const void* list = cmd;
    GuideCapture::Reset(static_cast<ID3D12GraphicsCommandList*>(cmd));
    if (!DlssNrWatchedLists::Any(1, &list) && !DlssNrCurrentOutput::Capture::Instance().Watches(DetailReuse::RealSubmittedCommands(cmd))) return;

    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    DlssNrWatchedLists::Remove(1, &list);
    for (auto& completion : Late::pictureCompletion)
        if (completion.debugList == cmd && completion.debugSource)
        {
            Late::PictureComplete(completion);
            NrHistoryDebug::Lifecycle(completion.debugSource, completion.debugOwner, completion.debugConfiguration,
                false, false, true, false);
            completion.debugList = nullptr;
        }
    g_nrGpuWork.ResetRecording(cmd);
    Late::guideCopies.ResetRecording(cmd);
    {
        std::lock_guard timerLock(g_externalSrMutex);
        g_externalSrPublished.Reset(cmd);
        if (g_externalSrTime) g_externalSrTime->ResetRecording(cmd);
    }
    DlssNrGuideObservation::Poll();
    DlssNrCurrentOutput::Capture::Instance().Reset(DetailReuse::RealSubmittedCommands(cmd));
    if (g_gpuTime) g_gpuTime->ResetRecording(cmd);
    if (Late::reconstructionTiming.timer) Late::reconstructionTiming.timer->ResetRecording(cmd);
    if (g_ngxTime) g_ngxTime->ResetRecording(cmd);
    for (auto& timer : g_layerTime) if (timer) timer->ResetRecording(cmd);
    // Reuse's coverage readbacks: a recording thrown away frees its slot, since no fence will ever be signalled for it.
    DetailReuse::ResetRecording(cmd);
    DetailHistory::ResetRecording(cmd);
    g_reconstructV2.OnReset(DetailReuse::RealSubmittedCommands(cmd));
    SceneCut::ResetRecording(cmd); // the scene-cut flag's readbacks, the same way
    if (!Late::tracking.load()) return;
    for (auto& slot : Late::slots)
        if (slot.pending && !slot.submitted && slot.producer == cmd)
        {
            slot.done = slot.ready - 1; // discarded recording: no GPU signal was promised
            Late::RetireCapture(slot, Late::CaptureEpoch(slot.dx11Bridge && !slot.residualOnly), Late::pictureOwner);
        }
}

HRESULT RetireFinishedPictureRecording(ID3D12GraphicsCommandList* cmd, ID3D12CommandAllocator* allocator)
{
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    const auto failure = [&](const char* stage, HRESULT result) {
        LOG_WARN("NR recording retirement refused stage={} list={} allocator={} hr=0x{:08X}",
            stage, static_cast<void*>(cmd), static_cast<void*>(allocator), static_cast<UINT>(result));
        return result;
    };
    // ReShade command lists and allocators can expose wrapper/native device
    // identities. Use the existing public-wrapper resolver for both children.
    if (!DetailReuse::SameDevice(cmd, allocator)) return failure("device-identity", E_INVALIDARG);
    auto* identity = DetailReuse::RealSubmittedCommands(cmd);
    // The owner's fence drain is necessary but cannot stand in for another
    // actual execution retained by NR. Poll the exact recording, never a view.
    if (!g_nrGpuWork.CanResetRecording(identity)) return failure("gpu-recording-pending", E_PENDING);
    auto result = allocator->Reset();
    if (FAILED(result)) return failure("allocator-reset", result);
    result = cmd->Reset(allocator, nullptr);
    if (FAILED(result)) return failure("list-reset", result);
    FinishedPictureResetCommandList(identity); // idempotent with the real Reset hook
    if (g_nrGpuWork.Watches(identity)) return failure("reset-notification", E_FAIL);
    result = cmd->Close(); // leave an empty, closed list; never submit it
    if (FAILED(result)) return failure("empty-list-close", result);
    TickNrRetired();
    return S_OK;
}

namespace Late
{
// Caller holds g_nrMutex, before selecting/recording a new private endpoint.
// A completed but idle pool slot may never be selected again. Its executable
// generation still pins parked model/scratch snapshots until a real Reset closes it.
// Poll only; borrowed producer/game lists and uncertain submissions stay owned.
// A source rollover excludes the list about to be reset by the normal endpoint.
void RetireCompletedPrivateRecordings(const Slot* nextRecording = nullptr)
{
    const auto uses = g_nrGpuWork.Snapshot();
    unsigned retired = 0;
    for (auto* group : { &slots, &freshColorSlots })
        for (auto& slot : *group)
        {
            if (&slot == nextRecording || slot.pending || slot.quarantined || !slot.submitted || !slot.backBufferIdentity ||
                !slot.commands || !slot.allocator || !slot.fence || !slot.done || !Finished(slot)) continue;
            auto* identity = DetailReuse::RealSubmittedCommands(slot.commands.Get());
            if (!DlssNrGpuLifetime::SameDevice(slot.commands.Get(), slot.allocator.Get())) continue;
            bool open = false, complete = true;
            for (const auto& use : uses)
            {
                if (!use || use->listOwner.Get() != identity) continue;
                open |= !use->closed;
                if (use->quarantined || use->discarded || !use->submitted || !use->GpuComplete())
                { complete = false; break; }
            }
            if (!open || !complete) continue;
            // Both the slot's final signal and every actual NR execution have
            // finished. Reset only this pool's own allocator/list, never a
            // captured producer. GPU completion alone does not close the token.
            if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr)))
            {
                slot.quarantined = true;
                LOG_WARN("DLSS-NR private recording Reset failed during resource retirement; retaining GPU owners");
                continue;
            }
            FinishedPictureResetCommandList(identity); // idempotent if the Reset hook already notified
            slot.backBufferIdentity = 0;
            if (g_nrGpuWork.Watches(identity) || FAILED(slot.commands->Close()))
            {
                slot.quarantined = true;
                LOG_WARN("DLSS-NR private recording closure failed during resource retirement; slot quarantined");
            }
            else ++retired;
        }
    // Ordinary source rollover is not a resource-rebuild event or a per-frame log.
    if (retired && nextRecording == nullptr)
        LOG_INFO("DLSS-NR closed {} completed private recordings for NR resource retirement", retired);
    TickNrRetired(); // unchanged Token::Complete release gate
}

// Model ownership can move from Present back to a direct source evaluation.
// The old private endpoint may never be selected again, so its idle executable
// recordings must keep retiring at the new endpoint while a rebuild waits.
void PrepareDirectEvaluation(bool sourceOutput)
{
    Cancel();
    if (sourceOutput && g_nr.feature == nullptr)
        RetireCompletedPrivateRecordings();
}

bool AcquireExclusiveModel(const DlssNrGpuLifetime::Use& recording)
{
    if (g_exclusiveModelRecording && g_exclusiveModelRecording != recording && !g_exclusiveModelRecording->Complete())
        return false;
    if (!DlssNrGpuLifetime::ExclusiveRecording(g_modelRecordings, recording))
    {
        RetireCompletedPrivateRecordings();
        if (!DlssNrGpuLifetime::ExclusiveRecording(g_modelRecordings, recording)) return false;
    }
    g_exclusiveModelRecording = recording;
    return true;
}

} // namespace Late

bool WaitForFinishedPicture()
{
    // The wrapper holds Capture::ResizeScope until the real resize returns.
    // The owned Late endpoint takes its matching PresentScope before GetBuffer.
    // Keep inspecting generations even if NR/tracking has since been disabled.
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    // Resize may replace every buffer even when its dimensions are unchanged.
    // Restart only preparation eligibility; all existing waits/owners remain below.
    ++Late::sourceDiagnosticGeneration; // no resource or work-admission authority
    if (Late::IsZzzProcess()) Late::zzzPreparation.Restart();
    Late::InvalidateZzzSource();
    if (Late::pictureQuarantined) return false;
    constexpr size_t ownedCount = std::tuple_size_v<decltype(Late::slots)> +
                                  std::tuple_size_v<decltype(Late::freshColorSlots)>;
    std::array<Late::Slot*, ownedCount> owned {};
    std::array<bool, ownedCount> discard {};
    size_t next = 0;
    for (auto* group : { &Late::slots, &Late::freshColorSlots })
        for (auto& slot : *group)
        {
            owned[next] = &slot;
            // Do not let Cancel erase an unsubmitted/uncertain producer recording.
            if (slot.quarantined || (slot.pending && !slot.submitted) || !slot.nrFilter.DepthSafeToRelease()) return false;
            if (TouchedBackBuffer(slot.ready, slot.done))
            {
                if (!slot.submitted || !slot.commands || !slot.allocator || !slot.fence) return false;
                discard[next] = slot.backBufferIdentity != 0;
            }
            ++next;
        }

    // Snapshot aliases the real R591 tokens; it does not create or close a use.
    // A borrowed game/native list must be reset by its owner, never here.
    const auto snapshot = g_nrGpuWork.Snapshot();
    DlssNrGpuLifetime::Uses uses;
    for (const auto& use : snapshot)
    {
        if (!use) return false;
        size_t index = owned.size();
        for (size_t i = 0; i < owned.size(); ++i)
            if (owned[i]->commands &&
                DetailReuse::RealSubmittedCommands(owned[i]->commands.Get()) == use->listOwner.Get())
            {
                if (index != owned.size()) return false; // ambiguous ownership
                index = i;
            }
        // A NativeProducer/game generation has its own picture domain. Only a
        // token actually retaining a Late backbuffer is affected by this closure.
        bool affected = index != owned.size();
        if (!affected)
            for (const auto& owner : use->owners)
                for (const auto* slot : owned)
                    if (slot->backBufferIdentity &&
                        reinterpret_cast<uintptr_t>(owner.Get()) == slot->backBufferIdentity) affected = true;
        if (!affected) continue;
        // Affected foreign/unknown ownership, quarantine and pending recording
        // remain refusals. Never Reset/Close the NativeProducer or a game list.
        if (index == owned.size() || !use->listOwner || use->quarantined || !use->submitted ||
            use->discarded || !owned[index]->submitted || !owned[index]->backBufferIdentity) return false;
        uses.push_back(use);
        if (!use->closed) discard[index] = true;
        bool submitted = false;
        for (const auto& execution : use->executions)
        {
            if (!execution.queue) continue;
            submitted = true;
            if (!execution.fence || !execution.target ||
                !DlssNrGpuLifetime::SameDevice(use->listOwner.Get(), execution.queue.Get()) ||
                !DlssNrGpuLifetime::SameDevice(use->listOwner.Get(), execution.fence.Get()) ||
                use->listOwner->GetType() != execution.queue->GetDesc().Type) return false;
        }
        if (!submitted) return false;
    }
    for (size_t i = 0; i < owned.size(); ++i)
        if (discard[i] && (!owned[i]->commands || !owned[i]->allocator ||
            !DlssNrGpuLifetime::SameDevice(owned[i]->commands.Get(), owned[i]->allocator.Get()))) return false;

    // One bounded wait budget, always followed by an exact completed-value check.
    // Timeout, device loss and missing fences are refusals, never completion.
    const auto started = GetTickCount64();
    const auto waitExact = [started](ID3D12Fence* fence, UINT64 target) {
        if (!fence || !target) return false;
        const auto before = fence->GetCompletedValue();
        if (before == UINT64_MAX) return false;
        if (before >= target) return true;
        const auto elapsed = GetTickCount64() - started;
        if (elapsed >= 5000) return false;
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) return false;
        const bool signalled = SUCCEEDED(fence->SetEventOnCompletion(target, event)) &&
            WaitForSingleObject(event, static_cast<DWORD>(5000 - elapsed)) == WAIT_OBJECT_0;
        CloseHandle(event);
        const auto after = fence->GetCompletedValue();
        return signalled && after != UINT64_MAX && after >= target;
    };
    for (const auto* slot : owned)
        // Preserve the capture-only producer/present wait-cycle exclusion.
        if (TouchedBackBuffer(slot->ready, slot->done) && !waitExact(slot->fence.Get(), slot->done)) return false;
    for (const auto& use : uses)
    {
        for (const auto& execution : use->executions)
            if (execution.queue && !waitExact(execution.fence.Get(), execution.target)) return false;
        if (!use->GpuComplete()) return false;
    }

    // Only our private Late lists reach here, with every exact GPU use finished.
    // Real Reset discards the executable generation; the canonical callback then
    // closes its token and retires owners through R591's unchanged Complete gate.
    for (size_t i = 0; i < owned.size(); ++i)
    {
        if (!discard[i]) continue;
        auto& slot = *owned[i];
        auto* identity = DetailReuse::RealSubmittedCommands(slot.commands.Get());
        if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return false;
        FinishedPictureResetCommandList(identity); // idempotent fallback if the real Reset hook already notified
        if (g_nrGpuWork.Watches(identity)) return false;
        slot.backBufferIdentity = 0; // actual Reset discarded this private recording
        if (FAILED(slot.commands->Close()))
        {
            slot.quarantined = true; // the new empty recording has unknown state
            return false;
        }
    }
    for (const auto& use : uses)
        if (!use->Complete()) return false;
    for (auto& slot : Late::slots) slot.zzzOutput.Reset();
    Late::Cancel();
    return true;
}

std::string FinishedPictureStatus()
{
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    return Late::status;
}

static void FinishedPictureSubmittedReal(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
                                        const ExternalSrTiming::Batch& sr)
{
    // Every submit in the process comes here, on any thread: only one with a list NR recorded on takes the lock NR
    // holds while it records (DlssNr_WatchedLists.h)
    const auto watched = reinterpret_cast<const void* const*>(lists);
    bool captureWatched = false;
    for (UINT i = 0; i < count; ++i)
        captureWatched |= DlssNrCurrentOutput::Capture::Instance().Watches(lists[i]);
    if (!DlssNrWatchedLists::Any(count, watched) && !captureWatched) return;

    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);

    // Never unwatch an executable tracked generation between callbacks: another
    // thread's real Execute must not slip through a transient Remove/Add window.
    for (UINT i = 0; i < count; ++i)
        if (!g_nrGpuWork.Watches(lists[i]) && !Late::guideCopies.Watches(lists[i])) DlssNrWatchedLists::Remove(1, watched + i);
    Late::guideCopies.Submitted(queue, count, lists);
    g_nrGpuWork.Submitted(queue, count, lists);
    DlssNrGuideObservation::Poll();
    // Keep observing this executable generation until an actual successful Reset,
    // even after its first fence completes and even when detail reuse is disabled.
    for (UINT i = 0; i < count; ++i)
        if (g_nrGpuWork.Watches(lists[i])) DlssNrWatchedLists::Add(lists[i]);
    DlssNrCurrentOutput::Capture::Instance().Submitted(Late::RealQueue(queue), count, lists);
    if (g_gpuTime) g_gpuTime->Submitted(queue, count, lists);
    if (g_externalSrTime)
    {
        std::lock_guard timerLock(g_externalSrMutex);
        for (const auto& stamp : sr)
            if (stamp.generation && std::find(lists, lists + count, stamp.list) != lists + count)
                g_externalSrTime->Submitted(queue, 1, &stamp.list, stamp.generation);
    }
    if (g_ngxTime) g_ngxTime->Submitted(queue, count, lists);
    for (auto& timer : g_layerTime) if (timer) timer->Submitted(queue, count, lists);
    // Reuse's coverage readbacks: a copy is safe to read once the list it was recorded on has been executed.
    DetailReuse::Submitted(queue, count, lists);
    DetailHistory::Submitted(queue, count, lists);
    g_reconstructV2.OnSubmitted(Late::RealQueue(queue), count, lists,
        [](ID3D12CommandList* l) { return DetailReuse::RealSubmittedCommands(l); });
    SceneCut::Submitted(queue, count, lists); // the scene-cut flag's readbacks, the same way
    if (!Late::tracking.load()) return;
    for (auto& slot : Late::slots)
        if (slot.pending && !slot.submitted)
            for (UINT i = 0; i < count; ++i)
                if (lists[i] == slot.producer)
                {
                    // Signal after ExecuteCommandLists, never when merely recording the copy.
                    slot.submitted = true;
                    slot.producerQueue = Late::RealQueue(queue);
                    if (FAILED(queue->Signal(slot.fence.Get(), slot.ready)))
                    {
                        // The copy already executed. Keep its unsignalled fence protecting
                        // the slot instead of treating this as a discarded recording.
                        slot.pending = false;
                        Late::Say("The graphics queue stopped. Restart the game to retry.");
                    }
                    break;
                }
}

thread_local uint64_t finishedPictureSubmitCallbacks = 0;
GuideCapture::ExecutionReceipt FinishedPictureSubmitting(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists)
{
    GuideCapture::ExecutionReceipt receipt;
    if(!queue||!lists)return receipt;
    ID3D12CommandQueue* realQueue=nullptr;
    if(Util::CheckForRealObject(__FUNCTION__,queue,(IUnknown**)&realQueue))queue=realQueue;
    std::array<ID3D12CommandList*,16> realLists{};
    for(UINT offset=0;offset<count;){
        const UINT batch=(std::min)(count-offset,static_cast<UINT>(realLists.size()));
        for(UINT i=0;i<batch;++i)realLists[i]=DetailReuse::RealSubmittedCommands(lists[offset+i]);
        const auto part=GuideCapture::Executing(queue,batch,realLists.data());
        ExternalSrSubmitting(realLists.data(), batch, receipt.sr);
        for(size_t n=0;n<receipt.preview.size();++n)if(part.preview[n])receipt.preview[n]=part.preview[n];
        for(size_t n=0;n<receipt.offline.size();++n)if(part.offline[n])receipt.offline[n]=part.offline[n];
        offset+=batch;
    }
    return receipt;
}
uint64_t FinishedPictureSubmissionCallbacks() noexcept { return finishedPictureSubmitCallbacks; }
void FinishedPictureSubmitted(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
                              const GuideCapture::ExecutionReceipt& receipt)
{
    ++finishedPictureSubmitCallbacks;
    if (queue == nullptr || lists == nullptr) return;
    ID3D12CommandQueue* realQueue = nullptr;
    if (Util::CheckForRealObject(__FUNCTION__, queue, (IUnknown**) &realQueue)) queue = realQueue;
    // Canonicalize before the watched-list gate. Recording stores real identities;
    // a Streamline proxy passed to ExecuteCommandLists must reach the same owner.
    // Bounded stack chunks avoid heap allocation on the process-wide submit hook.
    std::array<ID3D12CommandList*, 16> realLists {};
    for (UINT offset = 0; offset < count;)
    {
        const UINT batch = (std::min)(count - offset, static_cast<UINT>(realLists.size()));
        for (UINT i = 0; i < batch; ++i)
            realLists[i] = DetailReuse::RealSubmittedCommands(lists[offset + i]);
        // Sampler ownership is independent of NR watchers (including FG-only
        // recordings and a delayed post arriving after successful Reset).
        GuideCapture::Submitted(queue,batch,realLists.data(),receipt);
        FinishedPictureSubmittedReal(queue, batch, realLists.data(), receipt.sr);
        offset += batch;
    }
}

void FinishedPictureColorSpace(IDXGISwapChain* swapchain, DXGI_COLOR_SPACE_TYPE colorSpace)
{
    SwapchainColorSpace::Write(swapchain, colorSpace);
}

static void ApplyToFinishedPictureInternal(IDXGISwapChain* swapchain, ID3D12CommandQueue* queue, bool dx11Bridge,
                                          ID3D12CommandQueue* orderedProducerQueue = nullptr,
                                          IDXGISwapChain* unmodifiedCopySource = nullptr,
                                          const GuideSourceMetadata::Ptr& selectedSource = nullptr,
                                          DlssNrCurrentOutput::BridgeSourceObservation* observation = nullptr)
{
    const auto endpointMicroseconds = ZzzFinishedResidual::TickMicroseconds();
    if (observation) observation->endpointUs = endpointMicroseconds;
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    using Fb16Reason = ZzzFinishedResidual::PresentReason;
    Late::NativeFb16Observation fb16Observation;
    const bool resident = Late::ForceNRResident();
    // Only the source bridge owns recovery. Child Presents cannot consume it.
    if (dx11Bridge) Late::residentRecovery.Enable(resident);
    FramePipeline::NrResident::Recovery unrelatedRecovery;
    FramePipeline::NrResident::Recovery::Attempt residentAttempt(
        dx11Bridge ? Late::residentRecovery : unrelatedRecovery);
    Late::finishedPictureOutcome = {};
    Late::finishedPictureOutcome.presentEpoch = State::Instance().frameCount;
    Late::finishedPictureOutcome.endpointSerial = ++Late::finishedPictureEndpointSerial;
    Late::finishedPictureOutcome.bridgeEndpoint = dx11Bridge;
    Late::finishedPictureOutcome.thread = GetCurrentThreadId();
    Late::finishedPictureOutcome.swapchain = DlssNrFgTrace::Identity(swapchain);
    Late::finishedPictureOutcome.owner = Late::finishedPictureOutcome.swapchain;
    Late::finishedPictureOutcome.queue = DlssNrFgTrace::Identity(queue);
    Late::finishedPictureOutcome.producerQueue = DlssNrFgTrace::Identity(orderedProducerQueue);
    Late::finishedPictureOutcome.reason = FinishedPictureReason::InvalidEndpoint;
    const bool nativeZzzSourcePresent = !dx11Bridge && SourcePresent::Scope::Active() && Late::IsZzzProcess();
    auto& reconstructionTiming = Late::reconstructionTiming;
    Late::ReconstructionTimingAttempt timingAttempt {nativeZzzSourcePresent &&
        reconstructionTiming.source.endpoint == Late::finishedPictureOutcome.owner &&
        Late::zzzSource.attempt != Late::zzzSource.claimedAttempt};
    // Physical quarantine outlives stage selection and is checked before any
    // current-color capture, native-return shortcut or later NR read.
    if (HoYoShade::ColorConsumers(swapchain) != HoYoShade::ConsumerAccess::Safe)
    {
        Late::finishedPictureOutcome.result = FinishedPictureResult::FailedUncertain;
        Late::finishedPictureOutcome.reason = FinishedPictureReason::InputNotReady;
        return;
    }
    // Share R600's resize admission for the entire real NR endpoint, including
    // local backbuffer COM owners. The wrapper keeps ResizeScope after our mutex
    // is released; no new owned Late generation may enter that resize window.
    DlssNrCurrentOutput::Capture::PresentScope presentAdmission;
    if (!presentAdmission)
    {
        Late::finishedPictureOutcome.reason = FinishedPictureReason::InputNotReady;
        return;
    }
    // Bind the real current color even for a disabled/no-input return. Failed
    // endpoint queries retain zero identities; no successful result is invented.
    if(swapchain && queue) {
        Late::ComPtr<IDXGISwapChain3> endpoint;Late::ComPtr<ID3D12Resource> currentColor;Late::ComPtr<ID3D12Device> endpointDevice;
        if(SUCCEEDED(swapchain->QueryInterface(IID_PPV_ARGS(&endpoint))) &&
           SUCCEEDED(endpoint->GetBuffer(endpoint->GetCurrentBackBufferIndex(),IID_PPV_ARGS(&currentColor))) &&
           SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&endpointDevice)))) {
            Late::finishedPictureOutcome.color = DlssNrFgTrace::Identity(currentColor.Get());
            Late::finishedPictureOutcome.device = DlssNrFgTrace::Identity(endpointDevice.Get());
        }
    }
    if(dx11Bridge && (!queue || queue->GetDesc().Type!=D3D12_COMMAND_LIST_TYPE_DIRECT))return;
    // This endpoint reports the current interop copy. Scene NR was already
    // recorded by successful SR; repeated Presents only copy game composition.
    if (UsesSourceOutput())
    {
        Late::finishedPictureOutcome.reason = FinishedPictureReason::None;
        return;
    }
    Late::finishedPictureOutcome.reason = FinishedPictureReason::NoCurrentInput;
    if (g_nr.feature == nullptr && !g_nrGpuWork.Empty())
        Late::RetireCompletedPrivateRecordings();
    // A physical/generated interop Present is not a new StarRail source picture.
    // Reject that generic entry before it can erase the bridge's coverage.
    if (!dx11Bridge && Late::BridgeContinuationEnabled() &&
        State::Instance().swapchainInteropApi == SwapchainInteropApi::Dx11wDx12) {
        Late::finishedPictureOutcome.reason=FinishedPictureReason::InvalidEndpoint;return;
    }
    const auto bridgePresent = dx11Bridge ? ++Late::bridgePresentSequence : 0;
    const bool persistentBridge = dx11Bridge && Late::BridgeContinuationEnabled();
    if (!persistentBridge) Late::bridgeCoverage = {};
    const auto modelEpoch = persistentBridge ? Late::bridgeSubmission.Token() : 0;
    if (persistentBridge && !modelEpoch) {
        Late::finishedPictureOutcome.result=FinishedPictureResult::FailedUncertain;
        Late::finishedPictureOutcome.reason=FinishedPictureReason::SubmissionFailed;
        return; // failed submission resources stay pinned
    }
    const bool diagnosticOnly=dx11Bridge && GuideCapture::Wanted(GuideCapture::Stream::Source) && !Config::Instance()->DlssNrEnabled.ObservedValue();
    if ((!Config::Instance()->DlssNrFinishedPicture.value_or_default() ||
        !Config::Instance()->DlssNrEnabled.ObservedValue()) && !diagnosticOnly)
    {
        Late::finishedPictureOutcome.reason=FinishedPictureReason::Disabled;
        if (!dx11Bridge && Late::IsZzzProcess()) Late::zzzPreparation.Restart();
        Late::Cancel();
        return;
    }
    const auto api = State::Instance().swapchainInteropApi;
    if (!swapchain || !queue || (dx11Bridge ? api != SwapchainInteropApi::Dx11wDx12 : api != SwapchainInteropApi::None)) {
        Late::finishedPictureOutcome.reason=FinishedPictureReason::InvalidEndpoint;return;
    }
    const auto& fb16Config = *Config::Instance();
    const auto& sourceClock = Late::zzzSource;
    const bool observeNativeFb16 = nativeZzzSourcePresent &&
        ZzzFinishedResidual::SelectedRoute() == ZzzFinishedResidual::Route::NativeDx12 &&
        Late::ReconstructionFilterEnabled(fb16Config);
    fb16Observation.queue = reinterpret_cast<uintptr_t>(Late::RealQueue(queue));
    const bool ownsNativeFb16Observation = Late::zzzPreparation.endpointKnown &&
        Late::zzzPreparation.endpoint == DlssNrFgTrace::Identity(swapchain) &&
        Late::zzzPreparation.queue == fb16Observation.queue;
    fb16Observation.endpoint = Late::finishedPictureOutcome.owner;
    const bool observeKnownNativeEndpoint = ZzzFinishedResidual::ObserveNativeEndpoint(observeNativeFb16,
        ownsNativeFb16Observation, sourceClock.attempt, sourceClock.claimedAttempt);
    if (observeKnownNativeEndpoint && !FreshSuccessfulSource(sourceClock.attempt, sourceClock.completedAttempt,
                                                        sourceClock.claimedAttempt, sourceClock.succeeded))
        fb16Observation.reason = Fb16Reason::SourceUnavailable;
    if (!dx11Bridge && Late::PausedForGameFrameGeneration() && !Late::ZzzGameFrameGenerationStale())
    {
        Late::Cancel(!Late::ComposeOnGameFg());
        Late::stillRendering = 0;
        if (!Late::ComposeOnGameFg()) Late::Say(Late::pausedForGameFg);
        return;
    }
    Late::ComPtr<IDXGISwapChain3> sc;
    Late::ComPtr<ID3D12Resource> color;
    Late::ComPtr<ID3D12Device> currentDevice;
    UINT bufferIndex = 0;
    if (FAILED(swapchain->QueryInterface(IID_PPV_ARGS(&sc))) ||
        FAILED(sc->GetBuffer(bufferIndex = sc->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color))) ||
        FAILED(queue->GetDevice(IID_PPV_ARGS(&currentDevice))) ||
        (Late::device && currentDevice != Late::device)) {
        Late::finishedPictureOutcome.reason=FinishedPictureReason::InvalidEndpoint;return;
    }
    if (!Late::device)
    {
        // Start before the first successful DLSS capture using this real source endpoint.
        if (!resident || !dx11Bridge || !orderedProducerQueue ||
            FAILED(currentDevice->GetDeviceRemovedReason())) return;
        Late::ComPtr<ID3D12Device> colorDevice, producerDevice;
        if (FAILED(color->GetDevice(IID_PPV_ARGS(&colorDevice))) ||
            FAILED(orderedProducerQueue->GetDevice(IID_PPV_ARGS(&producerDevice))) ||
            colorDevice != currentDevice || producerDevice != currentDevice) return;
        Late::device = currentDevice;
        Late::tracking.store(true);
        ResTrack_Dx12::HookLateNrQueue(Late::device.Get());
    }
    Late::finishedPictureOutcome.swapchain = DlssNrFgTrace::Identity(swapchain);
    Late::finishedPictureOutcome.color = DlssNrFgTrace::Identity(color.Get());
    Late::finishedPictureOutcome.queue = DlssNrFgTrace::Identity(queue);
    const auto desc = color->GetDesc();
    const auto colorSpace = SwapchainColorSpace::ForPicture(swapchain, desc.Format, unmodifiedCopySource);
    const bool screenPq = colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    const bool screenScrgb = colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    const bool screenSdr = colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    // [DlssNr] ColourEncoding: Auto keeps the colour-space rule; a forced choice picks the path, which is what lets
    // an FP16 buffer that holds gamma values through as SDR (DlssNr_ColourEncoding.h).
    using DlssNrColourEncoding::Screen;
    const auto screenChoice = DlssNrColourEncoding::ResolveFinished(
        Config::Instance()->DlssNrColourEncoding.value_or_default(), screenPq || screenScrgb || screenSdr,
        screenPq ? Screen::Pq : screenScrgb ? Screen::Scrgb : Screen::Sdr,
        desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT,
        desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM);
    DlssNr::ReportColourEncoding(screenChoice.choice, DiagFormatName(desc.Format), "finished picture");
    if (!screenChoice.supported)
    {
        fb16Observation.publish = observeKnownNativeEndpoint;
        fb16Observation.reason = Fb16Reason::Format;
        Late::finishedPictureOutcome.reason=FinishedPictureReason::UnsupportedColour;
        Late::Cancel();
        Late::Say("This screen colour format is not supported.");
        return;
    }
    const bool pq = screenChoice.screen == Screen::Pq;
    const bool scrgb = screenChoice.screen == Screen::Scrgb;
    const auto epoch = State::Instance().frameCount;
    const bool residualOnly = !diagnosticOnly && (Config::Instance()->DlssNrRunBeforeSr.value_or_default() ||
                              Config::Instance()->DlssNrDeferredDlss.value_or_default());
    const bool nativeStarRail = dx11Bridge && !residualOnly && Late::IsStarRailProcess();
    const bool directDlssScene = dx11Bridge && !residualOnly && Late::DirectDlssSceneBridgeEnabled();
    const bool bridgeScene = nativeStarRail || directDlssScene;
    const bool nativeZzz = !dx11Bridge && !residualOnly && Late::IsZzzProcess();
    using ResidualRoute = ZzzFinishedResidual::Route;
    const auto residualRoute = ZzzFinishedResidual::SelectedRoute();
    const auto endpointRoute = dx11Bridge ? ResidualRoute::Dx11Bridge : ResidualRoute::NativeDx12;
    const bool displayRoute = residualRoute == endpointRoute;
    const bool zzzReceiptRoute = !dx11Bridge && !residualOnly && Late::NativeDisplayReceiptSelected() && Late::zzzSource.routeActive;
    if (zzzReceiptRoute) Late::finishedPictureOutcome.sceneAttempt = Late::zzzSource.attempt;
    const auto captureEpoch = zzzReceiptRoute ? Late::zzzSource.ordinal :
        persistentBridge && !residualOnly ? Late::bridgeSourceEpoch : epoch;
    const bool nativeFreshColorRoute = nativeStarRail || nativeZzz;
    auto* presentQueue = Late::RealQueue(queue);
    auto* orderedProducer = orderedProducerQueue ? Late::RealQueue(orderedProducerQueue) : nullptr;
    if (zzzReceiptRoute && State::Instance().currentFG != nullptr &&
        (State::Instance().externalFrameGeneration || State::Instance().activeFgInput != FGInput::Upscaler ||
         State::Instance().activeFgOutput != FGOutput::DLSSG ||
         State::Instance().currentFGSwapchain != swapchain))
    {
        // This receipt has no authority on an unrelated endpoint or provider route.
        Late::finishedPictureOutcome.reason = FinishedPictureReason::InvalidEndpoint;
        return;
    }
    fb16Observation.publish = observeKnownNativeEndpoint;
    // StarRail can leave a completed fresh-color list idle after native guides
    // return. Its executable recording still pins old model/reuse allocations,
    // even while the current model remains active. Close only owned,
    // completed private lists before selecting/recording this source picture;
    // captured producer/game lists and incomplete uses keep their owners.
    if (nativeStarRail && persistentBridge && orderedProducer != nullptr &&
        !g_nrGpuWork.Empty() && (g_nr.feature == nullptr || DetailReuse::HasParkedAllocations()))
        Late::RetireCompletedPrivateRecordings();
    // No fresh-slot allocation, allocator Reset, filter work, conversion or model
    // creation has happened at this point. A defer is an ordinary NR NoWrite; the
    // caller continues the original SR/FG inputs and its normal Present sequence.
    if (nativeZzz && !Late::zzzPreparation.AtEndpoint(DlssNrFgTrace::Identity(swapchain), presentQueue, desc))
    {
        if (nativeZzzSourcePresent) reconstructionTiming.Clear();
        fb16Observation.reason = Fb16Reason::Preparation;
        Late::finishedPictureOutcome.reason = FinishedPictureReason::InputNotReady;
        Late::reset = true;
        Late::Say("Deferring ZZZ NR preparation until the SR source is stable.");
        return;
    }
    if (zzzReceiptRoute && !FreshSuccessfulSource(Late::zzzSource.attempt, Late::zzzSource.completedAttempt,
                                                  Late::zzzSource.claimedAttempt, Late::zzzSource.succeeded))
    {
        // A physical/generated Present is not a new successful source. No second
        // NR/flow recording on the same source, and no guess during an active SR.
        Late::finishedPictureOutcome.reason = FinishedPictureReason::NoCurrentInput;
        return;
    }
    if (nativeFreshColorRoute && Late::nativeSizing.valid &&
        (Late::nativeSizing.owner != DlssNrFgTrace::Identity(swapchain) ||
         Late::pictureQueue.Get() != presentQueue || Late::nativeSizing.colorFormat != desc.Format ||
         Late::nativeSizing.frame.OutputWidth != desc.Width || Late::nativeSizing.frame.OutputHeight != desc.Height))
        Late::nativeSizing.valid = false; // scalar invalidation; in-flight slot resources retain their fences
    // Coverage is local to the successful final-picture owner, shape and presentation queue.
    if (persistentBridge && Late::bridgeCoverage.valid &&
        (Late::bridgeCoverage.owner != DlssNrFgTrace::Identity(swapchain) ||
         Late::pictureQueue.Get() != presentQueue || Late::pictureFormat != desc.Format ||
         Late::bridgeCoverage.width != desc.Width || Late::bridgeCoverage.height != desc.Height ||
         captureEpoch < Late::bridgeCoverage.epoch))
        Late::bridgeCoverage = {};
    std::array<FinishedInput, std::tuple_size_v<decltype(Late::slots)>> inputs {};
    uint64_t latestNativeSerial = 0;
    if (bridgeScene)
        for (const auto& current : Late::slots)
            if (current.pending && current.dx11Bridge && !current.residualOnly &&
                current.sourceEpoch == captureEpoch)
                latestNativeSerial = std::max(latestNativeSerial, current.serial);
    for (size_t i = 0; i < Late::slots.size(); ++i)
    {
        auto& slot = Late::slots[i];
        if (!slot.pending || !slot.submitted)
            continue;
        // A delayed recording already covered by this owner cannot own the newer picture.
        if (persistentBridge && Late::CoveredBySuccessfulBridge(slot, captureEpoch, DlssNrFgTrace::Identity(swapchain)))
        {
            Late::RetireCapture(slot, captureEpoch, DlssNrFgTrace::Identity(swapchain));
            continue;
        }
        const bool zzzIdentity = zzzReceiptRoute && Late::zzzSource.succeeded &&
            slot.zzzAttempt == Late::zzzSource.completedAttempt && slot.zzzOrdinal != 0 &&
            slot.zzzOrdinal == captureEpoch && slot.zzzProducer.Get() == slot.producer;
        if ((zzzReceiptRoute && !zzzIdentity) || (!zzzReceiptRoute &&
            (captureEpoch < slot.sourceEpoch || captureEpoch - slot.sourceEpoch > 1 ||
             (dx11Bridge && captureEpoch != slot.sourceEpoch))))
        {
            Late::RetireCapture(slot, captureEpoch, DlssNrFgTrace::Identity(swapchain));
            continue;
        }
        const bool bridgeOrdered = BridgeProducerOrdered(slot.dx11Bridge, slot.bridgeOutputHandoff,
                                                         dx11Bridge && orderedProducer != nullptr,
                                                         slot.producerQueue.Get() == orderedProducer);
        const bool nativeIdentity = Late::NativeCaptureIdentityMatches(slot, captureEpoch, bridgeOrdered);
        inputs[i] = { (!bridgeScene || (nativeIdentity && slot.serial == latestNativeSerial)) && slot.dx11Bridge == dx11Bridge && slot.residualOnly == residualOnly && slot.frame.OutputWidth == desc.Width &&
                          slot.frame.OutputHeight == desc.Height,
                      slot.serial, slot.producerQueue.Get() == presentQueue || bridgeOrdered, slot.fence->GetCompletedValue(),
                      slot.ready };
    }
    // Native presents cannot wait on pending work from another queue. The explicit DX11 bridge
    // handoff is already ordered by its producer->DX11->copy->present chain.
    size_t index = 0;
    const auto pick = PickFinishedInput(inputs.data(), inputs.size(), index);
    // Per-present counters distinguish missing captures from completion skips and model bypass.
    // Log once per 300 bridge presents; no GPU readback or waiting is introduced.
    static uint64_t bridgePresents = 0, bridgeMissing = 0, bridgeNotReady = 0, bridgeRan = 0, bridgeBypass = 0;
    if (dx11Bridge)
    {
        ++bridgePresents;
        bridgeMissing += pick == FinishedPick::None;
        bridgeNotReady += pick == FinishedPick::NotReady;
        if (bridgePresents % 300 == 0)
            LOG_INFO("DLSS-NR bridge continuity: presents={} missing={} notReady={} applied={} bypass={} epoch={}",
                     bridgePresents, bridgeMissing, bridgeNotReady, bridgeRan, bridgeBypass, epoch);
    }
    const bool orderedFreshColor = (nativeStarRail && persistentBridge && orderedProducer != nullptr) || nativeZzz;
    const auto residentInput = pick == FinishedPick::None ? FramePipeline::NrResident::Input::Missing :
        inputs[index].completed == UINT64_MAX ? FramePipeline::NrResident::Input::DeviceRemoved :
        pick == FinishedPick::Ready ? FramePipeline::NrResident::Input::Ready : FramePipeline::NrResident::Input::Pending;
    const bool freshColorFallback = FramePipeline::NrResident::UseFreshColor(
        residentInput, resident || nativeZzz, true, orderedFreshColor);
    Late::Slot* selected = nullptr;
    if (pick == FinishedPick::None || (pick == FinishedPick::NotReady && freshColorFallback))
    {
        if (nativeFreshColorRoute)
        {
            if (!resident || !Late::freshColorActive) Late::reset = true;
            Late::bridgeCoverage = {};
        }
        if (freshColorFallback)
            selected = Late::AcquireFreshColor(DlssNrFgTrace::Identity(swapchain), desc, presentQueue, dx11Bridge,
                                               nativeZzz || resident);
        if (!selected)
        {
            if (nativeFreshColorRoute) Late::Say("NR bypass: no current capture and no safe fresh-color slot/sizing.");
            if (nativeZzz)
            {
                static uint64_t refusals = 0;
                if (++refusals <= 16 || refusals % 300 == 0)
                    LOG_INFO("DLSS-NR ZZZ fresh-color refusal: count={} pick={} endpoint={} nativeSizing={} freshActive={}",
                             refusals, static_cast<unsigned>(pick), Late::finishedPictureOutcome.submissionSerial,
                             Late::nativeSizing.valid, Late::freshColorActive);
            }
            if (pick == FinishedPick::None) return;
        }
    }
    if (pick == FinishedPick::NotReady && !selected)
    {
        Late::finishedPictureOutcome.reason=FinishedPictureReason::InputNotReady;
        // Stays pending in case another present of this frame follows; history skips a frame.
        Late::reset = true;
        const auto& input = inputs[index];
        if (!input.sameQueue && input.completed != UINT64_MAX && !Late::loggedCrossQueue)
        {
            Late::loggedCrossQueue = true;
            LOG_INFO("DLSS-NR finished picture: the game renders on a different queue than it presents on; "
                     "frames still rendering at present are skipped instead of waited for");
        }
        // Say changes are logged: only after a sustained run, not on every alternation.
        if (++Late::stillRendering == 120)
            Late::Say("Skipping frames: the game's picture is still rendering when it is presented.");
        return;
    }
    Late::stillRendering = 0;
    auto& slot = selected ? *selected : Late::slots[index];
    const bool currentBridgeCapture = dx11Bridge && bridgeScene && !freshColorFallback &&
        Late::NativeCaptureIdentityMatches(slot, captureEpoch,
            BridgeProducerOrdered(slot.dx11Bridge, slot.bridgeOutputHandoff, orderedProducer != nullptr,
                                  slot.producerQueue.Get() == orderedProducer));
    const auto slotBridgeSource = dx11Bridge && !freshColorFallback ? slot.frame.RawSourceMetadata : GuideSourceMetadata::Ptr{};
    const auto capturedBridgeSource = currentBridgeCapture ? slotBridgeSource : GuideSourceMetadata::Ptr{};
    if (ZzzFinishedResidual::ConflictingBridgeSource(selectedSource.get(), slotBridgeSource.get()))
    {
        Late::reset = true;
        Late::finishedPictureOutcome.reason = FinishedPictureReason::NoCurrentInput;
        auto& stageCapture = DlssNrCurrentOutput::Capture::Instance();
        if (stageCapture.Mode101Requested()) stageCapture.Mode101NotReady("bridge selected a different source");
        return;
    }
    Late::finishedPictureOutcome.submissionSerial=slot.serial;
    Late::finishedPictureOutcome.fence=slot.fence;
    Late::finishedPictureOutcome.fenceValue=slot.ready; // captured work only; not a fabricated new completion
    if (nativeFreshColorRoute && !freshColorFallback)
        Late::RememberNativeSizing(slot, DlssNrFgTrace::Identity(swapchain), desc.Format);
    // Drop other submitted evaluates only when an actual capture owns this picture.
    if (!freshColorFallback)
        for (auto& other : Late::slots)
            if (other.submitted && other.serial <= slot.serial)
                other.pending = false;
    // Source gaps can leave the last history writer on a different, now
    // idle private list. Its GPU fence may be complete while the executable
    // generation is still open: adjacent-source Advance must reject the gap,
    // and Collect must retain the real owners until a successful Reset.
    // Close only completed old private lists through the existing lifecycle.
    // The selected list is reset normally below; producer/game lists are never
    // reset here. History compatibility/adjacency and every GPU gate stay intact.
    if (!freshColorFallback && (DetailReuse::PendingRecordings() != 0 ||
                               DetailHistory::PendingRecordings() != 0))
        Late::RetireCompletedPrivateRecordings(&slot);
    // Claim before any private recording/uncertain queue work. NotReady returns
    // above may retry; a recorded/failing source may not run twice on child Presents.
    if (zzzReceiptRoute) Late::zzzSource.claimedAttempt = Late::zzzSource.completedAttempt;
    // Same queue: orders after the producer's signal. Another queue: already complete, so this never blocks.
    if ((!freshColorFallback && FAILED(queue->Wait(slot.fence.Get(), slot.ready))) ||
        // This seam precedes the new private command list: the queue already
        // orders genuine current-color work (bridge upload + Wait included).
        // Only full FinishedPicture NR consumes this color; residual mode
        // already evaluated NR elsewhere and keeps its previous contract.
        (!diagnosticOnly && !slot.residualOnly && !slot.nrFilter.BeforeNr(swapchain, queue, color.Get(),
            epoch, dx11Bridge, orderedProducerQueue,
            Late::FilterDepthCapture(slot, !freshColorFallback))) ||
        FAILED(slot.allocator->Reset()) ||
        FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr)))
    {
        Late::finishedPictureOutcome.result=FinishedPictureResult::FailedUncertain;
        Late::finishedPictureOutcome.reason=FinishedPictureReason::RecordingFailed;
        Late::finishedPictureOutcome.submissionSerial=slot.serial;
        Late::finishedPictureOutcome.fence=slot.fence;
        Late::finishedPictureOutcome.fenceValue=slot.ready;
        Late::reset = true;
        Late::Say("Could not prepare the finished picture.");
        return;
    }
    // This identity names only the real buffer bound by the new private Late
    // recording. R591 retains it when dispatched; resize never dereferences it.
    slot.backBufferIdentity = reinterpret_cast<uintptr_t>(static_cast<IUnknown*>(color.Get()));
    auto* cmd = slot.commands.Get();
    // The compound condition above proved this exact private Reset succeeded.
    FinishedPictureResetCommandList(DetailReuse::RealTemporalCommands(cmd)); // actual Reset fallback, idempotent with hook
    if (!freshColorFallback && !slot.residualOnly && GuideCapture::OfflineWanted(GuideCapture::Stream::Source)) {
        GuideCapture::Inputs inputs;
        inputs.colour=color.Get(); inputs.depth=slot.depth.Get(); inputs.motion=slot.motion.Get();
        inputs.colourState=D3D12_RESOURCE_STATE_PRESENT;
        inputs.depthState=inputs.motionState=D3D12_RESOURCE_STATE_COPY_DEST;
        inputs.colourRect={0,0,(unsigned)desc.Width,desc.Height};
        inputs.depthRect={slot.frame.DepthSubrectBaseX,slot.frame.DepthSubrectBaseY,
            slot.frame.RenderSubrectWidth,slot.frame.RenderSubrectHeight};
        const auto mw=slot.frame.MotionVectorsLowResolution?slot.frame.RenderSubrectWidth:slot.frame.OutputWidth;
        const auto mh=slot.frame.MotionVectorsLowResolution?slot.frame.RenderSubrectHeight:slot.frame.OutputHeight;
        inputs.motionRect={slot.frame.MotionSubrectBaseX,slot.frame.MotionSubrectBaseY,mw,mh};
        inputs.motionToUvX=mw?slot.frame.MvScaleX/mw:0; inputs.motionToUvY=mh?slot.frame.MvScaleY/mh:0;
        inputs.independentRecording=true;
        auto diagnosticFrame=slot.frame;
        if(bridgeScene){
            diagnosticFrame.NativeSceneRoute=true;
            Late::PopulateNativeSceneContract(diagnosticFrame,slot,captureEpoch,desc,presentQueue,orderedProducer);
        }
        auto stamp=DlssNrGuideObservation::Source(diagnosticFrame);
        stamp.colour=DlssNrGuideObservation::Resource(inputs.colour,inputs.colourRect);
        stamp.depth=DlssNrGuideObservation::Resource(inputs.depth,inputs.depthRect);
        stamp.motion=DlssNrGuideObservation::Resource(inputs.motion,inputs.motionRect);
        stamp.configuration=stamp.configuration*1000003ull^Late::sourceDiagnosticGeneration;
        for (uint64_t part : {uint64_t(desc.Width),uint64_t(desc.Height),uint64_t(desc.Format),
                uint64_t(pq),uint64_t(scrgb),uint64_t(reinterpret_cast<uintptr_t>(presentQueue))})
            stamp.configuration=stamp.configuration*1000003ull^part;
        for (auto* resource : {inputs.depth,inputs.motion}) {
            const auto shape=resource?resource->GetDesc():D3D12_RESOURCE_DESC{};
            for (uint64_t part : {uint64_t(shape.Width),uint64_t(shape.Height),uint64_t(shape.Format),
                    uint64_t(shape.Dimension),uint64_t(shape.DepthOrArraySize),uint64_t(shape.SampleDesc.Count)})
                stamp.configuration=stamp.configuration*1000003ull^part;
        }
        const auto& captureConfig=*Config::Instance();
        for (uint64_t part : {uint64_t(captureConfig.DlssNrDepthTextureFlipY.value_or_default()),
                uint64_t(captureConfig.DlssNrMotionTextureFlipY.value_or_default()),
                uint64_t(captureConfig.DlssNrMotionYInverted.value_or_default())})
            stamp.configuration=stamp.configuration*1000003ull^part;
        // Source data is raw: these are no applied row/sign operations.
        stamp.depthFlip=stamp.motionFlip=stamp.yNegated=false;
        stamp.phaseVerified=false;
        stamp.tick=GuideDiagnostics::Now(); // actual sampling-record time, never completion time
        stamp.colourChoice="current before-NR scene";
        stamp.reason += stamp.addressPhaseKnown?"; canonical colour/raw raster guide phase declared":
            "; calibration unavailable: colour/guide address phase unknown";
        // Unknown scalar/rect fields remain unknown; capture is observational and
        // must not replace absent fields with allocation extents or unit vectors.
        // Unknown metadata can still expose current color, but never pretend a
        // default rect or unknown vector units are a calibrated current guide.
        if (!slot.frame.NativeGuideMetadataKnown) {
            inputs.depth=nullptr; inputs.motion=nullptr;
            stamp.depth.present=stamp.motion.present=false;
        }
        auto* realCaptureList=static_cast<ID3D12GraphicsCommandList*>(DetailReuse::RealTemporalCommands(cmd));
        if (GuideCapture::RecordOffline(GuideCapture::Stream::Source,realCaptureList,inputs,stamp))
            DlssNrWatchedLists::Add(realCaptureList); // includes source-only model-warmup recordings
    }
    if(diagnosticOnly){
        // A diagnostics-only recording reads the exact current source and its
        // retained guides. It never evaluates NR, runs filters, or writes colour.
        if(FAILED(cmd->Close())){slot.quarantined=true;Late::finishedPictureOutcome.reason=FinishedPictureReason::RecordingFailed;return;}
        ID3D12CommandList* lists[]{cmd};slot.done=slot.ready+1;
        const auto callbacks=finishedPictureSubmitCallbacks;
        const auto previewReceipt=FinishedPictureSubmitting(queue,1,lists);queue->ExecuteCommandLists(1,lists);
        slot.submitted=true;
        if(callbacks==finishedPictureSubmitCallbacks)FinishedPictureSubmitted(queue,1,lists,previewReceipt);
        if(FAILED(queue->Signal(slot.fence.Get(),slot.done))){slot.quarantined=true;Late::finishedPictureOutcome.reason=FinishedPictureReason::SubmissionFailed;return;}
        slot.pending=false;Late::reset=true;
        Late::finishedPictureOutcome.result=FinishedPictureResult::NoWrite;
        Late::finishedPictureOutcome.reason=FinishedPictureReason::Disabled;
        return;
    }
    if (freshColorFallback) Late::RecordZeroMotion(slot);
    if (!g_compose)
        g_compose = std::make_unique<DlssNr_Dx12>("Neural Rendering", Late::device.Get());
    const auto before = g_nr.successfulDispatches;
    bool appliedResidual = false;
    bool pqOutputWritten = false;
    bool pictureRecorded = false;
    bool pictureUpdated = false;
    bool pictureFlowValid = false, pictureGuidesBuilt = false;
    bool effectiveModelReset = false, effectiveNativeAuthority = false, residentFlow = false;
    // This is the source picture before fg->Present(), not an SDK child-frame
    // callback. The successful source capture, exact endpoint/shape and actual
    // producer readiness were checked above; feedback only reads THIS raw color.
    const bool zzzExactPicture = zzzReceiptRoute && !freshColorFallback &&
        slot.zzzOrdinal == captureEpoch && slot.zzzAttempt == Late::zzzSource.completedAttempt;
    const bool exactBridgePicture = currentBridgeCapture && unmodifiedCopySource && slot.zzzSource.ngxHandle;
    const bool exactDisplayPicture = ZzzFinishedResidual::AdmitsSource(residualRoute, endpointRoute,
        dx11Bridge ? exactBridgePicture : zzzExactPicture,
        presentQueue && presentQueue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT);
    if (observeNativeFb16 && exactDisplayPicture) fb16Observation.publish = true;
    const auto zzzInterval = Config::Instance()->DlssNrDetailReuseInterval.value_or_default();
    const auto& reconstructionConfig = *Config::Instance();
    const bool zzzReconstruction = displayRoute && Late::ReconstructionFilterEnabled(reconstructionConfig);
    if (!zzzReconstruction)
    {
        Late::zzzDisplay.published = {};
        ZzzFinishedResidual::status.store(ZzzFinishedResidual::Status::Off, std::memory_order_relaxed);
    }
    ZzzFinishedResidual::Source displaySource;
    uint64_t reconstructionTimingGeneration = 0;
    bool displayRecorded = false, displayHistoryUsed = false, displayIncompleteCurrent = false;
    const bool observeZzzHistory = exactDisplayPicture && NrHistoryDebug::Wanted();
    NrHistoryDebug::Frame displayDebug;
    if (observeZzzHistory)
    {
        for (const auto& completion : Late::pictureCompletion)
            if (completion.debugSource && !completion.debugFenceObserved) Late::PictureComplete(completion);
        displayDebug.source = captureEpoch;
        displayDebug.owner = DlssNrFgTrace::Identity(swapchain);
        displayDebug.tick = NrHistoryDebug::Now();
        displayDebug.width = static_cast<unsigned>(desc.Width); displayDebug.height = desc.Height;
        displayDebug.requested = zzzReconstruction;
        displayDebug.reason = reconstructionConfig.DlssNrHoldFrame.value_or_default() ? "mode101-hold-frame" :
            zzzReconstruction ? "mode101-no-current-flow-or-model" : "mode101-off";
    }
    const bool zzzFlowReuseRequested = nativeZzz && zzzExactPicture && !zzzReconstruction &&
        Config::Instance()->DlssNrDetailReuse.value_or_default() && zzzInterval > 1 && zzzInterval <= 8;
    const bool zzzLegacyFlowRequested = !zzzReconstruction &&
        ((reconstructionConfig.DlssNrPresentedTemporalDetail.value_or_default() && zzzInterval == 1) || zzzFlowReuseRequested);
    const bool bucketFormat = screenChoice.choice.encoding == DlssNrColourEncoding::Encoding::Srgb &&
        PresentFb16::Pass::SupportedFormat(desc.Format) && !(desc.Width & 1) && !(desc.Height & 1);
    // Unified NR Reconstruction (ReconstructV2) runs inside g_compose->Dispatch() at model working
    // resolution using NR's own captured depth and motion vectors (zero optical flow, zero full-res copies).
    // Do not engage the legacy bidirectional-optical-flow Present FB16 bypass for NR reconstruction.
    const bool zzzDisplayRequest = false;
    const bool measureReconstruction = observeNativeFb16 && zzzDisplayRequest;
    timingAttempt.invalidate |= measureReconstruction;
    static const auto rejectionGame = GameRouting::IdentifyExecutable(Util::ExePath().native());
    using RejectionVariant = NrRejection::EndpointVariant;
    const auto rejectionVariant = NrRejection::SelectEndpoint(rejectionGame, zzzDisplayRequest, dx11Bridge);
    const bool genshinRejection = rejectionVariant == RejectionVariant::Genshin;
    const bool tuneRejection = rejectionVariant != RejectionVariant::Legacy;
    const auto rejection = tuneRejection ? NrRejection::Read(rejectionGame) : NrRejection::Snapshot{};
    const bool textureHistory = genshinRejection && rejection.textureHistory;
    ID3D12Resource* genshinExplanation = nullptr;
    auto& stageCapture = DlssNrCurrentOutput::Capture::Instance();
    const bool stageCaptureRequested = stageCapture.Mode101Requested();
    const bool encodeGuideReasons = rejection.mode != 0 || (genshinRejection && stageCaptureRequested);
    if (observation) { observation->exactPicture = exactDisplayPicture; observation->requestedFb16 = zzzDisplayRequest; }
    if (stageCaptureRequested && !zzzDisplayRequest)
        stageCapture.Mode101NotReady("mode 101 inactive or no authenticated current source");
    const bool zzzFlowRequested = (zzzDisplayRequest || (nativeZzz && zzzExactPicture && zzzLegacyFlowRequested)) &&
        !(desc.Width & 1) && !(desc.Height & 1); // half-size flow has an exact 2x pixel pitch
    if (slot.residualOnly)
    {
        if (slot.encoded && (slot.encoded->GetDesc().Width != desc.Width ||
            slot.encoded->GetDesc().Height != desc.Height || slot.encoded->GetDesc().Format != desc.Format))
            slot.encoded.Reset();
        if (!slot.encoded)
            slot.encoded.Attach(CreateScratch(Late::device.Get(), desc.Format, (unsigned) desc.Width, desc.Height));
        if (slot.encoded && Config::Instance()->DlssNrApplyModel.value_or_default())
        {
            Barrier(cmd, slot.residual.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            DlssNrConstants apply {};
            apply.Mode = pq ? 4 : scrgb ? 3 : 2;
            apply.Width = (unsigned) desc.Width; apply.Height = desc.Height;
            apply.WhitePoint = slot.frame.PreExposure;
            apply.TransferStrength = slot.sceneLinear ? 1.0f : 0.0f;
            apply.MaxRatio = std::clamp(Config::Instance()->DlssNrMaxRatio.value_or_default(), 1.0f, 8.0f);
            appliedResidual = g_compose->DispatchResidualPass(cmd, apply, color.Get(), nullptr,
                slot.residual.Get(), nullptr, slot.encoded.Get());
            if (appliedResidual)
            {
                Barrier(cmd, slot.encoded.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                cmd->CopyResource(color.Get(), slot.encoded.Get());
                Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                Barrier(cmd, slot.encoded.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PRESENT);
            Barrier(cmd, slot.residual.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        }
    }
    else
    {
        auto frame = slot.frame;
        // The private StarRail list is submitted and fenced on the ordered
        // bridge queue before FG consumes the full-size picture.
        const bool starRailBridgeCompression = nativeStarRail && persistentBridge &&
            orderedProducer && orderedProducer == presentQueue && slot.fence && frame.IndependentCommands;
        const auto* privateRecording = DetailReuse::RealSubmittedCommands(cmd);
        const bool currentDirectBridgeSource = directDlssScene && persistentBridge &&
            exactBridgePicture && capturedBridgeSource && (!selectedSource || selectedSource == capturedBridgeSource) &&
            slot.fence && native::nrfilter::ReadyValueValid(slot.ready, slot.fence->GetCompletedValue());
        const bool orderedBridgeCopy = currentDirectBridgeSource && native::nrfilter::BridgeScope::HasOrderedOriginalCopy(
            swapchain, color.Get(), orderedProducerQueue, queue, epoch);
        const bool privateBridgeList = frame.IndependentCommands && privateRecording && privateRecording != slot.producer;
        const bool sameBridgeQueue = orderedProducer && orderedProducer == presentQueue;
        const bool externalFg = State::Instance().externalFrameGeneration;
        frame.FrameGenerationInput |= dx11Bridge;
        frame.FgCompressionRecording = starRailBridgeCompression || DirectBridgeCompressionRecording(
            currentDirectBridgeSource, privateBridgeList, orderedBridgeCopy, sameBridgeQueue, externalFg);
        if (dx11Bridge && reconstructionConfig.DlssNrSpatialCompression.value_or_default())
        {
            const unsigned mask = unsigned(currentDirectBridgeSource) | (unsigned(privateBridgeList) << 1) |
                (unsigned(orderedBridgeCopy) << 2) | (unsigned(sameBridgeQueue) << 3) | (unsigned(!externalFg) << 4);
            static unsigned lastMask = ~0u;
            if (mask != lastMask)
                LOG_INFO("NR bridge edge admission: sourceEpoch={} globalEpoch={} currentCapture={} privateList={} originalCopyOrdered={} sameRealQueue={} externalFG={} admitted={}",
                    captureEpoch, epoch, currentDirectBridgeSource, privateBridgeList, orderedBridgeCopy, sameBridgeQueue, externalFg, frame.FgCompressionRecording);
            lastMask = mask;
        }
        frame.ColourIsLinearHdr = pq || scrgb;
        frame.InputEncoding = screenChoice.shaderConversion; // gamma 2.2 re-encoded as sRGB by the shared pass
        frame.ColourEncoding = (uint32_t) screenChoice.choice.encoding;
        frame.ColourEncodingForced = !screenChoice.choice.automatic;
        // Absolute display encodings: 203-nit reference white, in 80-nit scRGB units.
        frame.WhitePointOverride = (pq || scrgb) ? 203.0f / 80.0f : 0.0f;
        frame.Reset |= Late::reset || residentAttempt.ResetRequired();
        // Slot selection uses the source-picture epoch above. Model creation and
        // cadence use this endpoint's committed lists even while SR is stopped.
        frame.SubmissionEpoch = persistentBridge ? modelEpoch : epoch;
        {
            if (slot.depth) Barrier(cmd, slot.depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            Barrier(cmd, slot.motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        DlssNrNative::SetPrecision(Config::Instance()->DlssNrPrecision.value_or_default());
        ID3D12Resource* nrColor = color.Get();
        bool colorReady = true;
        DlssNrConstants conversion {};
        conversion.Width = (unsigned) desc.Width;
        conversion.Height = desc.Height;
        if (pq)
        {
            auto ensure = [&](Late::ComPtr<ID3D12Resource>& resource, DXGI_FORMAT format) {
                if (resource && (resource->GetDesc().Width != desc.Width || resource->GetDesc().Height != desc.Height ||
                                 resource->GetDesc().Format != format)) resource.Reset();
                if (!resource) resource.Attach(CreateScratch(Late::device.Get(), format, (unsigned) desc.Width, desc.Height));
                return resource != nullptr;
            };
            colorReady = ensure(slot.linear, DXGI_FORMAT_R16G16B16A16_FLOAT) && ensure(slot.encoded, desc.Format);
            if (colorReady)
            {
                Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                colorReady = g_compose->DispatchResidualPass(cmd, conversion, color.Get(), nullptr, nullptr, nullptr,
                                                           slot.linear.Get());
                Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PRESENT);
                // Dispatch reads the converted colour; its transition out of UAV orders the conversion.
                nrColor = slot.linear.Get();
                frame.OutputArrivalState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }
        }
        ID3D12Resource* modelMotion = slot.motion.Get();
        ID3D12Resource* modelDepth = slot.depth.Get();
        if (nativeZzz && zzzExactPicture)
        {
            // Save the real source BEFORE final-picture flow replaces its motion fields.
            frame.SceneGuideSourceVerified = frame.NativeGuideMetadataKnown &&
                slot.frame.OutputWidth == desc.Width && slot.frame.OutputHeight == desc.Height;
            frame.SceneGuideMotion = slot.motion.Get();
            frame.SceneMotionWidth = frame.MotionVectorsLowResolution ? frame.RenderSubrectWidth : frame.OutputWidth;
            frame.SceneMotionHeight = frame.MotionVectorsLowResolution ? frame.RenderSubrectHeight : frame.OutputHeight;
            frame.SceneMotionBaseX = frame.MotionSubrectBaseX; frame.SceneMotionBaseY = frame.MotionSubrectBaseY;
            frame.SceneMvScaleX = frame.MvScaleX; frame.SceneMvScaleY = frame.MvScaleY;
            frame.SourceCaptureSerial = captureEpoch;
            frame.SourceCaptureEpoch = captureEpoch;
        }
        if (bridgeScene)
        {
            const auto owner = DlssNrFgTrace::Identity(swapchain);
            if (Late::pictureOwner != owner || Late::pictureQueue.Get() != presentQueue ||
                Late::pictureWidth != desc.Width || Late::pictureHeight != desc.Height ||
                Late::pictureFormat != desc.Format || Late::pictureLastBridgePresent + 1 != bridgePresent ||
                (resident && Late::freshColorActive && !freshColorFallback))
                frame.Reset = true;
            // This is the selected NGX source and its corresponding presented base. Keep route identity
            // independent from guide/metadata validity so caller-v5 can choose the native core
            // fail-closed path even when the scene guide contract is unknown.
            frame.NativeSceneRoute = true;
            if (!freshColorFallback)
                Late::PopulateNativeSceneContract(frame, slot, captureEpoch, desc, presentQueue, orderedProducer);
            // Reset-only fallback has no native authority. Measured current-picture
            // flow below may replace its ABI zeros, without issuing native identity.
        }
        const bool orderedDisplayFlow = nativeZzz || zzzDisplayRequest;
        const bool zzzHistoryChanged = orderedDisplayFlow && (Late::pictureFlowQueue.Get() != presentQueue ||
            Late::pictureFlowDesc.Width != desc.Width || Late::pictureFlowDesc.Height != desc.Height ||
            Late::pictureFlowDesc.Format != desc.Format || Late::pictureFlowFinishedVariant != zzzDisplayRequest);
        // ZZZ measures the actual final color here, before NR mutates it. Scene
        // depth keeps its independent SR subrect and encoding for the model; it
        // never qualifies postprocess/HUD depth; any geometry veto is separate.
        const bool residentFlowRequested = resident && freshColorFallback && !(desc.Width & 1) && !(desc.Height & 1);
        bool displayFlow = false;
        if ((zzzFlowRequested || (!bridgeScene && slot.dx11Bridge) || residentFlowRequested) && colorReady &&
            Late::PictureHistoryReady(presentQueue, desc, zzzDisplayRequest))
        {
            const auto owner = DlssNrFgTrace::Identity(swapchain);
            const bool zzzGap = orderedDisplayFlow && (zzzHistoryChanged || Late::zzzPicture.owner != owner || !Late::zzzPicture.ordinal ||
                Late::zzzPicture.ordinal + 1 != captureEpoch || Late::zzzPicture.source != slot.zzzSource ||
                Late::zzzPicture.encoding != frame.ColourEncoding || slot.frame.Reset);
            const bool flowReset = residentFlowRequested ?
                (!Late::freshColorActive || Late::pictureFlowOwner != owner || !Late::pictureFlowSourceEpoch ||
                 Late::pictureFlowSourceEpoch + 1 != captureEpoch || Late::pictureFlowEncoding != frame.ColourEncoding) :
                orderedDisplayFlow ? zzzGap :
                    Late::pictureOwner != owner || Late::pictureLastBridgePresent + 1 != bridgePresent;
            if (flowReset)
            {
                Late::TraceResetReason(Late::pictureOwner != owner ? "picture-owner-changed" : "picture-endpoint-gap",
                                       Late::endpointGapEvents, slot);
                Late::pictureFlow->Reset();
                Late::pictureTrust->Reset();
                if (orderedDisplayFlow && Late::zzzPicture.guideEpoch != UINT64_MAX) ++Late::zzzPicture.guideEpoch;
                frame.Reset = true;
            }
            // A real source reset restarts ZZZ flow above. Model-only warm-up/reset
            // does not discard this independently measured raw-color pair; its
            // feedback history still resets via frame.Reset and the model owner.
            const auto state = (D3D12_RESOURCE_STATES) frame.OutputArrivalState;
            Barrier(cmd, nrColor, state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            const auto encoding = pq || scrgb ? OpticalFlowDx12::Encoding::ScRgb : OpticalFlowDx12::Encoding::Srgb;
            pictureRecorded = true; // even a failed recording may reference history resources
            const bool flowRan = Late::pictureFlow->Dispatch(cmd, nrColor, nrColor->GetDesc().Format,
                                                          nullptr, DXGI_FORMAT_UNKNOWN, frame.DepthInverted, encoding);
            pictureUpdated = flowRan; // a successful warm-up also updates the current raw picture
            pictureFlowValid = flowRan && Late::pictureFlow->FlowValid();
            if (zzzDisplayRequest && flowRan && !pictureFlowValid && Late::zzzPicture.guideEpoch != UINT64_MAX)
                displayFlow = Late::pictureFlow->BuildFinishedPictureGuide(cmd, nullptr,nullptr,DXGI_FORMAT_R8_UNORM,
                    tuneRejection ? rejection.values.data() : nullptr, encodeGuideReasons);
            if (flowRan && Late::pictureFlow->FlowValid() &&
                ((!orderedDisplayFlow && !residentFlowRequested) || Late::pictureFlow->SceneCutFlag()))
            {
                TrustMaskDx12::Inputs in {};
                in.flow = Late::pictureFlow->Flow();
                in.flowWidth = Late::pictureFlow->FlowWidth(); in.flowHeight = Late::pictureFlow->FlowHeight();
                in.fullPerFlow = orderedDisplayFlow ? 2.0f : (float) desc.Width / (float) in.flowWidth;
                in.lumaNow = Late::pictureFlow->LumaOfLastFrame();
                in.lumaBefore = Late::pictureFlow->LumaOfFrameBefore();
                in.sceneCut = Late::pictureFlow->SceneCutFlag();
                if (Late::pictureTrust->Dispatch(cmd, in))
                {
                    displayFlow = zzzDisplayRequest && !flowReset && Late::zzzPicture.guideEpoch != UINT64_MAX &&
                        Late::pictureFlow->ReverseFlowValid() && Late::pictureFlow->BuildFinishedPictureGuide(cmd,
                            Late::pictureTrust->Mask(),nullptr,DXGI_FORMAT_R8_UNORM,
                            tuneRejection ? rejection.values.data() : nullptr, encodeGuideReasons);
                    if (((!orderedDisplayFlow || (nativeZzz && zzzLegacyFlowRequested && !zzzReconstruction)) ||
                         residentFlowRequested) && Late::pictureTrust->BuildGuides(cmd, in, (unsigned) desc.Width, desc.Height))
                    {
                    modelMotion = Late::pictureTrust->GuideMotion();
                    frame.MotionIsPictureFlow = true; // canonical final-picture flow; depth retains its capture provenance
                    frame.MotionMatchesPicture = true;
                    frame.MotionVectorsLowResolution = false;
                    frame.MotionSubrectBaseX = 0; frame.MotionSubrectBaseY = 0;
                    frame.MvScaleX = 1.0f; frame.MvScaleY = 1.0f;
                    frame.HistoryDistrust = Late::pictureTrust->Mask();
                    pictureGuidesBuilt = true;
                    if (residentFlowRequested)
                    {
                        // Current raw-color flow, no native depth/capture identity.
                        // Full model only: issue no detail/output reuse authority.
                        modelDepth = nullptr;
                        FramePipeline::NrResident::UseMeasuredFlow(frame,
                            Late::reset || residentAttempt.ResetRequired() || flowReset);
                        residentFlow = true;
                    }
                    if (nativeZzz)
                    {
                        // BuildGuides replaces motion only. Keep the current source's
                        // captured scene depth, render extent, subrect and reversed-Z
                        // for the model; picture flow has its own output-sized rect.
                        // The consumer keeps model scene-depth independent from
                        // its conditional geometry veto; it never calls it picture-depth.
                        frame.PictureFlowModelSceneDepth = modelDepth != nullptr;
                        frame.DepthIsPictureAligned = false;
                        frame.NativeSceneRoute = false;
                        frame.NativeBaseIdentityVerified = frame.NativeCurrentDepthVerified = false;
                        frame.NativeGuideContractVerified = frame.NativeGuidePhaseVerified = false;
                        frame.OrderedPictureReuseQueue = true;
                        frame.OrderedPictureReuseOwner[0] = owner;
                        frame.OrderedPictureReuseOwner[1] = reinterpret_cast<uintptr_t>(Late::device.Get());
                        frame.OrderedPictureReuseOwner[2] = slot.zzzSource.ngxHandle;
                        frame.OrderedPictureReuseOwner[3] = reinterpret_cast<uintptr_t>(slot.zzzSource.virtualContext);
                        frame.OrderedPictureReuseOwner[4] = slot.zzzSource.virtualGeneration;
                        frame.OrderedPictureReuseOwner[5] = Late::zzzPicture.guideEpoch;
                        frame.PictureTemporalRoute = true;
                        frame.PictureTemporalGuidesVerified = false; // no mapped final-picture depth
                        const bool measuredFlow = Late::zzzPicture.guideEpoch != UINT64_MAX &&
                            modelMotion && frame.HistoryDistrust && Late::pictureFlow->SceneCutFlag();
                        frame.PictureFlowGuidesVerified = measuredFlow && zzzInterval == 1;
                        frame.PictureFlowReuseGuidesVerified = measuredFlow && zzzFlowReuseRequested;
                        frame.PictureGuideEpoch = Late::zzzPicture.guideEpoch;
                        frame.PictureTemporalReset = frame.Reset;
                        // Use the real source clock, never physical/generated Present counts.
                        frame.SubmissionEpoch = captureEpoch;
                    }
                    }
                }
            }
            Barrier(cmd, nrColor, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, state);
        }
        effectiveModelReset = frame.Reset;
        effectiveNativeAuthority = frame.NativeGuideContractVerified;
        auto& display = Late::zzzDisplay;
        const auto colorState = static_cast<D3D12_RESOURCE_STATES>(frame.OutputArrivalState);
        bool displayRaw = displayFlow && colorReady && modelMotion && display.Prepare(nrColor, rejectionVariant);
        const auto& previousRaw = display.raw[display.index];
        const auto& currentRaw = display.raw[display.index ^ 1u];
        DlssNr_Dx12::FullCurrentResult currentModel;
        if (observation) observation->guideReady = displayFlow;
        if (displayRaw)
            displayRaw = DlssNrGpuLifetime::Retain(NrRecording(Late::device.Get(), cmd), {nrColor, currentRaw.Get()}) &&
                NrPresentation::RecordCopy(cmd, nrColor, colorState, currentRaw.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (colorReady && modelMotion)
        {
            struct PreviewDomain {
                bool previous;
                explicit PreviewDomain(bool finished) : previous(zzzFinishedHistoryPreview) { zzzFinishedHistoryPreview = finished; }
                ~PreviewDomain() { zzzFinishedHistoryPreview = previous; }
            } previewDomain(zzzDisplayRequest || (displayRoute && reconstructionConfig.DlssNrHoldFrame.value_or_default()));
            frame.FullModelRequired |= zzzReconstruction;
            DlssNrCurrentOutput::DeferEndpoint captureAtFinalEndpoint;
            g_compose->Dispatch(cmd, nrColor, modelDepth, modelMotion, nrColor, frame, queue,
                (displayRaw || fb16Observation.publish || observation) ? &currentModel : nullptr);
            if (observation) observation->modelStage = !frame.FullModelRequired ? "full-current-not-requested" :
                currentModel.complete ? "full-current-recorded" : "full-current-not-complete";
        }
        const bool fullCurrentAnswer = currentModel.complete;
        displayIncompleteCurrent = displayRaw && !fullCurrentAnswer;
        if (fb16Observation.publish)
        {
            fb16Observation.reason = !bucketFormat ? Fb16Reason::Format : !exactDisplayPicture ? Fb16Reason::InputUnavailable :
                !displayFlow ? Fb16Reason::PictureGuideUnavailable : !displayRaw ? Fb16Reason::BucketUnavailable :
                !fullCurrentAnswer ? Fb16Reason::BaseIncomplete : Fb16Reason::BucketUnavailable;
            fb16Observation.packed = currentModel.packed;
        }
        if (observeZzzHistory && displayIncompleteCurrent)
            displayDebug.reason = "mode101-incomplete-current-model";
        if (stageCaptureRequested && zzzDisplayRequest && !displayRaw)
            stageCapture.Mode101NotReady("actual picture flow, distrust mask or raw snapshot unavailable");
        else if (stageCaptureRequested && displayIncompleteCurrent)
            stageCapture.Mode101NotReady("no full current NR answer recorded");
        if (displayRaw && fullCurrentAnswer)
        {
            DlssNrDetailReuseConstants constants {};
            constants.Mode = ZzzFinishedResidual::Mode;
            constants.WorkWidth = static_cast<unsigned>(desc.Width);
            constants.WorkHeight = desc.Height;
            const bool displayFp16 = nrColor->GetDesc().Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
            constants.SceneColourContract = ((pq || scrgb) ? 1u : 0u) | (displayFp16 ? 2u : 0u) |
                (nrColor->GetDesc().Format == DXGI_FORMAT_R10G10B10A2_UNORM ? 4u : 0u) | (textureHistory ? 8u : 0u);
            constants.ClipGamma = HistoryThresholds::Colour(reconstructionConfig);
            constants.ReconstructionStrength = reconstructionConfig.DlssNrReconstructionStrength.value_or_default();
            constants.ReconstructionSpatial = reconstructionConfig.DlssNrReconstructionSpatial.value_or_default();
            constants.ReconstructionResponse = reconstructionConfig.DlssNrReconstructionResponse.value_or_default();
            constants.FeedbackStrength = std::clamp(constants.ReconstructionStrength / 0.85f, 0.0f, 1.0f);
            constants.FeedbackStabilitySeconds = reconstructionConfig.DlssNrReconstructionHistoryMs.value_or_default() / 1000.0f;
            auto configuration = ZzzFinishedResidual::HistoryConfiguration(zzzFinishedLookRevision, frame.ColourEncoding,
                constants.ClipGamma, constants.ReconstructionStrength, constants.ReconstructionSpatial,
                constants.ReconstructionResponse, constants.FeedbackStabilitySeconds);
            if (rejectionVariant == RejectionVariant::Tuned) configuration = rejection.HistoryKey(configuration);
            if (textureHistory) configuration ^= 0x5354414952534231ull;
            displaySource = {DlssNrFgTrace::Identity(swapchain), reinterpret_cast<uintptr_t>(presentQueue),
                captureEpoch, Late::zzzPicture.guideEpoch, configuration, endpointMicroseconds};
            constants.FeedbackDeltaSeconds = frame.Reset ? 0.0f : displaySource.SecondsSinceAdjacent(display.published);
            constants.FeedbackHistoryValid = Late::pictureFlow->ReverseFlowValid() && constants.FeedbackDeltaSeconds > 0.0f &&
                constants.FeedbackDeltaSeconds < constants.FeedbackStabilitySeconds && constants.FeedbackDeltaSeconds <= 0.54f;
            constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            constexpr auto srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            if (measureReconstruction && constants.FeedbackHistoryValid && reconstructionTiming.Track(displaySource) &&
                !stageCaptureRequested && !rejection.mode && !GuideCapture::PreviewWanted(GuideCapture::Stream::History) &&
                !GuideCapture::OfflineWanted(GuideCapture::Stream::History))
            {
                if (!reconstructionTiming.timer)
                    reconstructionTiming.timer = std::make_unique<DlssNrGpuTime>(Late::device.Get(), "FB16 reconstruction", false, true);
                const auto recording = NrRecording(Late::device.Get(), cmd);
                if (reconstructionTiming.timer->Start(cmd, recording, epoch, displaySource.guideEpoch,
                        displaySource.ordinal, 0, GetTickCount64()))
                    reconstructionTimingGeneration = recording->generation;
            }
            Barrier(cmd, nrColor, colorState, srv);
            Barrier(cmd, currentRaw.Get(), uav, srv);
            auto* const pictureGuide = Late::pictureFlow->FinishedPictureGuide();
            auto* const pictureDistrust = Late::pictureTrust->Mask();
            const auto recordingSlot = unsigned(Late::pictureSequence % Late::pictureCompletion.size());
            displayRecorded = display.bucket.Record(cmd, recordingSlot, display.index, constants, currentRaw.Get(), nrColor,
                pictureGuide,tuneRejection ? &rejection : nullptr);
            const bool bucketRecorded = displayRecorded;
            if (bucketRecorded)
                Late::CaptureZzzFinishedHistory(cmd, constants, displaySource, nrColor, pictureGuide);
            bool restored = false;
            const auto restoreAndWriteback = [&] {
                if (!restored)
                {
                    restored = true;
                    Barrier(cmd, currentRaw.Get(), srv, uav);
                    Barrier(cmd, nrColor, srv, colorState);
                    if (bucketRecorded && constants.FeedbackHistoryValid)
                    {
                        displayHistoryUsed = NrPresentation::RecordCopy(cmd, display.bucket.Corrected(), uav, nrColor, colorState);
                        displayRecorded = displayHistoryUsed;
                    }
                }
                return displayHistoryUsed;
            };
            if (stageCaptureRequested)
            {
                if (!bucketRecorded || !constants.FeedbackHistoryValid)
                    stageCapture.Mode101NotReady("mode 101 did not record correction from adjacent picture history");
                else
                {
                    DlssNrCurrentOutput::Mode101Stamp stamp;
                    stamp.ordinal = displaySource.ordinal; stamp.previousOrdinal = display.published.ordinal;
                    stamp.attempt = dx11Bridge ? slot.nativeCaptureAttempt : slot.zzzAttempt;
                    stamp.generation = slot.zzzSource.virtualGeneration; stamp.feature = slot.zzzSource.ngxHandle;
                    stamp.context = reinterpret_cast<uintptr_t>(slot.zzzSource.virtualContext);
                    stamp.guideEpoch = displaySource.guideEpoch; stamp.configuration = displaySource.configuration;
                    stamp.captureSerial = slot.serial; stamp.swapchain = displaySource.endpoint;
                    stamp.backbuffer = slot.backBufferIdentity; stamp.bufferIndex = bufferIndex; stamp.backbufferFormat = desc.Format;
                    stamp.producerQueue = reinterpret_cast<uintptr_t>(slot.producerQueue.Get());
                    stamp.producerList = reinterpret_cast<uintptr_t>(slot.producer);
                    stamp.producerFence = reinterpret_cast<uintptr_t>(slot.fence.Get()); stamp.producerTarget = slot.ready;
                    stamp.sourceEncoding = frame.ColourEncoding;
                    stamp.workingEncoding = pq ? unsigned(DlssNrColourEncoding::Encoding::LinearHdr) : frame.ColourEncoding;
                    stamp.dx11Bridge = dx11Bridge;
                    stamp.genshinTextureHistory = textureHistory;
                    stamp.guideReasonsEncoded = tuneRejection && encodeGuideReasons;
                    auto* real = static_cast<ID3D12GraphicsCommandList*>(DetailReuse::RealTemporalCommands(cmd));
                    Barrier(cmd, previousRaw.Get(), uav, srv);
                    auto* postCopyTarget = nrColor == color.Get() && colorState == D3D12_RESOURCE_STATE_PRESENT ? color.Get() : nullptr;
                    stageCapture.RecordMode101(real, Late::device.Get(), presentQueue, NrRecording(Late::device.Get(), cmd), stamp,
                        {currentRaw.Get(), nrColor, display.bucket.Corrected(), pictureGuide, pictureDistrust, previousRaw.Get()},
                        postCopyTarget, restoreAndWriteback);
                    Barrier(cmd, previousRaw.Get(), srv, uav);
                }
            }
            if (observeZzzHistory)
            {
                displayDebug.configuration = displaySource.configuration;
                displayDebug.admitted = displayDebug.phase = displayDebug.motion = true;
                const auto motionDesc = pictureGuide->GetDesc();
                displayDebug.motionWidth = static_cast<unsigned>(motionDesc.Width); displayDebug.motionHeight = motionDesc.Height;
                displayDebug.delta = constants.FeedbackDeltaSeconds;
                displayDebug.duration = displayDebug.stabilitySeconds = constants.FeedbackStabilitySeconds;
                displayDebug.strength = constants.ReconstructionStrength; displayDebug.colourTolerance = constants.ClipGamma;
                displayDebug.history = constants.FeedbackHistoryValid != 0;
                displayDebug.historySource = displayDebug.history ? display.published.ordinal : 0;
                displayDebug.recorded = bucketRecorded;
                displayDebug.reason = !bucketRecorded ? "mode101-dispatch-unavailable" :
                    displayDebug.history ? "mode101-reprojection-recorded" : "mode101-current-seed";
            }
            restoreAndWriteback();
            if (reconstructionTimingGeneration &&
                (!displayHistoryUsed || reconstructionTiming.timer->End(cmd, reconstructionTimingGeneration) < 0))
                reconstructionTimingGeneration = 0;
            if (genshinRejection && displayRecorded && nrColor == color.Get() && colorState == D3D12_RESOURCE_STATE_PRESENT)
                genshinExplanation = display.bucket.Explanation();
            else if (!genshinRejection && displayHistoryUsed && rejection.mode && display.bucket.Explanation())
                NrPresentation::RecordCopy(cmd,display.bucket.Explanation(),uav,nrColor,colorState);
        }
        if (pq && colorReady && g_nr.successfulDispatches > before && Config::Instance()->DlssNrApplyModel.value_or_default())
        {
            conversion.Mode = 1;
            Barrier(cmd, slot.linear.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (g_compose->DispatchResidualPass(cmd, conversion, slot.linear.Get(), nullptr, color.Get(), nullptr,
                                               slot.encoded.Get()))
            {
                Barrier(cmd, slot.encoded.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                cmd->CopyResource(color.Get(), slot.encoded.Get());
                Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                Barrier(cmd, slot.encoded.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                pqOutputWritten = true;
            }
            else if (displayRecorded)
            {
                displayRecorded = displayHistoryUsed = false;
            }
            Barrier(cmd, color.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PRESENT);
            Barrier(cmd, slot.linear.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        {
            Barrier(cmd, slot.motion.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
            if (slot.depth) Barrier(cmd, slot.depth.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        }
    }
    if (observeZzzHistory)
    {
        if (displayDebug.recorded && !displayRecorded) displayDebug.reason = "mode101-writeback-unavailable";
        displayDebug.recorded = displayRecorded;
        NrHistoryDebug::Observe(displayDebug);
    }
    if (displayRoute && GuideCapture::PreviewWanted(GuideCapture::Stream::History) && !displayRecorded)
    {
        if (reconstructionConfig.DlssNrHoldFrame.value_or_default())
            GuideCapture::PreviewUnavailable("Mode 101 unavailable while Hold Frame is on");
        else if (displayIncompleteCurrent)
            GuideCapture::PreviewUnavailable("mode101-incomplete-current-model");
        else if (zzzReconstruction)
            GuideCapture::PreviewUnavailable("Mode 101 waiting for a same-source model and picture-flow recording");
    }
    if (zzzReconstruction && displaySource.ordinal && GuideCapture::OfflineWanted(GuideCapture::Stream::History))
    {
        static uint64_t lastLoggedSample = 0;
        GuideCapture::ContributionSample measured;
        const auto now = GuideDiagnostics::Now();
        if (GuideCapture::ReadHistoryMeasurement(measured) &&
            measured.Matches(displaySource.endpoint, displaySource.configuration, displaySource.ordinal, now) &&
            measured.completedTick > lastLoggedSample && measured.completedTick - lastLoggedSample >= 2'000)
        {
            lastLoggedSample = measured.completedTick;
            LOG_INFO("NR mode 101 contribution: ordinal={} tick={} completedTick={} ageMs={} changed={} coverage={}",
                measured.source, measured.tick, measured.completedTick, now - measured.tick, measured.changed, measured.coverage);
        }
    }
    if (State::Instance().swapchainApi != DX12 && State::Instance().api != Vulkan &&
        State::Instance().swapchainApi != Vulkan && State::Instance().swapchainInteropApi != SwapchainInteropApi::VkwDx12 &&
        DlssNrCurrentOutput::Capture::Instance().Requested())
    {
        DlssNrCurrentOutput::Metadata metadata;
        metadata.epoch = epoch; metadata.dispatch = g_frames;
        metadata.encoding = static_cast<unsigned>(screenChoice.choice.encoding);
        metadata.hdr = pq || scrgb; metadata.debugView = Config::Instance()->DlssNrDebugView.value_or_default();
        metadata.guidePreview = Config::Instance()->DlssNrGuidePreview.value_or_default();
        metadata.modelApplied = g_nr.successfulDispatches > before && Config::Instance()->DlssNrApplyModel.value_or_default();
        metadata.selectionKnown = false;
        metadata.stage = "finished-picture-after-PQ-and-final-writeback-before-Opt-UI";
        DlssNrCurrentOutput::Capture::Instance().Record(cmd, Late::device.Get(), color.Get(),
            D3D12_RESOURCE_STATE_PRESENT, 0, 0, unsigned(desc.Width), desc.Height,
            metadata, NrRecording(Late::device.Get(), cmd), Late::RealQueue(queue), nullptr, false,
            DetailReuse::RealTemporalCommands(cmd));
    }
    if (genshinExplanation)
        NrPresentation::RecordCopy(cmd, genshinExplanation, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            color.Get(), D3D12_RESOURCE_STATE_PRESENT);
    if (FAILED(cmd->Close()))
    {
        fb16Observation.reason = Fb16Reason::SubmissionFailed;
        Late::finishedPictureOutcome.result = FinishedPictureResult::FailedUncertain;
        Late::finishedPictureOutcome.reason = FinishedPictureReason::RecordingFailed;
        if (persistentBridge) Late::bridgeSubmission.Quarantine();
        Late::Say("Could not finish the picture. Restart the game to retry.");
        if (pictureRecorded) Late::pictureQuarantined = true;
        slot.pending = true; // quarantine the slot; do not reuse possibly recorded NR resources
        slot.submitted = false;
        if (freshColorFallback) slot.quarantined = true;
        return;
    }
    ID3D12CommandList* lists[] = { cmd };
    slot.done = slot.ready + 1;
    Late::finishedPictureOutcome.submissionSerial=slot.serial;
    Late::finishedPictureOutcome.fence=slot.fence;
    Late::finishedPictureOutcome.fenceValue=slot.done;
    const auto observedBeforeSubmit = finishedPictureSubmitCallbacks;
    const auto previewReceipt=FinishedPictureSubmitting(queue,1,lists);
    queue->ExecuteCommandLists(1, lists);
    slot.submitted = true; // fresh-colour lists have no capture submission hook to mark them
    // The global hook may already have delivered this exact execution. Calling
    // twice would turn one producer into a replay and discard its publication.
    if (finishedPictureSubmitCallbacks == observedBeforeSubmit)
        FinishedPictureSubmitted(queue, 1, lists,previewReceipt); // queues without the global submit hook
    if (FAILED(queue->Signal(slot.fence.Get(), slot.done)))
    {
        fb16Observation.reason = Fb16Reason::SubmissionFailed;
        Late::finishedPictureOutcome.result = FinishedPictureResult::FailedUncertain;
        Late::finishedPictureOutcome.reason = FinishedPictureReason::SubmissionFailed;
        if (persistentBridge) Late::bridgeSubmission.Quarantine();
        Late::Say("The graphics queue stopped. Restart the game to retry.");
        if (pictureRecorded) Late::pictureQuarantined = true;
        if (freshColorFallback) { slot.pending = true; slot.quarantined = true; }
        return;
    }
    if (persistentBridge && !Late::bridgeSubmission.Commit(modelEpoch))
    {
        fb16Observation.reason = Fb16Reason::SubmissionFailed;
        if (pictureRecorded) Late::pictureQuarantined = true;
        Late::finishedPictureOutcome.result = FinishedPictureResult::FailedUncertain;
        Late::finishedPictureOutcome.reason = FinishedPictureReason::SubmissionFailed;
        return;
    }
    if (measureReconstruction && displayHistoryUsed && displayRecorded)
    {
        if (reconstructionTimingGeneration)
        {
            auto* realList = DetailReuse::RealSubmittedCommands(cmd);
            reconstructionTiming.timer->Submitted(presentQueue, 1, &realList, reconstructionTimingGeneration,
                slot.fence.Get(), slot.done);
        }
        reconstructionTiming.Poll();
        timingAttempt.invalidate = false;
    }
    if (zzzReconstruction)
    {
        using Status = ZzzFinishedResidual::Status;
        if (displayRecorded)
        {
            fb16Observation.reason = displayHistoryUsed ? Fb16Reason::HistorySubmitted : Fb16Reason::SeedOnly;
            Late::zzzDisplay.published = displaySource;
            Late::zzzDisplay.index ^= 1u;
        }
        else Late::zzzDisplay.published = {};
        const auto status = !bucketFormat ? Status::UnsupportedFormat : displayHistoryUsed ? Status::Reprojected :
            displayRecorded ? Status::Seeded : Status::CurrentOnly;
        const auto previous = ZzzFinishedResidual::status.exchange(status, std::memory_order_relaxed);
        if (previous != status || captureEpoch % 300 == 0)
            LOG_INFO("NR mode 101 finished reconstruction: algorithm=FB16 implementation=endpoint-cross ordinal={} status={} width={} height={} encoding={} route={} "
                "endpointSerial={} owner={} color={} queue={} fence={} fenceValue={} captureSerial={} "
                     "sourceAuthenticated={} flowValid={} incompleteModel={} configuration={}",
                captureEpoch, unsigned(status), desc.Width, desc.Height, unsigned(screenChoice.choice.encoding),
                dx11Bridge ? "dx11-bridge" : "native-dx12", Late::finishedPictureOutcome.endpointSerial,
                DlssNrFgTrace::Identity(swapchain), DlssNrFgTrace::Identity(color.Get()), DlssNrFgTrace::Identity(presentQueue),
                DlssNrFgTrace::Identity(slot.fence.Get()), slot.done, slot.serial, exactDisplayPicture,
                     pictureFlowValid, displayIncompleteCurrent, displaySource.configuration);
    }
    if (pictureRecorded)
    {
        auto& completion = Late::pictureCompletion[Late::pictureSequence++ % Late::pictureCompletion.size()];
        completion = {slot.fence, slot.done};
        if (observeZzzHistory && displayDebug.recorded)
        {
            NrHistoryDebug::Lifecycle(displayDebug.source, displayDebug.owner, displayDebug.configuration, true, false, false, false);
            completion.debugSource = displayDebug.source;
            completion.debugOwner = displayDebug.owner;
            completion.debugConfiguration = displayDebug.configuration;
            completion.debugList = DetailReuse::RealTemporalCommands(cmd);
            DlssNrWatchedLists::Add(completion.debugList);
        }
        if (pictureUpdated)
        {
            Late::pictureLastBridgePresent = bridgePresent;
            Late::pictureOwner = DlssNrFgTrace::Identity(swapchain);
            if (resident)
            {
                // A model warmup may still submit a valid raw-color sample. A
                // skipped/failed flow never advances this independent source clock.
                Late::pictureFlowSourceEpoch = captureEpoch;
                Late::pictureFlowOwner = DlssNrFgTrace::Identity(swapchain);
                Late::pictureFlowEncoding = (uint32_t) screenChoice.choice.encoding;
            }
            if (nativeZzz || zzzDisplayRequest)
            {
                Late::zzzPicture.owner = DlssNrFgTrace::Identity(swapchain);
                Late::zzzPicture.ordinal = captureEpoch;
                Late::zzzPicture.source = slot.zzzSource;
                Late::zzzPicture.encoding = (uint32_t) screenChoice.choice.encoding;
            }
        }
    }
    // Fallback must not overwrite the flow owner's actual allocation/queue shape:
    // the next measured picture must drain/recreate it through PictureHistoryReady.
    if (bridgeScene || (nativeFreshColorRoute && (!nativeZzz || !Late::pictureFlow)))
    {
        Late::pictureOwner = DlssNrFgTrace::Identity(swapchain);
        Late::pictureQueue = presentQueue;
        Late::pictureWidth = desc.Width; Late::pictureHeight = desc.Height; Late::pictureFormat = desc.Format;
        Late::pictureLastBridgePresent = bridgePresent;
    }
    const bool ran = slot.residualOnly ? appliedResidual : ZzzFinishedResidual::HasFinalWrite(
        g_nr.successfulDispatches > before, pq, pqOutputWritten);
    if (zzzExactPicture && (captureEpoch <= 180 || captureEpoch % 120 == 0))
        LOG_INFO("ZZZ NR source Present: attempt={} ordinal={} generation={} metadata={} ran={} list={} queue={} target={}",
                 slot.zzzAttempt, captureEpoch, slot.zzzSource.virtualGeneration, slot.frame.NativeGuideMetadataKnown, ran,
                 (void*)cmd, (void*)presentQueue, slot.done);
    if (directDlssScene && (bridgePresents <= 3 || bridgePresents % 300 == 0))
        LOG_INFO("F6 NR direct NGX scene: sourceEpoch={} modelEpoch={} captureSerial={} captureEpoch={} "
                 "sourceQueue={} presentQueue={} color={} depth={} motion={} ran={} motionSource=NGX "
                 "pictureFlowSubstitution=false pixelAcceptance=UNKNOWN",
            captureEpoch, modelEpoch, slot.serial, slot.frame.SourceCaptureEpoch,
            reinterpret_cast<uintptr_t>(slot.producerQueue.Get()), reinterpret_cast<uintptr_t>(presentQueue),
            reinterpret_cast<uintptr_t>(color.Get()), reinterpret_cast<uintptr_t>(slot.depth.Get()),
            reinterpret_cast<uintptr_t>(slot.motion.Get()), ran);
    Late::finishedPictureOutcome.submissionSerial = slot.serial;
    Late::finishedPictureOutcome.fenceValue = slot.done;
    if (ran)
    {
        Late::finishedPictureOutcome.result = FinishedPictureResult::WrittenOrdered;
        Late::finishedPictureOutcome.reason = FinishedPictureReason::None;
        if (unmodifiedCopySource) Late::finishedPictureOutcome.source = capturedBridgeSource;
    }
    else
    {
        Late::finishedPictureOutcome.result = FinishedPictureResult::NoWrite;
        Late::finishedPictureOutcome.reason = FinishedPictureReason::ProviderFailed;
    }
    if (dx11Bridge)
    {
        bridgeRan += ran;
        bridgeBypass += !ran;
        DlssNrFgTrace::NrSubmitted(epoch, color.Get(), cmd, queue, slot.fence.Get(), slot.done, ran);

    }
    if (freshColorFallback) Late::bridgeCoverage = {};
    else Late::CommitBridgeCoverage(slot, persistentBridge, ran, pictureUpdated || bridgeScene, DlssNrFgTrace::Identity(swapchain));
    // Native recovery must not inherit a model history evaluated without current guides.
    residentAttempt.Submitted(ran, !freshColorFallback || residentFlow);
    Late::reset = !ran || (freshColorFallback && !residentFlow);
    static uint64_t freshColorRuns = 0, nativeRuns = 0, continuityBypasses = 0;
    freshColorRuns += ran && freshColorFallback;
    nativeRuns += ran && nativeStarRail && !freshColorFallback;
    continuityBypasses += !ran;
    static uint64_t lastRouteLog = 0;
    if (nativeStarRail && (!lastRouteLog || bridgePresents % 300 == 0 ||
        (Late::freshColorActive != freshColorFallback && bridgePresents - lastRouteLog >= 60)))
    {
        lastRouteLog = bridgePresents;
        LOG_INFO("DLSS-NR StarRail continuity route={} native={} freshColorResetFallback={} bypass={} modelEpoch={} "
                 "reason={} temporalAuthority={} modelReset={}",
                 freshColorFallback ? "fresh-current-color" : "native-capture", nativeRuns, freshColorRuns,
                 continuityBypasses, modelEpoch, freshColorFallback ? "no-current-native-capture" : "current-native-capture",
                 effectiveNativeAuthority, effectiveModelReset);
    }
    if (freshColorFallback && ran && (freshColorRuns == 1 || freshColorRuns % 300 == 0))
        LOG_INFO("DLSS-NR fresh-color continuity: game={} runs={} source=current-backbuffer depth=none motion={} temporalReset={} forceResident={}",
                 nativeZzz ? "ZZZ" : "StarRail", freshColorRuns,
                 residentFlow ? "current-picture-flow" : "explicit-zero", effectiveModelReset, resident);
    Late::freshColorActive = freshColorFallback;
    const char* endpointStatus = !Config::Instance()->DlssNrApplyModel.value_or_default() ? "NR changes are hidden." :
        ran ? (slot.residualOnly ? "Applying the pre-SR changes to the finished picture." :
        residentFlow ? "Applying NR to current color with measured picture flow (no native depth)." :
        freshColorFallback ? "Applying NR to current color; temporal history reset (native guides unavailable)." :
        "Applying NR to the finished picture.") : "Preparing NR for the finished picture.";
    // Route oscillation is counted above with a bounded log rate, not one line per present.
    if (nativeStarRail) Late::status = endpointStatus;
    else Late::Say(endpointStatus);
    if (ran && (++Late::successes == 1 || Late::successes % 300 == 0))
        LOG_INFO("DLSS-NR finished picture: {} frames, {}x{}, FG {}", Late::successes,
                 desc.Width, desc.Height, State::Instance().currentFG &&
                 State::Instance().currentFG->IsActive() && !State::Instance().currentFG->IsPaused());
}

FinishedPictureOutcome ApplyToFinishedPicture(IDXGISwapChain* swapchain, ID3D12CommandQueue* queue)
{
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    if (UsesSourceOutput()) {
        if (Late::IsZzzProcess()) Late::reconstructionTiming.Clear();
        // Physical/generated Presents cannot run a second source NR model.
        FinishedPictureOutcome result;
        result.reason = FinishedPictureReason::InvalidEndpoint;
        return result;
    }
    ApplyToFinishedPictureInternal(swapchain, queue, false);
    return Late::finishedPictureOutcome;
}

bool CaptureFinishedPictureDx11Bridge(ID3D12GraphicsCommandList* cmd, ID3D12CommandQueue* queue,
                                     NVSDK_NGX_Parameter* params, bool rr, unsigned retainedFlags,
                                     bool retainedFlagsKnown, UpscaleSource source)
{
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    if (UsesSourceOutput()) return false;
    const auto rejectCapture = [] {
        if (Late::DirectDlssSceneBridgeEnabled() || Late::IsStarRailProcess())
        {
            // A newer failed offer invalidates an older same-epoch capture without
            // releasing or recycling any recorded/submitted resource.
            ++Late::nativeCaptureAttempt;
            Late::nativeCaptureAttemptEpoch = Late::CaptureEpoch(true);
            Late::reset = true;
        }
        return false;
    };
    const auto& cfg = *Config::Instance();
    const bool diagnosticOnly=!cfg.DlssNrEnabled.ObservedValue() && GuideCapture::Wanted(GuideCapture::Stream::Source);
    if ((!diagnosticOnly && (!cfg.DlssNrEnabled.ObservedValue() ||
        (!cfg.DlssNrFinishedPicture.value_or_default() || cfg.DlssNrRunBeforeSr.value_or_default() ||
         cfg.DlssNrDeferredDlss.value_or_default()))) ||
        State::Instance().swapchainInteropApi != SwapchainInteropApi::Dx11wDx12 || !cmd || !queue || !params ||
        cmd->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return rejectCapture();
    Late::ComPtr<ID3D12Device> listDevice, queueDevice;
    if (FAILED(cmd->GetDevice(IID_PPV_ARGS(&listDevice))) || FAILED(queue->GetDevice(IID_PPV_ARGS(&queueDevice))) ||
        listDevice != queueDevice)
        return rejectCapture();
    // Before SR: DX11 shared guides arrive in COMMON after the interop wait and return to COMMON.
    // Native/FG child-frame callers retain their guards.
    Late::Capture(cmd, params, rr, true, retainedFlags, retainedFlagsKnown, source);
    return true;
}

void FinishedPictureDx11BridgeOutputHandoff(ID3D12CommandQueue* queue, ID3D12GraphicsCommandList* cmd)
{
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    if (!queue || !cmd) return;
    ID3D12GraphicsCommandList* real = nullptr;
    ID3D12CommandList* producer = cmd;
    if (Util::CheckForRealObject(__FUNCTION__, cmd, (IUnknown**) &real)) producer = real;
    auto* producerQueue = Late::RealQueue(queue);
    for (auto& slot : Late::slots)
        if (slot.dx11Bridge && slot.pending && slot.submitted && slot.producer == producer &&
            slot.producerQueue.Get() == producerQueue)
            slot.bridgeOutputHandoff = true;
}

FinishedPictureOutcome ApplyToFinishedPictureDx11Bridge(IDXGISwapChain* swapchain, ID3D12CommandQueue* queue,
                                     ID3D12CommandQueue* orderedProducerQueue, IDXGISwapChain* unmodifiedCopySource,
                                     GuideSourceMetadata::Ptr selectedSource)
{
    // Return this exact invocation under the owning lock, including invalid,
    // disabled, no-input and uncertain paths. Never reuse a later generic result.
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    auto& capture = DlssNrCurrentOutput::Capture::Instance();
    static const bool genshin = GameRouting::IsGenshinExecutable(Util::ExePath().native());
    const bool observe = genshin && capture.Mode101Requested() && Late::BridgeContinuationEnabled();
    DlssNrCurrentOutput::BridgeSourceObservation source;
    ApplyToFinishedPictureInternal(swapchain, queue, true, orderedProducerQueue, unmodifiedCopySource, selectedSource,
                                   observe ? &source : nullptr);
    if (observe)
    {
        source.ordinal = Late::bridgeSourceEpoch;
        source.owner = Late::finishedPictureOutcome.owner;
        source.result = unsigned(Late::finishedPictureOutcome.result);
        source.reason = unsigned(Late::finishedPictureOutcome.reason);
        capture.ObserveGenshinSource(source);
    }
    // This entry follows the actual source copy/order, before hidden, physical
    // or generated Presents. A skipped NR picture also consumes its boundary.
    if (Late::BridgeContinuationEnabled() && Late::bridgeSourceEpoch != UINT64_MAX)
        ++Late::bridgeSourceEpoch;
    auto outcome=Late::finishedPictureOutcome;
    return outcome;
}

DXGI_COLOR_SPACE_TYPE NativeInputColourSpace(IDXGISwapChain* swapchain, DXGI_FORMAT format)
{
    return SwapchainColorSpace::ForPicture(swapchain, format);
}

bool NativeInputBlockedBySwapChainInterop()
{
    return State::Instance().swapchainInteropApi != SwapchainInteropApi::None;
}

bool ApplyNativeInput(ID3D12CommandQueue* queue, ID3D12GraphicsCommandList* cmd, ID3D12Resource* color,
                      ID3D12Resource* depth, ID3D12Resource* motion, ID3D12Resource* historyDistrust,
                      bool depthReversed, bool reset,
                      DXGI_COLOR_SPACE_TYPE colorSpace, D3D12_RESOURCE_STATES pictureState, unsigned long long epoch, bool opticalFgNr)
{
    if (UsesSourceOutput()) return false;
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    if (!Config::Instance()->DlssNrFinishedPicture.value_or_default() ||
        !Config::Instance()->DlssNrEnabled.value_or_default())
    {
        Late::Say("Native input needs Finished picture and Enable Neural Rendering on.");
        return false;
    }
    // Depth is optional: NR runs without it.
    const bool opticalBridge = opticalFgNr && native::OpticalFgNrEnabled() &&
        State::Instance().swapchainInteropApi == SwapchainInteropApi::Dx11wDx12 &&
        cmd && cmd->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT &&
        queue && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT;
    const auto& state=State::Instance();
    // A stale FG sender is never upgraded into a bridge receipt. The private
    // ordinary parent capability may still run NR on this exact native picture.
    if (!queue || !cmd || !color || !motion || (NativeInputBlockedBySwapChainInterop() && !opticalBridge && !false && !false))
        return false;
    if (!false && Late::PausedForGameFrameGeneration() && !Late::ZzzGameFrameGenerationStale())
    {
        if (!Late::ComposeOnGameFg()) Late::Say(Late::pausedForGameFg);
        return false;
    }
    Late::ComPtr<ID3D12Device> currentDevice;
    if (FAILED(cmd->GetDevice(IID_PPV_ARGS(&currentDevice))))
        return false;
    if (Late::device && Late::device != currentDevice)
    {
        Late::Say("The graphics device changed. Restart the game to use this option.");
        return false;
    }
    if (opticalBridge)
    {
        Late::ComPtr<ID3D12Device> queueDevice;
        if (FAILED(queue->GetDevice(IID_PPV_ARGS(&queueDevice))) || queueDevice != currentDevice) return false;
    }
    Late::device = currentDevice;
    const auto desc = color->GetDesc();
    const bool screenPq = colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    const bool screenScrgb = colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    const bool screenSdr = colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    using DlssNrColourEncoding::Screen;
    const auto screenChoice = DlssNrColourEncoding::ResolveFinished(
        Config::Instance()->DlssNrColourEncoding.value_or_default(), screenPq || screenScrgb || screenSdr,
        screenPq ? Screen::Pq : screenScrgb ? Screen::Scrgb : Screen::Sdr,
        desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT,
        // BGRA too: a Vulkan swapchain is usually B8G8R8A8 (DOOM Eternal's), and Optical F5Low's shared picture keeps
        // it, since swapping the channels on the game's queue needs a blit and the game may present from a compute queue
        // (a blit there is a GPU fault). The pass reads it through views, which order the channels, and its scratch
        // copies take the picture's own format.
        desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM ||
            desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
    DlssNr::ReportColourEncoding(screenChoice.choice, DiagFormatName(desc.Format), "native input");
    if (!screenChoice.supported)
    {
        Late::Say("This screen colour format is not supported.");
        return false;
    }
    // HDR10 (PQ) needs the conversion passes the game-input path records; not done for native input yet.
    if (screenChoice.screen == Screen::Pq)
    {
        Late::Say("Native input does not support HDR10 output yet.");
        return false;
    }
    const bool scrgb = screenChoice.screen == Screen::Scrgb;
    if (!g_compose)
        g_compose = std::make_unique<DlssNr_Dx12>("Neural Rendering", Late::device.Get());

    DlssNrFrameInfo frame {};
    frame.DepthInverted = depthReversed;
    frame.MvScaleX = 1.0f;
    frame.MvScaleY = 1.0f;
    frame.ColourIsLinearHdr = scrgb;
    frame.InputEncoding = screenChoice.shaderConversion;
    frame.ColourEncoding = (uint32_t) screenChoice.choice.encoding;
    frame.ColourEncodingForced = !screenChoice.choice.automatic;
    frame.WhitePointOverride = scrgb ? 203.0f / 80.0f : 0.0f;
    frame.Reset = reset || Late::reset;
    frame.OutputWidth = (unsigned) desc.Width;
    frame.OutputHeight = desc.Height;
    frame.FinishedPicture = true;
    frame.FrameGenerationInput = opticalBridge || false;
    // Optical F5Low measured the motion on this picture, so detail reuse may move detail with it.
    frame.MotionMatchesPicture = true;
    // NativeProducer supplies TrustMask picture-space guides to both callers:
    // unmapped Genshin producer depth is retained but excluded before flow/trust
    // sampling, and BuildGuides returns null instead of a stale depth texture.
    // Only the actual mapped source may therefore mint a non-null aligned guide.
    frame.MotionIsPictureFlow = true;
    frame.DepthIsPictureAligned = depth != nullptr;
    frame.HistoryDistrust = historyDistrust;
    frame.IndependentCommands = true;
    // R583: scope authenticates game/picture, thread, exact queue, list device and measured guides.
    // NativeDriver's callback is inside NativeProducer::Run; Run closes this list and executes it
    // on that same queue. Do not extend this capability to arbitrary native/FG callers or hints.
    frame.OutputArrivalState = pictureState;
    // The first evaluate waits for the epoch to move past the frame the model was made on, and detail reuse numbers
    // frames by it (a step over 1 is a skipped frame). The caller's present count (native::PresentEpoch): each comes
    // after the frame source executed the previous frame's list.
    frame.SubmissionEpoch = epoch;

    DlssNrNative::SetPrecision(Config::Instance()->DlssNrPrecision.value_or_default());
    const auto before = g_nr.successfulDispatches;
    const auto modelCallsBefore=DetailReuse::ledger.modelCalls;
    const auto modelEpochBefore=DetailReuse::ledger.epoch;
    g_compose->Dispatch(cmd, color, depth, motion, color, frame, queue);
    // Dispatch may start a new cadence epoch after a scene/configuration change.
    // Counters from different epochs cannot be subtracted. Keep that observation
    // explicitly unknown instead of wrapping an unsigned count or claiming zero calls.
    const bool modelCallsKnown=modelEpochBefore.owner==DetailReuse::ledger.epoch.owner &&
        modelEpochBefore.config==DetailReuse::ledger.epoch.config &&
        DetailReuse::ledger.modelCalls>=modelCallsBefore;
    const auto modelCalls=modelCallsKnown?DetailReuse::ledger.modelCalls-modelCallsBefore:0;
    const bool ran = g_nr.successfulDispatches > before;
    const auto* inputObservation = native::NrInputObservation::Current(queue, cmd, color, depth, motion,
                                                                      historyDistrust, epoch);
    const auto depthObservation = inputObservation ? inputObservation->depth : native::NrInputObservation::Depth{};
    static thread_local native::NrInputObservation::Reporter inputReporter;
    if (inputReporter.Sample(depthObservation, depth != nullptr, ran))
        LOG_INFO("R849 NR actual input: pid={} epoch={} generation={} sourceFrame={} picture={} "
                 "depth={} motion={} source_depth={} guide_depth={} acquired_count={} paired={} "
                 "matched_driver={} model_composed={} model_calls={} model_calls_known={} integration_depth_contract=optional "
                 "input_scope=ApplyNativeInput raw_or_fg_preview=false submission=UNKNOWN",
                 GetCurrentProcessId(), epoch, inputObservation ? inputObservation->generation : 0,
                 inputObservation ? inputObservation->sourceFrame : 0,
                 inputObservation ? inputObservation->pictureSerial : 0, depth != nullptr, motion != nullptr,
                 native::NrInputObservation::Text(depthObservation.source),
                 native::NrInputObservation::Text(depthObservation.guide), depthObservation.acquiredCount,
                 depthObservation.paired, inputObservation != nullptr, ran,
                 modelCalls,modelCallsKnown);
    Late::bridgeCoverage = {};
    Late::reset = !ran;
    Late::Say(!Config::Instance()->DlssNrApplyModel.value_or_default() ? "NR changes are hidden." :
        ran ? "Applying NR to the finished picture (native input)." : "Preparing NR for the finished picture (native input).");
    if (ran && (++Late::successes == 1 || Late::successes % 300 == 0))
        LOG_INFO("DLSS-NR native input: {} frames, {}x{}", Late::successes, desc.Width, desc.Height);
    return ran;
}

namespace
{
// Colour targets return to UAV and captured guides return to COPY_DEST. A
// borrowed FG list can still execute again after its first fence completes.
struct FgComposeSurfaces
{
    Late::ComPtr<ID3D12Resource> scratch, clean, present, output, gain, depth, motion;
};
constexpr unsigned fgComposeSlotCount = 3;
FgComposeSurfaces fgComposeSlots[fgComposeSlotCount];
DlssNrGpuLifetime::Use fgComposeUses[fgComposeSlotCount];
unsigned nextFgComposeSlot = 0;
bool fgComposeLogged = false;

bool EnsureFgTexture(Microsoft::WRL::ComPtr<ID3D12Resource>& texture, ID3D12Device* device,
                     DXGI_FORMAT format, unsigned width, unsigned height)
{
    if (texture)
    {
        const auto desc = texture->GetDesc();
        if (desc.Format != format || desc.Width != width || desc.Height != height)
            texture.Reset(); // acquired slot has retired on every executing queue
    }
    if (!texture) texture.Attach(CreateScratch(device, format, width, height));
    return texture != nullptr;
}
} // namespace

// Use the DLSS-G keys, never the SR keys left in a reused NGX parameter block.
// Run the model once on HUDLess, then carry its edit to Backbuffer while retaining
// HUD/alpha. Write both real inputs back before FG, without replacing parameters.
bool ApplyToFgInput(ID3D12GraphicsCommandList* cmdList, NVSDK_NGX_Parameter* params)
{
    if (UsesSourceOutput()) return false;
    std::lock_guard<std::recursive_mutex> lock(g_nrMutex);
    if (!Late::ComposeOnGameFg() || !Late::PausedForGameFrameGeneration() || !cmdList || !params ||
        NativeInputBlockedBySwapChainInterop())
        return false;

    unsigned subframe = 1;
    params->Get("DLSSG.MultiFrameIndex", &subframe);
    if (subframe > 1) return false; // already edited the real inputs on subframe 1

    auto* present = GetResource(params, "DLSSG.Backbuffer", "DLSSG.Backbuffer");
    auto* hudless = GetResource(params, "DLSSG.HUDLess", "DLSSG.HUDLess");
    auto* depth = GetResource(params, "DLSSG.Depth", "DLSSG.Depth");
    auto* motion = GetResource(params, "DLSSG.MVecs", "DLSSG.MVecs");
    auto* color = hudless ? hudless : present;
    if (color == nullptr || present == nullptr || motion == nullptr)
    {
        Late::Say("Waiting for DLSS-G finished-picture inputs.");
        return false;
    }

    Late::ComPtr<ID3D12Device> currentDevice;
    if (FAILED(cmdList->GetDevice(IID_PPV_ARGS(&currentDevice)))) return false;
    if (Late::device && Late::device != currentDevice)
    {
        Late::Say("The graphics device changed. Restart the game to use this option.");
        return false;
    }
    Late::device = currentDevice;
    const auto desc = color->GetDesc();
    const auto presentDesc = present->GetDesc();
    const auto format = TypedGuideFormat(desc.Format);
    const auto presentFormat = TypedGuideFormat(presentDesc.Format);
    const auto valid = [](const D3D12_RESOURCE_DESC& d) {
        return d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.SampleDesc.Count == 1 &&
               d.DepthOrArraySize == 1 && d.MipLevels == 1;
    };
    if (!valid(desc) || !valid(presentDesc) || desc.Width != presentDesc.Width || desc.Height != presentDesc.Height)
    {
        Late::Say("DLSS-G finished-picture sizes do not match.");
        return false;
    }

    if (!fgComposeLogged)
    {
        fgComposeLogged = true;
        LOG_INFO("DLSS-NR FG v3: {} {}x{} {} -> {}; Backbuffer {}; depth {}; motion {}x{}",
                 hudless ? "DLSSG.HUDLess" : "DLSSG.Backbuffer", desc.Width, desc.Height,
                 DiagFormatName(desc.Format), DiagFormatName(format), DiagFormatName(presentDesc.Format),
                 depth != nullptr, motion->GetDesc().Width, motion->GetDesc().Height);
    }

    using DlssNrColourEncoding::Screen;
    const bool fp16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const bool unorm = format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R10G10B10A2_UNORM;
    unsigned hdr = 0;
    params->Get("DLSSG.ColorBuffersHDR", &hdr);
    const auto screenChoice = DlssNrColourEncoding::ResolveFinished(
        Config::Instance()->DlssNrColourEncoding.value_or_default(), true,
        fp16 ? Screen::Scrgb : hdr ? Screen::Pq : Screen::Sdr,
        fp16, unorm);
    const bool presentSupported = presentFormat == DXGI_FORMAT_R8G8B8A8_UNORM ||
                                 presentFormat == DXGI_FORMAT_R10G10B10A2_UNORM ||
                                 presentFormat == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!screenChoice.supported || !presentSupported || presentFormat != format || screenChoice.screen == Screen::Pq)
    {
        Late::Say("The frame-generation input colour encoding is not supported (SDR/scRGB required).");
        return false;
    }
    ReportColourEncoding(screenChoice.choice, DiagFormatName(format), "DLSS-G finished picture");
    const bool scrgb = screenChoice.screen == Screen::Scrgb;
    const bool separateHud = color != present;
    const unsigned width = (unsigned) desc.Width, height = desc.Height;
    if (!DlssNrGpuLifetime::AvailableSlots(fgComposeUses))
    {
        Late::Say("Waiting for the game's DLSS-G recordings to retire.");
        return false;
    }
    ResTrack_Dx12::HookLateNrQueue(currentDevice.Get());
    const auto recording = NrRecording(currentDevice.Get(), cmdList);
    const int slot = DlssNrGpuLifetime::AcquireSlot(fgComposeUses, nextFgComposeSlot, recording);
    if (slot < 0) return false;
    auto& surfaces = fgComposeSlots[slot];
    auto ensure = [&](Late::ComPtr<ID3D12Resource>& texture, DXGI_FORMAT f) {
        return EnsureFgTexture(texture, currentDevice.Get(), f, width, height);
    };
    if (!ensure(surfaces.scratch, format) ||
        (separateHud && (!ensure(surfaces.clean, format) || !ensure(surfaces.present, presentFormat) ||
                         !ensure(surfaces.output, presentFormat) ||
                         !ensure(surfaces.gain, DXGI_FORMAT_R16G16B16A16_FLOAT))))
    {
        Late::Say("Could not allocate the DLSS-G finished-picture textures.");
        return false;
    }
    if (!Late::Clone(surfaces.motion, motion) || (depth && !Late::Clone(surfaces.depth, depth)))
    {
        Late::Say("The game's depth or movement data is not supported.");
        return false;
    }
    if (!DlssNrGpuLifetime::Retain(recording, {color, present, depth, motion, surfaces.scratch.Get(),
            surfaces.clean.Get(), surfaces.present.Get(), surfaces.output.Get(), surfaces.gain.Get(),
            surfaces.depth.Get(), surfaces.motion.Get()})) return false;

    const bool compress = Config::Instance()->DlssNrSpatialCompression.value_or_default();
    if (compress)
    {
        if (!Late::AcquireExclusiveModel(recording))
        {
            Late::Say("Waiting for prior GPU work before compressing the native DLSS-G input.");
            return false;
        }
    }

    // The existing native FG adapter uses COPY_DEST for HUDLess and shader-read
    // for Backbuffer/guides at this seam. Restore those states before calling FG.
    const auto colorArrival = hudless ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const auto capture = [&](ID3D12Resource* source, ID3D12Resource* target, D3D12_RESOURCE_STATES arrival) {
        Barrier(cmdList, source, arrival, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Barrier(cmdList, target, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
        cmdList->CopyResource(target, source);
        Barrier(cmdList, target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Barrier(cmdList, source, D3D12_RESOURCE_STATE_COPY_SOURCE, arrival);
    };
    capture(color, surfaces.scratch.Get(), colorArrival);
    if (separateHud)
    {
        capture(color, surfaces.clean.Get(), colorArrival);
        capture(present, surfaces.present.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    for (auto pair : { std::pair { depth, surfaces.depth.Get() }, std::pair { motion, surfaces.motion.Get() } })
    {
        if (pair.first == nullptr)
            continue;
        Barrier(cmdList, pair.first, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmdList->CopyResource(pair.second, pair.first);
        Barrier(cmdList, pair.first, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    DlssNrFrameInfo frame {};
    unsigned inverted = 0, gameReset = 0;
    params->Get("DLSSG.DepthInverted", &inverted);
    params->Get("DLSSG.Reset", &gameReset);
    frame.Reset = gameReset != 0 || Late::reset;
    frame.DepthInverted = inverted != 0;
    frame.MotionVectorsLowResolution = motion->GetDesc().Width < width || motion->GetDesc().Height < height;
    frame.FinishedPicture = true;
    frame.FrameGenerationInput = true;
    frame.FgCompressionRecording = compress;
    // Explicit experimental opt-in: scene-only (HUDLess) input, never the UI backbuffer.
    // This permits game-vector detail transport; it does not certify postprocess motion.
    frame.MotionMatchesPicture = hudless != nullptr && Config::Instance()->DlssNrGameMotionReuse.value_or_default();
    frame.IndependentCommands = false; // this is the game's command list
    frame.ColourIsLinearHdr = scrgb;
    frame.InputEncoding = screenChoice.shaderConversion;
    frame.ColourEncoding = (uint32_t) screenChoice.choice.encoding;
    frame.ColourEncodingForced = !screenChoice.choice.automatic;
    frame.WhitePointOverride = scrgb ? 203.0f / 80.0f : 0.0f;
    frame.OutputWidth = width;
    frame.OutputHeight = height;
    frame.RenderSubrectWidth = (unsigned) motion->GetDesc().Width;
    frame.RenderSubrectHeight = motion->GetDesc().Height;
    params->Get("DLSSG.MvecScaleX", &frame.MvScaleX);
    params->Get("DLSSG.MvecScaleY", &frame.MvScaleY);
    params->Get("DLSSG.MVecsSubrectWidth", &frame.RenderSubrectWidth);
    params->Get("DLSSG.MVecsSubrectHeight", &frame.RenderSubrectHeight);
    params->Get("DLSSG.DepthSubrectBaseX", &frame.DepthSubrectBaseX);
    params->Get("DLSSG.DepthSubrectBaseY", &frame.DepthSubrectBaseY);
    params->Get("DLSSG.MVecsSubrectBaseX", &frame.MotionSubrectBaseX);
    params->Get("DLSSG.MVecsSubrectBaseY", &frame.MotionSubrectBaseY);
    frame.OutputArrivalState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    frame.SubmissionEpoch = State::Instance().frameCount;

    if (depth)
        Barrier(cmdList, surfaces.depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    Barrier(cmdList, surfaces.motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    DlssNrNative::SetPrecision(Config::Instance()->DlssNrPrecision.value_or_default());

    if (!g_compose)
        g_compose = std::make_unique<DlssNr_Dx12>("Neural Rendering", Late::device.Get());
    const auto before = g_nr.successfulDispatches;
    {
        DlssNrCurrentOutput::DeferEndpoint captureAtFinalEndpoint;
        g_compose->Dispatch(cmdList, surfaces.scratch.Get(), depth ? surfaces.depth.Get() : nullptr,
                            surfaces.motion.Get(), surfaces.scratch.Get(), frame, nullptr);
    }

    Barrier(cmdList, surfaces.motion.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_COPY_DEST);
    if (depth)
        Barrier(cmdList, surfaces.depth.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_COPY_DEST);

    bool ran = g_nr.successfulDispatches > before;
    const bool applyModel = Config::Instance()->DlssNrApplyModel.value_or_default();
    if (ran && applyModel && separateHud)
    {
        ScopedNrStateEnvelope stateEnvelope(cmdList);
        for (auto* texture : { surfaces.clean.Get(), surfaces.scratch.Get(), surfaces.present.Get() })
            Barrier(cmdList, texture, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        DlssNrConstants transfer {};
        transfer.Mode = 5; // existing finished-colour shader: bounded log-gain
        transfer.Width = width; transfer.Height = height;
        transfer.WhitePoint = 1.0f;
        transfer.TransferStrength = scrgb ? 1.0f : 0.0f;
        transfer.MaxRatio = std::clamp(Config::Instance()->DlssNrMaxRatio.value_or_default(), 1.0f, 8.0f);
        ran = g_compose->DispatchResidualPass(cmdList, transfer, surfaces.clean.Get(), surfaces.scratch.Get(),
                                              nullptr, nullptr, surfaces.gain.Get());
        Barrier(cmdList, surfaces.gain.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transfer.Mode = scrgb ? 3 : 2;
        if (ran)
            ran = g_compose->DispatchResidualPass(cmdList, transfer, surfaces.present.Get(), nullptr,
                                                  surfaces.gain.Get(), nullptr, surfaces.output.Get());
        Barrier(cmdList, surfaces.gain.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        for (auto* texture : { surfaces.clean.Get(), surfaces.scratch.Get(), surfaces.present.Get() })
            Barrier(cmdList, texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    const auto writeBack = [&](ID3D12Resource* target, ID3D12Resource* edited, D3D12_RESOURCE_STATES arrival) {
        Barrier(cmdList, edited, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Barrier(cmdList, target, arrival, D3D12_RESOURCE_STATE_COPY_DEST);
        cmdList->CopyResource(target, edited);
        Barrier(cmdList, target, D3D12_RESOURCE_STATE_COPY_DEST, arrival);
        Barrier(cmdList, edited, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    };
    if (ran && applyModel)
    {
        writeBack(color, surfaces.scratch.Get(), colorArrival);
        if (separateHud)
            writeBack(present, surfaces.output.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    Late::bridgeCoverage = {};
    Late::reset = !ran;
    Late::Say(!Config::Instance()->DlssNrApplyModel.value_or_default()
                  ? "NR changes are hidden."
                  : ran ? "Applying NR to DLSS-G finished-picture inputs (6X compatible)."
                        : "Preparing NR for the frame-generation input.");
    if (ran && (++Late::successes == 1 || Late::successes % 300 == 0))
        LOG_INFO("DLSS-NR finished picture (FG v3): {} frames, {}x{}, HUD preserved {}", Late::successes, width, height, separateHud);
    return ran;
}
