#ifdef _USRDLL
#include <SysUtils.h>
#include <Config.h>
#else
template<class... Args> static void LOG_INFO(const char*, const Args&...) noexcept {}
#endif
#include "ZzmiDx12.h"
#include <mods/MiAuthorization.h>
#include "ZzmiRecording.h"
#include "ZzmiCapture.h"
#include "ZzmiCpuTiming.h"
#include "ZzmiOverlay.h"
#include "ZzmiPipelineSlots.h"
#include "ZzmiShaderParts.h"
#include <mods/MiCrc32c.h>
#include <d3dx/d3dx12.h>
#include <hooks/RoutedHook.h>
#include <menu/input/input_system.h>
#include <mods/gimi/GimiUserState.h>
#include <mods/MiWorkLane.h>
#include <runtime/ModuleLifetime.h>
#include <runtime/PipelineTiming.h>
#include <shared_mutex>
#include <bit>
#include <chrono>

namespace zzmi
{
namespace
{
constexpr GUID SourceId{0xae470f2b,0xcb11,0x4b96,{0xaa,0x39,0xa9,0x27,0xe9,0x92,0xe1,0xa7}};
constexpr GUID AllocatorId{0xf62c61e2,0xcbc1,0x4a4b,{0x86,0xd0,0x14,0x34,0x75,0x78,0x9d,0x64}};
constexpr GUID QueuesId{0xb38f0013,0xffd8,0x4bbf,{0xbd,0x32,0x13,0x54,0x2d,0xd3,0x32,0xc4}};
constexpr GUID LayoutId{0x9854f217,0x97ba,0x4598,{0x95,0x72,0xda,0x15,0xbe,0x55,0xed,0x11}};
constexpr GUID SkinHeapId{0xef11c3d4,0x906a,0x4065,{0x88,0x88,0x07,0x25,0x75,0xa4,0xdc,0x4b}};
constexpr GUID DrawOnlySignatureId{0x2b09a886,0x0aa1,0x4235,{0xbc,0x17,0xb7,0xee,0x55,0x74,0xe0,0xc9}};
using Seat = PrivateValue<AllocatorSeat>;
using Source = PrivateValue<std::shared_ptr<BufferSource>, PrivateLookup::Source>;
using DescriptorStorage = PrivateValue<std::shared_ptr<SkinDescriptorHeap>>;
using VolatileLayoutStorage = PrivateValue<std::shared_ptr<const VolatileMaterialLayout>>;
constexpr GUID PipelineMetadataId{0x14cce1f0,0x83e3,0x47da,{0x85,0x23,0x39,0x9f,0x49,0x4f,0x16,0xda}};
struct PipelineMetadata
{
    std::shared_ptr<const VertexPipeline> vertex;
    unsigned pixelSlots = 0;
    bool skinProducer = false;
};
using PipelineData = PrivateValue<const PipelineMetadata>;
struct QueueCoverage
{
    std::mutex mutex;
    std::vector<void*> entries;
    std::atomic<bool> descriptorWriters{false};
    bool armed = false, lost = false;
};
using Queues = PrivateValue<QueueCoverage>;
struct InputOwner
{
    HWND window = nullptr;
    DWORD thread = 0;
    bool operator==(const InputOwner&) const = default;
    static InputOwner Of(HWND window) noexcept
    {
        if (!window) return {};
        const auto root = GetAncestor(window, GA_ROOT);
        DWORD pid = 0;
        const auto thread = root ? GetWindowThreadProcessId(root, &pid) : 0;
        return thread && pid == GetCurrentProcessId() ? InputOwner{root, thread} : InputOwner{};
    }
};
struct InputQueue
{
    struct Sample { std::array<bool, 256> keys; bool prime; };
    std::mutex mutex;
    InputOwner owner;
    std::array<Sample, 32> pending{};
    unsigned count = 0;
    UINT64 generation = 0;
    bool prime = true, focused = false;

    void Reset(InputOwner next) noexcept
    {
        std::lock_guard lock(mutex);
        owner = next; count = 0; generation = 0; prime = true; focused = false;
    }
    void Push(InputOwner sender, const OptiInput::KeyboardFrame& frame, bool accepting) noexcept
    {
        std::lock_guard lock(mutex);
        if (!sender.window || sender != owner || frame.generation <= generation) return;
        generation = frame.generation;
        focused = accepting && frame.focused;
        if (!focused) { count = 0; prime = true; return; }
        if (count == pending.size()) { count = 0; prime = true; }
        pending[count++] = {frame.down, std::exchange(prime, false)};
    }
    void Consume(InputOwner next, MeshSession& session)
    {
        std::lock_guard lock(mutex);
        if (owner != next) { owner = next; count = 0; generation = 0; prime = true; focused = false; }
        if (prime) session.Input({}, true);
        const auto samples = std::exchange(count, 0u);
        for (unsigned index = 0; index < samples; ++index) session.Input(pending[index].keys, pending[index].prime);
    }
    bool Focused(InputOwner next) noexcept
    {
        std::lock_guard lock(mutex);
        return focused && next == owner;
    }
};
struct Runtime
{
    std::mutex requestMutex, prepareMutex;
    std::shared_mutex rangesMutex;
    BufferRanges ranges;
    std::map<std::pair<ID3D12Device*, std::uint32_t>, std::weak_ptr<std::atomic<unsigned>>> shapes;
    UINT64 inserts = 0;
    gimi::runtime::Selection selection;
    std::uint64_t revision = 0, attempted = 0;
    mi::WorkLane prepareLane;
    std::shared_ptr<mi::WorkLane::Task<std::shared_ptr<MeshSession::Prepared>>> preparing;
    std::uint64_t preparingRevision = 0;
    ComPtr<ID3D12Device> owner;
    std::atomic<ID3D12Device*> activeDevice{nullptr};
    std::atomic<std::shared_ptr<const MeshPackage>> mesh;
    std::unique_ptr<MeshSession> session;
    InputQueue input;
    OverlayRenderer overlay;
    std::string overlayDiagnostic;
    CaptureWindow capture;
    CpuTiming cpu;
    std::atomic<CaptureSink> captureSink{nullptr};
    std::atomic<bool> takesKeys{false}, needsFlush{false};
    std::atomic<bool> enabled{false};
    std::atomic<UINT64> recorded{0};
    std::atomic<UINT64> materialMisses{0};
    Status status;
    Retirement retirement;
    std::shared_ptr<SkinScratchPool> scratchPool = std::make_shared<SkinScratchPool>();
    SkinDescriptors descriptors;
    SkinPlayback playback;
    std::atomic<bool> skinActive{false};
    UINT64 nextSkinGeneration = 0;
    std::atomic<UINT64> posedDraws{0};
};
Runtime& Data() { static auto* const data = new Runtime; return *data; }

void LogPackageLoad(const Runtime& data)
{
    LOG_INFO("ZZMI package load: pid={} revision={} ready={} detail={} ini={}", GetCurrentProcessId(),
        data.revision, data.status.ready, data.status.message, data.selection.ini);
}

bool Tracking() noexcept { auto& data = Data(); return data.enabled.load(std::memory_order_relaxed) || data.capture.Active() || data.capture.Selected(); }
bool CpuTimingRequested() noexcept
{
    if (!requested.load(std::memory_order_relaxed)) return false;
#ifdef _USRDLL
    const auto* config = Config::Instance();
    if (config->HookCpuTimingEnabled() || (config->ShowFps.value_or_default() &&
        (config->FpsOverlayType.value_or_default() == FpsOverlay_ReflexTimings ||
         config->FpsOverlayCpuLatency.value_or_default()))) return true;
#endif
    return HookCpuTiming::ProcessTimingRequested();
}
using SkinClock = std::chrono::steady_clock;
double SkinMilliseconds(SkinClock::time_point start, SkinClock::time_point end) noexcept
{
    return std::chrono::duration<double, std::milli>(end - start).count();
}
bool LogSample(std::atomic<unsigned>& used, unsigned limit) noexcept
{
    auto count = used.load(std::memory_order_relaxed);
    while (count < limit)
        if (used.compare_exchange_weak(count, count + 1, std::memory_order_relaxed)) return true;
    return false;
}
thread_local bool loading = false;
std::atomic<bool> everRequested{false};
bool Covered(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, bool, bool);

bool NativeD3D12Identity(const void* vtable) noexcept
{
    HMODULE module = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(vtable), &module) &&
        (module == GetModuleHandleW(L"D3D12Core.dll") || module == GetModuleHandleW(L"d3d12.dll"));
}

bool CacheableList(ID3D12GraphicsCommandList* list) noexcept
{
    static thread_local const void* native = nullptr;
    const auto* table = *reinterpret_cast<void* const*>(list);
    if (table == native) return true;
    if (!NativeD3D12Identity(table)) return false;
    native = table;
    return true;
}

bool ReadPrivate(ID3D12Object* object, REFGUID key, UINT& size, void* value) noexcept
{
    if (!object) return false;
    const bool found = SUCCEEDED(object->GetPrivateData(key, &size, value));
    CpuTiming::Scope::ObservePrivateLookup(PrivateLookup::Other, found);
    return found;
}

bool Tagged(ID3D12Object* object, REFGUID key) noexcept
{
    UINT size = sizeof(bool);
    bool value = false;
    return ReadPrivate(object, key, size, &value) && value;
}

bool BindPipeline(Recording& rec, ID3D12PipelineState* pso) noexcept
{
    const bool trackVertex = rec.captureToken || !rec.package.expired();
    if (!trackVertex && !rec.bindings && !rec.skin) return false;
    const auto stored = PipelineData::Get(pso, PipelineMetadataId);
    if (rec.bindings) rec.bindings->reflected = stored ? stored->value.pixelSlots : 0;
    if (rec.skin) rec.producer = stored && stored->value.skinProducer;
    if (trackVertex) rec.vertexPipeline = stored ? stored->value.vertex : nullptr;
    return true;
}

void StartRecording(ID3D12GraphicsCommandList* list, ID3D12CommandAllocator* allocator, ID3D12PipelineState* pso) noexcept
{
    try
    {
        auto& data = Data();
        CpuTiming::Scope timing(data.cpu, CpuStage::Recording);
        if (!Tracking() || !allocator) return;
        const auto mesh = data.mesh.load();
        const auto type = list->GetType();
        if (type != D3D12_COMMAND_LIST_TYPE_DIRECT &&
            (!mesh || !mesh->skinning || (type != D3D12_COMMAND_LIST_TYPE_COPY && type != D3D12_COMMAND_LIST_TYPE_COMPUTE))) return;
        if (!Covered(list, allocator, mesh && mesh->hasTextures, mesh && mesh->skinning)) return;
        ComPtr<ID3D12Device> device;
        if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || data.activeDevice.load() != device.Get()) return;
        auto seat = Seat::Get(allocator, AllocatorId);
        if (!seat) seat = Seat::Put(allocator, AllocatorId);
        if (seat)
            if (auto rec = Record::Put(list, CacheableList(list), seat->value.epoch, mesh,
                    type == D3D12_COMMAND_LIST_TYPE_DIRECT ? data.capture.Active() : 0,
                    type == D3D12_COMMAND_LIST_TYPE_DIRECT ? data.capture.Preview() : nullptr))
            {
                BindPipeline(rec->value, pso);
                rec->published.store(true, std::memory_order_release);
                timing.MarkUseful();
            }
    }
    catch (...) {}
}

struct DrawDomain
{
    struct MethodReaderLockSample
    {
        CpuTiming& cpu = Data().cpu;
        const CpuTiming::RouteLockSample sample;
        std::int64_t acquired = 0;

