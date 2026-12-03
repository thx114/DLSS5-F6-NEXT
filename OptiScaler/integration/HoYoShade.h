#pragma once
#include "HoYoShadePolicy.h"
#include "HoYoShadeStatus.h"
#include "HoYoShadeSchedule.h"
#include "HoYoShadeColorSafety.h"
#include "HoYoShadeOwnedRuntime.h"
#include "HoYoShadeDepth.h"
#include "HoYoShadeColorContract.h"
#include <Windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <array>
#include <memory>
#include <native/NativeSubmissionReceipt.h>
#include <native/FrameContract.h>


namespace interop {struct BeforeSrInput;}
#ifdef HOYOSHADE_STAGE_TEST
namespace reshade::api {struct effect_runtime;}
#endif

namespace HoYoShade
{
// Existing loaded core only. This capability neither registers an addon nor
// creates/enables an effect runtime. Its module is pinned for process lifetime.
struct ExistingFactoryOwner;
using ExistingFactoryOwnerRef=std::shared_ptr<const ExistingFactoryOwner>;
ExistingFactoryOwnerRef AcquireExistingFactoryOwner(const void* terminal,const char* symbol) noexcept;
using FactoryOwnerFreeze=bool(*)(void*,const void*,const void*,size_t,const MEMORY_BASIC_INFORMATION&);
bool ExistingFactoryOwnerIntact(const ExistingFactoryOwnerRef&,const void* terminal,const char* symbol,
                               FactoryOwnerFreeze freeze=nullptr,void* context=nullptr) noexcept;
namespace NaturalAssociation {class Source;}
// Real bridge enrollment supplies the source chain; devices alone cannot pick
// between multiple swapchains. Proofs borrow its current backbuffer per call.
void RegisterBridgeSource(const void* wrapper, IDXGISwapChain*, ID3D11Device*) noexcept;
void ForgetBridgeSource(const void* wrapper) noexcept;
class BridgeSourceResize final {
    const void* wrapper;
public:
    explicit BridgeSourceResize(const void*) noexcept;
    ~BridgeSourceResize();
    void Complete(HRESULT realResult) noexcept;
    BridgeSourceResize(const BridgeSourceResize&) = delete;
    BridgeSourceResize& operator=(const BridgeSourceResize&) = delete;
};
void BeginBeforeSrSource(ID3D11DeviceContext*, uint64_t stream) noexcept;
std::shared_ptr<const NaturalAssociation::Source> CaptureBridgeSource(ID3D11Device*, uint64_t stream) noexcept;
// Bind the one active acquired source to a unique current callback lifetime /
// epoch before producer work. A missing/ambiguous/consumed source stays denied.
void BindNaturalSource(const NaturalAssociation::Source* source) noexcept;
void Initialize(HMODULE self, bool enabled, unsigned stage) noexcept;
// UI publishes a coherent request only: no SDK/GPU work, blocking mutex,
// preset/config write or DLL loading occurs on this call's thread.
bool Reconfigure(bool enabled, unsigned stage) noexcept;
struct LiveSettingsStatus
{
    bool readable = false, initialized = false, connecting = false, accepted = false;
    bool desiredEnabled = false, appliedEnabled = false, appliedKnown = false;
    unsigned desiredStage = 2, appliedStage = 2;
    uint64_t desiredGeneration = 0, appliedGeneration = 0;
    bool pending = false; // Configuration has not reached a CPU owner boundary.
    bool waitingForEpoch = false; // Latest resolved source only, never all runtimes.
    uint64_t waitingStream = 0, waitingGeneration = 0;
    uint32_t retainedTransactions = 0;
    Reason connectionReason = Reason::Disabled;
};
LiveSettingsStatus ReadLiveSettings() noexcept;
// Narrow observation subscription only. No status snapshot, polling, resource
// export or GPU admission. A zero publication means Full, including contention.
// settings may be zero only for a checked, unstarted/off lifetime. Enabled
// idle additionally requires complete live zero-technique selection at the
// existing claim boundary; selected-but-not-ready never grants this token.
struct ObservationDemand {
    uint64_t settings = 0;
    uint64_t publication = 0; // Revoked before lifecycle/selection/real-owner publication.
    bool enabledIdle = false;
    bool Current() const noexcept;
};
ObservationDemand ReadObservationDemand() noexcept;
// Real Evaluate/Present owner interval, including nested calls. Only an outer
// entry can apply settings; never UI/loader/core callbacks. Old natural epochs
// gate only their resolved source, never another stream or a game/frame counter.
class RenderOwnerScope final
{
    bool entered = false;
public:
    RenderOwnerScope() noexcept;
    ~RenderOwnerScope();
    RenderOwnerScope(const RenderOwnerScope&) = delete;
    RenderOwnerScope& operator=(const RenderOwnerScope&) = delete;
};
#ifdef HOYOSHADE_STAGE_TEST
namespace Testing {
inline bool filterDepthFlipY = false;
struct SelectionCacheStatus {
    bool available = false, reloadObserved = false;
    bool topologyCached = false, uniformsCached = false;
    bool ownedReloadObserved = false, mappingComplete = false, mappingCached = false;
    uint64_t revision = 0, topology = 0, graphBuilds = 0, snapshots = 0;
    uint64_t ownedRevision = 0, uniforms = 0;
};
SelectionCacheStatus ReadSelectionCache(reshade::api::effect_runtime*) noexcept;
// Standalone host only. Reuses the exact loaded-core identity/API20 handshake
// and callbacks; no fabricated SDK object or alternate product loader.
bool ConnectHost(HMODULE self, const char* config, Stage stage, bool soleRuntime = false) noexcept;
void EnableHost(bool enabled) noexcept;
void SetBeforeSrWaitHook(void(*hook)() noexcept) noexcept;
// Supplies pre-Present facts from a real runtime and its live native chain.
// This tests placement and pixels, not the backend's event dispatch order.
bool BeforePresent(reshade::api::effect_runtime*, IDXGISwapChain*) noexcept;
}
#endif
bool Selected(Stage stage) noexcept;
struct ExternalSrInput {
    ID3D12Resource* color = nullptr;
    ID3D12Resource* depth = nullptr;
    UINT colorX = 0, colorY = 0, depthX = 0, depthY = 0, width = 0, height = 0;
    bool depthDirectionKnown = false, reversed = false;
    uint64_t stream = 0;
};
bool RecordExternalBeforeSr(ID3D12CommandList*, const ExternalSrInput&) noexcept;
enum class BeforeSrUnknownTransfer { Reject, NeoRgba8SourceValues };
// Set once from the F6-managed ReShade INI. External runtimes keep the default.
BeforeSrUnknownTransfer ManagedBeforeSrUnknownTransfer() noexcept;
// Same-call admission hint for the real native producer, before splitting its
// recording. Uses the accepted core and this bound source's executable
// selection. It grants no submission authority; RenderStage rechecks all facts.
bool NativeBeforeSrAvailable(const NaturalAssociation::Source* source) noexcept;
// Independent of enabled/stage. Disabling HoYo or notifying resize cannot
// make an already uncertain physical color consumable. New chains are isolated.
ConsumerAccess ColorConsumers(IDXGISwapChain* chain) noexcept;
void QuarantineColor(IDXGISwapChain* chain, ID3D12CommandQueue* queue,
                     ID3D12Device* device, ID3D12Resource* color, uint64_t generation) noexcept;
// Recoverable content ambiguity is separate from permanent GPU quarantine.
// This uncopyable capability owns one exact stream/generation/tail denial.
// It can reserve old-buffer discard only after that GPU tail actually completes;
// only a successful real resize commits discard. It never clears quarantine.
class PhysicalContentHold final {
    uint64_t token = 0;
public:
    PhysicalContentHold() = default;
    PhysicalContentHold(const PhysicalContentHold&) = delete;
    PhysicalContentHold& operator=(const PhysicalContentHold&) = delete;
    bool Active() const noexcept { return token != 0; }
    bool Publish(IDXGISwapChain*, ID3D12CommandQueue*, ID3D12Device*, ID3D12Resource*,
                 uint64_t owner, uint64_t generation, ID3D12Fence*, uint64_t tail) noexcept;
    bool ReserveDiscard(IDXGISwapChain*, uint64_t owner, uint64_t generation) noexcept;
    bool ResizeAccess(IDXGISwapChain*, uint64_t owner, uint64_t generation) const noexcept;
    bool CommitDiscard(IDXGISwapChain*, uint64_t owner, uint64_t oldGeneration,
                       uint64_t newGeneration, HRESULT realResizeResult) noexcept;
    void CancelDiscard() noexcept;
};
// Transient admission for an exact physical API12 color writer, independent
// of the driver/menu mutex. The destructor quarantines an abandoned writer;
// FinishAfterReturn closes only this CPU recording interval, never a denial.
class ColorWriteScope {
public:
    ColorWriteScope(bool enabled, ID3D12Device* device, ID3D12CommandQueue* queue,
                    ID3D12Resource* color, IDXGISwapChain* chain = nullptr) noexcept;
    ~ColorWriteScope();
    ColorWriteScope(const ColorWriteScope&) = delete;
    ColorWriteScope& operator=(const ColorWriteScope&) = delete;
    bool Acquired() const noexcept { return token != 0; }
    // Call only after source.Return: uncertain=false means untouched OR the
    // real producer/consumer restored entry state and queued its completion.
    void FinishAfterReturn(bool uncertain) noexcept;
private:
    uint64_t token = 0;
};
// R061: exact wrapper enrollment grants resize coverage, never GPU authority.
// No COM ownership, SDK work, config/UI change or per-frame registration.
void RegisterDirectChain(IDXGISwapChain*, const void* wrapper) noexcept;
void ForgetDirectChain(IDXGISwapChain*, const void* wrapper) noexcept;
class DirectResizeScope final
{
    unsigned chainSlot_ = 32;
    uint64_t lifetime_ = 0;
    bool resourceOnly_ = false;
    OwnedRuntime::Retirement state_ = OwnedRuntime::Retirement::Ready;
    std::array<OwnedRuntime::ResourceCollection, OwnedRuntime::Capacity> collections_;
public:
    DirectResizeScope(IDXGISwapChain*, const void* wrapper) noexcept;
    ~DirectResizeScope();
    DirectResizeScope(const DirectResizeScope&) = delete;
    DirectResizeScope& operator=(const DirectResizeScope&) = delete;
    HRESULT Result() const noexcept;
    void Complete(HRESULT realResult) noexcept;
};
// A real queue Signal after the producer's Execute, or after an already
// submitted cross-API upload + queue Wait. Never mint from a recording game list.
struct ProducerReady
{
    ID3D12CommandQueue* queue = nullptr;
    ID3D12Fence* fence = nullptr;
    uint64_t value = 0;
    native::NativeSubmission submission;
    uint64_t generation = 0, batch = 0;
};
enum class NaturalSourceContract : unsigned {
    TypedBackbuffer, BeforeSrExactDevice, BeforeSrOwnedRuntimeWithSelectionDonor, BeforeSrNativeProducer,
    BeforeSrInput
};
struct ColorEndpoint
{
    std::shared_ptr<void> inputOwner; // both API objects for a shared SR input batch
    Stage stage = Stage::BeforeNr;
    ID3D12Resource* color = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ProducerReady ready;
    uint64_t stream = 0, generation = 0, frame = 0;
    uint32_t width = 0, height = 0;
    // Active color rectangle in subresource 0, in native texels. Only the
    // legacy BeforeSR exact-device route may crop a larger allocation.
    // All picture/native contracts remain full-resource, with origin (0,0).
    uint32_t colorX = 0, colorY = 0;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    bool stateKnown = false, sdr = false;
    ColorContract::DeclaredInput declaredInput; // exact BeforeSR source/view/transport, same call only
    ColorMode colorMode = ColorMode::TransferQualified;
    bool requiresNeoSourceValues = false; // Unknown transfer admitted by the managed opt-in.
    // Scheduling device entry and exact source buffer, NOT an SDK native
    // device alias. A synchronous typed proof resolves the resource owner.
    uint64_t naturalDevice = 0, naturalBackbuffer = 0;
    const NaturalAssociation::Source* naturalSource = nullptr; // borrowed active scope
    // For Genshin BeforeSR, naturalDevice is ONLY the D3D11 producer owner
    // observation. It must not match or select a natural runtime GPU device.
    // That low-resolution input is not a typed-backbuffer Source. The owned
    // runtime takes color/queue from the exact D3D12 transport; the unique live
    // natural donor supplies selection plus bounded empty-RTV suppression.
    NaturalSourceContract naturalContract = NaturalSourceContract::TypedBackbuffer;
    OutputKind output = OutputKind::Original;
    Depth::Input depth; // optional real leased input; never modifies SR/NR parameters
    PhysicalSource physicalSource;
    OutputToken outputToken;
};
inline ColorContract::Formats ResolveColorFormats(const ColorEndpoint& e, DXGI_FORMAT actual) noexcept
{
    if (!e.declaredInput) return e.colorMode == ColorMode::TransferQualified ? ColorContract::Resolve(actual) : ColorContract::Formats{};
    const bool sourceValues=e.colorMode == ColorMode::SourceValuesBeforeSr &&
        e.declaredInput.formats.transport.domain == ColorContract::Domain::SourceValues;
    if ((!e.sdr && !sourceValues) || e.stage != Stage::BeforeSr || e.output != OutputKind::Original ||
        (!sourceValues && e.colorMode != ColorMode::TransferQualified) ||
        e.naturalContract != NaturalSourceContract::BeforeSrInput ||
        !e.declaredInput.Matches(e, actual)) return {};
    return e.declaredInput.formats.transport;
}
// Synchronous copyback observation for the next selected SR call. It carries
// no ownership or GPU-completion authority; the existing owned transaction
// retains the real inputs and scratch through its own queue/fence retirement.
struct BeforeSrCopyback
{
    ID3D12Resource* color = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    uint64_t stream = 0, generation = 0, frame = 0;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    void Recorded(const ColorEndpoint& e) noexcept
    {
        if (e.stage == Stage::BeforeSr)
            *this = {e.color, e.queue, e.stream, e.generation, e.frame,
                e.colorX, e.colorY, e.width, e.height, e.state};
    }
    bool Matches(const ColorEndpoint& e) const noexcept
    {
        return color && queue && e.stage == Stage::BeforeSr && e.stateKnown &&
            color == e.color && queue == e.queue && stream == e.stream &&
            generation == e.generation && frame == e.frame &&
            x == e.colorX && y == e.colorY && width == e.width && height == e.height && state == e.state;
    }
};
struct StageResult
{
    Reason reason = Reason::Disabled;
    NativeColorAdmission nativeColor = NativeColorAdmission::NotRequested;
    Attempt attempt;
    OwnedRuntime::Completion completion;
    BeforeSrCopyback beforeSr;
    uint64_t techniques = 0;
    uint64_t recordedTechniques = 0; // includes a private IPC warmup, never implies copyback
    bool inputWarmup = false;
    bool depthAvailable = false; // actual owned DEPTH binding reflected by the core
#ifdef HOYOSHADE_STAGE_TEST
    bool depthSamplesSource = false;
    Depth::Transform depthTransform = Depth::Transform::None;
#endif
    bool Submitted() const noexcept { return attempt.state == SubmissionState::Submitted; }
    // Execution evidence only. Identity/pass-through techniques need not change pixels.
    bool EffectsExecuted() const noexcept { return Submitted() && techniques != 0; }
    bool BeforeSrInputMatches(const ColorEndpoint& e) const noexcept
    { return EffectsExecuted() && beforeSr.Matches(e); }
    // Legacy native scheduling name; never use as pixel-delta acceptance.
    bool PictureChanged() const noexcept { return EffectsExecuted(); }
    bool Uncertain() const noexcept { return attempt.state == SubmissionState::RecordedOrUncertain; }
};
StageResult RenderStage(const ColorEndpoint& endpoint) noexcept;
// Called after the DX11-to-DX12 DLSS submission and its output handoff succeeded.
void ReportBeforeSrDlssOutput(const StageResult&, const ColorEndpoint&,
    ID3D12Resource* output, uint64_t fenceValue) noexcept;
// Same-context native transaction. The caller temporarily supplies Color() to
// vendor SR. Destruction seals the EVENT after that final SR read, never before.
class BeforeSrDx11 final {
    OwnedRuntime::Lease lease_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> color_;
    uint64_t stream_ = 0, frame_ = 0, recorded_ = 0;
public:
    BeforeSrDx11(ID3D11DeviceContext*,const interop::BeforeSrInput*,uint64_t stream) noexcept;
    ~BeforeSrDx11();
    ID3D11Texture2D* Color() const noexcept {return color_.Get();}
    BeforeSrDx11(const BeforeSrDx11&)=delete;
    BeforeSrDx11& operator=(const BeforeSrDx11&)=delete;
};
// Observe an executable selection on the source's owning thread. This does
// NOT suppress natural effects. Only an admitted physical output may suppress
// its exact natural runtime, after owned techniques and submission succeed.
PhysicalSource PreparePhysicalSource(IDXGISwapChain* source) noexcept;
// Exact scoped snapshot release; stale/destroyed/reused runtime cannot release
// another ticket. No natural effects state or natural frame is modified.
// Nonblocking collection before DXGI resize; no backbuffer reference may remain.
void RetirePhysicalOutput(uint64_t stream) noexcept;
// Exact DX12 original backbuffer after optional Present NR, before Opt overlay.
// Physical generated frames require a provider contract; never inferred here.
StageResult RenderPresentOriginal(IDXGISwapChain* chain, ID3D12CommandQueue* queue,
                                  bool sdr, uint64_t frame) noexcept;
void NotifyNativeSubmit(ID3D12CommandQueue* queue, UINT count,
                        ID3D12CommandList* const* lists) noexcept;
}
