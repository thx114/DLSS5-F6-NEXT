#pragma once

#include "GimiPhysicalPackageTail.h"

#include "GimiDx11Resources.h"
#include "GimiDx11Raster.h"
#include "GimiBufferCompute.h"

namespace gimi
{
class Dx11ExecutionLease;

class Dx11RasterOwners final
{
    struct Pin
    {
        Microsoft::WRL::ComPtr<IUnknown> object;
        std::shared_ptr<const void> owner;
        std::size_t bucket = 0;
        const void* Key() const noexcept { return object ? object.Get() : owner.get(); }
    };
    static constexpr std::size_t Capacity = 512;
    std::array<Pin, Capacity> pins_{};
    std::array<std::uint16_t, Capacity * 2> lookup_{};
    std::size_t count_ = 0;
    bool Keep(IUnknown* object, const std::shared_ptr<const void>& owner) noexcept;
public:
    bool Keep(IUnknown* object) noexcept { return Keep(object, {}); }
    bool Keep(const std::shared_ptr<const void>& owner) noexcept { return Keep(nullptr, owner); }
    std::size_t Count() const noexcept { return count_; }
    void Trim(std::size_t count = 0) noexcept;
};

enum class Dx11ExecutionOutcome : std::uint8_t { NoGpuWork, Submitted, Quarantine };
enum class Dx11MeshReadOutcome : std::uint8_t { Submitted, OutsideWrite, UnprovenWriter, PhysicalTailSubmitted };
struct Dx11PhysicalTailAction
{
    UINT begin = 0, end = 0;
    Id program = InvalidId;
    bool selectedCustomIndex = false, actualSavedIa0 = false, explicitIa0 = false;
};
struct Dx11MeshReadRange
{
    const Dx11RetainedBinding* stream = nullptr;
    UINT begin = 0, end = 0;
};

struct Dx11PackagePoseKey
{
    std::uint64_t layout = 0, vertexShader = 0, geometryShader = 0, position = 0, blend = 0;
    UINT positionStride = 0, positionOffset = 0, blendStride = 0, blendOffset = 0, first = 0, count = 0;
    std::uint64_t nativePosition = 0, nativeBlend = 0;
    UINT nativePositionStride = 0, nativePositionOffset = 0, nativeBlendStride = 0, nativeBlendOffset = 0;
    explicit operator bool() const noexcept { return position && blend && nativePosition && nativeBlend; }
    bool operator==(const Dx11PackagePoseKey&) const noexcept = default;
};

// Implemented by the EXISTING hook/runtime owner, not a second renderer. Its
// reserved fixed-capacity slot owns the packet independently of the executor.
// CPU return is not GPU completion: Submitted/Quarantine retain it through the
// caller's real existing submission fence/retire path. UINT64_MAX is failure,
// not completion. Shutdown/failed Signal retains/quarantines it as usual.
class Dx11DrawOwner
{
public:
    virtual ~Dx11DrawOwner() = default;
    virtual bool Current(ID3D11Device*, ID3D11DeviceContext*, const DrawEpochs&) const noexcept = 0;
    // Atomically reserve GPU retention AND the ordered alias journal before any
    // setter/draw. Validate previous/new alias leases and pre-reserve persistent
    // alias ownership; Submitted cannot subsequently fail to publish ownership.
    // On false, retain nothing. On true, own packet until Cancelled (no GPU),
    // real completion (Submitted), or the existing quarantine teardown policy.
    // These callbacks must not allocate, issue GPU work or mutate GPU bindings.
    virtual bool Reserve(std::shared_ptr<const Dx11ExecutionLease> packet,
                         std::uint64_t& reservation) noexcept = 0;
    // The same packet appends retained owners under this serial invocation.
    // Extend authenticates the new alias range before the next GPU operation;
    // Commit publishes only that successfully submitted prefix. Neither retires
    // a reader or signals a fence. False stops all continuation immediately.
    virtual bool Extend(std::uint64_t reservation, std::uint64_t parameterRevision) noexcept = 0;
    virtual bool Commit(std::uint64_t reservation) noexcept = 0;
    virtual bool Finish(std::uint64_t reservation, Dx11ExecutionOutcome) noexcept = 0;

    // Enter/leave the ORIGINAL internal suppression used by GenericDepth
    // (saved t_genshinCapture/t_copying or its existing owner equivalent).
    // No executor-owned substitute TLS. A successful enter must be observable
    // by InternalActive; leave restores the saved nesting state.
    virtual bool EnterInternal(ID3D11DeviceContext*, std::uint64_t& nesting) noexcept = 0;
    virtual bool InternalActive(ID3D11DeviceContext*) const noexcept = 0;
    virtual void LeaveInternal(ID3D11DeviceContext*, std::uint64_t nesting) noexcept = 0;