        explicit MethodReaderLockSample(bool entering) noexcept : sample(cpu.BeginRouteLockSample(entering)) {}
        void Acquired() noexcept { if (sample.started > 0) acquired = HookCpuTiming::Tick(); }
        ~MethodReaderLockSample() { cpu.CompleteRouteLockSample(sample, acquired); }
    };
};
using List = ID3D12GraphicsCommandList;
using Alloc = ID3D12CommandAllocator;
HRESULT STDMETHODCALLTYPE Reset(List*, Alloc*, ID3D12PipelineState*);
HRESULT STDMETHODCALLTYPE AllocReset(Alloc*);
HRESULT STDMETHODCALLTYPE CreateList(ID3D12Device*, UINT, D3D12_COMMAND_LIST_TYPE, Alloc*, ID3D12PipelineState*, REFIID, void**);
void STDMETHODCALLTYPE Clear(List*, ID3D12PipelineState*);
void STDMETHODCALLTYPE Index(List*, const D3D12_INDEX_BUFFER_VIEW*);
void STDMETHODCALLTYPE Topology(List*, D3D_PRIMITIVE_TOPOLOGY);
void STDMETHODCALLTYPE BufferCopy(List*, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64);
void STDMETHODCALLTYPE ResourceCopy(List*, ID3D12Resource*, ID3D12Resource*);
void STDMETHODCALLTYPE Barriers(List*, UINT, const D3D12_RESOURCE_BARRIER*);
void STDMETHODCALLTYPE Dispatch(List*, UINT, UINT, UINT);
void STDMETHODCALLTYPE Vertices(List*, UINT, UINT, const D3D12_VERTEX_BUFFER_VIEW*);
void STDMETHODCALLTYPE Bundle(List*, List*);
void STDMETHODCALLTYPE Indirect(List*, ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64);
void STDMETHODCALLTYPE Draw(List*, UINT, UINT, UINT, INT, UINT);
void STDMETHODCALLTYPE Execute(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
HRESULT STDMETHODCALLTYPE CreateQueue(ID3D12Device*, const D3D12_COMMAND_QUEUE_DESC*, REFIID, void**);
HRESULT STDMETHODCALLTYPE CreateQueue1(ID3D12Device9*, const D3D12_COMMAND_QUEUE_DESC*, REFIID, REFIID, void**);
HRESULT STDMETHODCALLTYPE CreateCommandSignature(ID3D12Device*, const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void**);
HRESULT STDMETHODCALLTYPE CreatePipeline(ID3D12Device*, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);
HRESULT STDMETHODCALLTYPE CreateComputePipeline(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
HRESULT STDMETHODCALLTYPE CreatePipelineStream(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**);
HRESULT STDMETHODCALLTYPE CreateLibrary(ID3D12Device1*, const void*, SIZE_T, REFIID, void**);
HRESULT STDMETHODCALLTYPE LoadGraphics(ID3D12PipelineLibrary*, LPCWSTR, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);
HRESULT STDMETHODCALLTYPE LoadCompute(ID3D12PipelineLibrary*, LPCWSTR, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
HRESULT STDMETHODCALLTYPE LoadStream(ID3D12PipelineLibrary1*, LPCWSTR, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**);
void STDMETHODCALLTYPE Pipeline(List*, ID3D12PipelineState*);
void STDMETHODCALLTYPE Heaps(List*, UINT, ID3D12DescriptorHeap* const*);
template<bool Graphics> void STDMETHODCALLTYPE Root(List*, ID3D12RootSignature*);
template<bool Graphics> void STDMETHODCALLTYPE Table(List*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
HRESULT STDMETHODCALLTYPE CreateHeap(ID3D12Device*, const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**);
void STDMETHODCALLTYPE CreateCbv(ID3D12Device*, const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
void STDMETHODCALLTYPE CreateSrv(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
void STDMETHODCALLTYPE CreateUav(ID3D12Device*, ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
void STDMETHODCALLTYPE CreateFeedback(ID3D12Device8*, ID3D12Resource*, ID3D12Resource*, D3D12_CPU_DESCRIPTOR_HANDLE);
void STDMETHODCALLTYPE CopyViews(ID3D12Device*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*,
                                UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE);
void STDMETHODCALLTYPE CopyViewRange(ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE);

struct DescriptorDomain : DrawDomain
{
    static void Returned(ID3D12Device*, const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) noexcept;
    static void Returned(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) noexcept;
    static void Returned(ID3D12Device*, ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) noexcept;
    static void Returned(ID3D12Device8*, ID3D12Resource*, ID3D12Resource*, D3D12_CPU_DESCRIPTOR_HANDLE) noexcept;
    static void Returned(ID3D12Device*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*,
        UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE) noexcept;
    static void Returned(ID3D12Device*, UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE) noexcept;
};

template<auto Callback, size_t Slot> using Route = HookOwnership::RoutedHook<Callback, Slot, DrawDomain>;
template<auto Callback, size_t Slot> using DescriptorRoute = HookOwnership::RoutedHook<Callback, Slot, DescriptorDomain>;
Route<Reset,10> reset;
Route<AllocReset,8> allocReset;
Route<CreateList,12> createList;
Route<Clear,11> clear;
Route<Index,43> indexBuffer;
Route<Topology,slots::PrimitiveTopology> primitiveTopology;
Route<BufferCopy,15> bufferCopy;
Route<ResourceCopy,17> resourceCopy;
Route<Barriers,26> barriers;
Route<Dispatch,14> dispatch;
Route<Vertices,44> vertexBuffers;
Route<Bundle,27> executeBundle;
Route<Indirect,59> executeIndirect;
Route<Draw,13> drawIndexed;
Route<Execute,10> executeLists;
Route<CreateQueue,8> createQueue;
Route<CreateQueue1,75> createQueue1;
Route<CreateCommandSignature,41> createCommandSignature;
Route<CreatePipeline,10> createPipeline;
Route<CreateComputePipeline,11> createComputePipeline;
Route<CreatePipelineStream,slots::CreateStream> createPipelineStream;
Route<CreateLibrary,slots::CreateLibrary> createLibrary;
Route<LoadGraphics,slots::LoadGraphics> loadGraphics;
Route<LoadCompute,10> loadCompute;
Route<LoadStream,slots::LoadStream> loadStream;
Route<Pipeline,25> pipeline;
Route<Heaps,28> heaps;
Route<Root<false>,29> computeRoot;
Route<Root<true>,30> graphicsRoot;
Route<Table<false>,31> computeTable;
Route<Table<true>,32> graphicsTable;
Route<CreateHeap,14> createHeap;
DescriptorRoute<CreateCbv,17> createCbv;
DescriptorRoute<CreateSrv,18> createSrv;
DescriptorRoute<CreateUav,19> createUav;
DescriptorRoute<CreateFeedback,71> createFeedback;
DescriptorRoute<CopyViews,23> copyViews;
DescriptorRoute<CopyViewRange,24> copyViewRange;

struct BufferCreationDomain {};
template<auto Method, size_t Slot, class Signature = decltype(Method)> struct BufferCreation;
template<auto Method, size_t Slot, class Device, class... Args>
struct BufferCreation<Method, Slot, HRESULT (STDMETHODCALLTYPE Device::*)(Args...)>
{
    static HRESULT STDMETHODCALLTYPE Invoke(Device* device, Args... args)
    {
        const auto result = route(device, args...);
        const auto parameters = std::tie(args...);
        const auto* desc = std::get<2>(parameters);
        auto out = std::get<sizeof...(Args)-1>(parameters);
        if (SUCCEEDED(result) && !loading && desc && desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && out && *out)
        {
            ComPtr<ID3D12Resource> resource;
            if (SUCCEEDED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&resource))))
            {
                const auto heap = std::get<0>(parameters);
                if (heap)
                {
                    if constexpr (std::is_same_v<std::remove_cv_t<decltype(heap)>, ID3D12Heap*>)
                        NoteBuffer(resource.Get(), heap->GetDesc().Properties.Type, true);
                    else NoteBuffer(resource.Get(), heap->Type, false);
                }
            }
        }
        return result;
    }
    inline static HookOwnership::RoutedHook<Invoke, Slot, BufferCreationDomain> route;
    static void Add(Device* device, HookOwnership::Own::Batch& batch)
    { route.Add(batch, (*reinterpret_cast<void***>(device))[Slot]); }
};

void NotePipeline(void* object, D3D12_SHADER_BYTECODE vs, D3D12_SHADER_BYTECODE ps, const D3D12_INPUT_LAYOUT_DESC& layout, PipelineOrigin origin, bool rasterOnly) noexcept
{
    if (!object || !vs.pShaderBytecode) return;
    try
    {
        ComPtr<ID3D12PipelineState> state;
        if (FAILED(static_cast<IUnknown*>(object)->QueryInterface(IID_PPV_ARGS(&state)))) return;
        const auto stored = PipelineData::Get(state.Get(), PipelineMetadataId);
        if (stored && stored->value.vertex) return;
        PipelineMetadata metadata;
        auto vertex = std::make_shared<VertexPipeline>();
        if (ReadVertexContract(vs,layout,origin,*vertex))
        {
            if (rasterOnly && ps.pShaderBytecode && ps.BytecodeLength)
            {
                bool primitiveInput = false;
                const auto parts = shader::Inspect({static_cast<const std::uint8_t*>(ps.pShaderBytecode), ps.BytecodeLength});
                const bool known = shader::Inputs(parts, [&](const char* name, UINT, UINT, UINT) {
                    primitiveInput |= !_stricmp(name, "SV_PrimitiveID");
                });
                vertex->rangePipeline = known && !primitiveInput;
                if (vertex->rangePipeline) vertex->pixelHash = gimi::ResourceCrc32c(0, ps.pShaderBytecode, ps.BytecodeLength);
            }
            metadata.vertex = std::move(vertex);
        }
        metadata.pixelSlots = ReflectPixelTextures(ps);
        if (!metadata.pixelSlots && stored) metadata.pixelSlots = stored->value.pixelSlots;
        if (metadata.vertex || metadata.pixelSlots) PipelineData::Put(state.Get(), PipelineMetadataId, std::move(metadata));
    }
    catch (...) {}
}
void NoteCompute(void* object, D3D12_SHADER_BYTECODE cs) noexcept
{
    if (!object || !cs.pShaderBytecode || !cs.BytecodeLength ||
        gimi::ResourceCrc32c(0, cs.pShaderBytecode, cs.BytecodeLength) != SkinProducerCrc) return;
    try
    {
        ComPtr<ID3D12PipelineState> state;
        if (SUCCEEDED(static_cast<IUnknown*>(object)->QueryInterface(IID_PPV_ARGS(&state))))
            PipelineData::Put(state.Get(), PipelineMetadataId, PipelineMetadata{nullptr, 0, true});
    }
    catch (...) {}
}
void NoteStream(void* object, const D3D12_PIPELINE_STATE_STREAM_DESC& desc, PipelineOrigin origin) noexcept
{
    struct Stages : ID3DX12PipelineParserCallbacks
    {
        D3D12_SHADER_BYTECODE vs{}, ps{}, cs{}; D3D12_INPUT_LAYOUT_DESC layout{};
        bool rasterOnly = true;
        void GSCb(const D3D12_SHADER_BYTECODE& shader) override { rasterOnly &= !shader.BytecodeLength; }
        void HSCb(const D3D12_SHADER_BYTECODE& shader) override { rasterOnly &= !shader.BytecodeLength; }
        void DSCb(const D3D12_SHADER_BYTECODE& shader) override { rasterOnly &= !shader.BytecodeLength; }
        void StreamOutputCb(const D3D12_STREAM_OUTPUT_DESC& stream) override { rasterOnly &= !stream.NumEntries; }
        void VSCb(const D3D12_SHADER_BYTECODE& shader) override { vs = shader; }
        void PSCb(const D3D12_SHADER_BYTECODE& shader) override { ps = shader; }
        void CSCb(const D3D12_SHADER_BYTECODE& shader) override { cs = shader; }
        void InputLayoutCb(const D3D12_INPUT_LAYOUT_DESC& inputs) override { layout = inputs; }
    } stages;
    if (SUCCEEDED(D3DX12ParsePipelineStream(desc,&stages)))
    {
        NoteCompute(object, stages.cs);
        NotePipeline(object,stages.vs,stages.ps,stages.layout,origin,stages.rasterOnly);
    }
}
HRESULT STDMETHODCALLTYPE CreatePipeline(ID3D12Device* device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID iid, void** out)
{
    const auto hr = createPipeline(device,desc,iid,out);
    if (SUCCEEDED(hr) && desc && out) NotePipeline(*out,desc->VS,desc->PS,desc->InputLayout,PipelineOrigin::Graphics,
        !desc->GS.BytecodeLength && !desc->HS.BytecodeLength && !desc->DS.BytecodeLength && !desc->StreamOutput.NumEntries);
    return hr;
}
HRESULT STDMETHODCALLTYPE CreatePipelineStream(ID3D12Device2* device, const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID iid, void** out)
{
    const auto hr = createPipelineStream(device,desc,iid,out);
    if (SUCCEEDED(hr) && desc && out) NoteStream(*out,*desc,PipelineOrigin::Stream);
    return hr;
}
HRESULT STDMETHODCALLTYPE CreateComputePipeline(ID3D12Device* device, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID iid, void** out)
{
    const auto result = createComputePipeline(device, desc, iid, out);
    if (SUCCEEDED(result) && desc && out) NoteCompute(*out, desc->CS);
    return result;
}
HRESULT STDMETHODCALLTYPE LoadGraphics(ID3D12PipelineLibrary* library, LPCWSTR name, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID iid, void** out)
{
    const auto hr = loadGraphics(library,name,desc,iid,out);
    if (SUCCEEDED(hr) && desc && out) NotePipeline(*out,desc->VS,desc->PS,desc->InputLayout,PipelineOrigin::LibraryGraphics,
        !desc->GS.BytecodeLength && !desc->HS.BytecodeLength && !desc->DS.BytecodeLength && !desc->StreamOutput.NumEntries);
    return hr;
}
HRESULT STDMETHODCALLTYPE LoadStream(ID3D12PipelineLibrary1* library, LPCWSTR name, const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID iid, void** out)
{
    const auto hr = loadStream(library,name,desc,iid,out);
    if (SUCCEEDED(hr) && desc && out) NoteStream(*out,*desc,PipelineOrigin::LibraryStream);
    return hr;
}
HRESULT STDMETHODCALLTYPE LoadCompute(ID3D12PipelineLibrary* library, LPCWSTR name, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID iid, void** out)
{
    const auto result = loadCompute(library, name, desc, iid, out);
    if (SUCCEEDED(result) && desc && out) NoteCompute(*out, desc->CS);
    return result;
}
HRESULT STDMETHODCALLTYPE CreateLibrary(ID3D12Device1* device, const void* data, SIZE_T size, REFIID iid, void** out)
{
    const auto hr = createLibrary(device,data,size,iid,out);
    if (SUCCEEDED(hr) && out && *out) try
    {
        ComPtr<ID3D12PipelineLibrary> library;
        if (SUCCEEDED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&library))))
        {
            HookOwnership::Own::Batch batch;
            loadGraphics.Add(batch,(*reinterpret_cast<void***>(library.Get()))[loadGraphics.method_index]);
            loadCompute.Add(batch,(*reinterpret_cast<void***>(library.Get()))[loadCompute.method_index]);
            ComPtr<ID3D12PipelineLibrary1> newer;
            if (SUCCEEDED(library.As(&newer))) loadStream.Add(batch,(*reinterpret_cast<void***>(newer.Get()))[loadStream.method_index]);
            batch.Commit();
        }
    }
    catch (...) {}
    return hr;
}
template<class Update> void WithBindings(List* list, Update update, bool eligible = true) noexcept
{
    CpuTiming::Scope timing(Data().cpu, CpuStage::Recording);
    if (!eligible || !Tracking()) return;
    if (auto rec = Record::GetForRecording(list); rec && rec->value.bindings && update(*rec->value.bindings))
        timing.MarkUseful();
}
void STDMETHODCALLTYPE Pipeline(List* list, ID3D12PipelineState* state)
{
    pipeline(list,state);
    CpuTiming::Scope timing(Data().cpu, CpuStage::Recording);
    if (Tracking()) if (auto rec = Record::GetForRecording(list); rec && BindPipeline(rec->value, state))
        timing.MarkUseful();
}
void STDMETHODCALLTYPE Heaps(List* list, UINT count, ID3D12DescriptorHeap* const* values)
{
    heaps(list, count, values);
    WithBindings(list, [&](auto& mat) {
        ID3D12DescriptorHeap* views = nullptr; ID3D12DescriptorHeap* samplers = nullptr;
        const bool valid = count <= 2 && (!count || values);
        if (valid) for (UINT index = 0; index < count; ++index) if (values[index])
        {
            if (values[index]->GetDesc().Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) samplers = values[index];
            else views = values[index];
        }
        if (!valid || !mat.heapsKnown || views != mat.views || samplers != mat.samplers)
        {
            mat.graphicsSet = mat.computeSet = 0;
            const auto owner = DescriptorStorage::Get(views, SkinHeapId);
            mat.skinHeap = owner ? owner->value : std::weak_ptr<SkinDescriptorHeap>{};
        }
        mat.views = views; mat.samplers = samplers; mat.heapsKnown = valid;
        return true;
    });
}
template<bool Graphics> void STDMETHODCALLTYPE Root(List* list, ID3D12RootSignature* signature)
{
    if constexpr (Graphics) graphicsRoot(list, signature); else computeRoot(list, signature);
    WithBindings(list, [&](auto& mat) {
        if constexpr (Graphics)
        {
            if (signature != mat.graphics) mat.graphicsSet = 0;
            mat.graphics = signature; UINT size = sizeof(mat.layout);
            if (!ReadPrivate(signature, LayoutId, size, &mat.layout) || size != sizeof(mat.layout)) mat.layout = {};
            const auto layout = VolatileLayoutStorage::Get(signature, VolatileLayoutId);
            mat.volatileLayout = layout ? layout->value : nullptr;
            mat.readOnlyGraphics = Tagged(signature, ReadOnlyGraphicsRootId);
        }
        else
        {
            mat.BindComputeRoot(signature);
            mat.skinRoot = Tagged(signature, SkinRootId);
        }
        return true;
    });
}
template<bool Graphics> void STDMETHODCALLTYPE Table(List* list, UINT root, D3D12_GPU_DESCRIPTOR_HANDLE handle)
{
    if constexpr (Graphics) graphicsTable(list, root, handle); else computeTable(list, root, handle);
    WithBindings(list, [&](auto& mat) {
        if (!mat.heapsKnown) return false;
        auto& set = Graphics ? mat.graphicsSet : mat.computeSet;
        (Graphics ? mat.graphicsTables : mat.computeTables)[root] = handle;
        if (handle.ptr) set |= 1ull << root; else set &= ~(1ull << root);
        return true;
    }, root < 64);
}

HRESULT STDMETHODCALLTYPE CreateHeap(ID3D12Device* device, const D3D12_DESCRIPTOR_HEAP_DESC* desc, REFIID iid, void** out)
{
    const auto result = createHeap(device, desc, iid, out);
    if (SUCCEEDED(result) && !loading && !PrivateGraphics::DescriptorMirror::Active() && desc && out && *out &&
        desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) try
    {
        CpuTiming::Scope timing(Data().cpu, CpuStage::Descriptors);
        ComPtr<ID3D12DescriptorHeap> heap;
        if (SUCCEEDED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&heap))))
        {
            auto storage = std::make_shared<SkinDescriptorHeap>();
            storage->cpu = heap->GetCPUDescriptorHandleForHeapStart().ptr;
            storage->gpu = desc->Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE ?
                heap->GetGPUDescriptorHandleForHeapStart().ptr : 0;
            storage->count = desc->NumDescriptors;
            storage->increment = device->GetDescriptorHandleIncrementSize(desc->Type);
            if (storage->increment && DescriptorStorage::Put(heap.Get(), SkinHeapId, storage))
            {
                const auto coverage = Queues::Get(device, QueuesId);
                Data().descriptors.Add(device, storage, coverage && coverage->value.descriptorWriters.load(std::memory_order_acquire));
            }
        }
    }
    catch (...) {}
    return result;
}
template<class Create> void StoreView(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle, const SkinBufferView& view,
                                      Create create, CpuTiming::Scope& timing) noexcept
{
    auto& tracker = Data().descriptors;
    try { tracker.Store(device, handle, view, create, timing.DescriptorStats()); }
    catch (...) { tracker.DisableCopyProof(); }
}
void STDMETHODCALLTYPE CreateCbv(ID3D12Device* device, const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    createCbv(device, desc, handle);
    DescriptorDomain::Returned(device, desc, handle);
}
void DescriptorDomain::Returned(ID3D12Device* device, const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept
{
    if (PrivateGraphics::DescriptorMirror::Active()) return;
    CpuTiming::Scope timing(Data().cpu, CpuStage::Descriptors);
    StoreView(device, handle, {}, [&](auto target) { createCbv(device, desc, target); }, timing);
}
void STDMETHODCALLTYPE CreateSrv(ID3D12Device* device, ID3D12Resource* resource, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    createSrv(device, resource, desc, handle);
    DescriptorDomain::Returned(device, resource, desc, handle);
}
void DescriptorDomain::Returned(ID3D12Device* device, ID3D12Resource* resource, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc,
                                D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept
{
    if (PrivateGraphics::DescriptorMirror::Active()) return;
    CpuTiming::Scope timing(Data().cpu, CpuStage::Descriptors);
    SkinBufferView view;
    if (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_BUFFER && desc->Format == DXGI_FORMAT_UNKNOWN &&
        desc->Buffer.StructureByteStride == MatrixStride && !desc->Buffer.Flags)
        if (const auto owner = Source::Get(resource, SourceId))
        {
            owner->value->usedBySkin.store(true, std::memory_order_relaxed);
            view = {owner->value, desc->Buffer.FirstElement, desc->Buffer.NumElements, MatrixStride, false};
        }
    StoreView(device, handle, view, [&](auto target) { createSrv(device, resource, desc, target); }, timing);
}
void STDMETHODCALLTYPE CreateUav(ID3D12Device* device, ID3D12Resource* resource, ID3D12Resource* counter,
                                 const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    createUav(device, resource, counter, desc, handle);
    DescriptorDomain::Returned(device, resource, counter, desc, handle);
}
void DescriptorDomain::Returned(ID3D12Device* device, ID3D12Resource* resource, ID3D12Resource* counter,
                                const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept
{
    if (PrivateGraphics::DescriptorMirror::Active()) return;
    CpuTiming::Scope timing(Data().cpu, CpuStage::Descriptors);
    SkinBufferView view;
    if (!counter && desc && desc->ViewDimension == D3D12_UAV_DIMENSION_BUFFER && desc->Format == DXGI_FORMAT_UNKNOWN &&
        desc->Buffer.StructureByteStride == BodyVertexStride && !desc->Buffer.Flags)
        if (const auto owner = Source::Get(resource, SourceId))
        {
            owner->value->usedBySkin.store(true, std::memory_order_relaxed);
            view = {owner->value, desc->Buffer.FirstElement, desc->Buffer.NumElements, BodyVertexStride, true};
        }
    StoreView(device, handle, view, [&](auto target) { createUav(device, resource, counter, desc, target); }, timing);
}
void STDMETHODCALLTYPE CreateFeedback(ID3D12Device8* device, ID3D12Resource* target, ID3D12Resource* feedback,
                                      D3D12_CPU_DESCRIPTOR_HANDLE handle)
{
    createFeedback(device, target, feedback, handle);
    DescriptorDomain::Returned(device, target, feedback, handle);
}
void DescriptorDomain::Returned(ID3D12Device8* device, ID3D12Resource* target, ID3D12Resource* feedback,
                                D3D12_CPU_DESCRIPTOR_HANDLE handle) noexcept
{
    if (PrivateGraphics::DescriptorMirror::Active()) return;
    CpuTiming::Scope timing(Data().cpu, CpuStage::Descriptors);
    StoreView(device, handle, {}, [&](auto dest) { createFeedback(device, target, feedback, dest); }, timing);
}
void DescriptorDomain::Returned(ID3D12Device* device, UINT numDest, const D3D12_CPU_DESCRIPTOR_HANDLE* dest, const UINT* destSizes,
                                UINT numSrc, const D3D12_CPU_DESCRIPTOR_HANDLE* src, const UINT* srcSizes, D3D12_DESCRIPTOR_HEAP_TYPE type) noexcept
{
    if (type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !dest || !src || PrivateGraphics::DescriptorMirror::Active()) return;
    auto& data = Data();
    CpuTiming::Scope timing(data.cpu, CpuStage::Descriptors);
    try { data.descriptors.Copy(device, numDest, dest, destSizes, numSrc, src, srcSizes, timing.DescriptorStats()); }
    catch (...) { data.descriptors.DisableCopyProof(); }
}
void DescriptorDomain::Returned(ID3D12Device* device, UINT count, D3D12_CPU_DESCRIPTOR_HANDLE dest, D3D12_CPU_DESCRIPTOR_HANDLE src,
                                D3D12_DESCRIPTOR_HEAP_TYPE type) noexcept
{
    Returned(device, 1, &dest, &count, 1, &src, &count, type);
}
void STDMETHODCALLTYPE CopyViews(ID3D12Device* device, UINT numDest, const D3D12_CPU_DESCRIPTOR_HANDLE* dest, const UINT* destSizes,
                                 UINT numSrc, const D3D12_CPU_DESCRIPTOR_HANDLE* src, const UINT* srcSizes, D3D12_DESCRIPTOR_HEAP_TYPE type)
{
    copyViews(device, numDest, dest, destSizes, numSrc, src, srcSizes, type);
    DescriptorDomain::Returned(device, numDest, dest, destSizes, numSrc, src, srcSizes, type);
}
void STDMETHODCALLTYPE CopyViewRange(ID3D12Device* device, UINT count, D3D12_CPU_DESCRIPTOR_HANDLE dest,
                                     D3D12_CPU_DESCRIPTOR_HANDLE src, D3D12_DESCRIPTOR_HEAP_TYPE type)
{
    copyViewRange(device, count, dest, src, type);
    DescriptorDomain::Returned(device, count, dest, src, type);
}

bool SingularDescriptorDevice([[maybe_unused]] ID3D12Device* device) noexcept
{
#if defined(__ID3D12Device14_INTERFACE_DEFINED__)
    if (!NativeD3D12Identity(*reinterpret_cast<void* const*>(device))) return false;
    const auto same = [&](REFIID iid) {
        IUnknown* alias = nullptr;
        const auto result = device->QueryInterface(iid, reinterpret_cast<void**>(&alias));
        if (result == E_NOINTERFACE) return true;
        const bool matches = SUCCEEDED(result) && alias == static_cast<IUnknown*>(device);
        if (alias) alias->Release();
        return matches;
    };
    return same(IID_IUnknown) && same(__uuidof(ID3D12Device)) && same(__uuidof(ID3D12Device1)) &&
        same(__uuidof(ID3D12Device2)) && same(__uuidof(ID3D12Device3)) && same(__uuidof(ID3D12Device4)) &&
        same(__uuidof(ID3D12Device5)) && same(__uuidof(ID3D12Device6)) && same(__uuidof(ID3D12Device7)) &&
        same(__uuidof(ID3D12Device8)) && same(__uuidof(ID3D12Device9)) && same(__uuidof(ID3D12Device10)) &&
        same(__uuidof(ID3D12Device11)) && same(__uuidof(ID3D12Device12)) && same(__uuidof(ID3D12Device13)) &&
        same(__uuidof(ID3D12Device14));
#else
    return false;
#endif
}

void QueueReturned(ID3D12Device* device, const D3D12_COMMAND_QUEUE_DESC* desc, HRESULT result, void** out) noexcept
{
    if (FAILED(result) || !out || !*out || !desc ||
        (desc->Type != D3D12_COMMAND_LIST_TYPE_DIRECT && desc->Type != D3D12_COMMAND_LIST_TYPE_COPY &&
         desc->Type != D3D12_COMMAND_LIST_TYPE_COMPUTE)) return;
    auto queues = Queues::Get(device, QueuesId);
    if (!queues) return;
    std::lock_guard lock(queues->value.mutex);
    if (queues->value.lost) return;
    try
    {
        ComPtr<ID3D12CommandQueue> queue;
        if (SUCCEEDED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&queue))))
        {
            const auto entry = (*reinterpret_cast<void***>(queue.Get()))[executeLists.method_index];
            auto& entries = queues->value.entries;
            if (std::find(entries.begin(), entries.end(), entry) != entries.end()) return;
            if (!queues->value.armed) { entries.push_back(entry); return; }
            HookOwnership::Own::Batch batch; executeLists.Add(batch, entry);
            if (batch.Commit() == NO_ERROR) { entries.push_back(entry); return; }
        }
    }
    catch (...) {}
    queues->value.lost = true;
    if (queues->value.armed)
    {
        auto& data = Data(); data.retirement.Unknown();
        std::lock_guard request(data.requestMutex);
        data.capture.Cancel();
        data.takesKeys.store(false); data.enabled.store(false); data.mesh.store({});
        data.status.ready = false; data.status.message = "Native DX12 queue observation lost; recorded resources retained";
    }
}
HRESULT STDMETHODCALLTYPE CreateQueue(ID3D12Device* device, const D3D12_COMMAND_QUEUE_DESC* desc, REFIID iid, void** out)
{
    const auto result = createQueue(device, desc, iid, out); QueueReturned(device, desc, result, out); return result;
}
HRESULT STDMETHODCALLTYPE CreateQueue1(ID3D12Device9* device, const D3D12_COMMAND_QUEUE_DESC* desc, REFIID creator, REFIID iid, void** out)
{
    const auto result = createQueue1(device, desc, creator, iid, out); QueueReturned(device, desc, result, out); return result;
}

