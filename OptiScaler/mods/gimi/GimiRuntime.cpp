#include "GimiRuntime.h"
#include <mods/gimi/GimiStreamPrewarm.h>
#include <mods/MiHostAvailability.h>
#include "GimiSelectionPlan.h"
#include "GimiPackageIndexRanges.h"
#include "GimiPackageShaderSkip.h"
#include <mods/zzmi/ZzmiDx12.h>
#include "GimiDxbcLinkage.h"
#include "MiGame.h"
#include "GimiCaptureRouting.h"
#include "GimiResourceCoverageGap.h"
#include "GimiTextureEvents.h"
#include "GimiIndexContent.h"
#include "GimiPhysicalTail.h"
#include "GimiUserState.h"
#include <menu/input/input_system.h>
#include <Logger.h>
#include <runtime/HookCpuTiming.h>
#include "GimiFormatText.h"
#include "GimiDx11Parameters.h"
#include "GimiDx11FrameTiming.h"
#include <runtime/PipelineTiming.h>
#include "GimiBufferCompute.h"
#include "GimiShaderSource.h"
#include "GimiVertexLayoutReads.h"
#include "GimiPipelineDiagnostics.h"
#include "GimiBufferResizePolicy.h"
#include "GimiShaderTools.h"
#include "GimiRasterObservers.h"
#include <mods/MiWorkLane.h>
#include <runtime/ModuleLifetime.h>
#include <d3d11_4.h>
#include <d3d11on12.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <Windows.h>
#include <shellscalingapi.h>
#include <chrono>
#include <cmath>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#pragma comment(lib, "Shcore.lib") // documented OS API, no runtime loader or second core

namespace gimi::runtime
{
namespace
{
using Microsoft::WRL::ComPtr;
constexpr std::size_t WindowCapacity = 512, PendingWindows = 128;
constexpr std::size_t FirstIndexWindowByteLimit = 512 * 1024, FirstIndexWindowFrameBytes = 1024 * 1024;
constexpr unsigned FirstIndexWindowFrameLimit = 4;
constexpr unsigned FirstIndexedPipelineFrameLimit = 2;
constexpr UINT VertexRefreshByteLimit = 2 * 1024 * 1024, VertexRefreshFrameBytes = 4 * 1024 * 1024;
constexpr unsigned VertexRefreshFrameLimit = 4;
constexpr std::size_t Flights = 16, RetiredCapacity = 8;
constexpr std::size_t CpuBudget = 128u * 1024u * 1024u;
constexpr std::size_t PackageStreamBudget = 256u * 1024u * 1024u;
std::atomic_bool enabled{false}, captureRetained{false}, presentNeeded{false}, mapCaptureLive{false};
std::atomic_bool grantRequested{false}, grantApplied{false};
std::atomic<std::uint64_t> nextId{1}, contractRevision{0};
std::atomic_bool streamCaptureLive{false};
std::atomic_bool dispatchCaptureLive{false};
CaptureRouting captureRouting;
std::array<TextureRouteMaps, CaptureRouting::Capacity> textureRouteMaps;

CaptureRoute DeviceEvent(ID3D11Device* device) noexcept
{
    return captureRouting.Device(reinterpret_cast<std::uintptr_t>(device));
}
CaptureRoute ContextEvent(ID3D11DeviceContext* context) noexcept
{
    if (!context) return {};
    if (const auto route = captureRouting.Context(reinterpret_cast<std::uintptr_t>(context))) return route;
    // Exact immediate-context events need no COM query. A different context
    // may still write this device's captured resources or replay opaque work.
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    return DeviceEvent(device.Get());
}

// XXMI-Libs 065dc746: static Globals construction records steady-clock
// microseconds; TIME is updated at native non-TEST RunFrameActions PRE and
// remains that same frame value through the original return/POST. Never reset
// this origin on MOD enable/reload, and do not substitute process-creation UTC.
std::int64_t NativeTicks() noexcept
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
const std::int64_t nativeLaunchTicks = NativeTicks();
constexpr auto NativeTime = NativeValueBit(NativeValue::Time);
constexpr auto RelativeCursorValues = NativeValueBit(NativeValue::CursorX) | NativeValueBit(NativeValue::CursorY);
constexpr auto NativeWindowValues = static_cast<std::uint16_t>(NativeValueBit(NativeValue::WindowWidth) |
    NativeValueBit(NativeValue::WindowHeight) | NativeValueBit(NativeValue::EffectiveDpi) | RelativeCursorValues);
constexpr auto NativeRenderTargetValues = static_cast<std::uint16_t>(NativeValueBit(NativeValue::RenderTargetWidth) |
    NativeValueBit(NativeValue::RenderTargetHeight));
constexpr auto NativeResolutionValues = static_cast<std::uint16_t>(NativeValueBit(NativeValue::ResolutionWidth) |
    NativeValueBit(NativeValue::ResolutionHeight));
constexpr auto NativePhaseValues = static_cast<std::uint16_t>(NativeWindowValues | NativeRenderTargetValues |
    NativeResolutionValues);
constexpr std::uint16_t NativeCursorValues = NativeValueBit(NativeValue::CursorWindowX) |
    NativeValueBit(NativeValue::CursorWindowY) | NativeValueBit(NativeValue::CursorHotspotX) |
    NativeValueBit(NativeValue::CursorHotspotY) | NativeValueBit(NativeValue::CursorShowing);
void NativeFact(NativePresentValues& out, NativeValue value, float number) noexcept
{
    out.values[static_cast<unsigned>(value)] = number; out.known |= NativeValueBit(value);
}
bool WindowIdentity(HWND window, DWORD owner) noexcept
{
    DWORD process = 0;
    return window && owner && IsWindow(window) &&
        GetWindowThreadProcessId(window, &process) == owner && process == GetCurrentProcessId();
}
struct InputRoot
{
    HWND window = nullptr;
    DWORD thread = 0;
    bool operator==(const InputRoot&) const = default;
};
InputRoot FindInputRoot(HWND window) noexcept
{
    DWORD process = 0;
    if (!window || !GetWindowThreadProcessId(window, &process) || process != GetCurrentProcessId()) return {};
    const auto root = GetAncestor(window, GA_ROOT);
    const auto thread = GetWindowThreadProcessId(root, &process);
    return thread && process == GetCurrentProcessId() ? InputRoot{root, thread} : InputRoot{};
}
bool NativeWindowIdentity(IDXGISwapChain* chain, HWND& window, DWORD& owner) noexcept
{
    DXGI_SWAP_CHAIN_DESC desc{};
    if (!chain || FAILED(chain->GetDesc(&desc)) || !desc.OutputWindow) return false;
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(desc.OutputWindow, &process);
    if (process != GetCurrentProcessId() || !WindowIdentity(desc.OutputWindow, thread)) return false;
    window = desc.OutputWindow; owner = thread; return true;
}
void SampleNativeWindow(HWND window, DWORD owner, std::uint16_t required, NativePresentValues& out) noexcept
{
    if (!(required & NativeWindowValues) || !WindowIdentity(window, owner)) return;
    constexpr auto dimensions = NativeValueBit(NativeValue::WindowWidth) | NativeValueBit(NativeValue::WindowHeight);
    if (required & (dimensions | RelativeCursorValues))
    {
        // Preserve the calling thread's real client-coordinate DPI context.
        // M12 exposes successful client samples, including small/zero sizes, so
        // the original INI's WINDOW -> RT -> RES -> variable branches decide.
        // Do not apply XXMI's separate heuristic RES/RT/config substitution here.
        RECT client{};
        if (GetClientRect(window, &client) && !client.left && !client.top && client.right >= 0 && client.bottom >= 0)
        {
            if (required & NativeValueBit(NativeValue::WindowWidth))
                NativeFact(out, NativeValue::WindowWidth, static_cast<float>(client.right));
            if (required & NativeValueBit(NativeValue::WindowHeight))
                NativeFact(out, NativeValue::WindowHeight, static_cast<float>(client.bottom));
            if ((required & RelativeCursorValues) && client.right > 0 && client.bottom > 0)
            {
                POINT position{};
                if (GetCursorPos(&position) && ScreenToClient(window, &position))
                {
                    NativeFact(out, NativeValue::CursorX, static_cast<float>(position.x) / client.right);
                    NativeFact(out, NativeValue::CursorY, static_cast<float>(position.y) / client.bottom);
                }
            }
        }
    }
    if (required & NativeValueBit(NativeValue::EffectiveDpi))
    {
        const auto dpi = [&]() noexcept -> UINT {
            const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
            if (!monitor) return 0;
            // Same successful API path as fixed util.cpp:get_effective_dpi,
            // without a loader, process-awareness change or synthetic 96 DPI.
            const auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
            if (!previous) return 0;
            UINT x = 0, y = 0;
            const HRESULT queried = GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y);
            const auto restored = SetThreadDpiAwarenessContext(previous); // restore on query failure too
            return restored && SUCCEEDED(queried) && x >= 96 && y ? x : 0;
        }();
        if (dpi) NativeFact(out, NativeValue::EffectiveDpi, static_cast<float>(dpi));
    }
    // A failed DPI query does not erase a real client sample, or vice versa.
    if (!WindowIdentity(window, owner)) out.known &= static_cast<std::uint16_t>(~NativeWindowValues);
}
void SampleNativeRenderTarget(ID3D11DeviceContext* context, ID3D11Device* device,
                              std::uint16_t required, NativePresentValues& out) noexcept
{
    if (!(required & NativeRenderTargetValues) || !context || !device) return;
    ComPtr<ID3D11RenderTargetView> view;
    context->OMGetRenderTargets(1, view.GetAddressOf(), nullptr); // authentic OM slot 0, not the backbuffer
    D3D11_RENDER_TARGET_VIEW_DESC viewDesc{};
    if (view) view->GetDesc(&viewDesc);
    // XXMI CommandListState starts at -1; ProcessParamRTSize leaves it there
    // for known-null OM or non-TEXTURE2D/MS views. This explicit absence can
    // reach the INI's RES branch. Failed resource/device queries stay UNKNOWN.
    if (!view || (viewDesc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D &&
                  viewDesc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2DMS))
    {
        NativeFact(out, NativeValue::RenderTargetWidth, -1.0f);
        NativeFact(out, NativeValue::RenderTargetHeight, -1.0f);
        return;
    }
    ComPtr<ID3D11Resource> resource; view->GetResource(resource.GetAddressOf());
    ComPtr<ID3D11Texture2D> texture;
    if (!resource || FAILED(resource.As(&texture)) || !texture) return;
    ComPtr<ID3D11Device> actualDevice; texture->GetDevice(actualDevice.GetAddressOf());
    if (actualDevice.Get() != device) return;
    D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
    if (!desc.Width || !desc.Height || desc.ArraySize != 1 || !desc.MipLevels) return;
    if (viewDesc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D)
    {
        if (desc.SampleDesc.Count != 1 || viewDesc.Texture2D.MipSlice >= desc.MipLevels) return;
    }
    else if (desc.SampleDesc.Count <= 1 || desc.MipLevels != 1) return;
    // Fixed XXMI CommandList.cpp:3078-3079 returns RESOURCE base dimensions.
    // A nonzero view mip must not shrink these operands; MSAA is not a scale.
    NativeFact(out, NativeValue::RenderTargetWidth, static_cast<float>(desc.Width));
    NativeFact(out, NativeValue::RenderTargetHeight, static_cast<float>(desc.Height));
}
void SampleNativeResolution(IDXGISwapChain* chain, ID3D11Device* device,
                            std::uint16_t required, NativePresentValues& out) noexcept
{
    if (!(required & NativeResolutionValues) || !chain || !device) return;
    // Same chain as the real native call. Its current buffer resolves automatic
    // (zero) creation/ResizeBuffers arguments and cannot borrow another chain's
    // capture-wide last size. No content read; release the temporary COM
    // reference before interpreting/submitting or entering native Present.
    ComPtr<ID3D11Texture2D> buffer;
    if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf()))) || !buffer) return;
    ComPtr<ID3D11Device> actualDevice; buffer->GetDevice(actualDevice.GetAddressOf());
    if (actualDevice.Get() != device) return;
    D3D11_TEXTURE2D_DESC desc{}; buffer->GetDesc(&desc);
    if (!desc.Width || !desc.Height) return;
    NativeFact(out, NativeValue::ResolutionWidth, static_cast<float>(desc.Width));
    NativeFact(out, NativeValue::ResolutionHeight, static_cast<float>(desc.Height));
}

std::uint64_t Ids(std::uint64_t count = 1)
{
    count = (std::max)(count, std::uint64_t(1));
    auto id = nextId.load(std::memory_order_relaxed);
    for (unsigned attempt = 0; attempt < 64; ++attempt)
    {
        if (!id || count >= UINT64_MAX - id) throw std::overflow_error("GIMI lease domain exhausted");
        if (nextId.compare_exchange_weak(id, id + count, std::memory_order_relaxed)) return id;
    }
    throw std::runtime_error("GIMI creation identity contention");
}
Game CurrentGame() noexcept
{
    // Executable identity only, evaluated outside any draw. No routing by DLL
    // name, active feature label or a stale launcher selection.
    static const Game result = [] {
        wchar_t path[32768]{}; const auto n = GetModuleFileNameW(nullptr, path, 32768);
        if (!n || n >= 32768) return Game::Unknown;
        const auto* name = wcsrchr(path, L'\\'); name = name ? name + 1 : path;
        return GameFromExecutable(name);
    }();
    return result;
}
bool Same(Binding a, Binding b) noexcept
{
    return a.object == b.object && a.view == b.view && a.generation == b.generation &&
        a.stride == b.stride && a.offset == b.offset && a.format == b.format && a.byteSize == b.byteSize;
}
std::size_t Bucket(std::uint64_t v, std::size_t capacity) noexcept
{
    v ^= v >> 33; v *= 0xff51afd7ed558ccdULL; v ^= v >> 33;
    return static_cast<std::size_t>(v) & (capacity - 1);
}
template<class T> std::uint64_t Pointer(T* p) noexcept { return reinterpret_cast<std::uintptr_t>(p); }

// Dedicated GIMI CPU authority: no Genshin payload/lease/hash authorizes it.
// All storage is reserved at creation, bounded independently of IA snapshots.
constexpr std::size_t ConstantCpuBudget = 8u * 1024u * 1024u;
constexpr UINT ConstantByteLimit = 65536;
std::atomic<unsigned> constantMapCount{0};
struct alignas(16) ConstantBlock { std::array<std::uint8_t, 16> data; };
struct ConstantContent
{
    std::vector<ConstantBlock> bytes, staging;
    std::atomic_bool writeMissed{false};
    std::uint64_t revision = 1, published = 0, generation = 0;
    std::uint64_t mapRevision = 0, mapContract = 0, mapSequence = 0;
    DWORD mapThread = 0;
    ID3D11DeviceContext* context = nullptr; // retained by Capture
    UINT begin = 0, end = 0;
    bool pending = false;
    std::uint8_t* Data() noexcept { return reinterpret_cast<std::uint8_t*>(bytes.data()); }
    std::uint8_t* Staging() noexcept { return reinterpret_cast<std::uint8_t*>(staging.data()); }
    void Revoke() noexcept
    {
        begin = end = 0; published = mapRevision = mapContract = 0; mapThread = 0; pending = false;
        if (revision != UINT64_MAX) ++revision;
        writeMissed.store(false, std::memory_order_release);
    }
};
// SEH is isolated from C++ owners. Bad CPU input never publishes partial bytes.
bool CopyConstantCpu(void* destination, const void* source, std::size_t bytes) noexcept
{
    if (!destination || !source || !bytes || bytes > ConstantByteLimit) return false;
    __try { std::memcpy(destination, source, bytes); return true; }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
struct GameCaptureBudget
{
    std::atomic_size_t indexBytes{0}, constantBytes{0}, packageStreamBytes{0};
    std::atomic_uint shaderGapTraces{0};
    bool TraceShaderGap() noexcept
    {
        auto used = shaderGapTraces.load(std::memory_order_relaxed);
        while (used < 16)
            if (shaderGapTraces.compare_exchange_weak(used, used + 1, std::memory_order_relaxed)) return true;
        return false;
    }
    TextureEventEpoch textureEpoch, apmiSourceEpoch;
};
struct GameCaptureCharge
{
    std::shared_ptr<GameCaptureBudget> budget;
    std::size_t indexBytes = 0, constantBytes = 0, packageStreamBytes = 0;
    static bool Reserve(std::atomic_size_t& used, std::size_t limit, std::size_t bytes, std::size_t& charge) noexcept
    {
        auto current = used.load(std::memory_order_relaxed);
        while (current <= limit && bytes <= limit - current)
        {
            if (used.compare_exchange_weak(current, current + bytes, std::memory_order_relaxed))
            { charge = bytes; return true; }
        }
        return false;
    }
    ~GameCaptureCharge()
    {
        if (!budget) return;
        if (indexBytes) budget->indexBytes.fetch_sub(indexBytes, std::memory_order_relaxed);
        if (constantBytes) budget->constantBytes.fetch_sub(constantBytes, std::memory_order_relaxed);
        if (packageStreamBytes) budget->packageStreamBytes.fetch_sub(packageStreamBytes, std::memory_order_relaxed);
    }
};
struct PackageStreamAllocation
{
    GameCaptureCharge charge;
    Dx11PackageStream stream;
};
struct ApmiCopyAllocation
{
    GameCaptureCharge charge;
    Dx11ApmiCopyTarget target;
    UINT bytes = 0;
};
// Dynamic buffer readers are single-subresource GPU inputs. Keep their real Map
// interval independent of the optional CPU shadow and interpreter mutex.
struct DynamicBufferMap
{
    enum State : std::uint64_t { Unknown, Ready, MappingUnknown, MappingReady, StateMask = 3 };
    std::atomic_uint64_t value{Unknown};
    void Init(bool ready) noexcept { value.store(ready ? Ready : Unknown, std::memory_order_relaxed); }
    std::uint64_t Load() const noexcept { return value.load(std::memory_order_acquire); }
    bool Mapped() const noexcept { return (Load() & MappingUnknown) != 0; }
    bool Readable() const noexcept { return (Load() & StateMask) == Ready; }
    std::uint64_t Sequence() const noexcept { return Load() >> 2; }
    bool Begin() noexcept
    {
        auto old = Load();
        if ((old & MappingUnknown) || old >= UINT64_MAX - 5) return false;
        const auto next = (old & ~StateMask) + 4 + ((old & Ready) ? MappingReady : MappingUnknown);
        return value.compare_exchange_strong(old, next, std::memory_order_acq_rel);
    }
    bool Finish(bool unmapped) noexcept
    {
        auto old = Load();
        if (!(old & MappingUnknown)) return false;
        const auto next = (old & ~StateMask) | ((unmapped || (old & Ready)) ? Ready : Unknown);
        return value.compare_exchange_strong(old, next, std::memory_order_acq_rel);
    }
};
bool PureConstantBuffer(const D3D11_BUFFER_DESC& desc) noexcept
{
    if (desc.BindFlags != D3D11_BIND_CONSTANT_BUFFER || desc.MiscFlags ||
        desc.StructureByteStride || !desc.ByteWidth || desc.ByteWidth % 16) return false;
    if (desc.Usage == D3D11_USAGE_DYNAMIC) return desc.CPUAccessFlags == D3D11_CPU_ACCESS_WRITE;
    return (desc.Usage == D3D11_USAGE_IMMUTABLE || desc.Usage == D3D11_USAGE_DEFAULT) && !desc.CPUAccessFlags;
}
struct ApmiSourceWrites
{
    TextureEventEpoch revision;
    static bool Eligible(Game game, const D3D11_BUFFER_DESC& desc) noexcept
    {
        if (game != Game::AzurPromilia || desc.Usage != D3D11_USAGE_DEFAULT || desc.CPUAccessFlags ||
            desc.BindFlags != (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS) ||
            !desc.ByteWidth || desc.ByteWidth % 4 || desc.ByteWidth > gimi::ApmiCopyByteLimit) return false;
        return (desc.MiscFlags == D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS && !desc.StructureByteStride) ||
            (desc.MiscFlags == D3D11_RESOURCE_MISC_BUFFER_STRUCTURED && desc.StructureByteStride &&
             !(desc.ByteWidth % desc.StructureByteStride));
    }
    bool Record(TextureEventEpoch& drawEpoch) noexcept { return revision.Advance() && drawEpoch.Advance(); }
    static bool Created(Game game, const D3D11_BUFFER_DESC& requested, ID3D11Buffer& buffer) noexcept
    {
        if (Eligible(game, requested)) return true;
        if (requested.MiscFlags != D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS || !requested.StructureByteStride) return false;
        auto normalized = requested;
        normalized.StructureByteStride = 0;
        if (!Eligible(game, normalized)) return false;
        D3D11_BUFFER_DESC actual{};
        buffer.GetDesc(&actual);
        return actual.ByteWidth == normalized.ByteWidth && actual.Usage == normalized.Usage && actual.BindFlags == normalized.BindFlags &&
            actual.CPUAccessFlags == normalized.CPUAccessFlags && actual.MiscFlags == normalized.MiscFlags && !actual.StructureByteStride;
    }
};
struct GameResource final : Dx11GameLease
{
    GameCaptureCharge charge; // destroyed after its CPU payload
    bool buffer = false;
    IdentityRecord record;
    ApmiSourceWrites apmiSource;
    std::vector<std::uint8_t> indexBytes; // only index window preparation needs the creation payload
    std::unique_ptr<ConstantContent> constant;
    FirstResourceCoverageGap firstCoverageGap;
    std::atomic_bool dispatchGapReported{false}, dispatchWriteMissed{false};
    std::atomic_bool streamTextureValid{false};
    std::uint32_t streamTextureDataHash = 0;
    TextureEvents textureEvents;
    bool CoverageUnknown() const noexcept { return firstCoverageGap.Read().reason != CaptureLoss::None; }
    bool UsesDynamicMap() const noexcept
    {
        return dynamicConstant || (buffer && vertexReadOnly && !capturedInput && !gpuBuffer &&
            bufferDesc.Usage == D3D11_USAGE_DYNAMIC && bufferDesc.CPUAccessFlags == D3D11_CPU_ACCESS_WRITE);
    }
    bool Mapped() const noexcept
    { return UsesDynamicMap() ? dynamicMap.Mapped() : textureEvents.Enabled() ? textureEvents.Read().Mapped() : mapped; }
    bool Unavailable() const noexcept { return Mapped() || CoverageUnknown(); }
    bool CpuWitnessCurrent() const noexcept
    {
        return constant && !constant->writeMissed.load(std::memory_order_acquire) &&
            (!dynamicConstant || constant->mapSequence == dynamicMap.Sequence());
    }
    // A creation-time CPU identity, immutable storage OR write-observed
    // DEFAULT input. Revoked on write/map (also on writable IB UAV binding),
    // never rehashed in draw.
    bool capturedInput = false;
    const char* initialContent = "not-texture"; // creation evidence, never promotes later writes
    bool gpuBuffer = false, gpuOrdered = false, soCursorKnown = false;
    bool DispatchVertexBuffer() const noexcept
    {
        constexpr UINT required = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_UNORDERED_ACCESS;
        return gpuBuffer && (bufferDesc.BindFlags & required) == required &&
            !(bufferDesc.BindFlags & ~(required | D3D11_BIND_SHADER_RESOURCE));
    }
    std::uint64_t soGap = UINT64_MAX;
    unsigned soRouteSlot = 0;
    bool StreamProofCurrent() const noexcept { return soGap == captureRouting.StreamGapEpoch(soRouteSlot); }
    std::uint64_t soCursorUpper = 0, gpuRevision = 1;
    std::uint64_t soSequenceBegin = 0, soWriteBegin = 0, soWriteEnd = 0;
    struct DispatchWrite
    {
        std::uint64_t session = 0, revision = 0, frame = 0;
        UINT bytes = 0, stride = 0;
        bool isolated = false;
        std::array<std::uint64_t, 2> meshInputs{};
    };
    DispatchWrite dispatchWrite;
    bool HasDispatchWrite(std::uint64_t session, std::uint64_t frame) const noexcept
    {
        return !Unavailable() && !dispatchWriteMissed.load(std::memory_order_acquire) &&
            dispatchWrite.bytes && frame && dispatchWrite.session == session &&
            dispatchWrite.revision == gpuRevision && dispatchWrite.frame == frame;
    }
    void PublishDispatchWrite(std::uint64_t session, std::uint64_t frame, UINT bytes, UINT stride, bool isolated,
                              std::array<std::uint64_t, 2> meshInputs) noexcept
    {
        dispatchWrite = {session, gpuRevision, frame, bytes, stride, isolated, meshInputs};
        dispatchWriteMissed.store(false, std::memory_order_release);
    }
    std::shared_ptr<const Dx11PackageStream> dispatchStream;
    bool dispatchSampled = false;
    std::uint64_t packageProducerSession = 0;
    std::shared_ptr<const Dx11PackageStream> packageStream;
    struct MeshWriter
    {
        std::uint64_t session = 0, revision = 0, frame = 0, draw = 0, begin = 0, end = 0;
        Id rule = InvalidId;
        Dx11PackagePoseKey pose;
        bool Covers(std::uint64_t expectedSession, std::uint64_t expectedRevision,
                    UINT first, UINT last) const noexcept
        { return session == expectedSession && revision == expectedRevision && first >= begin && last <= end; }
    } meshWriter;
    gimi::PhysicalPackageTail physicalTail;
    struct MeshAttempt
    {
        std::uint64_t session = 0, frame = 0, draw = 0;
        Id rule = InvalidId;
        std::string_view stage;
    } meshAttempt;
    struct NativeStreamWrite
    {
        std::uint64_t revision = 0, shader = 0;
        UINT count = 0, instances = 0;
        bool bounded = false;
        const char* api = nullptr;
    } nativeStreamWrite;
    void PublishStreamWrite(std::uint64_t upper) noexcept
    {
        soWriteBegin = soSequenceBegin;
        soWriteEnd = soCursorUpper = upper;
    }
    D3D11_BUFFER_DESC originalBufferDesc{};
    std::uint64_t resizePublication = 0;
    BufferResizeRule resize;
    bool vertexReadOnly = false, mapped = false;
    bool boundConstant = false, dynamicConstant = false;
    DynamicBufferMap dynamicMap;
    D3D11_BUFFER_DESC bufferDesc{};
    D3D11_TEXTURE2D_DESC textureDesc{};
    std::uint64_t readObject = 0, readGeneration = 0;
};
struct GameView final : Dx11GameLease
{
    std::shared_ptr<GameResource> resource;
    std::uint64_t id = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool streamFullTexture = false;
};
// Private data belongs to the D3D object and holds only metadata. The tag
// cannot keep the object alive or take the interpreter lock during Release.
constexpr GUID ResourceTag = {0xf6a60001,0x080e,0x46ed,{0x99,0xa6,0xd1,0x2f,0xca,0xbe,0x05,0x37}};
constexpr GUID ViewTag = {0xf6a60002,0x080e,0x46ed,{0x99,0xa6,0xd1,0x2f,0xca,0xbe,0x05,0x37}};
constexpr GUID LayoutTag = {0xf6a60003,0x080e,0x46ed,{0x99,0xa6,0xd1,0x2f,0xca,0xbe,0x05,0x37}};
constexpr GUID ShaderTag = {0xf6a60004,0x080e,0x46ed,{0x99,0xa6,0xd1,0x2f,0xca,0xbe,0x05,0x37}};
template<class T> class GameTag final : public IUnknown
{
    std::atomic<ULONG> refs{1};
public:
    const std::shared_ptr<T> metadata;
    explicit GameTag(std::shared_ptr<T> data) noexcept : metadata(std::move(data)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != __uuidof(IUnknown)) return E_NOINTERFACE;
        *out = static_cast<IUnknown*>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto count = --refs;
        if (!count) delete this;
        return count;
    }
};
template<class T> std::shared_ptr<T> FindGameTag(ID3D11DeviceChild* child, REFGUID key) noexcept
{
    ComPtr<IUnknown> tag;
    UINT size = sizeof(IUnknown*);
    if (!child || FAILED(child->GetPrivateData(key, &size, tag.GetAddressOf())) || size != sizeof(IUnknown*) || !tag) return {};
    return static_cast<GameTag<T>*>(tag.Get())->metadata;
}
template<class T> bool AttachGameTag(ID3D11DeviceChild* child, REFGUID key, const std::shared_ptr<T>& data)
{
    ComPtr<IUnknown> tag;
    tag.Attach(new GameTag<T>(data));
    return SUCCEEDED(child->SetPrivateDataInterface(key, tag.Get()));
}
std::shared_ptr<GameResource> FindGameResource(ID3D11Resource* resource, std::uint64_t generation) noexcept
{
    auto owner = FindGameTag<GameResource>(resource, ResourceTag);
    return owner && owner->readGeneration == generation ? std::move(owner) : nullptr;
}
std::shared_ptr<GameView> FindGameView(ID3D11ShaderResourceView* view, std::uint64_t generation) noexcept
{
    auto owner = FindGameTag<GameView>(view, ViewTag);
    return owner && owner->resource->readGeneration == generation ? std::move(owner) : nullptr;
}
CaptureRoute ResourceEvent(ID3D11DeviceContext* context, ID3D11Resource* resource,
                           std::shared_ptr<GameResource>* exact = nullptr) noexcept
{
    if (!CaptureEnabled() || !mapCaptureLive.load(std::memory_order_acquire) || !resource) return {};
    auto owner = FindGameTag<GameResource>(resource, ResourceTag);
    if (!owner || (!owner->buffer && !owner->textureEvents.Enabled() && !owner->capturedInput && !owner->vertexReadOnly &&
        !owner->streamTextureValid.load(std::memory_order_acquire))) return {};
    const auto route = ContextEvent(context);
    if (!route || route.generation != owner->readGeneration) return {};
    if (exact) *exact = std::move(owner);
    return route;
}
void MissedResourceEvent(CaptureRoute route, GameResource& resource, ID3D11DeviceContext* context,
                          CaptureLoss contention, CaptureLoss ownership, ResourceEventOp operation = ResourceEventOp::None,
                          std::int16_t uavSlot = -1, std::uint64_t shaderHash = 0) noexcept
{
    if (!captureRouting.Current(route)) return;
    if (!resource.buffer) resource.streamTextureValid.store(false, std::memory_order_release);
    if (!captureRouting.ImmediateOwner(route, Pointer(context), GetCurrentThreadId()))
    { captureRouting.Lose(route, ownership); return; }
    if (contention == CaptureLoss::WriteContention && resource.buffer && resource.vertexReadOnly && !resource.capturedInput &&
        resource.bufferDesc.Usage == D3D11_USAGE_DEFAULT && PureConstantBuffer(resource.bufferDesc))
    {
        if (resource.constant) resource.constant->writeMissed.store(true, std::memory_order_release);
        if (captureRouting.BoundImmediateThread(route) == GetCurrentThreadId()) captureRouting.NoteConstantOnlyGap(route, contention);
        else captureRouting.NoteResourceGap(route, contention);
        return;
    }
    const bool refreshable = contention == CaptureLoss::WriteContention && resource.DispatchVertexBuffer();
    if (refreshable) resource.dispatchWriteMissed.store(true, std::memory_order_release);
    const bool firstGap = refreshable ? !resource.dispatchGapReported.exchange(true, std::memory_order_acq_rel) :
        resource.firstCoverageGap.Record({contention, operation, uavSlot});
    if (refreshable && captureRouting.BoundImmediateThread(route) == GetCurrentThreadId())
        captureRouting.NoteConstantOnlyGap(route, contention);
    else
        captureRouting.NoteResourceGap(route, contention);
    if (firstGap && resource.buffer && (resource.bufferDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) &&
        resource.charge.budget && resource.charge.budget->TraceShaderGap())
        LOG_INFO("MI shader buffer write gap: pid={} capture={} object={} usage={} bind={:X} bytes={} reason={} refreshable={} operation={} uavSlot={} cs={:016X}",
            GetCurrentProcessId(), route.generation, resource.readObject, unsigned(resource.bufferDesc.Usage),
            resource.bufferDesc.BindFlags, resource.bufferDesc.ByteWidth, CaptureLossName(contention), refreshable,
            ResourceEventName(operation), uavSlot, shaderHash);
    else if (firstGap && !resource.buffer && CurrentGame() == Game::StarRail)
        LOG_WARN("MI sampled texture coverage lost: pid={} capture={} object={} context={:X} thread={} usage={} bind={:X} format={} mips={} reason={} detail=legacy-lane",
            GetCurrentProcessId(), route.generation, resource.readObject, Pointer(context), GetCurrentThreadId(),
            unsigned(resource.textureDesc.Usage), resource.textureDesc.BindFlags, unsigned(resource.textureDesc.Format),
            resource.textureDesc.MipLevels, CaptureLossName(contention));
}
constexpr GUID OutputTextureTag = {0xf6a60005,0x080e,0x46ed,{0x99,0xa6,0xd1,0x2f,0xca,0xbe,0x05,0x37}};
constexpr GUID OutputViewTag = {0xf6a60006,0x080e,0x46ed,{0x99,0xa6,0xd1,0x2f,0xca,0xbe,0x05,0x37}};
struct OutputView;
struct OutputViewState
{
    std::weak_ptr<OutputView> lease;
    ResourceIdentity identity;
    Binding binding;
    OutputViewMetadata descriptor;
    DescriptorMatches matches;
};
struct OutputView final : Dx11GameLease
{
    std::shared_ptr<OutputViewState> state;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    static Dx11OutputBinding Describe(const std::shared_ptr<const OutputView>& view) noexcept
    {
        return {view, view->rtv.Get(), view->dsv.Get(), view->texture.Get(),
                view->state->binding, view->state->identity, view->state->descriptor};
    }
};
struct OutputFailure
{
    const char* reason = nullptr;
    Binding binding;
    D3D11_TEXTURE2D_DESC texture{};
    OutputViewMetadata view;
    Id alias = InvalidId;
};
std::shared_ptr<OutputViewState> FindOutputViewState(ID3D11View* view, std::uint64_t generation) noexcept
{
    auto state = FindGameTag<OutputViewState>(view, OutputViewTag);
    return state && state->binding.generation == generation ? std::move(state) : nullptr;
}
std::shared_ptr<OutputView> RetainOutputView(ID3D11Device* device, std::uint64_t generation,
                                            const ComPtr<ID3D11RenderTargetView>& rtv,
                                            const ComPtr<ID3D11DepthStencilView>& dsv, OutputFailure& failure) noexcept
{
    ID3D11View* native = dsv ? static_cast<ID3D11View*>(dsv.Get()) : rtv.Get();
    if (!native || (rtv && dsv)) return {};
    ComPtr<ID3D11Device> owner;
    native->GetDevice(&owner);
    failure.reason = "output-view-device";
    if (owner.Get() != device) return {};
    auto state = FindOutputViewState(native, generation);
    if (state)
        if (auto retained = state->lease.lock()) return retained;

    ComPtr<ID3D11Resource> resource;
    native->GetResource(&resource);
    if (!resource) return {};
    ComPtr<ID3D11Texture2D> texture;
    failure.reason = "output-view-not-texture2d";
    if (FAILED(resource.As(&texture)) || !texture) return {};
    owner.Reset(); texture->GetDevice(&owner);
    if (owner.Get() != device) { failure.reason = "output-texture-device"; return {}; }
    try
    {
        if (!state)
        {
            auto& actual = failure.texture;
            auto& descriptor = failure.view;
            texture->GetDesc(&actual);
            failure.reason = "output-view-description";
            if (dsv)
            {
                D3D11_DEPTH_STENCIL_VIEW_DESC desc{}; dsv->GetDesc(&desc);
                if (!DescribeOutputView(actual, desc, descriptor)) return {};
            }
            else
            {
                D3D11_RENDER_TARGET_VIEW_DESC desc{}; rtv->GetDesc(&desc);
                if (!DescribeOutputView(actual, desc, descriptor)) return {};
            }
            failure.reason = "output-view-private-data";
            auto identity = FindGameTag<IdentityRecord>(texture.Get(), OutputTextureTag);
            if (!identity || identity->Snapshot().deviceGeneration != generation)
            {
                identity = std::make_shared<IdentityRecord>();
                if (!identity->CreateTexture2DDescriptor(Ids(), generation, actual) ||
                    !AttachGameTag(texture.Get(), OutputTextureTag, identity)) return {};
            }
            state = std::make_shared<OutputViewState>();
            state->identity = identity->Snapshot();
            state->descriptor = descriptor;
            state->descriptor.view = state->descriptor.generation = Ids();
            state->binding.object = state->identity.object;
            state->binding.view = state->descriptor.view;
            state->binding.generation = generation;
            state->binding.format = state->descriptor.format;
            if (!AttachGameTag(native, OutputViewTag, state)) return {};
        }
        auto lease = std::make_shared<OutputView>();
        lease->state = state;
        lease->texture = std::move(texture);
        lease->rtv = rtv; lease->dsv = dsv;
        state->lease = lease;
        return lease;
    }
    catch (...) { failure.reason = "output-view-allocation"; return {}; }
}
ResourceIdentity GameIdentity(const GameResource& game) noexcept
{
    if (game.CoverageUnknown()) return {};
    if (game.textureEvents.Enabled())
    {
        const auto events = game.textureEvents.Read();
        if (events.Mapped()) return {};
        if (const auto revision = events.Revision())
        {
            auto updated = game.record;
            updated.OpaqueWrite();
            auto identity = updated.Snapshot();
            identity.contentGeneration += revision - 1;
            return identity;
        }
    }
    auto out = game.record.Snapshot();
    if (const auto revision = game.apmiSource.revision.Read())
    {
        if (game.Mapped()) return {};
        out.contentGeneration = revision;
        out.hashKnown = out.contentKnown = out.gpuOrdered = false;
        out.upstreamHash = out.dataHash = 0;
        return out;
    }
    if (game.gpuBuffer)
    {
        out.buffer = game.bufferDesc;
        out.gpuOrdered = game.gpuOrdered && game.StreamProofCurrent() && !game.mapped &&
            !(game.bufferDesc.BindFlags & D3D11_BIND_UNORDERED_ACCESS);
        out.contentKnown = false; out.contentGeneration = game.gpuRevision;
    }
    return out;
}
struct Shader
{
    ShaderIdentity identity;
    bool plain = false, iniParameterSlotUnused = false;
    bool readsInstanceId = false;
    ShaderModel model = ShaderModel::Unknown; // authentic creation reflection only
    ShaderSourceResult sourceReceipt;
    std::size_t sourceBytecodeSize = 0;
    const char* vertexInputFailure = "unreflected";
    Dx11VertexInputs inputs;
    dxbc::PixelBindings pixelInputs;
    const char* pixelInputFailure = "unreflected";
    bool creationLinkage = false;
    HRESULT reflectResult = E_UNEXPECTED, descResult = E_UNEXPECTED;
    UINT reflectedVersion = 0, interfaceSlots = 0;
    std::uint64_t computeOutputs = 0;
    UINT computeConstant0Bytes = 0;
    Dx11StreamOutputContract stream;
};
struct DispatchPacket;
std::uint64_t OriginalShaderHash(const void* bytes, SIZE_T size) noexcept
{
    const auto* data = static_cast<const std::uint8_t*>(bytes);
    std::uint64_t hash = 0;
    for (SIZE_T index = 0; index < size; ++index) hash = (hash * 1099511628211ULL) ^ data[index];
    return hash;
}
std::shared_ptr<const Shader> FindGameShader(ID3D11DeviceChild* shader, std::uint64_t generation) noexcept
{
    auto owner = FindGameTag<const Shader>(shader, ShaderTag);
    return owner && owner->identity.generation == generation ? std::move(owner) : nullptr;
}

struct Layout
{
    using VertexRegister = VertexLayoutRegister;
    std::uint64_t id = 0, generation = 0;
    std::vector<LayoutElement> elements;
    std::vector<VertexRegister> registers;
    std::uint32_t slots = 0;
    const char* failure = nullptr;
    mutable std::uint64_t lastVertexShader = 0;
    mutable std::uint32_t lastReadSlots = 0;
};
std::shared_ptr<const Layout> FindGameLayout(ID3D11InputLayout* layout, std::uint64_t generation) noexcept
{
    auto owner = FindGameTag<const Layout>(layout, LayoutTag);
    return owner && owner->generation == generation ? std::move(owner) : nullptr;
}
void CaptureLayoutRegisters(Layout& layout, const void* bytes, SIZE_T size)
{
    if (!bytes || !size || layout.failure) return;
    ComPtr<ID3D11ShaderReflection> reflection;
    D3D11_SHADER_DESC desc{};
    if (FAILED(D3DReflect(bytes, size, IID_PPV_ARGS(&reflection))) || !reflection || FAILED(reflection->GetDesc(&desc)) ||
        D3D11_SHVER_GET_TYPE(desc.Version) != D3D11_SHVER_VERTEX_SHADER ||
        desc.InputParameters > D3D11_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT) return;
    std::vector<Layout::VertexRegister> registers(layout.elements.size());
    for (UINT index = 0; index < desc.InputParameters; ++index)
    {
        D3D11_SIGNATURE_PARAMETER_DESC input{};
        if (FAILED(reflection->GetInputParameterDesc(index, &input)) || !input.SemanticName) return;
        if (input.SystemValueType != D3D_NAME_UNDEFINED) continue;
        for (std::size_t element = 0; element < layout.elements.size(); ++element)
        {
            const auto& declared = layout.elements[element];
            if (declared.semanticIndex == input.SemanticIndex && !_stricmp(declared.semantic.c_str(), input.SemanticName))
                registers[element] = {input.Register, input.ComponentType, input.Mask};
        }
    }
    layout.registers = std::move(registers);
}

VertexLayoutReads ResolveLayoutReads(const Layout& layout, const Shader* shader) noexcept
{
    const auto signature = shader && shader->sourceReceipt.source && !layout.failure ?
        shader->sourceReceipt.source->Signature() : ShaderSignatureView{};
    return ResolveVertexLayoutReads(layout.elements, layout.registers, signature.inputs);
}

std::uint32_t ReadVertexSlots(const Layout& layout, const Shader* shader) noexcept
{
    if (!shader || !shader->sourceReceipt.source || layout.failure || layout.registers.size() != layout.elements.size())
        return layout.slots;
    if (layout.lastVertexShader == shader->identity.object) return layout.lastReadSlots;
    layout.lastReadSlots = ResolveLayoutReads(layout, shader).slots;
    layout.lastVertexShader = shader->identity.object;
    return layout.lastReadSlots;
}

struct PackageDrawInputs
{
    std::uint32_t vertexSlots;
    const Shader* vertex;
    const Shader* pixel;
    bool indexed;

    bool Uses(Target target) const noexcept
    {
        switch (target.kind)
        {
        case TargetKind::IndexBuffer:
            return indexed && target.index == 0;
        case TargetKind::VertexBuffer:
            return target.index < GimiVertexSlots && (vertexSlots & (1u << target.index));
        case TargetKind::VertexTexture:
            return vertex && vertex->inputs.qualified && target.index < vertex->inputs.resources.size() &&
                vertex->inputs.resources[target.index].kind != Dx11VertexReadKind::None;
        case TargetKind::PixelTexture:
            return pixel && pixel->pixelInputs.qualified && pixel->pixelInputs.DeclaresResource(target.index);
        default:
            return false;
        }
    }
    static bool UsesInput(const void* scope, Target target) noexcept
    { return static_cast<const PackageDrawInputs*>(scope)->Uses(target); }
};
struct Capture
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11DeviceContext1> rangeContext;
    std::uint64_t generation = 0, invalidation = 1, vertexReadRevision = 1;
    unsigned routeSlot = 0;
    CaptureSource firstSource = CaptureSource::DeviceAdoption;
    bool coverage = false, creations = false, exhausted = false, opaque = false;
    std::uint64_t creationAttempt = 0;
    std::uint64_t creationPresentAttempt = 0;
    LONG creationResult = NO_ERROR;
    bool creationPolicyPublished = false;
    HookServices hooks;
    std::shared_ptr<GameCaptureBudget> gameBudget = std::make_shared<GameCaptureBudget>();
    std::vector<BufferResizeRule> resizeRules; // Present-only publication
    std::uint64_t resizeRevision = 0, streamRevision = 1, streamBindingGap = 0;
    bool streamCoverage = false;
    bool physicalTailWriteCoverage = false, physicalTailWriteCoverageLost = false;
    std::array<std::shared_ptr<GameResource>, D3D11_SO_BUFFER_SLOT_COUNT> streamTargets{};
    std::array<ComPtr<ID3D11Buffer>, D3D11_SO_BUFFER_SLOT_COUNT> streamBuffers{};
    std::array<UINT, D3D11_SO_BUFFER_SLOT_COUNT> streamOffsets{};
    const char* stopReason = nullptr;
    bool stopReported = false;
    void Stop(const char* reason) noexcept
    {
        if (exhausted) return;
        exhausted = true; stopReason = reason;
    }
    void ReportStop()
    {
        if (!exhausted || stopReported) return;
        stopReported = true;
        LOG_WARN("MI capture stopped: pid={} generation={} reason={} indexBytes={} constantBytes={} shaderBytes={}",
            GetCurrentProcessId(), generation, stopReason,
            gameBudget->indexBytes.load(), gameBudget->constantBytes.load(), RetainedShaderSourceBytes());
    }
};
// Process-lifetime map owner, independent of active Session/Capture. Once a
// pointer is returned to the app, config-off/reset cannot release its storage
// or suppress the matching original writeback. Fixed lookup, no resource scan.
struct ConstantMap
{
    std::weak_ptr<Capture> capture; // map retains only its exact resource/context, not the whole registry
    std::shared_ptr<GameResource> resource;
    ComPtr<ID3D11Resource> mappedResource;
    ComPtr<ID3D11DeviceContext> context;
    void* driver = nullptr;
    const void* cpu = nullptr;
    std::uint64_t revision = 0, contract = 0;
    DWORD thread = 0;
    bool writeback = false;
};
struct ConstantMaps
{
    std::mutex mutex;
    std::array<ConstantMap, 32> slots{};
};
ConstantMaps& ConstantMapStore() { static auto* maps = new ConstantMaps; return *maps; }
struct PipelineKey
{
    std::uint64_t layout = 0, vs = 0, ps = 0;
    std::array<std::uint32_t, GimiVertexSlots> strides{};
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    std::uint64_t gs = 0;
    std::uint32_t replacementOnlySlots = 0;
    bool apmiIndexedLayout = false;
    ApmiInheritedColor inheritedColor;
    bool operator==(const PipelineKey&) const noexcept = default;
};
struct PipelineKeyHash
{
    std::size_t operator()(const PipelineKey& key) const noexcept
    {
        std::size_t hash = 0;
        const auto mix = [&](std::size_t part) {
            hash ^= part + std::size_t{0x9e3779b97f4a7c15ull} + (hash << 6) + (hash >> 2);
        };
        mix(key.layout);
        mix(key.vs);
        mix(key.ps);
        mix(key.gs);
        mix(key.topology);
        mix((std::size_t(key.replacementOnlySlots) << 1) | std::size_t(key.apmiIndexedLayout));
        mix((std::size_t(key.inheritedColor.offset) << 2) | std::size_t(key.inheritedColor.source));
        for (const auto stride : key.strides) mix(stride);
        return hash;
    }
};
enum class PipelineUse : std::uint8_t { CameraProbe, Observer, Replacement, StreamProducer };
struct Pipeline final : Dx11PipelineOwner
{
    ComPtr<ID3D11DeviceContext1> rangeContext;
    std::shared_ptr<const LayoutContract> contract;
    std::unique_ptr<DrawCache> cache;
    QualifiedLayout qualified;
    ShaderEntryLink vertexEntry, pixelEntry;
    std::shared_ptr<const Dx11PixelReplacement> pixelReplacement;
    std::shared_ptr<const Dx11VertexReplacement> vertexReplacement;
    std::array<ProgramInvocation, GimiCachedMatches> programs{};
    std::uint32_t programCount = 0; // VS roots, then PS roots; POST same order
    bool reportedSelectedSubmission = false;
    std::uint32_t reportedConstantSlots = 0;
};
struct PipelineCache
{
    // Keep exact pipeline contracts spacious enough for multi-character scenes
    // with shadow/outline/main passes without thrashing on eviction.
    static constexpr std::size_t Capacity = 1024;
    static constexpr std::uint32_t MatchSlots = 16;
    struct Entry
    {
        std::shared_ptr<Pipeline> pipeline; // null is a prepared refusal
        std::uint64_t lastUse = 0;
        PipelineUse use = PipelineUse::Observer;
        PipelineFailureStage failure = PipelineFailureStage::Contract;
    };
    std::unordered_map<PipelineKey, Entry, PipelineKeyHash> entries;
    std::uint64_t replacements = 0, refusals = 0;

    Entry* Find(const PipelineKey& key, PipelineUse use, std::uint64_t draw) noexcept
    {
        const auto found = entries.find(key);
        if (found == entries.end()) return nullptr;
        auto& entry = found->second;
        entry.use = (std::max)(entry.use, use);
        entry.lastUse = draw;
        return &entry;
    }

    // Only Present can allocate or evict. A late observation cannot evict a
    // selected consumer, and a consumer cannot evict its stream producer.
    bool MakeRoom(PipelineUse use, bool forRefusal) noexcept
    {
        if (entries.size() < Capacity) return true;
        auto oldest = entries.end();
        const auto rank = [](const Entry& entry) {
            // A refusal must not displace a usable contract of the same rank.
            return std::pair{entry.use, bool(entry.pipeline)};
        };
        for (auto it = entries.begin(); it != entries.end(); ++it)
        {
            const auto current = rank(it->second);
            if (current > std::pair{use, !forRefusal}) continue;
            if (oldest == entries.end() || current < rank(oldest->second) ||
                (current == rank(oldest->second) && it->second.lastUse < oldest->second.lastUse)) oldest = it;
        }
        if (oldest == entries.end()) return false;
        if (oldest->second.pipeline) ++replacements;
        // Submitted packets retain their own pipeline lease.
        entries.erase(oldest);
        return true;
    }

    bool CanPrepare(PipelineUse use) const noexcept
    {
        return entries.size() < Capacity || std::any_of(entries.begin(), entries.end(),
            [use](const auto& pair) { return pair.second.use <= use; });
    }

    void Publish(const PipelineKey& key, std::shared_ptr<Pipeline> pipeline, PipelineUse use, std::uint64_t draw,
                 PipelineFailureStage failure = PipelineFailureStage::Contract)
    {
        if (!pipeline) ++refusals;
        if (MakeRoom(use, !pipeline)) entries.emplace(key, Entry{std::move(pipeline), draw, use, failure});
    }
};
struct Witness
{
    PipelineKey key;
    std::shared_ptr<const Layout> layout;
    std::shared_ptr<const Shader> vs, ps, gs;
    ComPtr<ID3D11VertexShader> originalVertex;
    ComPtr<ID3D11PixelShader> originalPixel;
    PipelineUse use = PipelineUse::Observer;
};
// Requests live only in their originating session. Keep FIFO order within
// each priority so an early recurring draw cannot starve later passes.
struct PipelineRequests
{
    std::array<Witness, 64> items{};
    size_t count = 0;
    bool Add(Witness request)
    {
        for (size_t i = 0; i < count; ++i)
            if (items[i].key == request.key)
            {
                items[i].use = (std::max)(items[i].use, request.use);
                return false;
            }
        if (count == items.size())
        {
            auto last = std::min_element(items.rbegin(), items.rend(),
                [](const Witness& a, const Witness& b) { return a.use < b.use; });
            if (last->use >= request.use) return false;
            Remove(static_cast<size_t>(last.base() - items.begin() - 1));
        }
        items[count++] = std::move(request);
        return true;
    }
    Witness Remove(size_t index)
    {
        auto request = std::move(items[index]);
        for (size_t next = index + 1; next < count; ++next)
            items[next - 1] = std::move(items[next]);
        items[--count] = {};
        return request;
    }
    Witness Take()
    {
        const auto first = std::max_element(items.begin(), items.begin() + count,
            [](const Witness& a, const Witness& b) { return a.use < b.use; });
        return Remove(static_cast<size_t>(first - items.begin()));
    }
};
struct WindowJob
{
    bool valid = false;
    ResourceIdentity identity;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    UINT offset = 0, first = 0, count = 0;
};
bool SameWindow(const WindowJob& a, const WindowJob& b) noexcept
{
    return a.valid && b.valid && a.identity.object == b.identity.object &&
        a.identity.contentGeneration == b.identity.contentGeneration &&
        a.format == b.format && a.offset == b.offset && a.first == b.first && a.count == b.count;
}
std::size_t WindowBucket(const WindowJob& job) noexcept
{
    return Bucket(job.identity.object ^ (std::uint64_t(job.first) << 20) ^ job.count ^
                  job.offset ^ job.format, WindowCapacity);
}
struct Session;
struct SelectionLoad;
struct InputInbox
{
    struct Packet { OptiInput::KeyboardFrame frame; bool accepting; };
    std::mutex mutex;
    std::array<Packet, 64> packets{};
    std::array<Packet, 64> draining{};
    std::atomic_uint64_t epoch{0};
    InputRoot owner;
    DWORD consumerThread = 0;
    std::uint64_t contract = 0;
    unsigned count = 0, rejected = 0;
    bool gap = false;

    void Bind(InputRoot next, DWORD thread) noexcept
    {
        std::lock_guard lock(mutex);
        owner = next; consumerThread = thread; count = rejected = 0; contract = 0; gap = false;
        epoch.fetch_add(1, std::memory_order_release);
    }
    bool Publish(const OptiInput::KeyboardFrame& frame, InputRoot from, bool accepting,
                 std::uint64_t sampledEpoch, std::uint64_t revision) noexcept
    {
        std::lock_guard lock(mutex);
        if (!revision || revision != contractRevision.load(std::memory_order_acquire) ||
            sampledEpoch != epoch.load(std::memory_order_relaxed)) return false;
        if (from != owner) { ++rejected; return false; }
        if (contract != revision) { count = 0; gap = false; contract = revision; }
        if (count == packets.size()) { count = 0; gap = true; ++rejected; }
        packets[count++] = {frame, accepting};
        return !consumerThread || consumerThread == frame.thread;
    }
};
struct State
{
    std::mutex requestMutex, ownerMutex;
    std::mutex grantMutex;
    Selection requestedMesh;
    mi::textures::Selection requestedTextures;
    InputInbox inputInbox;
    PresentSources presentSources;
    IDXGISwapChain* resizingPresentSource = nullptr; // protected by ownerMutex
    Selection selection;
    std::uint64_t revision = 1, attempted = 0, loaded = 0; // requested, processed, applied
    mi::WorkLane prepareLane;
    std::shared_ptr<mi::WorkLane::Task<SelectionLoad>> preparing;
    std::uint64_t preparingRevision = 0;
    std::uint64_t nativePresentTicket = 0; // one serial interpreter; owner lock never spans the original
    RasterReturnReceipt observedRaster;
    std::shared_ptr<Capture> capture;
    std::array<std::shared_ptr<Capture>, CaptureRouting::Capacity> candidates{};
    bool captureConfirmed = false;
    std::shared_ptr<Session> active;
    std::array<std::shared_ptr<Session>, RetiredCapacity> retired{};
    Observation observation;
    void Message(const char* text) noexcept { std::snprintf(observation.message, sizeof(observation.message), "%s", text); }
    void DiagnosticMessage(const std::vector<Diagnostic>& diagnostics)
    {
        if (diagnostics.empty()) { Message("Unsupported: component preparation failed"); return; }
        const auto& d = diagnostics.front(); const auto file = PathUtf8(d.source.file);
        std::snprintf(observation.message, sizeof(observation.message), "%s:%u: %s", file.c_str(), d.source.line, d.message.c_str());
    }
};
State& Store()
{
    // Intentional process-lifetime owner. On DLL shutdown/no future Present,
    // unresolved/quarantined GPU references are NOT released on CPU teardown.
    // Normal completed batches do release below after an authentic fence value.
    static State* state = new State;
    return *state;
}

CaptureRoute RouteOf(const Capture& capture) noexcept
{ return {Pointer(capture.device.Get()), Pointer(capture.context.Get()), capture.generation, capture.routeSlot}; }
std::shared_ptr<Capture> Captured(State& state, CaptureRoute event) noexcept
{
    if (!captureRouting.Current(event)) return {};
    if (state.capture && state.capture->generation == event.generation) return state.capture;
    const auto& candidate = state.candidates[event.slot];
    return candidate && candidate->generation == event.generation ? candidate : nullptr;
}
HashPolicy TextureHashPolicy(const State& state, const Capture& capture) noexcept
{
    const auto size = state.presentSources.SizeFor(capture.device.Get(), capture.context.Get());
    HashPolicy policy;
    policy.resolutionKnown = size.Known();
    policy.screenWidth = size.width;
    policy.screenHeight = size.height;
    return policy;
}
void RefreshCaptureFlags(State& state) noexcept
{
    bool maps = false, streams = false;
    const auto observe = [&](const std::shared_ptr<Capture>& capture) {
        if (!capture) return;
        maps |= capture->coverage;
        for (const auto& target : capture->streamTargets) streams |= static_cast<bool>(target);
    };
    observe(state.capture);
    for (const auto& candidate : state.candidates) observe(candidate);
    mapCaptureLive.store(CaptureEnabled() && maps, std::memory_order_release);
    streamCaptureLive.store(Enabled() && streams, std::memory_order_release);
}

struct DispatchPacket
{
    static constexpr UINT PoseInputSlot = 20;
    static constexpr UINT PoseInputCount = 3;
    struct Scratch
    {
        ComPtr<ID3D11Buffer> buffer;
        ComPtr<ID3D11UnorderedAccessView> view;
        UINT bytes = 0, stride = 0;
    };
    struct Call
    {
        const BufferComputeShader* shader = nullptr;
        std::array<ID3D11ShaderResourceView*, PoseInputCount> inputs{};
        ID3D11UnorderedAccessView* output = nullptr;
        GameResource* target = nullptr;
        ComPtr<ID3D11Buffer> destination;
        std::shared_ptr<const Scratch> scratch;
        std::shared_ptr<const Dx11PackageStream> isolated;
        std::array<std::uint64_t, 2> meshInputs{};
        UINT slot = 0, stride = 0, bytes = 0, parameters = 0;
        UINT x = 0, y = 0, z = 0;
    };
    std::shared_ptr<const BufferComputeLibrary> library;
    std::shared_ptr<const Dx11StaticResources> statics;
    std::shared_ptr<Dx11ParameterPages> pages;
    ComPtr<ID3D11ComputeShader> original;
    ComPtr<ID3D11Buffer> constants;
    std::array<ComPtr<ID3D11ShaderResourceView>, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputs;
    std::array<ComPtr<ID3D11UnorderedAccessView>, D3D11_1_UAV_SLOT_COUNT> outputs;
    std::array<std::shared_ptr<GameResource>, D3D11_1_UAV_SLOT_COUNT> targets;
    std::array<Binding, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputBindings{};
    std::array<bool, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputCaptured{};
    std::array<Binding, D3D11_PS_CS_UAV_REGISTER_COUNT> outputBindings{};
    std::vector<Call> calls;
    std::unique_ptr<Dx11ApmiDispatch> apmi;
    std::vector<std::shared_ptr<ApmiCopyAllocation>> apmiCopyOwners;
    std::uint64_t originalWrites = 0;
    UINT outputCount = D3D11_PS_CS_UAV_REGISTER_COUNT;
};

std::shared_ptr<const Dx11PackageStream> AllocatePackageVertexBuffer(Capture& capture, UINT bytes, UINT producerBind = 0) noexcept
{
    const auto& budget = capture.gameBudget;
    if (!bytes) return {};
    std::shared_ptr<PackageStreamAllocation> allocation;
    try { allocation = std::make_shared<PackageStreamAllocation>(); }
    catch (...) { return {}; }
    allocation->charge.budget = budget;
    if (!GameCaptureCharge::Reserve(budget->packageStreamBytes, PackageStreamBudget, bytes, allocation->charge.packageStreamBytes)) return {};
    const D3D11_BUFFER_DESC desc{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER | producerBind, 0, 0, 0};
    auto* stream = &allocation->stream;
    if (FAILED(capture.device->CreateBuffer(&desc, nullptr, &stream->buffer)) || !stream->buffer) return {};
    stream->byteWidth = bytes;
    return {std::move(allocation), stream};
}

struct LoadReport
{
    char message[768]{};
    PipelineFailureStage pipelineStage = PipelineFailureStage::Contract;
    std::string stateFile, hostRoot;
    void Message(const char* text) noexcept { std::snprintf(message, sizeof(message), "%s", text); }
    void DiagnosticMessage(const std::vector<Diagnostic>& diagnostics)
    {
        if (diagnostics.empty()) { Message("Unsupported: component preparation failed"); return; }
        const auto& d = diagnostics.front();
        std::snprintf(message, sizeof(message), "%s:%u: %s", PathUtf8(d.source.file).c_str(), d.source.line, d.message.c_str());
    }
};

struct Session final : Dx11ResourceProvider, Dx11DrawOwner, Dx11ApmiDrawSource
{
    State& root;
    std::shared_ptr<Capture> capture;
    std::shared_ptr<const Plan> plan;
    BufferDescriptorTable bufferDescriptors;
    bool preparingPipeline = false;
    RasterObservers observers;
    PackageShaderSkip shaderSkip;
    std::uint64_t observedContract = 0;
    std::shared_ptr<const ShaderRegexLibrary> shaderTools;
    std::shared_ptr<const FormatTextLibrary> formatText;
    std::shared_ptr<Dx11BufferCompute> buffers;
    std::shared_ptr<const BufferComputeLibrary> dispatchShaders;
    std::shared_ptr<const BufferComputeLibrary> apmiShaders;
    std::shared_ptr<const Dx11ParameterFlights> parameterFlights;
    std::vector<bool> apmiDispatchPrograms;
    std::shared_ptr<const CaptureRouting::ApmiDispatchRules> apmiDispatchRules;
    CaptureRouting::ApmiDispatchWindow apmiDispatchWindow;
    using ApmiProducer = CaptureRouting::ApmiProducer;
    struct ApmiSnapshot
    {
        Binding binding;
        std::shared_ptr<const Dx11ApmiCopyTarget> target;
        ApmiProducer producer;
        bool morph = false;
    };
    using ApmiCoverage = CaptureRouting::ApmiCoverage<ApmiBoneMask>;
    static constexpr std::size_t MaxRetiredApmiSnapshots = 64;
    std::vector<ApmiSnapshot> apmiSnapshots;
    std::vector<std::shared_ptr<ApmiCopyAllocation>> retiredApmiSnapshots;
    std::vector<ApmiCoverage> apmiCoverage;
    std::vector<Id> apmiMorphResources;
    static constexpr unsigned ApmiVertexInitialSlotsPerAlias = 2;
    static constexpr unsigned ApmiVertexSlotsPerAlias = 24;
    std::uint64_t firstApmiVertex = 0;
    std::vector<Id> apmiVertexOffsets;
    std::vector<Dx11RetainedBinding> apmiVertexSlots;
    struct ApmiBodyStorage
    {
        struct Slot
        {
            Dx11ApmiMaterialSnapshot::Storage storage;
            std::shared_ptr<Dx11ApmiMaterialSnapshot> packet;
        };
        std::array<Slot, Flights + 1> slots;
        std::shared_ptr<const Dx11ApmiMaterialSnapshot> published;
        std::uint64_t resourceGap = 0;
    };
    std::unique_ptr<ApmiBodyStorage[]> apmiBodyStorage;
    const char* dispatchFailure = nullptr;
    struct ApmiPrepareRefusal
    {
        std::uint64_t shader = 0;
        Id program = InvalidId;
        std::uint32_t command = 0;
        ExecutionError error = ExecutionError::None;
        Target target;
        bool operator==(const ApmiPrepareRefusal&) const noexcept = default;
    };
    std::array<ApmiPrepareRefusal, 16> apmiPrepareRefusals{};
    std::vector<bool> reportedApmiMaps;
    struct DispatchPoseRefusal
    {
        std::uint64_t shader = 0, count = 0;
        Id compute = InvalidId;
        std::string_view reason;
    };
    std::array<DispatchPoseRefusal, 24> dispatchPoseRefusals{};
    std::vector<std::shared_ptr<const DispatchPacket::Scratch>> dispatchScratch;
    UINT dispatchScratchBytes = 0;
    std::shared_ptr<const NativeTextShaderLibrary> textRender;
    std::shared_ptr<const Dx11StaticResources> statics;
    std::unique_ptr<CommandState> commands;
    PersistentState userState;
    std::int64_t lastStateSaveAttempt = 0;
    bool stateSaveBlocked = false;
    std::uint64_t lastStateSaveRevision = 0;
    struct InputPacket { OptiInput::KeyboardFrame frame; bool accepting = false; };
    std::array<InputPacket, 64> inputPackets{};
    std::uint32_t inputHead = 0, inputCount = 0;
    bool inputGap = false;
    std::uint64_t lastInputGeneration = 0;
    InputRoot inputOwner;
    std::weak_ptr<const NativePresentSource> inputSource;
    bool primeKeyEdges = true, rootInputDisabled = false, rootTogglePrevious = false;
    std::unique_ptr<Dx11Executor> executor;
    std::unique_ptr<NativeComputeExecutor> compute;
    Id selected = InvalidId; // first component for diagnostics; single shader eligibility
    std::vector<std::uint8_t> selectionPrograms; // immutable Load-owned callback admission
    std::vector<std::string> selectionLabels; // source locations formatted only at Load
    struct SelectedOverride
    {
        const OverrideSpec* spec = nullptr; // immutable plan-owned metadata
        std::uint32_t ingress = 0;
    };
    // Plan order keeps requirements in the interpreter's canonical order.
    // Each ingress captures its original binding once per physical invocation.
    std::array<SelectedOverride, MaxComponentSelections> selectedOverrides{};
    std::array<Target, MaxOverrideRequirements> ingresses{};
    std::uint32_t selectedCount = 0, ingressCount = 0;
    PackageIndexRanges apmiIndexRanges;
    std::vector<ProgramInvocation> presentPrograms; // immutable, real global roots
    PresentValueRequirements presentValues{}; // all branches, per PHYSICAL native phase
    float drawFrameTime = 0; // not available until this Session's real native PRE
    bool drawFrameTimeKnown = false;
    // Numeric diagnostics only, under the existing owner lock. No draw logging,
    // extra resource getter, content readback, hash or retained GPU owner.
    struct AdmissionDiagnostics
    {
        std::uint64_t probes = 0, nulls = 0, hashes = 0, misses = 0, candidates = 0, pipelineMissing = 0;
        std::uint64_t rangeMisses = 0, shaderPairs = 0, packageLayoutGets = 0, packageVsSrvGets = 0, packagePsSrvGets = 0;
        std::uint64_t apmiFrameUnavailable = 0;
        ApmiCopyCreateCalls preSnapshotCreates;
        // untracked view/resource, unavailable, missing content, unknown hash, identity
        std::array<std::uint64_t, 6> failures{};
        std::uint64_t rejectedCreationHits = 0;
        std::uint32_t lastRejectedCreationHit = 0;
        std::uint64_t presents = 0;
        bool reported = false, capturedInput = false, reportedStop = false;
        const char* initialContent = "none";
        unsigned lastFailure = 0;
        std::uint32_t expectedHash = 0, lastMissHash = 0;
        ResourceIdentity lastIdentity;
        D3D11_TEXTURE2D_DESC lastTexture{};
    };
    mutable AdmissionDiagnostics admission;
    enum class IndexAdmission : unsigned
    {
        Null, Untagged, OldGeneration, InvalidIdentity, Retention, InvalidBinding, NoHash, Miss, Hit, Count
    };
    struct IndexAdmissionDiagnostics
    {
        std::array<std::uint64_t, static_cast<unsigned>(IndexAdmission::Count)> counts{};
        D3D11_BUFFER_DESC desc{};
        D3D11_BUFFER_DESC firstUntagged{};
        std::uint64_t ownerGeneration = 0;
        std::uint32_t first = 0, count = 0, expected = 0, actual = 0, offset = 0;
        unsigned format = 0;
        IndexAdmission last = IndexAdmission::Count;
        bool contentKnown = false, reported = false;
        const char* creation = "none";
    };
    mutable IndexAdmissionDiagnostics indexAdmission;
    struct DrawFailureSampler
    {
        struct Key
        {
            Id rule, program;
            UINT command;
            Phase phase;
            Target target;
            std::string_view reason;
            bool consumed;
            bool operator==(const Key&) const noexcept = default;
        };
        std::array<Key, 8> keys{};
        std::size_t used = 0;
        std::uint64_t window = UINT64_MAX, suppressed = 0;
        bool Admit(const Key& key) noexcept
        {
            const auto now = GetTickCount64() / 2000;
            if (window != now) { window = now; used = 0; }
            if (used == keys.size() || std::find(keys.begin(), keys.begin() + used, key) != keys.begin() + used)
            { ++suppressed; return false; }
            keys[used++] = key; return true;
        }
    } bindingFailures, meshReadFailures;
    struct SelectedRasterDiagnostics
    {
        std::uint64_t candidates = 0, submitted = 0, pipelineMiss = 0, pipelineRefused = 0, executorRefused = 0;
        unsigned lastError = 0, lastPrepare = 0;
        std::uint64_t lastVs = 0, lastPs = 0;
    } selectedRaster;
    unsigned loggedRasterRejections = 0;
    enum class StreamAdmission : unsigned
    {
        NoCandidate, StageContract, MissingPipelineIdentity, InputContract, VertexBinding,
        PipelinePending, PipelineRefused, NoCommands, PacketBusy, Execute, Submitted,
        Count
    };
    std::array<std::uint64_t, static_cast<unsigned>(StreamAdmission::Count)> streamAdmission{};
    bool reportedInstancedStream = false;
    struct MeshDiagnostics
    {
        struct Segment
        {
            Id program = InvalidId;
            UINT command = 0;
            Phase phase = Phase::Pre;
            std::array<std::uint32_t, 6> streamSamples{};
        };
        std::array<Segment, 8> segments{};
        std::uint32_t samples = 0;
        std::uint64_t matched = 0, submitted = 0, skipped = 0, busy = 0, pipelineMiss = 0, refused = 0, meshDraws = 0;
        std::uint64_t vertexBindingMiss = 0, indexBindingMiss = 0, indexWindowMiss = 0;
        std::uint64_t nativeJournalArmed = 0, nativeSnapshotOriginals = 0;
        PipelineDrawFailures pipelineFailures;
        Dx11ExecutionError failure = Dx11ExecutionError::None;
    };
    std::vector<MeshDiagnostics> meshSamples;
    bool pendingPipelineDrawFailures = false;
    struct MeshPositionVersion
    {
        std::uint64_t object = 0, revision = 0, frame = 0;
        bool operator==(const MeshPositionVersion&) const noexcept = default;
    };
    struct MeshPoseHistory
    {
        Id rule = InvalidId;
        Dx11PackagePoseKey pose;
        MeshPositionVersion pending, presented;
    };
    std::array<MeshPoseHistory, 512> meshPoses{};
    bool meshPositionPending = false;
    Id meshRule = InvalidId;
    std::uint64_t meshFrame = 0, previousPresentedMeshFrame = 0;
    std::uint64_t vertexRefreshFrame = 0;
    UINT vertexRefreshBytes = 0;
    unsigned vertexRefreshCount = 0;
    Dx11FrameTiming srmiTiming;
    struct SrmiRenderPassKey
    {
        Id rule = InvalidId;
        UINT firstIndex = 0;
        std::uint64_t pixelShader = 0;
        DXGI_FORMAT targetFormat = DXGI_FORMAT_UNKNOWN;
        bool operator==(const SrmiRenderPassKey&) const noexcept = default;
    };
    std::array<SrmiRenderPassKey, 24> srmiColorPasses{};
    UINT srmiColorTraces = 0, srmiDepthTraces = 0, srmiFallbackTraces = 0;
    UINT physicalTailAcceptTraces = 0, physicalTailRejectTraces = 0;
    std::uint64_t srmiTracedColorDraw = 0;
    std::weak_ptr<const NativePresentSource> meshSource;
    bool meshPresentOpen = false;
    mutable Binding previousDispatchVertex;
    mutable std::uint64_t dispatchHistoryPrimary = 0;
    bool FirstMeshSample(Id rule, unsigned bit) noexcept
    {
        if (rule >= meshSamples.size()) return false;
        const auto mask = 1u << bit;
        auto& samples = meshSamples[rule].samples;
        const auto previous = samples;
        samples |= mask;
        return !(previous & mask);
    }
    std::array<const char*, 8> reportedVertexBounds{};
    mutable const char* vertexReaderRefusal = nullptr;
    mutable std::uint64_t vertexReaderObject = 0;
    bool presentCompute = false; // typed native tapes; CPU-only phases need no GPU reservation
    bool nativeCapacityDeferred = false;
    bool shaderSelection = false, packageSelection = false;
    bool localMeshPackage = false, hasPackageRasterShaders = false;
    bool MeshExecutionReady() const noexcept
    {
        return localMeshPackage || (grantApplied.load(std::memory_order_acquire) && gimi::IsMiAuthorized());
    }
    std::uint64_t generation = 0, consumer = 0, invocation = 0, signal = 0, aliasEpoch = 0;
    DWORD thread = 0;
    bool accepting = true, quarantined = false;
    bool captureLossReported = false;
    ComPtr<ID3D11Fence> fence;
    ComPtr<ID3D11DeviceContext4> submit;
    enum class PacketState { Empty, Reserved, Unsealed, Fenced, Quarantine };
    struct Packet
    {
        std::shared_ptr<const Dx11ExecutionLease> lease;
        std::shared_ptr<NativeComputePacket> compute;
        ComPtr<IDXGISwapChain> presentBufferSource;
        std::shared_ptr<Dx11BufferCompute> bufferRead; // failed store copy, real fence/quarantine retention
        std::shared_ptr<DispatchPacket> dispatch;
        std::array<std::shared_ptr<DispatchPacket>, 4> apmiDispatches{};
        unsigned apmiDispatchCount = 0;
        PacketState state = PacketState::Empty;
        std::uint64_t ticket = 0, fenceValue = 0;
        std::uint32_t validatedAliases = 0, committedAliases = 0;
        bool rasterBatch = false, extendedRasterBatch = false;
        std::size_t rasterPinStart = 0;
    };
    std::array<Packet, Flights> packets{};
    std::array<Dx11RasterOwners, Flights> rasterOwners{};
    std::vector<Dx11RetainedBinding> aliases;
    std::vector<Binding> aliasScratch;
    std::vector<std::uint64_t> aliasStamp;
    PipelineCache pipelines;
    PipelineRequests pipelineRequests;
    std::array<std::uint64_t, 256> cameraPixelMisses{};
    struct StreamVertexEntry
    {
        std::uint64_t shader = 0;
        PreparedVertexShader prepared;
        std::uint64_t lastUse = 0;
    };
    std::array<StreamVertexEntry, 16> streamVertices{};
    std::uint64_t streamPrepareFrame = 0;
    unsigned streamPrepareCount = 0;
    std::uint64_t firstIndexedPipelineFrame = 0;
    unsigned firstIndexedPipelineCount = 0;
    std::array<OverrideRequirement, MaxOverrideRequirements> observerRequirements{};
    unsigned observerRequirementCount = 0;
    Id observerRequiredRoot = InvalidId;
    std::array<Target, RasterObservers::TargetCapacity> observerReadTargets{};
    unsigned observerReadCount = 0;
    struct WindowEntry { WindowJob key; IndexWindow window; };
    mutable std::array<WindowJob, PendingWindows> jobs{};
    mutable std::array<std::weak_ptr<GameResource>, PendingWindows> windowResources{};
    struct WindowSet
    {
        std::array<WindowEntry, 4> entries{};
        unsigned next = 0;
        void Store(const WindowJob& job, const IndexWindow& window)
        {
            for (auto& entry : entries)
                if (SameWindow(entry.key, job)) { entry.window = window; return; }
            entries[next] = {job, window};
            next = (next + 1) % entries.size();
        }
    };
    mutable std::array<WindowSet, WindowCapacity> windows{};
    mutable UINT jobsCount = 0;
    mutable std::uint64_t firstIndexWindowFrame = 0;
    mutable std::size_t firstIndexWindowBytes = 0;
    mutable unsigned firstIndexWindowCount = 0;
    IndexedDrawSnapshot snapshot;
    std::shared_ptr<Pipeline> currentPipeline;
    std::array<Binding, 128> pixelBindings{};
    std::array<bool, 128> pixelKnown{};
    std::array<Binding, 128> vertexTextureBindings{};
    std::array<bool, 128> vertexTextureKnown{};
    std::array<bool, GimiVertexSlots> vertexKnown{};
    bool indexKnown = false;
    struct RasterTextures
    {
        static constexpr unsigned Slots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
        using Mask = std::array<std::uint64_t, Slots / 64>;
        struct Slot
        {
            ComPtr<ID3D11ShaderResourceView> srv;
            std::shared_ptr<GameView> view;
        };
        std::array<Slot, Slots> bindings;
        Mask read{};

        unsigned Capture(ID3D11DeviceContext* context, bool vertex, Mask requested) noexcept
        {
            read = requested;
            unsigned calls = 0;
            for (unsigned word = 0; word < requested.size(); ++word)
            {
                auto remaining = requested[word];
                while (remaining)
                {
                    const auto bit = std::countr_zero(remaining);
                    const auto count = std::countr_one(remaining >> bit);
                    const auto slot = word * 64 + bit;
                    ID3D11ShaderResourceView* views[64];
                    if (vertex) context->VSGetShaderResources(slot, count, views);
                    else context->PSGetShaderResources(slot, count, views);
                    ++calls;
                    for (int i = 0; i < count; ++i)
                    {
                        auto& binding = bindings[slot + i];
                        binding.srv.Attach(views[i]);
                        binding.view = FindGameTag<GameView>(views[i], ViewTag);
                    }
                    remaining &= ~(UINT64_MAX >> (64 - count) << bit);
                }
            }
            return calls;
        }
        const Slot* Find(unsigned slot) const noexcept
        { return read[slot / 64] & (1ull << (slot % 64)) ? &bindings[slot] : nullptr; }
        void Clear() noexcept
        {
            for (unsigned word = 0; word < read.size(); ++word)
                for (auto mask = std::exchange(read[word], 0); mask; mask &= mask - 1)
                    bindings[word * 64 + std::countr_zero(mask)] = {};
        }
    } pixelTextures, vertexTextures;
    bool reuseRasterTextures = false;
    struct GameReference
    {
        ComPtr<ID3D11Resource> resource;
        ComPtr<ID3D11ShaderResourceView> srv;
        std::shared_ptr<GameResource> metadata;
        std::shared_ptr<GameView> view;
        ID3D11Buffer* Buffer() const noexcept
        { return metadata->buffer ? static_cast<ID3D11Buffer*>(resource.Get()) : nullptr; }
        void Describe(Binding binding, ResourceIdentity identity, Dx11RetainedBinding& out) const noexcept
        {
            out.value = {resource.Get(), Buffer(), srv.Get(), binding, identity};
            out.game = view ? std::static_pointer_cast<Dx11GameLease>(view) : metadata;
            out.nativeResource = resource; out.nativeView = srv;
        }
    };
    static constexpr auto GameReferenceCapacity = 2 * D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT + GimiVertexSlots + 1;
    mutable std::vector<GameReference> gameReferences;
    struct GameReferenceScope
    {
        Session& session;
        ~GameReferenceScope()
        {
            session.gameReferences.clear();
            session.reuseRasterTextures = false;
            session.pixelTextures.Clear();
            session.vertexTextures.Clear();
            session.outputViews = {};
            session.outputKnown.fill(false);
            session.previousDispatchVertex = {};
            session.dispatchHistoryPrimary = 0;
        }
    };
    const GameReference* FindGameReference(Binding binding) const noexcept
    {
        for (auto it = gameReferences.rbegin(); it != gameReferences.rend(); ++it)
            if (it->metadata->readObject == binding.object && it->metadata->readGeneration == binding.generation &&
                (it->view ? it->view->id : 0) == binding.view) return &*it;
        return nullptr;
    }
    const GameReference* GetGameReference(Binding binding, GameReference& retained) const noexcept
    {
        if (const auto* current = FindGameReference(binding)) return current;
        // Borrow a D3D object only through an already committed alias owner.
        // Aliases can outlive the original slot, including game VB and IB.
        for (const auto& alias : aliases)
        {
            if (!alias.nativeResource || !Same(alias.value.binding, binding)) continue;
            const auto owner = FindGameResource(alias.nativeResource.Get(), capture->generation);
            if (!owner || owner->readObject != binding.object) return nullptr;
            const auto view = FindGameView(alias.nativeView.Get(), capture->generation);
            if (binding.view && (!view || view->id != binding.view || view->resource != owner)) return nullptr;
            retained = {alias.nativeResource, alias.nativeView, owner, view};
            return &retained;
        }
        return nullptr;
    }
    bool PinGameResource(ID3D11Resource* resource, const std::shared_ptr<GameResource>& metadata, Binding binding) const noexcept
    {
        if (!resource) return !binding.object;
        if (FindGameReference(binding)) return true;
        if (gameReferences.size() == GameReferenceCapacity) return false;
        gameReferences.push_back({resource, {}, metadata, {}});
        return true;
    }
    bool PinGameView(ID3D11ShaderResourceView* srv, const std::shared_ptr<GameView>& view, Binding binding) const noexcept
    {
        if (FindGameReference(binding)) return true;
        if (gameReferences.size() == GameReferenceCapacity) return false;
        ComPtr<ID3D11Resource> resource;
        srv->GetResource(&resource);
        if (!resource) return false;
        gameReferences.push_back({std::move(resource), srv, view->resource, view});
        return true;
    }
    // Fixed count and byte budget; recycling requires all packet/alias owners to have retired.
    static constexpr std::size_t PrivateTextureSlots = PrivateTextureCapacity;
    static constexpr std::uint64_t PrivateTextureBudget = PrivateTextureByteBudget;
    std::array<std::shared_ptr<Dx11OwnedTextureLease>, PrivateTextureSlots> privateTextures{};
    std::array<std::pair<std::uint64_t, unsigned>, PrivateTextureSlots> privateTextureIndex{};
    unsigned privateTextureIndexCount = 0;
    std::uint64_t privateTextureBytes = 0;
    mutable OutputFailure outputFailure;
    mutable std::array<std::shared_ptr<OutputView>, 9> outputViews{};
    mutable std::array<bool, 9> outputKnown{};
    std::shared_ptr<const OutputView> FindOutputOperand(Binding binding) const noexcept
    {
        if (!binding.view || binding.generation != capture->generation) return {};
        for (const auto& view : outputViews)
            if (view && Same(view->state->binding, binding)) return view;
        for (const auto& alias : aliases)
            if (alias.output.owner && alias.output.identity.origin == ResourceOrigin::Game &&
                Same(alias.output.binding, binding)) return std::static_pointer_cast<const OutputView>(alias.output.owner);
        return {};
    }
    std::uint64_t drawInvalidation = 0, drawVertexReadRevision = 0, drawResourceGap = 0, drawStreamGap = 0, drawTextureEpoch = 0;
    std::uint64_t drawApmiSourceEpoch = 0;

    Session(State& state, std::shared_ptr<Capture> store, std::shared_ptr<const Plan> compiled)
        : root(state), capture(std::move(store)), plan(std::move(compiled)), bufferDescriptors(*plan)
    { gameReferences.reserve(GameReferenceCapacity); }
    void PublishUserState() noexcept
    {
        auto& o = root.observation;
        o.stateDirty = userState.Dirty(); o.stateBlocked = stateSaveBlocked;
        o.stateLoadedUtc = userState.LastLoadedUtc(); o.stateSavedUtc = userState.LastSavedUtc();
        o.stateImported = userState.Imported();
    }
    bool SaveUserState(bool force, std::uint64_t requestRevision)
    {
        if (!commands || !commands->CanInitialize()) return false;
        userState.PollDirty(*commands);
        if (stateSaveBlocked && (!force || lastStateSaveRevision == requestRevision))
        { PublishUserState(); return false; }
        const auto now = NativeTicks();
        const auto interval = plan->Configuration()->host.saveIntervalSeconds;
        const bool timed = interval >= 0 && (!lastStateSaveAttempt ||
            now - lastStateSaveAttempt >= static_cast<std::int64_t>(interval) * 1'000'000);
        const bool due = userState.InitialSave() || timed;
        if (userState.Dirty() && (force || due))
        {
            lastStateSaveAttempt = now; lastStateSaveRevision = requestRevision;
            std::string error;
            const auto saveBegin = NativeTicks();
            const bool saved = userState.Save(*commands, error);
            const auto saveUs = NativeTicks() - saveBegin;
            if (force || saveUs >= 20'000)
                LOG_INFO("F6 MI sidecar save: revision={} session={} pid={} owner_tid={} forced={} saved={} io_call_wall_ms={:.3f} gpu_time=false",
                    requestRevision, generation, GetCurrentProcessId(), GetCurrentThreadId(), force, saved, double(saveUs) / 1000.0);
            if (!saved)
            {
                stateSaveBlocked = true; accepting = false;
                root.Message(error.c_str()); PublishUserState(); return false;
            }
            stateSaveBlocked = false;
        }
        PublishUserState(); return true;
    }
    void ResetInputQueue() noexcept
    {
        inputHead = inputCount = 0;
        primeKeyEdges = true;
    }
    void SetInputOwner(InputRoot owner, const NativePresentSourcePtr& source) noexcept
    {
        if (inputOwner == owner && inputSource.lock() == source) return;
        commands->ReleaseKeyHolds();
        inputOwner = owner; inputSource = source;
        root.inputInbox.Bind(owner, localMeshPackage && CurrentGame() == Game::Genshin ? thread : 0);
        ResetInputQueue();
    }
    void QueueInput(const OptiInput::KeyboardFrame& frame, InputRoot owner, bool allow) noexcept
    {
        if (plan->KeyCycles().empty() || !accepting || stateSaveBlocked) return;
        const auto source = inputSource.lock();
        // Menu/FG can sample on a different thread. Only the selected native
        // game window can enqueue, and only the serial owner interprets it.
        if (!source || !source->live.load(std::memory_order_acquire) ||
            !inputOwner.window || owner != inputOwner || !frame.valid || !frame.generation)
        {
            ++root.observation.inputRejected; return;
        }
        if (frame.generation <= lastInputGeneration) return;
        if (inputCount == inputPackets.size())
        {
            ResetInputQueue(); inputGap = true; ++root.observation.inputRejected;
        }
        lastInputGeneration = frame.generation;
        inputPackets[(inputHead + inputCount) % inputPackets.size()] = {frame, allow}; ++inputCount;
        ++root.observation.inputSnapshots;
    }
    void ConsumeInput() noexcept
    {
        auto& inbox = root.inputInbox;
        unsigned count = 0;
        {
            std::lock_guard lock(inbox.mutex);
            root.observation.inputRejected += std::exchange(inbox.rejected, 0u);
            if (Enabled() && inbox.contract && inbox.contract == root.loaded && inbox.owner == inputOwner &&
                inbox.contract == contractRevision.load(std::memory_order_acquire))
            {
                if (inbox.gap) { ResetInputQueue(); inputGap = true; }
                count = inbox.count;
                std::copy_n(inbox.packets.begin(), count, inbox.draining.begin());
            }
            inbox.count = 0; inbox.gap = false;
        }
        for (unsigned i = 0; i < count; ++i) QueueInput(inbox.draining[i].frame, inputOwner, inbox.draining[i].accepting);
        if (inputGap && accepting && GetCurrentThreadId() == thread && !root.nativePresentTicket &&
            !root.observedRaster && commands->CanInitialize())
        { commands->ReleaseKeyHolds(); primeKeyEdges = true; inputGap = false; }
        if (!accepting || !inputCount || GetCurrentThreadId() != thread || root.nativePresentTicket ||
            root.observedRaster || !commands->CanInitialize()) return;
        const auto source = inputSource.lock();
        if (!source || !source->live.load(std::memory_order_acquire))
        { commands->ReleaseKeyHolds(); ResetInputQueue(); return; }
        while (inputCount)
        {
            const auto packet = inputPackets[inputHead];
            inputHead = (inputHead + 1) % static_cast<std::uint32_t>(inputPackets.size()); --inputCount;
            if (!packet.frame.focused || !packet.accepting)
            {
                commands->ReleaseKeyHolds(); primeKeyEdges = true; continue;
            }
            const auto& keys = packet.frame.down;
            const bool ctrl = keys[VK_CONTROL] || keys[VK_LCONTROL] || keys[VK_RCONTROL];
            const bool alt = keys[VK_MENU] || keys[VK_LMENU] || keys[VK_RMENU];
            const bool shift = keys[VK_SHIFT] || keys[VK_LSHIFT] || keys[VK_RSHIFT];
            const bool toggle = ctrl && alt && shift && keys[VK_END];
            if (primeKeyEdges)
            {
                commands->PrimeKeyEdges(keys);
                rootTogglePrevious = toggle;
                primeKeyEdges = false;
                continue;
            }
            const auto& host = plan->Configuration()->host;
            // Root input toggle is a host control, not a Key-cycle action. In
            // upstream mods scope it does not disable admitted Core cycles.
            const bool nextDisabled = rootInputDisabled != (host.toggleInput && toggle && !rootTogglePrevious);
            const bool suppressed = nextDisabled && host.disableAllInput;
            if (suppressed) commands->ReleaseKeyHolds();
            if (!suppressed && !commands->ApplyKeyCycles(keys, !nextDisabled))
            {
                ResetInputQueue(); ++root.observation.inputRejected; break;
            }
            if (host.toggleInput) { rootInputDisabled = nextDisabled; rootTogglePrevious = toggle; }
            if (!suppressed) ++root.observation.inputConsumed;
        }
        userState.PollDirty(*commands); PublishUserState();
    }
    bool HasPackets() const noexcept
    { for (const auto& p : packets) if (p.state != PacketState::Empty) return true; return false; }
    void Quarantine(const char* reason) noexcept
    {
        accepting = false; quarantined = true;
        for (auto& p : packets) if (p.state != PacketState::Empty) p.state = PacketState::Quarantine;
        if (reason && this == root.active.get()) root.Message(reason);
    }
    std::size_t FreePacketCount() const noexcept
    {
        return static_cast<std::size_t>(std::count_if(packets.begin(), packets.end(),
            [](const Packet& packet) { return packet.state == PacketState::Empty; }));
    }
    std::uint64_t ApmiNativeFrame() const noexcept
    {
        const auto source = meshSource.lock();
        return !meshPresentOpen && source && source->live.load(std::memory_order_acquire) ? meshFrame : 0;
    }
    std::uint64_t ApmiFrame() const noexcept override
    {
        if (apmiDispatchRules && !apmiDispatchWindow.Current(meshFrame, captureRouting.ApmiDispatchEpoch(capture->routeSlot))) return 0;
        return ApmiNativeFrame();
    }
    std::uint64_t ApmiPresentedFrame() const noexcept override { return previousPresentedMeshFrame; }
    std::uint64_t ApmiResourceGap() const noexcept override { return captureRouting.ApmiInputEpoch(capture->routeSlot); }
    ApmiProducer CurrentApmiProducer() const noexcept
    { return captureRouting.PrivateProducer(capture->routeSlot, ApmiFrame()); }
    bool ApmiPalette(Id id, ApmiBoneMask& bones) const noexcept override
    {
        const auto current = CurrentApmiProducer();
        if (!current.frame || id >= apmiCoverage.size() || apmiCoverage[id].producer != current) return false;
        bones = apmiCoverage[id].bones;
        return true;
    }
    std::shared_ptr<const Dx11ApmiCopyTarget> ApmiMorph(Binding binding) const noexcept override
    {
        const auto current = CurrentApmiProducer();
        if (!current.frame || !binding.object || binding.generation != capture->generation) return {};
        for (const auto id : apmiMorphResources)
        {
            const auto& snapshot = apmiSnapshots[id];
            if (snapshot.producer.MatchesMorph(current, capture->generation, snapshot.morph, snapshot.binding, binding)) return snapshot.target;
        }
        return {};
    }
    bool ApmiVertex(Id id, Dx11RetainedBinding& out) const noexcept override
    {
        if (id >= apmiVertexOffsets.size() || apmiVertexOffsets[id] == InvalidId) return false;
        out = aliases[id];
        return !out.value.binding.object || (out.apmiVertex.owner && out.apmiVertex.resource == id);
    }
    bool ResolveApmiVertex(Binding binding, Dx11RetainedBinding& out) const noexcept override
    {
        if (binding.object < firstApmiVertex || binding.object - firstApmiVertex >= apmiVertexSlots.size()) return false;
        const auto& slot = apmiVertexSlots[binding.object - firstApmiVertex];
        const auto& published = aliases[slot.apmiVertex.resource];
        if (!Same(published.value.binding, binding) || slot.apmiVertex.owner != published.apmiVertex.owner) return false;
        out = published;
        return true;
    }
    bool AcquireApmiVertex(Id id, UINT bytes, Dx11RetainedBinding& out) noexcept override
    {
        if (id >= apmiVertexOffsets.size() || apmiVertexOffsets[id] == InvalidId) return false;
        const auto first = static_cast<std::size_t>(apmiVertexOffsets[id]);
        const auto findFree = [&]() noexcept {
            for (unsigned index = 0; index < ApmiVertexSlotsPerAlias; ++index)
            {
                const auto& slot = apmiVertexSlots[first + index];
                if (slot.apmiVertex.owner && slot.value.binding.byteSize == bytes && slot.apmiVertex.owner.use_count() == 1)
                { out = slot; return true; }
            }
            return false;
        };
        if (findFree()) return true;
        if (!quarantined && fence)
        {
            PollPacketCompletion();
            if (!quarantined && findFree()) return true;
        }
        if (!quarantined)
        {
            for (unsigned index = ApmiVertexInitialSlotsPerAlias; index < ApmiVertexSlotsPerAlias; ++index)
            {
                const auto& slot = apmiVertexSlots[first + index];
                if (!slot.apmiVertex.owner && slot.apmiVertex.resource == id && slot.value.binding.byteSize == bytes &&
                    AllocateApmiVertexSlot(id, first + index, bytes))
                { out = apmiVertexSlots[first + index]; return true; }
            }
        }
        return false;
    }
    std::shared_ptr<Dx11ApmiMaterialSnapshot> AcquireApmiMaterialSnapshot(Id id, ID3D11DeviceContext* context) noexcept override
    {
        if (!apmiBodyStorage || id >= plan->ApmiMaterialSnapshots().size() || !ApmiFrame() || context != capture->context.Get()) return {};
        const auto findSeat = [&]() noexcept -> ApmiBodyStorage::Slot* {
            for (auto& seat : apmiBodyStorage[id].slots)
                if (seat.packet.use_count() == 1) return &seat;
            return nullptr;
        };
        auto* seat = findSeat();
        if (!seat && !quarantined && fence)
        {
            PollPacketCompletion();
            if (!quarantined) seat = findSeat();
        }
        if (!seat) return {};
        seat->packet->ResetAfterRetirement();
        return seat->packet->Prepare(context, seat->storage) ? nullptr : seat->packet;
    }
    std::shared_ptr<const Dx11ApmiMaterialSnapshot> ApmiMaterialSnapshot(Id id) const noexcept override
    {
        if (!apmiBodyStorage || id >= plan->ApmiMaterialSnapshots().size() || !ApmiFrame()) return {};
        const auto& body = apmiBodyStorage[id];
        if (body.resourceGap != ApmiResourceGap()) return {};
        return body.published;
    }
    bool PrepareApmiMaterial(LoadReport& report)
    {
        const auto count = plan->ApmiMaterialSnapshots().size();
        if (!count) return true;
        apmiBodyStorage = std::make_unique<ApmiBodyStorage[]>(count);
        for (Id id = 0; id < count; ++id)
            for (auto& seat : apmiBodyStorage[id].slots)
            {
                if (!seat.storage.Initialize(capture->device.Get()))
                { report.Message("Cannot allocate future APMI body snapshots on the captured device"); return false; }
                seat.packet = std::make_shared<Dx11ApmiMaterialSnapshot>();
            }
        return true;
    }
    bool AllocateApmiVertexSlot(Id id, std::size_t slotIndex, UINT bytes) noexcept
    {
        if (!bytes || bytes > ApmiCopyByteLimit || (bytes % ApmiVertexStride) ||
            !capture || !capture->device || !capture->gameBudget || slotIndex >= apmiVertexSlots.size())
            return false;
        std::shared_ptr<ApmiCopyAllocation> allocation;
        try { allocation = std::make_shared<ApmiCopyAllocation>(); }
        catch (...) { return false; }
        allocation->charge.budget = capture->gameBudget;
        allocation->bytes = bytes;
        if (!GameCaptureCharge::Reserve(capture->gameBudget->packageStreamBytes, PackageStreamBudget,
                bytes, allocation->charge.packageStreamBytes))
            return false;
        auto* context = capture->context.Get();
        if (!context) return false;
        std::uint64_t token = 0;
        const bool alreadyInternal = InternalActive(context);
        if (!alreadyInternal && !EnterInternal(context, token)) return false;
        struct Leave
        {
            Session& s; ID3D11DeviceContext* c; std::uint64_t t; bool active;
            ~Leave() { if (active) s.LeaveInternal(c, t); }
        } leave{*this, context, token, !alreadyInternal};
        if (!InternalActive(context)) return false;
        const D3D11_BUFFER_DESC desc{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
        if (FAILED(capture->device->CreateBuffer(&desc, nullptr, allocation->target.buffer.GetAddressOf())) ||
            !allocation->target.buffer)
            return false;
        auto& slot = apmiVertexSlots[slotIndex];
        auto& target = allocation->target;
        auto* buffer = target.buffer.Get();
        auto& value = slot.value;
        value.resource = value.buffer = buffer;
        value.binding = {firstApmiVertex + slotIndex, 0, capture->generation, ApmiVertexStride, 0, 0, bytes};
        auto& identity = value.identity;
        identity.knowledge = Knowledge::Known; identity.kind = IdentityKind::Buffer; identity.origin = ResourceOrigin::Custom;
        identity.object = value.binding.object; identity.deviceGeneration = capture->generation;
        identity.descriptorGeneration = 1;
        buffer->GetDesc(&identity.buffer);
        slot.apmiVertex.owner = {std::move(allocation), &target};
        slot.apmiVertex.resource = id;
        return true;
    }
    bool PrepareApmiVertices(LoadReport& report)
    {
        auto rules = std::make_shared<CaptureRouting::ApmiDispatchRules>();
        rules->capture = capture->generation; rules->session = generation;
        for (const auto& rule : plan->Overrides())
            if (rule.shader && rule.program < apmiDispatchPrograms.size() && apmiDispatchPrograms[rule.program] && (selectionPrograms[rule.program] & SelectPackageDispatch))
                rules->hashes.push_back(rule.hash);
        std::sort(rules->hashes.begin(), rules->hashes.end());
        apmiDispatchRules = std::move(rules);
        apmiVertexOffsets.assign(plan->Resources().size(), InvalidId);
        apmiCoverage.resize(plan->Resources().size());
        std::vector<bool> morph(plan->Resources().size());
        for (const auto& program : plan->Programs())
            for (const auto& command : program.commands[0])
                if (command.op == CommandOp::CopyBuffer && command.sourceTarget == Target{TargetKind::ComputeTexture, 0})
                    morph[command.destination.index] = true;
        for (Id id = 0; id < morph.size(); ++id) if (morph[id]) apmiMorphResources.push_back(id);
        const auto skinCount = std::count_if(plan->Computes().begin(), plan->Computes().end(),
            [](const ComputeSpec& spec) { return spec.mode == ComputeMode::ApmiSkin; });
        const auto slotCount = static_cast<std::size_t>(skinCount) * 2 * ApmiVertexSlotsPerAlias;
        firstApmiVertex = Ids(slotCount);
        retiredApmiSnapshots.reserve(MaxRetiredApmiSnapshots);
        apmiVertexSlots.clear();
        apmiVertexSlots.resize(slotCount);
        std::size_t cursor = 0;
        for (const auto& spec : plan->Computes()) if (spec.mode == ComputeMode::ApmiSkin)
        {
            Dx11LeaseView output;
            if (!statics->Get(spec.output, output)) return false;
            const auto source = Dx11ApmiCopySource::Vertex(capture->device.Get(), output.buffer, output.uav, output.binding.byteSize);
            for (const auto id : {spec.apmiPosition, spec.apmiPrevious})
            {
                if (!source || id >= apmiVertexOffsets.size() || apmiVertexOffsets[id] != InvalidId)
                { report.DiagnosticMessage({{DiagnosticCode::Unsupported, spec.source, "APMI Skin needs exclusive, bounded vertex aliases"}}); return false; }
                const auto base = cursor;
                cursor += ApmiVertexSlotsPerAlias;
                apmiVertexOffsets[id] = static_cast<Id>(base);
                for (unsigned index = 0; index < ApmiVertexInitialSlotsPerAlias; ++index)
                {
                    if (!AllocateApmiVertexSlot(id, base + index, source.Bytes()))
                    { report.DiagnosticMessage({{DiagnosticCode::Limit, spec.source, "APMI vertex retention allocation/budget exhausted"}}); return false; }
                }
                for (unsigned index = ApmiVertexInitialSlotsPerAlias; index < ApmiVertexSlotsPerAlias; ++index)
                {
                    apmiVertexSlots[base + index].value.binding.byteSize = source.Bytes();
                    apmiVertexSlots[base + index].apmiVertex.resource = id;
                }
            }
        }
        return true;
    }
    UINT64 PresentBufferFence(IDXGISwapChain* chain) const noexcept
    {
        UINT64 target = 0;
        for (const auto& packet : packets)
        {
            if (packet.presentBufferSource.Get() != chain) continue;
            if (packet.state != PacketState::Fenced || !packet.fenceValue) return UINT64_MAX;
            target = (std::max)(target, packet.fenceValue);
        }
        return target;
    }
    void RetireApmiDispatches(Packet& packet) noexcept
    {
        for (unsigned i = 0; i < packet.apmiDispatchCount; ++i)
        {
            auto& dispatch = packet.apmiDispatches[i];
            if (!dispatch) continue;
            dispatch->apmi.reset();
            for (auto& alloc : dispatch->apmiCopyOwners)
            {
                if (alloc && alloc->bytes && alloc->target.buffer && alloc->target.srv &&
                    retiredApmiSnapshots.size() < MaxRetiredApmiSnapshots)
                    retiredApmiSnapshots.push_back(std::move(alloc));
            }
            dispatch->apmiCopyOwners.clear();
        }
    }
    std::shared_ptr<ApmiCopyAllocation> AcquireRetiredApmiSnapshot(UINT bytes) noexcept
    {
        if (!bytes) return {};
        for (std::size_t i = 0; i < retiredApmiSnapshots.size(); ++i)
        {
            auto& entry = retiredApmiSnapshots[i];
            if (entry && entry->bytes == bytes && entry->target.buffer && entry->target.srv && entry.use_count() == 1)
            {
                auto reused = std::move(entry);
                entry = std::move(retiredApmiSnapshots.back());
                retiredApmiSnapshots.pop_back();
                return reused;
            }
        }
        return {};
    }
    void PollPacketCompletion() noexcept
    {
        const auto completed = fence->GetCompletedValue();
        if (completed == UINT64_MAX)
        { Quarantine("Quarantine: MOD fence reports device removal"); return; }
        for (std::size_t index = 0; index < packets.size(); ++index)
        {
            auto& packet = packets[index];
            if (packet.state != PacketState::Fenced || !packet.fenceValue || packet.fenceValue > completed) continue;
            if (packet.compute) packet.compute->Retire();
            if (packet.lease) packet.lease->Retire();
            if (packet.rasterBatch) rasterOwners[index].Trim();
            if (packet.apmiDispatchCount) RetireApmiDispatches(packet);
            packet = {};
        }
    }
    std::size_t UnsealedPacketCount() const noexcept
    {
        return static_cast<std::size_t>(std::count_if(packets.begin(), packets.end(),
            [](const Packet& packet) { return packet.state == PacketState::Unsealed; }));
    }
    void SealPackets(Packet* only = nullptr) noexcept
    {
        if (quarantined || GetCurrentThreadId() != thread) return;
        if (signal >= UINT64_MAX - 1)
        { Quarantine("Quarantine: MOD fence value exhausted"); return; }
        const auto value = signal + 1;
        if (FAILED(submit->Signal(fence.Get(), value)))
        { Quarantine("Quarantine: first/next MOD Signal failed; real submitted owners retained"); return; }
        signal = value;
        for (auto& p : packets) if (p.state == PacketState::Unsealed && (!only || &p == only))
        { p.state = PacketState::Fenced; p.fenceValue = value; }
    }
    void ServicePackets() noexcept
    {
        if (!HasPackets() || quarantined) return;
        if (!fence || !submit || FAILED(capture->device->GetDeviceRemovedReason()))
        { Quarantine("Quarantine: MOD device lost; submitted leases remain owned"); return; }
        PollPacketCompletion();
        if (UnsealedPacketCount()) SealPackets();
    }
    Packet* NextApmiDispatchFlight() noexcept
    {
        if (quarantined) return nullptr;
        constexpr std::size_t ApmiDispatchCapacity = Flights * 3;
        const auto find = [&]() -> Packet* {
            unsigned retained = 0;
            Packet *open = nullptr, *empty = nullptr;
            for (auto& packet : packets)
            {
                retained += packet.apmiDispatchCount;
                if (packet.state == PacketState::Unsealed && packet.apmiDispatchCount &&
                    packet.apmiDispatchCount < packet.apmiDispatches.size()) open = &packet;
                if (!empty && packet.state == PacketState::Empty) empty = &packet;
            }
            return retained < ApmiDispatchCapacity ? (open ? open : empty) : nullptr;
        };
        if (auto* flight = find())
        {
            // Reclaim completed GPU fences before consuming the last 4 packet slots
            // so APMI dispatch bursts do not crowd raster batches on Flights = 16.
            if (!flight->apmiDispatchCount && FreePacketCount() <= 4)
            {
                PollPacketCompletion();
                if (quarantined) return nullptr;
                flight = find();
            }
            return flight;
        }
        PollPacketCompletion();
        if (quarantined) return nullptr;
        if (auto* flight = find()) return flight;
        if (UnsealedPacketCount()) SealPackets();
        return nullptr;
    }
    bool AdmitRasterPacket(bool allowBatchExtension = false) noexcept
    {
        if (quarantined) return false;
        const auto available = FreePacketCount();
        if (available > Flights / 2) return true;
        if (available == Flights / 2 || available == 0)
        {
            PollPacketCompletion();
            if (quarantined) return false;
        }
        const bool hasOpenRasterBatch = allowBatchExtension &&
            std::any_of(packets.begin(), packets.end(), [](const auto& packet) {
                return packet.state == PacketState::Unsealed && packet.rasterBatch;
            });
        if (hasOpenRasterBatch)
        {
            // Leave the active frame's raster batch unsealed so subsequent draws
            // share one packet instead of fragmenting mid-frame.
            return !quarantined && (available != 0 || FreePacketCount() != 0);
        }
        const auto unsealed = UnsealedPacketCount();
        if (unsealed && (available == 0 || available == Flights / 2 || unsealed >= Flights / 4))
            SealPackets();
        return !quarantined && (available != 0 || FreePacketCount() != 0);
    }
    bool Current(ID3D11Device* device, ID3D11DeviceContext* context, const DrawEpochs& e) const noexcept override
    {
        return accepting && !quarantined && device == capture->device.Get() && context == capture->context.Get() &&
            GetCurrentThreadId() == thread && e.plan == generation && e.consumer == consumer &&
            e.device == capture->generation && e.context == capture->generation && e.bindings == drawInvalidation &&
            capture->coverage && capture->creations && !capture->opaque && !capture->exhausted &&
            !captureRouting.Lost(capture->generation, capture->routeSlot) &&
            drawResourceGap == captureRouting.ResourceGapEpoch(capture->routeSlot) &&
            drawStreamGap == captureRouting.StreamGapEpoch(capture->routeSlot) &&
            drawTextureEpoch == capture->gameBudget->textureEpoch.Read() &&
            drawApmiSourceEpoch == capture->gameBudget->apmiSourceEpoch.Read() &&
            drawInvalidation == capture->invalidation && drawVertexReadRevision == capture->vertexReadRevision &&
            (!apmiShaders || (root.active.get() == this && root.loaded == contractRevision.load(std::memory_order_acquire)));
    }
    bool StreamsCurrent(const Dx11StreamOutputBinding& streams) const noexcept
    {
        if (drawStreamGap != captureRouting.StreamGapEpoch(capture->routeSlot)) return false;
        if (!streams.mask) return true; // executor authenticated the actual SO slots as empty
        if (!capture->streamCoverage || drawStreamGap != capture->streamBindingGap ||
            streams.revision != capture->streamRevision) return false;
        for (UINT slot = 0; slot < streams.targets.size(); ++slot)
        {
            const auto& target = streams.targets[slot];
            const auto& game = capture->streamTargets[slot];
            if (!(streams.mask & (1u << slot))) { if (game) return false; continue; }
            if (!game || game.get() != target.owner.get() || capture->streamBuffers[slot].Get() != target.buffer ||
                game->readObject != target.object || game->readGeneration != target.deviceGeneration ||
                target.deviceGeneration != capture->generation || game->soGap != drawStreamGap || !game->soCursorKnown || game->Unavailable() ||
                game->soCursorUpper != target.cursorUpper || game->gpuRevision != target.contentGeneration)
                return false;
        }
        return true;
    }
    void RevokeStreamWrites(const Dx11StreamOutputBinding& streams) noexcept
    {
        // Partial/uncertain submission cannot publish a producer receipt. Keep
        // the real packet/COM owners quarantined and invalidate future readers,
        // including a replacement Session on the same Capture after reload.
        for (const auto& target : streams.targets) if (target.buffer)
        {
            const auto game = FindGameResource(target.buffer, capture->generation);
            if (!game || game.get() != target.owner.get())
            {
                captureRouting.Lose(RouteOf(*capture), CaptureLoss::StreamPartialOwner);
                capture->opaque = true;
                continue;
            }
            game->gpuOrdered = false; game->soCursorKnown = false;
            if (game->gpuRevision == UINT64_MAX || capture->invalidation == UINT64_MAX ||
                capture->vertexReadRevision == UINT64_MAX) capture->Stop("stream-write-revision");
            else { ++game->gpuRevision; ++capture->invalidation; ++capture->vertexReadRevision; }
        }
    }
    bool ValidateAliases(const Dx11ExecutionLease& lease, UINT first) noexcept
    {
        // Authenticate only this new range against the last committed prefix.
        // Scratch entries preserve repeated A->B->C changes within a segment.
        // Only aliases touched by this tape are visited; no resource-set scan.
        if (aliasEpoch == UINT64_MAX) return false;
        const auto stamp = ++aliasEpoch;
        for (UINT n = first; n < lease.AliasCount(); ++n)
        {
            const auto& change = lease.Aliases()[n]; const auto id = change.resource;
            if (id >= aliases.size()) return false;
            const auto& before = aliasStamp[id] == stamp ? aliasScratch[id] : aliases[id].value.binding;
            if (!Same(before, change.previous.value.binding)) return false;
            aliasScratch[id] = change.next.value.binding; aliasStamp[id] = stamp;
        }
        return true;
    }
    bool Reserve(std::shared_ptr<const Dx11ExecutionLease> lease, std::uint64_t& ticket) noexcept override
    {
        if (!accepting || !lease || lease->PlanOwner() != plan || invocation == UINT64_MAX ||
            !StreamsCurrent(lease->StreamOutput())) return false;
        if (lease->InitialParameterRevision() != commands->ParameterRevision() ||
            (plan->Touches().iniParameters && lease->ParameterOwner() != statics)) return false;
        const bool batch = lease->UsesRasterBatch();
        std::size_t free = packets.size(), open = packets.size();
        for (std::size_t index = 0; index < packets.size(); ++index)
        {
            const auto& packet = packets[index];
            if (packet.state == PacketState::Reserved && packet.lease && packet.ticket == invocation) return false;
            if (packet.state == PacketState::Empty && free == packets.size()) free = index;
            if (batch && packet.state == PacketState::Unsealed && packet.rasterBatch &&
                (open == packets.size() || packets[open].ticket < packet.ticket)) open = index;
        }
        if (free == packets.size() && open == packets.size()) return false;
        if (!ValidateAliases(*lease, 0)) return false;
        const auto pin = [&](std::size_t index) {
            auto& owners = rasterOwners[index];
            const auto start = owners.Count();
            if (!lease->KeepRasterOwners(owners)) { owners.Trim(start); return false; }
            auto& packet = packets[index];
            packet.rasterPinStart = start;
            packet.extendedRasterBatch = packet.state == PacketState::Unsealed;
            return true;
        };
        auto index = free;
        if (batch && open != packets.size() && pin(open)) index = open;
        else if (free == packets.size() || (batch && !pin(free))) return false;
        auto& packet = packets[index];
        packet.validatedAliases = lease->AliasCount(); packet.committedAliases = 0;
        packet.rasterBatch = batch;
        packet.lease = std::move(lease); packet.state = PacketState::Reserved;
        packet.ticket = ticket = invocation;
        presentNeeded.store(true, std::memory_order_release);
        return true;
    }
    bool Extend(std::uint64_t ticket, std::uint64_t parameterRevision) noexcept override
    {
        for (auto& p : packets) if (p.ticket == ticket && p.state == PacketState::Reserved && p.lease)
        {
            if (p.rasterBatch || !accepting || quarantined || p.validatedAliases != p.committedAliases ||
                parameterRevision != commands->ParameterRevision() ||
                !Current(capture->device.Get(), capture->context.Get(), p.lease->Pipeline().epochs) ||
                !StreamsCurrent(p.lease->StreamOutput()) ||
                !ValidateAliases(*p.lease, p.committedAliases)) return false;
            p.validatedAliases = p.lease->AliasCount(); return true;
        }
        return false;
    }
    bool Commit(std::uint64_t ticket) noexcept override
    {
        for (auto& p : packets) if (p.ticket == ticket && p.state == PacketState::Reserved && p.lease)
        {
            if (!Current(capture->device.Get(), capture->context.Get(), p.lease->Pipeline().epochs) ||
                !StreamsCurrent(p.lease->StreamOutput()) || p.validatedAliases != p.lease->AliasCount()) return false;
            if (apmiShaders)
            {
                const auto frame = ApmiFrame();
                const auto gap = ApmiResourceGap();
                for (UINT n = p.committedAliases; n < p.validatedAliases; ++n)
                    if (const auto& next = p.lease->Aliases()[n].next.apmiVertex;
                        next.owner && (!frame || next.frame != frame || next.resourceGap != gap)) return false;
            }
            for (UINT n = p.committedAliases; n < p.validatedAliases; ++n)
            {
                const auto& change = p.lease->Aliases()[n];
                aliases[change.resource] = change.next;
            }
            for (UINT n = 0; n < p.lease->ResourceCount(); ++n)
                if (const auto& kept = p.lease->Resources()[n]; kept.textureWritten && kept.ownedTexture)
                { kept.ownedTexture->ordered = true; kept.ownedTexture->identity.gpuOrdered = true; }
            p.committedAliases = p.validatedAliases;
            // SO remains bound as an output throughout this invocation. Its
            // cumulative issued range is published once by Finish, preserving
            // the exact entry snapshot and forbidding premature read promotion.
            return true;
        }
        return false;
    }
    bool Finish(std::uint64_t ticket, Dx11ExecutionOutcome result) noexcept override
    {
        for (auto& p : packets) if (p.ticket == ticket && p.state == PacketState::Reserved && p.lease)
        {
            auto lease = p.lease;
            if (p.rasterBatch) p.lease.reset();
            if (result == Dx11ExecutionOutcome::NoGpuWork)
            {
                if (p.rasterBatch) rasterOwners[static_cast<std::size_t>(&p - packets.data())].Trim(p.rasterPinStart);
                if (p.extendedRasterBatch) p.state = PacketState::Unsealed;
                else p = {};
                return true;
            }
            const auto& streams = lease->StreamOutput();
            const auto& issued = lease->StreamBytesIssued();
            const auto& package = lease->PackageStream();
            const auto nativeBytes = lease->NativeStreamBytesIssued();
            const auto plannedTail = lease->PhysicalPackageTailPlanned();
            const auto physicalTail = lease->PhysicalPackageTailIssued();
            if (plannedTail && !physicalTail && physicalTailRejectTraces < 8)
            {
                ++physicalTailRejectTraces;
                LOG_INFO("MI physical package SO tail not submitted: pid={} capture={} session={} frame={} draw={} rule={} object={} reason={} planned={}:{}",
                    GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, plan->Programs()[meshRule].name,
                    streams.targets[0].object, result == Dx11ExecutionOutcome::Quarantine ? "producer-or-restore-failed" : "no-physical-copy",
                    plannedTail.begin, plannedTail.end);
            }
            if (result == Dx11ExecutionOutcome::Quarantine || !StreamsCurrent(streams))
            {
                RevokeStreamWrites(streams);
                p.state = PacketState::Quarantine;
                Quarantine("Quarantine: partial MOD submission or SO generation lost; output revoked, real owners retained"); return false;
            }
            // Validate EVERY destination before publishing any readable output.
            // This is same-immediate-context GPU ordering, never CPU completion.
            for (UINT slot = 0; slot < streams.targets.size(); ++slot) if (issued[slot])
            {
                const auto& game = capture->streamTargets[slot];
                const auto nativeWrite = package ? nativeBytes : issued[slot];
                if (!game || game->soCursorUpper > game->bufferDesc.ByteWidth ||
                    nativeWrite > game->bufferDesc.ByteWidth - game->soCursorUpper ||
                    (package && (slot || !nativeWrite || issued[slot] > package->byteWidth)) || game->gpuRevision == UINT64_MAX ||
                    capture->invalidation == UINT64_MAX || capture->vertexReadRevision == UINT64_MAX)
                {
                    RevokeStreamWrites(streams);
                    Quarantine("Quarantine: submitted SO range/generation cannot publish; real owners retained"); return false;
                }
            }
            bool wrote = false;
            for (UINT slot = 0; slot < streams.targets.size(); ++slot) if (issued[slot])
            {
                auto& game = *capture->streamTargets[slot];
                game.PublishStreamWrite(game.soCursorUpper + (package ? nativeBytes : issued[slot]));
                game.gpuOrdered = true; ++game.gpuRevision; wrote = true;
                if (package)
                {
                    game.packageStream = package;
                    game.meshWriter = {generation, game.gpuRevision, meshFrame, invocation, 0, issued[slot],
                        meshRule, lease->PackagePoseKey()};
                    game.physicalTail = {};
                    if (!slot && physicalTail && physicalTail.end <= issued[slot] &&
                        Current(capture->device.Get(), capture->context.Get(), lease->Pipeline().epochs))
                    {
                        game.physicalTail = {generation, game.gpuRevision, game.readObject, capture->generation,
                            drawStreamGap, drawResourceGap, physicalTail.begin, physicalTail.end, physicalTail.stride, meshRule};
                        if (physicalTailAcceptTraces < 8)
                        {
                            ++physicalTailAcceptTraces;
                            LOG_INFO("MI physical package SO tail: pid={} capture={} session={} frame={} draw={} rule={} object={} revision={} nativeBytes={} transfer={}:{} stride={}",
                                GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, plan->Programs()[meshRule].name,
                                game.readObject, game.gpuRevision, nativeBytes, physicalTail.begin, physicalTail.end, physicalTail.stride);
                        }
                    }
                }
            }
            if (wrote) { ++capture->invalidation; ++capture->vertexReadRevision; }
            for (const auto& material : lease->ApmiMaterials())
            {
                auto& body = apmiBodyStorage[material.slot];
                body.published = material.snapshot;
                body.resourceGap = ApmiResourceGap();
            }
            // Alias/private initialization prefixes were acknowledged by
            // Commit. Unsubmitted suffix owners may be retained, never published.
            p.state = PacketState::Unsealed; return true;
        }
        Quarantine("Quarantine: MOD reservation ownership was lost"); return false;
    }

    static bool NativeBinding(void* owner, Target target, Binding& out) noexcept
    {
        const auto* self = static_cast<const Session*>(owner); out = {};
        if (!self || !self->capture || target.index < 100 || target.index > 101 ||
            (target.kind != TargetKind::VertexTexture && target.kind != TargetKind::PixelTexture)) return false;
        ComPtr<ID3D11ShaderResourceView> actual;
        if (target.kind == TargetKind::VertexTexture) self->capture->context->VSGetShaderResources(target.index, 1, &actual);
        else self->capture->context->PSGetShaderResources(target.index, 1, &actual);
        if (!actual) return true;
        const auto view = FindGameView(actual.Get(), self->capture->generation);
        if (!view || view->resource->Unavailable()) return false;
        const auto identity = GameIdentity(*view->resource);
        if (!identity.object || identity.deviceGeneration != self->capture->generation || !view->id) return false;
        out.object = identity.object; out.view = view->id; out.format = view->format; out.generation = identity.deviceGeneration;
        return self->PinGameView(actual.Get(), view, out);
    }
    bool RetainNativeReference(Binding binding, Dx11RetainedBinding& out) const noexcept override
    {
        out = {};
        if (!binding.object) return !binding.view && !binding.generation && !binding.stride && !binding.offset && !binding.format && !binding.byteSize;
        if (binding.generation != capture->generation || binding.stride || binding.offset || binding.byteSize || !binding.view) return false;
        GameReference retained;
        const auto* ref = GetGameReference(binding, retained);
        if (!ref || !ref->view || ref->metadata->Unavailable() || ref->view->format != binding.format) return false;
        const auto identity = GameIdentity(*ref->metadata);
        if (identity.object != binding.object || identity.deviceGeneration != binding.generation) return false;
        ref->Describe(binding, identity, out);
        // No hash/content/stableReadOnly/sampleable claim is granted. This lease
        // can survive alias publication and restore ONLY its exact original slot.
        return true;
    }
    bool RetainNativeAlias(Id alias, Binding expected, Dx11RetainedBinding& out) const noexcept override
    {
        if (alias >= aliases.size() || !Same(aliases[alias].value.binding, expected)) return false;
        out = aliases[alias]; // actual committed owner, even after game registry eviction
        return true; // retention only; never a new sampling/content capability
    }
    static bool DrawNativeValue(void* owner, NativeValue operand, Binding, float& value) noexcept
    {
        const auto& self = *static_cast<const Session*>(owner);
        if (operand != NativeValue::Time || !self.drawFrameTimeKnown || !self.accepting || self.quarantined ||
            GetCurrentThreadId() != self.thread || captureRouting.Lost(self.capture->generation, self.capture->routeSlot))
        {
            self.root.Message("Unsupported: draw TIME requires this Session's authentic native Present PRE snapshot; complete tape rolled back");
            return false;
        }
        value = self.drawFrameTime; return std::isfinite(value);
    }
    static bool ReadConstant(void* context, Id slot, Id scalar, float& value) noexcept
    {
        auto& self = *static_cast<Session*>(context); auto& c = *self.capture;
        const auto fail = [&](const char* why) noexcept {
            std::snprintf(self.root.observation.message, sizeof(self.root.observation.message),
                "Unsupported: store ps-cb%u float[%u] byte[%u..%u]: %s; complete tape rolled back",
                slot, scalar, scalar * 4, scalar * 4 + 3, why); return false;
        };
        if (slot >= D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT || scalar >= ConstantByteLimit / 4 ||
            !self.accepting || self.quarantined || !c.coverage || !c.creations || c.exhausted || c.opaque ||
            captureRouting.Lost(c.generation, c.routeSlot) || GetCurrentThreadId() != self.thread)
            return fail("unknown owner/coverage/epoch");
        ComPtr<ID3D11Buffer> buffer; UINT first = 0, count = 0;
        if (c.rangeContext) c.rangeContext->PSGetConstantBuffers1(slot, 1, &buffer, &first, &count);
        else c.context->PSGetConstantBuffers(slot, 1, &buffer);
        if (!buffer) return fail("actual PS slot is null");
        const auto game = FindGameResource(buffer.Get(), c.generation);
        if (!game || !game->buffer || !game->constant)
            return fail("actual buffer has no GIMI CPU-content owner/budget");
        const auto& cb = *game->constant;
        if (!c.rangeContext) count = game->bufferDesc.ByteWidth / 16;
        const auto relative = std::uint64_t(scalar) * 4;
        const auto offset = std::uint64_t(first) * 16 + relative;
        if (!count || relative + 4 > std::uint64_t(count) * 16 || offset + 4 > game->bufferDesc.ByteWidth)
            return fail("actual 11.1 first/count or buffer byte range excludes scalar");
        if (game->Unavailable() || !game->CpuWitnessCurrent() || cb.pending || cb.generation != c.generation || cb.context != c.context.Get() ||
            !cb.published || cb.published != cb.revision || cb.revision == UINT64_MAX || offset < cb.begin || offset + 4 > cb.end)
            return fail("mapped/pending/invalid CPU revision or uncovered byte range");
        if (FAILED(c.device->GetDeviceRemovedReason())) return fail("actual device is removed");
        std::memcpy(&value, reinterpret_cast<const std::uint8_t*>(cb.bytes.data()) + offset, 4);
        if (!std::isfinite(value)) return fail("actual CPU scalar is non-finite");
        return true;
    }
    static bool NativeFilter(void* owner, const Plan& plan, const MatchQuery& query, float& value) noexcept
    {
        auto* self = static_cast<Session*>(owner);
        if (!self || self->plan.get() != &plan || query.target.kind != TargetKind::Resource) return false;
        Dx11RetainedBinding kept;
        Dx11LeaseView preloaded;
        if (!self->ResolvePrivateTexture(query.binding, kept) && !self->statics->Resolve(query.binding, preloaded)) return false;
        // Existing DrawCache treats an exact custom owner with no GAME hash as
        // bound/no match (+0), distinct from CommandState's null marker (-0).
        value = 0.0f; return true;
    }
    bool SubmitNativePost(const NativePresentValues& values, IDXGISwapChain* chain, HWND window)
    {
        const auto ticket = Ids(); // exhaustion fails before opening the POST journal
        CommandQueries queries; queries.context = this;
        queries.filterIndex = NativeFilter; queries.readBufferScalar=NativeStore;
        const auto prepared = commands->PrepareNativePost(values, queries);
        if (!prepared) return false;
        bool gpuWork = false;
        for (unsigned i = 0; i < prepared.batch.count; ++i)
            gpuWork |= prepared.batch.actions[i].op != ActionOp::SetParameter;
        // Variables and parameters commit directly. Neither an active GPU
        // predicate nor occupied reader flights can reject a CPU-only POST.
        if (!gpuWork) return commands->AcceptNativePresent();
        if (!compute) { commands->DiscardNativePresent(); return false; }
        std::uint64_t nesting = 0;
        if (!EnterInternal(capture->context.Get(), nesting)) { commands->DiscardNativePresent(); return false; }
        struct Leave { Session& s; std::uint64_t n; ~Leave() { s.LeaveInternal(s.capture->context.Get(), n); } } leave{*this, nesting};
        if (!InternalActive(capture->context.Get())) { commands->DiscardNativePresent(); return false; }
        const char* failure = nullptr;
        auto packet = compute->Prepare(capture->context.Get(), chain, window, prepared.batch, *commands, failure, this);
        if (!packet) { commands->DiscardNativePresent(); root.Message(failure ? failure : "Private native POST preflight failed"); return false; }
        // Use a fresh reservation: PRE may still own an unsealed packet under
        // the native-pair token. Neither real owner can be overwritten by POST.
        if (!ReserveCompute(packet, ticket)) { packet->Retire(); commands->DiscardNativePresent(); return false; }
        const auto submitted = compute->Submit(capture->context.Get(), *packet);
        if (!submitted.success || !commands->AcceptNativePresent())
        {
            FinishCompute(ticket, false, submitted.consumed); commands->DiscardNativePresent(); return false;
        }
        return FinishCompute(ticket, true, submitted.consumed);
    }
    // Called only under the same serial owner lock as the raster reservation.
    // The immutable packet and ordered alias journal are retained before the
    // first setter/upload/clear/dispatch. No GPU work occurs in this callback.
    bool ReserveCompute(std::shared_ptr<NativeComputePacket> lease, std::uint64_t ticket,
                        IDXGISwapChain* sourceChain = nullptr) noexcept
    {
        if (!accepting || quarantined || !lease || lease->Commands() != plan.get() ||
            !ticket || ticket == UINT64_MAX || aliasEpoch == UINT64_MAX) return false;
        if (lease->ReaderEpoch() && lease->ReaderEpoch() != ticket) return false;
        if (lease->InitialParameterRevision() != commands->ParameterRevision()) return false;
        Packet* free = nullptr;
        for (auto& p : packets)
        {
            if (p.state == PacketState::Reserved && p.compute && p.ticket == ticket) return false;
            if (p.state == PacketState::Empty && !free) free = &p;
        }
        if (!free) return false;
        const auto stamp = ++aliasEpoch;
        for (UINT n = 0; n < lease->AliasCount(); ++n)
        {
            const auto& change = lease->Aliases()[n]; const auto id = change.resource;
            if (id >= aliases.size()) return false;
            const auto& before = aliasStamp[id] == stamp ? aliasScratch[id] : aliases[id].value.binding;
            if (!Same(before, change.previous.value.binding)) return false;
            aliasScratch[id] = change.next.value.binding; aliasStamp[id] = stamp;
        }
        if (sourceChain && lease->RetainsSwapChainBuffer()) free->presentBufferSource = sourceChain;
        free->compute = std::move(lease); free->ticket = ticket;
        free->state = PacketState::Reserved;
        presentNeeded.store(true, std::memory_order_release);
        return true;
    }
    bool AdmitNativeGpuPair() noexcept
    {
        // PRE and GPU POST can each retain a packet. No other MI submission
        // may enter between paired phases while nativePresentTicket is open.
        if (FreePacketCount() < 2) ServicePackets();
        if (quarantined) return false;
        const auto available = FreePacketCount();
        if (available >= 2) { nativeCapacityDeferred = false; return true; }
        if (!std::exchange(nativeCapacityDeferred, true))
        {
            unsigned raster = 0, rasterBatches = 0, compute = 0, bufferReads = 0;
            for (const auto& packet : packets) if (packet.state != PacketState::Empty)
            {
                raster += packet.rasterBatch || bool(packet.lease);
                rasterBatches += packet.rasterBatch;
                compute += bool(packet.compute);
                bufferReads += bool(packet.bufferRead);
            }
            LOG_INFO("MI native Present deferred: GPU packets awaiting retirement pid={} session={} frame={} available={} fenceCompleted={} fenceIssued={} raster={} rasterBatches={} compute={} bufferRead={}",
                GetCurrentProcessId(), generation, meshFrame, available, fence->GetCompletedValue(), signal, raster, rasterBatches, compute, bufferReads);
        }
        return false;
    }
    bool FinishCompute(std::uint64_t ticket, bool submitted, bool gpuIssued) noexcept
    {
        for (auto& p : packets) if (p.ticket == ticket && p.state == PacketState::Reserved && p.compute)
        {
            if (!submitted)
            {
                // Even an exception after a GPU setter has an uncertain packet.
                // Keep its full COM owner and all earlier unsealed owners.
                p.state = PacketState::Quarantine;
                Quarantine("Quarantine: native text partial/uncertain submission; packet retained");
                return false;
            }
            for (UINT n = 0; n < p.compute->AliasCount(); ++n)
            {
                const auto& change = p.compute->Aliases()[n];
                aliases[change.resource] = change.next;
            }
            for (UINT n = 0; n < p.compute->ClearCount(); ++n)
            {
                const auto& target = p.compute->Clears()[n].ownedTexture;
                target->ordered = true; target->identity.gpuOrdered = true;
            }
            if (gpuIssued)
            {
                p.state = PacketState::Unsealed;
                // The original Present flushes this signal even if it is the
                // final frame before a resize on the window thread.
                if (p.presentBufferSource) SealPackets();
            }
            else { p.compute->Retire(); p = {}; } // legal null text branch, no GPU operation
            return !quarantined;
        }
            Quarantine("Quarantine: native text reservation owner lost");
        return false;
    }
    void CancelCompute(std::uint64_t ticket) noexcept
    {
        for (auto& p : packets) if (p.ticket == ticket && p.state == PacketState::Reserved && p.compute)
        { p.compute->Retire(); p = {}; return; }
        Quarantine("Quarantine: native text cancellation owner lost");
    }
    bool EnterInternal(ID3D11DeviceContext* c, std::uint64_t& token) noexcept override
    {
        // GPU effects (including implicit unbinds) may change a later Check in
        // an ordered continuation. Only the untouched ingress can be reused.
        reuseRasterTextures = false;
        return capture->hooks.enter && capture->hooks.enter(c, token);
    }
    bool InternalActive(ID3D11DeviceContext* c) const noexcept override
    { return capture->hooks.internal && capture->hooks.internal(c); }
    void LeaveInternal(ID3D11DeviceContext* c, std::uint64_t token) noexcept override
    { capture->hooks.leave(c, token); }
    Dx11RasterResult SubmitRaster(ID3D11DeviceContext* c, const Dx11RasterCommand& command) noexcept override
    {
        if (!capture->hooks.submitRaster) return {};
        if (!command.action || meshRule == InvalidId || !srmiTiming.Samples(meshFrame))
            return capture->hooks.submitRaster(c, command);
        auto sampled = command;
        sampled.observer = this;
        sampled.observeAndInvoke = [](void* owner, ID3D11DeviceContext* context, const Dx11RasterCommand& draw) noexcept {
            auto& session = *static_cast<Session*>(owner);
            session.ReportSrmiDraw(context, draw);
            Dx11FrameTiming::Scope gpu(session.srmiTiming, context, session.meshFrame, Dx11FrameTiming::Work::Draw);
            draw.InvokeOriginal(context);
        };
        return capture->hooks.submitRaster(c, sampled);
    }
    void UpdateSrmiTiming(ID3D11Device* device, ID3D11DeviceContext* context, std::uint64_t rendered,
                          std::uint64_t next) noexcept
    {
        srmiTiming.CloseFrame(context, rendered);
        Dx11FrameTiming::Result result;
        if (srmiTiming.Read(context, result))
        {
            constexpr std::array<const char*, Dx11FrameTiming::WorkCount> names{"originalDispatch", "skinning", "vertexCopy", "draw"};
            LARGE_INTEGER qpcFrequency{};
            QueryPerformanceFrequency(&qpcFrequency);
            double totalModGpuMs = 0.0;
            bool hasSpans = false;
            for (std::size_t work = 0; work < names.size(); ++work)
            {
                const auto& row = result.rows[work];
                if (!row.spans) continue;
                hasSpans = true;
                totalModGpuMs += row.gpuMs;
                LOG_INFO("SRMI GPU timing: pid={} session={} meshFrame={} beginQpc={} endQpc={} qpcHz={} work={} valid={} ms={:.4f} spans={} bytes={} dropped={}",
                    GetCurrentProcessId(), generation, result.frame, result.beginQpc, result.endQpc, qpcFrequency.QuadPart,
                    names[work], result.valid, row.gpuMs, row.spans, row.bytes, row.dropped);
            }
            if (result.valid && hasSpans)
                PipelineTiming::PublishStage(PipelineTiming::Stage::ModGpu, totalModGpuMs);
        }
        srmiColorTraces = srmiDepthTraces = srmiFallbackTraces = 0;
        srmiTiming.Arm(device, next);
    }
    std::string_view SrmiStaticAsset(ID3D11Buffer* buffer, ID3D11ShaderResourceView* srv) const noexcept
    {
        for (Id id = 0; id < plan->Resources().size(); ++id)
        {
            Dx11LeaseView view;
            if (statics->Get(id, view) && ((buffer && view.buffer == buffer) || (srv && view.srv == srv)))
                return plan->Resources()[id].name;
        }
        return "untracked";
    }
    static DXGI_FORMAT SrmiTextureFormat(ID3D11ShaderResourceView* srv, const GameResource* known) noexcept
    {
        if (known) return known->textureDesc.Format;
        if (!srv) return DXGI_FORMAT_UNKNOWN;
        ComPtr<ID3D11Resource> resource;
        ComPtr<ID3D11Texture2D> texture;
        srv->GetResource(&resource);
        if (!resource || FAILED(resource.As(&texture))) return DXGI_FORMAT_UNKNOWN;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        return desc.Format;
    }
    void ReportSrmiDraw(ID3D11DeviceContext* context, const Dx11RasterCommand& draw) noexcept
    {
        constexpr UINT depthLimit = 12;
        if (srmiTracedColorDraw == invocation ||
            (srmiDepthTraces == depthLimit && srmiColorTraces == srmiColorPasses.size())) return;
        constexpr UINT targetSlots = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
        ID3D11RenderTargetView* targets[targetSlots]{};
        ComPtr<ID3D11DepthStencilView> depth;
        context->OMGetRenderTargets(targetSlots, targets, &depth);
        ComPtr<ID3D11RenderTargetView> color;
        UINT colorSlot = UINT_MAX, colorMask = 0;
        for (UINT i = 0; i < targetSlots; ++i)
        {
            if (!targets[i]) continue;
            colorMask |= 1u << i;
            if (!color) { color.Attach(targets[i]); colorSlot = i; }
            else targets[i]->Release();
        }
        D3D11_RENDER_TARGET_VIEW_DESC colorDesc{};
        if (color)
        {
            srmiTracedColorDraw = invocation;
            if (srmiColorTraces == srmiColorPasses.size()) return;
            color->GetDesc(&colorDesc);
            // Repeated child draws of one mesh must leave room for other parts and passes.
            const SrmiRenderPassKey key{meshRule, snapshot.draw.firstIndex, snapshot.pixelShader.hash, colorDesc.Format};
            const auto end = srmiColorPasses.begin() + srmiColorTraces;
            if (std::find(srmiColorPasses.begin(), end, key) != end) return;
            *end = key;
            ++srmiColorTraces;
        }
        else
        {
            if (srmiDepthTraces == depthLimit) return;
            ++srmiDepthTraces;
        }
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> ps;
        context->VSGetShader(&vs, nullptr, nullptr);
        context->PSGetShader(&ps, nullptr, nullptr);
        const auto vertex = FindGameShader(vs.Get(), capture->generation);
        const auto pixel = FindGameShader(ps.Get(), capture->generation);
        const auto colorOwner = FindOutputViewState(color.Get(), capture->generation);
        const auto depthOwner = FindOutputViewState(depth.Get(), capture->generation);
        ComPtr<ID3D11Buffer> uv;
        UINT stride = 0, offset = 0;
        context->IAGetVertexBuffers(1, 1, &uv, &stride, &offset);
        const auto uvOwner = FindGameResource(uv.Get(), capture->generation);
        LOG_INFO("SRMI physical draw: pid={} session={} meshFrame={} draw={} rule={} program={} command={} phase={} sourceFirst={} sourceCount={} first={} count={} base={} "
                 "ingressVS={:016X} ingressPS={:016X} vs={:016X} ps={:016X} vsTracked={} psTracked={} "
                 "rtv={} rtFormat={} rtSlot={} rtMask={:02X} dsv={} uv={} uvAsset={} uvStride={} uvOffset={}",
            GetCurrentProcessId(), generation, meshFrame, invocation, plan->Programs()[meshRule].name, draw.action->program,
            draw.action->command, unsigned(draw.action->phase), snapshot.draw.firstIndex, snapshot.draw.indexCount, draw.first, draw.count, draw.base,
            snapshot.vertexShader.hash, snapshot.pixelShader.hash, vertex ? vertex->identity.hash : 0, pixel ? pixel->identity.hash : 0,
            bool(vertex), bool(pixel), colorOwner ? colorOwner->binding.view : Pointer(color.Get()), unsigned(colorDesc.Format),
            colorSlot, colorMask, depthOwner ? depthOwner->binding.view : Pointer(depth.Get()), uvOwner ? uvOwner->readObject : Pointer(uv.Get()),
            !uv ? "null" : uvOwner ? "game" : SrmiStaticAsset(uv.Get(), nullptr), stride, offset);
        for (UINT i = 0; i < draw.poseReads.size(); ++i)
        {
            const auto& read = draw.poseReads[i];
            if (!read.binding) continue;
            const auto* ref = FindGameReference(read.binding->value.binding);
            const auto* owner = ref ? ref->metadata.get() : nullptr;
            const auto* writer = owner ? &owner->dispatchWrite : nullptr;
            LOG_INFO("SRMI physical pose: session={} meshFrame={} draw={} command={} slot={} object={} revision={} writerFrame={} writerRevision={} "
                     "read={}:{} written={} historyPrimary={}",
                generation, meshFrame, invocation, draw.action->command, i ? DispatchHistoryVertexSlot : 0,
                read.binding->value.binding.object, read.binding->value.identity.contentGeneration, writer ? writer->frame : 0,
                writer ? writer->revision : 0, read.begin, read.end, read.binding->dispatchWriteEnd, read.binding->dispatchHistoryPrimary);
        }

        if (!color) return;
        constexpr UINT materialSlots = 11; // SRMI Core checks ps-t0 through ps-t10.
        ID3D11ShaderResourceView* views[materialSlots]{};
        context->PSGetShaderResources(0, materialSlots, views);
        for (UINT slot = 0; slot < materialSlots; ++slot)
        {
            ComPtr<ID3D11ShaderResourceView> srv;
            srv.Attach(views[slot]);
            const auto* ingress = pixelTextures.Find(slot);
            if (!srv && (!ingress || !ingress->srv)) continue;
            const auto* ingressOwner = ingress && ingress->view ? ingress->view->resource.get() : nullptr;
            const auto ingressIdentity = ingressOwner ? GameIdentity(*ingressOwner) : ResourceIdentity{};
            const auto finalView = FindGameView(srv.Get(), capture->generation);
            const auto* finalOwner = finalView ? finalView->resource.get() : nullptr;
            const auto finalIdentity = finalOwner ? GameIdentity(*finalOwner) : ResourceIdentity{};
            std::string_view candidateRule = "none";
            unsigned ruleCount = 0;
            if (ingressIdentity.hashKnown)
            {
                const auto [rules, count] = plan->Candidates(ingressIdentity.upstreamHash, false);
                for (std::size_t i = 0; i < count; ++i)
                {
                    const auto vertex = DrawMatchVertex(snapshot.draw);
                    if (!rules[i].MatchesDraw(snapshot.draw.drawIndexed, snapshot.draw.firstIndex, snapshot.draw.indexCount, vertex)) continue;
                    candidateRule = ++ruleCount == 1 ? plan->Programs()[rules[i].program].name : "multiple";
                }
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC finalDesc{};
            if (srv) srv->GetDesc(&finalDesc);
            LOG_INFO("SRMI physical material: session={} meshFrame={} draw={} command={} psSlot={} ingressView={} "
                     "ingressResourceFormat={} ingressViewFormat={} ingressContent={} ingressCreation={:08X}/{} ingressCurrent={:08X}/{} "
                     "candidateRule={} candidateCount={} explicitSlot={} finalView={} finalResourceFormat={} finalViewFormat={} finalCreation={:08X}/{} finalCurrent={:08X}/{} asset={}",
                generation, meshFrame, invocation, draw.action->command, slot,
                ingress && ingress->view ? ingress->view->id : ingress ? Pointer(ingress->srv.Get()) : 0,
                unsigned(SrmiTextureFormat(ingress ? ingress->srv.Get() : nullptr, ingressOwner)),
                ingress && ingress->view ? unsigned(ingress->view->format) : 0u,
                ingressOwner ? ingressOwner->initialContent : !ingress ? "unobserved" : ingress->srv ? "untracked" : "null",
                ingressIdentity.creationHash, ingressIdentity.creationHashKnown, ingressIdentity.upstreamHash, ingressIdentity.hashKnown,
                candidateRule, ruleCount, (draw.explicitPixelSlots[0] & (1ull << slot)) != 0,
                finalView ? finalView->id : Pointer(srv.Get()), unsigned(SrmiTextureFormat(srv.Get(), finalOwner)), unsigned(finalDesc.Format),
                finalIdentity.creationHash, finalIdentity.creationHashKnown, finalIdentity.upstreamHash, finalIdentity.hashKnown,
                !srv ? "null" : finalView ? "game" : SrmiStaticAsset(nullptr, srv.Get()));
        }
    }
    bool SrmiFallback(const char* stage, UINT error = 0, UINT slot = UINT_MAX,
                      const char* reason = nullptr, UINT detail = 0) noexcept
    {
        constexpr UINT sampleLimit = 12;
        if (meshRule != InvalidId && srmiFallbackTraces < sampleLimit && srmiTiming.AdmitFallback(meshFrame))
        {
            ++srmiFallbackTraces;
            LOG_INFO("SRMI draw fallback: pid={} session={} meshFrame={} draw={} rule={} vs={:016X} ps={:016X} first={} count={} stage={} error={} slot={} reason={} detail={}",
                GetCurrentProcessId(), generation, meshFrame, invocation, plan->Programs()[meshRule].name,
                snapshot.vertexShader.hash, snapshot.pixelShader.hash, snapshot.draw.firstIndex, snapshot.draw.indexCount,
                stage, error, slot, reason ? reason : "-", detail);
        }
        return false;
    }
    bool SupportsIndexedInstanced() const noexcept override
    { return capture->hooks.drawIndexedInstanced && capture->hooks.submitRaster; }
    bool SupportsRaster(bool indexed) const noexcept override
    { return capture->hooks.submitRaster && (indexed ? capture->hooks.drawIndexed != nullptr : capture->hooks.draw != nullptr); }
    std::shared_ptr<const Dx11PackageStream> AcquirePackageStream(const Dx11StreamOutputTarget& target,
                                                                  UINT requiredBytes) noexcept override
    {
        const auto game = capture->streamTargets[0];
        if (!game || game.get() != target.owner.get() || !target.buffer || !requiredBytes || requiredBytes % 4 ||
            game->packageProducerSession != generation || target.contentGeneration != game->gpuRevision ||
            !(game->bufferDesc.BindFlags & D3D11_BIND_VERTEX_BUFFER) || game->bufferDesc.MiscFlags ||
            (game->bufferDesc.BindFlags & D3D11_BIND_UNORDERED_ACCESS)) return {};
        if (game->packageStream && game->packageStream->byteWidth >= requiredBytes) return game->packageStream;
        auto* context = capture->context.Get();
        std::uint64_t token = 0;
        if (!EnterInternal(context, token)) return {};
        auto stream = AllocatePackageVertexBuffer(*capture, requiredBytes, D3D11_BIND_STREAM_OUTPUT);
        LeaveInternal(context, token);
        return stream;
    }
    Dx11PhysicalPackageTail PreparePhysicalPackageTail(const Dx11StreamOutputTarget& target,
        UINT nativeBytes, UINT replacementBytes, const Dx11StreamOutputContract& stream) noexcept override
    {
        if (!packageSelection || CurrentGame() != Game::Genshin || meshRule >= plan->Programs().size() ||
            !root.captureConfirmed || replacementBytes <= nativeBytes) return {};
        const auto& game = capture->streamTargets[0];
        if (!game || game.get() != target.owner.get() || !target.buffer || game->Unavailable() ||
            game->readObject != target.object || game->readGeneration != target.deviceGeneration ||
            game->gpuRevision != target.contentGeneration ||
            !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs)) return {};
        D3D11_BUFFER_DESC actual{};
        target.buffer->GetDesc(&actual);
        const auto reject = [&](const char* reason) noexcept -> Dx11PhysicalPackageTail {
            if (physicalTailRejectTraces < 8)
            {
                ++physicalTailRejectTraces;
                LOG_INFO("MI physical package SO tail ineligible: pid={} capture={} session={} frame={} draw={} rule={} object={} reason={} original={} actual={} nativeBytes={} packageBytes={} stride={}",
                    GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, plan->Programs()[meshRule].name,
                    game->readObject, reason, game->originalBufferDesc.ByteWidth, actual.ByteWidth, nativeBytes, replacementBytes, stream.strides[0]);
            }
            return {};
        };
        if (!capture->physicalTailWriteCoverage) return reject("physical-write-coverage");
        if (!game->resizePublication || game->resizePublication != capture->resizeRevision ||
            capture->resizeRevision != contractRevision.load(std::memory_order_acquire) ||
            actual.ByteWidth != target.descriptor.ByteWidth || actual.ByteWidth <= game->originalBufferDesc.ByteWidth)
            return reject("not-resized-by-current-package");
        const auto identity = GameIdentity(*game);
        const auto& resize = game->resize;
        if (!identity.creationHashKnown || identity.creationHash != resize.hash ||
            std::none_of(capture->resizeRules.begin(), capture->resizeRules.end(), [&](const auto& rule) {
                return rule.hash == resize.hash && rule.byteWidth == resize.byteWidth && rule.vertexCount == resize.vertexCount &&
                    rule.byteStride == resize.byteStride && rule.uavStride == resize.uavStride;
            })) return reject("resize-rule-identity");
        ComPtr<ID3D11On12Device> on12;
        if (capture->device.As(&on12) != E_NOINTERFACE) return reject("interop-resource-domain");
        const auto tail = PlanPhysicalPackageTail(game->originalBufferDesc, actual, resize, nativeBytes, replacementBytes, stream);
        return tail ? tail : reject("stream-declaration-or-buffer-range");
    }
    void ReportMeshBindings(Id rule, Id program, UINT command) const noexcept
    {
        constexpr UINT sampledSlots = 8;
        ID3D11ShaderResourceView* pixel[sampledSlots]{};
        ComPtr<ID3D11Buffer> vertex;
        UINT stride = 0, offset = 0;
        capture->context->IAGetVertexBuffers(1, 1, &vertex, &stride, &offset);
        capture->context->PSGetShaderResources(0, sampledSlots, pixel);
        std::string_view vertexName = vertex ? "other" : "null";
        std::array<std::string_view, sampledSlots> material{};
        for (UINT slot = 0; slot < sampledSlots; ++slot) material[slot] = pixel[slot] ? "other" : "null";
        for (Id index = 0; index < plan->Resources().size(); ++index)
        {
            Dx11LeaseView view;
            if (!statics->Get(index, view)) continue;
            if (view.buffer && view.buffer == vertex.Get()) vertexName = plan->Resources()[index].name;
            if (view.srv) for (UINT slot = 0; slot < sampledSlots; ++slot)
                if (view.srv == pixel[slot]) material[slot] = plan->Resources()[index].name;
        }
        for (auto* view : pixel) if (view) view->Release();
        LOG_INFO("MI mesh bindings: session={} frame={} draw={} rule={} program={} command={} vb1={} stride={} offset={} ps0={} ps1={} ps2={} ps3={} ps4={} ps5={} ps6={} ps7={}",
            generation, meshFrame, invocation, plan->Programs()[rule].name, program, command, vertexName, stride, offset,
            material[0], material[1], material[2], material[3], material[4], material[5], material[6], material[7]);
    }
    void ReportBindingFailure(const Dx11ExecutionResult& result, bool indexed, UINT first, UINT count)
    {
        const auto& detail = result.prepared;
        const auto target = detail.failedBinding;
        const bool depth = target.kind == TargetKind::DepthTarget;
        const bool output = depth || target.kind == TargetKind::RenderTarget;
        const std::string_view reason = output && outputFailure.reason ? outputFailure.reason :
            result.bindingReadFailure ? result.bindingReadFailure : "command";
        if (!bindingFailures.Admit({meshRule, detail.program, detail.command, detail.phase, target, reason, result.consumed})) return;
        const auto* source = ExecutionSource(*plan, detail);
        const auto programName = [&](Id id) -> std::string_view {
            return id < plan->Programs().size() ? std::string_view(plan->Programs()[id].name) : "unknown";
        };
        constexpr std::array<std::string_view, 11> slotNames{
            "null", "resource", "vb", "ib", "ps-t", "this", "vs", "ps", "o", "od", "vs-t"};
        const auto kind = static_cast<unsigned>(target.kind);
        const auto slot = kind < slotNames.size() ? slotNames[kind] : "unknown";
        const auto outputSlot = depth ? 8 : target.index;
        const auto view = output && outputSlot < outputViews.size() ? outputViews[outputSlot] : nullptr;
        const auto binding = view ? view->state->binding : Binding{};
        const auto descriptor = view ? view->state->descriptor : outputFailure.view;
        const auto texture = view ? view->state->identity.texture : outputFailure.texture;
        const auto alias = output && outputFailure.alias < plan->Resources().size() ?
            std::string_view(plan->Resources()[outputFailure.alias].name) : "none";
        LOG_WARN("MI selected binding refused: pid={} capture={} session={} frame={} draw={} rule={} vs={:016X} ps={:016X} indexed={} first={} count={} consumed={} program={} phase={} command={} slot={}{} reason={} source={}:{} outputObject={} outputView={} textureFormat={} extent={}x{} mips={} array={} samples={} bind={:X} viewFormat={} viewDimension={} viewMip={} viewSlices={}:{} alias={} suppressed={}",
            GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, programName(meshRule),
            snapshot.vertexShader.hash, snapshot.pixelShader.hash, indexed, first, count, result.consumed,
            programName(detail.program), detail.phase == Phase::Pre ? "pre" : "post", detail.command, slot, target.index, reason,
            source ? PathUtf8(source->file) : "unknown", source ? source->line : 0,
            binding.object, binding.view, unsigned(texture.Format), texture.Width, texture.Height, texture.MipLevels, texture.ArraySize,
            texture.SampleDesc.Count, texture.BindFlags, unsigned(descriptor.format), descriptor.dimension,
            descriptor.mip, descriptor.firstSlice, descriptor.sliceCount, alias, std::exchange(bindingFailures.suppressed, 0));
        if (reason == "check-metadata-provider" && target.index < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT &&
            (target.kind == TargetKind::PixelTexture || target.kind == TargetKind::VertexTexture))
        {
            ComPtr<ID3D11ShaderResourceView> srv;
            if (target.kind == TargetKind::PixelTexture) capture->context->PSGetShaderResources(target.index, 1, &srv);
            else capture->context->VSGetShaderResources(target.index, 1, &srv);
            if (!srv) return;
            D3D11_SHADER_RESOURCE_VIEW_DESC bound{}; srv->GetDesc(&bound);
            ComPtr<ID3D11Resource> resource; srv->GetResource(&resource);
            D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
            if (resource) resource->GetType(&dimension);
            const auto owner = FindGameTag<GameResource>(resource.Get(), ResourceTag);
            const auto viewOwner = FindGameTag<GameView>(srv.Get(), ViewTag);
            const auto identity = owner ? owner->record.Snapshot() : ResourceIdentity{};
            LOG_WARN("MI shader resource check refused: pid={} capture={} session={} frame={} draw={} slot={}{} dimension={} srvDimension={} srvFormat={} ownerGeneration={} object={} view={} mapped={} coverageUnknown={} creationHashKnown={} creationHash={:08X}",
                GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, slot, target.index,
                unsigned(dimension), unsigned(bound.ViewDimension), unsigned(bound.Format), owner ? owner->readGeneration : 0,
                owner ? owner->readObject : 0, viewOwner ? viewOwner->id : 0, owner && owner->Mapped(),
                owner && owner->CoverageUnknown(), identity.creationHashKnown, identity.creationHash);
        }
    }
    std::size_t MeshPoseSlot(const GameResource::MeshWriter& writer) const noexcept
    {
        return Bucket(writer.pose.nativePosition ^ (writer.pose.nativeBlend * 0x9e3779b97f4a7c15ULL) ^ writer.rule, meshPoses.size());
    }
    void WitnessMeshPosition(const GameResource& game) noexcept
    {
        const auto& writer = game.meshWriter;
        if (meshPresentOpen || !writer.pose) return;
        auto& history = meshPoses[MeshPoseSlot(writer)];
        if (history.rule != writer.rule || history.pose != writer.pose) history = {writer.rule, writer.pose, {}, {}};
        history.pending = {game.readObject, writer.revision, writer.frame};
        meshPositionPending = true;
    }
    void InvalidateApmiIdentityHistory() noexcept
    {
        if (commands && !commands->InvalidateConstantIdentities()) accepting = false;
        if (apmiBodyStorage)
            for (Id id = 0; id < plan->ApmiMaterialSnapshots().size(); ++id) apmiBodyStorage[id].published.reset();
    }
    void CompleteMeshPresent(std::uint64_t rendered, bool presented) noexcept
    {
        previousPresentedMeshFrame = presented ? rendered : 0;
        if (!presented) meshPoses = {};
        else if (meshPositionPending)
            for (auto& history : meshPoses) if (history.pending.frame)
            {
                if (history.pending.frame == rendered) history.presented = history.pending;
                history.pending = {};
            }
        meshPositionPending = false;
    }
    bool PreviousPackagePose(const GameResource& game) const noexcept
    {
        const auto& writer = game.meshWriter;
        if (!writer.frame || !writer.pose || meshPresentOpen) return false;
        const auto source = meshSource.lock();
        if (!source || !source->live.load(std::memory_order_acquire)) return false;
        if (writer.frame == previousPresentedMeshFrame) return true;
        const auto& history = meshPoses[MeshPoseSlot(writer)];
        return history.rule == writer.rule && history.pose == writer.pose &&
            history.presented == MeshPositionVersion{game.readObject, writer.revision, writer.frame};
    }
    bool CoversPhysicalPackageTail(const Dx11RetainedBinding& retained, const Dx11RetainedBinding& index,
                                  Dx11PhysicalTailAction action) const noexcept override
    {
        if (!packageSelection || !meshFrame || meshPresentOpen || action.program != meshRule || meshRule >= selectionPrograms.size() ||
            !(selectionPrograms[meshRule] & SelectPackageCheck) || !index.statics || index.statics != statics ||
            index.value.identity.origin != ResourceOrigin::Custom || !index.value.identity.contentKnown) return false;
        const auto* ref = FindGameReference(retained.value.binding);
        if (!ref || !ref->metadata || ref->Buffer() != retained.value.buffer || ref->metadata.get() != retained.game.get()) return false;
        const auto& game = *ref->metadata;
        const auto& tail = game.physicalTail;
        const auto& writer = game.meshWriter;
        if (tail.rule >= selectionPrograms.size() || !(selectionPrograms[tail.rule] & SelectPackageCheck) ||
            writer.rule != tail.rule || writer.session != tail.session || writer.revision != tail.revision ||
            !writer.frame || writer.frame == meshFrame || !writer.draw || writer.begin > tail.begin || writer.end < tail.end ||
            game.packageProducerSession != generation || game.gpuRevision != retained.value.identity.contentGeneration) return false;
        const auto indexSource = statics->SourceId(index.value);
        if (indexSource >= plan->Resources().size()) return false;
        const auto& producerSource = plan->Programs()[tail.rule].source.file;
        if (producerSource != plan->Programs()[meshRule].source.file || producerSource != plan->Resources()[indexSource].source.file) return false;
        const auto& view = retained.value;
        const bool covered = Current(capture->device.Get(), capture->context.Get(), snapshot.epochs) &&
            capture->physicalTailWriteCoverage && !capture->physicalTailWriteCoverageLost && capture->streamCoverage &&
            drawStreamGap == capture->streamBindingGap && game.StreamProofCurrent() &&
            !game.Unavailable() && game.gpuOrdered && view.identity.gpuOrdered && view.identity.origin == ResourceOrigin::Game &&
            tail.begin == game.originalBufferDesc.ByteWidth && tail.end <= game.bufferDesc.ByteWidth;
        return AllowsPhysicalPackageTail(tail, {generation, view.identity.contentGeneration, game.readObject,
            game.readGeneration, drawStreamGap, drawResourceGap, action.begin, action.end, view.binding.stride, view.binding.offset,
            action.selectedCustomIndex, action.actualSavedIa0, action.explicitIa0, covered});
    }
    const char* PackageMeshReadRefusal(const Dx11RetainedBinding& retained, UINT begin, UINT end,
                                      const Dx11RetainedBinding* currentPosition) const noexcept override
    {
        const auto* ref = FindGameReference(retained.value.binding);
        if (!ref || !ref->metadata) return "missing-stream-owner";
        const auto& game = *ref->metadata;
        if (game.packageProducerSession != generation) return nullptr;
        const auto& writer = game.meshWriter;
        if (!writer.Covers(generation, retained.value.identity.contentGeneration, begin, end)) return "writer-version-or-range";
        if (meshFrame && writer.frame == meshFrame)
            return retained.packageStream && retained.packageStream == game.packageStream ? nullptr : "missing-current-stream";
        if (!currentPosition) return "needs-current-primary";
        if (!retained.packageStream || retained.packageStream != game.packageStream || !PreviousPackagePose(game))
            return "not-last-presented-position";
        if (retained.value.binding.stride != currentPosition->value.binding.stride ||
            retained.value.binding.offset != currentPosition->value.binding.offset) return "history-layout-mismatch";
        const auto* current = FindGameReference(currentPosition->value.binding);
        if (!current || !current->metadata || current->metadata.get() == &game) return "missing-distinct-primary";
        const auto& position = current->metadata->meshWriter;
        return position.session == generation && position.frame == meshFrame &&
            position.revision == currentPosition->value.identity.contentGeneration &&
            position.rule == writer.rule && position.pose == writer.pose ? nullptr : "history-producer-mismatch";
    }
    void ObserveMeshRead(const Dx11RetainedBinding& retained, UINT slot, UINT begin, UINT end, const Action& action,
                         bool replacement, Dx11MeshReadOutcome outcome, Dx11MeshReadRange primary, const char* refusal) noexcept override
    {
        if (meshRule == InvalidId) return;
        const auto* ref = FindGameReference(retained.value.binding);
        if (!ref || !ref->metadata) return;
        auto& resource = *ref->metadata;
        auto& writer = resource.meshWriter;
        const auto& attempt = resource.meshAttempt;
        const bool hasWriter = writer.session == generation && writer.rule < meshSamples.size();
        const bool hasAttempt = attempt.session == generation && attempt.rule < meshSamples.size();
        const bool linked = hasWriter &&
            writer.Covers(generation, retained.value.identity.contentGeneration, begin, end);
        const bool sameFrame = linked && meshFrame && meshFrame == writer.frame;
        const auto program = action.program;
        const Id rule = program < selectionPrograms.size() && (selectionPrograms[program] & SelectPackageCheck) ? program : meshRule;
        if (rule >= meshSamples.size()) return;
        auto& sample = meshSamples[rule];
        const bool physicalTail = outcome == Dx11MeshReadOutcome::PhysicalTailSubmitted;
        const bool submitted = physicalTail || outcome == Dx11MeshReadOutcome::Submitted;
        const bool compute = retained.dispatchWriteEnd != 0;
        const bool previousPose = !compute && submitted && replacement && linked && !sameFrame;
        if (!compute && submitted && replacement && sameFrame && slot == 0) WitnessMeshPosition(resource);
        if (submitted && slot == 0) ++sample.meshDraws;
        if (submitted)
        {
            const auto segment = std::find_if(sample.segments.begin(), sample.segments.end(), [&](const auto& entry) {
                return entry.program == InvalidId || (entry.program == program && entry.command == action.command && entry.phase == action.phase);
            });
            if (segment == sample.segments.end()) return;
            if (segment->program == InvalidId) *segment = {program, action.command, action.phase};
            const auto bit = 1u << slot;
            const auto sampleKind = physicalTail ? 5u : compute ? 4u : previousPose ? (writer.frame == previousPresentedMeshFrame ? 2u : 3u) : sameFrame ? 1u : 0u;
            auto& mask = segment->streamSamples[sampleKind];
            if (std::exchange(mask, mask | bit) & bit) return;
        }
        else if (!meshReadFailures.Admit({rule, program, action.command, action.phase, {TargetKind::VertexBuffer, slot}, refusal, false})) return;
        if (compute)
        {
            const auto& write = resource.dispatchWrite;
            LOG_INFO("MI compute mesh read: pid={} capture={} session={} frame={} draw={} rule={} slot={} object={} revision={} bytes={}:{} written={} writerFrame={} isolated={} submitted={} reason={} historyPrimary={}",
                GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, plan->Programs()[rule].name,
                slot, retained.value.binding.object, write.revision, begin, end, retained.dispatchWriteEnd, write.frame,
                replacement, submitted, refusal ? refusal : "none", retained.dispatchHistoryPrimary);
            if (submitted && slot == 0) ReportMeshBindings(rule, program, action.command);
            return;
        }
        const auto reason = submitted ? "submitted" : outcome == Dx11MeshReadOutcome::OutsideWrite ? "outside-write" : "unproven-writer";
        const auto* primaryRef = primary.stream ? FindGameReference(primary.stream->value.binding) : nullptr;
        const auto* primaryWriter = primaryRef && primaryRef->metadata && primaryRef->metadata->meshWriter.session == generation ?
            &primaryRef->metadata->meshWriter : nullptr;
        const auto suppressed = submitted ? 0 : std::exchange(meshReadFailures.suppressed, 0);
        if (!submitted && resource.nativeStreamWrite.revision == retained.value.identity.contentGeneration && resource.nativeStreamWrite.revision)
        {
            const auto& native = resource.nativeStreamWrite;
            LOG_INFO("MI native SO writer: capture={} session={} frame={} consumerDraw={} object={} revision={} api={} gs={:016X} count={} instances={} bounded={} range={}:{}", capture->generation, generation, meshFrame, invocation, retained.value.binding.object, native.revision, native.api, native.shader, native.count, native.instances, native.bounded, native.bounded ? resource.soWriteBegin : 0, native.bounded ? resource.soWriteEnd : 0);
        }
        LOG_INFO("MI mesh read: pid={} capture={} session={} frame={} draw={} rule={} commandProgram={} command={} issued={} object={} rev={} bytes={}:{} published={}:{} writer={} writerFrame={} writerDraw={} sameFrame={} indexFirst={} indexCount={} baseVertex={} slot={} stream={} result={} lastWriter={} lastWriterFrame={} lastWriterDraw={} lastWriterRev={} lastWriterBytes={}:{} attemptRule={} attemptFrame={} attemptDraw={} attemptStage={} previousPose={} previousSource={} refusal={} poseSource={} primaryObject={} primaryRev={} primaryBytes={}:{} primaryWriterFrame={} primaryWriterDraw={} primaryWriterRev={} primaryWriterBytes={}:{} suppressed={}",
            GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, plan->Programs()[rule].name,
            program, action.command, submitted, retained.value.binding.object, retained.value.identity.contentGeneration,
            begin, end, physicalTail ? resource.physicalTail.begin : replacement ? retained.packageWriteBegin : retained.streamWriteBegin,
            physicalTail ? resource.physicalTail.end : replacement ? retained.packageWriteEnd : retained.streamWriteEnd,
            linked ? plan->Programs()[writer.rule].name : "unknown",
            linked ? writer.frame : 0, linked ? writer.draw : 0, sameFrame, action.first, action.count, action.baseVertex,
            slot, physicalTail ? "physical-tail" : replacement ? "replacement" : "original", reason,
            hasWriter ? plan->Programs()[writer.rule].name : "unknown",
            hasWriter ? writer.frame : 0, hasWriter ? writer.draw : 0, hasWriter ? writer.revision : 0,
            hasWriter ? writer.begin : 0, hasWriter ? writer.end : 0, hasAttempt ? plan->Programs()[attempt.rule].name : "unknown",
            hasAttempt ? attempt.frame : 0, hasAttempt ? attempt.draw : 0, hasAttempt ? attempt.stage : "unknown",
            previousPose, previousPresentedMeshFrame, refusal ? refusal : "none", previousPose ? writer.frame : 0,
            primary.stream ? primary.stream->value.binding.object : 0,
            primary.stream ? primary.stream->value.identity.contentGeneration : 0, primary.begin, primary.end,
            primaryWriter ? primaryWriter->frame : 0, primaryWriter ? primaryWriter->draw : 0,
            primaryWriter ? primaryWriter->revision : 0, primaryWriter ? primaryWriter->begin : 0,
            primaryWriter ? primaryWriter->end : 0, suppressed);
        if (submitted && slot == 0) ReportMeshBindings(rule, program, action.command);
    }
    bool StableForInvocation(const Dx11PipelineBinding& pipeline) const noexcept override
    { return capture->coverage && capture->creations && Current(capture->device.Get(), capture->context.Get(), pipeline.epochs); }

    bool RetainStreamOutput(Dx11StreamOutputBinding& out) const noexcept override
    {
        out = {};
        if (!capture->streamCoverage || drawStreamGap != capture->streamBindingGap ||
            !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs)) return false;
        out.revision = capture->streamRevision;
        for (UINT slot = 0; slot < capture->streamTargets.size(); ++slot)
        {
            const auto& game = capture->streamTargets[slot];
            if (!game) continue;
            if (!game->gpuBuffer || game->soGap != drawStreamGap || !game->soCursorKnown || game->Unavailable() ||
                game->readGeneration != capture->generation || game->soCursorUpper > game->bufferDesc.ByteWidth) return false;
            out.mask |= 1u << slot;
            const auto& native = capture->streamBuffers[slot];
            out.targets[slot] = {game, native.Get(), game->bufferDesc, game->readObject,
                game->readGeneration, game->soCursorUpper, game->gpuRevision, capture->streamOffsets[slot], native};
        }
        return true;
    }
    bool RetainVertexRead(ID3D11Resource* resource, ID3D11ShaderResourceView* view,
                          Dx11VertexReadLease& out) const noexcept override
    {
        return RetainReader(resource, view, nullptr, out);
    }
    bool RetainRasterConstant(ID3D11Buffer* buffer, Dx11VertexReadLease& out) const noexcept override
    {
        return RetainReader(buffer, nullptr, buffer, out);
    }
    bool CurrentConstantIdentity(Target target, std::uint64_t& value) const noexcept override
    {
        if (!plan->Touches().apmiConstantIdentity || !ApmiFrame() || root.active.get() != this ||
            root.loaded != contractRevision.load(std::memory_order_acquire)) return false;
        ComPtr<ID3D11Buffer> buffer;
        if (!ReadDx11RasterConstant(capture->context.Get(), target, buffer)) return false;
        if (!buffer) { value = 0; return true; }
        const auto owner = FindGameResource(buffer.Get(), capture->generation);
        if (!owner || !owner->buffer || !owner->readObject || !PureConstantBuffer(owner->bufferDesc)) return false;
        value = owner->readObject;
        return true;
    }
    bool RetainReader(ID3D11Resource* resource, ID3D11ShaderResourceView* view, ID3D11Buffer* boundConstant,
                      Dx11VertexReadLease& out) const noexcept
    {
        out = {};
        vertexReaderRefusal = nullptr;
        vertexReaderObject = 0;
        const auto refuse = [&](const char* reason) noexcept { vertexReaderRefusal = reason; return false; };
        if (!resource || !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs))
            return refuse("capture or draw epoch is no longer current");
        auto game = FindGameTag<GameResource>(resource, ResourceTag);
        if (!game)
        {
            if (!boundConstant) return refuse("resource has no creation tag");
            D3D11_BUFFER_DESC desc{};
            boundConstant->GetDesc(&desc);
            if (!PureConstantBuffer(desc)) return refuse("untagged binding is not a pure constant buffer");
            try
            {
                // GPU reads retain the actual binding. This tag records write
                // coverage from now on and carries no CPU image or hash.
                game = std::make_shared<GameResource>();
                game->buffer = game->vertexReadOnly = true;
                game->bufferDesc = desc;
                game->readObject = Ids();
                game->readGeneration = capture->generation;
                game->boundConstant = true;
                game->dynamicConstant = desc.Usage == D3D11_USAGE_DYNAMIC;
                if (!AttachGameTag(boundConstant, ResourceTag, game))
                    return refuse("could not register the bound constant for write observation");
            }
            catch (...) { return refuse("could not allocate the bound constant owner"); }
        }
        if (game->readGeneration != capture->generation || !game->readObject) return refuse("resource tag has stale generation or invalid owner");
        vertexReaderObject = game->readObject;
        if (game->boundConstant && !boundConstant)
            return refuse("resource was qualified only for its original raster constant binding");
        if (game->Mapped()) return refuse("resource is still mapped");
        if (game->CoverageUnknown()) return refuse("resource write coverage is unknown");
        if (game->UsesDynamicMap() && !game->dynamicMap.Readable())
            return refuse("dynamic buffer has not completed a covered Map/Unmap");
        if (!(game->vertexReadOnly || (game->gpuBuffer && GameIdentity(*game).gpuOrdered && capture->streamCoverage)))
            return refuse("creation or GPU write ordering did not qualify the resource for reading");
        for (const auto& output : capture->streamTargets) if (output == game) return refuse("resource is an active stream output");
        out.nativeResource = resource;
        out.resource = resource;
        if (game->buffer) out.buffer = static_cast<ID3D11Buffer*>(resource);
        else out.texture = static_cast<ID3D11Texture2D*>(resource);
        out.object = game->readObject; out.generation = game->readGeneration; out.gpuOrdered = game->gpuBuffer && GameIdentity(*game).gpuOrdered;
        out.bufferDesc = game->bufferDesc; out.textureDesc = game->textureDesc;
        if (view)
        {
            const auto actual = FindGameView(view, capture->generation);
            if (!actual || actual->resource != game) return refuse("view tag does not own the bound resource");
            out.nativeView = view; out.srv = view; out.owner = actual;
        }
        else out.owner = game;
        return true;
    }
    void ReportAdmission()
    {
        if (std::exchange(pendingPipelineDrawFailures, false))
            for (Id rule = 0; rule < meshSamples.size(); ++rule)
            {
                auto& failures = meshSamples[rule].pipelineFailures;
                const auto emit = [&](const PipelineDrawFailure& sample) {
                    LOG_WARN("MI component pipeline refused: pid={} capture={} session={} frame={} draw={} rule={} reason={} stage={} vs={:016X} vsObject={} vsGeneration={} vsSource={} ps={:016X} psObject={} psGeneration={} psSource={}",
                        GetCurrentProcessId(), capture->generation, generation, sample.frame, sample.draw, plan->Programs()[rule].name,
                        PipelineRefusalKindName(sample.kind), PipelineFailureStageName(sample.stage), sample.vertex.hash,
                        sample.vertex.object, sample.vertex.generation, ShaderSourceStatusName(sample.vertexSource),
                        sample.pixel.hash, sample.pixel.object, sample.pixel.generation, ShaderSourceStatusName(sample.pixelSource));
                };
                if (std::exchange(failures.pendingPreparation, false)) emit(failures.firstPreparation);
                if (std::exchange(failures.pendingIdentity, false)) emit(failures.firstIdentity);
            }
        auto& a=admission;
        auto& ib = indexAdmission;
        const bool stopped = !accepting && !std::exchange(a.reportedStop, !accepting);
        ++a.presents;
        const bool reportIndex = ib.last != IndexAdmission::Count && (!ib.reported || a.presents%600==0);
        if (!stopped && (!invocation || !accepting || (a.reported && a.presents%600!=0 && !reportIndex))) return;
        a.reported=true;
        if (packageSelection && plan->Touches().apmiSkin)
            LOG_INFO("APMI call totals: pid={} session={} thread={} draws={} indexRangeMiss={} rasterShaderPairs={} packageLayoutGet={} ingressVsSrvGet={} ingressPsSrvGet={} preSnapshotCreateBuffer={} preSnapshotCreateSrv={} apmiFrameUnavailable={}",
                GetCurrentProcessId(), generation, thread, invocation, a.rangeMisses, a.shaderPairs, a.packageLayoutGets,
                a.packageVsSrvGets, a.packagePsSrvGets, a.preSnapshotCreates.buffers, a.preSnapshotCreates.srvs, a.apmiFrameUnavailable);
        LOG_INFO("MI admission: pid={} capture={} session={} thread={} draws={} probes={} null={} hashes={} misses={} candidates={} pipelineMissing={} failures(view,resource,unavailable,content,hash,identity)={},{},{},{},{},{} lastFailure={} expected={:08X} lastMiss={:08X} lastHashKnown={} lastContentKnown={} lastCaptured={} usage={} mips={} array={} bind={} misc={} format={} extent={}x{} initialContent={} indexBytes={} captureExhausted={} captureOpaque={} accepting={} quarantined={} timeKnown={} matched={} executed={} rejectedCreationHits={} lastRejectedCreationHit={:08X}",
            GetCurrentProcessId(),capture->generation,generation,thread,invocation,
            a.probes,a.nulls,a.hashes,a.misses,a.candidates,a.pipelineMissing,
            a.failures[0],a.failures[1],a.failures[2],a.failures[3],a.failures[4],a.failures[5],a.lastFailure,
            a.expectedHash,a.lastMissHash,a.lastIdentity.hashKnown,a.lastIdentity.contentKnown,a.capturedInput,
            unsigned(a.lastTexture.Usage),a.lastTexture.MipLevels,a.lastTexture.ArraySize,a.lastTexture.BindFlags,
            a.lastTexture.MiscFlags,unsigned(a.lastTexture.Format),a.lastTexture.Width,a.lastTexture.Height,
            a.initialContent,capture->gameBudget->indexBytes.load(),capture->exhausted,capture->opaque,accepting,quarantined,
            drawFrameTimeKnown,root.observation.matched,root.observation.executed,
            a.rejectedCreationHits,a.lastRejectedCreationHit);
        LOG_INFO("MI pipeline cache: pid={} capture={} session={} ready={} replacements={} refusals={} shaderBytes={}/{}",
            GetCurrentProcessId(), capture->generation, generation,
            std::count_if(pipelines.entries.begin(), pipelines.entries.end(), [](const auto& pair) { return bool(pair.second.pipeline); }),
            pipelines.replacements, pipelines.refusals, RetainedShaderSourceBytes(), GimiShaderSourceBudget);
        if (selectedRaster.candidates)
            LOG_INFO("MI selected raster totals: pid={} capture={} session={} candidates={} submitted={} pipelineMiss={} pipelineRefused={} executorRefused={} lastError={} lastPrepare={} lastVS={:016X} lastPS={:016X}",
                GetCurrentProcessId(), capture->generation, generation, selectedRaster.candidates, selectedRaster.submitted,
                selectedRaster.pipelineMiss, selectedRaster.pipelineRefused, selectedRaster.executorRefused,
                selectedRaster.lastError, selectedRaster.lastPrepare, selectedRaster.lastVs, selectedRaster.lastPs);
        for (Id rule = 0; rule < meshSamples.size(); ++rule)
        {
            const auto& sample = meshSamples[rule];
            if (!sample.matched && !sample.meshDraws) continue;
            LOG_INFO("MI mesh totals: pid={} session={} rule={} matched={} submitted={} meshDraws={} skipOnly={} packetBusy={} pipelineMiss={} executionRefused={} lastExecutionError={} vertexBindingMiss={} indexBindingMiss={} indexWindowMiss={} pipelineRefused={} pipelineIdentityMiss={} nativeJournalArmed={} nativeSnapshotOriginals={}",
                GetCurrentProcessId(), generation, plan->Programs()[rule].name, sample.matched, sample.submitted,
                sample.meshDraws, sample.skipped, sample.busy, sample.pipelineMiss, sample.refused, unsigned(sample.failure),
                sample.vertexBindingMiss, sample.indexBindingMiss, sample.indexWindowMiss,
                sample.pipelineFailures.preparation, sample.pipelineFailures.identity, sample.nativeJournalArmed, sample.nativeSnapshotOriginals);
        }
        if (stopped)
            LOG_WARN("MI session stopped accepting: pid={} capture={} session={}: {}",
                GetCurrentProcessId(), capture->generation, generation, root.observation.message);
        if (reportIndex)
        {
            ib.reported = true;
            LOG_INFO("MI index admission: pid={} capture={} session={} counts(null,untagged,old-generation,invalid-identity,retention,invalid-binding,no-hash,miss,hit)={},{},{},{},{},{},{},{},{} last={} first={} count={} expected={:08X} actual={:08X} ownerGeneration={} bytes={} usage={} bind={} cpu={} misc={} format={} offset={} creation={} contentKnown={}",
                GetCurrentProcessId(),capture->generation,generation,ib.counts[0],ib.counts[1],ib.counts[2],ib.counts[3],
                ib.counts[4],ib.counts[5],ib.counts[6],ib.counts[7],ib.counts[8],unsigned(ib.last),ib.first,ib.count,
                ib.expected,ib.actual,ib.ownerGeneration,ib.desc.ByteWidth,unsigned(ib.desc.Usage),ib.desc.BindFlags,
                ib.desc.CPUAccessFlags,ib.desc.MiscFlags,ib.format,ib.offset,ib.creation,ib.contentKnown);
            const auto& desc = ib.firstUntagged;
            if (desc.ByteWidth)
                LOG_INFO("MI first untagged index descriptor: pid={} capture={} session={} bytes={} usage={} bind={} cpu={} misc={} stride={}",
                    GetCurrentProcessId(),capture->generation,generation,desc.ByteWidth,unsigned(desc.Usage),desc.BindFlags,
                    desc.CPUAccessFlags,desc.MiscFlags,desc.StructureByteStride);
        }
    }
    void BindingFailure(unsigned reason, const GameResource* owner = nullptr) const noexcept
    {
        ++admission.failures[reason]; admission.lastFailure = reason;
        admission.lastIdentity = owner ? GameIdentity(*owner) : ResourceIdentity{};
        admission.lastTexture = owner ? owner->textureDesc : D3D11_TEXTURE2D_DESC{};
        admission.capturedInput = owner && owner->capturedInput;
        admission.initialContent = owner ? owner->initialContent : "none";
    }
    bool DescribeCapturedInput(const GameResource& owner, ResourceIdentity& identity, bool diagnose) const noexcept
    {
        if (owner.Unavailable()) { if (diagnose) BindingFailure(2, &owner); return false; }
        identity = GameIdentity(owner);
        if ((!owner.capturedInput || !identity.contentKnown) &&
            !(identity.gpuOrdered && capture->streamCoverage) && !owner.HasDispatchWrite(generation, meshFrame))
        { if (diagnose) BindingFailure(3, &owner); return false; }
        if (!identity.hashKnown) { if (diagnose) BindingFailure(4, &owner); return false; }
        return true;
    }
    bool ResourceBinding(const std::shared_ptr<GameResource>& owner, Binding& out, bool diagnose = false) const noexcept
    {
        out = {};
        if (!owner) { if (diagnose) BindingFailure(1); return false; }
        ResourceIdentity r;
        if (!DescribeCapturedInput(*owner, r, diagnose)) return false;
        out.object = r.object; out.generation = r.deviceGeneration;
        if (r.kind == IdentityKind::Buffer) out.byteSize = r.buffer.ByteWidth;
        return true;
    }
    bool PreviousDispatchVertex(const GameResource& previous, Binding& out, UINT stride, UINT offset) const noexcept
    {
        if (CurrentGame() != Game::StarRail || !packageSelection || !snapshot.drawIndexed || meshPresentOpen ||
            !meshFrame || previousPresentedMeshFrame == meshFrame || !previous.HasDispatchWrite(generation, previousPresentedMeshFrame) ||
            !previous.dispatchWrite.isolated || !previous.dispatchStream || stride != previous.dispatchWrite.stride)
            return false;
        const auto source = meshSource.lock();
        if (!source || !source->live.load(std::memory_order_acquire)) return false;
        const auto identity = GameIdentity(previous);
        if (!identity.hashKnown || identity.deviceGeneration != capture->generation || offset > identity.buffer.ByteWidth) return false;
        Binding current;
        if (!ReadBinding({TargetKind::VertexBuffer, 0}, current, false) || current.object == previous.readObject ||
            stride != current.stride || offset != current.offset) return false;
        const auto* primary = FindGameReference(current);
        if (!primary || !primary->metadata->HasDispatchWrite(generation, meshFrame) || !primary->metadata->dispatchWrite.isolated ||
            !primary->metadata->dispatchStream || primary->metadata->dispatchWrite.meshInputs != previous.dispatchWrite.meshInputs)
            return false;
        out = {identity.object, 0, identity.deviceGeneration, stride, offset, 0, identity.buffer.ByteWidth};
        previousDispatchVertex = out;
        dispatchHistoryPrimary = current.object;
        return true;
    }
    bool CurrentMetadataBinding(Target target, Binding& out) const noexcept override
    { return MetadataForDraw(target, out, nullptr); }
    bool CurrentCheckBinding(Target target, Binding& out, bool& noCandidates) const noexcept override
    { noCandidates = false; return MetadataForDraw(target, out, &noCandidates); }
    bool CheckUnregistered(ID3D11Resource* resource, bool* noCandidates) const noexcept
    {
        // A Check sees the candidate registry for an actual operand. Missing
        // registration is distinct from an existing but invalid/stale tag.
        if (!noCandidates || !resource || FindGameTag<GameResource>(resource, ResourceTag)) return false;
        ComPtr<ID3D11Device> device;
        resource->GetDevice(&device);
        if (device.Get() != capture->device.Get()) return false;
        *noCandidates = true;
        return true;
    }
    RasterTextures::Slot GetRasterTexture(Target target) const noexcept
    {
        const bool vertex = target.kind == TargetKind::VertexTexture;
        if (reuseRasterTextures)
            if (const auto* original = (vertex ? vertexTextures : pixelTextures).Find(target.index)) return *original;
        RasterTextures::Slot actual;
        if (vertex) capture->context->VSGetShaderResources(target.index, 1, actual.srv.GetAddressOf());
        else capture->context->PSGetShaderResources(target.index, 1, actual.srv.GetAddressOf());
        actual.view = FindGameTag<GameView>(actual.srv.Get(), ViewTag);
        return actual;
    }
    void CapturePackageTextures(const PackageDrawInputs& inputs) noexcept
    {
        RasterTextures::Mask pixels{}, vertices{};
        for (unsigned i = 0; i < ingressCount; ++i)
        {
            const auto target = ingresses[i];
            if ((target.kind != TargetKind::PixelTexture && target.kind != TargetKind::VertexTexture) || !inputs.Uses(target)) continue;
            auto& mask = target.kind == TargetKind::VertexTexture ? vertices : pixels;
            mask[target.index / 64] |= 1ull << (target.index % 64);
        }
        admission.packagePsSrvGets += pixelTextures.Capture(capture->context.Get(), false, pixels);
        admission.packageVsSrvGets += vertexTextures.Capture(capture->context.Get(), true, vertices);
        reuseRasterTextures = true;
    }
    bool PackageIngressHash(Target target, std::uint32_t& hash) const noexcept
    {
        ResourceIdentity identity;
        if (target.kind == TargetKind::PixelTexture || target.kind == TargetKind::VertexTexture)
        {
            const auto* input = (target.kind == TargetKind::PixelTexture ? pixelTextures : vertexTextures).Find(target.index);
            if (!input) return false;
            if (!input->srv) { ++admission.nulls; return false; }
            if (!input->view || input->view->resource->readGeneration != capture->generation)
            { ++admission.probes; BindingFailure(0); return false; }
            const auto& game = *input->view->resource;
            // An SRV is retained by the invocation snapshot. A miss does not
            // need GetResource or a bindable lease. Buffer views still need the
            // full read checks for their byte range and outstanding writers.
            if (!game.buffer)
            {
                ++admission.probes;
                if (game.Unavailable()) { BindingFailure(2, &game); return false; }
                identity = GameIdentity(game);
                if (!game.capturedInput || (!identity.contentKnown && !identity.stableTextureCreationHash))
                { BindingFailure(3, &game); return false; }
                if (!identity.hashKnown) { BindingFailure(4, &game); return false; }
                if (identity.kind != IdentityKind::Texture2D ||
                    identity.knowledge != Knowledge::Known || identity.origin != ResourceOrigin::Game ||
                    identity.object != game.readObject || identity.deviceGeneration != capture->generation) return false;
                hash = identity.upstreamHash;
                return true;
            }
        }
        Binding binding;
        if (!ReadBinding(target, binding, false) || !binding.object ||
            !Identity(const_cast<Session*>(this), binding, identity) || identity.knowledge != Knowledge::Known ||
            !identity.hashKnown || identity.origin != ResourceOrigin::Game) return false;
        hash = identity.upstreamHash;
        return true;
    }
    bool MetadataForDraw(Target target, Binding& out, bool* noCandidates) const noexcept
    {
        out={};
        if (!Current(capture->device.Get(),capture->context.Get(),snapshot.epochs)) return false;
        if (target.kind==TargetKind::VertexBuffer && target.index<GimiVertexSlots)
        {
            ComPtr<ID3D11Buffer> buffer; UINT stride=0,offset=0;
            capture->context->IAGetVertexBuffers(target.index,1,&buffer,&stride,&offset);
            if (!buffer) return true;
            const auto game=FindGameTag<GameResource>(buffer.Get(), ResourceTag);
            if (!game) return CheckUnregistered(buffer.Get(), noCandidates);
            const bool bufferUnavailable = (hasPackageRasterShaders && CurrentGame() == Game::AzurPromilia) ? game->Mapped() : game->Unavailable();
            if (game->readGeneration != capture->generation || !game->buffer || bufferUnavailable || !game->readObject ||
                !(game->bufferDesc.BindFlags&D3D11_BIND_VERTEX_BUFFER) || offset>game->bufferDesc.ByteWidth) return false;
            out={game->readObject,0,game->readGeneration,stride,offset,0,game->bufferDesc.ByteWidth};
            return PinGameResource(buffer.Get(), game, out);
        }
        if ((target.kind==TargetKind::PixelTexture || target.kind==TargetKind::VertexTexture) && target.index<128)
        {
            const auto actual = GetRasterTexture(target);
            const auto& [srv, view] = actual;
            if (!srv) return true;
            if (!view)
            {
                if (!noCandidates) return false;
                ComPtr<ID3D11Device> viewDevice;
                srv->GetDevice(&viewDevice);
                if (viewDevice.Get() != capture->device.Get()) return false;
                ComPtr<ID3D11Resource> resource;
                srv->GetResource(&resource);
                if (!resource) return false;
                const auto game = FindGameTag<GameResource>(resource.Get(), ResourceTag);
                if (!game) { *noCandidates = true; return true; }
                if (game->buffer || game->readGeneration != capture->generation || game->Unavailable() || !game->readObject)
                    return false;
                out = {game->readObject, 0, game->readGeneration};
                return PinGameResource(resource.Get(), game, out);
            }
            if (view->resource->readGeneration != capture->generation || view->resource->Unavailable()) return false;
            const auto& game=*view->resource;
            out={game.readObject,view->id,game.readGeneration,0,0,static_cast<std::uint32_t>(view->format),game.buffer ? game.bufferDesc.ByteWidth : 0};
            return PinGameView(srv.Get(), view, out);
        }
        return CurrentBinding(target,out);
    }
    bool DescribeProperty(Target target, Binding binding, ResourceProperty property, float& value) const noexcept override
    {
        if (!Current(capture->device.Get(),capture->context.Get(),snapshot.epochs) || !binding.object || binding.generation!=capture->generation) return false;
        GameReference retained;
        const auto* ref = GetGameReference(binding, retained);
        if (!ref)
        {
            Dx11LeaseView owned;
            if (!statics || !statics->Resolve(binding, owned)) return false;
            switch (property)
            {
            case ResourceProperty::Size:
                if (owned.identity.kind != IdentityKind::Buffer || !binding.byteSize) return false;
                value = static_cast<float>(binding.byteSize); return true;
            case ResourceProperty::Offset:
                if (owned.identity.kind != IdentityKind::Buffer) return false;
                value = static_cast<float>(binding.offset); return true;
            case ResourceProperty::Stride:
                if (target.kind != TargetKind::VertexBuffer || !binding.stride) return false;
                value = static_cast<float>(binding.stride); return true;
            case ResourceProperty::Format:
                if (target.kind != TargetKind::IndexBuffer || !binding.format) return false;
                value = static_cast<float>(binding.format); return true;
            default: return false;
            }
        }
        const auto& game = ref->metadata;
        const bool unavailable = (hasPackageRasterShaders && CurrentGame() == Game::AzurPromilia && game->buffer) ? game->Mapped() : game->Unavailable();
        if (unavailable) return false;
        if (property==ResourceProperty::Stride)
        {
            if (target.kind!=TargetKind::VertexBuffer || !binding.stride) return false;
            if (!game->buffer || game->bufferDesc.ByteWidth!=binding.byteSize) return false;
            value=static_cast<float>(binding.stride); return true;
        }
        if (property==ResourceProperty::Size)
        {
            if (!game->buffer || game->bufferDesc.ByteWidth!=binding.byteSize) return false;
            value=static_cast<float>(binding.byteSize); return true;
        }
        if (property==ResourceProperty::Offset)
        {
            if (!game->buffer) return false;
            value=static_cast<float>(binding.offset); return true;
        }
        if (target.kind==TargetKind::IndexBuffer && property==ResourceProperty::Format)
        {
            if (!game->buffer || !binding.format) return false;
            value=static_cast<float>(binding.format); return true;
        }
        const auto& view = ref->view;
        if (game->buffer || !view || view->format!=binding.format) return false;
        const auto& desc=game->textureDesc;
        switch (property)
        {
        case ResourceProperty::Width: value=static_cast<float>(desc.Width); return true;
        case ResourceProperty::Height: value=static_cast<float>(desc.Height); return true;
        case ResourceProperty::Format: value=static_cast<float>(view->format==DXGI_FORMAT_UNKNOWN ? desc.Format : view->format); return true;
        case ResourceProperty::Mips: value=static_cast<float>(desc.MipLevels); return true;
        default:return false;
        }
    }
    bool PrepareBufferClear(Binding binding, Dx11LeaseView& view) const noexcept override
    { return buffers && buffers->CanClear(binding,view); }
    std::shared_ptr<Dx11BufferCompute> BufferComputeOwner() const noexcept override { return buffers; }
    bool ReadBufferScalar(Binding binding, Id scalar, float& value) noexcept override
    {
        if (!buffers || !accepting || quarantined || GetCurrentThreadId()!=thread || !capture->coverage || capture->opaque || capture->exhausted) return false;
        Packet* packet=nullptr;
        for (auto& candidate:packets) if (candidate.state==PacketState::Empty) { packet=&candidate; break; }
        if (!packet) return false; // no GPU copy without a retained failure owner
        try
        {
            const auto invocation=Ids();
            std::uint64_t nesting=0;
            if (!EnterInternal(capture->context.Get(),nesting)) return false;
            struct LeaveRead { Session& s; std::uint64_t n; ~LeaveRead() { s.LeaveInternal(s.capture->context.Get(),n); } } leave{*this,nesting};
            if (!InternalActive(capture->context.Get())) return false;
            packet->bufferRead=buffers; packet->ticket=invocation; packet->state=PacketState::Reserved;
            const auto read=buffers->ReadScalar(capture->context.Get(),binding,scalar,invocation,value);
            if (read.ready || !read.issued) *packet={}; // successful Map proves this exact copy complete
            else { packet->state=PacketState::Unsealed; presentNeeded.store(true,std::memory_order_release); }
            return read.ready;
        }
        catch (...) { if (packet->state!=PacketState::Empty) packet->state=PacketState::Quarantine; return false; }
    }
    static bool NativeStore(void* raw, Binding binding, Id scalar, float& value) noexcept
    { return static_cast<Session*>(raw)->ReadBufferScalar(binding,scalar,value); }
    bool CurrentBinding(Target target, Binding& out) const noexcept override
    { return ReadBinding(target, out, false); }
    bool ReadBinding(Target target, Binding& out, bool diagnoseIndex, const char** vertexFailure = nullptr) const noexcept
    {
        out = {};
        switch (target.kind)
        {
        case TargetKind::Null: return true;
        case TargetKind::VertexBuffer:
        {
            if (target.index >= GimiVertexSlots) return false;
            if (!vertexKnown[target.index])
            {
                ComPtr<ID3D11Buffer> vb; UINT stride = 0, offset = 0;
                capture->context->IAGetVertexBuffers(target.index, 1, &vb, &stride, &offset);
                if (vb)
                {
                    const auto owner = FindGameResource(vb.Get(), capture->generation);
                    if (!ResourceBinding(owner, out) &&
                        (target.index != DispatchHistoryVertexSlot || !owner || !PreviousDispatchVertex(*owner, out, stride, offset)))
                    {
                        if (vertexFailure) *vertexFailure = "resource-identity";
                        return false;
                    }
                    if (!PinGameResource(vb.Get(), owner, out))
                    {
                        if (vertexFailure) *vertexFailure = "resource-retention";
                        return false;
                    }
                }
                out.stride = stride; out.offset = offset;
                auto& self = *const_cast<Session*>(this);
                Dx11RetainedBinding lease;
                if (!ResolveGame(out, lease))
                {
                    if (vertexFailure) *vertexFailure = "resolve-read-lease";
                    return false;
                }
                self.snapshot.vertices[target.index] = out;
                self.snapshot.vertexIdentities[target.index] = lease.value.identity;
                self.vertexKnown[target.index] = true;
            }
            out = snapshot.vertices[target.index]; return true;
        }
        case TargetKind::IndexBuffer:
        {
            if (target.index) return false;
            if (!indexKnown)
            {
                ComPtr<ID3D11Buffer> ib; DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; UINT offset = 0;
                capture->context->IAGetIndexBuffer(&ib, &format, &offset);
                auto& diagnostic = indexAdmission;
                const auto fail = [&](IndexAdmission reason) noexcept {
                    if (diagnoseIndex)
                    {
                        diagnostic.last = reason;
                        ++diagnostic.counts[static_cast<unsigned>(reason)];
                    }
                    return false;
                };
                if (diagnoseIndex)
                {
                    diagnostic.desc = {}; diagnostic.ownerGeneration = 0;
                    diagnostic.actual = 0; diagnostic.contentKnown = false;
                    diagnostic.creation = "none";
                    diagnostic.format = unsigned(format); diagnostic.offset = offset;
                }
                // Metadata admission is separate from ResolveGame's strict
                // content/read lease. Always use this invocation's real getter.
                if (ib)
                {
                    const auto owner = FindGameTag<GameResource>(ib.Get(), ResourceTag);
                    if (diagnoseIndex)
                    {
                        // Only untracked eligible IBs need GetDesc, and only
                        // for the first occurrence of this diagnostic class.
                        if (owner)
                        {
                            diagnostic.desc = owner->bufferDesc; diagnostic.ownerGeneration = owner->readGeneration;
                            diagnostic.creation = owner->initialContent;
                        }
                        else if (!diagnostic.counts[static_cast<unsigned>(IndexAdmission::Untagged)])
                            ib->GetDesc(&diagnostic.firstUntagged);
                    }
                    if (!owner) return fail(IndexAdmission::Untagged);
                    if (owner->readGeneration != capture->generation) return fail(IndexAdmission::OldGeneration);
                    if (!owner->buffer) return fail(IndexAdmission::InvalidIdentity);
                    const auto identity = GameIdentity(*owner);
                    if (identity.knowledge != Knowledge::Known || identity.kind != IdentityKind::Buffer ||
                        !identity.object || !identity.descriptorGeneration || identity.deviceGeneration != capture->generation)
                        return fail(IndexAdmission::InvalidIdentity); // a non-null unknown IB must not become KnownNull
                    out.object = identity.object; out.generation = identity.deviceGeneration;
                    out.byteSize = identity.buffer.ByteWidth;
                    if (!PinGameResource(ib.Get(), owner, out)) return fail(IndexAdmission::Retention);
                }
                out.format = format; out.offset = offset;
                Dx11RetainedBinding lease;
                if (!DescribeGameIndex(out, lease)) return fail(IndexAdmission::InvalidBinding);
                auto& self = *const_cast<Session*>(this);
                self.snapshot.indexBinding = out; self.snapshot.indexIdentity = lease.value.identity;
                self.indexKnown = true;
            }
            out = snapshot.indexBinding; return true;
        }
        case TargetKind::VertexShader:
        case TargetKind::PixelShader:
        {
            const auto& sh = target.kind == TargetKind::VertexShader ? snapshot.vertexShader : snapshot.pixelShader;
            if (sh.knowledge == Knowledge::Unknown) return false;
            out.object = sh.object; out.generation = sh.generation; return true;
        }
        case TargetKind::RenderTarget:
        case TargetKind::DepthTarget:
        {
            outputFailure = {};
            const bool depth = target.kind == TargetKind::DepthTarget;
            if (depth ? target.index != 0 : target.index >= 8) return false;
            const auto slot = depth ? 8 : target.index;
            if (!Current(capture->device.Get(), capture->context.Get(), snapshot.epochs))
            { outputFailure.reason = "output-view-epoch"; return false; }
            if (outputKnown[slot])
            {
                if (const auto& view = outputViews[slot]) out = view->state->binding;
                return true;
            }
            ComPtr<ID3D11RenderTargetView> rtv;
            ComPtr<ID3D11DepthStencilView> dsv;
            // OM's getter addresses RTVs from slot zero. Release ALL returned refs.
            if (depth) capture->context->OMGetRenderTargets(0, nullptr, &dsv);
            else
            {
                ID3D11RenderTargetView* actual[8]{};
                capture->context->OMGetRenderTargets(target.index + 1, actual, nullptr);
                rtv.Attach(actual[target.index]);
                for (UINT i = 0; i < target.index; ++i) if (actual[i]) actual[i]->Release();
            }
            if (!dsv && !rtv) { outputKnown[slot] = true; return true; }
            auto view = RetainOutputView(capture->device.Get(), capture->generation, rtv, dsv, outputFailure);
            if (!view) return false;
            if (view->rtv.Get() != rtv.Get() || view->dsv.Get() != dsv.Get() ||
                view->state->descriptor.depth != depth || view->state->binding.generation != capture->generation)
            { outputFailure.reason = "output-view-identity"; return false; }
            outputFailure = {};
            out = view->state->binding; outputViews[slot] = std::move(view); outputKnown[slot] = true; return true;
        }
        case TargetKind::PixelTexture: case TargetKind::VertexTexture:
        {
            const bool vertex = target.kind == TargetKind::VertexTexture;
            auto& self = *const_cast<Session*>(this);
            auto& known = vertex ? self.vertexTextureKnown : self.pixelKnown;
            auto& bindings = vertex ? self.vertexTextureBindings : self.pixelBindings;
            if (target.index >= known.size()) return false;
            if (known[target.index]) { out = bindings[target.index]; return true; }
            // At most once per queried stage/slot, no 128-slot resource scan.
            const auto actual = GetRasterTexture(target);
            if (actual.srv)
            {
                const auto& view = actual.view;
                const bool diagnose=std::any_of(ingresses.begin(),ingresses.begin()+ingressCount,
                    [&](Target ingress){return ingress.kind==target.kind && ingress.index==target.index;});
                if (diagnose) ++admission.probes;
                if (!view || view->resource->readGeneration != capture->generation)
                { if (diagnose) BindingFailure(0); return false; }
                if (!ResourceBinding(view->resource, out, diagnose))
                {
                    const auto& identity = admission.lastIdentity;
                    if (diagnose && identity.kind == IdentityKind::Texture2D && identity.creationHashKnown &&
                        std::any_of(selectedOverrides.begin(),selectedOverrides.begin()+selectedCount,[&](const SelectedOverride& entry) {
                            const auto ingress = ingresses[entry.ingress];
                            return ingress.kind == target.kind && ingress.index == target.index &&
                                entry.spec->hash == identity.creationHash;
                        }))
                    {
                        ++admission.rejectedCreationHits;
                        admission.lastRejectedCreationHit = identity.creationHash;
                    }
                    return false;
                }
                out.view = view->id; out.format = view->format;
                if (!PinGameView(actual.srv.Get(), view, out)) return false;
            }
            else if (std::any_of(ingresses.begin(),ingresses.begin()+ingressCount,
                [&](Target ingress){return ingress.kind==target.kind && ingress.index==target.index;})) ++admission.nulls;
            bindings[target.index] = out; known[target.index] = true; return true;
        }
        default: return false; // resource aliases belong to CommandState, not this provider
        }
    }
    bool ResolveGame(Binding binding, Dx11RetainedBinding& out) const noexcept override
    {
        out = {};
        if (!binding.object) { out.value.identity = ResourceIdentity::KnownNull(); return !binding.view; }
        if (Current(capture->device.Get(), capture->context.Get(), snapshot.epochs) &&
            ResolvePrivateTexture(binding, out)) return true;
        GameReference retained;
        const auto* ref = GetGameReference(binding, retained);
        if (!ref || ref->metadata->Unavailable()) return false;
        const auto& owner = ref->metadata;
        if (!owner->buffer && !binding.view) return false;
        auto identity = GameIdentity(*owner);
        const bool history = dispatchHistoryPrimary && binding == previousDispatchVertex;
        const auto writeFrame = history ? previousPresentedMeshFrame : meshFrame;
        const bool nativeWrite = !binding.view && binding.stride == owner->dispatchWrite.stride && owner->HasDispatchWrite(generation, writeFrame);
        if (nativeWrite) identity.gpuOrdered = true;
        if (((!owner->capturedInput || !identity.contentKnown) && !(identity.gpuOrdered && !binding.view && (capture->streamCoverage || nativeWrite))) ||
            !identity.hashKnown || binding.generation != capture->generation ||
            identity.deviceGeneration != capture->generation || identity.object != binding.object) return false;
        if (owner->buffer && IsObservedIndexUav(owner->bufferDesc) &&
            (binding.view || binding.stride || !HasObservedIndexContent(identity, binding.format))) return false;
        for (const auto& output : capture->streamTargets) if (output == owner) return false;
        if (binding.view && (!ref->view || binding.format != ref->view->format)) return false;
        if (identity.kind == IdentityKind::Buffer && (binding.byteSize != identity.buffer.ByteWidth || binding.offset > binding.byteSize)) return false;
        ref->Describe(binding, identity, out);
        if (nativeWrite)
        {
            out.dispatchWriteEnd = owner->dispatchWrite.bytes;
            if (history) out.dispatchHistoryPrimary = dispatchHistoryPrimary;
            if (owner->dispatchWrite.isolated) out.dispatchStream = owner->dispatchStream;
        }
        if (identity.gpuOrdered && (identity.buffer.BindFlags & D3D11_BIND_STREAM_OUTPUT))
        {
            out.streamWriteBegin = owner->soWriteBegin;
            out.streamWriteEnd = owner->soWriteEnd;
            const auto& writer = owner->meshWriter;
            if (owner->packageStream && writer.session == generation && writer.revision == identity.contentGeneration &&
                ((meshFrame && writer.frame == meshFrame) || PreviousPackagePose(*owner)))
            {
                out.packageStream = owner->packageStream;
                out.packageWriteBegin = writer.begin;
                out.packageWriteEnd = writer.end;
            }
        }
        out.stableReadOnly = true; return true;
    }
    bool DescribeGameIndex(Binding binding, Dx11RetainedBinding& out) const noexcept override
    {
        out = {};
        if (!Current(capture->device.Get(), capture->context.Get(), snapshot.epochs)) return false;
        if (!binding.object)
        { out.value.identity = ResourceIdentity::KnownNull(); out.value.binding = binding; return !binding.view; }
        const auto* ref = FindGameReference(binding);
        if (!ref || !ref->Buffer()) return false;
        const auto& owner = ref->metadata;
        const auto identity = GameIdentity(*owner);
        if (identity.knowledge != Knowledge::Known || identity.kind != IdentityKind::Buffer ||
            identity.origin != ResourceOrigin::Game || !identity.descriptorGeneration ||
            identity.object != binding.object || identity.deviceGeneration != capture->generation ||
            binding.generation != capture->generation || owner->readGeneration != capture->generation ||
            binding.view || binding.stride || binding.byteSize != owner->bufferDesc.ByteWidth ||
            binding.byteSize != identity.buffer.ByteWidth || binding.offset > binding.byteSize ||
            !(identity.buffer.BindFlags & D3D11_BIND_INDEX_BUFFER)) return false;
        ref->Describe(binding, identity, out); // description-only, intentionally no stableReadOnly
        return true;
    }
    bool DescribeGameOutput(Target target, Binding binding, Dx11OutputBinding& out) const noexcept override
    {
        out = {};
        const bool depth = target.kind == TargetKind::DepthTarget;
        if ((!depth && target.kind != TargetKind::RenderTarget) || (depth ? target.index != 0 : target.index >= 8) ||
            !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs)) return false;
        const auto slot = depth ? 8 : target.index;
        if (!outputKnown[slot]) return false;
        const auto& view = outputViews[slot];
        if (!view)
        {
            if (!Same(binding, {})) return false;
            out.identity = ResourceIdentity::KnownNull(); return true;
        }
        if (!Same(view->state->binding, binding) || view->state->descriptor.depth != depth) return false;
        out = OutputView::Describe(view);
        return out.identity.knowledge == Knowledge::Known && out.identity.kind == IdentityKind::Texture2D &&
            out.identity.object == binding.object && out.identity.deviceGeneration == capture->generation;
    }
    bool ResolveOutputOperand(Binding binding, Dx11OutputBinding& out) const noexcept override
    {
        out = {};
        if (!Current(capture->device.Get(), capture->context.Get(), snapshot.epochs) || !binding.object || !binding.view) return false;
        const auto view = FindOutputOperand(binding);
        if (!view) return false;
        out = OutputView::Describe(view);
        return out.identity.knowledge == Knowledge::Known && out.identity.kind == IdentityKind::Texture2D &&
            out.identity.object == binding.object && out.identity.deviceGeneration == capture->generation;
    }
    bool ResolvePrivateTexture(Binding binding, Dx11RetainedBinding& out) const noexcept override
    {
        out = {};
        if (!accepting || quarantined || GetCurrentThreadId() != thread || !binding.object ||
            binding.generation != capture->generation || capture->opaque || capture->exhausted ||
            !capture->coverage || !capture->creations || captureRouting.Lost(capture->generation, capture->routeSlot)) return false;
        const auto end = privateTextureIndex.begin() + privateTextureIndexCount;
        const auto found = std::lower_bound(privateTextureIndex.begin(), end, binding.object,
            [](const auto& entry, std::uint64_t key) { return entry.first < key; });
        if (found == end || found->first != binding.object || found->second >= privateTextures.size()) return false;
        const auto& target = privateTextures[found->second];
        if (!target || (!Same(target->binding, binding) && !Same(target->outputBinding, binding)) ||
            (!target->ordered && target->purpose != OwnedTexturePurpose::OutputDescription)) return false;
        if (Same(target->outputBinding, binding))
        {
            if ((!target->rtv && !target->dsv) || !ValidatePrivateTexture(*target, capture->device.Get())) return false;
            auto& output = out.output;
            output.owner = target; output.rtv = target->rtv.Get(); output.dsv = target->dsv.Get();
            output.texture = target->texture.Get(); output.binding = binding; output.identity = target->identity;
            bool good = false;
            if (target->dsv) { D3D11_DEPTH_STENCIL_VIEW_DESC desc{}; target->dsv->GetDesc(&desc); good = DescribeOutputView(output.identity.texture, desc, output.view); }
            else { D3D11_RENDER_TARGET_VIEW_DESC desc{}; target->rtv->GetDesc(&desc); good = DescribeOutputView(output.identity.texture, desc, output.view); }
            if (!good) return false;
            output.view.view = binding.view; output.view.generation = output.identity.descriptorGeneration;
            out.value = {target->texture.Get(), nullptr, nullptr, binding, target->identity};
            out.game = target; out.ownedTexture = target; return true; // typed output only, never sampleable
        }
        out.value = {target->texture.Get(), nullptr, target->srv.Get(), binding, target->identity};
        out.value.sampleableFloat2D = true;
        out.game = target; out.ownedTexture = target; out.stableReadOnly = true; return true;
    }
    static bool PrivateTextureMatches(const Dx11OwnedTextureLease& target, OwnedTexturePurpose purpose, Id alias,
                                      const PrivateTextureShape& shape) noexcept
    {
        return target.purpose == purpose && target.alias == alias && target.shape == shape;
    }
    const char* AllocatePrivateTexture(OwnedTexturePurpose purpose, Id alias, const PrivateTextureShape& shape, unsigned index) noexcept
    {
        const auto bytes = std::uint64_t(shape.texture.Width) * shape.texture.Height * shape.texelBytes;
        if (!bytes || bytes > PrivateTextureBudget / 2 || bytes > PrivateTextureBudget - privateTextureBytes)
            return "private-target-budget";
        auto& slot = privateTextures[index];
        if (slot && slot.use_count() != 1) return "private-target-retained";
        auto* device = capture->device.Get();
        UINT support = 0;
        constexpr UINT sampleSupport = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
        if (FAILED(device->CheckFormatSupport(shape.srv.Format, &support)) || (support & sampleSupport) != sampleSupport)
            return "private-target-srv-format";
        const auto outputFormat = shape.rtv.Format != DXGI_FORMAT_UNKNOWN ? shape.rtv.Format : shape.dsv.Format;
        if (outputFormat != DXGI_FORMAT_UNKNOWN)
        {
            const UINT required = shape.rtv.Format != DXGI_FORMAT_UNKNOWN ? D3D11_FORMAT_SUPPORT_RENDER_TARGET : D3D11_FORMAT_SUPPORT_DEPTH_STENCIL;
            if (FAILED(device->CheckFormatSupport(outputFormat, &support)) || !(support & required)) return "private-target-output-format";
        }
        try
        {
            auto target = std::make_shared<Dx11OwnedTextureLease>();
            target->shape = shape; target->purpose = purpose; target->alias = alias; target->bytes = bytes;
            if (FAILED(device->CreateTexture2D(&shape.texture, nullptr, &target->texture)) ||
                FAILED(device->CreateShaderResourceView(target->texture.Get(), &shape.srv, &target->srv)) ||
                (shape.rtv.Format != DXGI_FORMAT_UNKNOWN && FAILED(device->CreateRenderTargetView(target->texture.Get(), &shape.rtv, &target->rtv))) ||
                (shape.dsv.Format != DXGI_FORMAT_UNKNOWN && FAILED(device->CreateDepthStencilView(target->texture.Get(), &shape.dsv, &target->dsv))))
                return "private-target-create";
            target->binding.object = Ids(); target->binding.view = Ids();
            target->binding.generation = capture->generation; target->binding.format = shape.srv.Format;
            if (target->rtv || target->dsv)
            {
                target->outputBinding = target->binding;
                target->outputBinding.view = Ids(); target->outputBinding.format = outputFormat;
            }
            auto& identity = target->identity;
            identity.knowledge = Knowledge::Known; identity.kind = IdentityKind::Texture2D;
            identity.origin = ResourceOrigin::Custom; identity.object = target->binding.object;
            identity.deviceGeneration = capture->generation;
            identity.descriptorGeneration = identity.contentGeneration = Ids();
            identity.texture = shape.texture;
            privateTextureBytes = privateTextureBytes - (slot ? slot->bytes : 0) + bytes;
            slot = std::move(target);
            privateTextureIndexCount = 0;
            for (unsigned i = 0; i < privateTextures.size(); ++i)
                if (const auto& resident = privateTextures[i])
                    privateTextureIndex[privateTextureIndexCount++] = {resident->binding.object, i};
            std::sort(privateTextureIndex.begin(), privateTextureIndex.begin() + privateTextureIndexCount);
            return nullptr;
        }
        catch (...) { return "private-target-allocation"; }
    }
    bool AcquirePrivateTexture(const Dx11OutputBinding& source, OwnedTexturePurpose purpose,
                               Id alias, Dx11RetainedBinding& out) noexcept
    {
        out = {};
        outputFailure = {"private-target-source", source.binding, source.identity.texture, source.view, alias};
        if (!source.binding.object || !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs) ||
            alias >= aliases.size() || plan->Resources()[alias].kind != ResourceKind::Alias ||
            !(purpose == OwnedTexturePurpose::DepthCopy ? plan->Touches().depthCopy : plan->Touches().outputDescription))
            return false;
        PrivateTextureShape shape;
        if (!DescribePrivateTexture(source, purpose, shape))
        { outputFailure.reason = "private-target-shape"; return false; }
        const auto matches = [&](const auto& target) { return PrivateTextureMatches(target, purpose, alias, shape); };
        const auto& current = aliases[alias].ownedTexture;
        if (current && matches(*current))
        {
            if (!ResolvePrivateTexture(current->binding, out)) { outputFailure.reason = "private-target-alias"; return false; }
            outputFailure = {}; return true;
        }
        const auto seat = purpose == OwnedTexturePurpose::OutputDescription ? plan->Resources()[alias].outputSlot : InvalidId;
        if (purpose == OwnedTexturePurpose::OutputDescription && seat >= OutputAliasCapacity)
        { outputFailure.reason = "private-target-alias-seat"; return false; }
        const unsigned first = purpose == OwnedTexturePurpose::OutputDescription ? seat * OutputAliasGenerations : OutputTextureCapacity;
        const unsigned count = purpose == OwnedTexturePurpose::OutputDescription ? OutputAliasGenerations : DepthCopyCapacity;
        bool held = false;
        const auto retain = [&](const auto& target) noexcept {
            target->ordered = false; target->identity.gpuOrdered = false;
            out.value = {target->texture.Get(), nullptr, target->srv.Get(), target->binding, target->identity};
            out.value.sampleableFloat2D = true;
            out.game = target; out.ownedTexture = target; out.stableReadOnly = true;
            outputFailure = {};
            return true;
        };
        const auto acquire = [&]() noexcept {
            for (unsigned i = first; i < first + count; ++i)
            {
                const auto& target = privateTextures[i];
                if (!target) continue;
                if (target.use_count() != 1) { held = true; continue; }
                if (matches(*target)) return retain(target);
            }
            return false;
        };
        if (acquire()) return true;
        if (held)
        {
            PollPacketCompletion();
            if (quarantined) { outputFailure.reason = "private-target-fence-failed"; return false; }
            if (acquire()) return true;
        }
        auto index = first;
        for (; index < first + count; ++index) if (!privateTextures[index]) break;
        if (index == first + count)
            for (index = first; index < first + count; ++index) if (privateTextures[index].use_count() == 1) break;
        if (index == first + count) { outputFailure.reason = "private-target-retained"; return false; }
        auto* context = capture->context.Get();
        std::uint64_t nesting = 0;
        const bool alreadyInternal = InternalActive(context);
        if (!alreadyInternal && !EnterInternal(context, nesting)) { outputFailure.reason = "private-target-owner"; return false; }
        const auto* failure = InternalActive(context) ? AllocatePrivateTexture(purpose, alias, shape, index) : "private-target-owner";
        if (!alreadyInternal) LeaveInternal(context, nesting);
        if (failure) { outputFailure.reason = failure; return false; }
        return retain(privateTextures[index]);
    }
    bool AcquireDepthCopy(const Dx11OutputBinding& source, Id alias, Dx11RetainedBinding& out) noexcept override
    { return AcquirePrivateTexture(source, OwnedTexturePurpose::DepthCopy, alias, out); }
    bool AcquireOutputDescription(const Dx11OutputBinding& source, Id alias, Dx11RetainedBinding& out) noexcept override
    { return AcquirePrivateTexture(source, OwnedTexturePurpose::OutputDescription, alias, out); }
    void PrepareDescriptors()
    {
        if (buffers)
        {
            std::uint64_t nesting=0;
            if (EnterInternal(capture->context.Get(),nesting))
            {
                struct LeaveBuffers { Session& s; std::uint64_t n; ~LeaveBuffers() { s.LeaveInternal(s.capture->context.Get(),n); } } leave{*this,nesting};
                if (InternalActive(capture->context.Get())) buffers->PrepareInputs();
            }
        }
    }
    static const DescriptorMatches* OutputDescriptors(void* self, Binding binding) noexcept
    {
        const auto& s = *static_cast<Session*>(self);
        if (!binding.view || !s.Current(s.capture->device.Get(), s.capture->context.Get(), s.snapshot.epochs)) return nullptr;
        const auto view = s.FindOutputOperand(binding);
        if (!view) return nullptr;
        auto& state = *view->state;
        if (!state.matches.ready || state.matches.planGeneration != s.generation)
            state.matches = PrepareTextureDescriptorMatches(*s.plan, s.generation, state.identity, state.descriptor);
        return &state.matches;
    }
    static bool CompileGameIndexWindow(const WindowJob& job, const GameResource& game, IndexWindow& out) noexcept
    {
        if (game.Unavailable() || !game.capturedInput) return false;
        const auto identity = game.record.Snapshot();
        if (identity.object != job.identity.object || identity.deviceGeneration != job.identity.deviceGeneration ||
            identity.contentGeneration != job.identity.contentGeneration) return false;
        const CpuImage cpu{game.indexBytes.data(), game.indexBytes.size(), 0};
        return CompileIndexWindow(identity, cpu, job.format, job.offset, job.first, job.count, out);
    }
    bool FirstIndexWindow(const Dx11LeaseView& view, const WindowJob& job, const GameResource& game,
                          IndexWindow& out) const noexcept
    {
        if (!packageSelection || meshRule == InvalidId || !meshFrame || meshPresentOpen ||
            !snapshot.drawIndexed || !indexKnown || !Same(view.binding, snapshot.indexBinding) || !FirstIndexPrimaryEligible() ||
            CurrentGame() != Game::Genshin || !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs)) return false;
        const auto& desc = game.bufferDesc;
        if (!view.buffer || view.srv || !game.capturedInput || game.Unavailable() ||
            desc.Usage != D3D11_USAGE_IMMUTABLE || desc.BindFlags != D3D11_BIND_INDEX_BUFFER ||
            desc.CPUAccessFlags || desc.MiscFlags || desc.StructureByteStride ||
            game.indexBytes.size() != desc.ByteWidth || job.identity.buffer.ByteWidth != desc.ByteWidth ||
            job.format != static_cast<DXGI_FORMAT>(view.binding.format) || job.offset != view.binding.offset) return false;
        const auto element = job.format == DXGI_FORMAT_R16_UINT ? 2u : job.format == DXGI_FORMAT_R32_UINT ? 4u : 0u;
        if (!element || job.offset % element || !job.count) return false;
        const auto bytes = std::uint64_t(job.count) * element;
        const auto width = job.identity.buffer.ByteWidth;
        if (std::uint64_t(job.offset) + std::uint64_t(job.first) * element + bytes > width ||
            width + bytes > FirstIndexWindowByteLimit) return false;
        if (firstIndexWindowFrame != meshFrame)
        {
            firstIndexWindowFrame = meshFrame;
            firstIndexWindowBytes = 0;
            firstIndexWindowCount = 0;
        }
        if (firstIndexWindowCount >= FirstIndexWindowFrameLimit ||
            width + bytes > FirstIndexWindowFrameBytes - firstIndexWindowBytes) return false;
        ++firstIndexWindowCount;
        firstIndexWindowBytes += static_cast<std::size_t>(width + bytes);
        if (!CompileGameIndexWindow(job, game, out)) return false;
        if (game.Unavailable() || !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs))
        { out = {}; return false; }
        windows[WindowBucket(job)].Store(job, out);
        return true;
    }
    bool Indices(const Dx11LeaseView& view, DXGI_FORMAT format, UINT offset, UINT first, UINT count, IndexWindow& out) const noexcept override
    {
        out = {};
        if (view.identity.origin == ResourceOrigin::Custom)
            return statics && statics->Indices(view, format, offset, first, count, out);
        WindowJob key{true, view.identity, format, offset, first, count};
        for (const auto& entry : windows[WindowBucket(key)].entries)
            if (SameWindow(entry.key, key)) { out = entry.window; return out.known; }
        const auto resource = FindGameResource(view.resource, capture->generation);
        if (!resource || resource->readObject != view.identity.object) return false;
        if (FirstIndexWindow(view, key, *resource, out)) return true;
        for (UINT i = 0; i < jobsCount; ++i) if (SameWindow(jobs[i], key)) return false;
        if (jobsCount < jobs.size())
        {
            windowResources[jobsCount] = resource;
            jobs[jobsCount++] = key;
        }
        return false;
    }
    void PrepareWindows()
    {
        for (UINT i = 0; i < jobsCount; ++i)
        {
            const auto& job = jobs[i];
            const auto game = std::exchange(windowResources[i], {}).lock();
            IndexWindow window;
            if (game && CompileGameIndexWindow(job, *game, window))
                windows[WindowBucket(job)].Store(job, window);
        }
        jobsCount = 0;
    }
    struct PipelineBuild
    {
        std::shared_ptr<const Plan> plan;
        std::shared_ptr<const ShaderRegexLibrary> shaderTools;
        const BufferDescriptorTable& bufferDescriptors;
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext1> rangeContext;
        Id selected;
        std::uint64_t generation, captureGeneration;
        std::shared_ptr<Pipeline> Build(const Witness& request, LoadReport& report,
                                        const PreparedVertexShader* preparedVertex = nullptr,
                                        const PreparedPixelShader* preparedPixel = nullptr) const
    {
        report.pipelineStage = PipelineFailureStage::Layout;
        if (!request.layout || request.layout->failure)
        { report.Message("Unsupported: selected component requires a qualified layout"); return {}; }
        report.pipelineStage = PipelineFailureStage::Vertex;
        if (!request.vs || !request.vs->inputs.qualified)
        { report.Message("Unsupported: original VS read-input contract"); return {}; }
        report.pipelineStage = PipelineFailureStage::Pixel;
        if (request.ps && !request.ps->plain)
        { report.Message("Unsupported: original PS stage contract"); return {}; }
        if (request.gs)
        {
            report.pipelineStage = PipelineFailureStage::Geometry;
            if (!request.gs->stream.qualified || !request.gs->inputs.qualified)
            { report.Message("Unsupported: original GS stage contract"); return {}; }
            // A metadata-only hash entry does not schedule commands. In
            // particular, passthrough SO can share the exact VS bytecode hash.
            const auto [entries, count] = plan->Candidates(request.gs->identity.hash, true);
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto& program = plan->Programs()[entries[i].program];
                if (!program.commands[0].empty() || !program.commands[1].empty())
                { report.Message("Unsupported: bound GS has an executable shader entry; automatic GS scheduling is not implemented"); return {}; }
            }
        }
        report.pipelineStage = PipelineFailureStage::Layout;
        LayoutRequest layout;
        layout.contract = Ids(); layout.source = plan->Programs()[selected].source;
        layout.vertexShaderHash = request.vs->identity.hash;
        const auto reads = ResolveLayoutReads(*request.layout, request.vs.get());
        if (request.key.apmiIndexedLayout)
        {
            layout.elements = request.layout->elements;
            layout.readElements = reads.elements;
            layout.apmiReplacementSlots = reads.slots & ApmiReplacementVertexSlots;
            layout.inheritedColor = request.key.inheritedColor;
        }
        else for (const auto& element : request.layout->elements)
            if (reads.slots & (1u << element.slot)) layout.elements.push_back(element);
        std::vector<D3D11_INPUT_ELEMENT_DESC> actual;
        for (const auto& element : layout.elements)
            actual.push_back({element.semantic.c_str(), element.semanticIndex, element.format, element.slot, element.offset,
                D3D11_INPUT_PER_VERTEX_DATA, 0});
        layout.strides = request.key.strides;
        layout.replacementOnlySlots = request.key.replacementOnlySlots;
        auto compiled = CompileLayout(std::move(layout));
        if (!compiled) { report.DiagnosticMessage(compiled.diagnostics); return {}; }
        auto qualified = compiled.layout->Qualify(request.layout->id, captureGeneration, actual.data(),
            static_cast<UINT>(actual.size()), request.vs->identity);
        if (qualified.knowledge != Knowledge::Known)
        { report.Message("Unsupported: exact layout could not be qualified"); return {}; }

        ShaderIdentity pixelIdentity; pixelIdentity.knowledge = Knowledge::Null;
        if (request.ps) pixelIdentity = request.ps->identity;
        PreparedVertexShader vertexEntry;
        PreparedPixelShader pixelEntry;
        if (preparedVertex)
        {
            report.pipelineStage = PipelineFailureStage::Vertex;
            vertexEntry = *preparedVertex;
            if (!vertexEntry) { report.DiagnosticMessage(vertexEntry.diagnostics); return {}; }
            report.pipelineStage = PipelineFailureStage::Pixel;
            if (preparedPixel) pixelEntry = *preparedPixel;
            else
            {
                if (request.ps) { report.Message("Unsupported: prepared PS entry unavailable"); return {}; }
                auto pixel = LinkShaderEntry(*plan, pixelIdentity, ShaderModel::Unknown, {TargetKind::PixelShader, 0});
                pixelEntry.link = std::move(pixel.link);
                pixelEntry.diagnostics = std::move(pixel.diagnostics);
            }
        }
        else
        {
            report.pipelineStage = PipelineFailureStage::Vertex;
            vertexEntry = shaderTools->PrepareVertex(request.vs->sourceReceipt, request.vs->identity,
                request.vs->model, device.Get(), request.originalVertex.Get(), generation, Ids());
            if (!vertexEntry) { report.DiagnosticMessage(vertexEntry.diagnostics); return {}; }
            report.pipelineStage = PipelineFailureStage::Pixel;
            pixelEntry = shaderTools->Prepare(request.ps ? request.ps->sourceReceipt : ShaderSourceResult{}, pixelIdentity,
                request.ps ? request.ps->model : ShaderModel::Unknown, device.Get(), request.originalPixel.Get(), generation, Ids(),
                request.gs ? nullptr : request.vs->sourceReceipt.source.get());
        }
        if (!pixelEntry) { report.DiagnosticMessage(pixelEntry.diagnostics); return {}; }

        report.pipelineStage = PipelineFailureStage::Contract;
        auto pipeline = std::make_shared<Pipeline>();
        const auto total = vertexEntry.link.count + pixelEntry.link.count;
        if (total > pipeline->programs.size() || total > plan->Limits().matchesPerCheck)
        { report.Message("Unsupported: complete VS/PS entry exceeds fixed invocation capacity"); return {}; }
        auto cache = CreateDrawCache(plan, compiled.layout, bufferDescriptors, request.key.topology, generation,
            PipelineCache::MatchSlots);
        if (!cache) { report.DiagnosticMessage(cache.diagnostics); return {}; }
        pipeline->rangeContext = rangeContext;
        pipeline->contract = std::move(compiled.layout);
        pipeline->qualified = qualified;
        pipeline->cache = std::move(cache.cache);
        pipeline->vertexEntry = std::move(vertexEntry.link);
        pipeline->pixelEntry = std::move(pixelEntry.link);
        pipeline->pixelReplacement = std::move(pixelEntry.replacement);
        pipeline->vertexReplacement = std::move(vertexEntry.replacement);
        std::copy_n(pipeline->vertexEntry.programs.data(), pipeline->vertexEntry.count, pipeline->programs.data());
        std::copy_n(pipeline->pixelEntry.programs.data(), pipeline->pixelEntry.count,
            pipeline->programs.data() + pipeline->vertexEntry.count);
        pipeline->programCount = total;
        return pipeline;
    }
    };
    void PrepareStreamVertex(std::unique_lock<std::mutex>& lock) noexcept
    {
        if (CurrentGame() != Game::Genshin || !meshFrame || meshPresentOpen || !packageSelection || !accepting || quarantined || preparingPipeline ||
            !shaderTools || !root.captureConfirmed || root.capture != capture || root.resizingPresentSource || root.nativePresentTicket || root.observedRaster ||
            !capture->coverage || !capture->creations || !capture->streamCoverage || capture->opaque || capture->exhausted ||
            !capture->streamTargets[0] || capture->streamOffsets[0] != 0 || capture->streamTargets[0]->Unavailable() ||
            capture->streamBindingGap != captureRouting.StreamGapEpoch(capture->routeSlot) ||
            captureRouting.Lost(capture->generation, capture->routeSlot) || GetCurrentThreadId() != thread) return;
        const auto revision = root.loaded;
        if (!revision || revision != contractRevision.load(std::memory_order_acquire)) return;
        const auto context = capture->context;
        ComPtr<ID3D11VertexShader> original;
        context->VSGetShader(&original, nullptr, nullptr);
        const auto vertex = FindGameShader(original.Get(), capture->generation);
        if (!vertex || !vertex->inputs.qualified) return;
        auto slot = std::find_if(streamVertices.begin(), streamVertices.end(), [&](const auto& item) {
            return item.shader == vertex->identity.object;
        });
        if (slot != streamVertices.end()) { slot->lastUse = invocation; return; }
        if (streamPrepareFrame != meshFrame) { streamPrepareFrame = meshFrame; streamPrepareCount = 0; }
        if (streamPrepareCount >= 4) return;
        ComPtr<ID3D11GeometryShader> bound;
        context->GSGetShader(&bound, nullptr, nullptr);
        const auto geometry = FindGameShader(bound.Get(), capture->generation);
        if (!geometry || !geometry->stream.qualified || !geometry->stream.vertexPassthrough) return;
        const auto source = meshSource.lock();
        if (!source || !source->live.load(std::memory_order_acquire) || !MeshExecutionReady()) return;
        slot = std::min_element(streamVertices.begin(), streamVertices.end(), [](const auto& left, const auto& right) {
            return std::pair{bool(left.shader), left.lastUse} < std::pair{bool(right.shader), right.lastUse};
        });
        const auto keepAlive = root.active;
        const auto hooks = capture->hooks;
        const auto device = capture->device;
        const auto tools = shaderTools;
        std::uint64_t nesting = 0;
        if (!hooks.enter || !hooks.leave || !hooks.internal || !EnterInternal(context.Get(), nesting)) return;
        PreparedVertexShader prepared;
        {
            struct Leave { const HookServices& hooks; ID3D11DeviceContext* context; std::uint64_t token;
                ~Leave() { hooks.leave(context, token); } } leave{hooks, context.Get(), nesting};
            if (!InternalActive(context.Get())) return;
            ++streamPrepareCount;
            preparingPipeline = true;
            lock.unlock();
            try { prepared = tools->PrepareVertex(vertex->sourceReceipt, vertex->identity, vertex->model,
                device.Get(), original.Get(), generation, Ids()); }
            catch (...) {}
        }
        lock.lock();
        preparingPipeline = false;
        if (prepared && Enabled() && root.active == keepAlive && root.capture == capture && accepting && !quarantined &&
            root.captureConfirmed && !root.resizingPresentSource && source->live.load(std::memory_order_acquire) &&
            capture->coverage && capture->creations && capture->streamCoverage && !capture->opaque && !capture->exhausted && root.loaded == revision &&
            contractRevision.load(std::memory_order_acquire) == revision && !captureRouting.Lost(capture->generation, capture->routeSlot))
            *slot = {vertex->identity.object, std::move(prepared), invocation};
    }
    const PipelineCache::Entry* FirstStreamPipeline(const Witness& request) noexcept
    {
        if (pipelines.entries.size() >= PipelineCache::Capacity || !request.gs->stream.vertexPassthrough ||
            !shaderTools || !capture->streamTargets[0]) return nullptr;
        Dx11StreamOutputBinding streams;
        if (!RetainStreamOutput(streams) || streams.mask != 1 || streams.targets[0].bindingOffset != 0 ||
            streams.targets[0].cursorUpper != 0) return nullptr;
        const auto slot = std::find_if(streamVertices.begin(), streamVertices.end(), [&](const auto& item) {
            return item.shader == request.key.vs;
        });
        if (slot == streamVertices.end() || !slot->prepared) return nullptr;
        try
        {
            LoadReport report;
            PipelineBuild build{plan, shaderTools, bufferDescriptors, capture->device, capture->rangeContext,
                                selected, generation, capture->generation};
            auto pipeline = build.Build(request, report, &slot->prepared);
            if (!pipeline || !Enabled() || root.loaded != contractRevision.load(std::memory_order_acquire) ||
                !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs)) return nullptr;
            pipelines.Publish(request.key, std::move(pipeline), request.use, invocation);
            return pipelines.Find(request.key, request.use, invocation);
        }
        catch (...) { return nullptr; }
    }
    bool HasCurrentIndexedWriter(unsigned vertexSlots) const noexcept
    {
        if (!(vertexSlots & 1u) || !meshFrame || meshPresentOpen || !capture->streamCoverage) return false;
        const auto* ref = FindGameReference(snapshot.vertices[0]);
        if (!ref || !ref->metadata || ref->metadata->Unavailable()) return false;
        const auto& game = *ref->metadata;
        const auto& writer = game.meshWriter;
        return game.packageStream && game.packageProducerSession == generation && writer.session == generation &&
            writer.frame == meshFrame && writer.draw && writer.draw < invocation &&
            writer.revision == snapshot.vertexIdentities[0].contentGeneration && writer.begin < writer.end;
    }
    bool FirstIndexPrimaryEligible() const noexcept
    {
        const auto* primary = FindGameReference(snapshot.vertices[0]);
        if (!primary || !primary->metadata || !primary->metadata->buffer || primary->metadata->Unavailable()) return false;
        return !(primary->metadata->bufferDesc.BindFlags & D3D11_BIND_STREAM_OUTPUT) || HasCurrentIndexedWriter(1u);
    }
    const PipelineCache::Entry* FirstIndexedPipeline(const Witness& request) noexcept
    {
        if (!shaderTools || !meshFrame || meshPresentOpen || !root.captureConfirmed ||
            root.resizingPresentSource || root.nativePresentTicket || root.observedRaster ||
            !pipelines.CanPrepare(request.use) || !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs)) return nullptr;
        const auto source = meshSource.lock();
        const auto revision = root.loaded;
        if (!source || !source->live.load(std::memory_order_acquire) || !revision ||
            revision != contractRevision.load(std::memory_order_acquire) || !MeshExecutionReady()) return nullptr;
        if (firstIndexedPipelineFrame != meshFrame)
        {
            firstIndexedPipelineFrame = meshFrame;
            firstIndexedPipelineCount = 0;
        }
        if (firstIndexedPipelineCount >= FirstIndexedPipelineFrameLimit) return nullptr;
        ++firstIndexedPipelineCount;
        try
        {
            PreparedVertexShader vertex;
            PreparedPixelShader pixel;
            const auto sameStages = std::find_if(pipelines.entries.begin(), pipelines.entries.end(),
                [&](const auto& cached) {
                    return cached.second.pipeline && cached.first.vs == request.key.vs &&
                        cached.first.ps == request.key.ps && cached.first.gs == request.key.gs;
                });
            if (sameStages != pipelines.entries.end())
            {
                const auto& cached = *sameStages->second.pipeline;
                vertex.link = cached.vertexEntry;
                vertex.replacement = cached.vertexReplacement;
                pixel.link = cached.pixelEntry;
                pixel.replacement = cached.pixelReplacement;
            }
            else
            {
                auto vs = LinkShaderEntry(*plan, request.vs->identity, request.vs->model, {TargetKind::VertexShader, 0});
                if (!vs) return nullptr;
                ShaderIdentity identity;
                identity.knowledge = Knowledge::Null;
                if (request.ps) identity = request.ps->identity;
                auto ps = LinkShaderEntry(*plan, identity, request.ps ? request.ps->model : ShaderModel::Unknown,
                                          {TargetKind::PixelShader, 0});
                if (!ps) return nullptr;
                vertex.link = std::move(vs.link);
                pixel.link = std::move(ps.link);
            }
            LoadReport report;
            const PipelineBuild build{plan, shaderTools, bufferDescriptors, capture->device, capture->rangeContext,
                                      selected, generation, capture->generation};
            auto pipeline = build.Build(request, report, &vertex, &pixel);
            if (!pipeline || !Enabled() || !source->live.load(std::memory_order_acquire) ||
                contractRevision.load(std::memory_order_acquire) != revision || !MeshExecutionReady() ||
                !Current(build.device.Get(), capture->context.Get(), snapshot.epochs)) return nullptr;
            pipelines.Publish(request.key, std::move(pipeline), request.use, invocation);
            return pipelines.Find(request.key, request.use, invocation);
        }
        catch (...) { return nullptr; }
    }
    void PreparePipelines(std::unique_lock<std::mutex>& ownerLock, const NativePresentSourcePtr& source)
    {
        if (!pipelineRequests.count || preparingPipeline) return;
        auto request = pipelineRequests.Take();
        if (pipelines.entries.contains(request.key) || !pipelines.CanPrepare(request.use)) return;
        const auto keepAlive = root.active;
        const auto revision = root.loaded;
        const auto hooks = capture->hooks;
        const auto context = capture->context;
        const auto build = PipelineBuild{plan, shaderTools, bufferDescriptors, capture->device, capture->rangeContext,
                                         selected, generation, capture->generation};
        LoadReport report;
        std::shared_ptr<Pipeline> pipeline;
        if (!revision || revision != contractRevision.load(std::memory_order_acquire) || !shaderTools ||
            !hooks.enter || !hooks.internal || !hooks.leave) return;
        std::uint64_t nesting = 0;
        if (!EnterInternal(context.Get(), nesting))
        { root.Message("Unsupported: pipeline preparation tools or internal suppression unavailable"); return; }
        {
            struct Leave { const HookServices& hooks; ID3D11DeviceContext* context; std::uint64_t token;
                ~Leave() { hooks.leave(context, token); } } leave{hooks, context.Get(), nesting};
            if (!hooks.internal(context.Get())) { root.Message("Unsupported: pipeline preparation suppression is inactive"); return; }
            preparingPipeline = true;
            ownerLock.unlock();
            try { pipeline = build.Build(request, report); }
            catch (const std::exception& error) { report.Message(error.what()); }
            catch (...) { report.Message("Pipeline preparation failed"); }
        }
        ownerLock.lock();
        preparingPipeline = false;
        if (!Enabled() || root.active != keepAlive || root.capture != capture || !accepting || quarantined ||
            !root.captureConfirmed || !capture->coverage || !capture->creations || capture->opaque || capture->exhausted ||
            !source->live.load(std::memory_order_acquire) || root.resizingPresentSource || root.nativePresentTicket || root.observedRaster ||
            root.loaded != revision || contractRevision.load(std::memory_order_acquire) != revision ||
            captureRouting.Lost(capture->generation, capture->routeSlot) || pipelines.entries.contains(request.key) ||
            FAILED(build.device->GetDeviceRemovedReason())) return;
        if (!pipeline)
        {
            root.Message(report.message);
            // Preparation did not submit any work. Refuse only this exact key.
            pipelines.Publish(request.key, {}, request.use, invocation, report.pipelineStage);
            if (request.use != PipelineUse::Observer &&
                (request.use == PipelineUse::StreamProducer || pipelines.refusals <= 20 || pipelines.refusals % 256 == 0))
            {
                const auto* stage = report.pipelineStage == PipelineFailureStage::Vertex ? request.vs.get() :
                    report.pipelineStage == PipelineFailureStage::Pixel ? request.ps.get() : nullptr;
                LOG_WARN("MI pipeline preparation refused: pid={} capture={} session={} vs={:016X} ps={:016X} gs={:016X} stage={} object={} shaderGeneration={} model={} sourceStatus={} bytecodeBytes={} requestedBytes={} usedAtBudgetRefusal={} shaderBytes={}/{}: {}",
                    GetCurrentProcessId(), capture->generation, generation, request.vs ? request.vs->identity.hash : 0,
                    request.ps ? request.ps->identity.hash : 0, request.gs ? request.gs->identity.hash : 0,
                    PipelineFailureStageName(report.pipelineStage), stage ? stage->identity.object : 0,
                    stage ? stage->identity.generation : 0, stage ? unsigned(stage->model) : 0u,
                    ShaderSourceStatusName(stage ? stage->sourceReceipt.status : ShaderSourceStatus::Unknown),
                    stage ? stage->sourceBytecodeSize : 0, stage ? stage->sourceReceipt.requestedBytes : 0,
                    stage ? stage->sourceReceipt.usedAtBudgetRefusal : 0, RetainedShaderSourceBytes(), GimiShaderSourceBudget,
                    root.observation.message);
            }
            return;
        }
        const bool hasReplacement = bool(pipeline->pixelReplacement) || bool(pipeline->vertexReplacement);
        if (plan->HasCameraFade() && request.ps && (!pipeline->pixelReplacement || pipeline->pixelReplacement->CameraFadeProgram() == InvalidId))
        {
            const auto object = request.ps->identity.object;
            cameraPixelMisses[object % cameraPixelMisses.size()] = object;
            if (request.use == PipelineUse::CameraProbe) return;
        }
        pipelines.Publish(request.key, std::move(pipeline), request.use, invocation);
        root.Message(plan->CameraFadeOnly() ? "Prepared APMI camera fade for a matched original PS; awaiting draw" : hasReplacement ?
            "Prepared typed VS/PS5.0 IniParams consumers; original input layout/signatures preserved; render acceptance pending" :
            "Ready for exact Draw/DrawIndexed with original VS inputs; full MOD/render/performance acceptance pending");
    }
    static bool Read(void* self, Target t, Binding& b) noexcept
    { return static_cast<Session*>(self)->CurrentBinding(t, b); }
    static bool Identity(void* self, Binding b, ResourceIdentity& r) noexcept
    {
        auto& s = *static_cast<Session*>(self); Dx11LeaseView v; Dx11RetainedBinding g;
        if (s.statics->Resolve(b, v)) { r = v.identity; return true; }
        if (s.ResolveGame(b, g)) { r = g.value.identity; return true; }
        // Exact getter-derived IB/output keys get metadata fallback only.
        // These IDs remain absent from any bindable/stable-read capability.
        if (s.indexKnown && Same(b, s.snapshot.indexBinding) && s.DescribeGameIndex(b, g))
        { r = g.value.identity; return true; }
        // Only references authenticated by the current draw's getters may
        // contribute descriptor matches when no content lease is available.
        if (const auto* ref = s.FindGameReference(b); ref && !ref->metadata->Unavailable() &&
            s.Current(s.capture->device.Get(), s.capture->context.Get(), s.snapshot.epochs))
        {
            const auto& owner = *ref->metadata;
            r = GameIdentity(owner);
            if (!b.view && !owner.buffer && r.knowledge == Knowledge::Known) return true;
            if (r.knowledge != Knowledge::Known)
            {
                r = {};
                r.knowledge = Knowledge::Known; r.origin = ResourceOrigin::Game;
                r.kind = owner.buffer ? IdentityKind::Buffer : IdentityKind::Texture2D;
                r.object = owner.readObject; r.deviceGeneration = owner.readGeneration;
                r.descriptorGeneration = 1; // the creation object's descriptor is immutable
                r.buffer = owner.bufferDesc; r.texture = owner.textureDesc;
            }
            // Preserve an authenticated creation/current hash for metadata
            // predicates. This is deliberately not a read lease: content and
            // GPU ordering remain unknown, so ResolveGame still refuses any
            // operation that would sample or replace the resource. A tracked
            // texture update already revokes hashKnown in IdentityRecord, and
            // descriptor-only registrations have creationHashKnown=false.
            r.hashKnown = r.hashKnown && r.creationHashKnown;
            r.contentKnown = r.gpuOrdered = false;
            return true;
        }
        if (b.view && s.Current(s.capture->device.Get(), s.capture->context.Get(), s.snapshot.epochs))
        {
            const auto view = s.FindOutputOperand(b);
            if (view) { r = view->state->identity; return true; }
        }
        return false;
    }
    static bool ShaderQuery(void* self, Target t, Binding b, ShaderIdentity& out) noexcept
    {
        auto& s = *static_cast<Session*>(self);
        out = t.kind == TargetKind::VertexShader ? s.snapshot.vertexShader : s.snapshot.pixelShader;
        return out.knowledge != Knowledge::Unknown && out.object == b.object && out.generation == b.generation;
    }
    static bool ShaderFilter(void* self, Target target, Binding binding, float& value) noexcept
    {
        auto& s = *static_cast<Session*>(self);
        if (!s.currentPipeline || target.index ||
            (target.kind != TargetKind::VertexShader && target.kind != TargetKind::PixelShader)) return false;
        const auto& link = target.kind == TargetKind::VertexShader ?
            s.currentPipeline->vertexEntry : s.currentPipeline->pixelEntry;
        const auto& original = link.original;
        if (!link.valid || original.knowledge == Knowledge::Unknown ||
            original.object != binding.object || original.generation != binding.generation) return false;
        value = link.filterIndex; return true;
    }
    // Exact identity metadata only. CPU observation grants no layout, reader,
    // shader substitution or GPU capability. Complete siblings are returned in
    // original hash/descriptor order; CommandState rejects any unsafe sibling.
    static bool ObservationMatches(void* owner, const Plan& p, const MatchQuery& query,
                                   Id* out, std::uint32_t capacity, std::uint32_t& count) noexcept
    {
        auto& self = *static_cast<Session*>(owner); count = 0;
        if (&p != self.plan.get() || !query.draw ||
            !self.Current(self.capture->device.Get(), self.capture->context.Get(), self.snapshot.epochs)) return false;
        ResourceIdentity identity;
        if (!Identity(&self, query.binding, identity)) return false;
        if (identity.knowledge == Knowledge::Null && !query.binding.object) return true;
        if (identity.knowledge != Knowledge::Known || identity.origin != ResourceOrigin::Game ||
            identity.deviceGeneration != self.capture->generation || !identity.object ||
            identity.object != query.binding.object || query.binding.generation != identity.deviceGeneration ||
            !identity.descriptorGeneration || !identity.hashKnown || !identity.contentKnown) return false;
        constexpr UINT writes = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_STREAM_OUTPUT |
            D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL;
        constexpr UINT shared = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX |
            D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        const auto binds = identity.kind == IdentityKind::Buffer ? identity.buffer.BindFlags : identity.texture.BindFlags;
        const auto misc = identity.kind == IdentityKind::Buffer ? identity.buffer.MiscFlags : identity.texture.MiscFlags;
        if ((binds & writes) || (misc & shared) || identity.kind == IdentityKind::Unknown) return false;
        const auto candidates = p.Candidates(identity.upstreamHash, false);
        const DescriptorPrograms* descriptors = nullptr;
        // Existing texture descriptor rules apply only to OM output views;
        // this narrow observer admits IB/VB/VS-SRV/PS-SRV metadata, never OM.
        const bool descriptorRules = identity.kind == IdentityKind::Buffer && self.bufferDescriptors.Active();
        if (descriptorRules)
        {
            descriptors = self.bufferDescriptors.Find(identity);
            if (!descriptors || descriptors->overflow) return false;
        }
        const auto append = [&](const OverrideSpec& spec) noexcept {
            const auto vertex = DrawMatchVertex(*query.draw);
            if (!spec.MatchesDraw(query.draw->drawIndexed, query.draw->firstIndex, query.draw->indexCount, vertex)) return true;
            if (!out || count == capacity) return false;
            out[count++] = spec.program; return true;
        };
        for (std::size_t i = 0; i < candidates.second; ++i)
            if (!append(candidates.first[i])) return false;
        for (unsigned i = 0; descriptors && i < descriptors->count; ++i)
        {
            const auto* spec = p.OverrideForProgram(descriptors->programs[i]);
            if (!spec || spec->shader || !append(*spec)) return false;
        }
        return true;
    }
    static bool ObservationBinding(void* owner, Target target, Binding& binding) noexcept
    {
        auto& self = *static_cast<Session*>(owner);
        const auto end = self.observerReadTargets.begin() + self.observerReadCount;
        if (std::find(self.observerReadTargets.begin(), end, target) == end)
        {
            if (self.observerReadCount == self.observerReadTargets.size()) return false;
            self.observerReadTargets[self.observerReadCount++] = target;
        }
        return self.CurrentBinding(target, binding);
    }
    enum class ObserverIngress { None, CpuPending, Packet };
    ObserverIngress ObserveUnselected(const std::shared_ptr<const Shader>& vertex,
                                     const std::shared_ptr<const Shader>& pixel, RasterReturnScope* returned,
                                     bool& privateCompute) noexcept
    {
        struct Probe { Target target; bool known = false, candidate = false; };
        std::array<Probe, RasterObservers::TargetCapacity> probes{};
        unsigned probeCount = 0;
        observerRequirementCount = 0; observerRequiredRoot = InvalidId; observerReadCount = 0;
        bool requirementOverflow = false;
        const auto resourceCandidate = [&](Target target) noexcept {
            for (unsigned i = 0; i < probeCount; ++i)
                if (probes[i].target == target) return probes[i].known && probes[i].candidate;
            if (probeCount == probes.size()) return false;
            auto& probe = probes[probeCount++]; probe.target = target;
            Binding binding; ResourceIdentity identity;
            if (!ObservationBinding(this, target, binding) || !Identity(this, binding, identity)) return false;
            probe.known = true;
            if (!binding.object || identity.knowledge != Knowledge::Known || !identity.hashKnown ||
                identity.origin != ResourceOrigin::Game || !observers.Resource(identity.upstreamHash)) return false;
            std::array<Id, GimiCachedMatches> matches{}; std::uint32_t count = 0;
            const MatchQuery query{target, binding, &snapshot.draw};
            if (!ObservationMatches(this, *plan, query, matches.data(), static_cast<UINT>(matches.size()), count))
            { probe.known = false; return false; }
            for (UINT i = 0; i < count; ++i)
                if ((observers.Programs()[matches[i]] & (ObserveCpuResource | ObserveVariableWrite)) == (ObserveCpuResource | ObserveVariableWrite))
                {
                    const auto* spec = plan->OverrideForProgram(matches[i]);
                    if (!spec || spec->matchKind != OverrideMatchKind::Hash) continue;
                    probe.candidate = true;
                    const auto found = std::find_if(observerRequirements.begin(),
                        observerRequirements.begin() + observerRequirementCount,
                        [&](const auto& value) { return value.program == matches[i]; });
                    if (found != observerRequirements.begin() + observerRequirementCount) continue;
                    if (observerRequirementCount == observerRequirements.size()) { requirementOverflow = true; continue; }
                    observerRequirements[observerRequirementCount++] = {matches[i], target, binding};
                }
            return probe.candidate;
        };
        std::array<ProgramInvocation, GimiCachedMatches> roots{};
        unsigned rootCount = 0; bool packet = false, overflow = false, privateOnly = true, computes = false;
        if (root.loaded != contractRevision.load(std::memory_order_acquire)) return ObserverIngress::None;
        const auto append = [&](const RasterObservers::Root& root, bool exact) noexcept {
            bool hit = exact;
            for (unsigned i = 0; !hit && i < root.targetCount; ++i) hit = resourceCandidate(root.targets[i]);
            if (!hit) return;
            const auto* spec = plan->OverrideForProgram(root.program);
            const auto vertex = DrawMatchVertex(snapshot.draw);
            if (spec && !spec->MatchesDraw(snapshot.drawIndexed, snapshot.draw.firstIndex, snapshot.draw.indexCount, vertex)) return;
            if (rootCount == roots.size() || rootCount == plan->Limits().matchesPerCheck) { overflow = true; return; }
            roots[rootCount++] = {root.program, {}}; packet |= root.packet;
            privateOnly &= exact && root.privateOnly;
            computes |= root.computes;
        };
        // The same physical stage order as the original automatic link. Only
        // subscriptions actually triggered by an exact shader/resource run.
        for (const auto& shader : {vertex, pixel})
        {
            if (!shader || shader->identity.knowledge != Knowledge::Known || !shader->plain ||
                shader->identity.generation != capture->generation || shader->model == ShaderModel::Unknown) continue;
            const auto routes = observers.For(shader->identity.hash, shader->model);
            if (routes.exact) for (const auto& root : *routes.exact) append(root, true);
            if (routes.model) for (const auto& root : *routes.model) append(root, false);
        }
        if (overflow || requirementOverflow) { ++root.observation.unknown; root.Message("Unsupported: complete independent observation exceeds original root capacity"); return ObserverIngress::None; }
        if (!rootCount) return ObserverIngress::None;
        observerRequiredRoot = roots[0].program;
        std::sort(observerRequirements.begin(), observerRequirements.begin() + observerRequirementCount,
            [&](const auto& a, const auto& b) { return plan->OverrideForProgram(a.program) < plan->OverrideForProgram(b.program); });
        if (packet)
        {
            privateCompute = privateOnly && computes && buffers;
            return ObserverIngress::Packet;
        }
        if (!returned || !commands->CanInitialize() || !Current(capture->device.Get(), capture->context.Get(), snapshot.epochs))
            return ObserverIngress::None;
        CommandQueries queries; queries.context = this; queries.readBinding = &ObservationBinding;
        queries.textureMatches = &ObservationMatches; queries.readPixelConstant = &ReadConstant;
        queries.nativeValue = &DrawNativeValue;
        const auto prepared = commands->PrepareDraw(roots.data(), rootCount, snapshot.draw, queries,
            observerRequiredRoot, observerRequirements.data(), observerRequirementCount, observers.Programs());
        if (!prepared)
        {
            ++root.observation.unknown;
            if (prepared.error == ExecutionError::ObservationEffect)
                root.Message("Unsupported: independent observer reached a non-CPU resource or unknown automatic effect; whole transaction rolled back");
            return ObserverIngress::None;
        }
        // CPU admission is exact: no SetParameter/bind/alias/draw/skip may be
        // discarded just to obtain variable writes. Such work needs a packet.
        if (prepared.batch.count != 1 || !prepared.batch.actions || prepared.batch.skipOriginal ||
            prepared.batch.actions[0].op != ActionOp::OriginalDrawBoundary ||
            prepared.batch.actions[0].skipOriginal || !returned->Arm(capture->context.Get(), invocation))
        {
            commands->Discard(); ++root.observation.unknown;
            root.Message("Unsupported: independent CPU observer requires the unchanged actual original boundary");
            return ObserverIngress::None;
        }
        observedContract = contractRevision.load(std::memory_order_acquire);
        ++root.observation.matched;
        // The normal outer hook still performs Before/original/Returned/After.
        // It commits this journal only after its own original actually returns.
        return ObserverIngress::CpuPending;
    }
    bool Dispatch(ID3D11DeviceContext*, UINT, UINT, UINT, Dx11OriginalDispatch, std::uint64_t&);
    bool DispatchApmi(ID3D11DeviceContext*, std::array<UINT, 3>, Dx11OriginalDispatch,
                      std::shared_ptr<DispatchPacket>, const OverrideSpec*, std::size_t, std::uint64_t shaderHash, std::uint64_t&);
    __declspec(noinline) void RecordPipelineIdentityFailure(MeshDiagnostics& mesh, ID3D11DeviceChild* vs,
        ID3D11DeviceChild* ps, ID3D11InputLayout* layout, PipelineFailureStage stage) noexcept
    {
        auto& failures = mesh.pipelineFailures;
        if (failures.identity) { ++failures.identity; return; }
        const auto rawVs = FindGameTag<const Shader>(vs, ShaderTag);
        const auto rawPs = FindGameTag<const Shader>(ps, ShaderTag);
        const bool stale = stage == PipelineFailureStage::Vertex ? bool(rawVs) : stage == PipelineFailureStage::Pixel ?
            bool(rawPs) : bool(FindGameTag<const Layout>(layout, LayoutTag));
        pendingPipelineDrawFailures |= failures.Record({meshFrame, invocation,
            rawVs ? rawVs->identity : ShaderIdentity{}, rawPs ? rawPs->identity : ShaderIdentity{},
            rawVs ? rawVs->sourceReceipt.status : ShaderSourceStatus::Unknown,
            rawPs ? rawPs->sourceReceipt.status : ShaderSourceStatus::Unknown, stage,
            stale ? PipelineRefusalKind::CaptureGenerationMismatch : PipelineRefusalKind::MissingIdentity});
    }
    __declspec(noinline) void RecordPipelinePreparationRefusal(MeshDiagnostics* mesh, const Shader& vertex,
        const Shader* pixel, PipelineFailureStage stage) noexcept
    {
        ++selectedRaster.pipelineRefused;
        if (mesh) pendingPipelineDrawFailures |= mesh->pipelineFailures.Record({meshFrame, invocation,
            snapshot.vertexShader, snapshot.pixelShader, vertex.sourceReceipt.status,
            pixel ? pixel->sourceReceipt.status : ShaderSourceStatus::Unknown, stage});
    }
    bool Raster(ID3D11DeviceContext* c, UINT count, UINT first, INT base, bool indexed,
                Dx11OriginalDrawIndexed original, Dx11OriginalDraw originalDraw, bool instanced = false,
                UINT instances = 1, UINT firstInstance = 0, Dx11OriginalDrawIndexedInstanced originalInstanced = nullptr,
                RasterReturnScope* returned = nullptr, Dx11SubmitInstancedStream submitInstancedStream = nullptr) noexcept
    {
        if (!original) original = capture->hooks.drawIndexed;
        if (!originalDraw) originalDraw = capture->hooks.draw;
        if (!originalInstanced) originalInstanced = capture->hooks.drawIndexedInstanced;
        const bool instancedStream = instanced && !indexed;
        if (instancedStream && (!submitInstancedStream || !originalDraw || !SupportsRaster(false) || instances != 1 ||
            firstInstance || base || !packageSelection || shaderSelection || quarantined)) return false;
        if (instanced && indexed && (!originalInstanced || !SupportsIndexedInstanced()))
        { root.Message("UNKNOWN: authentic indexed-instanced trampoline/typed observer bridge unavailable; original call preserved"); return false; }
        if (!accepting || !commands || !executor || (!instanced && (indexed ? !original : !originalDraw)) ||
            c != capture->context.Get() || GetCurrentThreadId() != thread) return false;
        HookCpuTiming::Scope timing(HookCpuTiming::Stage::MiRaster);
        const bool cameraOnly = packageSelection && plan->CameraFadeOnly();
        if ((!selectedCount && !packageSelection) || (packageSelection && !ingressCount && !observers.Active() && !plan->HasCameraFade() && !hasPackageRasterShaders)) return false;
        const bool shaderTarget = shaderSelection;
        const auto eligible = [&](const SelectedOverride& entry) noexcept {
            return entry.spec->MatchesDraw(indexed, first, count, indexed ? static_cast<std::uint32_t>(base) : first);
        };
        const auto selectionEnd = selectedOverrides.begin() + selectedCount;
        const bool selectionRange = packageSelection || std::any_of(selectedOverrides.begin(), selectionEnd, eligible);
        if (!selectionRange && !observers.Active()) return false;
        if (!count || invocation >= UINT64_MAX - 1) return false;
        ++invocation;
        meshRule = InvalidId;
        if (apmiIndexRanges.Excludes(indexed, first, count)) { ++admission.rangeMisses; return false; }
        GameReferenceScope gameScope{*this};
        snapshot = {}; snapshot.immediate = true; snapshot.drawIndexed = indexed; snapshot.draw.drawIndexed = indexed;
        snapshot.draw.instanced = instanced; snapshot.draw.instanceCount = instances; snapshot.draw.firstInstance = firstInstance;
        // Stamp the authentic outer boundary once. Nested run/check/replacement
        // commands keep this value even when they issue a different Draw kind.
        snapshot.draw.physicalCall = instancedStream ? PhysicalDrawCall::DrawInstanced : instanced ? PhysicalDrawCall::DrawIndexedInstanced :
            indexed ? PhysicalDrawCall::DrawIndexed : PhysicalDrawCall::Draw;
        if (indexed) { snapshot.draw.firstIndex = first; snapshot.draw.indexCount = count; snapshot.draw.baseVertex = base; }
        else { snapshot.draw.firstVertex = first; snapshot.draw.vertexCount = count; }
        snapshot.draw.thisTarget = ingresses[0]; // automatic programs supply their own stage target
        drawResourceGap = captureRouting.ResourceGapEpoch(capture->routeSlot);
        drawStreamGap = captureRouting.StreamGapEpoch(capture->routeSlot);
        drawTextureEpoch = capture->gameBudget->textureEpoch.Read();
        drawApmiSourceEpoch = capture->gameBudget->apmiSourceEpoch.Read();
        drawInvalidation = capture->invalidation;
        drawVertexReadRevision = capture->vertexReadRevision;
        // Cache keys include the actual complete qualified IA/shader/resource
        // IDs. The stability epoch changes on writes/opaque invalidation, NOT
        // on every invocation (which would defeat positive/negative caching).
        snapshot.epochs = {generation, consumer, capture->generation, capture->generation, drawInvalidation};
        pixelKnown.fill(false); vertexTextureKnown.fill(false); vertexKnown.fill(false); indexKnown = false;
        outputFailure = {};
        ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps; ComPtr<ID3D11InputLayout> layout;
        ComPtr<ID3D11GeometryShader> gs;
        ComPtr<ID3D11HullShader> hs; ComPtr<ID3D11DomainShader> ds;
        c->VSGetShader(&vs, nullptr, nullptr); c->PSGetShader(&ps, nullptr, nullptr);
        ++admission.shaderPairs;
        if (instancedStream && ps) return false;
        const auto vertex = FindGameShader(vs.Get(), capture->generation);
        if (instancedStream && (!vertex || !vertex->inputs.qualified || vertex->readsInstanceId)) return false;
        const auto pixel = FindGameShader(ps.Get(), capture->generation);
        const bool probeCamera = packageSelection && plan->HasCameraFade() && pixel &&
            (pixel->model == ShaderModel::PS40 || pixel->model == ShaderModel::PS41 || pixel->model == ShaderModel::PS50) &&
            cameraPixelMisses[pixel->identity.object % cameraPixelMisses.size()] != pixel->identity.object;
        if (cameraOnly && !probeCamera) return false;
        if (vertex) snapshot.vertexShader = vertex->identity;
        if (pixel) snapshot.pixelShader = pixel->identity;
        else if (!ps) snapshot.pixelShader.knowledge = Knowledge::Null;
        std::shared_ptr<const Layout> gameLayout;
        if (packageSelection)
        {
            c->IAGetInputLayout(&layout);
            ++admission.packageLayoutGets;
            gameLayout = FindGameLayout(layout.Get(), capture->generation);
        }
        const PackageDrawInputs packageInputs{gameLayout && !gameLayout->failure ? ReadVertexSlots(*gameLayout, vertex.get()) : 0,
            vertex.get(), pixel.get(), indexed};
        struct IngressSnapshot
        {
            MatchSubject subject;
            bool captured = false, candidate = false;
        };
        std::optional<std::array<IngressSnapshot, MaxOverrideRequirements>> selectedInputs;
        if (!packageSelection) selectedInputs.emplace();
        bool hasCandidate = shaderTarget && selectionRange;
        bool selectionUnknown = false;
        if (packageSelection)
        {
            if (!cameraOnly) CapturePackageTextures(packageInputs);
            // An unqualified binding cannot seed a candidate. Actual Check still
            // authenticates every binding it reaches, including non-candidates.
            for (unsigned i = 0; i < ingressCount; ++i)
            {
                const auto target = ingresses[i];
                std::uint32_t hash = 0;
                if (!packageInputs.Uses(target) || !PackageIngressHash(target, hash)) continue;
                const auto [rules, size] = plan->Candidates(hash, false);
                const auto drawVertex = indexed ? static_cast<std::uint32_t>(base) : first;
                for (std::size_t n = 0; n < size; ++n)
                    if ((selectionPrograms[rules[n].program] & SelectPackageCheck) && rules[n].MatchesDraw(indexed, first, count, drawVertex))
                    {
                        hasCandidate = true; ++admission.candidates;
                        const bool meshIngress = indexed ? target.kind == TargetKind::IndexBuffer :
                            target.kind == TargetKind::VertexBuffer && target.index == 0;
                        if (meshIngress) meshRule = rules[n].program;
                        break;
                    }
            }
            if (hasPackageRasterShaders && !hasCandidate)
            {
                const auto checkShaderCandidate = [&](const Shader* shader) {
                    if (!shader || !shader->identity.hash) return;
                    const auto [rules, size] = plan->Candidates(shader->identity.hash, true);
                    const auto drawVertex = indexed ? static_cast<std::uint32_t>(base) : first;
                    for (std::size_t n = 0; n < size; ++n)
                        if ((selectionPrograms[rules[n].program] & SelectPackageRasterShader) && rules[n].MatchesDraw(indexed, first, count, drawVertex))
                        {
                            hasCandidate = true; ++admission.candidates;
                            return;
                        }
                };
                checkShaderCandidate(vertex.get());
                if (!hasCandidate) checkShaderCandidate(pixel.get());
            }
        }
        else if (!shaderTarget && selectionRange)
        {
            // Read only requested targets with a range-eligible selection.
            // Unknown ingress cannot be silently dropped to run a partial tape;
            // known null/nonmatching inputs are normal. Never require a fake IB
            // for a nonindexed skinning Draw at a VB/texture ingress.
            for (auto it = selectedOverrides.begin(); it != selectionEnd; ++it)
            {
                if (!eligible(*it)) continue;
                admission.expectedHash=it->spec->hash;
                auto& input = (*selectedInputs)[it->ingress];
                const bool index = ingresses[it->ingress].kind == TargetKind::IndexBuffer;
                if (index)
                {
                    indexAdmission.first = first; indexAdmission.count = count;
                    indexAdmission.expected = it->spec->hash;
                }
                if (!input.captured)
                {
                    input.subject.target = ingresses[it->ingress];
                    if (!ReadBinding(input.subject.target, input.subject.binding, index))
                    { ++root.observation.unknown; selectionUnknown = true; continue; }
                    if (!Identity(this, input.subject.binding, input.subject.resource))
                    {
                        if (index)
                        {
                            indexAdmission.last = IndexAdmission::InvalidIdentity;
                            ++indexAdmission.counts[static_cast<unsigned>(indexAdmission.last)];
                        }
                        else BindingFailure(5);
                        ++root.observation.unknown; selectionUnknown = true; continue;
                    }
                    input.captured = true;
                }
                const auto& identity = input.subject.resource;
                if (index)
                {
                    indexAdmission.actual = identity.hashKnown ? identity.upstreamHash : 0;
                    indexAdmission.contentKnown = identity.contentKnown;
                    indexAdmission.last = identity.knowledge == Knowledge::Null ? IndexAdmission::Null :
                        !identity.hashKnown ? IndexAdmission::NoHash :
                        identity.upstreamHash == it->spec->hash ? IndexAdmission::Hit : IndexAdmission::Miss;
                    ++indexAdmission.counts[static_cast<unsigned>(indexAdmission.last)];
                }
                if (identity.knowledge == Knowledge::Known && identity.hashKnown)
                {
                    ++admission.hashes;
                    if (identity.upstreamHash != it->spec->hash)
                    { ++admission.misses; admission.lastMissHash=identity.upstreamHash; }
                }
                if (identity.knowledge == Knowledge::Known && identity.hashKnown &&
                    identity.origin == ResourceOrigin::Game && identity.upstreamHash == it->spec->hash)
                { input.candidate = hasCandidate = true; ++admission.candidates; }
            }
        }
        if (shaderTarget && hasCandidate)
        {
            auto& input = (*selectedInputs)[0];
            auto& subject = input.subject; subject.target = ingresses[0];
            hasCandidate = CurrentBinding(subject.target, subject.binding) &&
                ShaderQuery(this, subject.target, subject.binding, subject.shader) &&
                subject.shader.hash == selectedOverrides[0].spec->hash;
            input.captured = input.candidate = hasCandidate;
        }
        // Preserve the original all-ingress rejection for a selected tape.
        // A known nonselected observation can still be independent of unknown
        // unrelated selection metadata, guarded against all replacement effects.
        bool privateCompute = false;
        const bool checkObserver = probeCamera && !hasCandidate && observers.Active();
        const auto observer = checkObserver ? ObserveUnselected(vertex, pixel, returned, privateCompute) : ObserverIngress::None;
        if (observer == ObserverIngress::CpuPending) return false;
        const bool cameraProbeOnly = probeCamera && !hasCandidate && observer == ObserverIngress::None;
        if (hasCandidate || cameraProbeOnly) ++selectedRaster.candidates;
        if (hasCandidate && selectionUnknown) return false;
        const auto hud = packageSelection && hasCandidate && meshRule == InvalidId && vertex && pixel
            ? shaderSkip.Evaluate(*commands, snapshot.draw, vertex->identity, pixel->identity, selectionPrograms.data())
            : PackageShaderSkip::Decision::Unqualified;
        bool independentShader = false;
        if (hud != PackageShaderSkip::Decision::Unqualified)
        {
            c->HSGetShader(&hs, nullptr, nullptr); c->DSGetShader(&ds, nullptr, nullptr); c->GSGetShader(&gs, nullptr, nullptr);
            independentShader = !hs && !ds && !gs && Current(capture->device.Get(), c, snapshot.epochs);
            if (independentShader && hud == PackageShaderSkip::Decision::Hidden)
            { ++root.observation.matched; ++root.observation.executed; return true; }
            if (independentShader && !probeCamera) return false;
        }
        if (hasCandidate && !independentShader && apmiDispatchRules && apmiDispatchWindow.BlocksSelection(hasCandidate, ApmiNativeFrame(), captureRouting.ApmiDispatchEpoch(capture->routeSlot)))
        {
            ++admission.apmiFrameUnavailable;
            return false;
        }
        auto* mesh = meshRule < meshSamples.size() ? &meshSamples[meshRule] : nullptr;
        if (mesh) ++mesh->matched;
        const bool observing = !hasCandidate && !cameraProbeOnly;
        bool streamProbe = false;
        if (!indexed && !ps && vertex)
        {
            c->GSGetShader(&gs, nullptr, nullptr);
            if (gs)
            {
                c->IAGetPrimitiveTopology(&snapshot.topology);
                streamProbe = snapshot.topology == D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
            }
        }
        bool trackMeshAttempt = false;
        if (instancedStream && (observing || !streamProbe || meshRule == InvalidId)) return false;
        const auto noteStream = [&](StreamAdmission step, const Dx11ExecutionResult* result = nullptr) {
            if (!streamProbe) return;
            constexpr std::array<std::string_view, static_cast<unsigned>(StreamAdmission::Count)> stages{
                "no-candidate", "stage-contract", "missing-identity", "input-contract", "vertex-binding",
                "pipeline-pending", "pipeline-refused", "no-commands", "packet-busy", "execute", "submitted"};
            const auto stage = static_cast<unsigned>(step);
            if (trackMeshAttempt)
                for (const auto& output : capture->streamTargets) if (output)
                    output->meshAttempt = {generation, meshFrame, invocation, meshRule, stages[stage]};
            if (instancedStream)
            {
                if (step != StreamAdmission::Submitted || std::exchange(reportedInstancedStream, true)) return;
            }
            else
            {
                const bool firstStage = ++streamAdmission[stage] == 1;
                if (meshRule != InvalidId ? !FirstMeshSample(meshRule, stage) : !firstStage) return;
            }
            const auto geom = FindGameShader(gs.Get(), capture->generation);
            const auto& position = snapshot.vertexIdentities[0];
            const auto& blend = snapshot.vertexIdentities[1];
            LOG_INFO("MI stream producer: pid={} session={} vs={:016X} gs={:016X} first={} count={} vb0={:08X}/{} vb1={:08X}/{} stage={} execution={} prepare={} reason={} slot={} detail={} reader={} readerObject={} frame={} draw={} rule={} outerDrawType={}",
                GetCurrentProcessId(), generation, vertex->identity.hash, geom ? geom->identity.hash : 0,
                first, count, position.upstreamHash, position.hashKnown, blend.upstreamHash, blend.hashKnown,
                stages[stage], result ? static_cast<unsigned>(result->error) : 0,
                result ? static_cast<unsigned>(result->prepared.error) : 0,
                result && result->failureReason ? result->failureReason : "none",
                result ? result->failureSlot : UINT_MAX, result ? result->failureDetail : 0,
                result && vertexReaderRefusal ? vertexReaderRefusal : "none", result && vertexReaderRefusal ? vertexReaderObject : 0,
                meshFrame, invocation,
                meshRule != InvalidId ? plan->Programs()[meshRule].name : "unknown", static_cast<unsigned>(snapshot.draw.physicalCall));
        };
        if (observing)
        {
            noteStream(StreamAdmission::NoCandidate);
            if ((checkObserver ? observer : ObserveUnselected(vertex, pixel, returned, privateCompute)) != ObserverIngress::Packet) return false;
            streamProbe = false; // observation is not a replacement attempt
        }
        // Only an actual resource observation that needs GPU-visible parameter
        // effects reaches the existing whole pipeline/reader/packet path.
        if (indexed && !privateCompute)
        {
            Binding binding;
            if (!CurrentBinding({TargetKind::IndexBuffer, 0}, binding))
            { ++root.observation.unknown; return SrmiFallback("index-binding"); }
        }
        if (!packageSelection)
        {
            c->IAGetInputLayout(&layout);
            gameLayout = FindGameLayout(layout.Get(), capture->generation);
        }
        c->HSGetShader(&hs, nullptr, nullptr); c->DSGetShader(&ds, nullptr, nullptr);
        if (!gs) c->GSGetShader(&gs, nullptr, nullptr);
        if (hs || ds)
        { noteStream(StreamAdmission::StageContract); ++root.observation.unknown; root.Message("Unsupported: bound HS/DS has no authenticated automatic-stage contract"); return SrmiFallback("tessellation"); }
        const auto geometry = FindGameShader(gs.Get(), capture->generation);
        if (gs && (!geometry || !geometry->stream.qualified || !capture->streamCoverage))
        { noteStream(StreamAdmission::StageContract); ++root.observation.unknown; root.Message("Unsupported: unknown GS/SO automatic-stage contract"); return SrmiFallback("geometry-stage"); }
        trackMeshAttempt = streamProbe && meshRule != InvalidId && geometry && drawStreamGap == capture->streamBindingGap;
        if (instancedStream && (!trackMeshAttempt || !gameLayout || gameLayout->failure || !geometry->stream.vertexPassthrough ||
            geometry->stream.maxVertices != 1 || geometry->stream.instances != 1 || !geometry->stream.strides[0])) return false;
        if (trackMeshAttempt)
            for (const auto& output : capture->streamTargets) if (output)
                output->packageProducerSession = generation;
        if (!vertex || (ps && !pixel) || !gameLayout)
        {
            if (mesh && !observing)
                RecordPipelineIdentityFailure(*mesh, vs.Get(), ps.Get(), layout.Get(),
                    !vertex ? PipelineFailureStage::Vertex : ps && !pixel ? PipelineFailureStage::Pixel : PipelineFailureStage::Layout);
            noteStream(StreamAdmission::MissingPipelineIdentity); ++admission.pipelineMissing; ++root.observation.unknown;
            return SrmiFallback("pipeline-identity");
        }
        snapshot.vertexShader = vertex->identity;
        if (pixel) snapshot.pixelShader = pixel->identity;
        else snapshot.pixelShader.knowledge = Knowledge::Null;
        ++root.observation.matched;
        c->IAGetPrimitiveTopology(&snapshot.topology);
        const bool supportedTopology = snapshot.topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
            snapshot.topology == D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
        const unsigned rejected = (supportedTopology ? 0u : 1u) | (vertex->inputs.qualified ? 0u : 2u) |
            (!pixel || pixel->plain ? 0u : 4u) | (gameLayout->failure ? 8u : 0u);
        if (rejected)
        {
            noteStream(StreamAdmission::InputContract);
            ++root.observation.unknown;
            if (!observing)
            {
                char detail[160]{};
                std::snprintf(detail, sizeof(detail), "Unsupported draw: topology=%u VS=%s PS=%s layout=%s",
                    unsigned(snapshot.topology), vertex->inputs.qualified ? "ok" : vertex->vertexInputFailure,
                    pixel && !pixel->plain ? pixel->pixelInputFailure : "ok", gameLayout->failure ? gameLayout->failure : "ok");
                root.Message(detail);
                if (rejected & ~loggedRasterRejections)
                {
                    loggedRasterRejections |= rejected;
                    LOG_WARN("MI draw rejected: pid={} capture={} session={} draw={} vs={:016X} ps={:016X} layoutId={} reason={} "
                        "VS(linkage={},reflect=0x{:08X},desc=0x{:08X},version=0x{:X},interfaces={}) "
                        "PS(linkage={},reflect=0x{:08X},desc=0x{:08X},version=0x{:X},interfaces={})",
                        GetCurrentProcessId(), capture->generation, generation, invocation, vertex->identity.hash,
                        pixel ? pixel->identity.hash : 0, gameLayout->id, detail,
                        vertex->creationLinkage, unsigned(vertex->reflectResult), unsigned(vertex->descResult),
                        vertex->reflectedVersion, vertex->interfaceSlots,
                        pixel && pixel->creationLinkage, pixel ? unsigned(pixel->reflectResult) : 0u,
                        pixel ? unsigned(pixel->descResult) : 0u, pixel ? pixel->reflectedVersion : 0u,
                        pixel ? pixel->interfaceSlots : 0u);
                }
            }
            return SrmiFallback("input-contract", rejected);
        }
        std::array<UINT, GimiVertexSlots> strides{};
        std::uint32_t replacementOnlySlots = 0;
        ApmiInheritedColor inheritedColor;
        const auto vertexSlots = ReadVertexSlots(*gameLayout, vertex.get());
        const bool apmiLayout = packageSelection && hasCandidate && !independentShader && ApmiSkinIndexed(snapshot.draw) && ApmiFrame() &&
            ((mesh && apmiShaders && plan->Touches().apmiSkin) || (hasPackageRasterShaders && CurrentGame() == Game::AzurPromilia));
        if (apmiLayout && !gs)
        {
            if (!Current(capture->device.Get(), c, snapshot.epochs))
            {
                if (mesh) ++mesh->vertexBindingMiss;
                ++root.observation.unknown;
                if (mesh && FirstMeshSample(meshRule, static_cast<unsigned>(StreamAdmission::Count) + 1))
                    LOG_INFO("APMI layout snapshot expired: pid={} capture={} session={} frame={} draw={} rule={}",
                        GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, plan->Programs()[meshRule].name);
                return SrmiFallback("apmi-layout-epoch");
            }
            const auto slots = ReadDx11ApmiLayout(*c, vertexSlots);
            strides = slots.strides;
            inheritedColor = slots.color;
            replacementOnlySlots = vertexSlots & slots.ReplacementOnlyHistory();
        }
        else for (UINT slot = 0; slot < GimiVertexSlots; ++slot) if (vertexSlots & (1u << slot))
        {
            Binding binding;
            const Target target{TargetKind::VertexBuffer, slot};
            const char* vertexFailure = privateCompute || apmiLayout ? "compute-metadata" : "read-binding";
            if (!((privateCompute || apmiLayout) ? CurrentMetadataBinding(target, binding) :
                ReadBinding(target, binding, false, &vertexFailure)))
            {
                noteStream(StreamAdmission::VertexBinding);
                if (mesh) ++mesh->vertexBindingMiss;
                if (indexed && mesh && FirstMeshSample(meshRule, static_cast<unsigned>(StreamAdmission::Count) + 1))
                {
                    ComPtr<ID3D11Buffer> buffer; UINT stride = 0, offset = 0;
                    c->IAGetVertexBuffers(slot, 1, &buffer, &stride, &offset);
                    const auto owner = FindGameResource(buffer.Get(), capture->generation);
                    LOG_INFO("MI indexed vertex read refused: session={} frame={} draw={} rule={} first={} count={} slot={} stride={} offset={} bound={} tracked={} object={} revision={} writerFrame={} writerRevision={} currentWrite={} unavailable={} missedWrite={} bindingStage={} streamCoverage={} gpuOrdered={} soBytes={}:{} packageWriterFrame={} packageWriterDraw={} packageWriterRev={} packageBytes={}:{}",
                        generation, meshFrame, invocation, plan->Programs()[meshRule].name, first, count, slot, stride, offset, bool(buffer),
                        bool(owner), owner ? owner->readObject : 0, owner ? owner->gpuRevision : 0,
                        owner ? owner->dispatchWrite.frame : 0, owner ? owner->dispatchWrite.revision : 0,
                        owner && owner->HasDispatchWrite(generation, meshFrame), owner && owner->Unavailable(),
                        owner && owner->dispatchWriteMissed.load(std::memory_order_acquire),
                        vertexFailure, capture->streamCoverage, owner && owner->gpuOrdered,
                        owner ? owner->soWriteBegin : 0, owner ? owner->soWriteEnd : 0,
                        owner ? owner->meshWriter.frame : 0, owner ? owner->meshWriter.draw : 0,
                        owner ? owner->meshWriter.revision : 0, owner ? owner->meshWriter.begin : 0,
                        owner ? owner->meshWriter.end : 0);
                    if (owner && owner->gpuBuffer)
                        LOG_INFO("MI vertex proof: session={} frame={} draw={} object={} revision={} mapped={} resourceGap={} routeGap={} bindingGap={} effectiveOrdered={}", generation, meshFrame, invocation, owner->readObject, owner->gpuRevision, owner->Mapped(), owner->soGap, captureRouting.StreamGapEpoch(owner->soRouteSlot), capture->streamBindingGap, GameIdentity(*owner).gpuOrdered);
                }
                ++root.observation.unknown; return SrmiFallback("vertex-binding", 0, slot);
            }
            strides[slot] = binding.stride;
        }
        const PipelineKey key{gameLayout->id, vertex->identity.object, pixel ? pixel->identity.object : 0,
            strides, snapshot.topology, geometry ? geometry->identity.object : 0, replacementOnlySlots, apmiLayout && !gs, inheritedColor};
        const auto use = cameraProbeOnly ? PipelineUse::CameraProbe : observing ? PipelineUse::Observer :
            streamProbe ? PipelineUse::StreamProducer : PipelineUse::Replacement;
        const auto* entry = pipelines.Find(key, use, invocation);
        if (!entry && packageSelection && trackMeshAttempt && use == PipelineUse::StreamProducer && !instanced &&
            CurrentGame() == Game::Genshin)
            entry = FirstStreamPipeline({key, gameLayout, vertex, pixel, geometry, vs, ps, use});
        if (!entry && packageSelection && mesh && indexed && !instanced && !gs &&
            use == PipelineUse::Replacement && CurrentGame() == Game::Genshin && FirstIndexPrimaryEligible())
        {
            Dx11RetainedBinding index;
            if (ResolveGame(snapshot.indexBinding, index) && index.value.buffer &&
                Indices(index.value, static_cast<DXGI_FORMAT>(snapshot.indexBinding.format),
                        snapshot.indexBinding.offset, first, count, snapshot.indices) && HasCurrentIndexedWriter(vertexSlots))
                entry = FirstIndexedPipeline({key, gameLayout, vertex, pixel, geometry, vs, ps, use});
        }
        if (!entry)
        {
            noteStream(StreamAdmission::PipelinePending);
            if (!observing) ++selectedRaster.pipelineMiss;
            if (mesh) ++mesh->pipelineMiss;
            if (pipelineRequests.Add({key, gameLayout, vertex, pixel, geometry, vs, ps, use}))
            {
                root.Message("UNKNOWN: exact pipeline queued for Present preparation");
            }
            return SrmiFallback("pipeline-pending");
        }
        currentPipeline = entry->pipeline;
        if (!currentPipeline)
        {
            noteStream(StreamAdmission::PipelineRefused);
            if (!observing) RecordPipelinePreparationRefusal(mesh, *vertex, pixel.get(), entry->failure);
            return SrmiFallback("pipeline-refused");
        }
        snapshot.layout = currentPipeline->qualified;
        ProgramInvocation cameraInvocation;
        if (cameraProbeOnly)
        {
            if (!currentPipeline->pixelReplacement) return false;
            const auto camera = currentPipeline->pixelReplacement->CameraFadeProgram();
            for (unsigned index = 0; index < currentPipeline->programCount; ++index)
            {
                const auto& invocationRoot = currentPipeline->programs[index];
                const auto& program = plan->Programs()[invocationRoot.program];
                if (!program.commands[0].empty() || !program.commands[1].empty()) return false;
                if (invocationRoot.program == camera) cameraInvocation = invocationRoot;
            }
            if (cameraInvocation.program == InvalidId) return false;
        }
        if (indexed && !privateCompute && !snapshot.indices.known)
        {
            Dx11RetainedBinding index;
            if (!ResolveGame(snapshot.indexBinding, index))
            {
                if (mesh) ++mesh->indexBindingMiss;
                return SrmiFallback("index-resolve");
            }
            if (!Indices(index.value, static_cast<DXGI_FORMAT>(snapshot.indexBinding.format),
                         snapshot.indexBinding.offset, first, count, snapshot.indices))
            {
                if (mesh && ++mesh->indexWindowMiss <= 4)
                    LOG_INFO("MI index window miss: session={} frame={} draw={} rule={} vs={} ps={} object={} revision={} format={} offset={} first={} count={} set={}",
                        generation, meshFrame, invocation, plan->Programs()[meshRule].name, vertex->identity.hash,
                        pixel ? pixel->identity.hash : 0, index.value.identity.object, index.value.identity.contentGeneration,
                        unsigned(snapshot.indexBinding.format), snapshot.indexBinding.offset, first, count,
                        WindowBucket({true, index.value.identity, static_cast<DXGI_FORMAT>(snapshot.indexBinding.format),
                                      snapshot.indexBinding.offset, first, count}));
                return SrmiFallback("index-window");
            }
        }
        // The cache is direct-mapped. Validate each entry against its complete
        // sibling result before the next ingress can evict the slot. Retain only
        // fixed numeric requirements, not references into that mutable cache.
        std::array<bool, MaxComponentSelections> selectedMatches{};
        std::array<OverrideRequirement, MaxOverrideRequirements> required{};
        std::uint32_t requiredCount = 0;
        for (std::uint32_t i = 0; !observing && selectedInputs && i < ingressCount; ++i) if ((*selectedInputs)[i].candidate)
        {
            const auto& subject = (*selectedInputs)[i].subject;
            const auto& matches = currentPipeline->cache->Lookup(true, snapshot, subject);
            if (matches.status != MatchStatus::Matched)
            { ++root.observation.unknown; return false; }
            const auto hash = shaderTarget ? subject.shader.hash : subject.resource.upstreamHash;
            for (std::uint32_t n = 0; n < selectedCount; ++n)
            {
                const auto& entry = selectedOverrides[n];
                if (entry.ingress != i || !eligible(entry) || entry.spec->hash != hash) continue;
                if (std::find(matches.programs.begin(), matches.programs.begin() + matches.count,
                              entry.spec->program) == matches.programs.begin() + matches.count) return false;
                selectedMatches[n] = true;
            }
        }
        // Compact in original Plan order, independently of ingress ordering.
        // CommandState rejects duplicate/out-of-order programs and requires all
        // of these exact bindings to reach real PRE Check in the SAME tape.
        for (std::uint32_t n = 0; n < selectedCount; ++n) if (selectedMatches[n])
        {
            // Keep the original interpreter/tape bound. Never truncate a
            // package selection to manufacture a partially checked draw.
            if (requiredCount == required.size())
            { ++root.observation.unknown; root.Message("Unsupported: more than 32 exact requirements on one draw; complete MOD tape refused"); return false; }
            const auto& entry = selectedOverrides[n];
            const auto& subject = (*selectedInputs)[entry.ingress].subject;
            required[requiredCount++] = {entry.spec->program, subject.target, subject.binding};
        }
        if (!observing && !packageSelection && !requiredCount) return false;
        if (!currentPipeline->programCount)
        { noteStream(StreamAdmission::NoCommands); ++root.observation.unknown; root.Message("Unsupported: selected resource has no matched automatic VS/PS entry; TextureOverride is check-only"); return SrmiFallback("no-commands"); }
        const bool useRasterBatch = packageSelection && !observing && !quarantined;
        const bool rasterSlot = AdmitRasterPacket(useRasterBatch);
        const auto packetBusy = [&] {
            noteStream(StreamAdmission::PacketBusy);
            if (mesh)
            {
                ++mesh->busy;
                if (indexed && FirstMeshSample(meshRule, static_cast<unsigned>(StreamAdmission::Count)))
                    LOG_INFO("MI mesh packet busy: pid={} session={} frame={} draw={} rule={} vs={:016X} ps={:016X} first={} count={} batchEligible={}",
                        GetCurrentProcessId(), generation, meshFrame, invocation, plan->Programs()[meshRule].name,
                        snapshot.vertexShader.hash, snapshot.pixelShader.hash, first, count, useRasterBatch);
            }
            ++root.observation.busy;
            if (!observing)
            {
                ++selectedRaster.executorRefused;
                selectedRaster.lastError = static_cast<unsigned>(Dx11ExecutionError::Busy);
                selectedRaster.lastPrepare = 0;
                selectedRaster.lastVs = snapshot.vertexShader.hash;
                selectedRaster.lastPs = snapshot.pixelShader.hash;
            }
            return SrmiFallback("packet-busy");
        };
        const bool skipOnlyUnderPressure = !rasterSlot && useRasterBatch && indexed && mesh;
        if (!rasterSlot && !useRasterBatch) return packetBusy();
        const auto packageScope = packageSelection && !observing
            ? PackageTextureCheckScope{&packageInputs, &PackageDrawInputs::UsesInput, selectionPrograms.data(),
                apmiLayout && useRasterBatch && !gs}
            : PackageTextureCheckScope{};
        DrawQueryAdapter queries(*currentPipeline->cache, *plan, snapshot,
            {this, &Read, &Identity, &ShaderQuery, &ShaderFilter, &OutputDescriptors, &ReadConstant, &DrawNativeValue}, true, packageScope);
        // Resource Lookup above is eligibility only. Actual TextureOverride
        // commands run solely when the ordered shader entry reaches Check.
        // The prepared fixed list gives VS PRE -> PS PRE -> original/skip ->
        // VS POST -> PS POST through the same ordered VM invocation.
        Dx11ExecutionRequest request;
        request.enabled = true; request.device = capture->device.Get(); request.context = c;
        request.commands = commands.get(); request.programs = currentPipeline->programs.data();
        request.programCount = currentPipeline->programCount;
        if (observing)
        {
            request.observationPrograms = observers.Programs(); request.requiredProgram = observerRequiredRoot;
            request.requiredOverrides = observerRequirements.data(); request.requiredOverrideCount = observerRequirementCount;
        }
        else if (cameraProbeOnly)
        {
            request.programs = &cameraInvocation; request.programCount = 1;
            request.requiredProgram = cameraInvocation.program;
        }
        else if (shaderTarget) request.requiredProgram = selected; // existing single ShaderOverride contract
        else if (packageSelection) request.requirePackageCheck = true;
        else { request.requiredOverrides = required.data(); request.requiredOverrideCount = requiredCount; }
        if (!observing) request.selectionPrograms = selectionPrograms.data();
        request.draw = snapshot.draw; request.queries = queries.Commands(); request.statics = statics;
        request.bufferCompute=buffers;
        request.privateComputeObservation=privateCompute;
        request.isolatePackageStream = packageSelection && streamProbe && meshRule != InvalidId;
        request.skipOnlyUnderPressure = skipOnlyUnderPressure;
        request.useRasterBatch = useRasterBatch;
        request.allowGenericApmi = hasPackageRasterShaders && CurrentGame() == Game::AzurPromilia;
        request.allowNativeReturnJournal = (key.apmiIndexedLayout || request.allowGenericApmi) && returned;
        request.allowNativeSnapshotDraw = key.apmiIndexedLayout && returned;
        if (useRasterBatch && apmiShaders && ApmiSkinIndexed(request.draw) && ApmiFrame())
        { request.apmi = this; request.apmiShaders = apmiShaders; }
        if (buffers) presentNeeded.store(true,std::memory_order_release);
        request.pipeline = {currentPipeline, currentPipeline->contract, layout.Get(), vs.Get(), ps.Get(),
            currentPipeline->qualified, snapshot.vertexShader, snapshot.pixelShader, snapshot.epochs, snapshot.topology};
        request.pipeline.iniParameterSlotUnused = vertex->iniParameterSlotUnused && (!pixel || pixel->iniParameterSlotUnused);
        request.pipeline.pixelReplacement = currentPipeline->pixelReplacement;
        request.pipeline.vertexReplacement = currentPipeline->vertexReplacement;
        request.pipeline.vertexInputs = &vertex->inputs;
        request.pipeline.pixelInputs = pixel ? &pixel->pixelInputs : nullptr;
        request.pipeline.vertexRangeContext = currentPipeline->rangeContext.Get();
        if (geometry)
        {
            request.pipeline.geometryShader = gs.Get(); request.pipeline.geometryIdentity = geometry->identity;
            request.pipeline.geometryInputs = &geometry->inputs; request.pipeline.streamContract = &geometry->stream;
        }
        request.resources = this; request.owner = this; request.original = original; request.originalDraw = originalDraw; request.originalInstanced = originalInstanced;
        request.submitInstancedStream = submitInstancedStream;
        vertexReaderRefusal = nullptr;
        const auto result = executor->Execute(request);
        if (result.nativeReturnJournalPending)
        {
            if (returned && Current(request.device, c, snapshot.epochs) && returned->Arm(c, invocation))
            {
                observedContract = root.loaded;
                if (mesh) ++mesh->nativeJournalArmed;
            }
            else { commands->Discard(); ++root.observation.unknown; }
            return false;
        }
        if (!rasterSlot && (result.error == Dx11ExecutionError::Busy || result.error == Dx11ExecutionError::Retention) &&
            !result.consumed) return packetBusy();
        if (mesh)
        {
            if (result && result.nativeSnapshotOriginal) ++mesh->nativeSnapshotOriginals;
            else if (result.SubmittedSelectedRaster()) ++mesh->submitted;
            else if (result && result.originalSkipped) ++mesh->skipped;
            else if (!result) { ++mesh->refused; mesh->failure = result.error; }
        }
        if (!observing)
        {
            if (result.SubmittedSelectedRaster())
            { noteStream(StreamAdmission::Submitted); ++selectedRaster.submitted; }
            else if (!result)
            {
                noteStream(StreamAdmission::Execute, &result);
                if (apmiLayout && result.error == Dx11ExecutionError::Binding && FirstMeshSample(meshRule,
                    static_cast<unsigned>(StreamAdmission::Count) + 2 + (result.failureOp == UINT_MAX ? 0 :
                    result.failureOp == static_cast<UINT>(ActionOp::OriginalDrawBoundary) ? 1 :
                    result.failureOp == static_cast<UINT>(ActionOp::Compute) ? 2 : 3)))
                {
                    const auto& detail = result.prepared;
                    const auto* source = result.failureOp == UINT_MAX ? nullptr : ExecutionSource(*plan, detail);
                    LOG_INFO("APMI mesh binding refused: pid={} capture={} session={} frame={} draw={} rule={} vs={:016X} ps={:016X} first={} count={} op={} action={} program={} command={} phase={} source={}:{} reason={} slot={} detail={} reader={} consumed={}",
                        GetCurrentProcessId(), capture->generation, generation, meshFrame, invocation, plan->Programs()[meshRule].name,
                        snapshot.vertexShader.hash, snapshot.pixelShader.hash, first, count, result.failureOp, result.action,
                        source ? plan->Programs()[detail.program].name : "unassigned", detail.command, static_cast<unsigned>(detail.phase),
                        source ? PathUtf8(source->file) : "unassigned", source ? source->line : 0,
                        result.failureReason ? result.failureReason : "unspecified", result.failureSlot, result.failureDetail,
                        vertexReaderRefusal ? vertexReaderRefusal : "none", result.consumed);
                }
                if (result.error == Dx11ExecutionError::VertexBounds && result.failureReason &&
                    std::find(reportedVertexBounds.begin(), reportedVertexBounds.end(), result.failureReason) == reportedVertexBounds.end())
                {
                    const auto free = std::find(reportedVertexBounds.begin(), reportedVertexBounds.end(), nullptr);
                    if (free != reportedVertexBounds.end())
                    {
                        *free = result.failureReason;
                        LOG_INFO("MI vertex bounds refused: pid={} session={} vs={:016X} ps={:016X} indexed={} first={} count={} reason={} slot={} detail={} frame={} draw={} action={} program={} command={} phase={} consumed={}",
                            GetCurrentProcessId(), generation, snapshot.vertexShader.hash, snapshot.pixelShader.hash,
                            indexed, first, count, result.failureReason, result.failureSlot, result.failureDetail,
                            meshFrame, invocation, result.action, result.prepared.program, result.prepared.command,
                            static_cast<unsigned>(result.prepared.phase), result.consumed);
                    }
                }
                ++selectedRaster.executorRefused;
                selectedRaster.lastError = static_cast<unsigned>(result.error);
                selectedRaster.lastPrepare = static_cast<unsigned>(result.prepared.error);
                selectedRaster.lastVs = snapshot.vertexShader.hash;
                selectedRaster.lastPs = snapshot.pixelShader.hash;
                const auto& failure = result.prepared;
                if (result.error == Dx11ExecutionError::Prepare && failure.error == ExecutionError::UnknownBinding)
                    ReportBindingFailure(result, indexed, first, count);
            }
        }
        if (!observing && result.SubmittedSelectedRaster() && !currentPipeline->reportedSelectedSubmission)
        {
            currentPipeline->reportedSelectedSubmission = true;
            if (packageSelection)
                LOG_INFO("MI package raster submitted: pid={} capture={} session={} vs={:016X} ps={:016X} gs={:016X} indexed={} first={} count={} calls={}",
                    GetCurrentProcessId(), capture->generation, generation, snapshot.vertexShader.hash,
                    snapshot.pixelShader.hash, geometry ? geometry->identity.hash : 0, indexed, first, count, result.rasterCalls);
            for (std::uint32_t n = 0; n < selectedCount; ++n) if (selectedMatches[n])
                LOG_INFO("MI selected raster submitted: pid={} capture={} session={} target={:016X} vs={:016X} ps={:016X} indexed={} first={} count={} calls={} pixelReplacement={} vertexReplacement={}",
                    GetCurrentProcessId(), capture->generation, generation, selectedOverrides[n].spec->hash,
                    snapshot.vertexShader.hash, snapshot.pixelShader.hash, indexed, first, count, result.rasterCalls,
                    bool(currentPipeline->pixelReplacement), bool(currentPipeline->vertexReplacement));
        }
        const bool recovered=result && (root.observation.executed==0 || root.observation.lastExecution!=0);
        root.observation.lastExecution=static_cast<std::uint32_t>(result.error);
        root.observation.lastAction=result.action;root.observation.lastRasterCalls=result.rasterCalls;
        root.observation.lastPrepare=static_cast<std::uint32_t>(result.prepared.error);
        if(recovered)root.Message("MI scene transaction submitted; physical raster diagnostics available; game acceptance pending");
        if (result.consumed) ++root.observation.executed;
        if (!result && !result.quarantined)
        {
            std::snprintf(root.observation.message,sizeof(root.observation.message),
                "MI raster rejected before submission: execution=%u action=%u prepare=%u program=%u",
                static_cast<unsigned>(result.error),result.action,static_cast<unsigned>(result.prepared.error),result.prepared.program);
            if (result.error == Dx11ExecutionError::Busy || result.error == Dx11ExecutionError::Retention) ++root.observation.busy;
            else ++root.observation.unknown;
            if (result.consumed)
            {
                std::snprintf(root.observation.message,sizeof(root.observation.message),
                    "MI continuation stopped: execution=%u action=%u prepare=%u program=%u; submitted prefix retained, original not replayed",
                    static_cast<unsigned>(result.error),result.action,static_cast<unsigned>(result.prepared.error),result.prepared.program);
            }
            else if (apmiLayout && result.error == Dx11ExecutionError::Binding && result.failureReason)
                std::snprintf(root.observation.message, sizeof(root.observation.message),
                    "APMI binding refused before submission: %s (action=%u program=%u)",
                    result.failureReason, result.action, result.prepared.program);
            else if (result.error == Dx11ExecutionError::VertexConstant && currentPipeline->vertexReplacement &&
                result.vertexConstantSlot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT)
            {
                const auto& replacement = *currentPipeline->vertexReplacement;
                const auto slot = result.vertexConstantSlot;
                const auto* reason = vertexReaderRefusal ? vertexReaderRefusal : result.vertexConstantReason;
                const auto& source = replacement.RequiredConstantBytes()[slot] ?
                    replacement.ConstantLabel(slot) : replacement.SourceLabel();
                std::snprintf(root.observation.message, sizeof(root.observation.message),
                    "Unsupported: %s VS cb%u relative bytes[0..%u): %s; full tape discarded",
                    source.c_str(), slot, result.vertexConstantRequired,
                    reason ? reason : "unknown exact reader owner/range");
                const auto slotBit = std::uint32_t{1} << slot;
                if (!(currentPipeline->reportedConstantSlots & slotBit))
                {
                    currentPipeline->reportedConstantSlots |= slotBit;
                    const auto& desc = result.vertexConstantDesc;
                    LOG_WARN("MI VS constant refused: pid={} capture={} session={} selected={} vs={:016X} ps={:016X} indexed={} first={} count={} cb={} requiredBytes={} bufferBytes={} usage={} cpu={} bind={} misc={} stride={} firstConstant={} constantCount={} source={} reason={}",
                        GetCurrentProcessId(), capture->generation, generation, !observing, snapshot.vertexShader.hash,
                        snapshot.pixelShader.hash, indexed, first, count, slot, result.vertexConstantRequired,
                        desc.ByteWidth, unsigned(desc.Usage), desc.CPUAccessFlags, desc.BindFlags, desc.MiscFlags,
                        desc.StructureByteStride, result.vertexConstantFirst, result.vertexConstantCount,
                        source, reason ? reason : "unknown");
                }
            }
            else if (result.error == Dx11ExecutionError::VertexShader && currentPipeline->vertexReplacement)
                std::snprintf(root.observation.message, sizeof(root.observation.message),
                    "Unsupported: %s typed VS source/device/generation or immutable t120 capability; full tape discarded",
                    currentPipeline->vertexReplacement->SourceLabel().c_str());
            else if (result.error == Dx11ExecutionError::Unsupported)
                root.Message("Unsupported: original VS input shape or raster state; draw not replaced");
            else if (result.error == Dx11ExecutionError::UnsupportedParameter)
                root.Message("Unsupported: IniParams reader version/capacity or reserved t120 contract; shader consumer ABI not inferred");
            else if (result.error == Dx11ExecutionError::Raster && !SupportsIndexedInstanced())
                root.Message("Unsupported: tape requires an authentic indexed-instanced bridge; no command submitted");
            else if (result.error == Dx11ExecutionError::OutlineMaterial)
                root.Message("Unsupported: exact Outline nonnull t69/t70 material view violates immutable shape/owner contract; full tape discarded");
            else if (result.error == Dx11ExecutionError::OutlineSampler)
                root.Message("Unsupported: exact Outline actual s15 sampler device/filter contract; no sampler synthesized");
            else if (result.error == Dx11ExecutionError::PixelMaterial)
                root.Message("Unsupported: command-bound DDS differs from actual original PS resource shape at raster; full tape discarded");
            else if (result.error == Dx11ExecutionError::PixelSampler)
                root.Message("Unsupported: original PS actual sampler shape for DDS consumer; no sampler synthesized");
            else if (result.prepared.error == ExecutionError::UnselectedOverride)
            {
                const auto id = result.prepared.program;
                const auto* label = id < selectionLabels.size() && !selectionLabels[id].empty() ?
                    selectionLabels[id].c_str() : "unknown source";
                std::snprintf(root.observation.message, sizeof(root.observation.message),
                    "Unsupported: %s unselected MOD callback; complete tape rolled back before GPU work", label);
            }
            else if (result.prepared.error == ExecutionError::ObservationEffect)
                root.Message("Unsupported: independent observation reached an unselected resource replacement or unqualified automatic effect; whole tape discarded");
            else if (result.prepared.error == ExecutionError::RequiredProgramMissing)
                root.Message("Unsupported: automatic tape missed required shader entry or exact original-binding PRE Check; complete tape discarded");
        }
        // Important: no fallback after an actual boundary or partial command.
        if (result.consumed) return true;
        return SrmiFallback("executor", unsigned(result.error), result.failureSlot, result.failureReason, result.failureDetail);
    }
};

bool CaptureReady(const std::shared_ptr<Capture>& capture, LoadReport& report)
{
    const auto blocked = [&](const char* reason) {
        report.Message(reason);
        LOG_WARN("MI session refused: pid={} generation={} contextCovered={} creationCovered={} opaque={} exhausted={} firstLoss={} routeSlot={}; {}",
            GetCurrentProcessId(), capture ? capture->generation : 0,
            capture && capture->coverage, capture && capture->creations,
            capture && capture->opaque, capture && capture->exhausted,
            CaptureLossName(capture ? captureRouting.FirstLoss(RouteOf(*capture)) : CaptureLoss::None),
            capture ? static_cast<int>(capture->routeSlot) : -1, reason);
    };
    if (capture && capture->creationAttempt && capture->creationResult != NO_ERROR)
    {
        char reason[128];
        std::snprintf(reason, sizeof(reason),
            "UNKNOWN: creation hook install failed (%ld); no automatic retry for this device/request",
            capture->creationResult);
        blocked(reason);
        return false;
    }
    if (!capture || !capture->coverage || !capture->creations || capture->opaque || capture->exhausted)
    {
        blocked(!capture ? "UNKNOWN: no captured DX11 device"
            : capture->opaque ? "UNKNOWN: DX11 capture coverage was lost; restart required"
            : capture->exhausted ? "UNKNOWN: DX11 capture registry or revision budget exhausted"
            : !capture->coverage ? "UNKNOWN: DX11 context or write hooks are not fully covered"
            : "UNKNOWN: DX11 resource creation hooks are not fully covered");
        return false;
    }
    return true;
}
struct PreparedSelection
{
    std::shared_ptr<const Plan> plan;
    std::shared_ptr<const ResourceFiles> files;
    std::shared_ptr<const ShaderRegexLibrary> shaderTools;
    std::vector<SelectedComponent> choices;
    std::vector<BufferResizeRule> resizeRules;
    std::vector<ProgramInvocation> presentPrograms;
    PresentValueRequirements presentValues{};
    bool shaderTarget = false, presentCompute = false;
    std::vector<Target> packageTargets;
    std::vector<bool> apmiDispatchPrograms;
    std::vector<bool> apmiRasterChecks;
};
struct SelectionLoad
{
    Selection selection;
    LoadReport report;
    PreparedSelection prepared;
    std::int64_t queueUs = -1, workerUs = -1, preparedAt = -1;
};

struct SelectionTiming
{
    std::uint64_t revision, captureGeneration;
    std::int64_t begin = NativeTicks();
    std::int64_t queue = -1, worker = -1, readyToSource = -1, save = -1, build = -1, publish = -1;
    std::int64_t admission = -1, deviceOwner = -1, staticResources = -1, compute = -1, executor = -1, text = -1, aliases = -1, sidecar = -1;
    const char* outcome = "source_revoked";

    static double Ms(std::int64_t micros) noexcept { return micros < 0 ? -1. : double(micros) / 1000.; }

    ~SelectionTiming() noexcept
    {
        const auto total = NativeTicks() - begin;
        try
        {
            LOG_INFO("F6 MI apply timing: revision={} capture_generation={} pid={} owner_tid={} result={} source_wall_ms={:.3f} old_save_wall_ms={:.3f} build_wall_ms={:.3f} admission_ms={:.3f} device_owner_ms={:.3f} statics_ms={:.3f} compute_apmi_ms={:.3f} executor_ms={:.3f} text_ms={:.3f} alias_init_ms={:.3f} sidecar_load_ms={:.3f} publish_wall_ms={:.3f} worker_queue_ms={:.3f} worker_plan_wall_ms={:.3f} ready_to_source_ms={:.3f} unentered_ms=-1 nested=true gpu_time=false",
                revision, captureGeneration, GetCurrentProcessId(), GetCurrentThreadId(), outcome, Ms(total), Ms(save), Ms(build),
                Ms(admission), Ms(deviceOwner), Ms(staticResources), Ms(compute), Ms(executor), Ms(text), Ms(aliases), Ms(sidecar), Ms(publish),
                Ms(queue), Ms(worker), Ms(readyToSource));
        }
        catch (...) {}
    }
};

class SelectionPhase
{
    std::int64_t* phase = nullptr;
    std::int64_t begin = 0;
public:
    explicit SelectionPhase(std::int64_t& duration) noexcept { Next(duration); }
    ~SelectionPhase() { Finish(); }
    void Finish() noexcept
    {
        if (phase) *std::exchange(phase, nullptr) = NativeTicks() - begin;
    }
    void Next(std::int64_t& duration) noexcept
    {
        Finish();
        phase = &duration;
        begin = NativeTicks();
    }
};
PreparedSelection PrepareSelection(const Selection& selection, LoadReport& state)
{
    auto components = ParseComponents(selection);
    if (components.error != ComponentError::None)
    { state.Message(ComponentErrorMessage(components.error)); return {}; }
    auto& choices = components.entries;
    const bool package = choices.empty();
    const auto target = package ? Target{} : choices.front().target;
    LoadRequest input;
    if (const char* error = MakeSelectionLoadRequest(selection, HostGraphicsApi::Dx11, input, CurrentGame()))
    { state.Message(error); return {}; }
    auto config = LoadConfig(input);
    if (!config) { state.DiagnosticMessage(config.diagnostics); return {}; }
    for (const auto& warning : config.diagnostics)
        LOG_WARN("MI compatibility: {}:{}: {}", PathUtf8(warning.source.file), warning.source.line, warning.message);
    if (!config.config->host.AcceptsGame(CurrentGame()))
    { state.Message("Unsupported: original HostRoot target does not match the actual MI game"); return {}; }
    if (!config.config->host.rootIni.empty() && !selection.importRoot.empty())
    {
        const auto original = std::filesystem::u8path(selection.importRoot);
        if (!original.is_absolute() || LowerAscii(PathUtf8(std::filesystem::weakly_canonical(original))) !=
            LowerAscii(PathUtf8(config.config->host.rootIni)))
        { state.Message("Unsupported: ImportRoot must equal the compiled HostRoot; one original user-state authority only"); return {}; }
    }
    // Arming creation prerequisites does not authorize a partial executable MOD.
    auto resize = CompileBufferResizeRules(*config.config);
    if (!resize) { state.DiagnosticMessage(resize.diagnostics); return {}; }
    for (const auto& warning : resize.warnings)
        LOG_WARN("MI compatibility: {}:{}: {}", PathUtf8(warning.source.file), warning.source.line, warning.message);
    if (!config.config->host.allowBufferResize && !resize.rules.empty())
    { state.Message("Unsupported: original Rendering.allow_buffer_resize disables required MOD creation-time resize; no rules armed"); return {}; }
    CompileRequest compile; compile.config = config.config; compile.package = package;
    compile.apmiConstantIdentity = package && CurrentGame() == Game::AzurPromilia;
    for (const auto& choice : choices) compile.entries.push_back(choice.component);
    auto plan = CompilePlan(compile);
    if (!plan) { state.DiagnosticMessage(plan.diagnostics); return {}; }
    const bool apmiAttach = plan.plan->Touches().apmiAttach;
    const bool apmiSkin = plan.plan->Touches().apmiSkin;
    const bool genericDispatch = plan.plan->Touches().genericCompute;
    std::vector<bool> apmiDispatchPrograms, apmiRasterChecks;
    if (apmiAttach || apmiSkin || genericDispatch)
    {
        if (!package || CurrentGame() != Game::AzurPromilia || (!apmiAttach && !genericDispatch))
        { state.Message("Unsupported: APMI compute requires an Azur Promilia DX11 package with an exact Attach or generic Compute producer"); return {}; }
        Diagnostic failure;
        if (!QualifyApmiDispatch(*plan.plan, apmiDispatchPrograms, failure))
        { state.DiagnosticMessage({std::move(failure)}); return {}; }
    }
    if (apmiSkin || plan.plan->Touches().apmiConstantIdentity)
    {
        Diagnostic failure;
        if (!QualifyApmiRaster(*plan.plan, apmiRasterChecks, failure))
        { state.DiagnosticMessage({std::move(failure)}); return {}; }
    }
    const bool shaderTarget = target.kind == TargetKind::VertexShader || target.kind == TargetKind::PixelShader;
    for (const auto entry : plan.plan->Entries())
    {
        const auto& program = plan.plan->Programs()[entry];
        const auto choice = std::find_if(choices.begin(), choices.end(),
            [&](const auto& value) { return value.component == program.name; });
        if (choice == choices.end())
        { state.Message("Unsupported: selected entry lost its exact declared target"); return {}; }
        const auto entryTarget = choice->target;
        const bool entryShader = entryTarget.kind == TargetKind::VertexShader || entryTarget.kind == TargetKind::PixelShader;
        const auto* spec = plan.plan->OverrideForProgram(entry);
        if (!spec || spec->matchKind != OverrideMatchKind::Hash || spec->shader != entryShader || entryShader != shaderTarget ||
            (entryShader && plan.plan->Entries().size() != 1))
        { state.Message("Unsupported: select exact resource entries at explicit targets, or one ShaderOverride at its shader trigger"); return {}; }
        if (plan.plan->Entries().size() > 1)
        {
            // Catchall skip/filter/resize siblings still execute through Check,
            // but cannot alone authorize unrelated parts/LODs in a multi-part set.
            const auto& pre = plan.plan->Programs()[entry].commands[0];
            const bool work = std::any_of(pre.begin(), pre.end(), [](const Command& command) {
                return command.op == CommandOp::Reference || command.op == CommandOp::Draw ||
                    command.op == CommandOp::DrawIndexed || command.op == CommandOp::DrawIndexedInstanced ||
                    command.op == CommandOp::DrawIndexedAuto || command.op == CommandOp::DrawIndexedInstancedAuto ||
                    command.op == CommandOp::DrawFromCaller || command.op == CommandOp::Run;
            });
            if (!work)
            { state.Message("Unsupported: multi-part eligibility needs a real PRE bind/draw/run per selected part; skip/filter/resize-only siblings are check-only"); return {}; }
        }
    }
    bool hasAutomaticEntry = plan.plan->HasCameraFade();
    std::vector<ProgramInvocation> presentPrograms;
    PresentValueRequirements presentValues{};
    bool presentCompute = false;
    for (Id programId = 0; programId < plan.plan->Programs().size(); ++programId)
    {
        const auto& program = plan.plan->Programs()[programId];
        for (const auto& phase : program.commands)
        {
            const auto copy = std::find_if(phase.begin(), phase.end(), [&](const Command& command) {
                if (command.op != CommandOp::CopyBuffer) return false;
                const auto kind = plan.plan->Resources()[command.destination.index].kind;
                return !((apmiAttach || genericDispatch) && kind == ResourceKind::RawCopyBuffer) &&
                    !(apmiSkin && kind == ResourceKind::VertexCopyBuffer);
            });
            if (copy != phase.end())
            {
                state.DiagnosticMessage({{DiagnosticCode::Unsupported, copy->source, "APMI copy does not have a qualified producer/reader path; selection was not armed"}});
                return {};
            }
        }
        if (program.kind == ProgramKind::Present && (!program.commands[0].empty() || !program.commands[1].empty()))
        {
            Diagnostic failure; PresentValueRequirements values{};
            bool compute = false;
            if (!ValidatePresentVariables(*plan.plan, programId, failure, values, &compute))
            { state.DiagnosticMessage(std::vector<Diagnostic>{std::move(failure)}); return {}; }
            presentValues[0] |= values[0]; presentValues[1] |= values[1];
            presentCompute |= compute;
            presentPrograms.push_back({programId, {}});
        }
    }
    for (const auto& program : plan.plan->Programs())
    {
        const bool hasCommands = !program.commands[0].empty() || !program.commands[1].empty();
        if (!hasCommands) continue;
        hasAutomaticEntry |= program.kind == ProgramKind::ShaderOverride || program.kind == ProgramKind::ShaderRegex;
        // TextureOverride is a query-only program, not an automatic callback.
        // All its commands/dependencies were compiled; every actual Check
        // queries exact live/simulated bindings and ordered hash siblings.
        // Present's full reachable closure was qualified above. Unknown
        // GUI/CS/arbitrary CustomShader still fail there; typed MRT ref/set is separate.
    }
    if (!hasAutomaticEntry)
    {
        state.Message("Unsupported: the admitted INIs have no automatic ShaderOverride/ShaderRegex entry");
        return {};
    }
    bool hasSelectedRasterShader = false;
    for (Id id = 0; id < plan.plan->Programs().size(); ++id)
    {
        const auto& program = plan.plan->Programs()[id];
        const auto* spec = plan.plan->OverrideForProgram(id);
        if (package && program.kind == ProgramKind::ShaderOverride && spec && spec->matchKind == OverrideMatchKind::Hash &&
            (!program.commands[0].empty() || !program.commands[1].empty()))
            hasSelectedRasterShader = true;
    }
    auto packageTargets = package ? PackageCheckTargets(*plan.plan) : std::vector<Target>{};
    if (packageTargets.size() > MaxOverrideRequirements ||
        (package && packageTargets.empty() && !plan.plan->HasCameraFade() && !genericDispatch && !hasSelectedRasterShader && (!apmiAttach || apmiSkin)))
    { state.Message("Unsupported: package needs an exact native dispatch or 1..32 eligible raster resource checks"); return {}; }
    auto files = PreloadResources(plan.plan);
    if (!files) { state.DiagnosticMessage(files.diagnostics); return {}; }
    for (const auto& resource : plan.plan->Resources())
        if (resource.absentFile)
            LOG_WARN("MI package texture absent; using null: {}:{} [{}] {}", PathUtf8(resource.source.file),
                resource.source.line, resource.name, PathUtf8(resource.filename));
    std::vector<Diagnostic> shaderDiagnostics;
    auto shaderTools = ShaderRegexLibrary::Compile(plan.plan, shaderDiagnostics);
    if (!shaderTools) { state.DiagnosticMessage(shaderDiagnostics); return {}; }
    return {std::move(plan.plan), std::move(files.files), std::move(shaderTools), std::move(choices), std::move(resize.rules),
        std::move(presentPrograms), presentValues, shaderTarget, presentCompute, std::move(packageTargets),
        std::move(apmiDispatchPrograms), std::move(apmiRasterChecks)};
}
std::shared_ptr<Session> BuildSession(State& root, const Selection& selection, PreparedSelection& prepared, LoadReport& state,
                                     SelectionTiming& timing)
{
    SelectionPhase phase(timing.admission);
    auto capture = root.capture;
    const auto& choices = prepared.choices;
    ComPtr<ID3D11Device5> device5; ComPtr<ID3D11DeviceContext4> context4;
    if (FAILED(capture->device.As(&device5)) || FAILED(capture->context.As(&context4)))
    { state.Message("Unsupported: real D3D11 fence retirement unavailable; no MOD GPU commands issued"); return {}; }
    auto session = std::make_shared<Session>(root, capture, prepared.plan);
    session->generation = Ids(); session->consumer = Ids(); session->thread = GetCurrentThreadId();
    session->packageSelection = choices.empty();
    session->localMeshPackage = session->packageSelection && IsLocalMeshSelection(CurrentGame(), selection);
    session->apmiDispatchPrograms = std::move(prepared.apmiDispatchPrograms);
    if (!session->apmiDispatchPrograms.empty())
    {
        session->apmiSnapshots.resize(session->plan->Resources().size());
        session->reportedApmiMaps.resize(session->plan->Resources().size());
    }
    if (session->packageSelection) session->meshSamples.resize(prepared.plan->Programs().size());
    session->selected = session->packageSelection ? InvalidId : prepared.plan->Entries().front();
    session->shaderSelection = prepared.shaderTarget;
    session->ingressCount = static_cast<unsigned>(prepared.packageTargets.size());
    std::copy(prepared.packageTargets.begin(), prepared.packageTargets.end(), session->ingresses.begin());
    // Capture exact plan-owned metadata once in upstream hash/priority/name
    // order. Never parse names or scan the full override graph in a draw.
    for (const auto& spec : session->plan->Overrides())
    {
        const auto choice = std::find_if(choices.begin(), choices.end(), [&](const auto& value) {
            return value.component == session->plan->Programs()[spec.program].name;
        });
        if (choice == choices.end()) continue;
        const auto entryTarget = choice->target;
        auto ingress = std::find(session->ingresses.begin(), session->ingresses.begin() + session->ingressCount, entryTarget);
        if (ingress == session->ingresses.begin() + session->ingressCount)
        {
            if (session->ingressCount == session->ingresses.size())
            { state.Message("Unsupported: exact selection exceeds 32 distinct ingress targets; no session published"); return {}; }
            session->ingresses[session->ingressCount++] = entryTarget;
        }
        session->selectedOverrides[session->selectedCount++] =
            {&spec, static_cast<std::uint32_t>(ingress - session->ingresses.begin())};
    }
    if (session->selectedCount != choices.size())
    { state.Message("Unsupported: incomplete exact ingress selection; no session published"); return {}; }
    // Required declarations/resources stay complete. Callback execution is
    // separately limited to explicit selections within the selected MOD root.
    // Original host/core/library dependencies keep their original semantics.
    session->selectionPrograms.resize(session->plan->Programs().size());
    session->selectionLabels.resize(session->selectionPrograms.size());
    const auto& configuration = *session->plan->Configuration();
    for (Id id = 0; id < session->plan->Programs().size(); ++id)
    {
        const auto& program = session->plan->Programs()[id];
        const auto* origin = configuration.RootFor(program.source.file);
        if (!origin)
        { state.Message("Unsupported: executable program has no admitted source root"); return {}; }
        const bool selectedPackage = configuration.IsSelectedPackage(*origin);
        const bool callback = program.kind == ProgramKind::TextureOverride ||
            program.kind == ProgramKind::ShaderOverride || program.kind == ProgramKind::ShaderRegex;
        auto& admission = session->selectionPrograms[id];
        if (selectedPackage && callback)
            session->selectionLabels[id] = PathUtf8(program.source.file) + ":" + std::to_string(program.source.line);
        if (selectedPackage && program.kind == ProgramKind::ShaderRegex && std::any_of(session->plan->ShaderRegexGroups().begin(),
            session->plan->ShaderRegexGroups().end(), [&](const auto& group) { return group.program == id && group.cameraFade; }))
        {
            admission = SelectPassive;
            if (session->selected == InvalidId) session->selected = id;
        }
        else if (selectedPackage && !session->apmiDispatchPrograms.empty() && session->apmiDispatchPrograms[id])
        {
            admission = SelectPackageDispatch;
            if (!session->ingressCount && session->selected == InvalidId) session->selected = id;
        }
        else if (selectedPackage && !prepared.apmiRasterChecks.empty() && prepared.apmiRasterChecks[id])
            admission = SelectPackageRasterCheck;
        else if (!selectedPackage || !callback) admission = SelectDependency;
        else if (session->packageSelection)
        {
            if (program.commands[0].empty() && program.commands[1].empty()) admission = SelectPassive;
            else
            {
                const auto* rule = session->plan->OverrideForProgram(id);
                if (program.kind == ProgramKind::ShaderOverride && rule && rule->matchKind == OverrideMatchKind::Hash)
                {
                    admission = SelectPackageRasterShader;
                    session->hasPackageRasterShaders = true;
                    if (session->selected == InvalidId) session->selected = id;
                }
                else if (program.kind == ProgramKind::TextureOverride && rule && rule->matchKind == OverrideMatchKind::Hash)
                {
                    admission = SelectPackageCheck;
                    if (session->selected == InvalidId) session->selected = id; // diagnostic source for pipeline qualification
                }
                else
                { state.DiagnosticMessage({{DiagnosticCode::Unsupported, program.source, "Package mode needs exact-hash resource or shader callbacks; use explicit entries for package-authored shader effects"}}); return {}; }
            }
        }
        else if (std::find(session->plan->Entries().begin(), session->plan->Entries().end(), id) != session->plan->Entries().end())
            admission = SelectExplicit;
        else if (program.kind != ProgramKind::ShaderRegex && program.commands[0].empty() && program.commands[1].empty())
            admission = SelectPassive; // filter/resize metadata, no executable effects
        else if (program.kind == ProgramKind::TextureOverride && program.commands[1].empty() &&
            !program.commands[0].empty() && std::all_of(program.commands[0].begin(), program.commands[0].end(),
                [](const Command& command) { return command.op == CommandOp::Skip; }))
            admission = SelectSkipCompanion; // still requires this draw's selected hash/target/binding
    }
    if (session->selected == InvalidId)
    { state.Message("Unsupported: package has no executable exact-hash resource overrides"); return {}; }
    Diagnostic observerFailure;
    if (!session->observers.Compile(*session->plan, observerFailure))
    { state.DiagnosticMessage({observerFailure}); return {}; }
    if (session->packageSelection && session->hasPackageRasterShaders && CurrentGame() == Game::AzurPromilia)
        session->shaderSkip.Compile(*session->plan, session->selectionPrograms);
    if (session->packageSelection && session->plan->Touches().apmiSkin && !session->hasPackageRasterShaders)
        session->apmiIndexRanges.Compile(session->plan->Overrides(), session->selectionPrograms, prepared.packageTargets,
                                         session->observers.Active(), session->plan->HasCameraFade());
    session->rootInputDisabled = !session->plan->Configuration()->host.inputEnabled;
    session->presentPrograms = std::move(prepared.presentPrograms); session->presentValues = prepared.presentValues;
    session->presentCompute = prepared.presentCompute;
    session->shaderTools = std::move(prepared.shaderTools);
    phase.Next(timing.deviceOwner);
    if (FAILED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&session->fence))))
    { state.Message("Unsupported: MOD fence creation failed"); return {}; }
    session->submit = std::move(context4);
    std::uint64_t nesting = 0;
    if (!capture->hooks.enter || !capture->hooks.enter(capture->context.Get(), nesting))
    { state.Message("Unsupported: existing internal suppression unavailable"); return {}; }
    struct Leave { Capture& c; std::uint64_t n; ~Leave() { c.hooks.leave(c.context.Get(), n); } } leave{*capture, nesting};
    phase.Next(timing.staticResources);
    const auto first = Ids(prepared.files->Resources().size());
    auto resources = CreateDx11Resources(prepared.files, capture->device.Get(), capture->generation, first,
                                      TextureHashPolicy(root, *capture));
    if (!resources) { state.DiagnosticMessage(resources.diagnostics); return {}; }
    session->statics = std::move(resources.resources);
    if (!session->plan->Computes().empty() || std::any_of(session->plan->Resources().begin(),session->plan->Resources().end(),
        [](const auto& r) { return r.kind==ResourceKind::WritableStructuredBuffer; }))
    {
        phase.Next(timing.compute);
        std::vector<Diagnostic> diagnostics;
        const auto library=CreateBufferComputeLibrary(session->plan,capture->device.Get(),diagnostics,prepared.files);
        if (!library) { state.DiagnosticMessage(diagnostics); return {}; }
        if (session->plan->Touches().nativeDispatch) session->dispatchShaders = library;
        if (session->plan->Touches().apmiSkin)
        {
            session->apmiShaders = library;
            if (!session->PrepareApmiVertices(state) || !session->PrepareApmiMaterial(state)) return {};
        }
        session->buffers=std::make_shared<Dx11BufferCompute>(capture->device.Get(),session->statics,library);
    }
    phase.Next(timing.executor);
    session->commands = std::make_unique<CommandState>(session->plan);
    if (!session->statics->Initialize(*session->commands)) throw std::runtime_error("Static resource initialization failed");
    const auto actions = session->plan->Limits().actions;
    const auto parameterFlights = prepared.files->Parameters().required || session->presentCompute
        ? std::make_shared<const Dx11ParameterFlights>(capture->device.Get(), session->statics, actions, Flights) : nullptr;
    if (session->dispatchShaders) session->parameterFlights = parameterFlights;
    session->executor = std::make_unique<Dx11Executor>(actions, Flights, capture->device.Get(), session->statics, parameterFlights);
    if (session->presentCompute)
    {
        phase.Next(timing.text);
        std::vector<Diagnostic> diagnostics;
        session->formatText = CreateFormatTextLibrary(session->plan, capture->device.Get(), diagnostics);
        if (!session->formatText) { state.DiagnosticMessage(diagnostics); return {}; }
        session->textRender = CreateNativeTextShaderLibrary(session->plan, capture->device.Get(), diagnostics);
        if (!session->textRender) { state.DiagnosticMessage(diagnostics); return {}; }
        session->compute = std::make_unique<NativeComputeExecutor>(actions,
            Flights, capture->device.Get(), session->statics, session->formatText, session->textRender, parameterFlights);
    }
    phase.Next(timing.aliases);
    session->aliases.resize(session->plan->Resources().size());
    session->aliasScratch.resize(session->aliases.size()); session->aliasStamp.resize(session->aliases.size());
    for (Id id = 0; id < session->aliases.size(); ++id)
    {
        auto& lease = session->aliases[id];
        if (!session->statics->Get(id, lease.value)) throw std::runtime_error("Static alias owner missing");
        if (lease.value.resource) lease.statics = session->statics;
        lease.stableReadOnly = !lease.value.uav || session->plan->Resources()[id].kind == ResourceKind::WritableRawBuffer;
    }
    phase.Next(timing.sidecar);
    // Last semantic initialization, after every declaration/resource setup.
    // This only reads. Initial seed/save occurs on the next safe Present.
    std::string stateError;
    // Host parsing already resolved user_config under its original authority.
    // Initialization remains declarations -> immutable resources -> user state;
    // do not reopen an independently changed root to choose a second authority.
    const auto& importedHost = session->plan->Configuration()->host;
    const auto importRoot = selection.importRoot.empty() && !importedHost.rootIni.empty()
        ? PathUtf8(importedHost.rootIni) : selection.importRoot;
    const auto sidecar = ProductUserStatePath(CurrentGame(), stateError);
    if (sidecar.empty() || !session->userState.Load(*session->commands, sidecar, importRoot,
        stateError, session->plan->Configuration().get()))
    { state.Message(stateError.c_str()); return {}; }
    session->lastStateSaveAttempt = NativeTicks();
    state.stateFile = PathUtf8(session->userState.Path());
    state.hostRoot = PathUtf8(importedHost.rootIni);
    return session;
}
void PublishSessionState(State& state, Session& session, const LoadReport& report) noexcept
{
    const auto& importedHost = session.plan->Configuration()->host;
    std::snprintf(state.observation.stateFile, sizeof(state.observation.stateFile), "%s", report.stateFile.c_str());
    std::snprintf(state.observation.hostRoot, sizeof(state.observation.hostRoot), "%s", report.hostRoot.c_str());
    state.observation.hostNativeSettings = state.observation.hostSourceSettings = state.observation.hostInactiveSettings = 0;
    if (!importedHost.rootIni.empty())
    {
        for (const auto& setting : importedHost.settings)
            switch (setting.kind)
            {
            case HostSettingKind::Native: ++state.observation.hostNativeSettings; break;
            case HostSettingKind::SourceTool: ++state.observation.hostSourceSettings; break;
            case HostSettingKind::Inactive: ++state.observation.hostInactiveSettings; break;
            }
    }
    session.PublishUserState();
    if (session.packageSelection)
    {
        if (session.ingressCount)
            std::snprintf(state.observation.message, sizeof(state.observation.message),
                "Loaded package with %u declared Check targets; waiting for verified draws", session.ingressCount);
        else if (session.plan->CameraFadeOnly()) state.Message("Loaded APMI camera fade; waiting for a matching pixel shader and draw");
        else state.Message("Loaded APMI compute package; waiting for a verified Dispatch");
        return;
    }
    std::snprintf(state.observation.message, sizeof(state.observation.message),
        "Loaded %u exact component(s) at %u ingress(es): waiting for real Check/draw/layout; full MOD/LOD/skeleton not qualified",
        session.selectedCount, session.ingressCount);
}
void Park(State& state) noexcept
{
    dispatchCaptureLive.store(false, std::memory_order_release);
    captureRouting.SetApmiRules({});
    if (!state.active) return;
    state.active->accepting = false;
    // Park is also called by device creation: never do disk IO there. Present
    // must save all committed CPU values before releasing this semantic owner.
    if (!state.active->commands->CanInitialize() || state.nativePresentTicket ||
        state.active->userState.PollDirty(*state.active->commands))
    {
        presentNeeded.store(true, std::memory_order_release);
        state.Message("F6 state pending: old semantic owner retained until safe Present save"); return;
    }
    if (!state.active->HasPackets())
    { captureRouting.SetImmediateThread(RouteOf(*state.active->capture), 0); state.active.reset(); return; }
    for (auto& slot : state.retired) if (!slot)
    { captureRouting.SetImmediateThread(RouteOf(*state.active->capture), 0); slot = std::move(state.active); return; }
    // Never drop an owner to make room. Keep current active object as a closed
    // retirement-only owner and refuse plan replacement until capacity returns.
    state.Message("Retirement capacity full: old owners retained; new plan refused");
}
auto LostCoverage(State& state) noexcept -> void;
void ApplySelection(State& s, Selection& choice, std::uint64_t revision,
                    const NativePresentSourcePtr& source, InputRoot inputRoot)
{
    // A live update waits for room before doing work or closing the old owner.
    if (s.active && (!s.active->commands->CanInitialize() || s.active->thread != GetCurrentThreadId() ||
        (s.active->HasPackets() && std::all_of(s.retired.begin(), s.retired.end(), [](const auto& slot) { return bool(slot); }))))
        return;
    const auto capture = s.capture;
    LoadReport report;
    PreparedSelection prepared;
    std::shared_ptr<Session> candidate;
    std::optional<SelectionTiming> timing;
    if (CaptureReady(capture, report))
    {
        if (!s.preparing)
        {
            if (ModuleLifetime::detaching.load() || ModuleLifetime::processExitRequested.load()) return;
            const auto queuedAt = NativeTicks();
            s.preparing = s.prepareLane.Submit([selection = choice, game = CurrentGame(), queuedAt]() mutable {
                const auto started = NativeTicks();
                SelectionLoad result;
                result.selection = std::move(selection);
                RepairSelectionPaths(result.selection, game);
                result.prepared = PrepareSelection(result.selection, result.report);
                result.preparedAt = NativeTicks();
                result.queueUs = started - queuedAt;
                result.workerUs = result.preparedAt - started;
                return result;
            });
            if (s.preparing)
            {
                s.preparingRevision = revision;
                s.Message("Preparing MOD package on worker");
            }
            return;
        }
        if (!s.preparing->Ready()) return;
        auto task = std::exchange(s.preparing, {});
        if (s.preparingRevision != revision || ModuleLifetime::detaching.load() || ModuleLifetime::processExitRequested.load()) return;
        timing.emplace(revision, capture->generation);
        try
        {
            auto result = task->Take();
            timing->queue = result.queueUs;
            timing->worker = result.workerUs;
            if (result.preparedAt >= 0) timing->readyToSource = timing->begin - result.preparedAt;
            choice = std::move(result.selection);
            report = result.report;
            prepared = std::move(result.prepared);
        }
        catch (const std::exception& e) { report.Message(e.what()); }
        catch (...) { report.Message("Unsupported: MOD CPU preparation failed"); }
        if (s.capture != capture || !source->live.load(std::memory_order_acquire) ||
            s.nativePresentTicket || s.observedRaster) return;
        {
            std::lock_guard request(s.requestMutex);
            if (s.revision != revision || !Enabled()) return;
        }
        if (captureRouting.Lost()) { LostCoverage(s); return; }
        if (prepared.plan && CaptureReady(capture, report))
        {
            // Pending PRE/POST must finish, and the old sidecar must be saved
            // before the new session reads shared persistent variables.
            if (s.active)
            {
                SelectionPhase save(timing->save);
                if (!s.active->SaveUserState(true, revision)) { timing->outcome = "old_save_refused"; return; }
            }
            SelectionPhase build(timing->build);
            try { candidate = BuildSession(s, choice, prepared, report, *timing); }
            catch (const std::exception& e) { report.Message(e.what()); }
            catch (...) { report.Message("Unsupported: MOD device preparation failed"); }
        }
    }
    std::lock_guard request(s.requestMutex);
    if (s.revision != revision || !Enabled() || !source->live.load(std::memory_order_acquire)) return;
    if (captureRouting.Lost()) { LostCoverage(s); return; }
    s.attempted = revision;
    if (!candidate)
    {
        if (timing) timing->outcome = "refused";
        s.Message(report.message);
        LOG_WARN("MI request {} refused; applied={} reason={}", revision, s.loaded, report.message);
        return;
    }
    SelectionPhase publish(timing->publish);
    Park(s);
    if (s.active) { timing->outcome = "retirement_full"; s.attempted = 0; return; }
    s.active = std::move(candidate);
    captureRouting.SetApmiRules(s.active->apmiDispatchRules);
    dispatchCaptureLive.store(bool(s.active->dispatchShaders), std::memory_order_release);
    s.loaded = revision;
    capture->resizeRules = std::move(prepared.resizeRules);
    capture->resizeRevision = revision;
    capture->creationPolicyPublished = true;
    captureRouting.SetImmediateThread(RouteOf(*capture), s.active->thread);
    s.active->SetInputOwner(inputRoot, source);
    PublishSessionState(s, *s.active, report);
    contractRevision.store(revision, std::memory_order_release);
    publish.Finish();
    timing->outcome = "applied";
    LOG_INFO("MI request {} applied: captureGeneration={} sessionGeneration={}", revision, capture->generation, s.active->generation);
}
void LostCoverage(State& state) noexcept
{
    if (state.capture) state.capture->opaque = true;
    if (!state.active) return;
    auto& session = *state.active;
    if (state.observedRaster) { state.observedRaster.Clear(); session.commands->Discard(); }
    // Partial submission may already have quarantined the session for a
    // different reason. Report the capture boundary independently, once.
    if (session.captureLossReported)
    {
        session.Quarantine(nullptr);
        return;
    }
    session.captureLossReported = true;
    const auto route = RouteOf(*session.capture);
    const auto* firstLoss = CaptureLossName(captureRouting.FirstLoss(route));
    char message[192];
    std::snprintf(message, sizeof(message), "Quarantine: MOD coverage lost (%s); submitted owners retained", firstLoss);
    session.Quarantine(message);
    LOG_WARN("MI session quarantined: pid={} captureGeneration={} sessionGeneration={} routeSlot={} firstLoss={} detectingThread={} sessionThread={} matched={} executed={}",
        GetCurrentProcessId(), route.generation, session.generation, route.slot, firstLoss,
        GetCurrentThreadId(), session.thread, state.observation.matched, state.observation.executed);
}
void ConsumeRasterReturn(State& state) noexcept
{
    const auto& session = state.active;
    if (!state.observedRaster || !session || session->thread != GetCurrentThreadId()) return;
    const auto completion = state.observedRaster.Take();
    if (!completion.ticket) return;
    const auto& capture = session->capture;
    const bool paired = completion.returned && Enabled() && state.capture == capture &&
        completion.ticket == session->invocation && state.loaded == session->observedContract &&
        contractRevision.load(std::memory_order_acquire) == session->observedContract &&
        session->accepting && !session->quarantined && capture->coverage && capture->creations &&
        !capture->opaque && !capture->exhausted && !captureRouting.Lost(capture->generation, capture->routeSlot) &&
        session->drawResourceGap == captureRouting.ResourceGapEpoch(capture->routeSlot) &&
        session->drawStreamGap == captureRouting.StreamGapEpoch(capture->routeSlot) &&
        session->drawTextureEpoch == capture->gameBudget->textureEpoch.Read() &&
        session->drawApmiSourceEpoch == capture->gameBudget->apmiSourceEpoch.Read() &&
        SUCCEEDED(capture->device->GetDeviceRemovedReason());
    if (paired) { session->commands->Accept(); ++state.observation.executed; }
    else { session->commands->Discard(); ++state.observation.unknown; }
}
void CreationCoverageLocked(State& state, Capture& capture, bool complete) noexcept
{
    if (capture.creations == complete) return;
    capture.creations = complete;
    RefreshCaptureFlags(state);
    if (complete) state.attempted = 0; // retry only on a real transition; never clears lost/opaque history
    else if (capture.creationPolicyPublished) captureRouting.Lose(RouteOf(capture), CaptureLoss::CreationHooks);
}
} // namespace

static void ApplyMesh(Selection selection, bool reload)
{
    auto& state = Store();
    const bool want = selection.enabled && CurrentGame() != Game::Unknown;
    {
        std::lock_guard lock(state.requestMutex);
        if (!reload && state.selection == selection && enabled.load(std::memory_order_acquire) == want) return;
        if (CurrentGame() == Game::ZenlessZoneZero) zzmi::Configure(selection);
        state.selection = std::move(selection); ++state.revision;
        if (want) captureRetained.store(true, std::memory_order_release);
        else contractRevision.store(0, std::memory_order_release);
        enabled.store(want, std::memory_order_release);
        // Only clear tracking if capture is no longer retained; user toggles off keep passive capture intact.
        if (!want && !CaptureEnabled() && mapCaptureLive.exchange(false, std::memory_order_acq_rel))
            captureRouting.LoseAll(CaptureLoss::TrackingDisabled);
    }
    OptiInput::ReleaseGameCursor(); // only a real changed selection; outside MOD/request locks
    // A disabled request still needs one Present to detach/drain the old plan.
    presentNeeded.store(true, std::memory_order_release);
}
void InputFrame(const OptiInput::KeyboardFrame& frame, bool accepting) noexcept
{
    if (!Enabled()) return;
    // Resolve before the interpreter lock. No external-overlay root can join.
    if (!frame.valid || frame.thread != GetCurrentThreadId()) return;
    if (zzmi::requested.load(std::memory_order_relaxed)) zzmi::InputFrame(frame, accepting);
    auto& s = Store();
    const auto epoch = s.inputInbox.epoch.load(std::memory_order_acquire);
    const auto revision = contractRevision.load(std::memory_order_acquire);
    const auto owner = FindInputRoot(frame.owner);
    if (!owner.window) return;
    CaptureRoute faultRoute;
    try
    {
        if (!s.inputInbox.Publish(frame, owner, accepting, epoch, revision)) return;
        std::unique_lock lock(s.ownerMutex, std::try_to_lock);
        if (!lock.owns_lock()) return;
        if (!Enabled() || !s.active || s.loaded != revision || revision != contractRevision.load(std::memory_order_acquire)) return;
        faultRoute = captureRouting.Read();
        ConsumeRasterReturn(s);
        // No disk IO or GPU call here, even if a native PRE/POST spans the menu.
        s.active->ConsumeInput();
    }
    catch (...) { captureRouting.Lose(faultRoute, CaptureLoss::InputException); }
}
Selection Selected() { auto& s = Store(); std::lock_guard lock(s.requestMutex); return s.selection; }
static void ApplyTextures(mi::textures::Selection selection)
{
    const bool wasEnabled = mi::textures::Enabled();
    mi::textures::Configure(std::move(selection));
    if (mi::textures::Enabled()) captureRetained.store(true, std::memory_order_release);
    if (wasEnabled && !mi::textures::Enabled() && !Enabled())
    {
        if (!CaptureEnabled() && mapCaptureLive.exchange(false, std::memory_order_acq_rel)) captureRouting.LoseAll(CaptureLoss::TrackingDisabled);
        presentNeeded.store(true, std::memory_order_release);
    }
}
static void StopEffective() noexcept;
static void ApplyGrantSelections(State& state, bool reload) noexcept
{
    const bool wanted = state.requestedMesh.enabled || (state.requestedTextures.enabled && !state.requestedTextures.packs.empty());
    grantRequested.store(wanted, std::memory_order_release);
    try {
        const bool granted = wanted && gimi::IsMiAuthorized();
        auto mesh = state.requestedMesh;
        auto textures = state.requestedTextures;
        mesh.enabled &= IsLocalMeshSelection(CurrentGame(), mesh) || granted;
        textures.enabled &= granted;
        ApplyMesh(std::move(mesh), reload);
        ApplyTextures(std::move(textures));
        grantApplied.store(granted, std::memory_order_release);
    } catch (...) {
        StopEffective();
        grantApplied.store(false, std::memory_order_release);
    }
}
void Configure(Selection selection, bool reload)
{
    auto& state = Store();
    std::lock_guard lock(state.grantMutex);
    state.requestedMesh = std::move(selection);
    ApplyGrantSelections(state, reload);
}
void ConfigureTextures(mi::textures::Selection selection)
{
    auto& state = Store();
    std::lock_guard lock(state.grantMutex);
    state.requestedTextures = std::move(selection);
    ApplyGrantSelections(state, false);
}
bool Enabled() noexcept { return enabled.load(std::memory_order_acquire); }
bool CaptureEnabled() noexcept { return Enabled() || mi::textures::Enabled() || captureRetained.load(std::memory_order_acquire); }
void CheckAuthorizationAtPresent() noexcept
{
    if (!grantRequested.load(std::memory_order_acquire)) return;
    if (gimi::IsMiAuthorized() == grantApplied.load(std::memory_order_acquire)) return;
    auto& state = Store();
    std::lock_guard lock(state.grantMutex);
    if (!grantRequested.load(std::memory_order_relaxed)) return;
    const bool granted = gimi::IsMiAuthorized();
    if (granted == grantApplied.load(std::memory_order_relaxed)) return;
    if (granted || IsLocalMeshSelection(CurrentGame(), state.requestedMesh)) ApplyGrantSelections(state, false);
    else {
        StopEffective();
        grantApplied.store(false, std::memory_order_release);
    }
}

bool NeedsPresent() noexcept
{
    CheckAuthorizationAtPresent();
    return presentNeeded.load(std::memory_order_acquire) || mi::textures::NeedsBoundary();
}
static void StopEffective() noexcept
{
    mi::textures::Stop();
    OptiInput::ReleaseGameCursor();
    try {
        auto& s = Store(); std::lock_guard request(s.requestMutex); ++s.revision;
        contractRevision.store(0, std::memory_order_release);
        captureRetained.store(false, std::memory_order_release);
        enabled.store(false, std::memory_order_release);
        if (mapCaptureLive.exchange(false, std::memory_order_acq_rel)) captureRouting.LoseAll(CaptureLoss::TrackingDisabled);
        if (zzmi::requested.load()) zzmi::Configure({});
    }
    catch (...) {}
    presentNeeded.store(true, std::memory_order_release);
}
void StopAccepting() noexcept
{
    auto& state = Store();
    std::lock_guard lock(state.grantMutex);
    state.requestedMesh.enabled = false;
    state.requestedTextures.enabled = false;
    grantRequested.store(false, std::memory_order_release);
    StopEffective();
    grantApplied.store(false, std::memory_order_release);
}

bool SelectPresentSource(IDXGISwapChain* chain,ID3D11Device* device,ID3D11DeviceContext* context,HWND window) noexcept {
    if (!chain || !device || !context || !window) return false;
    const auto size = ReadSwapChainSize(chain);
    try { auto& s=Store(); std::lock_guard lock(s.ownerMutex); s.presentSources.Select(chain,device,context,window,size); return true; }
    catch (...) { return false; }
}
NativePresentSourcePtr AcquirePresentSource(IDXGISwapChain* chain) noexcept {
    try { auto& s=Store(); std::lock_guard lock(s.ownerMutex); return s.presentSources.Acquire(chain); }
    catch (...) { return {}; }
}
PresentSourceResize::PresentSourceResize(IDXGISwapChain* chain) noexcept
{
    if (!chain) return;
    result_ = DXGI_ERROR_WAS_STILL_DRAWING;
    try
    {
        auto& s = Store();
        std::unique_lock lock(s.ownerMutex);
        if (s.resizingPresentSource) return;
        struct Pending { ComPtr<ID3D11Fence> fence; UINT64 value = 0; };
        std::array<Pending, RetiredCapacity + 1> pending{};
        std::size_t count = 0;
        const auto collect = [&](const std::shared_ptr<Session>& session)
        {
            if (!session) return true;
            if (session->meshPresentOpen)
            {
                const auto source = session->meshSource.lock();
                if (source && source->chain.Get() == chain) return false;
            }
            const auto value = session->PresentBufferFence(chain);
            if (value == UINT64_MAX) return false;
            if (value) pending[count++] = {session->fence, value};
            return true;
        };
        if (!collect(s.active) || !std::all_of(s.retired.begin(), s.retired.end(), collect)) return;
        s.resizingPresentSource = chain_ = chain;

        // Keep the source reserved and let the runtime service other work
        // while the signaled immediate-context queue reaches these packets.
        lock.unlock();
        constexpr ULONGLONG waitBudgetMs = 50;
        const auto deadline = GetTickCount64() + waitBudgetMs;
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto& packet = pending[i];
            for (;;)
            {
                const auto completed = packet.fence->GetCompletedValue();
                if (completed == UINT64_MAX) { result_ = DXGI_ERROR_DEVICE_REMOVED; return; }
                if (completed >= packet.value) break;
                if (GetTickCount64() >= deadline) return;
                Sleep(1);
            }
        }
        lock.lock();
        const auto retire = [chain](const std::shared_ptr<Session>& session)
        {
            if (!session) return true;
            const auto value = session->PresentBufferFence(chain);
            if (!value) return true;
            if (value == UINT64_MAX) return false;
            session->PollPacketCompletion();
            return !session->PresentBufferFence(chain);
        };
        if (retire(s.active) && std::all_of(s.retired.begin(), s.retired.end(), retire)) result_ = S_OK;
    }
    catch (...) {}
}
PresentSourceResize::~PresentSourceResize()
{
    if (!chain_) return;
    auto& s = Store();
    std::lock_guard lock(s.ownerMutex);
    s.resizingPresentSource = nullptr;
}
void RefreshPresentSourceSize(IDXGISwapChain* chain) noexcept {
    try
    {
        // Keep successful resize observations ordered without holding the runtime mutex in DXGI.
        static std::mutex resizeSizeMutex;
        const std::lock_guard resizeLock(resizeSizeMutex);
        const auto size = ReadSwapChainSize(chain);
        if (!size.Known()) return;
        auto& s = Store();
        const std::lock_guard lock(s.ownerMutex);
        s.presentSources.ObserveSize(chain, size);
    }
    catch (...) {}
}
void ForgetPresentSource(IDXGISwapChain* chain) noexcept {
    try { auto& s=Store(); std::lock_guard lock(s.ownerMutex); s.presentSources.Forget(chain); } catch (...) {}
}
bool AuthorizeTextures(ID3D11DeviceContext* context) noexcept
{
    const auto route = captureRouting.Read();
    return route && route.context == Pointer(context) && captureRouting.Current(route) && !captureRouting.Lost(route) &&
        textureRouteMaps[route.slot].Unmapped(route.generation);
}
mi::textures::Gate TextureGate(ID3D11DeviceContext* context) noexcept
{
    if (!mi::textures::Enabled() || !AuthorizeTextures(context)) return {};
    auto& s = Store();
    std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock || !s.captureConfirmed || !s.capture || s.capture->context.Get() != context) return {};
    const auto& capture = *s.capture;
    const auto size = s.presentSources.SizeFor(capture.device.Get(), context);
    return {capture.coverage && capture.creations && !capture.opaque && !capture.exhausted && size.Known(),
        size.width, size.height};
}
mi::textures::Source IdentifyTexture(ID3D11DeviceContext* context, ID3D11ShaderResourceView* view, unsigned width, unsigned height) noexcept
{
    const auto route = captureRouting.Read();
    if (!route || route.context != Pointer(context) || captureRouting.Lost(route)) return {};
    const auto tag = FindGameView(view, route.generation);
    if (!tag || !tag->streamFullTexture || !tag->resource->streamTextureValid.load(std::memory_order_acquire) ||
        tag->resource->CoverageUnknown() || (tag->resource->textureEvents.Enabled() && tag->resource->Mapped())) return {};
    const auto& resource = *tag->resource;
    HashPolicy policy;
    policy.resolutionKnown = true;
    policy.screenWidth = width;
    policy.screenHeight = height;
    return {{tag->resource, &resource.streamTextureValid},
        AppendTextureDescriptor(resource.streamTextureDataHash, resource.textureDesc, policy), tag->format};
}
void DeviceCreated(ID3D11Device* device, ID3D11DeviceContext* context, HookServices hooks, bool coverage, CaptureSource source, const NativePresentSourcePtr& nativeSource) noexcept
{
    if (!CaptureEnabled() || !device || !context) return;
    CaptureRoute faultRoute;
    try
    {
        auto& s = Store(); std::lock_guard lock(s.ownerMutex);
        // Select/Forget invalidate the same token under this mutex. No stale
        // Acquire can confirm an owner and discard the new source's candidates.
        if (source==CaptureSource::PresentOwner && (!nativeSource || !nativeSource->generation ||
            !nativeSource->live.load(std::memory_order_acquire) || nativeSource->device.Get()!=device ||
            nativeSource->context.Get()!=context)) return;
        faultRoute = DeviceEvent(device);
        auto next = Captured(s, faultRoute);
        if (next && next->context.Get() != context) return;
        if (s.captureConfirmed && source != CaptureSource::PresentOwner && next != s.capture) return;
        if (!next)
        {
            ComPtr<ID3D11Device> actual; context->GetDevice(&actual);
            if (actual.Get() != device || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            { s.Message("UNKNOWN: unqualified/proxy device-context identity; MOD not installed"); return; }
            unsigned slot = 0;
            for (; slot < CaptureRouting::Capacity; ++slot)
                if (!s.candidates[slot] && (!s.capture || s.capture->routeSlot != slot)) break;
            if (slot == CaptureRouting::Capacity)
            { s.Message("UNKNOWN: provisional device capture capacity exhausted; no creation history invented"); return; }
            next = std::make_shared<Capture>();
            next->firstSource = source;
            next->device = device; next->context = context; next->generation = Ids(); next->routeSlot = slot;
            if (!next->generation || next->generation > CaptureRouting::MaxGeneration)
            { s.Message("UNKNOWN: device capture generation budget exhausted"); return; }
            next->context.As(&next->rangeContext);
            s.candidates[slot] = next;
            faultRoute = RouteOf(*next);
            textureRouteMaps[slot].Bind(faultRoute.generation);
            captureRouting.Publish(faultRoute);
            if (!s.capture) { s.capture = next; captureRouting.Nominate(RouteOf(*next)); s.attempted = 0; }
        }
        if (source == CaptureSource::PresentOwner)
        {
            if (s.capture != next)
            {
                // Only this explicit selected Present may save and detach the
                // old semantic owner. Creation callbacks never perform disk IO.
                if (s.active)
                {
                    ConsumeRasterReturn(s);
                    if (s.nativePresentTicket || s.observedRaster ||
                        GetCurrentThreadId() != s.active->thread || !s.active->commands->CanInitialize()) return;
                    std::uint64_t revision;
                    { std::lock_guard request(s.requestMutex); revision = s.revision; }
                    s.active->ConsumeInput();
                    if (!s.active->SaveUserState(true, revision)) return;
                }
                if (captureRouting.Lost()) LostCoverage(s);
                Park(s);
                if (s.active) return; // original native/CPU/packet ownership still blocks replacement
                s.capture = next; s.loaded = s.attempted = 0;
                contractRevision.store(0, std::memory_order_release);
            }
            // Promote the existing creation observations, including their own
            // write/loss history. Do not reassign their generation or failure slot.
            captureRouting.Select(RouteOf(*next));
            s.candidates = {}; s.captureConfirmed = true;
        }
        if (next->coverage && !coverage) captureRouting.Lose(RouteOf(*next), CaptureLoss::ContextHooks);
        next->coverage = coverage; next->hooks = hooks;
        RefreshCaptureFlags(s);
    }
    catch (...) { captureRouting.Lose(faultRoute, CaptureLoss::DeviceException); }
}
void CreationCoverage(ID3D11Device* device, bool complete) noexcept
{
    if (!CaptureEnabled()) return;
    const auto event = DeviceEvent(device); if (!event) return;
    auto& s = Store(); std::lock_guard lock(s.ownerMutex);
    const auto captured = Captured(s, event); if (!captured) return;
    if (s.capture && captured->device.Get() == device)
        CreationCoverageLocked(s, *captured, complete);
}
CreationHookRequest ClaimCreationHooks(ID3D11Device* device, ID3D11DeviceContext* context, bool presentOwner) noexcept
{
    if (!CaptureEnabled() || !device || !context) return {};
    const auto event = DeviceEvent(device); if (!event) return {};
    try
    {
        auto& s = Store(); std::lock_guard owner(s.ownerMutex);
        const auto captured = Captured(s, event); if (!captured) return {};
        std::lock_guard request(s.requestMutex);
        auto& c = *captured;
        if (!CaptureEnabled() || c.device.Get() != device || c.context.Get() != context ||
            c.creationResult == ERROR_IO_PENDING) return {};
        if (c.creationAttempt == s.revision && (!presentOwner || c.creationPresentAttempt == s.revision ||
            c.creationResult != NO_ERROR)) return {};
        if (presentOwner) c.creationPresentAttempt = s.revision;
        c.creationAttempt = s.revision;
        c.creationResult = ERROR_IO_PENDING; // claim before any install attempt, including a busy refusal
        return {s.revision, c.generation};
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); return {}; }
}
void CompleteCreationHooks(ID3D11Device* device, ID3D11DeviceContext* context,
                           CreationHookRequest request, LONG result) noexcept
{
    const auto event = DeviceEvent(device); if (!event || event.generation != request.generation) return;
    try
    {
        auto& s = Store(); std::lock_guard owner(s.ownerMutex);
        const auto captured = Captured(s, event); if (!captured) return;
        if (!request.revision || captured->device.Get() != device || captured->context.Get() != context ||
            captured->generation != request.generation || captured->creationAttempt != request.revision) return;
        auto& c = *captured;
        c.creationResult = result;
        CreationCoverageLocked(s, c, result == NO_ERROR);
        if (result != NO_ERROR)
            std::snprintf(s.observation.message, sizeof(s.observation.message),
                "UNKNOWN: creation hook install failed (%ld); no automatic retry for this device/request", result);
        // Success observes future creations only. It does not replace the
        // capture, clear coverageLost/opaque, or recover unobserved old resources.
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); }
}
void StreamOutputCoverage(ID3D11Device* device, ID3D11DeviceContext* context, bool complete) noexcept
{
    if (!Enabled()) return;
    const auto event = DeviceEvent(device); if (!event) return;
    auto& state = Store(); std::lock_guard lock(state.ownerMutex);
    const auto captured = Captured(state, event); if (!captured) return;
    if (captured->device.Get() != device || captured->context.Get() != context) return;
    auto& c = *captured;
    if (c.streamCoverage && !complete) captureRouting.Lose(event, CaptureLoss::StreamOutputHooks);
    c.streamCoverage = complete;
}
void PhysicalTailWriteCoverage(ID3D11Device* device, ID3D11DeviceContext* context, bool complete) noexcept
{
    if (!Enabled()) return;
    const auto event = DeviceEvent(device); if (!event) return;
    auto& state = Store(); std::lock_guard lock(state.ownerMutex);
    const auto captured = Captured(state, event); if (!captured) return;
    if (captured->device.Get() != device || captured->context.Get() != context) return;
    if (captured->physicalTailWriteCoverage && !complete) captured->physicalTailWriteCoverageLost = true;
    captured->physicalTailWriteCoverage = complete && !captured->physicalTailWriteCoverageLost;
}
void StreamOutputTargets(ID3D11DeviceContext* context, UINT count, ID3D11Buffer* const* targets, const UINT* offsets) noexcept
{
    if (!Enabled()) return;
    const auto event = ContextEvent(context); if (!event) return;
    auto& state = Store(); std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock())
    { captureRouting.NoteStreamGap(event, Pointer(context), GetCurrentThreadId(), CaptureLoss::StreamBindingContention); return; }
    const auto captured = Captured(state, event); if (!captured) return;
    auto& c = *captured;
    if (context != c.context.Get() || (state.active && state.active->thread != GetCurrentThreadId()))
    { captureRouting.Lose(event, CaptureLoss::StreamOwner); return; }
    if (c.hooks.internal && c.hooks.internal(context)) return;
    if (c.streamRevision == UINT64_MAX || count > c.streamTargets.size() || (count && !targets))
    { captureRouting.Lose(event, CaptureLoss::StreamBinding); return; }
    ++c.streamRevision;
    c.streamTargets = {};
    c.streamBuffers = {};
    c.streamOffsets.fill(UINT(-1));
    c.streamBindingGap = captureRouting.StreamGapEpoch(c.routeSlot);
    ID3D11Buffer* actual[D3D11_SO_BUFFER_SLOT_COUNT]{};
    context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, actual);
    for (UINT slot = 0; slot < c.streamTargets.size(); ++slot)
    {
        auto* target = slot < count ? targets[slot] : nullptr;
        ComPtr<ID3D11Buffer> buffer;
        buffer.Attach(actual[slot]);
        if (buffer.Get() != target) { captureRouting.Lose(event, CaptureLoss::StreamBinding); continue; }
        if (!buffer) continue;
        const auto game = FindGameResource(buffer.Get(), c.generation);
        if (!game || !game->gpuBuffer || !(game->bufferDesc.BindFlags & D3D11_BIND_STREAM_OUTPUT)) continue;
        c.streamTargets[slot] = game;
        c.streamBuffers[slot] = std::move(buffer);
        // Keep the actual binding recorded, but never certify a poisoned slot.
        if (game->Unavailable()) continue;
        if (game->soGap != c.streamBindingGap)
        {
            // An authentic bind restores the slots, not the old append cursor
            // or the provenance of bytes possibly written during the gap.
            game->soGap = c.streamBindingGap;
            game->soCursorKnown = game->gpuOrdered = false;
        }
        const auto offset = offsets ? offsets[slot] : UINT(-1);
        c.streamOffsets[slot] = offset;
        if (!offsets) game->soCursorKnown = false;
        else if (offset != UINT(-1))
        {
            game->soCursorKnown = offset % 4 == 0 && offset <= game->bufferDesc.ByteWidth;
            game->soSequenceBegin = game->soCursorUpper = offset;
        }
        // UINT(-1) preserves ONLY a previously observed conservative bound.
        for (UINT earlier = 0; earlier < slot; ++earlier) if (c.streamTargets[earlier] == game)
            game->soCursorKnown = false;
    }
    RefreshCaptureFlags(state);
}
bool UsesStreamPrewarm() noexcept { return CurrentGame() == Game::Genshin; }
void StreamShaderBound(ID3D11DeviceContext* context) noexcept
{
    if (!Enabled() || !streamCaptureLive.load(std::memory_order_acquire)) return;
    const auto event = captureRouting.Read();
    if (!event || event.context != Pointer(context)) return;
    auto& state = Store(); std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (lock.owns_lock() && captureRouting.Current(event) && state.active) state.active->PrepareStreamVertex(lock);
}
static void AdvanceStreamOutputs(Capture& c, UINT count, UINT instances, bool known, const char* api) noexcept
{
    if (known && (!count || !instances)) return; // authentic zero-work draw writes nothing
    if (c.streamBindingGap != captureRouting.StreamGapEpoch(c.routeSlot)) return;
    ComPtr<ID3D11GeometryShader> gs; D3D11_PRIMITIVE_TOPOLOGY topology{};
    if (known)
    {
        c.context->GSGetShader(&gs, nullptr, nullptr);
        // The SO declaration belongs to the bound GS (including a pass-through
        // GS created from VS bytecode). Idle SO targets receive no writes.
        if (!gs) return;
        c.context->IAGetPrimitiveTopology(&topology);
    }
    const auto shader = known ? FindGameShader(gs.Get(), c.generation) : nullptr;
    known = known && shader && shader->stream.qualified && topology == D3D11_PRIMITIVE_TOPOLOGY_POINTLIST && instances;
    // Multiplication is bounded before combining UINT count/instance domains.
    const auto perInput = known ? std::uint64_t(shader->stream.maxVertices) * shader->stream.instances : 0;
    for (UINT slot = 0; slot < c.streamTargets.size(); ++slot)
    {
        const auto& game = c.streamTargets[slot]; if (!game || game->Unavailable()) continue;
        const auto stride = known ? shader->stream.strides[slot] : 0;
        const auto bytesPerInstance = perInput * stride;
        const auto inputCount = std::uint64_t(count) * instances;
        const bool fits = known && stride && game->soCursorKnown && game->soCursorUpper <= game->bufferDesc.ByteWidth &&
            (!bytesPerInstance || inputCount <= (game->bufferDesc.ByteWidth - game->soCursorUpper) / bytesPerInstance);
        if (fits) game->PublishStreamWrite(game->soCursorUpper + inputCount * bytesPerInstance);
        else game->soCursorKnown = false;
        // A qualified shader with an unknown/overflowed cursor does not prove
        // a bounded producer. Never turn such output into an IA/SRV reader.
        game->gpuOrdered = c.streamCoverage && fits;
        if (game->gpuRevision == UINT64_MAX) c.Stop("gpu-resource-revision"); else ++game->gpuRevision;
        if (game->meshWriter.session)
            game->nativeStreamWrite = {game->gpuRevision, shader ? shader->identity.hash : 0, count, instances, fits, api};
    }
    if (c.invalidation == UINT64_MAX || c.vertexReadRevision == UINT64_MAX) c.Stop("stream-write-revision");
    else { ++c.invalidation; ++c.vertexReadRevision; }
}
void StreamOutputDrawn(ID3D11DeviceContext* context, UINT count, UINT instances, const char* api) noexcept
{
    if (!Enabled() || !streamCaptureLive.load(std::memory_order_acquire)) return;
    const auto event = ContextEvent(context); if (!event) return;
    auto& state = Store(); std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock())
    { captureRouting.NoteStreamGap(event, Pointer(context), GetCurrentThreadId(), CaptureLoss::StreamDrawContention); return; }
    const auto captured = Captured(state, event); if (!captured) return;
    auto& c = *captured;
    if (context != c.context.Get() || (state.active && state.active->thread != GetCurrentThreadId()))
    { captureRouting.Lose(event, CaptureLoss::StreamOwner); return; }
    if (c.hooks.internal && c.hooks.internal(context)) return; // executor journals physical calls in its packet
    AdvanceStreamOutputs(c, count, instances, true, api);
}
void StreamOutputUnknownDraw(ID3D11DeviceContext* context, const char* api) noexcept
{
    if (!Enabled() || !streamCaptureLive.load(std::memory_order_acquire)) return;
    const auto event = ContextEvent(context); if (!event) return;
    auto& state = Store(); std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock())
    { captureRouting.NoteStreamGap(event, Pointer(context), GetCurrentThreadId(), CaptureLoss::StreamDrawContention); return; }
    const auto captured = Captured(state, event); if (!captured) return;
    if (context != captured->context.Get() || (state.active && state.active->thread != GetCurrentThreadId()))
    { captureRouting.Lose(event, CaptureLoss::StreamOwner); return; }
    if (captured->hooks.internal && captured->hooks.internal(context)) return;
    AdvanceStreamOutputs(*captured, 0, 0, false, api);
}
void StreamOutputCleared(ID3D11DeviceContext* context) noexcept
{
    if (!Enabled()) return;
    // Only the bindings of this exact context were cleared. A same-device
    // deferred context has no authority over the captured immediate slots.
    const auto event = captureRouting.Context(Pointer(context)); if (!event) return;
    auto& state = Store(); std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock())
    { captureRouting.NoteStreamGap(event, Pointer(context), GetCurrentThreadId(), CaptureLoss::StreamClearContention); return; }
    const auto captured = Captured(state, event); if (!captured) return;
    if (!captured || captured->generation != event.generation || context != captured->context.Get()) return;
    if (captured->hooks.internal && captured->hooks.internal(context)) return;
    if (state.active && state.active->thread != GetCurrentThreadId())
    { captureRouting.Lose(event, CaptureLoss::StreamOwner); return; }
    auto& c = *captured; c.streamTargets = {}; c.streamBuffers = {};
    c.streamBindingGap = captureRouting.StreamGapEpoch(c.routeSlot);
    if (c.streamRevision == UINT64_MAX) c.Stop("stream-binding-revision"); else ++c.streamRevision;
    RefreshCaptureFlags(state);
}
void PrepareBufferCreation(ID3D11Device* device, const D3D11_BUFFER_DESC* desc,
                           const D3D11_SUBRESOURCE_DATA* data, BufferCreationEdit& edit) noexcept
{
    if (!Enabled() || !device || !desc || !desc->ByteWidth) return;
    const auto event = DeviceEvent(device); if (!event) return;
    try
    {
        auto& state = Store(); std::lock_guard lock(state.ownerMutex);
        const auto captured = Captured(state, event); if (!captured) return;
        if (captured->device.Get() != device) return;
        auto& c = *captured;
        if (!c.creations || !c.coverage || c.opaque || c.exhausted || c.resizeRules.empty() ||
            c.resizeRevision != contractRevision.load(std::memory_order_acquire) ||
            (c.hooks.internal && c.hooks.internal(c.context.Get()))) return;
        std::uint32_t dataHash = 0, hash = 0;
        CpuImage initial{data ? data->pSysMem : nullptr, data && data->pSysMem ? desc->ByteWidth : 0, 0};
        if (!HashBuffer(*desc, initial, dataHash, hash)) return;
        const bool rocket = CurrentGame() == Game::Genshin;
        const auto policy = [&]() -> const BufferResizeRule* {
            if (rocket) return RocketBufferCapacity(c.resizeRules, hash, desc->BindFlags == D3D11_BIND_INDEX_BUFFER,
                static_cast<ResourceUsage>(desc->Usage));
            const auto found = std::find_if(c.resizeRules.begin(), c.resizeRules.end(), [&](const auto& entry) { return entry.hash == hash; });
            return found == c.resizeRules.end() ? nullptr : &*found;
        };
        const auto* rule = policy();
        if (!rule) return;
        const auto width = (std::max)(desc->ByteWidth, rule->byteWidth);
        const bool shape = desc->Usage == D3D11_USAGE_DEFAULT && !desc->CPUAccessFlags &&
            (desc->BindFlags & (D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_UNORDERED_ACCESS)) &&
            !(desc->BindFlags & ~(D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE)) &&
            !(desc->MiscFlags & ~(D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS)) &&
            (!(desc->MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) ||
                (desc->StructureByteStride && width % desc->StructureByteStride == 0));
        if (!rocket && (!shape || width > CpuBudget))
        { c.Stop("resize-buffer-contract"); state.Message("Unsupported: matching resize buffer descriptor; original creation preserved, MOD closed"); return; }
        edit.original = edit.effective = *desc; edit.effective.ByteWidth = width; edit.rule = *rule;
        edit.rule.hash = hash;
        edit.deviceGeneration = c.generation; edit.revision = c.resizeRevision; edit.creationHash = hash;
        if (data) edit.initial = *data;
        if (width != desc->ByteWidth && data && data->pSysMem)
        {
            edit.padded.resize(width, 0); std::memcpy(edit.padded.data(), data->pSysMem, desc->ByteWidth);
            edit.initial.pSysMem = edit.padded.data();
        }
        edit.changed = width != desc->ByteWidth; edit.qualified = true;
    }
    catch (...) { edit.changed = edit.qualified = false; captureRouting.Lose(event, CaptureLoss::CreationException); }
}
bool PrepareUnorderedView(ID3D11Device* device, ID3D11Resource* resource,
                          const D3D11_UNORDERED_ACCESS_VIEW_DESC* original,
                          D3D11_UNORDERED_ACCESS_VIEW_DESC& effective, bool& changed) noexcept
{
    changed = false;
    if (!Enabled() || !device || !resource) return true;
    const auto event = DeviceEvent(device); if (!event) return true;
    try
    {
        auto& state = Store(); std::lock_guard lock(state.ownerMutex);
        const auto captured = Captured(state, event); if (!captured) return true;
        if (captured->device.Get() != device) return true;
        auto& c = *captured;
        if (c.hooks.internal && c.hooks.internal(c.context.Get())) return true;
        const auto game = FindGameResource(resource, c.generation);
        if (!game) return true;
        if (CurrentGame() == Game::Genshin)
        {
            if (!game->buffer || !original || original->ViewDimension != D3D11_UAV_DIMENSION_BUFFER ||
                c.resizeRevision != contractRevision.load(std::memory_order_acquire)) return true;
            const auto identity = GameIdentity(*game);
            if (!identity.creationHashKnown && !game->resize.byteWidth) return true;
            effective = *original;
            effective.Buffer.NumElements = RocketUnorderedElements(c.resizeRules,
                game->resize.byteWidth ? game->resize.hash : identity.creationHash,
                original->Buffer.FirstElement, original->Buffer.NumElements);
            changed = effective.Buffer.NumElements != original->Buffer.NumElements;
            return true;
        }
        if (!game->resize.byteWidth) return true;
        const auto& rule = game->resize;
        const auto bad = [&] { c.Stop("resize-uav-contract"); state.Message("Unsupported: resized buffer UAV range; original view creation preserved, MOD closed"); return false; };
        D3D11_UNORDERED_ACCESS_VIEW_DESC inferred{};
        const bool inferredView = original == nullptr;
        if (inferredView)
        {
            if (!(game->bufferDesc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) ||
                !game->bufferDesc.StructureByteStride || game->originalBufferDesc.ByteWidth % game->bufferDesc.StructureByteStride) return bad();
            inferred.Format = DXGI_FORMAT_UNKNOWN; inferred.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            inferred.Buffer.NumElements = game->originalBufferDesc.ByteWidth / game->bufferDesc.StructureByteStride;
            original = &inferred;
        }
        effective = *original;
        if (!game->buffer || original->ViewDimension != D3D11_UAV_DIMENSION_BUFFER || original->Buffer.FirstElement) return bad();
        UINT element = 0;
        if (original->Buffer.Flags & D3D11_BUFFER_UAV_FLAG_RAW)
        {
            if (original->Buffer.Flags != D3D11_BUFFER_UAV_FLAG_RAW || original->Format != DXGI_FORMAT_R32_TYPELESS ||
                !(game->bufferDesc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS)) return bad();
            element = 4;
        }
        else if (game->bufferDesc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED)
        {
            if (original->Format != DXGI_FORMAT_UNKNOWN ||
                (original->Buffer.Flags & ~(D3D11_BUFFER_UAV_FLAG_APPEND | D3D11_BUFFER_UAV_FLAG_COUNTER))) return bad();
            element = game->bufferDesc.StructureByteStride;
        }
        else
        {
            if (original->Buffer.Flags) return bad();
            element = FormatElementBytes(original->Format);
        }
        // Upstream chooses the requested COUNT from explicit metadata, not
        // from the view's declared format/StructureByteStride. uav_byte_stride
        // intentionally supports a different logical stride; retain the actual
        // view format/flags and prove its resulting byte range independently.
        const auto requested = rule.uavStride ? rule.byteWidth / rule.uavStride : rule.vertexCount;
        if (!element || game->originalBufferDesc.ByteWidth % element ||
            original->Buffer.NumElements != game->originalBufferDesc.ByteWidth / element ||
            !requested || std::uint64_t(requested) * element > game->bufferDesc.ByteWidth) return bad();
        effective.Buffer.NumElements = requested;
        changed = inferredView || effective.Buffer.NumElements != original->Buffer.NumElements;
        return true;
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); return false; }
}
void BufferCreated(ID3D11Device* device, ID3D11Buffer* buffer, const D3D11_BUFFER_DESC* desc,
                   const D3D11_SUBRESOURCE_DATA* data, const BufferCreationEdit* edit) noexcept
{
    if (!Enabled() || !buffer || !desc) return;
    const auto event = DeviceEvent(device); if (!event) return;
    try
    {
        auto& s = Store(); std::unique_lock lock(s.ownerMutex);
        const auto captured = Captured(s, event); if (!captured) return;
        if (captured->device.Get() != device) return;
        auto& c = *captured;
        if (c.exhausted || (c.hooks.internal && c.hooks.internal(c.context.Get()))) return;
        if (FindGameResource(buffer, c.generation)) return;
        const auto generation = c.generation;
        const auto routeSlot = c.routeSlot;
        const auto gameBudget = c.gameBudget;
        auto* const captureContext = c.context.Get();
        const bool coverage = c.coverage;
        const bool creations = c.creations;
        const bool rocketResize = CurrentGame() == Game::Genshin && edit && edit->qualified && edit->deviceGeneration == generation;
        const bool apmiInput = CurrentGame() == Game::AzurPromilia && coverage && creations &&
            desc->Usage == D3D11_USAGE_DEFAULT && !desc->CPUAccessFlags && desc->ByteWidth && desc->ByteWidth <= ApmiCopyByteLimit &&
            desc->BindFlags == D3D11_BIND_SHADER_RESOURCE &&
            !(desc->MiscFlags & ~(D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS));
        const bool immutable = desc->Usage == D3D11_USAGE_IMMUTABLE && !desc->CPUAccessFlags &&
            !(desc->BindFlags & (D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)) &&
            !(desc->MiscFlags & (D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE));
        const bool vertexRead = apmiInput || (coverage && creations && desc->ByteWidth &&
            (desc->Usage == D3D11_USAGE_DEFAULT || desc->Usage == D3D11_USAGE_DYNAMIC || immutable) &&
            !(desc->CPUAccessFlags & ~D3D11_CPU_ACCESS_WRITE) &&
            (desc->BindFlags & (D3D11_BIND_CONSTANT_BUFFER | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_VERTEX_BUFFER)) &&
            !(desc->BindFlags & (D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)) &&
            !(desc->MiscFlags & ~D3D11_RESOURCE_MISC_BUFFER_STRUCTURED));
        const bool needsIndexBytes = (desc->BindFlags & D3D11_BIND_INDEX_BUFFER) != 0;
        // DEFAULT IA buffers with actual initial bytes are static until a
        // covered write proves otherwise. Do not confuse them with GPU-written
        // SO/UAV storage, dynamic maps, external/shared owners or guessed bytes.
        const bool observedDefault = coverage && creations &&
            desc->Usage == D3D11_USAGE_DEFAULT && !desc->CPUAccessFlags;
        const bool staticIa = observedDefault &&
            (desc->BindFlags & (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER)) &&
            !(desc->BindFlags & ~(D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER | D3D11_BIND_SHADER_RESOURCE)) &&
            !(desc->MiscFlags & ~D3D11_RESOURCE_MISC_BUFFER_STRUCTURED);
        const bool staticStructured = observedDefault && desc->BindFlags == D3D11_BIND_SHADER_RESOURCE &&
            desc->MiscFlags == D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        // An IB can be created with writable views enabled even if none is
        // bound. Its CPU image is usable only until the first writable bind
        // or direct write. No SO, shared resources or other write roles.
        const bool observedIndexUav = observedDefault && IsObservedIndexUav(*desc);
        const bool acceptsInitial = immutable || staticIa || staticStructured || observedIndexUav || apmiInput;
        const bool hasInitial = data && data->pSysMem;
        bool matchable = acceptsInitial && hasInitial && desc->ByteWidth && desc->ByteWidth <= CpuBudget;
        const bool gpuBuffer = coverage && creations && desc->ByteWidth &&
            desc->Usage == D3D11_USAGE_DEFAULT && !desc->CPUAccessFlags &&
            (desc->BindFlags & (D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_UNORDERED_ACCESS)) &&
            !(desc->BindFlags & ~(D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE)) &&
            !(desc->MiscFlags & ~(D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS));
        // Retain DEFAULT IB metadata even with no readable CPU contents.
        // Additional flags are recorded exactly and cannot match the bare
        // index_buffer rule. No initial bytes are read on this new path.
        const bool descriptorIndex = desc->ByteWidth && desc->Usage == D3D11_USAGE_DEFAULT &&
            (desc->BindFlags & D3D11_BIND_INDEX_BUFFER);
        if (!matchable && !vertexRead && !gpuBuffer && !descriptorIndex && !rocketResize) return;
        // Perform CPU copies and full-buffer hashing outside ownerMutex so background
        // asset-loading threads never stall render-thread SO tracking into NoteStreamGap.
        lock.unlock();
        auto lease = std::make_shared<GameResource>(); lease->buffer = true;
        lease->charge.budget = gameBudget;
        if (matchable && needsIndexBytes)
            matchable = GameCaptureCharge::Reserve(gameBudget->indexBytes, CpuBudget, desc->ByteWidth, lease->charge.indexBytes);
        if (!matchable && !vertexRead && !gpuBuffer && !descriptorIndex && !rocketResize) return;
        lease->gpuBuffer = gpuBuffer; lease->soRouteSlot = routeSlot; lease->originalBufferDesc = *desc;
        if (edit && edit->qualified && edit->deviceGeneration == generation)
        {
            lease->originalBufferDesc = edit->original;
            lease->resize = edit->rule;
            if (edit->changed) lease->resizePublication = edit->revision;
        }
        lease->capturedInput = matchable; lease->vertexReadOnly = vertexRead;
        lease->dynamicConstant = vertexRead && desc->Usage == D3D11_USAGE_DYNAMIC && PureConstantBuffer(*desc);
        lease->bufferDesc = *desc;
        if (lease->UsesDynamicMap()) lease->dynamicMap.Init(true);
        if (needsIndexBytes)
            lease->initialContent = !hasInitial ? "no-initial-data" : !acceptsInitial ? "usage-or-coverage" :
                matchable ? "captured" : "cpu-budget";
        lease->readObject = Ids(); lease->readGeneration = generation;
        // Pure CBs cannot be UAV/SO/RT/shared/external writes. Larger 11.1
        // allocations and unknown descriptors remain unreadable, never clipped.
        const bool constant = coverage && creations && PureConstantBuffer(*desc) &&
            desc->ByteWidth <= ConstantByteLimit;
        if (constant && GameCaptureCharge::Reserve(gameBudget->constantBytes, ConstantCpuBudget,
                                                   2ull * desc->ByteWidth, lease->charge.constantBytes))
        {
            (void)ConstantMapStore(); // reserve fixed map owner off-draw at creation
            lease->constant = std::make_unique<ConstantContent>(); auto& cb = *lease->constant;
            cb.bytes.resize(desc->ByteWidth / 16); cb.staging.resize(desc->ByteWidth / 16);
            cb.generation = generation; cb.context = captureContext;
            if (data && data->pSysMem && CopyConstantCpu(cb.Data(), data->pSysMem, desc->ByteWidth))
            { cb.begin = 0; cb.end = desc->ByteWidth; cb.published = cb.revision; }
        }
        CpuImage initial = matchable ? CpuImage{data->pSysMem, desc->ByteWidth, 0} : CpuImage{};
        if (matchable && needsIndexBytes)
        {
            lease->indexBytes.resize(desc->ByteWidth);
            std::memcpy(lease->indexBytes.data(), initial.data, initial.bytes);
            initial.data = lease->indexBytes.data();
        }
        const auto id = lease->readObject;
        if (rocketResize)
        {
            const auto& original = edit->original;
            lease->record.CreateBuffer(id, generation, original,
                {data ? data->pSysMem : nullptr, data && data->pSysMem ? original.ByteWidth : 0, 0});
        }
        else if (matchable) lease->record.CreateBuffer(id, generation, *desc, initial);
        else if (gpuBuffer || apmiInput)
        {
            const auto& original = lease->originalBufferDesc;
            CpuImage bytes{data ? data->pSysMem : nullptr, data && data->pSysMem ? original.ByteWidth : 0, 0};
            lease->record.CreateBuffer(id, generation, original, bytes);
            if (coverage && creations && (!edit || !edit->qualified) && ApmiSourceWrites::Created(CurrentGame(), *desc, *buffer))
            {
                lease->record.OpaqueWrite();
                lease->apmiSource.revision.Advance();
            }
            if (lease->DispatchVertexBuffer()) buffer->GetDesc(&lease->bufferDesc);
        }
        else if (descriptorIndex) lease->record.CreateBufferDescriptor(id, generation, *desc);
        lock.lock();
        if (!Enabled() || Captured(s, event) != captured || c.exhausted || FindGameResource(buffer, generation)) return;
        if (!AttachGameTag(buffer, ResourceTag, lease)) c.Stop("resource-private-data");
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); }
}
void TextureCreated(ID3D11Device* device, ID3D11Texture2D* texture, const D3D11_TEXTURE2D_DESC* desc,
                    const D3D11_SUBRESOURCE_DATA* data) noexcept
{
    if (!CaptureEnabled() || !texture || !desc) return;
    const bool outfit = Enabled();
    if (!outfit && (!data || !data->pSysMem)) return;
    const auto event = DeviceEvent(device); if (!event) return;
    try
    {
        auto& s = Store(); std::unique_lock lock(s.ownerMutex);
        const auto captured = Captured(s, event); if (!captured) return;
        if (captured->device.Get() != device) return;
        auto& c = *captured;
        if (c.exhausted || (c.hooks.internal && c.hooks.internal(c.context.Get()))) return;
        if (FindGameResource(texture, c.generation)) return;
        const bool inputSurface = desc->Width && desc->Height && !desc->CPUAccessFlags && desc->ArraySize == 1 &&
            desc->MipLevels && desc->MipLevels <= 15 && desc->SampleDesc.Count == 1 && !desc->SampleDesc.Quality &&
            desc->BindFlags == D3D11_BIND_SHADER_RESOURCE && !desc->MiscFlags;
        const bool immutable = inputSurface && desc->Usage == D3D11_USAGE_IMMUTABLE;
        // DEFAULT initialization is just as authentic as immutable creation.
        // It needs complete write coverage: every later mutation revokes this
        // CPU identity through InvalidateReadWrite, including cached matches.
        const bool staticInput = immutable || (inputSurface && desc->Usage == D3D11_USAGE_DEFAULT && c.coverage && c.creations);
        const bool vertexRead = outfit && c.coverage && c.creations && desc->Width && desc->Height && desc->ArraySize == 1 && desc->MipLevels == 1 &&
            desc->SampleDesc.Count == 1 && !desc->SampleDesc.Quality && desc->BindFlags == D3D11_BIND_SHADER_RESOURCE &&
            !desc->MiscFlags && (desc->Usage == D3D11_USAGE_DEFAULT || desc->Usage == D3D11_USAGE_DYNAMIC || immutable) &&
            !(desc->CPUAccessFlags & ~D3D11_CPU_ACCESS_WRITE) && FormatElementBytes(desc->Format);
        const bool stream = mi::textures::Enabled() && staticInput && data && data->pSysMem;
        const auto hashPolicy = TextureHashPolicy(s, c);
        const auto generation = c.generation;
        const bool matchable = outfit && staticInput;
        // Owners without known content still identify the actual bound SRV.
        // A real no-data creation can also supply its original descriptor hash.
        const bool textureMetadata = outfit && c.coverage && c.creations && desc->Width && desc->Height && desc->ArraySize == 1 &&
            desc->SampleDesc.Count == 1 && (desc->BindFlags & D3D11_BIND_SHADER_RESOURCE) && !desc->MiscFlags;
        const bool trackTextureEvents = CurrentGame() == Game::StarRail && c.coverage && c.creations &&
            desc->BindFlags == D3D11_BIND_SHADER_RESOURCE && desc->ArraySize == 1 && desc->SampleDesc.Count == 1 &&
            !desc->SampleDesc.Quality && !desc->MiscFlags;
        if (!matchable && !stream && !vertexRead && !textureMetadata) return;
        lock.unlock();
        auto lease = std::make_shared<GameResource>();
        lease->vertexReadOnly = vertexRead;
        lease->initialContent = !inputSurface ? "unsupported-shape" : !staticInput ? "usage-or-coverage" :
            (!data || !data->pSysMem) ? "no-initial-data" : "format-or-pitch";
        lease->textureDesc = *desc; lease->readObject = Ids(); lease->readGeneration = generation;
        CpuImage initial;
        // CPU pitch/size bounds use the resource module's typed format rules.
        SurfaceLayout surface;
        const auto layout = TextureHashLayout(desc->Format);
        if ((matchable || stream) && data && data->pSysMem && FormatSurface(layout, desc->Width, desc->Height, surface) &&
            data->SysMemPitch >= surface.rowBytes)
        {
            const auto bytes = std::uint64_t(surface.rows - 1) * data->SysMemPitch + surface.rowBytes;
            lease->initialContent = "surface-size";
            if (bytes && bytes <= CpuBudget)
            {
                initial = {data->pSysMem, static_cast<std::size_t>(bytes), data->SysMemPitch};
                lease->initialContent = "captured";
            }
        }
        // The hash uses mip zero; content qualification covers every sampled mip.
        for (UINT mip = 1; initial.data && mip < desc->MipLevels; ++mip)
        {
            const auto width = (std::max)(1u, desc->Width >> mip), height = (std::max)(1u, desc->Height >> mip);
            if (!data[mip].pSysMem || !FormatSurface(layout, width, height, surface) ||
                data[mip].SysMemPitch < surface.rowBytes)
            {
                initial = {};
                lease->initialContent = "incomplete-mip-data";
            }
        }
        if (matchable && (initial.data || !data))
        {
            const bool hashed = lease->record.CreateTexture2D(lease->readObject, generation, *desc, initial, hashPolicy);
            if (hashed && initial.data)
            {
                lease->streamTextureDataHash = lease->record.Snapshot().dataHash;
                lease->streamTextureValid.store(true, std::memory_order_release);
            }
            lease->capturedInput = hashed && initial.data;
            if (initial.data && !hashed) lease->initialContent = "hash-unavailable";
        }
        else if (stream && initial.data)
        {
            auto policy = hashPolicy;
            policy.normalizeResolution = false;
            std::uint32_t ignored{};
            lease->streamTextureValid.store(HashTexture2D(*desc, initial, policy, lease->streamTextureDataHash, ignored), std::memory_order_release);
        }
        const bool writeObserved = lease->capturedInput || lease->streamTextureValid.load(std::memory_order_relaxed) || vertexRead;
        if (!writeObserved && !textureMetadata) return;
        if (trackTextureEvents && writeObserved)
        {
            lease->textureEvents.Init(desc->MipLevels);
            lease->charge.budget = c.gameBudget;
        }
        lock.lock();
        if (!CaptureEnabled() || Captured(s, event) != captured || c.exhausted || FindGameResource(texture, generation)) return;
        if (!AttachGameTag(texture, ResourceTag, lease)) c.Stop("resource-private-data");
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); }
}
void ViewCreated(ID3D11Device* device, ID3D11Resource* resource, ID3D11ShaderResourceView* view) noexcept
{
    if (!CaptureEnabled() || !resource || !view) return;
    const auto event = DeviceEvent(device); if (!event) return;
    try
    {
        auto& s = Store(); std::unique_lock lock(s.ownerMutex);
        const auto captured = Captured(s, event); if (!captured) return;
        if (captured->device.Get() != device) return;
        auto& c = *captured;
        const auto generation = c.generation;
        if (c.exhausted || (c.hooks.internal && c.hooks.internal(c.context.Get()))) return;
        lock.unlock();
        if (FindGameView(view, generation)) return;
        auto owner = FindGameResource(resource, generation);
        if (!owner) return;
        D3D11_SHADER_RESOURCE_VIEW_DESC desc; view->GetDesc(&desc);
        const bool apmiRaw = CurrentGame() == Game::AzurPromilia && owner->buffer &&
            desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX && desc.Format == DXGI_FORMAT_R32_TYPELESS &&
            desc.BufferEx.Flags == D3D11_BUFFEREX_SRV_FLAG_RAW;
        if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D && desc.ViewDimension != D3D11_SRV_DIMENSION_BUFFER && !apmiRaw) return;
        auto lease = std::make_shared<GameView>(); lease->resource = std::move(owner); lease->id = Ids();
        lease->format = desc.Format;
        lease->streamFullTexture = desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D &&
            !desc.Texture2D.MostDetailedMip && (desc.Texture2D.MipLevels == UINT(-1) ||
                desc.Texture2D.MipLevels == lease->resource->textureDesc.MipLevels);
        lock.lock();
        if (!CaptureEnabled() || Captured(s, event) != captured || c.exhausted || FindGameView(view, generation)) return;
        if (!AttachGameTag(view, ViewTag, lease)) c.Stop("view-private-data");
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); }
}
// Slot ownership is determined from complete creation reflection, never from
// a previously empty binding or a shader name. Original t120 use stays
// unsupported even when a separate typed replacement capability exists.
static bool IniParameterSlotUnused(ID3D11ShaderReflection& reflection, const D3D11_SHADER_DESC& desc) noexcept
{
    if (desc.BoundResources > 256) return false;
    for (UINT i = 0; i < desc.BoundResources; ++i)
    {
        D3D11_SHADER_INPUT_BIND_DESC input{};
        if (FAILED(reflection.GetResourceBindingDesc(i, &input)) || !input.BindCount) return false;
        const bool srv = input.Type == D3D_SIT_TEXTURE || input.Type == D3D_SIT_TBUFFER ||
            input.Type == D3D_SIT_STRUCTURED || input.Type == D3D_SIT_BYTEADDRESS;
        if (srv && input.BindPoint <= IniParameterRegister && IniParameterRegister - input.BindPoint < input.BindCount) return false;
    }
    return true;
}
static Dx11VertexInputs ReflectVertexInputs(ID3D11ShaderReflection& reflection, const D3D11_SHADER_DESC& desc,
                                          const char*& failure, bool vertex = true, bool* readsInstanceId = nullptr) noexcept
{
    Dx11VertexInputs out;
    constexpr UINT cbSlots = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    constexpr UINT srvSlots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    constexpr UINT samplerSlots = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
    failure = "reflection-limit";
    if (desc.BoundResources > cbSlots + srvSlots + samplerSlots ||
        desc.InputParameters > D3D11_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT) return out;
    // BLEND/BONE semantics are ordinary qualified per-vertex values. Keep their
    // original VS computation; do not infer a bone ABI from their names.
    failure = "input-signature";
    for (UINT i = 0; vertex && i < desc.InputParameters; ++i)
    {
        D3D11_SIGNATURE_PARAMETER_DESC input{};
        if (FAILED(reflection.GetInputParameterDesc(i, &input))) return out;
        if (input.SystemValueType == D3D_NAME_VERTEX_ID || input.SystemValueType == D3D_NAME_INSTANCE_ID)
        {
            if (input.ComponentType != D3D_REGISTER_COMPONENT_UINT32 || input.Mask != 1) return out;
            if (readsInstanceId && input.SystemValueType == D3D_NAME_INSTANCE_ID) *readsInstanceId = true;
        }
        else if (input.SystemValueType != D3D_NAME_UNDEFINED) return out;
    }
    failure = "resource-signature";
    for (UINT i = 0; i < desc.BoundResources; ++i)
    {
        D3D11_SHADER_INPUT_BIND_DESC input{};
        failure = "resource-reflection";
        if (FAILED(reflection.GetResourceBindingDesc(i, &input)) || !input.BindCount) return out;
        if (input.Type == D3D_SIT_CBUFFER)
        {
            failure = "constant-register";
            if (input.BindCount != 1 || input.BindPoint >= cbSlots || out.constantBytes[input.BindPoint] || !input.Name) return out;
            auto* cb = reflection.GetConstantBufferByName(input.Name); D3D11_SHADER_BUFFER_DESC buffer{};
            failure = "constant-description";
            if (!cb || FAILED(cb->GetDesc(&buffer)) || buffer.Type != D3D_CT_CBUFFER || !buffer.Size ||
                buffer.Size > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16u) return out;
            out.constantBytes[input.BindPoint] = buffer.Size;
        }
        else if (input.Type == D3D_SIT_SAMPLER)
        {
            failure = "sampler-register";
            if (input.BindPoint >= samplerSlots || input.BindCount > samplerSlots - input.BindPoint) return out;
            for (UINT slot = input.BindPoint; slot < input.BindPoint + input.BindCount; ++slot)
            { if (out.samplers & (1u << slot)) return out; out.samplers |= 1u << slot; }
        }
        else
        {
            failure = "srv-register";
            Dx11VertexReadKind kind = Dx11VertexReadKind::None;
            if (input.Type == D3D_SIT_STRUCTURED && input.Dimension == D3D_SRV_DIMENSION_BUFFER)
                kind = Dx11VertexReadKind::StructuredBuffer;
            else if (input.Type == D3D_SIT_TEXTURE && input.Dimension == D3D_SRV_DIMENSION_BUFFER)
                kind = Dx11VertexReadKind::TypedBuffer;
            else if (input.Type == D3D_SIT_TEXTURE && input.Dimension == D3D_SRV_DIMENSION_TEXTURE2D)
                kind = Dx11VertexReadKind::Texture2D;
            else if (input.Type == D3D_SIT_TBUFFER)
            {
                failure = "srv-texture-buffer-description";
                if (input.BindCount != 1 || !input.Name ||
                    (input.Dimension != D3D_SRV_DIMENSION_UNKNOWN && input.Dimension != D3D_SRV_DIMENSION_BUFFER)) return out;
                auto* tbuffer = reflection.GetConstantBufferByName(input.Name);
                D3D11_SHADER_BUFFER_DESC buffer{};
                if (!tbuffer || FAILED(tbuffer->GetDesc(&buffer)) || buffer.Type != D3D_CT_TBUFFER || !buffer.Size) return out;
                kind = Dx11VertexReadKind::TextureBuffer;
            }
            // Raw/byte-address, UAV, interfaces, arrays/MS textures and other
            // unmodelled resource shapes stay explicitly Unsupported.
            if (kind == Dx11VertexReadKind::None)
            {
                failure = input.Type == D3D_SIT_BYTEADDRESS ? "srv-byte-address" :
                    input.Type == D3D_SIT_TEXTURE ? "srv-texture-dimension" : "srv-kind";
                return out;
            }
            failure = "srv-register";
            if (input.BindPoint >= srvSlots || input.BindCount > srvSlots - input.BindPoint) return out;
            failure = "srv-return-type";
            if (kind != Dx11VertexReadKind::StructuredBuffer && kind != Dx11VertexReadKind::TextureBuffer &&
                input.ReturnType != D3D_RETURN_TYPE_FLOAT &&
                input.ReturnType != D3D_RETURN_TYPE_UNORM && input.ReturnType != D3D_RETURN_TYPE_SNORM &&
                input.ReturnType != D3D_RETURN_TYPE_UINT && input.ReturnType != D3D_RETURN_TYPE_SINT) return out;
            failure = "srv-overlap";
            for (UINT slot = input.BindPoint; slot < input.BindPoint + input.BindCount; ++slot)
            {
                if (out.resources[slot].kind != Dx11VertexReadKind::None) return out;
                out.resources[slot] = {kind, input.ReturnType};
            }
        }
    }
    out.qualified = true;
    failure = nullptr;
    return out;
}
void GeometryShaderCreated(ID3D11Device* device, ID3D11GeometryShader* shader, const void* bytes, SIZE_T size,
                           ID3D11ClassLinkage* linkage, const D3D11_SO_DECLARATION_ENTRY* entries, UINT count,
                           const UINT* strides, UINT strideCount, UINT rasterized, bool withOutput) noexcept
{
    if (!Enabled() || !device || !shader || !bytes || !size || size > 16u * 1024u * 1024u) return;
    const auto event = DeviceEvent(device); if (!event) return;
    try
    {
        auto& state = Store(); std::unique_lock lock(state.ownerMutex);
        const auto captured = Captured(state, event); if (!captured) return;
        if (captured->device.Get() != device) return;
        auto& c = *captured;
        const auto generation = c.generation;
        if (c.exhausted || (c.hooks.internal && c.hooks.internal(c.context.Get())) || FindGameShader(shader, generation)) return;
        lock.unlock();
        auto owner = std::make_shared<Shader>();
        std::uint64_t hash = 0;
        for (SIZE_T i = 0; i < size; ++i) hash = hash * 1099511628211ULL ^ static_cast<const std::uint8_t*>(bytes)[i];
        owner->identity = {Knowledge::Known, hash, Ids(), generation};
        // Retain real creation even if reflection/shape is Unsupported. An
        // existing GS pointer or a successful API is not skinning qualification.
        ComPtr<ID3D11ShaderReflection> reflection; D3D11_SHADER_DESC desc{};
        if (!linkage && SUCCEEDED(D3DReflect(bytes, size, IID_PPV_ARGS(&reflection))) && reflection &&
            SUCCEEDED(reflection->GetDesc(&desc)) && dxbc::InspectLinkage(bytes, size, desc.Version) == dxbc::Linkage::Static)
        {
            auto& so = owner->stream;
            const auto kind = D3D11_SHVER_GET_TYPE(desc.Version);
            so.vertexPassthrough = withOutput && kind == D3D11_SHVER_VERTEX_SHADER;
            owner->plain = kind == D3D11_SHVER_GEOMETRY_SHADER || so.vertexPassthrough;
            if (so.vertexPassthrough) { owner->inputs.qualified = true; so.maxVertices = so.instances = 1; }
            else if (kind == D3D11_SHVER_GEOMETRY_SHADER)
            {
                owner->inputs = ReflectVertexInputs(*reflection.Get(), desc, owner->vertexInputFailure, false);
                so.maxVertices = desc.GSMaxOutputVertexCount;
                so.instances = (std::max)(1u, desc.cGSInstanceCount);
            }
            so.entryCount = count; so.strideCount = strideCount; so.rasterizedStream = rasterized;
            bool valid = owner->plain && owner->inputs.qualified && withOutput && entries && count && count <= so.elements.size() &&
                strideCount <= so.strides.size() && (!strideCount || strides) && rasterized == D3D11_SO_NO_RASTERIZED_STREAM &&
                so.maxVertices && so.maxVertices <= 1024 && so.instances <= 32 &&
                (so.vertexPassthrough || (desc.InputPrimitive == D3D_PRIMITIVE_POINT && desc.GSOutputTopology == D3D_PRIMITIVE_TOPOLOGY_POINTLIST));
            std::array<UINT, D3D11_SO_BUFFER_SLOT_COUNT> packed{};
            for (UINT i = 0; valid && i < count; ++i)
            {
                const auto& e = entries[i]; auto& out = so.elements[i];
                if (e.Stream || e.OutputSlot >= so.strides.size() || !e.ComponentCount || e.ComponentCount > 4 ||
                    e.StartComponent > 3 || e.StartComponent + e.ComponentCount > 4) { valid = false; break; }
                out.stream = e.Stream; out.output = e.OutputSlot; out.start = e.StartComponent; out.count = e.ComponentCount;
                out.semanticIndex = e.SemanticIndex; out.gap = e.SemanticName == nullptr;
                if (e.SemanticName)
                {
                    const auto length = strnlen_s(e.SemanticName, out.semantic.size());
                    if (!length || length >= out.semantic.size()) { valid = false; break; }
                    std::memcpy(out.semantic.data(), e.SemanticName, length);
                    bool found = false;
                    for (UINT n = 0; n < desc.OutputParameters; ++n)
                    {
                        D3D11_SIGNATURE_PARAMETER_DESC sig{};
                        if (FAILED(reflection->GetOutputParameterDesc(n, &sig))) { valid = false; break; }
                        const UINT mask = ((1u << e.ComponentCount) - 1u) << e.StartComponent;
                        if (sig.SemanticName && !_stricmp(sig.SemanticName, e.SemanticName) && sig.SemanticIndex == e.SemanticIndex &&
                            sig.Stream == e.Stream && (sig.Mask & mask) == mask) found = true;
                    }
                    if (!valid || !found) { valid = false; break; }
                }
                packed[e.OutputSlot] += e.ComponentCount * 4u; so.slots |= 1u << e.OutputSlot;
            }
            for (UINT slot = 0; valid && slot < so.strides.size(); ++slot) if (so.slots & (1u << slot))
            {
                if (strideCount && slot >= strideCount) { valid = false; break; }
                so.strides[slot] = strideCount ? strides[slot] : packed[slot];
                if (so.strides[slot] < packed[slot] || so.strides[slot] % 4 || so.strides[slot] > D3D11_SO_BUFFER_MAX_STRIDE_IN_BYTES) valid = false;
            }
            so.qualified = valid;
        }
        lock.lock();
        if (!Enabled() || Captured(state, event) != captured || c.exhausted || FindGameShader(shader, generation)) return;
        if (!AttachGameTag<const Shader>(shader, ShaderTag, std::move(owner))) c.Stop("shader-private-data");
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); }
}

void ShaderCreated(ID3D11Device* device, ID3D11DeviceChild* shader, const void* bytes, SIZE_T size,
                   bool vertex, bool hasLinkage) noexcept
{
    if (!Enabled() || !shader || !bytes || !size || size > 16u * 1024u * 1024u) return;
    const auto event = DeviceEvent(device); if (!event) return;
    try
    {
        auto& s = Store(); std::unique_lock lock(s.ownerMutex);
        const auto captured = Captured(s, event); if (!captured) return;
        if (captured->device.Get() != device) return;
        auto& c = *captured;
        if (c.exhausted || (c.hooks.internal && c.hooks.internal(c.context.Get()))) return;
        const auto generation = c.generation;
        if (FindGameShader(shader, generation)) return;
        lock.unlock();
        // GIMI d3dx.ini: shader_hash=3dmigoto, unseeded FNV-1. This is
        // creation bytecode identity, unrelated to the SR classifier's hash.
        auto owner = std::make_shared<Shader>();
        owner->identity = {Knowledge::Known, OriginalShaderHash(bytes, size), Ids(), generation};
        owner->sourceBytecodeSize = size;
        owner->sourceReceipt.status = ShaderSourceStatus::ReflectionUnavailable;
        owner->creationLinkage = hasLinkage;
        auto& failure = vertex ? owner->vertexInputFailure : owner->pixelInputFailure;
        ComPtr<ID3D11ShaderReflection> reflection; D3D11_SHADER_DESC desc{};
        owner->reflectResult = D3DReflect(bytes, size, IID_PPV_ARGS(&reflection));
        if (SUCCEEDED(owner->reflectResult) && reflection)
            owner->descResult = reflection->GetDesc(&desc);
        if (FAILED(owner->reflectResult) || !reflection) failure = "reflection-unavailable";
        else if (FAILED(owner->descResult)) failure = "reflection-descriptor";
        else
        {
            owner->reflectedVersion = desc.Version;
            owner->interfaceSlots = reflection->GetNumInterfaceSlots();
            const auto executableLinkage = vertex ? dxbc::InspectLinkage(bytes, size, desc.Version) :
                dxbc::InspectPixelBindings(bytes, size, desc.Version, owner->pixelInputs);
            if (D3D11_SHVER_GET_TYPE(desc.Version) != (vertex ? D3D11_SHVER_VERTEX_SHADER : D3D11_SHVER_PIXEL_SHADER))
            {
                owner->sourceReceipt.status = ShaderSourceStatus::StageMismatch;
                failure = "shader-stage";
            }
            else if (executableLinkage != dxbc::Linkage::Static)
            {
                owner->sourceReceipt.status = ShaderSourceStatus::UnprovenLinkage;
                failure = executableLinkage == dxbc::Linkage::Dynamic ? "dynamic-interfaces" : "unknown-dxbc-linkage";
            }
            else
            {
                // An optional linkage object can be supplied for a static
                // shader. The actual interface slots, and the live class
                // binding check in the executor, decide whether it is plain.
                owner->plain = true;
                failure = nullptr;
                const auto major = D3D11_SHVER_GET_MAJOR(desc.Version), minor = D3D11_SHVER_GET_MINOR(desc.Version);
                if (major == 4 && minor == 0) owner->model = vertex ? ShaderModel::VS40 : ShaderModel::PS40;
                else if (major == 4 && minor == 1) owner->model = vertex ? ShaderModel::VS41 : ShaderModel::PS41;
                else if (major == 5 && minor == 0) owner->model = vertex ? ShaderModel::VS50 : ShaderModel::PS50;
                else if (major == 5 && minor == 1) owner->model = vertex ? ShaderModel::VS51 : ShaderModel::PS51;
                if (vertex)
                {
                    owner->iniParameterSlotUnused = IniParameterSlotUnused(*reflection.Get(), desc);
                    owner->inputs = ReflectVertexInputs(*reflection.Get(), desc, owner->vertexInputFailure, true, &owner->readsInstanceId);
                }
                else
                    owner->iniParameterSlotUnused = owner->pixelInputs.qualified &&
                        !owner->pixelInputs.DeclaresResource(IniParameterRegister);
                owner->sourceReceipt = CaptureShaderSource(owner->identity, owner->model, bytes, size, *reflection.Get(), desc);
            }
        }
        lock.lock();
        if (!Enabled() || Captured(s, event) != captured || c.exhausted || FindGameShader(shader, generation)) return;
        if (!AttachGameTag<const Shader>(shader, ShaderTag, std::move(owner))) c.Stop("shader-private-data");
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); }
}
void ComputeShaderCreated(ID3D11Device* device, ID3D11ComputeShader* shader, const void* bytes, SIZE_T size,
                          bool hasLinkage) noexcept
{
    if (!Enabled() || !shader || !bytes || !size || size > 16u * 1024u * 1024u) return;
    const auto event = DeviceEvent(device); if (!event) return;
    try
    {
        auto& state = Store(); std::unique_lock lock(state.ownerMutex);
        const auto capture = Captured(state, event);
        if (!capture || capture->device.Get() != device || capture->exhausted || FindGameShader(shader, capture->generation) ||
            (capture->hooks.internal && capture->hooks.internal(capture->context.Get()))) return;
        const auto generation = capture->generation;
        lock.unlock();
        ComPtr<ID3D11ShaderReflection> reflection;
        D3D11_SHADER_DESC desc{};
        if (FAILED(D3DReflect(bytes, size, IID_PPV_ARGS(&reflection))) || FAILED(reflection->GetDesc(&desc)) ||
            D3D11_SHVER_GET_TYPE(desc.Version) != D3D11_SHVER_COMPUTE_SHADER || desc.BoundResources > 256) return;
        auto owner = std::make_shared<Shader>();
        if (desc.Version == 0x00050050)
        {
            dxbc::ComputeBindings bindings;
            if (dxbc::InspectLinkage(bytes, size, desc.Version, &bindings) != dxbc::Linkage::Static) return;
            owner->computeOutputs = bindings.outputs;
            owner->computeConstant0Bytes = bindings.constant0Bytes;
            owner->plain = !hasLinkage;
        }
        else
        {
            if (!desc.BoundResources) return;
            for (UINT index = 0; index < desc.BoundResources; ++index)
            {
                D3D11_SHADER_INPUT_BIND_DESC bind{};
                if (FAILED(reflection->GetResourceBindingDesc(index, &bind))) return;
                switch (bind.Type)
                {
                case D3D_SIT_UAV_RWTYPED: case D3D_SIT_UAV_RWSTRUCTURED: case D3D_SIT_UAV_RWBYTEADDRESS:
                case D3D_SIT_UAV_APPEND_STRUCTURED: case D3D_SIT_UAV_CONSUME_STRUCTURED: case D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER:
                    if (!bind.BindCount || bind.BindPoint >= 64 || bind.BindCount > 64 - bind.BindPoint) return;
                    for (UINT slot = 0; slot < bind.BindCount; ++slot) owner->computeOutputs |= 1ull << (bind.BindPoint + slot);
                    break;
                default: break;
                }
            }
            owner->plain = !hasLinkage && !reflection->GetNumInterfaceSlots();
        }
        owner->identity = {Knowledge::Known, OriginalShaderHash(bytes, size), Ids(), generation};
        lock.lock();
        if (!Enabled() || Captured(state, event) != capture || capture->exhausted || FindGameShader(shader, generation)) return;
        if (!AttachGameTag<const Shader>(shader, ShaderTag, std::move(owner))) capture->Stop("compute-shader-private-data");
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); }
}
ShaderSourceResult AcquireShaderSource(ID3D11Device* device, ID3D11DeviceChild* shader, ShaderIdentity original) noexcept
{
    if (!Enabled() || !device || !shader || original.knowledge != Knowledge::Known ||
        !original.object || !original.generation || original.object == UINT64_MAX || original.generation == UINT64_MAX)
        return {{}, ShaderSourceStatus::InvalidIdentity};
    const auto event = DeviceEvent(device); if (!event) return {};
    try
    {
        auto& state = Store(); std::lock_guard lock(state.ownerMutex);
        const auto captured = Captured(state, event); if (!captured) return {};
        if (captured->device.Get() != device || captured->generation != original.generation)
            return {{}, ShaderSourceStatus::InvalidIdentity};
        const auto owner = FindGameShader(shader, captured->generation);
        if (!owner || owner->identity.knowledge != Knowledge::Known || owner->identity.object != original.object ||
            owner->identity.generation != original.generation || owner->identity.hash != original.hash)
            return {{}, ShaderSourceStatus::InvalidIdentity};
        return owner->sourceReceipt;
    }
    catch (...) { return {{}, ShaderSourceStatus::Unknown}; }
}
void LayoutCreated(ID3D11Device* device, ID3D11InputLayout* layout, const D3D11_INPUT_ELEMENT_DESC* elements, UINT count,
                   const void* vertexBytecode, SIZE_T bytecodeSize) noexcept
{
    if (!Enabled() || !layout || !elements || !count) return;
    const auto event = DeviceEvent(device); if (!event) return;
    try
    {
        auto& s = Store(); std::unique_lock lock(s.ownerMutex);
        const auto captured = Captured(s, event); if (!captured) return;
        if (captured->device.Get() != device) return;
        auto& c = *captured;
        const auto generation = c.generation;
        if (c.exhausted || (c.hooks.internal && c.hooks.internal(c.context.Get()))) return;
        // Preserve the first observation when nested creation hooks report the same object.
        if (FindGameLayout(layout, generation)) return;
        lock.unlock();
        // Perform element validation and D3DReflect outside ownerMutex so background
        // asset-loading threads never stall render-thread SO tracking into NoteStreamGap.
        auto owner = std::make_shared<Layout>();
        owner->id = Ids(); owner->generation = generation;
        if (count > D3D11_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT) owner->failure = "element-count";
        std::array<std::uint64_t, GimiVertexSlots> previousEnd{};
        for (UINT i = 0; !owner->failure && i < count; ++i)
        {
            const auto& e = elements[i];
            if (!e.SemanticName || !*e.SemanticName || strnlen_s(e.SemanticName, 65) > 64)
            { owner->failure = "semantic"; break; }
            if (e.InputSlot >= GimiVertexSlots) { owner->failure = "vertex-slot"; break; }
            if (e.InputSlotClass != D3D11_INPUT_PER_VERTEX_DATA || e.InstanceDataStepRate)
            { owner->failure = "instance-layout"; break; }
            const auto bytes = FormatElementBytes(e.Format);
            if (!bytes) { owner->failure = "format"; break; }
            // Use the previous declaration in this slot, not its largest end.
            // Require natural alignment rather than assuming implicit padding.
            const std::uint64_t alignment = bytes >= 3 ? 4 : bytes;
            const auto offset = e.AlignedByteOffset != D3D11_APPEND_ALIGNED_ELEMENT ?
                e.AlignedByteOffset : previousEnd[e.InputSlot];
            if ((e.AlignedByteOffset == D3D11_APPEND_ALIGNED_ELEMENT && offset % alignment) ||
                offset + bytes > D3D11_REQ_MULTI_ELEMENT_STRUCTURE_SIZE_IN_BYTES)
            { owner->failure = "element-offset"; break; }
            previousEnd[e.InputSlot] = offset + bytes;
            owner->elements.push_back({e.SemanticName, e.SemanticIndex, e.InputSlot, static_cast<UINT>(offset), e.Format});
            owner->slots |= 1u << e.InputSlot;
        }
        CaptureLayoutRegisters(*owner, vertexBytecode, bytecodeSize);
        lock.lock();
        if (!Enabled() || Captured(s, event) != captured || c.exhausted || FindGameLayout(layout, generation)) return;
        if (!AttachGameTag<const Layout>(layout, LayoutTag, std::move(owner))) c.Stop("layout-private-data");
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::CreationException); }
}
static void InvalidateReadWrite(Capture& capture, GameResource& resource, bool constantWrite = true) noexcept
{
    if (resource.apmiSource.revision.Read())
    {
        if (!resource.apmiSource.Record(capture.gameBudget->apmiSourceEpoch)) captureRouting.Lose(RouteOf(capture), CaptureLoss::WriteOwnership);
        return;
    }
    if (!resource.buffer) resource.streamTextureValid.store(false, std::memory_order_release);
    if (constantWrite && resource.constant) resource.constant->Revoke();
    // Mutable pass-through values are not content-match/cache identities.
    // Revoke the current invocation without invalidating static match caches.
    if (resource.capturedInput)
    {
        resource.record.OpaqueWrite();
        if (capture.invalidation == UINT64_MAX) capture.Stop("resource-invalidation-revision"); else ++capture.invalidation;
    }
    if (resource.gpuBuffer)
    {
        resource.gpuOrdered = false; resource.soCursorKnown = false;
        resource.dispatchWrite = {};
        if (resource.gpuRevision == UINT64_MAX) capture.Stop("gpu-resource-revision"); else ++resource.gpuRevision;
        if (capture.invalidation == UINT64_MAX) capture.Stop("resource-invalidation-revision"); else ++capture.invalidation;
    }
    if (resource.vertexReadOnly || resource.gpuBuffer)
    {
        if (capture.vertexReadRevision == UINT64_MAX) capture.Stop("vertex-read-revision");
        else ++capture.vertexReadRevision;
    }
}

namespace
{
struct DispatchQueries
{
    const Capture& capture;
    DispatchPacket& packet;
    bool filtered = false;
    const char* copyFailure = nullptr;

    void CaptureInputs(UINT first, UINT count) const noexcept
    {
        if (first >= D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT ||
            count > D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - first) return;
        ID3D11ShaderResourceView* views[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
        capture.context->CSGetShaderResources(first, count, views);
        for (UINT index = 0; index < count; ++index)
        {
            const auto slot = first + index;
            packet.inputCaptured[slot] = true;
            packet.inputs[slot].Attach(views[index]);
            const auto view = FindGameView(views[index], capture.generation);
            if (!view || (packet.apmi ? view->resource->Mapped() : view->resource->Unavailable())) continue;
            const auto& game = *view->resource;
            packet.inputBindings[slot] = {game.readObject, view->id, game.readGeneration, 0, 0, UINT(view->format),
                game.buffer ? game.bufferDesc.ByteWidth : 0};
        }
    }

    static bool UntrackedViewBytes(ID3D11View* view, std::uint64_t generation, UINT& bytes) noexcept
    {
        bytes = 0;
        if (!view) return false;
        ComPtr<ID3D11Resource> resource;
        view->GetResource(&resource);
        if (!resource) return false;
        const auto game = FindGameTag<GameResource>(resource.Get(), ResourceTag);
        if (game && (game->readGeneration != generation || game->Mapped())) return false;
        ComPtr<ID3D11Buffer> buffer;
        if (SUCCEEDED(resource.As(&buffer)))
        {
            D3D11_BUFFER_DESC desc{};
            buffer->GetDesc(&desc);
            bytes = desc.ByteWidth;
        }
        return true;
    }

    static bool Read(void* state, Target target, Binding& binding) noexcept
    {
        const auto& self = *static_cast<DispatchQueries*>(state);
        binding = {};
        if (target.kind == TargetKind::ComputeTexture && target.index < self.packet.inputBindings.size())
        {
            if (!self.packet.inputCaptured[target.index]) self.CaptureInputs(target.index, 1);
            binding = self.packet.inputBindings[target.index];
            if (binding.object) return true;
            if (!self.packet.inputs[target.index]) return true;
            UINT bytes = 0;
            if (!UntrackedViewBytes(self.packet.inputs[target.index].Get(), self.capture.generation, bytes)) return false;
            binding = {UINT64_MAX, target.index + 1ull, self.capture.generation, 0, 0, 3, bytes};
            return true;
        }
        if (target.kind == TargetKind::ComputeOutput && target.index < self.packet.outputBindings.size())
        {
            binding = self.packet.outputBindings[target.index];
            if (binding.object) return true;
            if (!self.packet.outputs[target.index]) return true;
            UINT bytes = 0;
            if (!UntrackedViewBytes(self.packet.outputs[target.index].Get(), self.capture.generation, bytes)) return false;
            binding = {UINT64_MAX, target.index + 1ull, self.capture.generation, 0, 0, 4, bytes};
            return true;
        }
        return target.kind == TargetKind::Null;
    }
    static bool Property(void* state, Target target, Binding binding, ResourceProperty property, float& value) noexcept
    {
        (void)state;
        if (!binding.object) return false;
        if (property == ResourceProperty::Size)
        {
            if (!binding.byteSize && target.kind != TargetKind::Resource && !binding.IsOriginalBinding()) return false;
            value = static_cast<float>(binding.byteSize);
            return true;
        }
        if (property == ResourceProperty::Offset)
        {
            value = static_cast<float>(binding.offset);
            return true;
        }
        return false;
    }
    static bool ReadCheck(void* state, Target target, Binding& binding, bool& noCandidates) noexcept
    {
        noCandidates = false;
        if (Read(state, target, binding)) return true;
        const auto& self = *static_cast<DispatchQueries*>(state);
        ComPtr<ID3D11Resource> resource;
        if (target.kind == TargetKind::ComputeTexture && target.index < self.packet.inputs.size() && self.packet.inputs[target.index])
            self.packet.inputs[target.index]->GetResource(&resource);
        else if (target.kind == TargetKind::ComputeOutput && target.index < self.packet.outputBindings.size() && self.packet.outputs[target.index])
            self.packet.outputs[target.index]->GetResource(&resource);
        if (!resource || FindGameTag<GameResource>(resource.Get(), ResourceTag)) return false;
        noCandidates = true; return true;
    }
    std::shared_ptr<GameResource> Game(const MatchQuery& query) const noexcept
    {
        if (!query.draw || query.draw->physicalCall != PhysicalDrawCall::Dispatch || query.binding.generation != capture.generation) return {};
        if (query.target.kind == TargetKind::ComputeOutput && query.target.index < packet.outputBindings.size() &&
            Same(query.binding, packet.outputBindings[query.target.index])) return packet.targets[query.target.index];
        if (query.target.kind == TargetKind::ComputeTexture && query.target.index < packet.inputBindings.size() &&
            Same(query.binding, packet.inputBindings[query.target.index]))
        {
            const auto view = FindGameView(packet.inputs[query.target.index].Get(), capture.generation);
            if (view) return view->resource;
        }
        return {};
    }
    static bool Matches(void* state, const Plan& plan, const MatchQuery& query, Id* ids, UINT capacity, UINT& count) noexcept
    {
        const auto& self = *static_cast<DispatchQueries*>(state);
        count = 0;
        const auto game = self.Game(query);
        if (!game || game->Unavailable()) return false;
        const auto identity = GameIdentity(*game);
        if (!identity.hashKnown || !identity.creationHashKnown) return true;
        const auto [rules, size] = plan.Candidates(identity.upstreamHash, false);
        for (std::size_t index = 0; index < size; ++index)
            if (rules[index].MatchesDraw(false, 0, 0, std::nullopt))
            {
                if (count == capacity) return false;
                ids[count++] = rules[index].program;
            }
        return true;
    }
    static bool Filter(void* state, const Plan& plan, const MatchQuery& query, float& value) noexcept
    {
        auto& self = *static_cast<DispatchQueries*>(state);
        const auto game = self.Game(query);
        if (!self.packet.apmi || !game || !game->buffer || game->Mapped()) return false;
        const auto identity = game->record.Snapshot();
        if (!identity.creationHashKnown || identity.knowledge != Knowledge::Known ||
            identity.kind != IdentityKind::Buffer || identity.origin != ResourceOrigin::Game ||
            identity.object != query.binding.object || identity.deviceGeneration != query.binding.generation) return false;
        const auto [rules, count] = plan.Candidates(identity.creationHash, false);
        if (count > plan.Limits().matchesPerCheck) return false;
        bool explicitFilter = false, matched = false;
        value = 0.0f;
        for (std::size_t index = 0; index < count; ++index)
        {
            if (!rules[index].MatchesDraw(false, 0, 0, std::nullopt)) continue;
            matched = true;
            if (rules[index].hasFilterIndex) { explicitFilter = true; value = rules[index].filterIndex; }
        }
        if (matched && !explicitFilter) value = 1.0f;
        self.filtered |= explicitFilter && value != 0.0f;
        return true;
    }
    static bool PrepareCopy(void* state, Target slot, Binding original, Id destination, Binding& next) noexcept
    {
        auto& self = *static_cast<DispatchQueries*>(state);
        const auto refuse = [&](const char* reason) { self.copyFailure = reason; return false; };
        if (!self.packet.apmi || (!self.filtered && (!self.packet.library || !self.packet.library->plan->Touches().genericCompute))) return refuse("no qualifying APMI filter");
        if (slot.kind != TargetKind::ComputeTexture || slot.index >= D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT ||
            !original.object || !Same(original, self.packet.inputBindings[slot.index])) return refuse("copy binding mismatch");
        const auto& actual = self.packet.inputs[slot.index];
        const auto owner = FindGameView(actual.Get(), self.capture.generation);
        if (!owner) return refuse("no current view ownership");
        if (owner->resource->Mapped()) return refuse("source is mapped");
        if (owner->resource->CoverageUnknown()) return refuse("source write coverage lost");
        try
        {
            if (self.packet.apmi->AddCopy(self.capture.device.Get(), slot, destination, original, actual.Get(), Ids(), next)) return true;
            return refuse("source range or copy packet rejected");
        }
        catch (...) { return refuse("copy preparation exception"); }
    }
    void ReportCopySource(Target slot) const noexcept
    {
        if (slot.kind != TargetKind::ComputeTexture || (slot.index != 0 && slot.index != 2) || !packet.inputCaptured[slot.index]) return;
        const auto& actual = packet.inputs[slot.index];
        const auto viewOwner = FindGameTag<GameView>(actual.Get(), ViewTag);
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        D3D11_BUFFER_DESC buffer{};
        std::shared_ptr<GameResource> owner;
        UINT first = 0, count = 0, flags = 0;
        if (actual)
        {
            actual->GetDesc(&view);
            if (view.ViewDimension == D3D11_SRV_DIMENSION_BUFFER)
            {
                first = view.Buffer.FirstElement;
                count = view.Buffer.NumElements;
            }
            else if (view.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX)
            {
                first = view.BufferEx.FirstElement;
                count = view.BufferEx.NumElements;
                flags = view.BufferEx.Flags;
            }
            ComPtr<ID3D11Resource> resource; actual->GetResource(&resource);
            owner = FindGameTag<GameResource>(resource.Get(), ResourceTag);
            ComPtr<ID3D11Buffer> input;
            if (resource && SUCCEEDED(resource.As(&input))) input->GetDesc(&buffer);
        }
        const auto compatible = slot.index == 2 ? Dx11ApmiCopySource::Pose(capture.device.Get(), actual.Get(), buffer.ByteWidth) :
            Dx11ApmiCopySource::Raw(capture.device.Get(), actual.Get());
        const auto* reason = copyFailure ? copyFailure : !actual ? "no bound SRV" : !viewOwner ? "view not tracked" :
            viewOwner->resource->readGeneration != capture.generation ? "view generation mismatch" :
            viewOwner->resource->Mapped() ? "source is mapped" : "copy source binding rejected";
        const auto* checked = viewOwner && viewOwner->resource->readGeneration == capture.generation ? viewOwner->resource.get() : nullptr;
        const auto gap = checked ? checked->firstCoverageGap.Read() : ResourceCoverageGap{};
        LOG_INFO("APMI copy source refused: pid={} capture={} slot={} reason={} viewTracked={} resourceTracked={} viewGeneration={} "
            "object={} view={} resourceTagMatches={} mapped={} coverageUnknown={} firstGap={} firstOperation={} firstUavSlot={} "
            "dimension={} format={} first={} count={} viewFlags=0x{:X} byteWidth={} stride={} usage={} bind=0x{:X} misc=0x{:X} cpu=0x{:X} validWindowBytes={}",
            GetCurrentProcessId(), capture.generation, slot.index, reason, bool(viewOwner), bool(owner), viewOwner ? viewOwner->resource->readGeneration : 0,
            checked ? checked->readObject : 0, viewOwner ? viewOwner->id : 0, checked && checked == owner.get(), checked && checked->Mapped(),
            gap.reason != CaptureLoss::None, CaptureLossName(gap.reason), ResourceEventName(gap.operation), gap.uavSlot,
            unsigned(view.ViewDimension), unsigned(view.Format), first, count, flags, buffer.ByteWidth, buffer.StructureByteStride,
            unsigned(buffer.Usage), buffer.BindFlags, buffer.MiscFlags, buffer.CPUAccessFlags, compatible.Bytes());
    }
};

bool StructuredSrv(ID3D11ShaderResourceView* view, UINT stride, UINT elements) noexcept
{
    if (!view) return false;
    ComPtr<ID3D11Resource> resource; view->GetResource(&resource);
    ComPtr<ID3D11Buffer> buffer;
    if (!resource || FAILED(resource.As(&buffer))) return false;
    D3D11_BUFFER_DESC desc{}; buffer->GetDesc(&desc);
    D3D11_SHADER_RESOURCE_VIEW_DESC bound{}; view->GetDesc(&bound);
    return bound.ViewDimension == D3D11_SRV_DIMENSION_BUFFER && bound.Format == DXGI_FORMAT_UNKNOWN &&
        desc.MiscFlags == D3D11_RESOURCE_MISC_BUFFER_STRUCTURED && desc.StructureByteStride == stride &&
        bound.Buffer.NumElements >= elements && (std::uint64_t(bound.Buffer.FirstElement) + bound.Buffer.NumElements) * stride <= desc.ByteWidth;
}

bool PrepareDispatchOutput(Capture& capture, DispatchPacket::Call& call, UINT stride,
                          std::vector<std::shared_ptr<const DispatchPacket::Scratch>>& pool, UINT& allocated)
{
    if (!call.output) return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC view{}; call.output->GetDesc(&view);
    ComPtr<ID3D11Resource> resource; call.output->GetResource(&resource);
    ComPtr<ID3D11Buffer> buffer;
    if (!resource || FAILED(resource.As(&buffer))) return false;
    D3D11_BUFFER_DESC desc{}; buffer->GetDesc(&desc);
    if (view.ViewDimension != D3D11_UAV_DIMENSION_BUFFER || view.Buffer.FirstElement ||
        desc.Usage != D3D11_USAGE_DEFAULT || desc.CPUAccessFlags || call.bytes % stride) return false;
    const bool structured = desc.MiscFlags == D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    if (structured && (view.Format != DXGI_FORMAT_UNKNOWN || view.Buffer.Flags || desc.StructureByteStride != stride))
        return false;
    if (!structured && ((desc.MiscFlags & ~D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS) ||
        (view.Buffer.Flags && (view.Buffer.Flags != D3D11_BUFFER_UAV_FLAG_RAW || view.Format != DXGI_FORMAT_R32_TYPELESS))))
        return false;
    const UINT element = structured ? stride : view.Buffer.Flags ? 4u : FormatElementBytes(view.Format);
    const auto viewBytes = std::uint64_t(view.Buffer.NumElements) * element;
    if (!element || !viewBytes || viewBytes > desc.ByteWidth) return false;
    if (!call.target) return structured && viewBytes >= call.bytes;
    if (!(desc.BindFlags & D3D11_BIND_VERTEX_BUFFER)) return false;
    if (viewBytes < call.bytes)
    {
        const auto& target = *call.target;
        if (structured || !target.DispatchVertexBuffer() || viewBytes != desc.ByteWidth) return false;
        const auto identity = GameIdentity(target);
        const auto rule = std::find_if(capture.resizeRules.begin(), capture.resizeRules.end(), [&](const auto& candidate) {
            return identity.creationHashKnown && candidate.hash == identity.creationHash && candidate.byteWidth >= call.bytes &&
                candidate.byteStride == call.stride && (candidate.uavStride ? candidate.uavStride : candidate.byteStride) == element;
        });
        if (rule == capture.resizeRules.end()) return false;
    }
    call.isolated = call.target->dispatchStream;
    if (!call.isolated || call.isolated->byteWidth < call.bytes)
        call.isolated = AllocatePackageVertexBuffer(capture, call.bytes);
    if (!call.isolated) return false;
    for (const auto& existing : pool)
        if (existing->bytes >= call.bytes && existing->stride == stride &&
            (!call.scratch || existing->bytes < call.scratch->bytes)) call.scratch = existing;
    if (!call.scratch)
    {
        if (pool.size() == 32 || call.bytes > PackageStreamBudget - allocated) return false;
        auto scratch = std::make_shared<DispatchPacket::Scratch>();
        const D3D11_BUFFER_DESC scratchDesc{call.bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
            D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, stride};
        D3D11_UNORDERED_ACCESS_VIEW_DESC viewDesc{};
        viewDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; viewDesc.Buffer.NumElements = call.bytes / stride;
        if (FAILED(capture.device->CreateBuffer(&scratchDesc, nullptr, &scratch->buffer)) ||
            FAILED(capture.device->CreateUnorderedAccessView(scratch->buffer.Get(), &viewDesc, &scratch->view))) return false;
        scratch->bytes = call.bytes; scratch->stride = stride;
        pool.push_back(scratch); allocated += call.bytes; call.scratch = std::move(scratch);
    }
    call.destination = call.isolated->buffer;
    call.output = call.scratch->view.Get();
    return true;
}

struct DispatchWriteSet
{
    std::array<const void*, D3D11_1_UAV_SLOT_COUNT> values;
    UINT count = 0;
    bool First(const void* resource) noexcept
    {
        const auto end = values.begin() + count;
        if (!resource || std::find(values.begin(), end, resource) != end) return false;
        values[count++] = resource;
        return true;
    }
};
bool RevokeDispatchTargets(Capture& capture, const DispatchPacket& packet, std::uint64_t* expectedApmiEpoch = nullptr) noexcept
{
    DispatchWriteSet writes;
    for (UINT slot = 0; slot < packet.outputCount; ++slot)
        if ((packet.originalWrites & (1ull << slot)) && writes.First(packet.targets[slot].get()))
        {
            auto& target = *packet.targets[slot];
            InvalidateReadWrite(capture, target);
            if (expectedApmiEpoch && target.apmiSource.revision.Read())
            {
                if (*expectedApmiEpoch == UINT64_MAX) return false;
                ++*expectedApmiEpoch;
            }
        }
    return !capture.exhausted && !captureRouting.Lost(RouteOf(capture));
}

bool Session::DispatchApmi(ID3D11DeviceContext* context, std::array<UINT, 3> groups, Dx11OriginalDispatch original,
                          std::shared_ptr<DispatchPacket> packet, const OverrideSpec* candidates, std::size_t count,
                          std::uint64_t shaderHash, std::uint64_t& checkedSession)
{
    std::array<ProgramInvocation, GimiCachedMatches> entries{};
    UINT entryCount = 0;
    for (std::size_t index = 0; index < count; ++index)
    {
        const auto id = candidates[index].program;
        if (apmiDispatchPrograms[id] && (selectionPrograms[id] & SelectPackageDispatch)) entries[entryCount++] = {id, {}};
        else if (!plan->Programs()[id].commands[0].empty() || !plan->Programs()[id].commands[1].empty()) return false;
    }
    if (!entryCount) return false;
    const auto refuse = [&](const char* reason) {
        if (dispatchFailure != reason)
        {
            dispatchFailure = reason;
            const auto mismatch = packet->apmi ? packet->apmi->ViewMismatch() : Dx11ComputeViewMismatch{};
            if (IsComputeBinding(mismatch.slot))
                LOG_INFO("APMI Dispatch preflight refused: capture={} session={} frame={} cs={:016X} reason={} slot={}-{} expectedReturnType={} viewFormat={}",
                    capture->generation, generation, meshFrame, shaderHash, reason,
                    mismatch.slot.kind == TargetKind::ComputeTexture ? "cs-t" : "cs-u", mismatch.slot.index,
                    unsigned(mismatch.expected), unsigned(mismatch.format));
            else
                LOG_INFO("APMI Dispatch preflight refused: capture={} session={} frame={} cs={:016X} reason={}",
                    capture->generation, generation, meshFrame, shaderHash, reason);
        }
        return false;
    };
    packet->apmi = std::make_unique<Dx11ApmiDispatch>();
    DispatchQueries state{*capture, *packet};
    DrawContext draw;
    draw.drawIndexed = false; draw.physicalCall = PhysicalDrawCall::Dispatch; draw.groups = groups;
    CommandQueries queries;
    queries.context = &state; queries.readBinding = &DispatchQueries::Read; queries.readMetadataBinding = &DispatchQueries::Read;
    queries.readCheckBinding = &DispatchQueries::ReadCheck; queries.filterIndex = &DispatchQueries::Filter;
    queries.resourceProperty = &DispatchQueries::Property;
    queries.prepareBufferCopy = &DispatchQueries::PrepareCopy;
    const auto producer = CurrentApmiProducer();
    const auto resourceEpoch = ApmiResourceGap();
    auto sourceEpoch = capture->gameBudget->apmiSourceEpoch.Read();
    const auto current = [&]() noexcept {
        return producer.frame && CurrentApmiProducer() == producer && ApmiResourceGap() == resourceEpoch && root.active.get() == this &&
            capture->gameBudget->apmiSourceEpoch.Read() == sourceEpoch &&
            accepting && !quarantined && !capture->opaque && !capture->exhausted && captureRouting.Current(RouteOf(*capture)) &&
            !captureRouting.Lost(capture->generation, capture->routeSlot) &&
            root.loaded == contractRevision.load(std::memory_order_acquire) && SUCCEEDED(capture->device->GetDeviceRemovedReason());
    };
    const auto prepared = commands->PrepareDraw(entries.data(), entryCount, draw, queries, InvalidId,
        nullptr, 0, nullptr, selectionPrograms.data());
    if (!prepared)
    {
        const ApmiPrepareRefusal failure{shaderHash, prepared.program, prepared.command, prepared.error, prepared.failedBinding};
        if (std::find(apmiPrepareRefusals.begin(), apmiPrepareRefusals.end(), failure) == apmiPrepareRefusals.end())
        {
            const auto free = std::find_if(apmiPrepareRefusals.begin(), apmiPrepareRefusals.end(),
                [](const auto& item) { return item.error == ExecutionError::None; });
            if (free != apmiPrepareRefusals.end())
            {
                *free = failure;
                const auto* location = ExecutionSource(*plan, prepared);
                LOG_INFO("APMI Dispatch tape refused: pid={} capture={} session={} frame={} cs={:016X} error={} target={}/{} program={} command={} source={}:{}",
                    GetCurrentProcessId(), capture->generation, generation, meshFrame, shaderHash, unsigned(prepared.error),
                    unsigned(prepared.failedBinding.kind), prepared.failedBinding.index, prepared.program, prepared.command,
                    location ? PathUtf8(location->file) : std::string{}, location ? location->line : 0);
                if (prepared.error == ExecutionError::UnknownBinding && prepared.program < plan->Programs().size())
                {
                    const auto& ops = plan->Programs()[prepared.program].commands[static_cast<unsigned>(prepared.phase)];
                    if (prepared.command < ops.size() && ops[prepared.command].op == CommandOp::CopyBuffer &&
                        ops[prepared.command].sourceTarget == prepared.failedBinding) state.ReportCopySource(prepared.failedBinding);
                }
            }
        }
        return false;
    }
    struct Journal { CommandState& state; ~Journal() { state.Discard(); } } journal{*commands};
    if (prepared.batch.count == 1 && prepared.batch.actions[0].op == ActionOp::OriginalDrawBoundary && !prepared.batch.skipOriginal)
    {
        if (current()) { commands->Accept(); checkedSession = generation; }
        return false;
    }
    std::uint64_t nesting = 0;
    if (!EnterInternal(context, nesting)) return refuse("immediate context owner");
    struct Leave { Session& session; ID3D11DeviceContext* context; std::uint64_t token; ~Leave() { session.LeaveInternal(context, token); } } leave{*this, context, nesting};
    auto& apmi = *packet->apmi;
    auto* flight = NextApmiDispatchFlight();
    if (!flight) return refuse("APMI dispatch retirement capacity");
    const auto copies = apmi.Copies();
    for (unsigned index = 0; index < copies.size(); ++index)
    {
        auto allocation = AcquireRetiredApmiSnapshot(copies[index].source.Bytes());
        if (!allocation)
        {
            const auto& budget = capture->gameBudget;
            allocation = std::make_shared<ApmiCopyAllocation>();
            allocation->charge.budget = budget;
            allocation->bytes = copies[index].source.Bytes();
            if (!GameCaptureCharge::Reserve(budget->packageStreamBytes, PackageStreamBudget, allocation->bytes, allocation->charge.packageStreamBytes) ||
                !copies[index].source.Allocate(capture->device.Get(), allocation->target, &admission.preSnapshotCreates)) return refuse("APMI snapshot allocation/budget");
        }
        const auto* target = &allocation->target;
        packet->apmiCopyOwners.push_back(allocation);
        if (!apmi.SetCopyTarget(index, {std::move(allocation), target})) return refuse("APMI snapshot owner");
    }
    if (const auto* error = apmi.Prepare(context, prepared.batch, *packet->library, *packet->statics, groups,
        packet->inputs, packet->outputs, packet->inputBindings, packet->outputBindings)) return refuse(error);
    const auto writes = apmi.PaletteWrites();
    for (const auto& write : writes) if (write.resource >= apmiCoverage.size()) return refuse("APMI palette destination");
    if (!apmi.HasGpuWork())
    {
        if (!current()) return refuse("capture or owner changed before APMI metadata dispatch");
        commands->Accept();
        checkedSession = generation;
        return false;
    }
    if (aliasEpoch == UINT64_MAX) return refuse("APMI dispatch ownership");
    const auto stamp = ++aliasEpoch;
    for (const auto& copy : copies)
    {
        const auto id = copy.resource;
        if (id >= apmiSnapshots.size()) return refuse("APMI snapshot destination");
        const auto& previous = aliasStamp[id] == stamp ? aliasScratch[id] : apmiSnapshots[id].binding;
        if (!Same(previous, copy.replaced)) return refuse("APMI snapshot journal changed");
        aliasStamp[id] = stamp; aliasScratch[id] = copy.binding;
    }
    if (!current()) return refuse("capture or owner changed before APMI dispatch");
    if (!RevokeDispatchTargets(*capture, *packet, &sourceEpoch) || !current())
        return refuse("capture changed before APMI writes");
    flight->apmiDispatches[flight->apmiDispatchCount++] = std::move(packet);
    flight->state = PacketState::Reserved;
    presentNeeded.store(true, std::memory_order_release);
    apmi.Submit(original);
    flight->state = PacketState::Unsealed;
    if (flight->apmiDispatchCount == flight->apmiDispatches.size()) SealPackets(flight);
    if (!current())
    {
        Quarantine("Quarantine: APMI Dispatch submission lost its device or capture owner"); return true;
    }
    for (const auto& copy : copies) apmiSnapshots[copy.resource] = {copy.binding, copy.target, producer, copy.slot.index == 0};
    for (const auto& write : writes)
    {
        auto& coverage = apmiCoverage[write.resource];
        coverage.ApplyWrite(producer, write.bones);
    }
    commands->Accept(); dispatchFailure = nullptr;
    for (const auto& write : writes) try
    {
        if (write.mapResource >= reportedApmiMaps.size() || reportedApmiMaps[write.mapResource]) continue;
        reportedApmiMaps[write.mapResource] = true;
        LOG_INFO("APMI Attach submitted: pid={} capture={} session={} frame={} cs={:016X} snapshots={} paletteWrites={} map={} palette={} bones={} framePaletteBones={} resourceGap={} inputGap={} dispatchGap={}",
            GetCurrentProcessId(), capture->generation, generation, meshFrame, shaderHash, copies.size(), writes.size(),
            plan->Resources()[write.mapResource].name, plan->Resources()[write.resource].name,
            write.bones.count(), apmiCoverage[write.resource].bones.count(), resourceEpoch, producer.gap, captureRouting.ApmiDispatchEpoch(capture->routeSlot));
    }
    catch (...) { }
    return true;
}

bool Session::Dispatch(ID3D11DeviceContext* context, UINT x, UINT y, UINT z, Dx11OriginalDispatch original, std::uint64_t& checkedSession)
{
    const bool apmi = !apmiDispatchPrograms.empty();
    if (!dispatchShaders || (!apmi && !parameterFlights) || !commands || !accepting || quarantined ||
        !packageSelection || !meshFrame || (apmi && !ApmiFrame()) || !x || !y || !z || !original || !commands->CanInitialize() ||
        root.loaded != contractRevision.load(std::memory_order_acquire)) return false;
    HookCpuTiming::Scope timing(HookCpuTiming::Stage::MiDispatch);
    ComPtr<ID3D11ComputeShader> shader;
    UINT classes = 0; context->CSGetShader(&shader, nullptr, &classes);
    const auto owner = FindGameShader(shader.Get(), capture->generation);
    if (!owner || !owner->plain || classes || !owner->computeOutputs) return false;
    const auto [overrides, overrideCount] = plan->Candidates(owner->identity.hash, true);
    if (!overrideCount) { checkedSession = generation; return false; }
    if (overrideCount > plan->Limits().matchesPerCheck) return false;
    if (apmi && std::none_of(overrides, overrides + overrideCount, [&](const auto& spec) { return apmiDispatchPrograms[spec.program]; }))
    { checkedSession = generation; return false; }
    ComPtr<ID3D11Predicate> predicate; BOOL expected = FALSE;
    context->GetPredication(&predicate, &expected);
    if (predicate) return false;
    std::array<ProgramInvocation, GimiCachedMatches> entries{};
    if (overrideCount > entries.size()) return false;
    for (std::size_t index = 0; index < overrideCount; ++index) entries[index] = {overrides[index].program, {}};

    auto packet = std::make_shared<DispatchPacket>();
    packet->library = dispatchShaders; packet->statics = statics; packet->original = std::move(shader);
    packet->originalWrites = owner->computeOutputs;
    if (capture->device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1) packet->outputCount = D3D11_1_UAV_SLOT_COUNT;
    std::array<ID3D11UnorderedAccessView*, D3D11_1_UAV_SLOT_COUNT> outputs{};
    // Snapshot the slots this path temporarily changes. Other inputs are
    // captured on first use by the command tape, before any GPU submission.
    DispatchQueries state{*capture, *packet};
    if (!apmi)
    {
        state.CaptureInputs(DispatchPacket::PoseInputSlot, DispatchPacket::PoseInputCount);
        state.CaptureInputs(IniParameterRegister, 1);
    }
    context->CSGetUnorderedAccessViews(0, packet->outputCount, outputs.data());
    for (UINT slot = 0; slot < packet->outputCount; ++slot) if (outputs[slot])
    {
        packet->outputs[slot].Attach(outputs[slot]);
        ComPtr<ID3D11Resource> resource; outputs[slot]->GetResource(&resource);
        auto game = FindGameResource(resource.Get(), capture->generation);
        if (game && game->buffer && !(apmi ? game->Mapped() : game->Unavailable()) && slot < packet->outputBindings.size())
            packet->outputBindings[slot] = {game->readObject, slot + 1ull, game->readGeneration, 0, 0, 0, game->bufferDesc.ByteWidth};
        packet->targets[slot] = std::move(game);
    }
    if (apmi) return DispatchApmi(context, {x, y, z}, original, std::move(packet), overrides, overrideCount, owner->identity.hash, checkedSession);
    UINT firstConstant = 0, numConstants = 0;
    if (capture->rangeContext)
        capture->rangeContext->CSGetConstantBuffers1(0, 1, &packet->constants, &firstConstant, &numConstants);
    else context->CSGetConstantBuffers(0, 1, &packet->constants);
    D3D11_BUFFER_DESC constantDesc{};
    UINT readableConstantBytes = 0, constantBytes = 0;
    std::uint64_t constantObject = 0;
    const char* constantState = "unbound";
    if (packet->constants)
    {
        packet->constants->GetDesc(&constantDesc);
        if (capture->rangeContext)
        {
            const auto offset = std::uint64_t(firstConstant) * 16;
            if (offset < constantDesc.ByteWidth)
                readableConstantBytes = static_cast<UINT>((std::min)(std::uint64_t(numConstants) * 16, constantDesc.ByteWidth - offset));
        }
        else
        {
            numConstants = constantDesc.ByteWidth / 16;
            readableConstantBytes = constantDesc.ByteWidth;
        }
        const auto game = FindGameResource(packet->constants.Get(), capture->generation);
        if (game) constantObject = game->readObject;
        if (!game) constantState = "untracked";
        else if (game->Unavailable()) constantState = "unavailable";
        else { constantState = "tracked"; constantBytes = readableConstantBytes; }
    }

    DrawContext draw; draw.drawIndexed = false; draw.physicalCall = PhysicalDrawCall::Dispatch; draw.groups = {x, y, z};
    CommandQueries queries; queries.context = &state; queries.readBinding = &DispatchQueries::Read;
    queries.readMetadataBinding = &DispatchQueries::Read; queries.readCheckBinding = &DispatchQueries::ReadCheck;
    queries.textureMatches = &DispatchQueries::Matches;
    const auto gap = captureRouting.ResourceGapEpoch(capture->routeSlot);
    const auto prepared = commands->PrepareDraw(entries.data(), UINT(overrideCount), draw, queries, InvalidId,
        nullptr, 0, nullptr, selectionPrograms.data(), true);
    if (!prepared)
    {
        if (prepared.error != ExecutionError::RequiredProgramMissing && root.observation.lastPrepare != UINT(prepared.error))
        {
            root.observation.lastPrepare = UINT(prepared.error);
            if (const auto* source = ExecutionSource(*plan, prepared))
                LOG_INFO("MI Dispatch prepare refused: {}:{} error={} target={}/{}", PathUtf8(source->file), source->line,
                    UINT(prepared.error), UINT(prepared.failedBinding.kind), prepared.failedBinding.index);
        }
        return false;
    }
    struct Journal { CommandState& commands; ~Journal() { commands.Discard(); } } journal{*commands};
    const auto refuse = [&](const char* reason) {
        if (dispatchFailure != reason)
        {
            dispatchFailure = reason;
            LOG_INFO("MI Dispatch preflight refused: capture={} session={} frame={} cs={:016X} reason={}",
                capture->generation, generation, meshFrame, owner->identity.hash, reason);
        }
        return false;
    };
    const auto refusePose = [&](std::string_view reason, const Action& action, const BufferComputeShader& compiled,
                                float vertices, float pose) {
        const auto hash = owner->identity.hash;
        const auto sample = std::find_if(dispatchPoseRefusals.begin(), dispatchPoseRefusals.end(), [&](const auto& entry) {
            return entry.reason.empty() || (entry.shader == hash && entry.compute == action.compute && entry.reason == reason);
        });
        if (sample != dispatchPoseRefusals.end())
        {
            if (sample->reason.empty()) *sample = {hash, 0, action.compute, reason};
            const auto count = ++sample->count;
            if (!(count & (count - 1)))
            {
                const auto& layout = compiled.native;
                const int slot = layout.batched && pose >= float(layout.firstPose) && pose <= float(layout.lastPose) &&
                    std::trunc(pose) == pose ? static_cast<int>(static_cast<UINT>(pose) % 10) : -1;
                const auto* target = slot >= 0 && UINT(slot) < packet->outputCount ? packet->targets[slot].get() : nullptr;
                LOG_INFO("MI Dispatch pose refused: capture={} session={} frame={} cs={:016X} compute={} program={} command={} "
                    "reason={} occurrences={} callerUav={} targetObject={} "
                    "b0Object={} b0State={} b0First={} b0Count={} b0BufferBytes={} b0ReadableBytes={} b0TrustedBytes={} "
                    "callerBytes={} requiredBytes={} vertices={} pose={} poseRange={}:{} callerGroups={}/{}/{} groups={}/{}/{} threads={}",
                    capture->generation, generation, meshFrame, hash, action.compute, action.program, action.command, reason, count,
                    slot, target ? target->readObject : 0,
                    constantObject, constantState, firstConstant, numConstants, constantDesc.ByteWidth, readableConstantBytes,
                    constantBytes, owner->computeConstant0Bytes, compiled.constantBytes[0], vertices, pose, layout.firstPose,
                    layout.lastPose, x, y, z, action.count, action.first, action.instances, layout.threads);
            }
        }
        return false;
    };
    if (!AdmitRasterPacket()) return refuse("retirement capacity");
    const auto flight = std::find_if(packets.begin(), packets.end(), [](const auto& value) { return value.state == PacketState::Empty; });
    if (flight == packets.end() || !(packet->pages = parameterFlights->Acquire())) return refuse("parameter flight");
    packet->pages->Reset(commands->Parameters());
    std::uint64_t nesting = 0;
    if (!EnterInternal(context, nesting)) return refuse("immediate context owner");
    struct Leave { Session& session; ID3D11DeviceContext* context; std::uint64_t token; ~Leave() { session.LeaveInternal(context, token); } } leave{*this, context, nesting};
    packet->calls.reserve((std::min)(prepared.batch.count, Dx11ParameterPages::ReaderCapacity + 1));
    auto nativeInputs = packet->inputBindings;
    auto nativeOutputs = packet->outputBindings;
    const auto resolveInput = [&](Binding binding) -> ID3D11ShaderResourceView* {
        Dx11LeaseView custom;
        if (statics->Resolve(binding, custom)) return custom.srv;
        const auto found = std::find_if(packet->inputBindings.begin(), packet->inputBindings.end(),
            [&](Binding candidate) { return candidate.object && Same(binding, candidate); });
        return found == packet->inputBindings.end() ? nullptr : packet->inputs[found - packet->inputBindings.begin()].Get();
    };
    bool originalCalled = false;
    UINT customCount = 0;
    const auto appendOriginal = [&] {
        if (originalCalled || customCount || nativeInputs != packet->inputBindings || nativeOutputs != packet->outputBindings) return false;
        DispatchPacket::Call call; call.x = x; call.y = y; call.z = z;
        packet->calls.push_back(call); originalCalled = true; return true;
    };
    for (UINT index = 0; index < prepared.batch.count; ++index)
    {
        const auto& action = prepared.batch.actions[index];
        switch (action.op)
        {
        case ActionOp::SetParameter:
            if (!packet->pages->Write(action.parameter, action.value)) return refuse("parameter write");
            break;
        case ActionOp::SetResource:
            if (action.destination.kind != TargetKind::Resource || action.destination.index >= plan->Resources().size() ||
                plan->Resources()[action.destination.index].kind != ResourceKind::Alias) return refuse("non-alias compute state");
            break;
        case ActionOp::Bind:
            if (action.destination.kind == TargetKind::ComputeTexture && action.destination.index >= DispatchPacket::PoseInputSlot &&
                action.destination.index - DispatchPacket::PoseInputSlot < DispatchPacket::PoseInputCount)
                nativeInputs[action.destination.index] = action.binding;
            else if (action.destination.kind == TargetKind::ComputeOutput && action.destination.index == 7)
                nativeOutputs[7] = action.binding;
            else if (action.destination.kind != TargetKind::VertexBuffer || action.phase != Phase::Pre)
                return refuse("unsupported dispatch binding");
            break;
        case ActionOp::DispatchFromCaller:
            if (action.count != x || action.first != y || action.instances != z || !appendOriginal()) return refuse("original dispatch order or bindings");
            break;
        case ActionOp::OriginalDrawBoundary:
            if (!action.skipOriginal && !appendOriginal()) return refuse("duplicate or late original dispatch");
            break;
        case ActionOp::Compute:
        {
            if (action.compute >= dispatchShaders->shaders.size() || !originalCalled || customCount == Dx11ParameterPages::ReaderCapacity)
                return refuse("custom dispatch order or capacity");
            const auto& compiled = dispatchShaders->shaders[action.compute];
            const auto& layout = compiled.native;
            const auto& image = packet->pages->Working();
            // A complete caller CB can be shorter than the inherited shader's CB.
            // D3D11 reads beyond the actual bound window return zero.
            const float vertexCount = image[0], pose = image[1];
            const bool completeCallerWindow = constantBytes && constantBytes == owner->computeConstant0Bytes;
            if (!layout.threads || !compiled.shader)
                return refusePose("shader-layout", action, compiled, vertexCount, pose);
            if (compiled.constantBytes[0] > constantBytes && !completeCallerWindow)
                return refusePose("constant-window", action, compiled, vertexCount, pose);
            if (vertexCount <= 0 || vertexCount > 16'777'216 || std::trunc(vertexCount) != vertexCount)
                return refusePose("vertex-count", action, compiled, vertexCount, pose);
            if (pose < float(layout.firstPose) || pose > float(layout.lastPose) || std::trunc(pose) != pose)
                return refusePose("pose-id", action, compiled, vertexCount, pose);
            if (action.first != 1 || action.instances != 1)
                return refusePose("dispatch-axes", action, compiled, vertexCount, pose);
            if (std::uint64_t(action.count) * layout.threads < static_cast<UINT>(vertexCount))
                return refusePose("dispatch-coverage", action, compiled, vertexCount, pose);
            DispatchPacket::Call call; call.shader = &compiled; call.stride = layout.inputStrides[0];
            call.x = action.count; call.y = action.first; call.z = action.instances;
            const UINT vertices = static_cast<UINT>(vertexCount);
            call.bytes = vertices * call.stride;
            for (UINT slot = 0; slot < call.inputs.size(); ++slot)
            {
                const auto binding = nativeInputs[DispatchPacket::PoseInputSlot + slot];
                if (slot < 2)
                {
                    Dx11LeaseView view;
                    if (!statics->Resolve(binding, view)) return refuse("pose inputs are not selected immutable resources");
                    call.meshInputs[slot] = binding.object;
                }
                call.inputs[slot] = resolveInput(binding);
                if (!StructuredSrv(call.inputs[slot], layout.inputStrides[slot], slot < 2 ? vertices : 1)) return refuse("structured pose input view");
            }
            call.slot = layout.batched ? static_cast<UINT>(pose) % 10 : 7;
            if (call.slot >= layout.outputStrides.size() || !layout.outputStrides[call.slot]) return refuse("missing pose output slot");
            if (layout.batched || Same(nativeOutputs[7], packet->outputBindings[7]))
            {
                call.output = packet->outputs[call.slot].Get(); call.target = packet->targets[call.slot].get();
                if (!call.target || call.target->Unavailable() || !call.target->gpuBuffer || !call.target->buffer ||
                    !(call.target->bufferDesc.BindFlags & D3D11_BIND_VERTEX_BUFFER) || call.target->gpuRevision >= UINT64_MAX - 2 ||
                    !GameIdentity(*call.target).hashKnown || (call.target->resize.byteStride && call.target->resize.byteStride != call.stride))
                    return refuse("missing qualified caller vertex target");
            }
            else
            {
                Dx11LeaseView output;
                if (!statics->Resolve(nativeOutputs[7], output)) return refuse("unowned explicit pose output");
                call.output = output.uav;
                if (call.output && !NoComputeOutputConflict(context, output.resource)) return refuse("explicit pose output hazard");
            }
            const auto stride = layout.outputStrides[call.slot];
            if (!PrepareDispatchOutput(*capture, call, stride, dispatchScratch, dispatchScratchBytes))
                return refuse("pose UAV type or range");
            if (!packet->pages->Reader(call.parameters)) return refuse("pose parameter reader capacity");
            if (call.target && std::any_of(packet->calls.begin(), packet->calls.end(),
                [&](const auto& prior) { return prior.target == call.target; })) return refuse("overlapping pose writers");
            if (call.scratch)
                for (UINT slot = 0; slot < packet->outputCount; ++slot)
                    if (slot != call.slot && packet->targets[slot].get() == call.target)
                        return refuse("pose destination also has another bound UAV");
            packet->calls.push_back(call); ++customCount;
            break;
        }
        default: return refuse("unsupported dispatch action");
        }
    }
    if (!originalCalled || !customCount) return false;
    for (UINT index = 0; index < prepared.batch.count; ++index)
    {
        const auto& action = prepared.batch.actions[index];
        if (action.op != ActionOp::SetResource || !action.binding.object) continue;
        Dx11LeaseView immutable;
        if (statics->Resolve(action.binding, immutable)) continue;
        Binding final;
        if (!commands->PendingResource(action.destination.index, final) || final.object || action.previous.object)
            return refuse("dispatch reference escapes invocation");
    }
    if (captureRouting.ResourceGapEpoch(capture->routeSlot) != gap || captureRouting.Lost(capture->generation, capture->routeSlot) ||
        root.loaded != contractRevision.load(std::memory_order_acquire)) return refuse("capture changed before dispatch");
    flight->dispatch = std::move(packet); flight->state = PacketState::Reserved;
    const auto& work = *flight->dispatch;
    if (!RevokeDispatchTargets(*capture, work)) { *flight = {}; return refuse("capture changed before dispatch writes"); }
    work.pages->Upload(context);
    for (const auto& call : work.calls)
    {
        if (!call.shader)
        {
            Dx11FrameTiming::Scope gpu(srmiTiming, context, meshFrame, Dx11FrameTiming::Work::OriginalDispatch);
            original(context, x, y, z);
            continue;
        }
        context->CSSetShader(call.shader->shader.Get(), nullptr, 0);
        context->CSSetShaderResources(DispatchPacket::PoseInputSlot, UINT(call.inputs.size()), call.inputs.data());
        auto* parameter = work.pages->View(call.parameters);
        context->CSSetShaderResources(IniParameterRegister, 1, &parameter);
        const bool outputChanged = work.outputs[call.slot].Get() != call.output;
        if (outputChanged) context->CSSetUnorderedAccessViews(call.slot, 1, &call.output, nullptr);
        {
            Dx11FrameTiming::Scope gpu(srmiTiming, context, meshFrame, Dx11FrameTiming::Work::Skinning, call.bytes);
            original(context, call.x, call.y, call.z);
        }
        if (outputChanged)
        {
            if (call.scratch)
            {
                ID3D11UnorderedAccessView* empty = nullptr;
                context->CSSetUnorderedAccessViews(call.slot, 1, &empty, nullptr);
                const D3D11_BOX written{0, 0, 0, call.bytes, 1, 1};
                Dx11FrameTiming::Scope gpu(srmiTiming, context, meshFrame, Dx11FrameTiming::Work::VertexCopy, call.bytes);
                context->CopySubresourceRegion(call.destination.Get(), 0, 0, 0, 0, call.scratch->buffer.Get(), 0, &written);
            }
            auto* previous = work.outputs[call.slot].Get();
            context->CSSetUnorderedAccessViews(call.slot, 1, &previous, nullptr);
        }
    }
    std::array<ID3D11ShaderResourceView*, DispatchPacket::PoseInputCount> restored{};
    for (UINT index = 0; index < restored.size(); ++index)
        restored[index] = work.inputs[DispatchPacket::PoseInputSlot + index].Get();
    context->CSSetShaderResources(DispatchPacket::PoseInputSlot, UINT(restored.size()), restored.data());
    auto* parameter = work.inputs[IniParameterRegister].Get(); context->CSSetShaderResources(IniParameterRegister, 1, &parameter);
    context->CSSetShader(work.original.Get(), nullptr, 0);
    flight->state = PacketState::Unsealed;
    if (FAILED(capture->device->GetDeviceRemovedReason()) || captureRouting.Lost(capture->generation, capture->routeSlot) ||
        captureRouting.ResourceGapEpoch(capture->routeSlot) != gap || root.loaded != contractRevision.load(std::memory_order_acquire))
    {
        Quarantine("Quarantine: native Dispatch submission lost its device or capture owner"); return true;
    }
    for (const auto& call : work.calls) if (call.target)
    {
        InvalidateReadWrite(*capture, *call.target);
        call.target->PublishDispatchWrite(generation, meshFrame, call.bytes, call.stride, bool(call.isolated), call.meshInputs);
        const bool newIsolated = call.isolated && call.target->dispatchStream != call.isolated;
        if (call.isolated) call.target->dispatchStream = call.isolated;
        if (newIsolated || !call.target->dispatchSampled)
        {
            call.target->dispatchSampled = true;
            LOG_INFO("MI Dispatch wrote vertex range: pid={} capture={} session={} frame={} cs={:016X} object={} revision={} slot={} stride={} bytes={} nativeBytes={} isolated={}",
                GetCurrentProcessId(), capture->generation, generation, meshFrame, owner->identity.hash, call.target->readObject,
                call.target->gpuRevision, call.slot, call.stride, call.bytes, call.target->bufferDesc.ByteWidth, bool(call.isolated));
        }
    }
    dispatchFailure = nullptr;
    commands->Accept();
    return true;
}
}
static void ReportTextureGap(CaptureRoute event, GameResource& game, ID3D11DeviceContext* context,
                             const char* operation, UINT subresource, UINT mapType, CaptureLoss reason,
                             const char* detail) noexcept
{
    if (!captureRouting.Current(event)) return;
    const bool first = game.firstCoverageGap.Record({reason, ResourceEventOp::TextureEvent});
    game.streamTextureValid.store(false, std::memory_order_release);
    captureRouting.Lose(event, reason);
    if (first)
        LOG_WARN("MI sampled texture coverage lost: pid={} capture={} object={} context={:X} expectedContext={:X} thread={} operation={} subresource={} mapType={} reason={} detail={}",
            GetCurrentProcessId(), event.generation, game.readObject, Pointer(context), event.context, GetCurrentThreadId(),
            operation, subresource, mapType, CaptureLossName(reason), detail);
}
static bool TextureEventOwner(CaptureRoute event, GameResource& game, ID3D11DeviceContext* context,
                              const char* operation, UINT subresource, UINT mapType, CaptureLoss reason) noexcept
{
    if (!captureRouting.Current(event) || captureRouting.Lost(event) || game.CoverageUnknown()) return false;
    if (captureRouting.ImmediateOwner(event, Pointer(context), GetCurrentThreadId())) return true;
    ReportTextureGap(event, game, context, operation, subresource, mapType, reason, "wrong-owner");
    return false;
}
static bool OwnsDynamicMap(CaptureRoute event, ID3D11DeviceContext* context, UINT sub) noexcept
{
    if (captureRouting.Lost(event) || !captureRouting.Current(event)) return false;
    if (!sub && captureRouting.ImmediateOwner(event, Pointer(context), GetCurrentThreadId())) return true;
    captureRouting.Lose(event, CaptureLoss::MapOwnership);
    return false;
}
// First binding can arrive long after the only DISCARD/upload. Start tracking
// pure, previously unseen dynamic CBs at the real map boundary, before the
// buffer can reach any replacement draw. This creates no CPU image or hash.
static CaptureRoute AdoptDynamicConstantMap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub,
                                           D3D11_MAP type, std::shared_ptr<GameResource>& owner) noexcept
{
    if (!resource || !context || sub || type != D3D11_MAP_WRITE_DISCARD || !Enabled() ||
        !mapCaptureLive.load(std::memory_order_acquire)) return {};
    const auto route = captureRouting.Context(Pointer(context));
    if (!route || captureRouting.Lost(route) || !captureRouting.ImmediateOwner(route, Pointer(context), GetCurrentThreadId())) return {};
    D3D11_RESOURCE_DIMENSION dimension{};
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER) return {};
    D3D11_BUFFER_DESC desc{};
    static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
    if (desc.Usage != D3D11_USAGE_DYNAMIC || !PureConstantBuffer(desc)) return {};
    ComPtr<ID3D11Device> device;
    resource->GetDevice(&device);
    if (Pointer(device.Get()) != route.device) return {};
    try
    {
        auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
        if (!lock.owns_lock()) return {};
        const auto capture = Captured(s, route);
        if (!capture || !capture->coverage || !capture->creations || capture->opaque || capture->exhausted) return {};
        if (auto existing = FindGameTag<GameResource>(resource, ResourceTag))
        {
            if (existing->readGeneration != route.generation || !existing->dynamicConstant) return {};
            owner = std::move(existing);
            return route;
        }
        auto adopted = std::make_shared<GameResource>();
        adopted->buffer = adopted->vertexReadOnly = adopted->boundConstant = adopted->dynamicConstant = true;
        adopted->bufferDesc = desc;
        adopted->readGeneration = route.generation;
        adopted->readObject = Ids();
        if (!AttachGameTag(resource, ResourceTag, adopted)) return {};
        owner = std::move(adopted);
        return route;
    }
    catch (...) { return {}; }
}
std::uint64_t VertexMapStarting(ID3D11DeviceContext* context, ID3D11Resource* resource,
                               UINT sub, D3D11_MAP type) noexcept
{
    std::shared_ptr<GameResource> game;
    auto event = ResourceEvent(context, resource, &game);
    if (!event) event = AdoptDynamicConstantMap(context, resource, sub, type, game);
    if (!event) return 0;
    if (game->textureEvents.Enabled())
    {
        if (!captureRouting.Current(event) || captureRouting.Lost(event) || game->CoverageUnknown()) return 0;
        if (!textureRouteMaps[event.slot].BeginMap(event.generation) || !game->textureEvents.BeginMap() ||
            !game->charge.budget->textureEpoch.Advance())
        {
            ReportTextureGap(event, *game, context, "map-start", sub, type, CaptureLoss::MapOwnership, "map-reservation");
            return 0;
        }
        return event.generation;
    }
    if (game->UsesDynamicMap())
    {
        if (!OwnsDynamicMap(event, context, sub) || game->CoverageUnknown()) return 0;
        if (!game->dynamicMap.Begin()) { captureRouting.Lose(event, CaptureLoss::MapOwnership); return 0; }
        // UsesDynamicMap() is D3D11_USAGE_DYNAMIC only and cannot mutate APMI DEFAULT/IMMUTABLE inputs or private palettes.
        if (captureRouting.BoundImmediateThread(event) == GetCurrentThreadId())
            captureRouting.NoteConstantOnlyGap(event, CaptureLoss::MapContention);
        else captureRouting.NoteResourceGap(event, CaptureLoss::MapContention);
        if (game->constant)
        {
            auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
            if (lock.owns_lock() && Captured(s, event))
            {
                auto& cb = *game->constant;
                cb.Revoke();
                cb.mapSequence = game->dynamicMap.Sequence();
                cb.mapRevision = cb.revision;
                cb.mapContract = contractRevision.load(std::memory_order_acquire);
                cb.mapThread = GetCurrentThreadId();
            }
        }
        return event.generation;
    }
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) { MissedResourceEvent(event, *game, context, CaptureLoss::MapContention, CaptureLoss::MapOwnership, ResourceEventOp::MapStart); return 0; }
    const auto captured = Captured(s, event); if (!captured) return 0;
    if (!game || game->CoverageUnknown()) return 0;
    if (type != D3D11_MAP_READ) InvalidateReadWrite(*captured, *game);
    if (!game->vertexReadOnly && !game->gpuBuffer && !game->capturedInput) return 0;
    if (context != captured->context.Get() || (s.active && GetCurrentThreadId() != s.active->thread) || sub || game->mapped)
    { captureRouting.Lose(event, CaptureLoss::MapOwnership); return 0; }
    // Latch BEFORE the real API, including its pending interval. Success stays
    // mapped through all CPU writes until the real Unmap returns.
    if (game->constant)
    {
        auto& cb = *game->constant; cb.mapRevision = cb.revision;
        cb.mapContract = contractRevision.load(std::memory_order_acquire); cb.mapThread = GetCurrentThreadId();
    }
    game->mapped = true;
    return game->readGeneration;
}
void VertexMapFailed(ID3D11DeviceContext* context, ID3D11Resource* resource,
                     UINT sub, std::uint64_t generation) noexcept
{
    std::shared_ptr<GameResource> game;
    const auto event = ResourceEvent(context, resource, &game);
    if (!event || event.generation != generation) return;
    if (game->textureEvents.Enabled())
    {
        if (!captureRouting.Current(event) || captureRouting.Lost(event) || game->CoverageUnknown()) return;
        if (!game->textureEvents.MapReturned(sub, TextureEvents::MapResult::Failed) ||
            !textureRouteMaps[event.slot].EndMap(event.generation))
            ReportTextureGap(event, *game, context, "map-failed", sub, 0, CaptureLoss::MapOwnership, "missing-reservation");
        return;
    }
    if (game->UsesDynamicMap())
    {
        if (OwnsDynamicMap(event, context, sub) && !game->dynamicMap.Finish(false))
            captureRouting.Lose(event, CaptureLoss::MapOwnership);
        return;
    }
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) { MissedResourceEvent(event, *game, context, CaptureLoss::MapContention, CaptureLoss::MapOwnership, ResourceEventOp::MapFailed); return; }
    const auto captured = Captured(s, event); if (!captured) return;
    if (captured->generation != generation) return;
    if (!game || game->CoverageUnknown() || (!game->vertexReadOnly && !game->gpuBuffer && !game->capturedInput)) return;
    if (context != captured->context.Get() || (s.active && GetCurrentThreadId() != s.active->thread) || sub || !game->mapped)
    { captureRouting.Lose(event, CaptureLoss::MapOwnership); return; }
    game->mapped = false;
    if (game->constant) game->constant->Revoke(); // failure never revives the old image
}
void VertexUnmapped(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub) noexcept
{
    std::shared_ptr<GameResource> game;
    const auto event = ResourceEvent(context, resource, &game);
    if (!event) return;
    if (game->textureEvents.Enabled())
    {
        if (!TextureEventOwner(event, *game, context, "unmap", sub, 0, CaptureLoss::MapOwnership)) return;
        if (!game->textureEvents.Unmapped(sub) || !textureRouteMaps[event.slot].EndMap(event.generation))
            ReportTextureGap(event, *game, context, "unmap", sub, 0, CaptureLoss::MapOwnership, "missing-map-or-mip");
        return;
    }
    if (game->UsesDynamicMap())
    {
        if (OwnsDynamicMap(event, context, sub) &&
            !game->dynamicMap.Finish(true) && game->dynamicMap.Readable())
            captureRouting.Lose(event, CaptureLoss::MapOwnership);
        return;
    }
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) { MissedResourceEvent(event, *game, context, CaptureLoss::MapContention, CaptureLoss::MapOwnership, ResourceEventOp::Unmap); return; }
    const auto captured = Captured(s, event); if (!captured) return;
    if (!game || game->CoverageUnknown()) return;
    // CpuContentSubmission::Unmap has independently revoked/frozen this CB;
    // do not revoke its exact pending return receipt a second time.
    InvalidateReadWrite(*captured, *game, false);
    if (!game->vertexReadOnly && !game->gpuBuffer && !game->capturedInput) return;
    if (context != captured->context.Get() || (s.active && GetCurrentThreadId() != s.active->thread) || sub || !game->mapped)
    { captureRouting.Lose(event, CaptureLoss::MapOwnership); return; }
    game->mapped = false;
    if (game->constant)
    { auto& cb = *game->constant; cb.mapRevision = cb.mapContract = 0; cb.mapThread = 0; }
}
static void ObserveWrite(ID3D11DeviceContext* context, ID3D11Resource* resource, bool indexUavOnly,
                         ResourceEventOp operation = ResourceEventOp::ResourceWrite,
                         std::int16_t uavSlot = -1, std::uint64_t shaderHash = 0) noexcept
{
    std::shared_ptr<GameResource> owner;
    const auto event = ResourceEvent(context, resource, &owner);
    if (!event) return;
    if (indexUavOnly && (!owner->capturedInput || !owner->buffer ||
        !IsObservedIndexUav(owner->bufferDesc))) return;
    if (owner->apmiSource.revision.Read())
    {
        if (!captureRouting.Current(event) || captureRouting.Lost(event)) return;
        const auto ownerThread = captureRouting.BoundImmediateThread(event);
        if (event.context != Pointer(context) || (ownerThread && ownerThread != GetCurrentThreadId()))
            captureRouting.Lose(event, CaptureLoss::WriteOwnership);
        else if (!ownerThread)
        {
            if (owner->firstCoverageGap.Record({CaptureLoss::WriteOwnership, operation, uavSlot}))
            {
                captureRouting.NoteResourceGap(event, CaptureLoss::WriteOwnership);
                if (!owner->charge.budget->apmiSourceEpoch.Advance()) captureRouting.Lose(event, CaptureLoss::WriteOwnership);
            }
        }
        else if (!owner->CoverageUnknown() && !owner->apmiSource.Record(owner->charge.budget->apmiSourceEpoch))
            captureRouting.Lose(event, CaptureLoss::WriteOwnership);
        return;
    }
    if (owner->textureEvents.Enabled())
    {
        if (!TextureEventOwner(event, *owner, context, "write", UINT(-1), 0, CaptureLoss::WriteOwnership)) return;
        owner->streamTextureValid.store(false, std::memory_order_release);
        if (!owner->textureEvents.Written() || !owner->charge.budget->textureEpoch.Advance())
            ReportTextureGap(event, *owner, context, "write", UINT(-1), 0, CaptureLoss::WriteOwnership, "revision-exhausted");
        return;
    }
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock())
    {
        MissedResourceEvent(event, *owner, context, CaptureLoss::WriteContention, CaptureLoss::WriteOwnership, operation, uavSlot, shaderHash);
        return;
    }
    const auto captured = Captured(s, event); if (!captured) return;
    if (!owner->CoverageUnknown())
    {
        if ((owner->vertexReadOnly || owner->gpuBuffer || owner->capturedInput || owner->streamTextureValid.load(std::memory_order_acquire)) && (context != captured->context.Get() ||
            (s.active && GetCurrentThreadId() != s.active->thread)))
        { captureRouting.Lose(event, CaptureLoss::WriteOwnership); return; }
        if (!indexUavOnly || owner->record.Snapshot().contentKnown)
            InvalidateReadWrite(*captured, *owner);
    }
}
void Written(ID3D11DeviceContext* context, ID3D11Resource* resource) noexcept
{
    ObserveWrite(context, resource, false);
}
static void ObserveViewWrite(ID3D11DeviceContext* context, ID3D11View* view, ResourceEventOp operation,
                             std::int16_t uavSlot = -1, std::uint64_t shaderHash = 0) noexcept
{
    if (!CaptureEnabled() || !view) return;
    ComPtr<ID3D11Resource> resource; view->GetResource(&resource);
    ObserveWrite(context, resource.Get(), false, operation, uavSlot, shaderHash);
}
void DispatchWrites(ID3D11DeviceContext* context, std::uint64_t checkedSession) noexcept
{
    if (!dispatchCaptureLive.load(std::memory_order_relaxed)) return;
    const auto route = ContextEvent(context);
    if (!route) return;
    if (route.context != Pointer(context)) { captureRouting.Lose(route, CaptureLoss::WriteOwnership); return; }
    HookCpuTiming::Scope timing(HookCpuTiming::Stage::MiDispatchWrites);
    ComPtr<ID3D11ComputeShader> shader;
    context->CSGetShader(&shader, nullptr, nullptr);
    if (!shader) return;
    const auto owner = FindGameShader(shader.Get(), route.generation);
    const auto shaderHash = owner ? owner->identity.hash : 0;
    if (const auto miss = captureRouting.UncheckedDispatch(route, shaderHash, checkedSession); miss.potential)
    {
        if (!captureRouting.ImmediateOwner(route, Pointer(context), GetCurrentThreadId())) captureRouting.Lose(route, CaptureLoss::WriteOwnership);
        if (miss.first) try { LOG_INFO("APMI producer continuity lost: pid={} capture={} cs={:016X} tracked={} checkedSession={} dispatchGap={}",
            GetCurrentProcessId(), route.generation, shaderHash, bool(owner), checkedSession, captureRouting.ApmiDispatchEpoch(route.slot)); } catch (...) {}
    }
    auto slots = owner ? owner->computeOutputs : UINT64_MAX;
    constexpr auto standardSlots = (std::uint64_t{1} << D3D11_PS_CS_UAV_REGISTER_COUNT) - 1;
    if (slots & ~standardSlots)
    {
        ComPtr<ID3D11Device> device;
        context->GetDevice(&device);
        if (!device || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_1) slots &= standardSlots;
    }
    DispatchWriteSet writes;
    while (slots)
    {
        const auto first = static_cast<UINT>(std::countr_zero(slots));
        const auto count = static_cast<UINT>(std::countr_one(slots >> first));
        const UINT end = first + count;
        slots = end == D3D11_1_UAV_SLOT_COUNT ? 0 : (slots & (UINT64_MAX << end));
        // Read each contiguous range once and revoke exactly the declared writers.
        ID3D11UnorderedAccessView* outputs[D3D11_1_UAV_SLOT_COUNT]{};
        context->CSGetUnorderedAccessViews(first, count, outputs);
        for (UINT slot = 0; slot < count; ++slot)
        {
            ComPtr<ID3D11UnorderedAccessView> output;
            output.Attach(outputs[slot]);
            if (!output) continue;
            ComPtr<ID3D11Resource> resource;
            output->GetResource(&resource);
            if (writes.First(resource.Get())) ObserveWrite(context, resource.Get(), false, ResourceEventOp::DispatchUav,
                static_cast<std::int16_t>(first + slot), owner ? owner->identity.hash : 0);
        }
    }
}
// Constant-buffer factories are allocation-free after resource creation. The existing hook
// calls Written before Update/Copy, revoking the old source regardless of whether
// a new legal CPU image can be frozen. Void D3D writes have no success HRESULT:
// publication additionally requires this supported legal descriptor/range and
// the exact unchanged API return, owner, revision and configuration epoch.
// These are optional CPU witnesses, not write coverage. If their lock is busy,
// the preceding write/Map has already revoked the old image (or lost actual
// coverage). An interrupted receipt must remain unreadable until a new write.
bool CpuContentSubmission::HasPendingMaps() noexcept { return constantMapCount.load(std::memory_order_acquire) != 0; }
static bool ConstantUnconditional(ID3D11DeviceContext* context) noexcept
{
    ComPtr<ID3D11Predicate> predicate; BOOL expected = FALSE;
    context->GetPredication(&predicate, &expected);
    return !predicate; // a returned conditional command is not proof of a write
}
struct VertexRefreshReceipt
{
    IdentityRecord refreshed;
    std::shared_ptr<Session> session;
    NativePresentSourcePtr source;
    ComPtr<ID3D11Resource> resource;
    std::uint64_t frame = 0, resourceGap = 0;
};
static bool RefreshSameCreationBytes(IdentityRecord& record, const ResourceIdentity& before, const void* data) noexcept
{
    __try
    {
        if (!record.RefreshCpu(before.contentGeneration, {data, before.buffer.ByteWidth, 0})) return false;
        const auto refreshed = record.Snapshot();
        return ResourceCrc32c(refreshed.dataHash, &refreshed.buffer, sizeof(refreshed.buffer)) == before.creationHash;
    }
    __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
CpuContentSubmission CpuContentSubmission::Update(ID3D11DeviceContext* context, ID3D11Resource* resource,
    UINT sub, const D3D11_BOX* box, const void* data, UINT flags) noexcept
{
    CpuContentSubmission out;
    std::shared_ptr<GameResource> game;
    const auto event = ResourceEvent(context, resource, &game);
    if (!event || game->textureEvents.Enabled()) return out;
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) return out;
    const auto captured = Captured(s, event); if (!captured) return out;
    const auto capture = captured;
    if (!game) return out;
    if (!game->constant)
    {
        const auto& desc = game->bufferDesc;
        if (sub || box || flags || !data || !game->buffer || !game->capturedInput || game->Unavailable() ||
            desc.Usage != D3D11_USAGE_DEFAULT || desc.BindFlags != D3D11_BIND_VERTEX_BUFFER ||
            desc.CPUAccessFlags || desc.MiscFlags || desc.StructureByteStride || !desc.ByteWidth ||
            desc.ByteWidth > VertexRefreshByteLimit || CurrentGame() != Game::Genshin ||
            !captureRouting.ImmediateOwner(event, Pointer(context), GetCurrentThreadId()) || captureRouting.Lost(event) ||
            !s.captureConfirmed || s.resizingPresentSource || !capture->coverage || !capture->creations ||
            capture->opaque || capture->exhausted) return out;
        const auto active = s.active;
        const auto contract = contractRevision.load(std::memory_order_acquire);
        if (!active || active->capture != capture || active->thread != GetCurrentThreadId() ||
            !active->accepting || active->quarantined || !active->packageSelection ||
            !active->meshFrame || active->meshPresentOpen || !contract || s.loaded != contract) return out;
        const auto before = game->record.Snapshot();
        if (before.knowledge != Knowledge::Known || before.origin != ResourceOrigin::Game || before.kind != IdentityKind::Buffer ||
            before.object != game->readObject || before.deviceGeneration != capture->generation || !before.creationHashKnown ||
            before.contentKnown || before.contentGeneration >= UINT64_MAX - 1 || before.buffer.ByteWidth != desc.ByteWidth) return out;
        const auto [rules, size] = active->plan->Candidates(before.creationHash, false);
        bool selected = false;
        for (std::size_t index = 0; index < size; ++index)
            if ((active->selectionPrograms[rules[index].program] & SelectPackageCheck) && rules[index].MatchesDraw(false, 0, 0, std::nullopt))
            { selected = true; break; }
        if (!selected) return out;
        const auto source = active->meshSource.lock();
        if (!source || !source->live.load(std::memory_order_acquire) || source->context.Get() != context ||
            source->device.Get() != capture->device.Get() || s.presentSources.Acquire(source->chain.Get()) != source ||
            !active->MeshExecutionReady()) return out;
        const auto frame = active->meshFrame;
        if (active->vertexRefreshFrame != frame)
        { active->vertexRefreshFrame = frame; active->vertexRefreshBytes = 0; active->vertexRefreshCount = 0; }
        if (active->vertexRefreshCount >= VertexRefreshFrameLimit || desc.ByteWidth > VertexRefreshFrameBytes - active->vertexRefreshBytes)
            return out;
        ++active->vertexRefreshCount;
        active->vertexRefreshBytes += desc.ByteWidth;
        auto refreshed = game->record;
        const auto gap = captureRouting.ResourceGapEpoch(event.slot);
        lock.unlock();
        if (!ConstantUnconditional(context) || !RefreshSameCreationBytes(refreshed, before, data)) return out;
        try
        {
            out.source_ = std::make_shared<VertexRefreshReceipt>(VertexRefreshReceipt{
                refreshed, active, source, ComPtr<ID3D11Resource>{resource}, frame, gap});
        }
        catch (...) { return out; }
        out.capture_ = capture; out.resource_ = game;
        out.revision_ = before.contentGeneration; out.contract_ = contract; out.thread_ = GetCurrentThreadId();
        return out;
    }
    auto& cb = *game->constant;
    if (sub || box || flags || !data || context != capture->context.Get() ||
        (s.active && GetCurrentThreadId() != s.active->thread) || game->Unavailable() || !game->CpuWitnessCurrent() ||
        cb.pending || cb.revision == UINT64_MAX ||
        game->bufferDesc.Usage != D3D11_USAGE_DEFAULT || !capture->coverage ||
        captureRouting.Lost(event)) return out;
    if (!ConstantUnconditional(context) || !CopyConstantCpu(cb.Staging(), data, game->bufferDesc.ByteWidth)) return out;
    cb.pending = true; out.capture_ = capture; out.resource_ = game; out.revision_ = cb.revision;
    out.contract_ = contractRevision.load(std::memory_order_acquire); out.thread_ = GetCurrentThreadId();
    out.end_ = game->bufferDesc.ByteWidth; return out;
}
CpuContentSubmission CpuContentSubmission::Copy(ID3D11DeviceContext* context, ID3D11Resource* destination,
    ID3D11Resource* source, UINT sub, UINT x, UINT y, UINT z, UINT sourceSub, const D3D11_BOX* box,
    UINT flags, bool whole) noexcept
{
    CpuContentSubmission out;
    if (!source || source == destination) return out;
    std::shared_ptr<GameResource> target;
    const auto event = ResourceEvent(context, destination, &target); if (!event || target->textureEvents.Enabled()) return out;
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) return out;
    const auto captured = Captured(s, event); if (!captured) return out;
    const auto capture = captured;
    const auto from = FindGameResource(source, capture->generation);
    if (!target || !from || !target->constant || !from->constant) return out;
    auto& cb = *target->constant; const auto& input = *from->constant;
    const auto width = target->bufferDesc.ByteWidth;
    // Constant-buffer copies are whole-subresource only. No GPU readback or
    // inferred source data; a partial known source range remains partial.
    const bool fullBox = !box || (!box->left && box->right == width && !box->top && box->bottom == 1 && !box->front && box->back == 1);
    if (sub || sourceSub || x || y || z || flags || (!whole && !fullBox) || width != from->bufferDesc.ByteWidth ||
        context != capture->context.Get() || (s.active && GetCurrentThreadId() != s.active->thread) ||
        target->Unavailable() || from->Unavailable() || !target->CpuWitnessCurrent() || !from->CpuWitnessCurrent() ||
        cb.pending || input.pending || cb.revision == UINT64_MAX ||
        target->bufferDesc.Usage != D3D11_USAGE_DEFAULT || !input.published || input.published != input.revision ||
        input.revision == UINT64_MAX || input.begin >= input.end || input.end > width ||
        input.context != context || input.generation != capture->generation ||
        !capture->coverage || captureRouting.Lost(event)) return out;
    if (!ConstantUnconditional(context) || !CopyConstantCpu(cb.Staging() + input.begin,
        reinterpret_cast<const std::uint8_t*>(input.bytes.data()) + input.begin, input.end - input.begin)) return out;
    cb.pending = true; out.capture_ = capture; out.resource_ = target; out.revision_ = cb.revision;
    out.contract_ = contractRevision.load(std::memory_order_acquire); out.thread_ = GetCurrentThreadId();
    out.begin_ = input.begin; out.end_ = input.end; out.source_ = from; out.sourceRevision_ = input.revision; return out;
}
void ConstantMapped(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub, D3D11_MAP type, UINT flags,
    D3D11_MAPPED_SUBRESOURCE* mapped, HRESULT result, std::uint64_t generation, bool knownCpuShadow) noexcept
{
    if (!generation || FAILED(result)) return;
    std::shared_ptr<GameResource> game;
    const auto event = ResourceEvent(context, resource, &game);
    if (!event || event.generation != generation) return;
    if (game->textureEvents.Enabled())
    {
        if (!TextureEventOwner(event, *game, context, "map-succeeded", sub, type, CaptureLoss::MapOwnership)) return;
        if (type != D3D11_MAP_READ) game->streamTextureValid.store(false, std::memory_order_release);
        if (!game->textureEvents.MapReturned(sub, type == D3D11_MAP_READ ?
            TextureEvents::MapResult::Read : TextureEvents::MapResult::Write))
            ReportTextureGap(event, *game, context, "map-succeeded", sub, type, CaptureLoss::MapOwnership, "map-pair-or-mip");
        return;
    }
    if (!mapped || !mapped->pData) return;
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    const auto captured = Captured(s, event); if (!captured) return;
    const auto capture = captured;
    if (!capture || generation != capture->generation) return;
    if (!game || !game->constant) return;
    auto& cb = *game->constant;
    // NO_OVERWRITE/WRITE with unknown changed bytes is deliberately invalid.
    // Never read write-combined driver RAM or pretend it is a current image.
    if (context != capture->context.Get() || (s.active && GetCurrentThreadId() != s.active->thread) || sub ||
        (flags & ~D3D11_MAP_FLAG_DO_NOT_WAIT) || type != D3D11_MAP_WRITE_DISCARD ||
        game->bufferDesc.Usage != D3D11_USAGE_DYNAMIC || game->bufferDesc.CPUAccessFlags != D3D11_CPU_ACCESS_WRITE ||
        game->CoverageUnknown() || !game->Mapped() || !game->CpuWitnessCurrent() || cb.pending || cb.revision == UINT64_MAX || cb.mapRevision != cb.revision ||
        cb.mapThread != GetCurrentThreadId() || cb.mapContract != contractRevision.load(std::memory_order_acquire) ||
        captureRouting.Lost(event)) return;
    auto& maps = ConstantMapStore(); std::lock_guard mapLock(maps.mutex);
    ConstantMap* free = nullptr;
    for (auto& map : maps.slots)
    {
        if (map.resource == game) return;
        if (!map.resource && !free) free = &map;
    }
    if (!free) return; // leaves the real API pointer untouched, source invalid
    ConstantMap map; map.capture = capture; map.resource = game; map.mappedResource = resource; map.context = context;
    map.driver = mapped->pData; map.revision = cb.revision;
    map.contract = cb.mapContract; map.thread = cb.mapThread;
    map.writeback = !knownCpuShadow;
    if (map.writeback)
    {
        // DISCARD defines no old contents. These bytes are actually written to
        // the real allocation on Unmap; zero is never a missing-store fallback.
        std::memset(cb.Staging(), 0, game->bufferDesc.ByteWidth);
        map.cpu = cb.Staging();
    }
    else map.cpu = mapped->pData; // borrowed only until the existing owner Unmap
    *free = std::move(map); cb.pending = true; constantMapCount.fetch_add(1, std::memory_order_release);
    if (free->writeback) mapped->pData = cb.Staging();
}
static void UnmapWithoutCpuWitness(ID3D11DeviceContext* context, ID3D11Resource* resource) noexcept
{
    std::shared_ptr<GameResource> game;
    const auto event = ResourceEvent(context, resource, &game);
    // The dynamic buffer's pre-Map sequence already revoked the reader. Keep
    // the GPU interval latched until VertexUnmapped sees the actual return.
    if (event && !game->UsesDynamicMap() && !game->textureEvents.Enabled()) Written(context, resource);
}
CpuContentSubmission CpuContentSubmission::Unmap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub, bool observe) noexcept
{
    CpuContentSubmission out;
    if (!constantMapCount.load(std::memory_order_acquire))
    { if (observe) UnmapWithoutCpuWitness(context, resource); return out; }
    auto& maps = ConstantMapStore(); ConstantMap map;
    if (constantMapCount.load(std::memory_order_acquire))
    {
        std::lock_guard mapLock(maps.mutex);
        for (auto& candidate : maps.slots)
            if (!sub && candidate.mappedResource.Get() == resource && candidate.context.Get() == context)
            { map = std::move(candidate); candidate = {}; constantMapCount.fetch_sub(1, std::memory_order_release); break; }
    }
    if (!map.resource) { if (observe) UnmapWithoutCpuWitness(context, resource); return out; }
    out.unmappedResource_ = std::move(map.mappedResource);
    auto& cb = *map.resource->constant; const auto width = map.resource->bufferDesc.ByteWidth;
    // Mandatory before any metadata lock/check, including wrong-thread/off/loss.
    // Existing shadow owns its own unchanged writeback; we only freeze its bytes.
    if (map.writeback) std::memcpy(map.driver, cb.Staging(), width);
    const bool frozen = map.writeback || CopyConstantCpu(cb.Staging(), map.cpu, width);
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) return out; // writeback completed; the CPU image stays pending/unknown
    const auto capture = map.capture.lock();
    if (!Enabled() || !capture || Captured(s, RouteOf(*capture)) != capture || !frozen || map.thread != GetCurrentThreadId() ||
        map.contract != contractRevision.load(std::memory_order_acquire) || cb.revision != map.revision || !cb.pending ||
        !map.resource->Mapped() || !map.resource->CpuWitnessCurrent() || cb.mapRevision != map.revision ||
        captureRouting.Lost(RouteOf(*capture))) { cb.Revoke(); return out; }
    out.capture_ = capture; out.resource_ = std::move(map.resource);
    out.revision_ = map.revision; out.contract_ = map.contract; out.thread_ = map.thread; out.end_ = width;
    return out;
}
void CpuContentSubmission::Returned() noexcept
{
    const auto game = std::static_pointer_cast<GameResource>(std::move(resource_));
    const auto capture = std::static_pointer_cast<Capture>(std::move(capture_));
    if (!game || !capture) return;
    if (!game->constant)
    {
        const auto receipt = std::static_pointer_cast<VertexRefreshReceipt>(std::move(source_));
        if (!receipt || thread_ != GetCurrentThreadId() || FAILED(capture->device->GetDeviceRemovedReason())) return;
        auto& state = Store(); std::unique_lock lock(state.ownerMutex, std::try_to_lock);
        if (!lock.owns_lock()) return;
        const auto route = RouteOf(*capture);
        const auto& session = receipt->session;
        if (!Enabled() || Captured(state, route) != capture || state.active != session || !state.captureConfirmed || state.resizingPresentSource ||
            !capture->coverage || !capture->creations || capture->opaque || capture->exhausted || captureRouting.Lost(route) ||
            !captureRouting.ImmediateOwner(route, Pointer(capture->context.Get()), thread_) ||
            captureRouting.ResourceGapEpoch(route.slot) != receipt->resourceGap ||
            state.loaded != contract_ || contractRevision.load(std::memory_order_acquire) != contract_ ||
            !session->accepting || session->quarantined || session->meshPresentOpen || session->meshFrame != receipt->frame ||
            session->meshSource.lock() != receipt->source || !receipt->source->live.load(std::memory_order_acquire) ||
            state.presentSources.Acquire(receipt->source->chain.Get()) != receipt->source ||
            !session->MeshExecutionReady() ||
            game->Unavailable() || FindGameResource(receipt->resource.Get(), capture->generation) != game) return;
        const auto current = game->record.Snapshot();
        if (current.contentKnown || current.contentGeneration != revision_ || current.creationHash != receipt->refreshed.Snapshot().creationHash) return;
        game->record = receipt->refreshed;
        return;
    }
    const auto source = std::static_pointer_cast<GameResource>(std::move(source_));
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) return; // only this receipt could publish; next write revokes it
    auto& cb = *game->constant;
    if (cb.revision != revision_) return; // newer exact writer owns its own latch
    if (source && (source->Unavailable() || !source->CpuWitnessCurrent() || source->constant->pending ||
        source->constant->revision != sourceRevision_ || source->constant->published != sourceRevision_))
    { cb.Revoke(); return; }
    // Provisional captures observe real writes before their first Present;
    // a cleared/replaced route must still reject its retained old receipt.
    if (!Enabled() || Captured(s, RouteOf(*capture)) != capture || contract_ != contractRevision.load(std::memory_order_acquire) ||
        thread_ != GetCurrentThreadId() || game->Unavailable() || !game->CpuWitnessCurrent() || !cb.pending || !capture->coverage ||
        capture->exhausted || capture->opaque || captureRouting.Lost(RouteOf(*capture)) ||
        begin_ >= end_ || end_ > game->bufferDesc.ByteWidth)
    { cb.Revoke(); return; }
    std::memcpy(cb.Data() + begin_, cb.Staging() + begin_, end_ - begin_);
    cb.begin = begin_; cb.end = end_; cb.published = cb.revision; cb.pending = false;
    cb.context = capture->context.Get(); cb.generation = capture->generation;
}
bool RasterReturnScope::Arm(ID3D11DeviceContext* context, std::uint64_t ticket) noexcept
{
    if (context_ != context || ticket_ || !ticket) return false;
    const auto route = captureRouting.Read();
    if (!route || route.context != Pointer(context)) return false;
    ticket_ = Store().observedRaster.Arm(ticket);
    return ticket_ != 0;
}
RasterReturnScope::~RasterReturnScope() { if (ticket_) Complete(false); }
void RasterReturnScope::Returned() noexcept { if (ticket_) Complete(true); }
void RasterReturnScope::Complete(bool actual) noexcept
{
    const auto ticket = std::exchange(ticket_, 0);
    auto& s = Store();
    s.observedRaster.Publish(ticket, actual);
    std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (lock.owns_lock()) ConsumeRasterReturn(s);
}
void ViewWritten(ID3D11DeviceContext* context, ID3D11View* view) noexcept
{
    ObserveViewWrite(context, view, ResourceEventOp::ViewWrite);
}
void IndexUavBound(ID3D11DeviceContext* context, ID3D11UnorderedAccessView* view) noexcept
{
    if (!view) return;
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    ObserveWrite(context, resource.Get(), true, ResourceEventOp::IndexUavBind);
}
void OpaqueBoundary(ID3D11DeviceContext* context, CaptureLoss boundary) noexcept
{
    if (!CaptureEnabled()) return;
    // Same-device opaque/deferred work can write any captured resource. A
    // foreign device has a separate resource domain and cannot revoke this one.
    const auto event = ContextEvent(context);
    if (event) captureRouting.Lose(event, boundary);
}
static std::unique_lock<std::mutex> TryLockOwner(State& state) noexcept
{
    // Wait briefly so short overlay Observe() or background creation locks never drop
    // a render-thread APMI dispatch or raster frame, while capping at 2 ms to avoid stalls.
    std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (lock.owns_lock()) return lock;
    for (unsigned spin = 0; spin < 64; ++spin)
    {
        YieldProcessor();
        if (lock.try_lock()) return lock;
    }
    LARGE_INTEGER freq{}, now{};
    if (!QueryPerformanceFrequency(&freq) || !QueryPerformanceCounter(&now)) return lock;
    const auto deadline = now.QuadPart + (std::max)(LONGLONG{1}, freq.QuadPart / 500);
    while (QueryPerformanceCounter(&now) && now.QuadPart < deadline)
    {
        SwitchToThread();
        if (lock.try_lock()) return lock;
    }
    return lock;
}
bool TryDispatch(ID3D11DeviceContext* context, UINT x, UINT y, UINT z, Dx11OriginalDispatch original, std::uint64_t& checkedSession) noexcept
{
    checkedSession = 0;
    if (!Enabled() || !dispatchCaptureLive.load(std::memory_order_relaxed)) return false;
    const auto event = captureRouting.Read();
    if (!event || event.context != Pointer(context)) return false;
    auto& state = Store(); auto lock = TryLockOwner(state);
    if (!lock.owns_lock() || !captureRouting.Current(event)) return false;
    if (captureRouting.Lost(event)) { LostCoverage(state); return false; }
    ConsumeRasterReturn(state);
    if (!state.active || !state.capture || state.capture->opaque || state.capture->exhausted ||
        state.nativePresentTicket || state.observedRaster || state.active->thread != GetCurrentThreadId()) return false;
    try { return state.active->Dispatch(context, x, y, z, original, checkedSession); }
    catch (...) { return false; }
}
bool TryDrawIndexed(ID3D11DeviceContext* c, UINT count, UINT first, INT base, Dx11OriginalDrawIndexed original, RasterReturnScope* returned) noexcept
{
    if (!Enabled()) return false; // before Store, owner lock, metadata or getters
    const auto event = captureRouting.Read();
    if (!event || event.context != Pointer(c)) return false;
    auto& s = Store(); auto lock = TryLockOwner(s);
    if (!lock.owns_lock() || !captureRouting.Current(event)) return false;
    if (captureRouting.Lost()) { LostCoverage(s); return false; }
    if (!s.active || !s.capture || s.capture->opaque || s.capture->exhausted) return false;
    if (c == s.capture->context.Get() && GetCurrentThreadId() != s.active->thread)
    {
        // A different real raster issuer revokes the serial immediate-owner
        // assumption. Do not migrate a mutable interpreter between threads.
        captureRouting.Lose(event, CaptureLoss::RasterThread); LostCoverage(s); return false;
    }
    ConsumeRasterReturn(s);
    if (s.nativePresentTicket || s.observedRaster) return false; // preserve wrong-thread revocation
    return s.active->Raster(c, count, first, base, true, original, nullptr, false, 1, 0, nullptr, returned);
}
bool TryDrawIndexedInstanced(ID3D11DeviceContext* c, UINT count, UINT instances, UINT first, INT base,
                            UINT firstInstance, Dx11OriginalDrawIndexedInstanced original, RasterReturnScope* returned) noexcept
{
    if (!Enabled()) return false;
    const auto event = captureRouting.Read();
    if (!event || event.context != Pointer(c)) return false;
    auto& s = Store(); auto lock = TryLockOwner(s);
    if (!lock.owns_lock() || !captureRouting.Current(event)) return false;
    if (captureRouting.Lost()) { LostCoverage(s); return false; }
    if (!s.active || !s.capture || s.capture->opaque || s.capture->exhausted) return false;
    if (c == s.capture->context.Get() && GetCurrentThreadId() != s.active->thread)
    { captureRouting.Lose(event, CaptureLoss::RasterThread); LostCoverage(s); return false; }
    ConsumeRasterReturn(s);
    if (s.nativePresentTicket || s.observedRaster) return false;
    return s.active->Raster(c, count, first, base, true, nullptr, nullptr, true, instances, firstInstance, original, returned);
}
bool TryDrawInstancedStream(ID3D11DeviceContext* c, UINT count, UINT instances, UINT first, UINT firstInstance,
                            Dx11SubmitInstancedStream submit) noexcept
{
    if (!count || instances != 1 || firstInstance || !submit || !Enabled() ||
        !streamCaptureLive.load(std::memory_order_acquire) || CurrentGame() != Game::Genshin) return false;
    const auto event = captureRouting.Read();
    if (!event || event.context != Pointer(c)) return false;
    auto& s = Store(); auto lock = TryLockOwner(s);
    if (!lock.owns_lock() || !captureRouting.Current(event)) return false;
    if (captureRouting.Lost()) { LostCoverage(s); return false; }
    if (!s.active || !s.capture || s.capture->opaque || s.capture->exhausted || !s.active->packageSelection) return false;
    if (!s.capture->streamTargets[0]) return false;
    if (c == s.capture->context.Get() && GetCurrentThreadId() != s.active->thread)
    { captureRouting.Lose(event, CaptureLoss::RasterThread); LostCoverage(s); return false; }
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    c->IAGetPrimitiveTopology(&topology);
    if (topology != D3D11_PRIMITIVE_TOPOLOGY_POINTLIST) return false;
    ConsumeRasterReturn(s);
    if (s.nativePresentTicket || s.observedRaster) return false;
    return s.active->Raster(c, count, first, 0, false, nullptr, nullptr, true, instances, firstInstance, nullptr, nullptr, submit);
}
bool TryDraw(ID3D11DeviceContext* c, UINT count, UINT first, Dx11OriginalDraw original, RasterReturnScope* returned) noexcept
{
    if (!Enabled()) return false; // before Store, lock, getters or plan queries
    const auto event = captureRouting.Read();
    if (!event || event.context != Pointer(c)) return false;
    auto& s = Store(); auto lock = TryLockOwner(s);
    if (!lock.owns_lock() || !captureRouting.Current(event)) return false;
    if (captureRouting.Lost()) { LostCoverage(s); return false; }
    if (!s.active || !s.capture || s.capture->opaque || s.capture->exhausted) return false;
    if (c == s.capture->context.Get() && GetCurrentThreadId() != s.active->thread)
    {
        captureRouting.Lose(event, CaptureLoss::RasterThread); LostCoverage(s); return false;
    }
    ConsumeRasterReturn(s);
    if (s.nativePresentTicket || s.observedRaster) return false; // no concurrent interpreter mutation
    return s.active->Raster(c, count, first, 0, false, nullptr, original, false, 1, 0, nullptr, returned);
}
void Present(ID3D11Device* device, ID3D11DeviceContext* context, UINT width, UINT height,
             const NativePresentSourcePtr& nativeSource, HWND outputWindow) noexcept
{
    if (!NeedsPresent() && !mi::textures::NeedsBoundary()) return;
    const auto inputRoot = Enabled() ? FindInputRoot(outputWindow) : InputRoot{};
    CaptureRoute faultRoute;
    try
    {
        auto& s = Store(); std::unique_lock lock(s.ownerMutex);
        if (device && (!nativeSource || !nativeSource->live.load(std::memory_order_acquire) ||
            nativeSource->device.Get()!=device || nativeSource->context.Get()!=context)) {
            device=nullptr;context=nullptr; // revoked source may retire, never prepare semantics
        }
        // First retire all old plans, independent of current configuration and
        // even of the current Present's device. Each uses its retained original
        // device/context/fence, never a newly selected SR backend's queue.
        for (auto& old : s.retired) if (old)
        {
            old->ServicePackets();
            if (!old->HasPackets()) old.reset();
        }
        if (s.active) s.active->ServicePackets();
        // Any real Present may drain retained packets with their OWN context
        // and fence. Only the selected capture's Present may advance semantic
        // state, consume a reload revision or publish a new immutable plan.
        if (CaptureEnabled() && (!s.captureConfirmed || !s.capture || device != s.capture->device.Get() || context != s.capture->context.Get())) return;
        if (device) faultRoute = DeviceEvent(device);
        // Overlay preparation can reenter here after global PRE. Retirement is
        // still real, but plan/alias/variable preparation cannot cross its pair.
        if (captureRouting.Lost()) LostCoverage(s);
        ConsumeRasterReturn(s);
        if (s.nativePresentTicket || s.observedRaster) return;
        if (s.capture) s.capture->ReportStop();
        if (device) s.presentSources.ObserveInitialSize(nativeSource->chain.Get(), {width, height});
        Selection choice; std::uint64_t revision; bool want;
        {
            std::lock_guard request(s.requestMutex);
            revision = s.revision; want = Enabled() && s.selection.enabled;
            if (want && revision != s.attempted) choice = s.selection;
        }
        if (s.active && s.active->commands->CanInitialize())
        {
            if (device && nativeSource && GetCurrentThreadId() == s.active->thread)
                s.active->SetInputOwner(inputRoot, nativeSource);
            // Real snapshots remain with their current session until adoption.
            s.active->ConsumeInput();
            if (!s.active->SaveUserState(!want || (s.active->stateSaveBlocked && revision != s.attempted), revision)) return;
        }
        if (want)
        {
            if (revision != s.attempted && choice.enabled && s.captureConfirmed && s.capture &&
                device == s.capture->device.Get() && context == s.capture->context.Get())
                ApplySelection(s, choice, revision, nativeSource, inputRoot);
        }
        else
        {
            std::lock_guard request(s.requestMutex);
            if (s.revision == revision && !Enabled())
            {
                s.preparing.reset();
                Park(s);
                if (!s.active)
                {
                    const bool changed = s.loaded || s.attempted != revision;
                    s.loaded = 0; s.attempted = revision;
                    s.observation.hostRoot[0] = 0;
                    s.observation.hostNativeSettings = s.observation.hostSourceSettings = s.observation.hostInactiveSettings = 0;
                    if (changed) s.Message("Disabled; submitted packets continue authentic Present retirement");
                    // Retired sessions still own their capture and all submitted packets.
                    if (!mi::textures::Enabled())
                    {
                        mapCaptureLive.store(false, std::memory_order_release);
                        streamCaptureLive.store(false, std::memory_order_release);
                        captureRouting.Clear(); s.capture.reset(); s.candidates = {}; s.captureConfirmed = false;
                    }
                }
            }
        }
        if (s.active && Enabled() && nativeSource && nativeSource->live.load(std::memory_order_acquire) &&
            device == s.active->capture->device.Get() &&
            context == s.active->capture->context.Get() && GetCurrentThreadId() == s.active->thread)
        {
            if (s.active->accepting)
            {
                const auto preparing = s.active;
                preparing->PrepareDescriptors(); preparing->PrepareWindows(); preparing->PreparePipelines(lock, nativeSource);
                if (s.active != preparing) return;
            }
            s.active->capture->ReportStop();
            s.active->ReportAdmission();
        }
        s.observation.pending = s.observation.quarantined = 0;
        const auto count = [&](const std::shared_ptr<Session>& session) {
            if (!session) return;
            for (const auto& p : session->packets)
                if (p.state == Session::PacketState::Quarantine) ++s.observation.quarantined;
                else if (p.state != Session::PacketState::Empty) ++s.observation.pending;
        };
        count(s.active); for (const auto& old : s.retired) count(old);
        std::lock_guard request(s.requestMutex);
        presentNeeded.store(Enabled() || s.active || s.observation.pending || s.observation.quarantined ||
                            s.attempted != s.revision, std::memory_order_release);
    }
    catch (const std::exception& e)
    {
        auto& s = Store(); std::lock_guard lock(s.ownerMutex); s.Message(e.what());
        if (s.active) s.active->accepting = false;
    }
    catch (...) { captureRouting.Lose(faultRoute, CaptureLoss::PresentException); }
}
void NativePresentScope::Begin(const NativePresentSourcePtr& source, IDXGISwapChain* chain, UINT sync, UINT flags, bool present1) noexcept
{
    if (session_) { Finish(false, nullptr, 0, 0, false, S_OK); return; }
    if (!Enabled() || !chain || !source || !source->live.load(std::memory_order_acquire) || (flags & DXGI_PRESENT_TEST)) return;
    // The game-facing proxy supplies window and draw facts. The registered
    // native chain owns the buffer and is the identity used by ResizeBuffers.
    auto* const bufferSource = source->chain.Get();
    const auto event = captureRouting.Read(); if (!event) return;
    const auto frameTicks = NativeTicks(); // this real PRE; not a timer advanced at POST
    // COM/creation callbacks are allowed to reenter. This guard only suppresses
    // nested admission while gathering real identities; it never fabricates a
    // native return. In-flight recursion is independently rejected below.
    static thread_local bool gathering = false;
    if (gathering) return;
    gathering = true;
    struct Ungather { bool& value; ~Ungather() { value = false; } } ungather{gathering};
    // Declared before ownerMutex: its user32 restore runs only AFTER that lock
    // is destroyed. A rejected complete PRE must not leave hardware hidden.
    struct CursorAdmission
    {
        bool retained = false;
        ~CursorAdmission() { if (!retained) OptiInput::ReleaseGameCursor(); }
    };
    try
    {
        ComPtr<IDXGISwapChain> retainedChain = chain;
        HWND sourceWindow = nullptr; DWORD sourceWindowThread = 0;
        if (!NativeWindowIdentity(chain, sourceWindow, sourceWindowThread) || sourceWindow != source->window) return;
        // The caller resolved the selected source once, including proxy -> native
        // context ownership. Never gather a second, inconsistent proxy pair.
        ComPtr<ID3D11Device> device = source->device;
        ComPtr<ID3D11DeviceContext> context = source->context;
        if (!device || !context) return;
        if (Pointer(device.Get()) != event.device || Pointer(context.Get()) != event.context) return;
        CursorAdmission cursorAdmission;
        auto& s = Store(); std::unique_lock lock(s.ownerMutex);
        if (s.resizingPresentSource == bufferSource || !source->live.load(std::memory_order_acquire) ||
            !captureRouting.Current(event)) return;
        auto session = s.active;
        if (!session || !s.capture || session->capture != s.capture ||
            device.Get() != s.capture->device.Get() || context.Get() != s.capture->context.Get()) return;
        ConsumeRasterReturn(s);
        if (session->meshPresentOpen || s.nativePresentTicket || s.observedRaster)
        {
            // No second PRE, even for another swap chain on this same context.
            // Preserve the first token until its owner actually returns/cancels.
            session->accepting = false; ++s.observation.nativePresent.rejected;
            s.Message("Unsupported: reentrant/concurrent native Present; global POST refused"); return;
        }
        if (!Enabled() || !session->accepting || session->quarantined || s.capture->opaque || s.capture->exhausted ||
            !s.capture->coverage || !s.capture->creations || captureRouting.Lost() ||
            GetCurrentThreadId() != session->thread || s.loaded != contractRevision.load(std::memory_order_acquire)) return;
        const bool sameMeshSource = session->meshSource.lock() == source;
        renderedMeshFrame_ = sameMeshSource && session->meshFrame != frameTicks ? session->meshFrame : 0;
        if (session->packageSelection && CurrentGame() == Game::StarRail)
            session->UpdateSrmiTiming(device.Get(), context.Get(), renderedMeshFrame_, frameTicks);
        if (!sameMeshSource)
        {
            session->CompleteMeshPresent(0, false);
            session->InvalidateApmiIdentityHistory();
        }
        session->meshSource = source;
        session->previousPresentedMeshFrame = 0;
        session->meshPresentOpen = true;
        if (session->apmiDispatchRules)
            session->apmiDispatchWindow.Begin(frameTicks, session->meshFrame, captureRouting.ApmiDispatchEpoch(event.slot));
        session_ = session; source_ = source; swapchain_ = std::move(retainedChain); device_ = std::move(device); context_ = std::move(context);
        deviceGeneration_ = session->capture->generation; routeSlot_ = session->capture->routeSlot; planGeneration_ = session->generation;
        revision_ = s.loaded; thread_ = GetCurrentThreadId(); sync_ = sync; flags_ = flags; present1_ = present1;
        // XXMI updates TIME at real RunFrameActions PRE, even if no global
        // command consumes it. Keep that SAME native-frame value for draws;
        // no per-draw clock query or guessed startup time/default is allowed.
        session->drawFrameTimeKnown = false;
        session->meshFrame = frameTicks;
        if (frameTicks >= nativeLaunchTicks)
        {
            const float seconds = static_cast<float>(frameTicks - nativeLaunchTicks) / 1'000'000.0f;
            if (std::isfinite(seconds)) { session->drawFrameTime = seconds; session->drawFrameTimeKnown = true; }
        }
        if (session->presentPrograms.empty()) return;
        const auto revision = s.loaded;
        const auto requirements = session->presentValues;
        const auto allValues = static_cast<std::uint16_t>(requirements[0] | requirements[1]);
        const auto ticket = Ids(); // also binds the input owner's immutable snapshot
        lock.unlock(); // user32/shcore calls must not hold the MOD interpreter owner lock
        NativePresentValues values;
        if ((allValues & NativeTime) && frameTicks >= nativeLaunchTicks)
        {
            const float seconds = static_cast<float>(frameTicks - nativeLaunchTicks) / 1'000'000.0f;
            if (std::isfinite(seconds))
            { values.values[static_cast<unsigned>(NativeValue::Time)] = seconds; values.known |= NativeTime; }
        }
        HWND window = nullptr; DWORD windowThread = 0;
        if ((allValues & NativeWindowValues) || session->presentCompute) NativeWindowIdentity(chain, window, windowThread);
        SampleNativeWindow(window, windowThread, requirements[0], values);
        SampleNativeRenderTarget(context_.Get(), device_.Get(), requirements[0], values);
        SampleNativeResolution(chain, device_.Get(), static_cast<std::uint16_t>(requirements[0] |
            ((requirements[0] & NativeRenderTargetValues) ? NativeResolutionValues : 0)), values);
        OptiInput::GameCursorSnapshot cursor;
        if (requirements[0] & NativeCursorValues)
        {
            if (!OptiInput::CaptureGameCursor(window, ticket, session->plan->HideCursor(), cursor)) return;
            // Window size and cursor values use the SAME input owner, native
            // epoch and OS client-coordinate domain; no menu/DPI fallback.
            NativeFact(values, NativeValue::WindowWidth, static_cast<float>(cursor.clientRect.right));
            NativeFact(values, NativeValue::WindowHeight, static_cast<float>(cursor.clientRect.bottom));
            NativeFact(values, NativeValue::EffectiveDpi, static_cast<float>(cursor.dpi));
            NativeFact(values, NativeValue::CursorWindowX, static_cast<float>(cursor.client.x));
            NativeFact(values, NativeValue::CursorWindowY, static_cast<float>(cursor.client.y));
            if (cursor.clientRect.right > 0) NativeFact(values, NativeValue::CursorX, static_cast<float>(cursor.client.x) / cursor.clientRect.right);
            if (cursor.clientRect.bottom > 0) NativeFact(values, NativeValue::CursorY, static_cast<float>(cursor.client.y) / cursor.clientRect.bottom);
            NativeFact(values, NativeValue::CursorHotspotX, static_cast<float>(cursor.shape->hotspot.x));
            NativeFact(values, NativeValue::CursorHotspotY, static_cast<float>(cursor.shape->hotspot.y));
            NativeFact(values, NativeValue::CursorShowing, cursor.showing ? 1.0f : 0.0f);
        }
        // Requirements are potential reads, not an eager Has(all-branches) gate.
        // The existing interpreter follows the original branches and refuses
        // an unknown operand only if actually evaluated, with full rollback.
        lock.lock();
        // Config/coverage and the serial owner may change while OS queries run.
        // No phase has committed, and no token has been reserved at this point.
        if (s.resizingPresentSource == bufferSource || !source->live.load(std::memory_order_acquire) || !Enabled() ||
            s.active != session || s.capture != session->capture || s.nativePresentTicket || s.observedRaster ||
            !session->accepting || session->quarantined || session->capture->opaque || session->capture->exhausted ||
            !session->capture->coverage || !session->capture->creations ||
            captureRouting.Lost() || s.loaded != revision ||
            contractRevision.load(std::memory_order_acquire) != revision) return;
        if (session->presentCompute)
        {
            // Skip this PRE/POST pair before opening a journal or touching GPU
            // state. The next Present retries after the actual fence retires.
            if (!session->AdmitNativeGpuPair()) return;
            Session::GameReferenceScope gameScope{*session};
            CommandQueries queries; queries.context = session.get();
            queries.filterIndex = &Session::NativeFilter; queries.readBinding = &Session::NativeBinding;
            queries.readBufferScalar=&Session::NativeStore;
            const auto prepared = session->commands->PrepareNativePresent(session->presentPrograms.data(),
                static_cast<UINT>(session->presentPrograms.size()), values, queries);
            if (!prepared)
            {
                ++s.observation.nativePresent.rejected; session->accepting = false;
                s.Message("Unsupported: complete native text PRE tape failed before GPU work"); return;
            }
            // Preparing the authentic RTV may call D3D creation hooks. Keep
            // the existing internal suppression active through preparation
            // and submission, but reserve the complete packet before GPU work.
            std::uint64_t nesting = 0;
            if (!session->EnterInternal(context_.Get(), nesting))
            {
                session->commands->DiscardNativePresent();
                ++s.observation.nativePresent.rejected; session->accepting = false;
                s.Message("Unsupported: native text internal hook suppression unavailable"); return;
            }
            struct LeaveNative { Session& owner; ID3D11DeviceContext* context; std::uint64_t token;
                ~LeaveNative() { owner.LeaveInternal(context, token); } } leaveNative{*session, context_.Get(), nesting};
            if (!session->InternalActive(context_.Get()))
            {
                session->commands->DiscardNativePresent();
                ++s.observation.nativePresent.rejected; session->accepting = false;
                s.Message("Unsupported: native text internal suppression not active"); return;
            }
            const char* failure = nullptr;
            std::shared_ptr<NativeComputePacket> packet;
            if (session->compute)
                packet = session->compute->Prepare(context_.Get(), chain, window, prepared.batch, *session->commands, failure, session.get(), ticket, cursor.nativeEpoch ? &cursor : nullptr);
            if (!packet)
            {
                session->commands->DiscardNativePresent();
                ++s.observation.nativePresent.rejected; session->accepting = false;
                s.Message(failure ? failure : "Unsupported: native text preflight unavailable"); return;
            }
            if (!session->ReserveCompute(packet, ticket, bufferSource))
            {
                packet->Retire();
                session->commands->DiscardNativePresent();
                ++s.observation.nativePresent.rejected; session->accepting = false;
                s.Message("Unsupported: native text GPU owner/alias reservation unavailable"); return;
            }
            const auto submitted = session->compute->Submit(context_.Get(), *packet, ticket);
            if (!submitted.success)
            {
                session->FinishCompute(ticket, false, submitted.consumed);
                session->commands->DiscardNativePresent();
                ++s.observation.nativePresent.rejected;
                s.Message(submitted.reason ? submitted.reason : "Quarantine: native text submission failed"); return;
            }
            if (!session->commands->AcceptNativePresent())
            {
                session->FinishCompute(ticket, false, submitted.consumed);
                session->commands->DiscardNativePresent();
                ++s.observation.nativePresent.rejected;
                s.Message("Quarantine: native text PRE semantic commit failed after submission"); return;
            }
            if (!session->FinishCompute(ticket, true, submitted.consumed))
            {
                session->commands->CompleteVariablePresent(false);
                ++s.observation.nativePresent.rejected; return;
            }
        }
        else
        {
            const auto prepared = session->commands->BeginVariablePresent(session->presentPrograms.data(),
                static_cast<UINT>(session->presentPrograms.size()), values, !(requirements[1] & NativePhaseValues));
            if (!prepared)
            {
                ++s.observation.nativePresent.rejected; session->accepting = false;
                s.Message("Unsupported: native PRE/invariant POST variable preflight failed; no phase committed"); return;
            }
        }
        ticket_ = ticket;
        window_ = window; windowThread_ = windowThread; preValues_ = values; valueRequirements_ = requirements;
        s.nativePresentTicket = ticket;
        auto& o = s.observation.nativePresent;
        ++o.pre; o.invocation = ticket; o.deviceGeneration = deviceGeneration_; o.planGeneration = planGeneration_;
        o.swapchain = Pointer(chain); o.device = Pointer(device_.Get()); o.context = Pointer(context_.Get());
        o.thread = thread_; o.sync = sync; o.flags = flags; o.present1 = present1; o.returned = false;
        o.result = S_OK; // result is explicitly unknown until Returned, never a success receipt
        cursorAdmission.retained = cursor.nativeEpoch != 0;
    }
    catch (...) { captureRouting.Lose(event, CaptureLoss::RasterException); }
}
void NativePresentScope::Returned(IDXGISwapChain* chain, UINT sync, UINT flags, bool present1, HRESULT result) noexcept
{ Finish(true, chain, sync, flags, present1, result); }
NativePresentScope::~NativePresentScope() noexcept
{ Finish(false, nullptr, 0, 0, false, S_OK); }
void NativePresentScope::Finish(bool returned, IDXGISwapChain* chain, UINT sync, UINT flags,
                                bool present1, HRESULT result) noexcept
{
    if (!session_) return;
    bool keepCursor = false;
    const bool hasJournal = ticket_ != 0;
    try
    {
        auto session = std::static_pointer_cast<Session>(session_);
        const bool realReturn = returned && chain == swapchain_.Get() && sync == sync_ && flags == flags_ &&
            present1 == present1_ && GetCurrentThreadId() == thread_;
        NativePresentValues postValues;
        // TIME belongs to RunFrameActions PRE, even if Present blocks or fails.
        if (preValues_.Has(NativeTime))
        {
            postValues.values[static_cast<unsigned>(NativeValue::Time)] =
                preValues_.values[static_cast<unsigned>(NativeValue::Time)];
            postValues.known |= NativeTime;
        }
        if (hasJournal && realReturn)
        {
            if (valueRequirements_[1] & NativeWindowValues)
            {
                HWND window = nullptr; DWORD owner = 0;
                if (NativeWindowIdentity(chain, window, owner) && window == window_ && owner == windowThread_)
                    SampleNativeWindow(window, owner, valueRequirements_[1], postValues);
            }
            // XXMI calls RunCommandList separately after the original return:
            // its fresh CommandListState samples OM/client again, not PRE's RT.
            // Flip Present may unbind slot 0. TIME alone remains the PRE value.
            SampleNativeRenderTarget(context_.Get(), device_.Get(), valueRequirements_[1], postValues);
            SampleNativeResolution(chain, device_.Get(), valueRequirements_[1], postValues);
        }
        auto& s = Store(); std::lock_guard lock(s.ownerMutex);
        const bool paired = session->meshPresentOpen && realReturn && session->thread == thread_ &&
            session->capture->device.Get() == device_.Get() && session->capture->context.Get() == context_.Get() &&
            session->capture->generation == deviceGeneration_ && session->generation == planGeneration_;
        const bool currentSource = paired && source_ && source_->live.load(std::memory_order_acquire) && Enabled() && session->accepting && !session->quarantined &&
            s.active == session && s.capture == session->capture && !session->capture->opaque &&
            !session->capture->exhausted && session->capture->coverage && session->capture->creations &&
            !captureRouting.Lost() &&
            revision_ == contractRevision.load(std::memory_order_acquire) && s.loaded == revision_;
        const bool presented = currentSource && result == S_OK && session->meshSource.lock() == source_;
        const bool apmiIdentity = session->plan->Touches().apmiConstantIdentity;
        if (apmiIdentity && (!presented || !renderedMeshFrame_)) session->InvalidateApmiIdentityHistory();
        session->CompleteMeshPresent(renderedMeshFrame_, presented);
        session->meshPresentOpen = false;
        if (hasJournal)
        {
            const bool publishPost = currentSource && s.nativePresentTicket == ticket_;
            // XXMI executes POST after every real original return, including a
            // non-success HRESULT. A clear is a new GPU submission with its own
            // retained packet and later real Signal; this return is not completion.
            const bool completed = publishPost && session->presentCompute ? session->SubmitNativePost(postValues, chain, window_) :
                session->commands->CompleteVariablePresent(publishPost, postValues);
            session->apmiDispatchWindow.Finish(presented && publishPost && completed);
            auto& o = s.observation.nativePresent;
            o.returned = returned; if (returned) o.result = result;
            keepCursor = publishPost && completed;
            if (publishPost && completed) ++o.post;
            else
            {
                ++o.cancelled; session->accepting = false;
                s.Message("Unsupported: native Present pair/facts/configuration/coverage or POST evaluation failed; PRE retained, POST cancelled");
            }
            if (s.nativePresentTicket == ticket_) s.nativePresentTicket = 0;
        }
        else session->apmiDispatchWindow.Finish(presented && session->presentPrograms.empty());
    }
    catch (...) { captureRouting.Lose(deviceGeneration_, routeSlot_, CaptureLoss::RasterException); }
    if (hasJournal && !keepCursor) OptiInput::ReleaseGameCursor(); // outside ownerMutex, including a cancelled POST
    session_.reset(); source_.reset(); swapchain_.Reset(); context_.Reset(); device_.Reset(); ticket_ = 0; renderedMeshFrame_ = 0;
    window_ = nullptr; windowThread_ = 0; preValues_ = {}; valueRequirements_ = {};
}

Observation Observe() noexcept
{
    auto& s = Store(); std::unique_lock lock(s.ownerMutex, std::try_to_lock);
    if (!lock.owns_lock()) { Observation o; std::snprintf(o.message, sizeof(o.message), "MOD owner busy"); return o; }
    auto result = s.observation;
    if (s.active && s.active->apmiShaders)
        result.apmiRasterSubmissions = s.active->selectedRaster.submitted;
    return result;
}
bool ReadCaptureAtQuiescentPoint(ID3D11Device* device, ID3D11DeviceChild* shader, ID3D11Buffer* buffer,
                            CaptureDiagnostics& result) noexcept
{
    result = {};
    result.pid = GetCurrentProcessId(); result.thread = GetCurrentThreadId();
    result.enabled = Enabled();
    try
    {
        auto& state = Store(); std::unique_lock lock(state.ownerMutex, std::try_to_lock);
        if (!lock.owns_lock()) return false;
        std::snprintf(result.message, sizeof(result.message), "%s", state.observation.message);
        result.matched=state.observation.matched;result.executed=state.observation.executed;
        result.unknown=state.observation.unknown;result.busy=state.observation.busy;
        result.pending=state.observation.pending;result.quarantined=state.observation.quarantined;
        result.lastExecution=state.observation.lastExecution;result.lastAction=state.observation.lastAction;
        result.lastRasterCalls=state.observation.lastRasterCalls;result.lastPrepare=state.observation.lastPrepare;
        const auto route = DeviceEvent(device);
        const auto capture = Captured(state, route);
        if (!capture || capture->device.Get() != device) return true;
        result.captured = 1; result.firstSource = capture->firstSource;
        result.deviceGeneration = capture->generation;
        result.contextCoverage = capture->coverage; result.futureCreationCoverage = capture->creations;
        result.creationRevision = capture->creationAttempt; result.creationResult = capture->creationResult;
        result.coverageLost = captureRouting.Lost(route); result.opaque = capture->opaque; result.exhausted = capture->exhausted;
        if (const auto registered = FindGameShader(shader, capture->generation))
        {
            result.shaderKnown = registered->identity.knowledge == Knowledge::Known;
            result.shaderHash = registered->identity.hash; result.shaderObject = registered->identity.object;
            result.shaderDeviceGeneration = registered->identity.generation;
        }
        if (const auto registered = FindGameResource(buffer, capture->generation))
        {
            const auto identity = GameIdentity(*registered);
            result.bufferKnown = identity.knowledge == Knowledge::Known && identity.hashKnown;
            result.bufferContentKnown = identity.contentKnown;
            result.bufferHash = identity.upstreamHash; result.bufferDataHash = identity.dataHash;
            result.bufferObject = identity.object; result.bufferDeviceGeneration = identity.deviceGeneration;
        }
        return true;
    }
    catch (...) { return false; }
}
} // namespace gimi::runtime

extern "C" __declspec(dllexport) BOOL WINAPI F6MiReadCaptureAtQuiescentPointV1(ID3D11Device* device, ID3D11DeviceChild* shader,
    ID3D11Buffer* buffer, gimi::runtime::CaptureDiagnostics* result) noexcept
{
    if (!result || result->size != sizeof(*result) || result->version != 1) return FALSE;
    return gimi::runtime::ReadCaptureAtQuiescentPoint(device, shader, buffer, *result) ? TRUE : FALSE;
}