    // One physical operation: MI bindings are ready; the existing hook owner
    // prepares TAA, observes final bindings, invokes the authentic trampoline,
    // closes observation and TAA, then returns before MI restores its bindings.
    // Effects includes TAA preparation even if no raster could be issued.
    virtual Dx11RasterResult SubmitRaster(ID3D11DeviceContext*, const Dx11RasterCommand&) noexcept = 0;
    virtual bool SupportsIndexedInstanced() const noexcept { return false; }
    virtual bool SupportsRaster(bool indexed) const noexcept { return indexed; }
    virtual const char* PackageMeshReadRefusal(const Dx11RetainedBinding&, UINT, UINT,
                                              const Dx11RetainedBinding* currentPosition) const noexcept { return nullptr; }
    virtual bool CoversPhysicalPackageTail(const Dx11RetainedBinding&, const Dx11RetainedBinding&,
                                           Dx11PhysicalTailAction) const noexcept { return false; }
    virtual std::shared_ptr<const Dx11PackageStream> AcquirePackageStream(const Dx11StreamOutputTarget&,
                                                                         UINT requiredBytes) noexcept { return {}; }
    virtual Dx11PhysicalPackageTail PreparePhysicalPackageTail(const Dx11StreamOutputTarget&,
        UINT nativeBytes, UINT replacementBytes, const Dx11StreamOutputContract&) noexcept { return {}; }
    virtual void ObserveMeshRead(const Dx11RetainedBinding&, UINT slot, UINT begin, UINT end, const Action&,
                                 bool replacement, Dx11MeshReadOutcome, Dx11MeshReadRange primary, const char* refusal) noexcept {}
};

enum class Dx11ExecutionError : std::uint8_t
{
    None, Disabled, InvalidRequest, Busy, WrongOwner, WrongContext, Unsupported,
    UnsupportedParameter, Prepare, Tape, Capacity, Binding, Generation, Layout,
    Hazard, IndexBounds, VertexBounds, Retention, Suppression, Raster, OwnerChanged,
    OutlineMaterial, OutlineSampler, PixelMaterial, PixelSampler, VertexConstant, VertexShader
};
struct Dx11ExecutionResult
{
    Dx11ExecutionError error = Dx11ExecutionError::None;
    PrepareResult prepared;
    std::uint32_t action = 0, rasterCalls = 0;
    bool originalCalled = false, originalSkipped = false;
    // True only after consuming a real boundary, OR once any GPU operation may
    // have been issued. Caller must NEVER draw fallback original in that case,
    // including Quarantine/partial failure. Preflight failure leaves false.
    bool consumed = false, quarantined = false;
    bool nativeReturnJournalPending = false;
    bool nativeSnapshotOriginal = false;
    const char* failureReason = nullptr; // static text, no draw allocation
    UINT failureSlot = UINT_MAX, failureDetail = 0;
    UINT failureOp = UINT_MAX;
    const char* bindingReadFailure = nullptr; // static text for a failed checked query
    Id vertexConstantSlot = InvalidId;
    const char* vertexConstantReason = nullptr; // static text, no draw allocation
    D3D11_BUFFER_DESC vertexConstantDesc{};
    UINT vertexConstantFirst = 0, vertexConstantCount = 0, vertexConstantRequired = 0;
    explicit operator bool() const noexcept { return error == Dx11ExecutionError::None; }
    bool SubmittedSelectedRaster() const noexcept { return *this && consumed && rasterCalls && !nativeSnapshotOriginal; }
};

using Dx11SubmitInstancedStream = bool (*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT) noexcept;

struct Dx11ExecutionRequest
{
    // The outer runtime MUST test the shared enable gate before owner locking,
    // resource lookup, interpreter work or allocation. This is a second early
    // check; a disabled call touches no context/state/provider/owner.
    bool enabled = false;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    CommandState* commands = nullptr;
    const ProgramInvocation* programs = nullptr;
    std::uint32_t programCount = 0;
    // The manually selected component must actually be reached by the shader
    // entry/check tape. A matching resource alone cannot authorize execution.
    Id requiredProgram = InvalidId;
    const OverrideRequirement* requiredOverrides = nullptr; // synchronous, at most 32
    std::uint32_t requiredOverrideCount = 0;
    DrawContext draw;
    CommandQueries queries;
    std::shared_ptr<const Dx11StaticResources> statics;
    Dx11PipelineBinding pipeline;
    Dx11ResourceProvider* resources = nullptr;
    Dx11DrawOwner* owner = nullptr;
    Dx11OriginalDrawIndexed original = nullptr;
    Dx11OriginalDraw originalDraw = nullptr;
    Dx11OriginalDrawIndexedInstanced originalInstanced = nullptr;
    // Optional immutable Plan-sized guard. An independent observation can
    // never execute an unselected resource replacement through Check or Run.
    const std::uint8_t* observationPrograms = nullptr;
    const std::uint8_t* selectionPrograms = nullptr; // Plan-sized, selected tape only
    bool requirePackageCheck = false;
    std::shared_ptr<Dx11BufferCompute> bufferCompute;
    std::shared_ptr<const BufferComputeLibrary> apmiShaders;
    Dx11ApmiDrawSource* apmi = nullptr;
    bool privateComputeObservation = false;
    bool isolatePackageStream = false;
    bool skipOnlyUnderPressure = false;
    bool useRasterBatch = false;
    bool allowNativeReturnJournal = false;
    bool allowNativeSnapshotDraw = false;
    bool allowGenericApmi = false;
    Dx11SubmitInstancedStream submitInstancedStream = nullptr;
};

// Serially appended during Execute, read-only after Finish; arrays and COM owners were
// allocated at executor construction. Runtime Reserve receives the shared owner
// BEFORE the first GPU effect. It must retain it even if the executor dies.
// Alias data is available during Reserve for its persistent ownership journal.
struct Dx11ApmiMaterialPublication
{
    Id slot = InvalidId;
    std::shared_ptr<const Dx11ApmiMaterialSnapshot> snapshot;
};

class Dx11ExecutionLease final
{
    friend class Dx11Executor;
    struct Storage;
    std::unique_ptr<Storage> state_;
    explicit Dx11ExecutionLease(std::uint32_t maxActions);
public:
    ~Dx11ExecutionLease();
    Dx11ExecutionLease(const Dx11ExecutionLease&) = delete;
    Dx11ExecutionLease& operator=(const Dx11ExecutionLease&) = delete;
    const Dx11AliasChange* Aliases() const noexcept;
    std::uint32_t AliasCount() const noexcept;
    const Dx11RetainedBinding* Resources() const noexcept;
    std::uint32_t ResourceCount() const noexcept;
    const Dx11PipelineBinding& Pipeline() const noexcept;
    const std::shared_ptr<const Plan>& PlanOwner() const noexcept;
    const std::shared_ptr<const Dx11StaticResources>& ParameterOwner() const noexcept;
    std::uint64_t InitialParameterRevision() const noexcept;
    const Dx11StreamOutputBinding& StreamOutput() const noexcept;
    const std::array<std::uint64_t, D3D11_SO_BUFFER_SLOT_COUNT>& StreamBytesIssued() const noexcept;
    const std::shared_ptr<const Dx11PackageStream>& PackageStream() const noexcept;
    Dx11PackagePoseKey PackagePoseKey() const noexcept;
    std::uint64_t NativeStreamBytesIssued() const noexcept;
    Dx11PhysicalPackageTail PhysicalPackageTailPlanned() const noexcept;
    Dx11PhysicalPackageTail PhysicalPackageTailIssued() const noexcept;
    bool UsesRasterBatch() const noexcept;
    std::span<const Dx11ApmiMaterialPublication> ApmiMaterials() const noexcept;
    bool KeepRasterOwners(Dx11RasterOwners&) const noexcept;
    // The serial retirement owner calls this only after the packet fence.
    void Retire() const noexcept;
};

// One serial authenticated immediate-context owner. Construct at load/device
// preparation; no locks, IO, hash, readback, fence, Flush, CPU wait or growing
// allocations in Execute. Parameter versions upload only after reservation.
// Bounded original GS/SO only; no instanced/deferred/indirect/HS/DS/ORFix claim. Geometry is issued with
// the game's qualified shaders/layout; no dummy GPU handler or external loader.
class Dx11ParameterFlights;
class Dx11Executor final
{
    struct Storage;
    std::unique_ptr<Storage> state_;
    Dx11ExecutionResult ExecuteInvocation(const Dx11ExecutionRequest&, bool& retryLegacy) noexcept;
public:
    // Failure to initialize throws only at this off-draw load boundary. Tape
    // capacity must cover Plan::Limits().actions; bounded in [1,4096], flights
    // in [1,16]. Exhaustion bypasses before touching the GPU, without a wait.
    Dx11Executor(std::uint32_t maxActions, std::uint32_t flights, ID3D11Device* device,
                 const std::shared_ptr<const Dx11StaticResources>& statics,
                 std::shared_ptr<const Dx11ParameterFlights> parameterFlights);
    ~Dx11Executor();
    Dx11Executor(const Dx11Executor&) = delete;
    Dx11Executor& operator=(const Dx11Executor&) = delete;
    Dx11ExecutionResult Execute(const Dx11ExecutionRequest&) noexcept;
};
} // namespace gimi