HRESULT STDMETHODCALLTYPE CreateCommandSignature(ID3D12Device* device, const D3D12_COMMAND_SIGNATURE_DESC* desc,
                                                ID3D12RootSignature* root, REFIID iid, void** out)
{
    const auto result = createCommandSignature(device, desc, root, iid, out);
    if (SUCCEEDED(result) && out && *out && desc && desc->NumArgumentDescs == 1 && desc->pArgumentDescs)
    {
        const auto type = desc->pArgumentDescs[0].Type;
        if (type == D3D12_INDIRECT_ARGUMENT_TYPE_DRAW || type == D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED)
        {
            ComPtr<ID3D12CommandSignature> signature;
            if (SUCCEEDED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&signature))))
            {
                constexpr bool yes = true;
                signature->SetPrivateData(DrawOnlySignatureId, sizeof(yes), &yes);
            }
        }
    }
    return result;
}

bool Covered(List* list, Alloc* allocator, bool material, bool skin)
{
    const auto covers = [](auto* object, const auto&... routes) {
        const auto table = *reinterpret_cast<void***>(object);
        return (routes.Covers(table[std::decay_t<decltype(routes)>::method_index]) && ...);
    };
    if (!covers(allocator, allocReset) || !covers(list, reset, clear)) return false;
    const auto type = list->GetType();
    if (type == D3D12_COMMAND_LIST_TYPE_COPY) return skin && covers(list, bufferCopy, resourceCopy, barriers);
    if (type == D3D12_COMMAND_LIST_TYPE_COMPUTE)
        return skin && covers(list, pipeline, heaps, computeRoot, computeTable, executeIndirect, dispatch, bufferCopy, resourceCopy, barriers);
    return covers(list, indexBuffer, vertexBuffers, executeBundle, executeIndirect, drawIndexed, pipeline, primitiveTopology) &&
        (!(material || skin) || covers(list, heaps, graphicsRoot, computeRoot, graphicsTable, computeTable)) &&
        (!skin || covers(list, dispatch, bufferCopy, resourceCopy, barriers));
}

HRESULT STDMETHODCALLTYPE Reset(List* list, Alloc* allocator, ID3D12PipelineState* pso)
{
    const auto result = reset(list, allocator, pso);
    if (SUCCEEDED(result))
    {
        Record::Clear(list);
        if (!loading) StartRecording(list, allocator, pso);
    }
    return result;
}
HRESULT STDMETHODCALLTYPE AllocReset(Alloc* allocator)
{
    const auto result = allocReset(allocator);
    if (SUCCEEDED(result)) allocator->SetPrivateData(AllocatorId, 0, nullptr);
    return result;
}
HRESULT STDMETHODCALLTYPE CreateList(ID3D12Device* device, UINT node, D3D12_COMMAND_LIST_TYPE type, Alloc* allocator,
                                     ID3D12PipelineState* pso, REFIID iid, void** out)
{
    const auto result = createList(device, node, type, allocator, pso, iid, out);
    if (SUCCEEDED(result) && out && *out && !loading && Tracking() &&
        (type == D3D12_COMMAND_LIST_TYPE_DIRECT || (Data().skinActive.load(std::memory_order_relaxed) &&
            (type == D3D12_COMMAND_LIST_TYPE_COPY || type == D3D12_COMMAND_LIST_TYPE_COMPUTE))))
    {
        ComPtr<List> list;
        if (SUCCEEDED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&list)))) StartRecording(list.Get(), allocator, pso);
    }
    return result;
}
void Invalidate(List* list) noexcept
{
    CpuTiming::Scope timing(Data().cpu, CpuStage::Recording);
    if (Tracking()) if (auto rec = Record::Get(list))
    {
        rec->value.NoteSkin(SkinWrite{});
        rec->value.Invalidate();
        timing.MarkUseful();
    }
}
void STDMETHODCALLTYPE Clear(List* list, ID3D12PipelineState* pso)
{
    clear(list,pso);
    CpuTiming::Scope timing(Data().cpu, CpuStage::Recording);
    if (Tracking()) if (auto rec = Record::Get(list))
    {
        rec->value.Invalidate(true);
        BindPipeline(rec->value, pso);
        timing.MarkUseful();
    }
}
void STDMETHODCALLTYPE Bundle(List* list, List* bundle) { executeBundle(list, bundle); Invalidate(list); }
void STDMETHODCALLTYPE Topology(List* list, D3D_PRIMITIVE_TOPOLOGY value)
{
    primitiveTopology(list, value);
    CpuTiming::Scope timing(Data().cpu, CpuStage::Recording);
    if (Tracking()) if (auto rec = Record::GetForRecording(list))
    {
        rec->value.topology = value;
        timing.MarkUseful();
    }
}
void STDMETHODCALLTYPE Indirect(List* list, ID3D12CommandSignature* signature, UINT count, ID3D12Resource* args,
                                UINT64 offset, ID3D12Resource* counts, UINT64 countOffset)
{
    executeIndirect(list, signature, count, args, offset, counts, countOffset);
    CpuTiming::Scope timing(Data().cpu, CpuStage::Recording);
    if (!Tracking()) return;
    if (auto rec = Record::Get(list))
    {
        // Plain draw signatures leave the tracked IA and root state intact.
        const bool drawOnly = Tagged(signature, DrawOnlySignatureId);
        if (const auto mesh = rec->value.package.lock(); rec->value.skin && mesh && LogSample(mesh->skinIndirectLogs, 8))
            LOG_INFO("ZZMI skin indirect: pid={} package={} list={} signature={} draw_only={} read_only_graphics={}",
                GetCurrentProcessId(), mesh->skinGeneration, static_cast<void*>(list), static_cast<void*>(signature),
                drawOnly, rec->value.bindings->readOnlyGraphics);
        if (drawOnly)
        {
            if (rec->value.skin && !rec->value.bindings->readOnlyGraphics)
            {
                const auto events = rec->value.skinEvents.size();
                rec->value.NoteSkin(SkinWrite{});
                if (rec->value.skinEvents.size() != events) timing.MarkUseful();
            }
        }
        else
        {
            rec->value.NoteSkin(SkinWrite{});
            rec->value.Invalidate();
            timing.MarkUseful();
        }
    }
}

