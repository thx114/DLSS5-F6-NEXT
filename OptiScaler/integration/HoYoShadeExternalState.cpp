#include "pch.h"
#ifdef HOYOSHADE_STAGE_TEST
#define LOG_INFO(...) ((void)0)
#endif
#include "HoYoShadeExternalState.h"
#include "HoYoShadeIndirectSignature.h"
#include "HoYoShadeExternalBatch.h"
#include <detours/detours.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <bitset>
#include <mutex>
#include <algorithm>
#include <tuple>
#include <utility>

namespace HoYoShade::ExternalState
{
namespace
{
using List = ID3D12GraphicsCommandList;
using Microsoft::WRL::ComPtr;
struct RootValue
{
    enum Type
    {
        Empty,
        Table,
        Constants,
        Cbv,
        Srv,
        Uav
    } type = Empty;
    UINT64 address = 0;
    std::array<UINT, 64> words{};
    std::bitset<64> written;
};
struct Roots
{
    ComPtr<ID3D12RootSignature> signature;
    std::array<RootValue, 64> values;
    std::bitset<64> assigned;
    void Bind(ID3D12RootSignature *next)
    {
        if (signature.Get() != next)
        {
            signature = next;
            assigned.reset();
        }
    }
    void Restore(List *list, bool graphics) const
    {
        if (graphics)
            list->SetGraphicsRootSignature(signature.Get());
        else
            list->SetComputeRootSignature(signature.Get());
        if (!signature)
            return;
        for (UINT i = 0; i < values.size(); ++i)
        {
            if (!assigned[i])
                continue;
            const auto &v = values[i];
            switch (v.type)
            {
            case RootValue::Table:
                if (graphics)
                    list->SetGraphicsRootDescriptorTable(i, {v.address});
                else
                    list->SetComputeRootDescriptorTable(i, {v.address});
                break;
            case RootValue::Cbv:
                if (graphics)
                    list->SetGraphicsRootConstantBufferView(i, v.address);
                else
                    list->SetComputeRootConstantBufferView(i, v.address);
                break;
            case RootValue::Srv:
                if (graphics)
                    list->SetGraphicsRootShaderResourceView(i, v.address);
                else
                    list->SetComputeRootShaderResourceView(i, v.address);
                break;
            case RootValue::Uav:
                if (graphics)
                    list->SetGraphicsRootUnorderedAccessView(i, v.address);
                else
                    list->SetComputeRootUnorderedAccessView(i, v.address);
                break;
            case RootValue::Constants:
                for (UINT j = 0; j < 64;)
                {
                    if (!v.written[j])
                    {
                        ++j;
                        continue;
                    }
                    const UINT first = j++;
                    while (j < 64 && v.written[j])
                        ++j;
                    if (graphics)
                        list->SetGraphicsRoot32BitConstants(i, j - first, v.words.data() + first, first);
                    else
                        list->SetComputeRoot32BitConstants(i, j - first, v.words.data() + first, first);
                }
                break;
            default:
                break;
            }
        }
    }
};
struct Bindings
{
    bool known = false, sawReset = false, renderPass = false;
    bool predicated = false;
    unsigned firstUnknownSlot = 0;
    void Invalidate(unsigned slot) noexcept
    {
        known = false;
        firstUnknownSlot = slot;
    }
    Detail::OpenQueries queries;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> heaps[2];
    UINT heapCount = 0, viewportCount = 0, scissorCount = 0, rtCount = 0;
    std::array<D3D12_VIEWPORT, 16> viewports{};
    std::array<D3D12_RECT, 16> scissors{};
    float blend[4]{1, 1, 1, 1};
    UINT frontStencilRef = 0, backStencilRef = 0;
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool hasDs = false;
    Roots roots[2];
};
struct Watch;
struct Slot
{
    std::atomic<List *> list{};
    Watch *watch = nullptr;
};
std::array<Slot, 16> slots;
std::atomic<uint64_t> enrollmentRevision{1};
thread_local List *recording = nullptr;
std::mutex installMutex;
struct Watch : IUnknown
{
    Slot *slot = nullptr;
    List *observed = nullptr;
    uint64_t epoch = 0;
    std::atomic<ULONG> refs{1};
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12DescriptorHeap> rt, ds;
    UINT increment = 0;
    Bindings b;
    struct InputState { ComPtr<ID3D12Resource> resource; D3D12_RESOURCE_STATES state{}; };
    std::array<InputState, 8> inputs{};
    size_t nextInput = 0;
    void Transition(const D3D12_RESOURCE_BARRIER &barrier)
    {
        if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) { inputs = {}; return; }
        if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) return;
        const auto &change = barrier.Transition;
        if (!change.pResource || (change.Subresource != 0 && change.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)) return;
        constexpr UINT reads = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                               D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_COPY_SOURCE;
        const bool readable = barrier.Flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY && change.StateAfter &&
                              (!(change.StateAfter & ~reads) || change.StateAfter == D3D12_RESOURCE_STATE_GENERIC_READ);
        for (auto &input : inputs) if (input.resource.Get() == change.pResource) {
            if (readable) input.state = change.StateAfter;
            else input = {};
            return;
        }
        if (readable) {
            const auto empty = std::find_if(inputs.begin(), inputs.end(), [](const InputState& item) { return !item.resource; });
            auto &input = empty != inputs.end() ? *empty : inputs[nextInput++ % inputs.size()];
            input.resource = change.pResource;
            input.state = change.StateAfter;
        }
    }
    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++refs;
    }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto n = --refs;
        if (!n)
        {
            if (slot)
            {
                ExternalBatch::Submissions().Reset(observed);
                slot->list.store(nullptr, std::memory_order_release);
            }
            delete this;
        }
        return n;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override
    {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id != __uuidof(IUnknown))
            return E_NOINTERFACE;
        *out = static_cast<IUnknown *>(this);
        AddRef();
        return S_OK;
    }
    bool Init(List *list)
    {
        if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))))
            return false;
        D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8};
        increment = device->GetDescriptorHandleIncrementSize(desc.Type);
        if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&rt))))
            return false;
        desc = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1};
        return SUCCEEDED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&ds)));
    }
    void Restore(List *list) const
    {
        ID3D12DescriptorHeap *raw[]{b.heaps[0].Get(), b.heaps[1].Get()};
        list->SetDescriptorHeaps(b.heapCount, raw);
        b.roots[0].Restore(list, false);
        b.roots[1].Restore(list, true);
        if (b.pipeline)
            list->SetPipelineState(b.pipeline.Get());
        if (b.topology != D3D_PRIMITIVE_TOPOLOGY_UNDEFINED)
            list->IASetPrimitiveTopology(b.topology);
        list->RSSetViewports(b.viewportCount, b.viewports.data());
        list->RSSetScissorRects(b.scissorCount, b.scissors.data());
        list->OMSetBlendFactor(b.blend);
#ifdef __ID3D12GraphicsCommandList8_INTERFACE_DEFINED__
        if (b.frontStencilRef != b.backStencilRef)
            static_cast<ID3D12GraphicsCommandList8 *>(list)->OMSetFrontAndBackStencilRef(b.frontStencilRef, b.backStencilRef);
        else
#endif
            list->OMSetStencilRef(b.frontStencilRef);
        const auto r = rt->GetCPUDescriptorHandleForHeapStart(), d = ds->GetCPUDescriptorHandleForHeapStart();
        list->OMSetRenderTargets(b.rtCount, b.rtCount ? &r : nullptr, TRUE, b.hasDs ? &d : nullptr);
    }
};
Watch *Find(ID3D12CommandList *list) noexcept
{
    if (recording == list)
        return nullptr;
    // A recording thread normally calls many setters on the same list. Cache the
    // slot, never a borrowed COM object; the slot can be reused after destruction.
    thread_local Slot *previous = nullptr;
    thread_local ID3D12CommandList *missed = nullptr;
    thread_local uint64_t missedRevision = 0;
    if (previous && previous->list.load(std::memory_order_acquire) == list)
        return previous->watch;
    const auto revision = enrollmentRevision.load(std::memory_order_acquire);
    if (missed == list && missedRevision == revision)
        return nullptr;
    for (auto &slot : slots)
        if (slot.list.load(std::memory_order_acquire) == list)
        {
            previous = &slot;
            return slot.watch;
        }
    missed = list;
    missedRevision = revision;
    return nullptr;
}
// Every observed setter is called under the D3D12 single-recorder contract for this list.
// The private COM object expires with the game list, without pinning game allocators.
template <unsigned I, class... Args> void Observe(Watch &w, Args... args)
{
    auto &b = w.b;
    const auto a = std::make_tuple(args...);
    if constexpr (I == 9) {
        w.inputs = {};
        b.known = b.sawReset = false;
        b.pipeline.Reset();
        for (auto &heap : b.heaps) heap.Reset();
        for (auto &root : b.roots) root.signature.Reset();
    }
    else if constexpr (I == 80) w.inputs = {};
    else if constexpr (I == 26) {
        if (b.sawReset && b.known && std::get<1>(a))
            for (UINT index = 0; index < std::get<0>(a); ++index) w.Transition(std::get<1>(a)[index]);
    }
    else if constexpr (I == 10 || I == 11)
    {
        if constexpr (I == 10)
        {
            b.known = b.sawReset = true;
            b.predicated = false;
            b.firstUnknownSlot = 0;
            w.inputs = {};
            b.renderPass = false;
            b.queries = {};
        }
        b.pipeline = std::get<0>(a);
        b.heapCount = b.viewportCount = b.scissorCount = b.rtCount = 0;
        b.hasDs = false;
        b.topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
        std::fill_n(b.blend, 4, 1.f);
        b.frontStencilRef = b.backStencilRef = 0;
        for (auto &root : b.roots)
        {
            root.signature.Reset();
            root.assigned.reset();
        }
        for (auto &heap : b.heaps)
            heap.Reset();
    }
    else if (!b.known)
        return;
    else if constexpr (I == 20)
        b.topology = std::get<0>(a);
    else if constexpr (I == 21 || I == 22)
    {
        const auto [n, p] = a;
        if (n > 16 || (n && !p))
        {
            b.Invalidate(I);
            return;
        }
        if constexpr (I == 21)
        {
            b.viewportCount = n;
            if (n)
                std::copy_n(p, n, b.viewports.begin());
        }
        else
        {
            b.scissorCount = n;
            if (n)
                std::copy_n(p, n, b.scissors.begin());
        }
    }
    else if constexpr (I == 23)
    {
        const auto p = std::get<0>(a);
        if (p)
            std::copy_n(p, 4, b.blend);
        else
            std::fill_n(b.blend, 4, 1.f);
    }
    else if constexpr (I == 24) b.frontStencilRef = b.backStencilRef = std::get<0>(a);
    else if constexpr (I == 81) {
        b.frontStencilRef = std::get<0>(a);
        b.backStencilRef = std::get<1>(a);
    }
    else if constexpr (I == 25)
        b.pipeline = std::get<0>(a);
    else if constexpr (I == 28)
    {
        const auto [n, p] = a;
        if (n > 2 || (n && !p))
        {
            b.Invalidate(I);
            return;
        }
        const bool changed =
            n != b.heapCount || (n && p[0] != b.heaps[0].Get()) || (n == 2 && p[1] != b.heaps[1].Get());
        if (changed)
            for (auto &root : b.roots)
                for (UINT j = 0; j < 64; ++j)
                    if (root.assigned[j] && root.values[j].type == RootValue::Table)
                        root.assigned.reset(j);
        b.heapCount = n;
        for (unsigned j = 0; j < 2; ++j)
            b.heaps[j] = j < n ? p[j] : nullptr;
    }
    else if constexpr (I == 29 || I == 30)
    {
        auto &root = b.roots[I == 30];
        auto *signature = std::get<0>(a);
        root.Bind(signature);
    }
    else if constexpr (I >= 31 && I <= 42)
    {
        const auto index = std::get<0>(a);
        if (index >= 64)
        {
            b.Invalidate(I);
            return;
        }
        auto &root = b.roots[I % 2 == 0];
        auto &v = root.values[index];
        if (!root.assigned[index])
        {
            v.type = RootValue::Empty;
            root.assigned.set(index);
        }
        if constexpr (I <= 32)
        {
            v.type = RootValue::Table;
            v.address = std::get<1>(a).ptr;
        }
        else if constexpr (I <= 36)
        {
            if (v.type != RootValue::Constants)
                v.written.reset();
            v.type = RootValue::Constants;
            if constexpr (I <= 34)
            {
                const auto offset = std::get<2>(a);
                if (offset >= 64)
                {
                    b.Invalidate(I);
                    return;
                }
                v.words[offset] = std::get<1>(a);
                v.written.set(offset);
            }
            else
            {
                const auto [idx, n, p, offset] = a;
                if (offset > 64 || n > 64 - offset || (n && !p))
                {
                    b.Invalidate(I);
                    return;
                }
                if (n)
                    std::memcpy(v.words.data() + offset, p, n * sizeof(UINT));
                for (UINT j = 0; j < n; ++j)
                    v.written.set(offset + j);
            }
        }
        else
        {
            v.type = I <= 38 ? RootValue::Cbv : I <= 40 ? RootValue::Srv : RootValue::Uav;
            v.address = std::get<1>(a);
        }
    }
    else if constexpr (I == 46)
    {
        const auto [n, p, contiguous, d] = a;
        if (n > 8 || (n && !p) || (d && !d->ptr))
        {
            b.Invalidate(I);
            return;
        }
        for (UINT slot = 0; slot < (contiguous ? (n ? 1u : 0u) : n); ++slot)
            if (!p[slot].ptr)
            {
                b.Invalidate(I);
                return;
            }
        // OM consumes CPU descriptors immediately. Their source slots may be overwritten before Evaluate.
        auto dest = w.rt->GetCPUDescriptorHandleForHeapStart();
        if (n && contiguous)
            w.device->CopyDescriptorsSimple(n, dest, p[0], D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        else
            for (UINT j = 0; j < n; ++j, dest.ptr += w.increment)
                w.device->CopyDescriptorsSimple(1, dest, p[j], D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        if (d)
            w.device->CopyDescriptorsSimple(1, w.ds->GetCPUDescriptorHandleForHeapStart(), *d,
                                            D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        b.rtCount = n;
        b.hasDs = d != nullptr;
    }
    else if constexpr (I == 52)
    {
        if (!std::get<0>(a) || !b.queries.Begin(std::get<1>(a)))
            b.Invalidate(I);
    }
    else if constexpr (I == 53)
    {
        if (!std::get<0>(a) || !b.queries.End(std::get<1>(a)))
            b.Invalidate(I);
    }
    else if constexpr (I == 55)
        b.predicated = std::get<0>(a) != nullptr;
    else if constexpr (I == 78 || I == 67)
    {
        if (std::get<0>(a))
            b.Invalidate(I);
    }
    else if constexpr (I == 45)
    {
        if (std::get<1>(a) && std::get<2>(a))
            b.Invalidate(I);
    }
    else if constexpr (I == IndirectSignature::ExecuteSlot)
    {
        const auto kind = IndirectSignature::Get(std::get<0>(a));
        if (kind != IndirectSignature::Kind::ActionOnly)
            b.Invalidate(I);
        static std::atomic<unsigned> seen{};
        const unsigned bit = 1u << static_cast<unsigned>(kind);
        if (!(seen.load(std::memory_order_relaxed) & bit) && !(seen.fetch_or(bit, std::memory_order_relaxed) & bit))
            LOG_INFO("HoYoShade external BeforeSR ExecuteIndirect signature={}",
                     kind == IndirectSignature::Kind::ActionOnly ? "action-only" :
                     kind == IndirectSignature::Kind::ChangesBindings ? "binding-changing" : "unobserved");
    }
    else if constexpr (I == 68)
        b.renderPass = true;
    else if constexpr (I == 69)
    {
        b.renderPass = false;
        b.rtCount = 0;
        b.hasDs = false;
    }
    else
        b.Invalidate(I); // Bundles, indirect args and advanced pipeline state lack a replayable snapshot.
}
// Method signatures come from the SDK. Keep the original per vtable method, including for Reset's HRESULT.
struct Patch
{
    unsigned index;
    void *target = nullptr;
    void *original = nullptr;
    void *hook;
};
template <unsigned I, auto Method> struct Intercept;
template <unsigned I, class C, class R, class... A, R (STDMETHODCALLTYPE C::*Method)(A...)> struct Intercept<I, Method>
{
    using Original = R(STDMETHODCALLTYPE *)(List *, A...);
    static R STDMETHODCALLTYPE Call(List *list, A... a)
    {
        const auto call = reinterpret_cast<Original>(patch.original);
        if (auto *w = Find(list))
            Observe<I>(*w, a...);
        return call(list, a...);
    }
    static inline Patch patch{I, nullptr, nullptr, reinterpret_cast<void *>(&Call)};
};
#define METHOD(i, method) &Intercept<i, &List::method>::patch
#define EXT(i, iface, method) &Intercept<i, &iface::method>::patch
Patch *const patches[] = {
    METHOD(9, Close),
    METHOD(11, ClearState),
    METHOD(20, IASetPrimitiveTopology),
    METHOD(21, RSSetViewports),
    METHOD(22, RSSetScissorRects),
    METHOD(23, OMSetBlendFactor),
    METHOD(24, OMSetStencilRef),
    METHOD(25, SetPipelineState),
    METHOD(26, ResourceBarrier),
    METHOD(27, ExecuteBundle),
    METHOD(28, SetDescriptorHeaps),
    METHOD(29, SetComputeRootSignature),
    METHOD(30, SetGraphicsRootSignature),
    METHOD(31, SetComputeRootDescriptorTable),
    METHOD(32, SetGraphicsRootDescriptorTable),
    METHOD(33, SetComputeRoot32BitConstant),
    METHOD(34, SetGraphicsRoot32BitConstant),
    METHOD(35, SetComputeRoot32BitConstants),
    METHOD(36, SetGraphicsRoot32BitConstants),
    METHOD(37, SetComputeRootConstantBufferView),
    METHOD(38, SetGraphicsRootConstantBufferView),
    METHOD(39, SetComputeRootShaderResourceView),
    METHOD(40, SetGraphicsRootShaderResourceView),
    METHOD(41, SetComputeRootUnorderedAccessView),
    METHOD(42, SetGraphicsRootUnorderedAccessView),
    METHOD(45, SOSetTargets),
    METHOD(46, OMSetRenderTargets),
    METHOD(52, BeginQuery),
    METHOD(53, EndQuery),
    METHOD(55, SetPredication),
    METHOD(IndirectSignature::ExecuteSlot, ExecuteIndirect),
    EXT(63, ID3D12GraphicsCommandList1, SetSamplePositions),
    EXT(65, ID3D12GraphicsCommandList1, SetViewInstanceMask),
    EXT(67, ID3D12GraphicsCommandList3, SetProtectedResourceSession),
    EXT(68, ID3D12GraphicsCommandList4, BeginRenderPass),
    EXT(69, ID3D12GraphicsCommandList4, EndRenderPass),
    EXT(70, ID3D12GraphicsCommandList4, InitializeMetaCommand),
    EXT(71, ID3D12GraphicsCommandList4, ExecuteMetaCommand),
    EXT(75, ID3D12GraphicsCommandList4, SetPipelineState1),
    EXT(77, ID3D12GraphicsCommandList5, RSSetShadingRate),
    EXT(78, ID3D12GraphicsCommandList5, RSSetShadingRateImage),
#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
    EXT(80, ID3D12GraphicsCommandList7, Barrier),
#endif
#ifdef __ID3D12GraphicsCommandList8_INTERFACE_DEFINED__
    EXT(81, ID3D12GraphicsCommandList8, OMSetFrontAndBackStencilRef),
#endif
#ifdef __ID3D12GraphicsCommandList10_INTERFACE_DEFINED__
    EXT(84, ID3D12GraphicsCommandList10, SetProgram),
#endif
};
#undef METHOD
#undef EXT
bool installed = false;
std::atomic<uint64_t> epoch{1};
unsigned Highest(List *list)
{
    ComPtr<ID3D12GraphicsCommandList5> list5;
    if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list5))) || static_cast<List *>(list5.Get()) != list)
        return 0;