void STDMETHODCALLTYPE Index(List* list, const D3D12_INDEX_BUFFER_VIEW* view)
{
    indexBuffer(list, view);
    auto& data = Data();
    CpuTiming::Scope timing(data.cpu, CpuStage::Recording);
    if (!Tracking()) return;
    auto record = Record::GetForRecording(list);
    if (!record) return;
    timing.MarkUseful();
    auto& rec = record->value;
    rec.ib = view ? *view : D3D12_INDEX_BUFFER_VIEW{};
    rec.indexKey = 0;
    if (const auto issue = BufferRanges::IndexViewIssue(rec.ib); issue != ViewIssue::None)
    {
        rec.source.reset();
        rec.issue = issue;
        return;
    }
    std::shared_lock lock(data.rangesMutex);
    const auto [source, issue] = data.ranges.FindBytes(data.activeDevice.load(), rec.ib.BufferLocation, rec.ib.SizeInBytes);
    rec.issue = issue; rec.source = source;
    if (source) rec.indexKey = IndexKey(source->desc, source->heap, rec.ib.BufferLocation - source->address, rec.ib.Format);
}
void NoteSkinWrite(Recording& rec, const BufferSource& source) noexcept
{
    if (source.usedBySkin.load(std::memory_order_relaxed)) rec.NoteSkin(SkinWrite{source.serial});
}
void STDMETHODCALLTYPE Dispatch(List* list, UINT x, UINT y, UINT z)
{
    dispatch(list, x, y, z);
    auto& data = Data();
    CpuTiming::Scope timing(data.cpu, CpuStage::Dispatch);
    if (!data.skinActive.load(std::memory_order_relaxed)) return;
    const auto record = Record::Get(list);
    if (!record || !record->value.skin) return;
    auto& rec = record->value;
    const auto& bindings = *rec.bindings;
    if (!rec.producer && !bindings.skinRoot) return;
    if (rec.producer && bindings.skinRoot && (bindings.computeSet & 3) == 3 && x && y == 1 && z == 1)
    {
        const auto events = rec.skinEvents.size();
        rec.NoteSkin(SkinDispatch{bindings.skinHeap, bindings.computeTables[0].ptr, bindings.computeTables[1].ptr, x});
        if (rec.skinEvents.size() != events) timing.MarkUseful();
        return;
    }
    if (const auto mesh = rec.package.lock(); mesh && LogSample(mesh->skinProducerBindingLogs, 6))
        LOG_INFO("ZZMI skin producer binding: pid={} package={} list={} shader={} root={} tables={:X} groups={},{},{}",
            GetCurrentProcessId(), mesh->skinGeneration, static_cast<void*>(list), rec.producer, bindings.skinRoot,
            bindings.computeSet & 3, x, y, z);
}
void STDMETHODCALLTYPE BufferCopy(List* list, ID3D12Resource* to, UINT64 offset, ID3D12Resource* from, UINT64 sourceOffset, UINT64 bytes)
{
    bufferCopy(list,to,offset,from,sourceOffset,bytes);
    auto& data = Data();
    CpuTiming::Scope timing(data.cpu, CpuStage::Copies);
    if (!bytes) return;
    const bool skinOn = data.skinActive.load(std::memory_order_relaxed);
    const auto token = data.capture.Active();
    if (!skinOn && !token) return;
    const auto record = Record::Get(list);
    if (!record) return;
    auto& rec = record->value;
    const bool trackSkin = skinOn && rec.skin;
    const bool capture = token && rec.captureToken == token;
    if (!trackSkin && !capture) return;
    const auto dest = Source::Get(to, SourceId);
    if (!dest) return;
    if (trackSkin)
    {
        const auto events = rec.skinEvents.size();
        NoteSkinWrite(rec, *dest->value);
        if (rec.skinEvents.size() != events) timing.MarkUseful();
    }
    if (capture)
        try
        {
            const auto src = Source::Get(from, SourceId);
            auto& entry = rec.bufferEvents[dest->value->serial];
            entry.copied = true; entry.copySource = src ? src->value->serial : 0;
            entry.destinationOffset = offset; entry.bytes = bytes;
            timing.MarkUseful();
        }
        catch (const std::bad_alloc&) { rec.bufferEvents.clear(); }
}
void STDMETHODCALLTYPE ResourceCopy(List* list, ID3D12Resource* to, ID3D12Resource* from)
{
    resourceCopy(list, to, from);
    auto& data = Data();
    CpuTiming::Scope timing(data.cpu, CpuStage::Copies);
    if (!data.skinActive.load(std::memory_order_relaxed)) return;
    const auto record = Record::Get(list);
    if (!record || !record->value.skin) return;
    if (const auto dest = Source::Get(to, SourceId))
    {
        auto& rec = record->value;
        const auto events = rec.skinEvents.size();
        NoteSkinWrite(rec, *dest->value);
        if (rec.skinEvents.size() != events) timing.MarkUseful();
    }
}
bool SkinWriteTransition(const D3D12_RESOURCE_TRANSITION_BARRIER& transition) noexcept
{
    constexpr auto writes = D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
        D3D12_RESOURCE_STATE_STREAM_OUT | D3D12_RESOURCE_STATE_RESOLVE_DEST;
    return (transition.StateAfter & writes) ||
        ((transition.StateBefore & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) &&
         !(transition.StateAfter & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
}
void STDMETHODCALLTYPE Barriers(List* list, UINT count, const D3D12_RESOURCE_BARRIER* values)
{
    barriers(list, count, values);
    auto& data = Data();
    CpuTiming::Scope timing(data.cpu, CpuStage::Barriers);
    if (!values || !count) return;
    const bool skinOn = data.skinActive.load(std::memory_order_relaxed);
    const auto captureToken = data.capture.Active();
    if (!skinOn && !captureToken) return;
    const auto* const end = values + count;
    const auto* const first = std::find_if(values, end, [&](const auto& item) {
        return item.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING ||
            (item.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION &&
             ((captureToken && item.Flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) ||
              (skinOn && SkinWriteTransition(item.Transition))));
    });
    if (first == end) return;
    const auto record = Record::Get(list);
    if (!record) return;
    auto& rec = record->value;
    const bool trackSkin = skinOn && rec.skin;
    bool capture = captureToken && rec.captureToken == captureToken;
    if (!trackSkin && !capture) return;
    const auto events = rec.skinEvents.size();
    for (auto item = first; item != end; ++item)
    {
        if (item->Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING)
        {
            if (trackSkin)
            {
                if (!item->Aliasing.pResourceBefore || !item->Aliasing.pResourceAfter) rec.NoteSkin(SkinWrite{});
                else
                {
                    const auto before = Source::Get(item->Aliasing.pResourceBefore, SourceId);
                    const auto after = Source::Get(item->Aliasing.pResourceAfter, SourceId);
                    if (before) rec.NoteSkin(SkinWrite{before->value->serial});
                    if (after) rec.NoteSkin(SkinWrite{after->value->serial});
                }
            }
            if (capture && !rec.bufferEvents.empty())
            {
                rec.bufferEvents.clear();
                timing.MarkUseful();
            }
            continue;
        }
        if (item->Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
        const auto& transition = item->Transition;
        const bool skinWrite = trackSkin && SkinWriteTransition(transition);
        const bool captureTransition = capture && item->Flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
        if (!skinWrite && !captureTransition) continue;
        const auto source = Source::Get(transition.pResource, SourceId);
        if (!source) continue;
        if (skinWrite) NoteSkinWrite(rec, *source->value);
        if (captureTransition)
            try
            {
                auto& entry = rec.bufferEvents[source->value->serial];
                entry.transition = true; entry.before = transition.StateBefore; entry.after = transition.StateAfter;
                timing.MarkUseful();
            }
            catch (const std::bad_alloc&)
            {
                rec.bufferEvents.clear();
                capture = false;
            }
    }
    if (rec.skinEvents.size() != events) timing.MarkUseful();
}
void STDMETHODCALLTYPE Vertices(List* list, UINT first, UINT count, const D3D12_VERTEX_BUFFER_VIEW* views)
{
    vertexBuffers(list, first, count, views);
    CpuTiming::Scope timing(Data().cpu, CpuStage::Recording);
    if (first >= 8 || !count || !Tracking()) return;
    if (auto rec = Record::GetForRecording(list))
    {
        timing.MarkUseful();
        for (UINT offset = 0; offset < (std::min)(count, 8u-first); ++offset)
        {
            rec->value.vertices[first+offset] = views ? views[offset] : D3D12_VERTEX_BUFFER_VIEW{};
            rec->value.known |= 1u << (first+offset);
        }
    }
}

template<class Visit> void EachTable(std::uint64_t set, Visit visit)
{
    while (set) { visit(static_cast<unsigned>(std::countr_zero(set))); set &= set - 1; }
}

bool CanBindMaterials(const Recording::MaterialState& state, const MeshVariant& variant, const MeshPart& part) noexcept
{
    const auto& layout = state.layout;
    if (!layout.slots || !state.heapsKnown || !state.views || !state.computeKnown || (state.computeSet && !state.compute) ||
        (layout.samplers && !state.samplers) || (layout.textures & ~state.graphicsSet) ||
        (layout.slots & ~state.reflected)) return false;
    for (const auto& draw : part.draws)
        if (draw.material != gimi::InvalidId && (draw.material >= variant.palettes.size() || variant.palettes[draw.material].mask != layout.slots)) return false;
    return true;
}

void UseHeap(List* list, ID3D12DescriptorHeap* views, const Recording::MaterialState& state)
{
    ID3D12DescriptorHeap* pair[]{views, state.samplers};
    heaps(list, state.samplers ? 2u : 1u, pair);
}
void RestoreMaterial(List* list, const Recording::MaterialState& state)
{
    UseHeap(list, state.views, state);
    EachTable(state.graphicsSet, [&](unsigned root) { graphicsTable(list, root, state.graphicsTables[root]); });
    EachTable(state.computeSet, [&](unsigned root) { computeTable(list, root, state.computeTables[root]); });
}

const char* PrepareMaterial(ID3D12Device* device, const Recording::MaterialState& state,
    const MeshPackage& mesh, const MeshVariant& variant, SkinEpochPages& pages, SkinPacket& packet, SkinPageWork* work)
{
    const auto& layout = state.volatileLayout;
    if (!layout) return "material-root-layout";
    const auto source = state.skinHeap.lock();
    if (!state.heapsKnown || !source || !source->gpu || !state.views || (layout->samplers && !state.samplers))
        return "material-heap";
    if (!state.computeKnown || (state.computeSet && !state.compute) || ((layout->views | layout->samplers) & ~state.graphicsSet))
        return "material-tables";
    auto material = std::make_unique<SkinMaterial>();
    material->layout = layout;
    material->source = source;
    material->originalTables = state.graphicsTables;
    UINT count = 0;
    for (const auto& draw : packet.part->draws)
    {
        if (draw.material == gimi::InvalidId || material->palettes.contains(draw.material)) continue;
        const auto& palette = variant.palettes[draw.material];
        if (palette.mask & ~(layout->slots & state.reflected)) return "material-pixel-slots";
        SkinMaterial::Binding binding{count, {}};
        for (UINT slot = 0; slot < PixelSlots; ++slot)
            if (palette.mask & (1u << slot)) binding.textures[slot] = mesh.buffers[palette.textures[slot]].resource.Get();
        material->palettes.emplace(draw.material, binding);
        count += layout->size;
    }
    if (!count) return "material-empty";
    auto& data = Data();
    auto [page, offset] = data.retirement.Pages().ReserveMaterial(device, pages, count, createHeap, work);
    if (!page) return "material-storage";
    for (auto& [id, binding] : material->palettes) binding.offset += offset;
    material->descriptors = page;
    material->increment = source->increment;
    // Count-zero indirect draws can still make the runtime validate the
    // whole table. Populate every slot before recording its GPU handle.
    if (!material->Refresh(device, data.descriptors))
    {
        data.retirement.Pages().CancelMaterial(pages, page, offset, count);
        return "material-descriptors";
    }
    packet.material = std::move(material);
    return nullptr;
}

void BindMaterial(List* list, const Recording::MaterialState& state, const SkinMaterial& material, gimi::Id palette)
{
    const auto heap = material.descriptors->heap.Get();
    UseHeap(list, heap, state);
    EachTable(material.layout->samplers, [&](unsigned root) { graphicsTable(list, root, state.graphicsTables[root]); });
    const auto start = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    const auto offset = material.palettes.at(palette).offset;
    EachTable(material.layout->views, [&](unsigned root) {
        graphicsTable(list, root, {start + UINT64(offset + material.layout->tables[root].first) * material.increment});
    });
}

bool VertexViewsCover(const Recording& rec, const MeshPackage& mesh, const MeshPart& part, bool posedHistory = false) noexcept
{
    if (!part.vertexMask) return true;
    const auto& contract = rec.vertexPipeline;
    if (!contract || !contract->spansKnown || (contract->requiredSlots & ~rec.known)) return false;
    for (const auto& draw : part.draws) if (!draw.originalGeometry)
    {
        for (auto slots = contract->requiredSlots; slots; slots &= slots - 1)
        {
            const auto slot = std::countr_zero(slots);
            const auto resource = draw.vertices[posedHistory && slot == 3 ? 0 : slot];
            const auto& view = resource == gimi::InvalidId ? rec.vertices[slot] : mesh.buffers[resource].vertex;
            const auto& span = contract->required[slot];
            if (!view.BufferLocation || span.instanceEnd > view.SizeInBytes ||
                (span.vertexEnd && UINT64(draw.maxVertex) * view.StrideInBytes + span.vertexEnd > view.SizeInBytes)) return false;
        }
    }
    return true;
}

bool AllocateSkinArguments(ID3D12Device* device, SkinEpochPages& pages, SkinPacket& packet, UINT size, SkinPageWork* work)
{
    auto [page, offset] = Data().retirement.Pages().ReserveArguments(device, pages, size, work);
    if (!page) return false;
    packet.indirectBase = offset;
    packet.mapped = page->mapped + offset;
    packet.indirect = std::move(page);
    return true;
}

const char* RecordSkinDraw(List* list, Recording& rec, const std::shared_ptr<const MeshPackage>& mesh,
    const std::shared_ptr<const MeshVariant>& variant, const MeshPart& part,
    const std::shared_ptr<BufferSource>& index, UINT count, UINT first)
{
    const auto& contract = rec.vertexPipeline;
    if (!rec.skin || rec.skinCoverageLost || !part.skip ||
        !contract || !contract->rangePipeline || !contract->spansKnown ||
        rec.topology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
        !(contract->requiredSlots & 1) || (contract->requiredSlots & ~0xBu)) return "vertex-contract";
    const bool motion = (contract->requiredSlots & 8) != 0;
    if ((contract->requiredSlots & ~rec.known) || !VertexViewsCover(rec, *mesh, part, motion)) return "vertex-range";
    for (const auto& draw : part.draws)
    {
        if (draw.originalGeometry || ((contract->requiredSlots & 2) &&
            (draw.vertices[1] == gimi::InvalidId || mesh->buffers[draw.vertices[1]].vertex.StrideInBytes != rec.vertices[1].StrideInBytes)) ||
            (motion && (draw.vertices[3] != gimi::InvalidId || contract->required[3].vertexEnd > 12 || contract->required[3].instanceEnd)))
            return "replacement-layout";
    }

    auto& data = Data();
    const auto& vb = rec.vertices[0];
    if (vb.StrideInBytes != BodyVertexStride) return "current-stride";
    std::shared_ptr<BufferSource> source, previous;
    {
        std::shared_lock lock(data.rangesMutex);
        source = data.ranges.FindBytes(index->device, vb.BufferLocation, vb.SizeInBytes).first;
        if (!source || source->address != vb.BufferLocation || source->desc.Width != vb.SizeInBytes ||
            !(source->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) ||
            data.ranges.Find(index->device, rec.ib).first != index) return "current-or-index-owner";
        if (motion)
        {
            const auto& history = rec.vertices[3];
            if (history.StrideInBytes != BodyVertexStride || history.SizeInBytes != vb.SizeInBytes) return "history-view";
            previous = data.ranges.FindBytes(index->device, history.BufferLocation, history.SizeInBytes).first;
            if (!previous || previous == source || previous->address != history.BufferLocation ||
                previous->desc.Width != history.SizeInBytes) return "history-owner";
        }
    }
    auto packet = std::make_shared<SkinPacket>();
    packet->part = &part;
    packet->shaders = {contract->shaderHash, contract->pixelHash};
    packet->sourceSerial = source->serial;
    packet->source = source;
    packet->previous = previous;
    packet->index = index;
    packet->originalVertex = vb;
    packet->previousVertex = rec.vertices[3];
    packet->originalIndex = rec.ib;
    packet->motion = motion;
    if (!data.retirement.Retain(rec.epoch, mesh, variant)) return "packet-storage";
    auto* pageWork = CpuTiming::Scope::SkinPageStats();
    if (part.textured)
    {
        const auto* issue = rec.bindings ? PrepareMaterial(index->device, *rec.bindings, *mesh, *variant,
            rec.epoch->skinPages, *packet, pageWork) : "material-bindings";
        if (issue) { ++data.materialMisses; return issue; }
    }
    if (!AllocateSkinArguments(index->device, rec.epoch->skinPages, *packet,
                               packet->Offset(static_cast<UINT>(part.draws.size())), pageWork))
        return "packet-storage";
    packet->Store(0, SkinPacket::Header{1, 0, {count, 1, first, 0, 0}});
    for (UINT draw = 0; draw < part.draws.size(); ++draw)
    {
        const auto& sub = part.draws[draw];
        const auto offset = packet->Offset(draw);
        packet->Store(offset, D3D12_VERTEX_BUFFER_VIEW{});
        if (motion) packet->Store(offset + sizeof(D3D12_VERTEX_BUFFER_VIEW), D3D12_VERTEX_BUFFER_VIEW{});
        packet->Store(offset + packet->ViewBytes(),
                      D3D12_DRAW_INDEXED_ARGUMENTS{sub.count, 1, sub.first, sub.base, 0});
    }
    data.retirement.RetainPacket(rec.epoch, packet);
    rec.NoteSkin(std::weak_ptr<SkinPacket>{packet});
    if (rec.skinCoverageLost) return "recording-coverage";
    rec.used = true;
    rec.hasSkinPackets = true;
    source->ObserveSkinConsumer(mesh->skinGeneration);
    if (previous) previous->ObserveSkinConsumer(mesh->skinGeneration);

    auto* args = packet->indirect->buffer.Get();
    const UINT64 argumentBase = packet->indirectBase;
    executeIndirect(list, mesh->skinning->OriginalDraw(), 1, args, argumentBase + offsetof(SkinPacket::Header, args),
                    args, argumentBase + offsetof(SkinPacket::Header, original));
    if (part.draws.empty()) return nullptr;

    gimi::Id bound = gimi::InvalidId;
    for (UINT draw = 0; draw < part.draws.size(); ++draw)
    {
        const auto& sub = part.draws[draw];
        if (sub.material != bound)
        {
            if (sub.material == gimi::InvalidId) RestoreMaterial(list, *rec.bindings);
            else BindMaterial(list, *rec.bindings, *packet->material, sub.material);
            bound = sub.material;
        }
        indexBuffer(list, &mesh->buffers[sub.index].index);
        if (contract->requiredSlots & 2) vertexBuffers(list, 1, 1, &mesh->buffers[sub.vertices[1]].vertex);
        executeIndirect(list, mesh->skinning->PosedDraw(motion), 1, args, argumentBase + packet->Offset(draw),
                        args, argumentBase + offsetof(SkinPacket::Header, replacement));
    }
    indexBuffer(list, &rec.ib);
    vertexBuffers(list, 0, 1, &rec.vertices[0]);
    if (contract->requiredSlots & 2) vertexBuffers(list, 1, 1, &rec.vertices[1]);
    if (motion) vertexBuffers(list, 3, 1, &rec.vertices[3]);
    if (bound != gimi::InvalidId) RestoreMaterial(list, *rec.bindings);
    return nullptr;
}

void TraceSkinDraw(List* list, const Recording& rec, UINT count, UINT first, INT base, const char* result)
{
    const auto variant = rec.variant.lock();
    if (!rec.skin || !variant || std::find(variant->skinRanges.begin(), variant->skinRanges.end(), std::pair{first, count}) ==
        variant->skinRanges.end()) return;
    const auto mesh = rec.package.lock();
    if (!mesh || !LogSample(mesh->skinDrawLogs, 12)) return;
    const auto& pso = rec.vertexPipeline;
    LOG_INFO("ZZMI skin draw: pid={} package={} list={} ib={:08X} view={} first={} count={} base={} vs={:08X} ps={:08X} result={}",
        GetCurrentProcessId(), mesh->skinGeneration, static_cast<void*>(list), rec.indexKey, static_cast<unsigned>(rec.issue),
        first, count, base, pso ? pso->shaderHash : 0, pso ? pso->pixelHash : 0, result);
}

bool Replace(List* list, UINT count, UINT instances, UINT first, INT base, UINT firstInstance)
{
    auto& data = Data();
    if (!count || instances != 1 || firstInstance) return false;
    const auto record = Record::Get(list);
    if (!record) return false;
    auto& rec = record->value;
    const auto source = rec.source.lock();
    const auto stride = rec.ib.Format == DXGI_FORMAT_R32_UINT ? 4u : 2u;
    const bool capturing = data.capture.Accepts(rec.captureToken,count);
    const auto& preview = rec.preview;
    const bool probing = preview && data.capture.Selected() == preview.get() && preview->draw.count == count &&
        preview->draw.first == first && preview->draw.base == base && preview->view.Matches(source, rec.ib.BufferLocation);
    auto issue = rec.issue;
    if (issue == ViewIssue::None)
    {
        if (!source || source->device != data.activeDevice.load()) issue = ViewIssue::OwnerChanged;
        else if ((UINT64(first) + count) * stride > rec.ib.SizeInBytes) issue = ViewIssue::DrawOutsideView;
        else if (source->placed && (capturing || probing))
        {
            std::shared_lock lock(data.rangesMutex);
            const auto [current, problem] = data.ranges.Find(source->device, rec.ib);
            issue = current == source ? ViewIssue::None : (problem == ViewIssue::None ? ViewIssue::OwnerChanged : problem);
        }
    }
    const bool duplicate = issue == ViewIssue::None && source->peers->load() != 1;
    if (capturing || probing)
    {
        DrawIdentity identity{issue == ViewIssue::None ? rec.indexKey : 0, first, count, base, rec.ib.Format, rec.known};
        for (unsigned slot = 0; slot < identity.strides.size(); ++slot)
            if (rec.known & (1u << slot)) identity.strides[slot] = rec.vertices[slot].StrideInBytes;
        identity.ambiguous = duplicate; identity.placed = source && source->placed;
        identity.viewBytes = rec.ib.SizeInBytes; identity.issue = issue;
        if (capturing)
        {
            VertexDraw vertices; vertices.pipeline = rec.vertexPipeline; vertices.topology = rec.topology;
            std::shared_lock lock(data.rangesMutex);
            for (unsigned slot = 0; slot < identity.strides.size(); ++slot) if (rec.known & (1u << slot))
            {
                const auto& view = rec.vertices[slot];
                auto& stream = vertices.streams[slot]; stream.address = view.BufferLocation; stream.bytes = view.SizeInBytes;
                const auto [owner,problem] = data.ranges.FindBytes(data.activeDevice.load(),view.BufferLocation,view.SizeInBytes);
                stream.issue = problem;
                if (!owner) continue;
                stream.resource = owner->serial; stream.offset = stream.address - owner->address;
                stream.heap = owner->heap; stream.flags = owner->desc.Flags; stream.placed = owner->placed;
                if (const auto history = rec.bufferEvents.find(stream.resource); history != rec.bufferEvents.end())
                {
                    const auto& event = history->second;
                    stream.transition = event.transition; stream.before = event.before; stream.after = event.after;
                    if (event.copied && stream.offset >= event.destinationOffset && stream.offset - event.destinationOffset <= event.bytes &&
                        stream.bytes <= event.bytes - (stream.offset - event.destinationOffset))
                    { stream.fullCopy = true; stream.copySource = event.copySource; stream.copyBytes = event.bytes; }
                }
            }
            lock.unlock();
            data.capture.Observe(rec.captureToken,identity,source,rec.ib.BufferLocation,vertices);
        }
        if (probing && preview->SameView(identity) && data.capture.Selected() == preview.get())
        {
            if (preview->mode == DrawPreview::Mode::Hide && identity == preview->draw)
            { preview->calls.fetch_add(1, std::memory_order_relaxed); return true; }
            if (preview->mode == DrawPreview::Mode::OriginalRanges && data.enabled.load() && !base &&
                rec.topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST && rec.vertexPipeline && rec.vertexPipeline->rangePipeline)
            {
                const auto mesh = data.mesh.load();
                const auto variant = rec.variant.lock();
                if (!mesh || rec.package.lock() != mesh || !variant) return false;
                bool multiple = false;
                const auto* part = variant->Find(identity.hash, first, count, base, multiple);
                if (!part || !part->skip) return false;
                const auto& passes = part->match.originalPasses;
                const auto pass = std::pair{rec.vertexPipeline->shaderHash, rec.vertexPipeline->pixelHash};
                if (std::find(passes.begin(), passes.end(), pass) == passes.end()) return false;
                for (const auto& range : part->originalRanges)
                    drawIndexed(list, range.count, instances, first + range.first, base, firstInstance);
                preview->calls.fetch_add(1, std::memory_order_relaxed); return true;
            }
        }
    }
    if (issue != ViewIssue::None || duplicate || !data.enabled.load())
    {
        if (rec.skin) TraceSkinDraw(list, rec, count, first, base, duplicate ? "index-ambiguous" : "index-view-or-disabled");
        return false;
    }
    const auto mesh = data.mesh.load();
    if (!mesh || rec.package.lock() != mesh) return false;
    const auto offset = rec.ib.BufferLocation - source->address;
    bool ambiguous = false;
    const auto variant = rec.variant.lock();
    if (!variant) return false;
    const auto pass = rec.vertexPipeline ? MeshVariant::ShaderPass{rec.vertexPipeline->shaderHash, rec.vertexPipeline->pixelHash} :
        MeshVariant::ShaderPass{};
    auto part = variant->Find(rec.indexKey, first, count, base, ambiguous, pass);
    if (!part && first && !ambiguous) part = variant->Find(IndexKey(source->desc, source->heap, offset + UINT64(first)*stride, rec.ib.Format),
        first, count, base, ambiguous, pass);
    if (!part || !part->match.originalPasses.empty() || (!part->skip && part->draws.empty()))
    {
        if (rec.skin) TraceSkinDraw(list, rec, count, first, base, "rule-or-pass");
        return false;
    }
    if (part->match.skinnedMesh)
    {
        const auto* result = base ? "base-vertex" : RecordSkinDraw(list, rec, mesh, variant, *part, source, count, first);
        TraceSkinDraw(list, rec, count, first, base, result ? result : "recorded");
        return !result;
    }
    if (source->placed || (part->vertexMask & ~rec.known)) return false;
    if (!part->draws.empty())
    {
        if (!VertexViewsCover(rec, *mesh, *part)) return false;
        if (part->textured && (!rec.bindings || !CanBindMaterials(*rec.bindings, *variant, *part)))
        { ++data.materialMisses; return false; }
        if (!data.retirement.Retain(rec.epoch, mesh, part->textured ? variant : nullptr)) return false;
        rec.used = true;
        gimi::Id bound = gimi::InvalidId;
        bool replacedIndex = false;
        unsigned replacedVertices = 0;
        const auto restoreIndex = [&] {
            if (std::exchange(replacedIndex, false)) indexBuffer(list, &rec.ib);
        };
        const auto bindVertices = [&](const MeshDraw* replacement) {
            unsigned next = 0;
            if (replacement)
                for (unsigned slot = 0; slot < replacement->vertices.size(); ++slot)
                    if (const auto resource = replacement->vertices[slot]; resource != gimi::InvalidId)
                    {
                        vertexBuffers(list, slot, 1, &mesh->buffers[resource].vertex);
                        next |= 1u << slot;
                    }
            EachTable(replacedVertices & ~next, [&](unsigned slot) { vertexBuffers(list, slot, 1, &rec.vertices[slot]); });
            replacedVertices = next;
        };
        for (const auto& draw : part->draws)
        {
            if (draw.material != bound)
            {
                const auto& state = *rec.bindings;
                if (draw.material == gimi::InvalidId) RestoreMaterial(list, state);
                else
                {
                    if (bound == gimi::InvalidId)
                    {
                        UseHeap(list, variant->descriptors.Get(), state);
                        EachTable(state.graphicsSet & state.layout.samplers, [&](unsigned root) { graphicsTable(list, root, state.graphicsTables[root]); });
                    }
                    const auto palette = variant->palettes[draw.material].start.ptr;
                    EachTable(state.layout.textures, [&](unsigned root) {
                        graphicsTable(list, root, {palette + UINT64(state.layout.first[root])*variant->increment});
                    });
                }
                bound = draw.material;
            }
            if (draw.originalGeometry)
            {
                restoreIndex();
                bindVertices(nullptr);
                drawIndexed(list, count, instances, first, base, firstInstance);
                continue;
            }
            indexBuffer(list, &mesh->buffers[draw.index].index);
            replacedIndex = true;
            bindVertices(&draw);
            drawIndexed(list, draw.count, 1, draw.first, draw.base, 0);
        }
        if (bound != gimi::InvalidId) RestoreMaterial(list, *rec.bindings);
        restoreIndex();
        bindVertices(nullptr);
    }
    ++data.recorded; return true;
}
void STDMETHODCALLTYPE Draw(List* list, UINT count, UINT instances, UINT first, INT base, UINT firstInstance)
{
    {
        CpuTiming::Scope timing(Data().cpu, CpuStage::Draw);
        if (Tracking())
        {
            try
            {
                if (Replace(list, count, instances, first, base, firstInstance))
                {
                    timing.MarkUseful();
                    return;
                }
            }
            catch (const std::bad_alloc&) { }
        }
    }
    drawIndexed(list, count, instances, first, base, firstInstance);
}

bool ObserveProducer(Runtime& data, const SkinDispatch& dispatchEvent, UINT64 listSerial, UINT64 generation)
{
    const auto heap = dispatchEvent.heap.lock();
    if (!heap) { data.playback.Write(0); return false; }
    auto [paletteView, outputView] = data.descriptors.Resolve(*heap, dispatchEvent.inputs, dispatchEvent.output);
    const auto output = outputView.source.lock();
    if (!output || !outputView.writable) { data.playback.Write(0); return false; }
    auto& poses = data.playback.poses;
    data.playback.Write(output->serial);
    // The same producer shader also animates other actors. Only game vertex
    // buffers seen in an eligible mod draw need the palette preserved.
    if (!generation || output->skinConsumerGeneration.load(std::memory_order_relaxed) != generation) return false;
    const auto palette = paletteView.source.lock();
    if (!palette || palette->device != output->device || paletteView.writable || paletteView.first || outputView.first ||
        !paletteView.count || !outputView.count || UINT64(paletteView.count) * MatrixStride != palette->desc.Width ||
        UINT64(outputView.count) * BodyVertexStride != output->desc.Width || dispatchEvent.groups != (outputView.count + 63) / 64)
        return false;
    poses.insert_or_assign(output->serial, SkinPlayback::Pose{output, palette, listSerial, data.playback.frame, paletteView.count, {}, {}});
    return true;
}

List* OpenPreparation(Runtime& data, ID3D12Device* device, std::shared_ptr<SkinPreparation>& preparation)
{
    if (!preparation)
    {
        preparation = data.scratchPool->AcquirePreparation(device, createList, allocReset, reset);
        if (!preparation)
            throw std::runtime_error("Cannot record native DX12 pose");
        preparation->BeginTimestamp();
    }
    return preparation->list.Get();
}

using SkinTransitions = std::vector<std::pair<std::shared_ptr<PooledSkinBuffer>, D3D12_RESOURCE_STATES>>;

std::shared_ptr<SkinPreparation> SnapshotPalettes(Runtime& data, const MeshPackage& mesh, UINT64 listSerial, SkinTransitions& transitions)
{
    std::shared_ptr<SkinPreparation> preparation;
    for (auto& [serial, pose] : data.playback.poses)
    {
        if (pose.producerList != listSerial) continue;
        const auto palette = pose.palette.lock();
        const auto output = pose.output.lock();
        if (!palette || !output) continue;
        const UINT bytes = pose.matrixCount * MatrixStride;
        {
            std::shared_lock lock(data.rangesMutex);
            if (data.ranges.FindBytes(palette->device, palette->address, bytes).first != palette ||
                data.ranges.FindBytes(output->device, output->address, static_cast<UINT>(output->desc.Width)).first != output)
                continue;
        }
        auto* list = OpenPreparation(data, palette->device, preparation);
        auto snapshot = data.scratchPool->AcquireBuffer(palette->device, bytes);
        if (!snapshot) throw std::runtime_error("Cannot allocate native DX12 palette snapshot");
        if (snapshot->state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        {
            const auto toUav = CD3DX12_RESOURCE_BARRIER::Transition(
                snapshot->resource.Get(), snapshot->state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            list->ResourceBarrier(1, &toUav);
        }
        preparation->buffers.push_back(snapshot);
        mesh.skinning->Snapshot(list, {palette->address, pose.matrixCount}, snapshot->resource->GetGPUVirtualAddress());
        const auto ready = CD3DX12_RESOURCE_BARRIER::Transition(snapshot->resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &ready);
        transitions.emplace_back(snapshot, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        pose.snapshot = std::move(snapshot);
    }
    return preparation;
}

std::optional<std::vector<SkinPacket::Streams>> PreparePose(Runtime& data, const MeshPackage& mesh, const SkinPacket& packet,
    UINT64 listSerial, std::shared_ptr<SkinPreparation>& preparation, const char*& outcome, SkinTransitions& transitions)
{
    outcome = "draw-owner";
    const auto source = packet.source.lock();
    const auto index = packet.index.lock();
    if (!source || !index || index->peers->load() != 1) return {};
    auto& playback = data.playback;
    const auto findPose = [&](const std::shared_ptr<BufferSource>& owner, UINT64 frame) -> SkinPlayback::Pose* {
        if (!owner) return nullptr;
        const auto found = playback.poses.find(owner->serial);
        return found != playback.poses.end() && found->second.frame == frame &&
            found->second.producerList < listSerial && found->second.snapshot ? &found->second : nullptr;
    };
    auto* pose = findPose(source, playback.frame);
    const auto previous = packet.previous.lock();
    auto* history = packet.motion ? findPose(previous, playback.frame - 1) : nullptr;
    if (!pose || (packet.motion && !history))
    {
        outcome = pose ? "history-pose" : "current-pose";
        return {};
    }
    outcome = "stream-identity";
    const auto& original = packet.originalVertex;
    {
        std::shared_lock lock(data.rangesMutex);
        if (data.ranges.Find(source->device, packet.originalIndex).first != index ||
            data.ranges.FindBytes(source->device, original.BufferLocation, original.SizeInBytes).first != source ||
            (history && data.ranges.FindBytes(source->device, packet.previousVertex.BufferLocation, packet.previousVertex.SizeInBytes).first != previous))
            return {};
    }
    const auto& draws = packet.part->draws;
    outcome = "palette-range";
    for (const auto& draw : draws)
    {
        const auto bones = mesh.buffers[draw.vertices[2]].requiredBones;
        if (bones > pose->matrixCount || (history && bones > history->matrixCount)) return {};
    }
    const auto prepare = [&](SkinPlayback::Pose& entry, const MeshDraw& draw) {
        const SkinPlayback::Pose::MeshStreams key{draw.vertices[0], draw.vertices[2]};
        auto& stream = entry.streams[key];
        if (!stream)
        {
            auto* list = OpenPreparation(data, source->device, preparation);
            auto posed = std::make_shared<SkinStream>();
            const auto bytes = mesh.buffers[key.first].vertex.SizeInBytes;
            posed->buffer = data.scratchPool->AcquireBuffer(source->device, bytes);
            if (!posed->buffer) throw std::runtime_error("Cannot allocate native DX12 posed vertices");
            if (posed->buffer->state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
            {
                const auto toUav = CD3DX12_RESOURCE_BARRIER::Transition(
                    posed->buffer->resource.Get(), posed->buffer->state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                list->ResourceBarrier(1, &toUav);
            }
            posed->view = {posed->buffer->resource->GetGPUVirtualAddress(), bytes, BodyVertexStride};
            preparation->buffers.push_back(entry.snapshot);
            preparation->buffers.push_back(posed->buffer);
            mesh.RecordSkin(list, draw, {entry.snapshot->resource->GetGPUVirtualAddress(), entry.matrixCount}, posed->view);
            const auto ready = CD3DX12_RESOURCE_BARRIER::Transition(posed->buffer->resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                                 D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
            list->ResourceBarrier(1, &ready);
            transitions.emplace_back(posed->buffer, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
            stream = std::move(posed);
        }
        return stream;
    };
    std::vector<SkinPacket::Streams> result;
    result.reserve(draws.size());
    for (const auto& draw : draws) result.push_back({prepare(*pose, draw), history ? prepare(*history, draw) : nullptr});
    outcome = result.empty() ? "hidden" : "activated";
    return result;
}

struct SkinSubmission
{
    SkinTransitions transitions;
    std::vector<ID3D12CommandList*> lists;
    UINT producers = 0, snapshots = 0, replacements = 0, textured = 0, hidden = 0;
};

struct SkinDrawDecision
{
    std::shared_ptr<SkinPacket> packet;
    std::optional<std::vector<SkinPacket::Streams>> streams;
    std::shared_ptr<const MeshVariant> variant;
    ID3D12CommandList* list;
    const char* outcome;
};

SkinSubmission PrepareSkinLists(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
    Retirement::Ticket& ticket, const std::shared_ptr<const MeshPackage>& mesh)
{
    auto& data = Data();
    auto& playback = data.playback;
    const bool active = mesh && mesh->skinning && data.skinActive.load() && data.enabled.load() && data.mesh.load() == mesh;
    playback.Begin(active ? mesh : nullptr);
    const bool sourceQueue = active && queue == playback.queue;
    ComPtr<ID3D12Device> device;
    const bool sameDevice = sourceQueue || (active && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device))) &&
        device.Get() == data.activeDevice.load());
    SkinSubmission submitted;
    auto& submissions = submitted.lists;
    std::vector<SkinDrawDecision> decisions;
    std::map<UINT64, bool> readyByVertexBuffer;
    try
    {
        for (UINT index = 0; index < count; ++index)
        {
            std::shared_ptr<SkinPreparation> preparation;
            const auto firstDraw = decisions.size();
            const auto rec = Record::Get(lists[index]);
            const auto listSerial = ++playback.listSerial;
            const bool observed = rec && rec->value.skin && rec->value.package.lock() == mesh && !rec->value.skinCoverageLost;
            bool sawProducer = false;
            if (sameDevice && !observed) playback.Write(0);
            if (rec) for (const auto& event : rec->value.skinEvents)
            {
                if (const auto* recorded = std::get_if<std::weak_ptr<SkinPacket>>(&event))
                {
                    auto packet = recorded->lock();
                    if (!packet) continue;
                    // D3D12 requires completion of the previous execution of the same closed list.
                    // A Reset creates separate command memory and separate indirect arguments.
                    packet->Fallback();
                    std::optional<std::vector<SkinPacket::Streams>> streams;
                    const char* outcome = sourceQueue ? "recording-coverage" : "foreign-or-inactive-queue";
                    if (sourceQueue && observed)
                    {
                        if (packet->material && !packet->material->Refresh(data.activeDevice.load(), data.descriptors))
                        {
                            ++data.materialMisses;
                            outcome = "material-refresh";
                        }
                        else
                            streams = PreparePose(data, *mesh, *packet, listSerial, preparation, outcome, submitted.transitions);
                    }
                    if (sourceQueue)
                        readyByVertexBuffer.try_emplace(packet->sourceSerial, true).first->second &= streams.has_value();
                    if (active)
                        decisions.push_back({std::move(packet), std::move(streams), rec->value.variant.lock(), lists[index], outcome});
                }
                else if (sameDevice && observed)
                {
                    if (const auto* skin = std::get_if<SkinDispatch>(&event))
                    {
                        ++submitted.producers;
                        sawProducer |= ObserveProducer(data, *skin, listSerial, sourceQueue ? mesh->skinGeneration : 0);
                    }
                    else playback.Write(std::get<SkinWrite>(event).serial);
                }
            }
            std::shared_ptr<SkinPreparation> snapshot;
            if (sawProducer)
                snapshot = SnapshotPalettes(data, *mesh, listSerial, submitted.transitions);
            if ((preparation || snapshot) && submissions.empty())
            {
                submissions.reserve(size_t(count) + 2);
                submissions.insert(submissions.end(), lists, lists + index);
            }
            if (preparation)
            {
                preparation->EndAndResolveTimestamp();
                if (FAILED(preparation->list->Close()))
                {
                    for (auto& buf : preparation->buffers) if (buf) buf->recyclable = false;
                    throw std::runtime_error("Cannot close native DX12 pose commands");
                }
                preparation->closed = true;
                submissions.push_back(preparation->list.Get());
                // The first packet belongs to this list's retained allocator epoch.
                decisions[firstDraw].packet->preparation = std::move(preparation);
            }
            if (!submissions.empty() || preparation || snapshot) submissions.push_back(lists[index]);
            if (snapshot)
            {
                snapshot->EndAndResolveTimestamp();
                if (FAILED(snapshot->list->Close()))
                {
                    for (auto& buf : snapshot->buffers) if (buf) buf->recyclable = false;
                    throw std::runtime_error("Cannot close native DX12 palette snapshot");
                }
                snapshot->closed = true;
                if (!data.retirement.RetainPreparation(ticket, mesh, snapshot))
                {
                    for (auto& buf : snapshot->buffers) if (buf) buf->recyclable = false;
                    throw std::runtime_error("Cannot retain native DX12 palette snapshot");
                }
                submitted.snapshots += static_cast<UINT>(snapshot->buffers.size());
                submissions.push_back(snapshot->list.Get());
            }
        }
        // A model's recorded depth, color and motion draws in this submission share one decision.
        for (auto& decision : decisions)
        {
            auto& packet = *decision.packet;
            if (decision.streams)
            {
                if (readyByVertexBuffer.at(packet.sourceSerial))
                {
                    if (decision.streams->empty()) ++submitted.hidden;
                    else ++submitted.replacements;
                    if (packet.material) ++submitted.textured;
                    packet.Activate(std::move(*decision.streams));
                }
                else decision.outcome = "paired-draw-fallback";
            }
            if (decision.variant && LogSample(decision.variant->skinPoseLogs[packet.motion], 12))
            {
                const auto current = packet.source.lock(), previous = packet.previous.lock();
                LOG_INFO("ZZMI skin pose: pid={} package={} frame={} queue={} list={} current={} previous={} vs={:08X} ps={:08X} batches={} result={}",
                    GetCurrentProcessId(), mesh->skinGeneration, playback.frame, static_cast<void*>(queue),
                    static_cast<void*>(decision.list), current ? current->serial : 0, previous ? previous->serial : 0,
                    packet.shaders.first, packet.shaders.second, packet.part->draws.size(), decision.outcome);
            }
        }
    }
    catch (...)
    {
        for (UINT index = 0; index < count; ++index)
            if (const auto rec = Record::Get(lists[index]))
                for (const auto& event : rec->value.skinEvents)
                    if (const auto* recorded = std::get_if<std::weak_ptr<SkinPacket>>(&event))
                        if (const auto packet = recorded->lock()) packet->Fallback();
        playback.Write(0);
        submissions.clear();
        submitted.transitions.clear();
        submitted.snapshots = submitted.replacements = submitted.textured = submitted.hidden = 0;
    }
    return submitted;
}

void STDMETHODCALLTYPE Execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists)
{
    if (loading) { executeLists(queue, count, lists); return; }
    auto& data = Data();
    CpuTiming::Scope admission(data.cpu, CpuStage::PrepareSubmit);
    auto& retirement = data.retirement;
    Retirement::Ticket ticket;
    const auto mesh = data.skinActive.load(std::memory_order_relaxed) ? data.mesh.load() : nullptr;
    const bool outstanding = retirement.outstanding.load() != 0;
    bool needsPlayback = false;
    if (lists && (outstanding || mesh))
        for (UINT index = 0; index < count; ++index)
        {
            const auto record = Record::Get(lists[index]);
            if (record && record->value.used)
            {
                try { retirement.Reserve(ticket, record->value.epoch); }
                catch (...) { retirement.Unknown(); }
            }
            if (mesh)
                needsPlayback |= !record || !record->value.skin || record->value.skinCoverageLost ||
                    record->value.package.lock() != mesh || !record->value.skinEvents.empty();
            needsPlayback |= record && record->value.hasSkinPackets;
        }
    admission.Finish();
    const auto execute = [&](UINT size, ID3D12CommandList* const* commands) {
        CpuTiming::Scope driver(data.cpu, CpuStage::Execute);
        executeLists(queue, size, commands);
    };
    const auto retire = [&] {
        if (ticket.empty()) return;
        CpuTiming::Scope signal(data.cpu, CpuStage::Retirement);
        retirement.Signal(queue, ticket);
    };
    if (!needsPlayback)
    {
        execute(count, lists);
        retire();
        return;
    }
    const bool diagnose = mesh && (mesh->skinSubmitLogs.load(std::memory_order_relaxed) < 16 ||
        mesh->skinStallLogs.load(std::memory_order_relaxed) < 8);
    const auto now = [diagnose] { return diagnose ? SkinClock::now() : SkinClock::time_point{}; };
    const auto waitStart = now();
    SkinClock::time_point acquired, driverStart, executed;
    SkinSubmission submitted;
    {
        CpuTiming::Scope wait(data.cpu, CpuStage::PlaybackLock);
        std::lock_guard lock(data.playback.mutex);
        wait.Finish();
        acquired = now();
        CpuTiming::Scope prepare(data.cpu, CpuStage::PrepareSubmit);
        submitted = PrepareSkinLists(queue, count, lists, ticket, mesh);
        prepare.Finish();
        driverStart = now();
        if (submitted.lists.size() > count)
        {
            execute(static_cast<UINT>(submitted.lists.size()), submitted.lists.data());
            for (const auto& [buffer, state] : submitted.transitions) buffer->state = state;
        }
        else execute(count, lists);
        executed = now();
    }
    retire();
    if (submitted.replacements || submitted.hidden)
    {
        data.posedDraws.fetch_add(submitted.replacements, std::memory_order_relaxed);
        data.recorded.fetch_add(submitted.replacements + submitted.hidden, std::memory_order_relaxed);
        if (mesh && mesh->hasPresent) mesh->lastMatchedSubmission.store(GetTickCount64(), std::memory_order_relaxed);
    }
    if (diagnose)
    {
        const auto lockMs = SkinMilliseconds(waitStart, acquired);
        const auto prepareMs = SkinMilliseconds(acquired, driverStart);
        const auto driverMs = SkinMilliseconds(driverStart, executed);
        const auto signalMs = SkinMilliseconds(executed, now());
        if (((submitted.producers || submitted.replacements || submitted.hidden) && LogSample(mesh->skinSubmitLogs, 16)) ||
            (lockMs + prepareMs + driverMs + signalMs >= 4.0 && LogSample(mesh->skinStallLogs, 8)))
            LOG_INFO("ZZMI skin submit: pid={} package={} queue={} lists={} producers={} snapshots={} replacements={} textured={} lock_ms={:.3f} prepare_ms={:.3f} driver_ms={:.3f} signal_ms={:.3f} hidden={}",
                GetCurrentProcessId(), mesh->skinGeneration, static_cast<void*>(queue), count, submitted.producers,
                submitted.snapshots, submitted.replacements, submitted.textured, lockMs, prepareMs, driverMs, signalMs,
                submitted.hidden);
    }
}

bool Install(ID3D12Device* device, ID3D12CommandQueue* queue, bool material = false, bool skin = false)
{
    const auto queues = Queues::Get(device, QueuesId);
    if (!queues) return false;
    ComPtr<Alloc> allocator; ComPtr<List> list;
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
        FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))) ||
        FAILED(list->Close())) return false;
    const auto makeList = [&](D3D12_COMMAND_LIST_TYPE type, ComPtr<Alloc>& memory, ComPtr<List>& commands) {
        return SUCCEEDED(device->CreateCommandAllocator(type, IID_PPV_ARGS(&memory))) &&
            SUCCEEDED(device->CreateCommandList(0, type, memory.Get(), nullptr, IID_PPV_ARGS(&commands))) &&
            SUCCEEDED(commands->Close());
    };
    ComPtr<Alloc> copyMemory, computeMemory;
    ComPtr<List> copyList, computeList;
    if (skin && (!makeList(D3D12_COMMAND_LIST_TYPE_COPY, copyMemory, copyList) ||
                 !makeList(D3D12_COMMAND_LIST_TYPE_COMPUTE, computeMemory, computeList))) return false;
    std::lock_guard lock(queues->value.mutex);
    const auto source = (*reinterpret_cast<void***>(queue))[executeLists.method_index];
    const auto& entries = queues->value.entries;
    if (queues->value.lost || std::find(entries.begin(), entries.end(), source) == entries.end()) return false;
    const auto add = [](HookOwnership::Own::Batch& batch, auto* object, const auto&... routes) {
        const auto table = *reinterpret_cast<void***>(object);
        (routes.Add(batch, table[std::decay_t<decltype(routes)>::method_index]), ...);
    };
    {
        HookOwnership::Own::Batch direct;
        add(direct, device, createList);
        add(direct, allocator.Get(), allocReset);
        for (auto entry : entries) executeLists.Add(direct, entry);
        add(direct, list.Get(), reset, clear, indexBuffer, vertexBuffers, executeBundle, executeIndirect, drawIndexed,
            pipeline, bufferCopy, barriers, primitiveTopology);
        if (material || skin) add(direct, list.Get(), heaps, graphicsRoot, computeRoot, graphicsTable, computeTable);
        if (skin) add(direct, list.Get(), dispatch, resourceCopy);
        if (direct.Commit() != NO_ERROR) return false;
    }
    // List types can share method bodies. Publish the installed methods
    // before adding another type so the shared entries are registered once.
    if (skin)
    {
        {
            HookOwnership::Own::Batch copy;
            add(copy, copyMemory.Get(), allocReset);
            add(copy, copyList.Get(), reset, clear, bufferCopy, resourceCopy, barriers);
            if (copy.Commit() != NO_ERROR) return false;
        }
        HookOwnership::Own::Batch compute;
        add(compute, computeMemory.Get(), allocReset);
        add(compute, computeList.Get(), reset, clear, pipeline, heaps, computeRoot, computeTable,
            executeIndirect, dispatch, bufferCopy, resourceCopy, barriers);
        if (compute.Commit() != NO_ERROR) return false;
    }
    queues->value.armed = true;
    return true;
}
}

void NoteRootSignature(ID3D12RootSignature* signature, const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* desc) noexcept
{
    if (!signature || !desc) return;
    MaterialLayout layout;
    if (DescribeMaterial(*desc, layout)) signature->SetPrivateData(LayoutId, sizeof(layout), &layout);
    VolatileMaterialLayout mixed;
    if (DescribeVolatileMaterial(*desc, mixed))
        try { VolatileLayoutStorage::Put(signature, VolatileLayoutId, std::make_shared<const VolatileMaterialLayout>(std::move(mixed))); }
        catch (...) {}
    if (DescribeSkinProducer(*desc))
    {
        constexpr bool yes = true;
        signature->SetPrivateData(SkinRootId, sizeof(yes), &yes);
    }
    const auto readOnly = [](const auto& root) {
        constexpr auto writable = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT |
            D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
        if (root.Flags & writable) return false;
        for (UINT index = 0; index < root.NumParameters; ++index)
        {
            const auto& parameter = root.pParameters[index];
            if (parameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV) return false;
            if (parameter.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) continue;
            const auto& table = parameter.DescriptorTable;
            for (UINT range = 0; range < table.NumDescriptorRanges; ++range)
                if (table.pDescriptorRanges[range].RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_UAV) return false;
        }
        return true;
    };
    const bool readOnlyGraphics = desc->Version == D3D_ROOT_SIGNATURE_VERSION_1_0 ? readOnly(desc->Desc_1_0) :
        desc->Version == D3D_ROOT_SIGNATURE_VERSION_1_1 ? readOnly(desc->Desc_1_1) :
        desc->Version == D3D_ROOT_SIGNATURE_VERSION_1_2 && readOnly(desc->Desc_1_2);
    if (readOnlyGraphics)
        signature->SetPrivateData(ReadOnlyGraphicsRootId, sizeof(readOnlyGraphics), &readOnlyGraphics);
}

void DeviceCreated(ID3D12Device* device, CaptureSink sink) noexcept
{
    try
    {
        if (sink) Data().captureSink.store(sink);
        if (!device || Queues::Get(device, QueuesId)) return;
        ComPtr<ID3D12Device9> newer; device->QueryInterface(IID_PPV_ARGS(&newer));
        auto queues = Queues::Put(device, QueuesId);
        if (!queues) return;
        HookOwnership::Own::Batch batch;
        createPipeline.Add(batch, (*reinterpret_cast<void***>(device))[createPipeline.method_index]);
        createQueue.Add(batch, (*reinterpret_cast<void***>(device))[createQueue.method_index]);
        if (newer) createQueue1.Add(batch, (*reinterpret_cast<void***>(newer.Get()))[createQueue1.method_index]);
        if (batch.Commit() != NO_ERROR) { device->SetPrivateData(QueuesId, 0, nullptr); return; }
        HookOwnership::Own::Batch pipelineRoutes;
        const auto methods = *reinterpret_cast<void***>(device);
        createComputePipeline.Add(pipelineRoutes, methods[createComputePipeline.method_index]);
        createCommandSignature.Add(pipelineRoutes, methods[createCommandSignature.method_index]);
        ComPtr<ID3D12Device1> device1; ComPtr<ID3D12Device2> device2;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device1)))) createLibrary.Add(pipelineRoutes,(*reinterpret_cast<void***>(device1.Get()))[createLibrary.method_index]);
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device2)))) createPipelineStream.Add(pipelineRoutes,(*reinterpret_cast<void***>(device2.Get()))[createPipelineStream.method_index]);
        pipelineRoutes.Commit();
        HookOwnership::Own::Batch descriptorRoutes;
        const auto watch = [&](const auto&... routes) {
            (routes.Add(descriptorRoutes, methods[std::decay_t<decltype(routes)>::method_index]), ...);
        };
        watch(createHeap, createCbv, createSrv, createUav, copyViews, copyViewRange);
        const bool baseWriters = descriptorRoutes.Commit() == NO_ERROR;
        ComPtr<ID3D12Device8> device8;
        const auto feedback = device->QueryInterface(IID_PPV_ARGS(&device8));
        bool feedbackCovered = feedback == E_NOINTERFACE;
        if (SUCCEEDED(feedback) && device8)
        {
            HookOwnership::Own::Batch feedbackRoutes;
            createFeedback.Add(feedbackRoutes, (*reinterpret_cast<void***>(device8.Get()))[createFeedback.method_index]);
            feedbackCovered = feedbackRoutes.Commit() == NO_ERROR;
        }
        if (baseWriters && feedbackCovered && SingularDescriptorDevice(device))
            queues->value.descriptorWriters.store(true, std::memory_order_release);
        HookOwnership::Own::Batch buffers;
        ComPtr<ID3D12Device4> device4;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device4))))
            BufferCreation<&ID3D12Device4::CreateCommittedResource1, 53>::Add(device4.Get(), buffers);
        if (device8)
        {
            BufferCreation<&ID3D12Device8::CreateCommittedResource2, 69>::Add(device8.Get(), buffers);
            BufferCreation<&ID3D12Device8::CreatePlacedResource1, 70>::Add(device8.Get(), buffers);
        }
        ComPtr<ID3D12Device10> device10;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device10))))
        {
            BufferCreation<&ID3D12Device10::CreateCommittedResource3, 76>::Add(device10.Get(), buffers);
            BufferCreation<&ID3D12Device10::CreatePlacedResource2, 77>::Add(device10.Get(), buffers);
        }
        buffers.Commit();
    }
    catch (...) {}
}

void Configure(const gimi::runtime::Selection& selection)
{
    auto& data = Data();
    std::lock_guard lock(data.requestMutex);
    Record::AdvanceSession();
    if (!selection.enabled)
    {
        requested.store(false);
        data.enabled.store(false);
        data.skinActive.store(false);
        data.takesKeys.store(false);
    }
    data.selection = selection; ++data.revision;
    data.skinActive.store(false);
    data.capture.Cancel();
    data.enabled.store(false); data.mesh.store({});
    data.takesKeys.store(false); data.input.Reset({});
    data.status.ready = false; data.status.message = selection.enabled ? "Waiting for native DX12 source" : "Disabled";
    if (selection.enabled) everRequested.store(true);
    requested.store(selection.enabled);
}

bool NeedsPresent() noexcept
{
    gimi::runtime::CheckAuthorizationAtPresent();
    return requested.load(std::memory_order_relaxed) || (everRequested.load(std::memory_order_relaxed) &&
        (Data().needsFlush.load() || Data().retirement.outstanding.load() || Data().overlay.Pending() || MaterialUpload::Pending()));
}

bool RequestCapture(UINT indexCount) noexcept
{
    auto& data = Data(); std::lock_guard lock(data.requestMutex);
    if (!data.selection.enabled || !data.capture.Request(indexCount)) return false;
    return true;
}
CaptureReport ObserveCapture() noexcept { return Data().capture.Report(); }
bool SetDrawHidden(UINT64 sequence, unsigned row, bool hide) noexcept
{
    try { return Data().capture.Select(sequence, row, DrawPreview::Mode::Hide, hide); }
    catch (const std::bad_alloc&) { return false; }
}
bool HasOriginalRanges(const DrawIdentity& draw) noexcept
{
    if (!Data().enabled.load() || draw.ambiguous || draw.issue != ViewIssue::None || draw.base) return false;
    const auto mesh = Data().mesh.load();
    const auto variant = mesh ? mesh->variant.load() : nullptr;
    bool multiple = false;
    const auto* part = variant ? variant->Find(draw.hash, draw.first, draw.count, draw.base, multiple) : nullptr;
    return part && !part->match.originalPasses.empty();
}
bool SetOriginalRanges(UINT64 sequence, unsigned row, bool enable) noexcept
{
    try
    {
        const auto report = Data().capture.Report();
        if (enable && (row >= report.size || !HasOriginalRanges(report.entries[row].draw))) return false;
        return Data().capture.Select(sequence, row, DrawPreview::Mode::OriginalRanges, enable);
    }
    catch (const std::bad_alloc&) { return false; }
}