#ifdef __ID3D12GraphicsCommandList10_INTERFACE_DEFINED__
    ComPtr<ID3D12GraphicsCommandList10> list10;
    if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&list10))))
        return static_cast<List *>(list10.Get()) == list ? 84 : 0;
#endif
#ifdef __ID3D12GraphicsCommandList8_INTERFACE_DEFINED__
    ComPtr<ID3D12GraphicsCommandList8> list8;
    if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&list8))))
        return static_cast<List *>(list8.Get()) == list ? 81 : 0;
#endif
#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
    ComPtr<ID3D12GraphicsCommandList7> list7;
    if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&list7))))
        return static_cast<List *>(list7.Get()) == list ? 80 : 0;
#endif
    return 78;
}
bool Install(List *list)
{
    const auto last = Highest(list);
    if (!last)
        return false;
    auto **table = *reinterpret_cast<void ***>(list);
    if (installed)
    {
        for (auto *p : patches)
            if (p->index <= last && p->target != table[p->index])
                return false;
        return true;
    }
    if (DetourTransactionBegin() != NO_ERROR)
        return false;
    bool ok = DetourUpdateThread(GetCurrentThread()) == NO_ERROR;
    for (auto *p : patches)
    {
        if (p->index > last)
            continue;
        p->target = p->original = table[p->index];
        for (auto *prior : patches)
        {
            if (prior == p)
                break;
            if (prior->target == p->target)
                ok = false;
        }
        if (!ok || DetourAttach(&p->original, p->hook) != NO_ERROR)
        {
            ok = false;
            break;
        }
    }
    if (ok)
        installed = DetourTransactionCommit() == NO_ERROR;
    else
        DetourTransactionAbort();
    if (!installed)
        for (auto *p : patches)
            p->target = p->original = nullptr;
    return installed;
}
void Enroll(List *list)
{
    std::lock_guard lock(installMutex);
    if (!Install(list))
        return;
    if (auto *watch = Find(list))
    {
        watch->epoch = epoch.load();
        watch->b.known = watch->b.sawReset = false;
        return;
    }
    for (auto &slot : slots)
        if (!slot.list.load(std::memory_order_acquire))
        {
            constexpr GUID id{0xe07e2ae2, 0xf62d, 0x4c89, {0x90, 0xb4, 0xf9, 0x91, 0xf1, 0x22, 0x73, 0xf2}};
            ComPtr<Watch> watch;
            watch.Attach(new Watch);
            if (!watch->Init(list) || FAILED(list->SetPrivateDataInterface(id, watch.Get())))
                return;
            watch->slot = &slot;
            watch->observed = list;
            watch->epoch = epoch.load();
            slot.watch = watch.Get();
            slot.list.store(list, std::memory_order_release);
            enrollmentRevision.fetch_add(1, std::memory_order_release);
            return;
        }
}
} // namespace
void ResetNative(List *list, ID3D12PipelineState *initial) noexcept
{
    if (!list || enrollmentRevision.load(std::memory_order_acquire) == 1) return;
    if (auto *watch = Find(list))
    {
        Observe<10>(*watch, initial);
        ExternalBatch::Submissions().Reset(watch->observed);
    }
}
void Reset(ID3D12CommandList *list, ID3D12PipelineState *initial) noexcept
{
    if (!list || enrollmentRevision.load(std::memory_order_acquire) == 1) return;
    auto *watch = Find(list);
    ComPtr<List> canonical;
    if (!watch)
    {
        canonical = ExternalIdentity::Resolve<List>(list);
        if (!canonical || canonical.Get() == list) return;
        watch = Find(canonical.Get());
    }
    if (!watch) return;
    Observe<10>(*watch, initial);
    ExternalBatch::Submissions().Reset(watch->observed);
}
std::optional<Reason> Blocked(List *list, unsigned *blockingBindingSlot) noexcept
{
    if (blockingBindingSlot) *blockingBindingSlot = 0;
    if (!list || recording || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return Reason::ListUnobserved;
    auto *watch = Find(list);
    if (!watch || watch->epoch != epoch.load(std::memory_order_acquire))
    {
        try
        {
            Enroll(list);
        }
        catch (...)
        {
        }
        watch = Find(list);
        if (!watch || watch->epoch != epoch.load(std::memory_order_acquire)) return Reason::ListUnobserved;
    }
    if (!watch->b.sawReset) return Reason::ExternalResetPending;
    if (!watch->b.known || watch->b.predicated)
    {
        if (blockingBindingSlot) *blockingBindingSlot = watch->b.known ? 55 : watch->b.firstUnknownSlot;
        return Reason::ExternalBindingsUnknown;
    }
    if (watch->b.renderPass) return Reason::ExternalRenderPass;
    if (watch->b.queries.Active()) return Reason::ExternalQuery;
    return std::nullopt;
}
std::optional<D3D12_RESOURCE_STATES> InputReadState(List *list, ID3D12Resource *resource) noexcept
{
    if (!list || !resource) return std::nullopt;
    auto *watch = Find(list);
    if (watch && watch->epoch == epoch.load() && watch->b.known && watch->b.sawReset)
        for (const auto &input : watch->inputs) if (input.resource.Get() == resource) return input.state;
    return std::nullopt;
}
bool WithRestoredState(List *list, Record record, void *context) noexcept
{
    if (!record || !Ready(list))
        return false;
    auto *watch = Find(list);
    recording = list;
    struct Restore
    {
        Watch &watch;
        List *list;
        ~Restore()
        {
            watch.Restore(list);
            recording = nullptr;
        }
    } restore{*watch, list};
    try
    {
        return record(list, context);
    }
    catch (...)
    {
        return false;
    }
}
void Unhook() noexcept
{
    std::lock_guard lock(installMutex);
    if (!installed || DetourTransactionBegin() != NO_ERROR)
        return;
    bool ok = DetourUpdateThread(GetCurrentThread()) == NO_ERROR;
    for (auto *p : patches)
        if (p->target && DetourDetach(&p->original, p->hook) != NO_ERROR)
            ok = false;
    if (!ok)
    {
        DetourTransactionAbort();
        return;
    }
    if (DetourTransactionCommit() == NO_ERROR)
    {
        epoch.fetch_add(1, std::memory_order_release);
        installed = false;
        for (auto *p : patches)
            p->target = p->original = nullptr;
    }
}
} // namespace HoYoShade::ExternalState