void InputFrame(const OptiInput::KeyboardFrame& frame, bool accepting) noexcept
{
    if (!requested.load(std::memory_order_relaxed) || !frame.valid || frame.thread != GetCurrentThreadId()) return;
    auto& data = Data();
    if (data.takesKeys.load()) data.input.Push(InputOwner::Of(frame.owner), frame, accepting);
}

void Present(ID3D12Device* device, ID3D12CommandQueue* queue, HWND sourceWindow) noexcept
{
    if (!device || !queue || ModuleLifetime::processExitRequested.load() || ModuleLifetime::detaching.load()) return;
    auto& data = Data();
    struct SourceTiming
    {
        CpuTiming& cpu;
        const SkinDescriptors& descriptors;
        ID3D12CommandQueue* queue;
        CpuTiming::Scope work{cpu, CpuStage::SourcePresent};
        ~SourceTiming()
        {
            work.Finish();
            const auto report = cpu.Advance(queue, CpuTimingRequested());
            if (!report.frame) return;
            if (report.scopes) PipelineTiming::PublishStage(PipelineTiming::Stage::ModCpu, report.ModMilliseconds());
            const auto mirror = descriptors.MirrorHeapTotals();
            const auto record = report.Lookups(PrivateLookup::Record), source = report.Lookups(PrivateLookup::Source),
                       other = report.Lookups(PrivateLookup::Other);
            LOG_INFO("ZZMI CPU source frame: pid={} queue={} frame={} scopes={} mod_ms={:.3f} record_ms={:.3f} descriptors_ms={:.3f} prepare_ms={:.3f} lock_ms={:.3f} execute_api_ms={:.3f} retire_ms={:.3f} present_ms={:.3f} overlay_ms={:.3f} "
                     "bind_other_ms={:.3f} draw_ms={:.3f} dispatch_ms={:.3f} barrier_ms={:.3f} copy_record_ms={:.3f} "
                     "bind_other_entries={} bind_other_useful={} draw_entries={} draw_useful={} dispatch_entries={} dispatch_useful={} barrier_entries={} barrier_useful={} copy_record_entries={} copy_record_useful={} "
                     "descriptor_create_sidecars={} descriptor_copy_sidecars={} descriptor_mirror_writes={} descriptor_mirror_slots={} descriptor_lock_wait_ms={:.3f} "
                     "descriptor_lock_hold_ms={:.3f} descriptor_mirror_page_ms={:.3f} mirror_pages_attempted_total={} mirror_pages_created_total={} mirror_pages_restrack_bypassed_total={} "
                     "record_get_private_calls={} record_get_private_hits={} source_get_private_calls={} source_get_private_hits={} other_get_private_calls={} other_get_private_hits={} "
                     "route_entry_calls={} route_entry_threads={} route_entry_peak_tid={} route_entry_peak_calls={} route_entry_dropped_threads_total={} "
                     "route_lock_samples={} route_lock_sample_ms={:.4f} route_lock_max_ms={:.4f} "
                     "descriptor_copy_mirror_requested_slots={} descriptor_copy_mirror_skipped_slots={} descriptor_copy_mirror_fallback_slots={} "
                     "record_cache_hits={} skin_material_page_hits={} skin_argument_page_hits={} skin_material_page_creates={} "
                     "skin_argument_page_creates={} skin_argument_page_maps={} skin_pages_returned={} skin_pages_discarded={} "
                     "skin_material_create_ms={:.3f} skin_argument_create_map_ms={:.3f} skin_collect_ms={:.3f}",
                GetCurrentProcessId(), static_cast<void*>(queue), report.frame, report.scopes, report.ModMilliseconds(),
                report.RecordingMilliseconds(), report.At(CpuStage::Descriptors), report.At(CpuStage::PrepareSubmit),
                report.At(CpuStage::PlaybackLock), report.At(CpuStage::Execute), report.At(CpuStage::Retirement),
                report.At(CpuStage::SourcePresent), report.At(CpuStage::Overlay),
                report.At(CpuStage::Recording), report.At(CpuStage::Draw), report.At(CpuStage::Dispatch),
                report.At(CpuStage::Barriers), report.At(CpuStage::Copies),
                report.Entries(CpuStage::Recording), report.Useful(CpuStage::Recording),
                report.Entries(CpuStage::Draw), report.Useful(CpuStage::Draw), report.Entries(CpuStage::Dispatch), report.Useful(CpuStage::Dispatch),
                report.Entries(CpuStage::Barriers), report.Useful(CpuStage::Barriers), report.Entries(CpuStage::Copies), report.Useful(CpuStage::Copies),
                report.descriptors.createCalls, report.descriptors.copyCalls, report.descriptors.mirrorWrites,
                report.descriptors.mirrorDescriptors, report.descriptorLockWaitMs, report.descriptorLockHoldMs, report.mirrorPageMs,
                mirror.attempts, mirror.created, mirror.bypassed, record.calls, record.hits, source.calls, source.hits, other.calls, other.hits,
                report.routeEntries, report.routeThreads, report.routePeakThread, report.routePeakThreadEntries, report.routeDroppedThreads,
                report.routeLockSamples, report.routeLockSampleMs, report.routeLockMaxMs,
                report.descriptors.copyMirrorRequested, report.descriptors.copyMirrorSkipped, report.descriptors.copyMirrorFallback,
                report.recordCacheHits, report.skinPages.materialHits, report.skinPages.argumentHits, report.skinPages.materialCreates,
                report.skinPages.argumentCreates, report.skinPages.argumentMaps, report.skinPages.returned, report.skinPages.discarded,
                report.skinMaterialCreateMs, report.skinArgumentCreateMapMs, report.skinCollectMs);
        }
    } timing{data.cpu, data.descriptors, queue};
    data.playback.Present(queue);
    if (!data.skinActive.load(std::memory_order_relaxed))
    {
        std::unique_lock lock(data.playback.mutex, std::try_to_lock);
        if (lock) data.playback.Begin({});
    }
    data.retirement.Collect(device, data.retirement.outstanding.load(std::memory_order_relaxed) ?
        CpuTiming::Scope::SkinPageStats() : nullptr);
    data.overlay.Collect();
    MaterialUpload::Collect();
    if (!requested.load() && !data.needsFlush.load()) return;
    std::lock_guard prepare(data.prepareMutex);
    UINT64 revision = 0;
    try
    {
        if (data.owner && data.owner.Get() != device)
        {
            data.scratchPool->Clear();
            data.capture.DeviceChanged();
        }
        if (const auto token = data.capture.Boundary(device, data.captureSink.load()))
        {
            const bool covered = requested.load() && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT &&
                ((data.owner.Get() == device && data.enabled.load()) || Install(device, queue));
            data.capture.Begin(token, covered ? device : nullptr);
        }
        gimi::runtime::Selection selection;
        bool reuse;
        {
            std::lock_guard lock(data.requestMutex);
            revision = data.revision;
            reuse = data.attempted == revision && data.owner.Get() == device;
            if (reuse)
            {
                if (!data.session || !data.selection.enabled) return;
            }
            else
            {
                data.takesKeys.store(false); data.enabled.store(false); data.mesh.store({});
                data.input.Reset({});
                selection = data.selection;
            }
        }
        if (reuse)
        {
            auto& session = *data.session;
            const auto& package = session.Package();
            if (package->uploaded)
            {
                const auto completed = package->uploaded->GetCompletedValue();
                if (completed == UINT64_MAX) throw std::runtime_error("Device lost during native DX12 DDS upload");
                if (completed < 1) return;
                std::lock_guard lock(data.requestMutex);
                if (revision != data.revision || package != data.mesh.load()) return;
                package->uploaded.Reset(); data.enabled.store(true); data.status.ready = true;
                data.status.message = "Native DX12 mesh ready";
                LogPackageLoad(data);
            }
            if (data.takesKeys.load()) data.input.Consume(InputOwner::Of(sourceWindow), session);
            std::string diagnostic;
            const bool ready = session.Refresh(diagnostic);
            if (ready && !session.Save(false, diagnostic)) throw std::runtime_error(diagnostic);
            if (ready == data.enabled.load() && diagnostic.empty()) return;
            std::lock_guard lock(data.requestMutex);
            if (revision != data.revision || !data.mesh.load()) return;
            data.status.ready = ready;
            if (!diagnostic.empty() || ready) data.status.message = ready ? "Native DX12 mesh ready" : std::move(diagnostic);
            data.enabled.store(ready);
            return;
        }
        using Prepared = std::shared_ptr<MeshSession::Prepared>;
        std::string diagnostic;
        Prepared prepared;
        if (data.preparing && (!selection.enabled || (data.preparing->Ready() && data.preparingRevision != revision)))
            data.preparing.reset();
        const bool packageRequested = selection.enabled && !selection.ini.empty();
        if (packageRequested)
        {
            if (data.preparing && (!data.preparing->Ready() || data.preparingRevision != revision)) return;
            if (!data.preparing)
            {
                data.preparing = data.prepareLane.Submit([choice = std::move(selection)]() mutable -> Prepared {
                    gimi::RepairSelectionPaths(choice, gimi::runtime::Game::ZenlessZoneZero, gimi::HostGraphicsApi::Dx12);
                    gimi::LoadRequest request;
                    if (const char* error = gimi::MakeSelectionLoadRequest(choice, gimi::HostGraphicsApi::Dx12, request))
                        throw std::runtime_error(error);
                    return MeshSession::Prepare(request);
                });
                if (data.preparing)
                {
                    data.preparingRevision = revision;
                    std::lock_guard lock(data.requestMutex);
                    if (revision == data.revision) data.status.message = "Preparing native DX12 package on worker";
                }
                return;
            }
        }
        {
            std::lock_guard lock(data.requestMutex);
            if (revision != data.revision) return;
        }
        if (data.session && !data.session->Save(true, diagnostic))
        {
            std::lock_guard lock(data.requestMutex);
            if (revision == data.revision) { data.status.ready = false; data.status.message = std::move(diagnostic); }
            return;
        }
        data.session.reset(); data.overlayDiagnostic.clear(); data.needsFlush.store(false);
        if (packageRequested)
        {
            auto task = std::exchange(data.preparing, {});
            try { prepared = task->Take(); }
            catch (const std::exception& error) { diagnostic = error.what(); }
        }
        {
            std::lock_guard lock(data.requestMutex);
            if (revision != data.revision) return;
            data.attempted = revision;
            data.owner = selection.enabled ? device : nullptr;
        }
        if (data.activeDevice.load() != device) Record::AdvanceSession();
        data.retirement.Pages().SetDevice(selection.enabled ? device : nullptr);
        if (!selection.enabled) { data.activeDevice.store(nullptr); return; }
        data.activeDevice.store(device);
        if (!packageRequested) diagnostic = "No native DX12 package selected";
        std::unique_ptr<MeshSession> next;
        if (prepared)
        {
            struct Loading { Loading() { loading = true; } ~Loading() { loading = false; } } guard;
            next = MeshSession::Create(device, std::move(prepared), diagnostic);
        }
        if (next && (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
                     !Install(device, queue, next->Package()->hasTextures, !!next->Package()->skinning)))
        { next.reset(); diagnostic = "Missing native DX12 device/queue or recording coverage; start F6 before device creation"; }
        std::lock_guard lock(data.requestMutex);
        if (revision != data.revision) return;
        if (next && !next->Save(false, diagnostic)) next.reset();
        data.status.nativeSource = true;
        data.status.ready = next && !next->Package()->uploaded;
        data.status.message = next ? (data.status.ready ? "Native DX12 mesh ready" : "Uploading native DX12 DDS textures") : std::move(diagnostic);
        if (next)
        {
            if (next->Package()->skinning) next->Package()->skinGeneration = ++data.nextSkinGeneration;
            if (next->Package()->skinGeneration)
                LOG_INFO("ZZMI skin package: pid={} package={} revision={} ini={}", GetCurrentProcessId(),
                    next->Package()->skinGeneration, revision, data.selection.ini);
            if (next->HasKeys()) data.input.Reset(InputOwner::Of(sourceWindow));
            data.takesKeys.store(next->HasKeys()); data.mesh.store(next->Package());
            data.skinActive.store(!!next->Package()->skinning); data.session = std::move(next);
            data.needsFlush.store(true); data.enabled.store(data.status.ready);
        }
        if (packageRequested && (!data.session || data.status.ready)) LogPackageLoad(data);
    }
    catch (const std::exception& error)
    {
        std::lock_guard lock(data.requestMutex);
        if (revision != data.revision) return;
        data.needsFlush.store(false);
        data.skinActive.store(false);
        data.takesKeys.store(false); data.enabled.store(false); data.mesh.store({});
        data.status.ready = false; data.status.message = error.what();
        if (data.selection.enabled && !data.selection.ini.empty()) LogPackageLoad(data);
    }
}

OverlayResize::OverlayResize(IDXGISwapChain* chain) noexcept
{
    if (everRequested.load(std::memory_order_relaxed))
        result_ = Data().overlay.BeginResize(chain, lock_);
}

bool DrawOverlay(IDXGISwapChain* chain, ID3D12CommandQueue* queue, HWND window) noexcept
{
    if (!chain || !queue || !window || !requested.load(std::memory_order_relaxed)) return false;
    auto& data = Data();
    auto package = data.mesh.load();
    if (!package || !package->hasPresent || !data.enabled.load()) return false;
    CpuTiming::Scope timing(data.cpu, CpuStage::Overlay);
    // Claim the same session as scene playback and selection. Only the source
    // Present calls here. The physical FG and bridge Present paths never enter.
    std::lock_guard prepare(data.prepareMutex);
    std::string diagnostic;
    bool written = false;
    try
    {
        std::unique_lock selection(data.requestMutex);
        if (!data.session || data.session->Package() != package || data.mesh.load() != package ||
            data.attempted != data.revision || !data.enabled.load()) return false;
        const auto owner = InputOwner::Of(window);
        const auto last = package->lastMatchedSubmission.load(std::memory_order_relaxed);
        const bool visible = last && GetTickCount64() - last <= 400;
        gimi::NativePresentValues values;
        const auto fact = [&](gimi::NativeValue key, float value) {
            values.values[static_cast<unsigned>(key)] = value;
            values.known |= gimi::NativeValueBit(key);
        };
        fact(gimi::NativeValue::PackageVisible, visible ? 1.0f : 0.0f);
        fact(gimi::NativeValue::Time, static_cast<float>(GetTickCount64() % 600000) / 1000.0f);
        ComPtr<IDXGISwapChain3> target;
        ComPtr<ID3D12Device> device;
        auto* const session = data.session.get();
        if (visible)
        {
            DXGI_SWAP_CHAIN_DESC1 swap{};
            HWND source = nullptr;
            if (!owner.window || FAILED(chain->QueryInterface(IID_PPV_ARGS(&target))) ||
                FAILED(target->GetHwnd(&source)) || InputOwner::Of(source) != owner ||
                FAILED(target->GetDesc1(&swap)) || !swap.Width || !swap.Height ||
                FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || device.Get() != data.owner.Get())
                return false;
            fact(gimi::NativeValue::ResolutionWidth, static_cast<float>(swap.Width));
            fact(gimi::NativeValue::ResolutionHeight, static_cast<float>(swap.Height));
            RECT client{};
            POINT cursor{};
            const bool interactive = data.input.Focused(owner) && InputOwner::Of(GetForegroundWindow()) == owner &&
                GetClientRect(source, &client) && client.right > 0 && client.bottom > 0 &&
                GetCursorPos(&cursor) && ScreenToClient(source, &cursor);
            if (!interactive) session->Input({}, true);
            fact(gimi::NativeValue::CursorX, interactive ? static_cast<float>(cursor.x) / static_cast<float>(client.right) : -1.0f);
            fact(gimi::NativeValue::CursorY, interactive ? static_cast<float>(cursor.y) / static_cast<float>(client.bottom) : -1.0f);
        }
        struct Submit
        {
            OverlayRenderer& renderer;
            ID3D12Device* device;
            ID3D12CommandQueue* queue;
            IDXGISwapChain3* chain;
            const std::shared_ptr<const MeshPackage>& package;
            bool& written;
        } submit{data.overlay, device.Get(), queue, target.Get(), package, written};
        struct PrivateWork
        {
            const bool prior = std::exchange(loading, true);
            ~PrivateWork() { loading = prior; }
        } privateWork;
        const bool accepted = session->PresentOverlay(values, &submit, [](void* opaque, const gimi::BatchView& batch,
                                                                               const gimi::IniParameterImage& initial) {
            auto& args = *static_cast<Submit*>(opaque);
            const auto* const end = batch.actions + batch.count;
            if (std::none_of(batch.actions, end, [](const auto& item) { return item.op == gimi::ActionOp::BackbufferDraw; }))
                return true;
            args.written = args.renderer.Draw(args.device, args.queue, args.chain, args.package, batch, initial);
            return args.written;
        }, diagnostic);
        if (accepted && session->Refresh(diagnostic) && session->Save(false, diagnostic)) return written;
    }
    catch (const std::exception& error) { diagnostic = error.what(); }
    if (!diagnostic.empty() && diagnostic != data.overlayDiagnostic)
    {
        data.overlayDiagnostic = diagnostic;
        LOG_INFO("ZZMI overlay: {}", diagnostic);
    }
    return written;
}

void NoteBuffer(ID3D12Resource* resource, D3D12_HEAP_TYPE heap, bool placed) noexcept
{
    if (loading || !resource) return;
    try
    {
        const auto desc = resource->GetDesc();
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || !desc.Width) return;
        const auto address = resource->GetGPUVirtualAddress();
        if (!address || desc.Width > UINT64_MAX - address) return;
        ComPtr<ID3D12Device> device;
        if (FAILED(resource->GetDevice(IID_PPV_ARGS(&device)))) return;
        auto& data = Data();
        std::unique_lock lock(data.rangesMutex);
        if (Source::Get(resource, SourceId)) return;
        if (++data.inserts % 512 == 0)
        {
            data.ranges.Prune();
            std::erase_if(data.shapes, [](const auto& item) { return item.second.expired(); });
        }
        auto& shape = data.shapes[{device.Get(), IndexKey(desc, heap, 0, DXGI_FORMAT_UNKNOWN)}];
        auto peers = shape.lock();
        if (!peers) { peers = std::make_shared<std::atomic<unsigned>>(0u); shape = peers; }
        auto source = std::make_shared<BufferSource>(device.Get(), address, desc, heap, placed, peers);
        source->serial = data.inserts;
        if (Source::Put(resource, SourceId, source)) data.ranges.Insert(source);
    }
    catch (...) {}
}

Status Observe()
{
    auto& data = Data(); std::lock_guard lock(data.requestMutex);
    auto status = data.status; status.recorded = data.recorded.load(); status.materialMisses = data.materialMisses.load();
    status.posedDraws = data.posedDraws.load();
    status.submitted = data.retirement.submitted.load(); status.completed = data.retirement.completed.load();
    status.retirementSignals = data.retirement.signals.load();
    status.retainedEpochs = data.retirement.outstanding.load();
    return status;
}
CpuTimingReport ObserveCpuTiming() noexcept
{
    return requested.load(std::memory_order_relaxed) ? Data().cpu.Latest() : CpuTimingReport{};
}
}
