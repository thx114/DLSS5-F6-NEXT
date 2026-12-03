#include "MiTextureStream.h"
#include "MiTexturePayload.h"
#include "MiTextureStorage.h"
#include <mods/gimi/GimiConfig.h>
#include <mods/MiWorkLane.h>
#include <runtime/ModuleLifetime.h>
#include <Logger.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <algorithm>
#include <bit>
#include <limits>
#include <utility>

namespace mi::textures
{
const char* ConfigSection(std::wstring_view executable) noexcept
{
    const auto* profile = gimi::runtime::ProfileFor(gimi::runtime::GameFromExecutable(executable));
    return profile ? profile->textureSection : nullptr;
}
namespace
{
using Microsoft::WRL::ComPtr;

constexpr std::uint64_t MiB = 1024ull * 1024;
constexpr std::uint64_t MaxResident = 512 * MiB, Headroom = 384 * MiB;
constexpr std::uint64_t UnusedFrames = 45;
constexpr unsigned MaxDemand = 512;
constinit std::atomic_bool wanted{false}, pending{false};
constinit std::atomic_uint64_t requested{1};
constinit std::atomic<ID3D11DeviceContext*> selectedContext{nullptr};
constinit std::atomic_bool missedBinding{false};
constinit std::atomic_bool anyCandidate{false};

struct Loaded
{
    Views views;
    Payload ownerUpload;
    std::uint64_t readMicros = 0, createMicros = 0;
};
using Clock = std::chrono::steady_clock;
std::uint64_t Since(Clock::time_point start) noexcept
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
}

struct Entry
{
    Views views;
    std::uint64_t last = 0;
    bool failed = false, queued = false;
};

struct Retired
{
    Views views;
    ComPtr<ID3D11Fence> fence;
    std::uint64_t value = 0;
};

struct ViewTag
{
    std::uint32_t asset = InvalidAsset;
    Source source;
};

struct Slot
{
    ComPtr<ID3D11ShaderResourceView> original;
    ViewTag tag;
    ID3D11ShaderResourceView* ready = nullptr;
};

struct Session
{
    std::uint64_t revision = 0, frame = 1, resident = 0, serial = 0;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext4> owner;
    ComPtr<ID3D11Fence> fence;
    ComPtr<IDXGIAdapter3> adapter;
    std::shared_ptr<const Catalog> catalog;
    std::vector<Entry> entries;
    std::array<Slot, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> slots;
    SlotMask active{};
    std::vector<std::uint32_t> demand;
    std::shared_ptr<TextureStorage> storage;
    std::shared_ptr<WorkLane::Task<Loaded>> loading;
    std::uint32_t job = InvalidAsset;
    Clock::time_point requestedAt;
    std::uint64_t reserved = 0, admitAfter = 0;
    bool rescan = true, dirty = false;
    std::atomic_bool inDraw{false};
    DWORD thread = 0;
    unsigned width = 0, height = 0;
    Identify identify = nullptr;
    Authorize authorize = nullptr;
};

struct State
{
    std::mutex requestMutex, ownerMutex;
    Selection selection;
    WorkLane work;
    std::uint64_t indexRevision = 0;
    std::shared_ptr<WorkLane::Task<Catalog>> indexing;
    std::shared_ptr<const Catalog> readyIndex;
    std::unique_ptr<Session> session;
    std::vector<Retired> retired;
    std::shared_ptr<WorkLane::Task<Loaded>> abandoned;
    std::uint64_t abandonedBytes = 0, retiredBytes = 0;
    Statistics stats;
};

State& Store() { static auto* state = new State; return *state; }

bool Exiting() noexcept
{
    return ModuleLifetime::detaching.load(std::memory_order_acquire) ||
           ModuleLifetime::processExitRequested.load(std::memory_order_acquire);
}

std::uint64_t Bit(unsigned slot) noexcept { return 1ull << (slot % 64); }

void ClearSlots(Session& session, bool rescan) noexcept
{
    session.slots = {};
    session.active = {};
    session.rescan = rescan;
    session.dirty = false;
    anyCandidate.store(false, std::memory_order_release);
}

void Remember(Session& session, unsigned slot, ID3D11ShaderResourceView* view)
{
    auto& value = session.slots[slot];
    auto& mask = session.active[slot / 64];
    mask &= ~Bit(slot);
    if (view && value.original.Get() == view && value.tag.source.valid)
    {
        if (value.tag.source.valid->load(std::memory_order_acquire)) mask |= Bit(slot);
        return;
    }
    value = {};
    if (!view) return;
    const auto source = session.identify(session.owner.Get(), view, session.width, session.height);
    if (!source.valid || !source.valid->load(std::memory_order_acquire) || !SupportedSource(source.format)) return;
    const auto asset = session.catalog->Find(source.hash);
    if (asset == InvalidAsset) return;
    value.original = view;
    value.tag = {asset, source};
    value.ready = session.entries[asset].views.For(source.format);
    mask |= Bit(slot);
}

void RefreshDrawable(Session& session)
{
    for (unsigned word = 0; word < session.active.size(); ++word)
        for (auto mask = session.active[word]; mask; mask &= mask - 1)
        {
            const auto slot = word * 64 + std::countr_zero(mask);
            auto& value = session.slots[slot];
            value.ready = session.entries[value.tag.asset].views.For(value.tag.source.format);
        }
    session.dirty = false;
}

void PublishCandidateMask(const Session& session) noexcept
{
    anyCandidate.store((session.active[0] | session.active[1]) != 0, std::memory_order_release);
}

void Synchronize(Session& session)
{
    ClearSlots(session, false);
    std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> actual{};
    session.owner->PSGetShaderResources(0, static_cast<UINT>(actual.size()), actual.data());
    for (unsigned slot = 0; slot < actual.size(); ++slot)
    {
        ComPtr<ID3D11ShaderResourceView> ref;
        ref.Attach(actual[slot]);
        Remember(session, slot, ref.Get());
    }
}

std::uint64_t ConsumerFence(Session& session) noexcept
{
    const auto serial = ++session.serial;
    return session.thread == GetCurrentThreadId() && SUCCEEDED(session.owner->Signal(session.fence.Get(), serial)) ? serial : UINT64_MAX;
}

void Retire(State& state, Session& session, Views& views, std::uint64_t serial)
{
    if (!views.bytes) return;
    if (state.retired.size() == state.retired.capacity()) state.retired.reserve(state.retired.size() + 1);
    state.retired.push_back({std::move(views), session.fence, serial});
    views = {};
    state.retiredBytes += state.retired.back().views.bytes;
    session.resident -= state.retired.back().views.bytes;
}

void Park(State& state)
{
    selectedContext.store(nullptr, std::memory_order_release);
    if (!state.session) return;
    auto& session = *state.session;
    if (session.inDraw.load(std::memory_order_acquire)) return;
    if (session.resident)
    {
        const auto count = std::count_if(session.entries.begin(), session.entries.end(), [](const auto& entry) { return entry.views.bytes != 0; });
        state.retired.reserve(state.retired.size() + count);
        const auto fence = ConsumerFence(session);
        for (auto& entry : session.entries) Retire(state, session, entry.views, fence);
    }
    if (session.loading)
    {
        state.abandonedBytes = session.reserved;
        state.abandoned = std::move(session.loading);
    }
    state.session.reset();
    state.stats.residentBytes = 0;
}

void Collect(State& state)
{
    std::erase_if(state.retired, [&](const Retired& batch) {
        if (batch.value == UINT64_MAX) return false;
        const auto completed = batch.fence->GetCompletedValue();
        if (completed == UINT64_MAX || completed < batch.value) return false;
        state.retiredBytes -= batch.views.bytes;
        return true;
    });
    if (state.abandoned && state.abandoned->Ready())
    {
        state.abandoned.reset();
        state.abandonedBytes = 0;
    }
    state.stats.retiredBytes = state.retiredBytes;
}

std::uint64_t Available(Session& session) noexcept
{
    if (!session.adapter) return MaxResident / 2;
    DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
    if (FAILED(session.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memory))) return 0;
    if (memory.CurrentUsage >= memory.Budget || memory.Budget - memory.CurrentUsage <= Headroom) return 0;
    return memory.Budget - memory.CurrentUsage - Headroom;
}

bool Evict(State& state, Session& session, bool pressure)
{
    Entry* victim = nullptr;
    for (auto& entry : session.entries)
    {
        if (!entry.views.bytes || session.frame - entry.last <= (pressure ? 1 : UnusedFrames)) continue;
        if (!victim || entry.last < victim->last) victim = &entry;
    }
    if (!victim) return false;
    Retire(state, session, victim->views, ConsumerFence(session));
    session.dirty = true;
    ++state.stats.evicted;
    return true;
}

Loaded Load(const AssetFile& file, ID3D11Device* device, const std::shared_ptr<TextureStorage>& storage)
{
    Pause pause;
    Loaded result;
    const auto start = Clock::now();
    if (storage && !Exiting()) result.views = storage->TryLoad(file, device);
    if (result.views.bytes) result.readMicros = Since(start);
    if (result.views.bytes || Exiting()) return result;
    auto data = ReadPayload(file);
    result.readMicros = Since(start);
    if (!device) result.ownerUpload = std::move(data);
    else if (!Exiting())
    {
        const auto creating = Clock::now();
        result.views = CreateViews(device, data);
        result.createMicros = Since(creating);
    }
    return result;
}

std::uint64_t Reservation(const AssetFile& file)
{
    if (gimi::LowerAscii(gimi::PathUtf8(file.path.extension())) == ".png") return MaxPayloadBytes;
    return (file.fileBytes + 65535u) & ~65535ull;
}

void Service(State& state, Session& session)
{
    ++session.frame;
    if (session.loading && session.loading->Ready())
    {
        auto task = std::exchange(session.loading, {});
        const auto asset = session.job;
        auto& entry = session.entries[asset];
        session.job = InvalidAsset;
        try
        {
            auto result = task->Take();
            if (!result.ownerUpload.bytes.empty())
            {
                Pause pause;
                const auto creating = Clock::now();
                result.views = CreateViews(session.device.Get(), result.ownerUpload);
                result.createMicros = Since(creating);
            }
            if (!result.views.bytes) throw std::runtime_error("Texture upload did not complete");
            if (result.views.directStorage) ++state.stats.gpuStorage;
            state.stats.readMicros += result.readMicros;
            state.stats.createMicros += result.createMicros;
            const auto latency = Since(session.requestedAt);
            if (!state.stats.uploaded) state.stats.firstReadyMicros = latency;
            if (state.stats.uploaded < 8 || (result.views.directStorage && state.stats.gpuStorage == 1))
                LOG_INFO("MI texture ready: pid={} revision={} sourceFrame={} asset={} bytes={} read_us={} create_us={} request_us={} backend={} storageFlags={}",
                    GetCurrentProcessId(), session.revision, session.frame, asset, result.views.bytes, result.readMicros, result.createMicros,
                    latency, result.views.directStorage ? "directstorage" : "background", result.views.storageSupport);
            entry.views = std::move(result.views);
            entry.last = session.frame;
            session.resident += entry.views.bytes;
            session.dirty = true;
            ++state.stats.uploaded;
        }
        catch (const std::exception& error)
        {
            entry.failed = true;
            ++state.stats.failed;
            state.stats.message = error.what();
        }
        session.reserved = 0;
    }
    const auto available = Available(session);
    if (available < 32 * MiB && session.resident) Evict(state, session, true);
    if (session.loading || state.abandoned || session.frame < session.admitAfter) return;
    std::erase_if(session.demand, [&](auto id) {
        auto& entry = session.entries[id];
        if (session.frame - entry.last <= UnusedFrames) return false;
        entry.queued = false;
        return true;
    });
    if (session.demand.empty()) return;
    const auto chosen = session.demand.front();
    const auto& asset = session.catalog->assets[chosen];
    const auto size = Reservation(asset);
    if (size > available || session.resident + state.retiredBytes + size > MaxResident)
    {
        Evict(state, session, false);
        return;
    }
    const bool ownerUpload = (session.device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0;
    session.loading = state.work.Submit([asset, device = ownerUpload ? ComPtr<ID3D11Device>{} : session.device,
                                         storage = ownerUpload ? nullptr : session.storage] { return Load(asset, device.Get(), storage); });
    if (session.loading)
    {
        session.entries[chosen].queued = false;
        session.job = chosen;
        session.demand.erase(session.demand.begin());
        session.requestedAt = Clock::now();
        session.reserved = size;
        session.admitAfter = session.frame + (size >= 32 * MiB ? 2 : 1);
        ++state.stats.requests;
    }
}
}

void Configure(Selection selection)
{
    auto& state = Store();
    std::lock_guard lock(state.requestMutex);
    if (state.selection == selection && wanted.load(std::memory_order_acquire) == (selection.enabled && !selection.packs.empty())) return;
    state.selection = std::move(selection);
    requested.fetch_add(1, std::memory_order_acq_rel);
    wanted.store(state.selection.enabled && !state.selection.packs.empty(), std::memory_order_release);
    pending.store(true, std::memory_order_release);
}

bool Enabled() noexcept { return wanted.load(std::memory_order_acquire); }
bool NeedsBoundary() noexcept { return pending.load(std::memory_order_acquire); }
void Stop() noexcept
{
    wanted.store(false, std::memory_order_release);
    requested.fetch_add(1, std::memory_order_acq_rel);
    selectedContext.store(nullptr, std::memory_order_release);
}

Statistics ReadStatistics()
{
    auto& state = Store();
    std::lock_guard lock(state.ownerMutex);
    return state.stats;
}

void Boundary(ID3D11Device* device, ID3D11DeviceContext* context, Gate gate, Identify identify, Authorize authorize) noexcept
{
    if (!NeedsBoundary() || Exiting()) return;
    auto& state = Store();
    std::unique_lock owner(state.ownerMutex, std::try_to_lock);
    if (!owner) return;
    try
    {
        if (state.session && state.session->inDraw.load(std::memory_order_acquire)) return;
        Collect(state);
        const auto revision = requested.load(std::memory_order_acquire);
        if (state.session && (!Enabled() || state.session->revision != revision ||
            (device && (state.session->device.Get() != device || state.session->owner.Get() != context)))) Park(state);
        if (!Enabled())
        {
            std::lock_guard lock(state.requestMutex);
            if (state.indexing && state.indexing->Ready()) state.indexing.reset();
            state.readyIndex.reset();
            if (!Enabled()) pending.store(bool(state.indexing || state.abandoned || !state.retired.empty()), std::memory_order_release);
            return;
        }
        if (!device || !gate.live || !gate.width || !gate.height)
        {
            if (device) { selectedContext.store(nullptr, std::memory_order_release); missedBinding.store(true, std::memory_order_release);
                state.stats.message = "Waiting for covered game DX11 source"; }
            return;
        }
        Selection selection;
        {
            std::lock_guard lock(state.requestMutex);
            if (!Enabled() || revision != requested.load(std::memory_order_relaxed)) return;
            if (!state.session) selection = state.selection;
        }
        if (state.indexing && state.indexing->Ready())
        {
            auto task = std::exchange(state.indexing, {});
            if (state.indexRevision == revision)
            {
                try { state.readyIndex = std::make_shared<Catalog>(task->Take()); }
                catch (const std::exception& error) { state.stats.message = error.what(); }
            }
        }
        if (!state.session)
        {
            if (state.indexRevision != revision)
            {
                if (state.indexing) return;
                state.indexing = state.work.Submit([packs = selection.packs] { return LoadCatalog(ParsePackList(packs)); });
                if (!state.indexing) return;
                state.indexRevision = revision;
                state.readyIndex.reset();
                state.stats = {};
                state.stats.generation = revision;
                state.stats.message = "Indexing texture packs on worker";
                return;
            }
            if (!state.readyIndex || state.abandoned) return;
            auto session = std::make_unique<Session>();
            ComPtr<ID3D11Device5> fenceDevice;
            if (FAILED(device->QueryInterface(IID_PPV_ARGS(&fenceDevice))) ||
                FAILED(context->QueryInterface(IID_PPV_ARGS(&session->owner))) || session->owner.Get() != context ||
                FAILED(fenceDevice->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&session->fence))))
            { state.stats.message = "Original DX11 context has no supported retirement fence"; return; }
            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)))
                adapter.As(&session->adapter);
            session->revision = revision;
            session->device = device;
            session->catalog = state.readyIndex;
            session->entries.resize(session->catalog->assets.size());
            session->demand.reserve(MaxDemand);
            session->identify = identify;
            session->authorize = authorize;
            session->thread = GetCurrentThreadId();
            if (selection.directStorage) session->storage = NewTextureStorage();
            state.session = std::move(session);
            state.stats.mappings = static_cast<unsigned>(state.session->catalog->matches.size());
            state.stats.missing = state.session->catalog->missing;
            state.stats.shadowed = state.session->catalog->shadowed;
            state.stats.message = "Texture index ready; reads begin on visible draw";
            LOG_INFO("MI texture index: pid={} revision={} mappings={} missing={} overlaps={} directstorageRequested={}",
                GetCurrentProcessId(), revision, state.stats.mappings, state.stats.missing, state.stats.shadowed, selection.directStorage);
        }
        auto& session = *state.session;
        if (session.thread != GetCurrentThreadId() || !authorize(context) || revision != requested.load(std::memory_order_acquire))
        { selectedContext.store(nullptr, std::memory_order_release); return; }
        if (session.rescan || missedBinding.exchange(false, std::memory_order_acq_rel) || gate.width != session.width || gate.height != session.height)
        {
            session.width = gate.width;
            session.height = gate.height;
            Synchronize(session);
        }
        Service(state, session);
        if (session.dirty) RefreshDrawable(session);
        PublishCandidateMask(session);
        state.stats.residentBytes = session.resident;
        state.stats.incomingBytes = session.reserved + state.abandonedBytes;
        selectedContext.store(context, std::memory_order_release);
    }
    catch (const std::exception& error) { selectedContext.store(nullptr, std::memory_order_release); state.stats.message = error.what(); }
    catch (...) { selectedContext.store(nullptr, std::memory_order_release); }
}

void Bound(ID3D11DeviceContext* context, UINT first, UINT count, ID3D11ShaderResourceView* const* views) noexcept
{
    if (!count || Internal() || selectedContext.load(std::memory_order_acquire) != context || !context) return;
    auto& state = Store();
    std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (!lock) { missedBinding.store(true, std::memory_order_release); selectedContext.store(nullptr, std::memory_order_release); return; }
    auto& session = state.session;
    if (!session || session->owner.Get() != context || !Enabled()) return;
    if (session->thread != GetCurrentThreadId() || first >= session->slots.size() || count > session->slots.size() - first)
    { ClearSlots(*session, true); selectedContext.store(nullptr, std::memory_order_release); return; }
    for (unsigned index = 0; index < count; ++index) Remember(*session, first + index, views ? views[index] : nullptr);
    PublishCandidateMask(*session);
}

void ResetBindings(ID3D11DeviceContext* context, bool rescan) noexcept
{
    if (Internal() || selectedContext.load(std::memory_order_acquire) != context || !context) return;
    auto& state = Store();
    std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (!lock) { missedBinding.store(true, std::memory_order_release); selectedContext.store(nullptr, std::memory_order_release); return; }
    if (state.session && state.session->owner.Get() == context) ClearSlots(*state.session, rescan);
}

DrawScope::DrawScope(ID3D11DeviceContext* context, Bind bind, bool allowed, SlotMask explicitSlots) noexcept
{
    if (!allowed || !context || !bind || !anyCandidate.load(std::memory_order_acquire) || Internal() ||
        selectedContext.load(std::memory_order_acquire) != context || !Enabled()) return;
    auto& state = Store();
    std::unique_lock lock(state.ownerMutex, std::try_to_lock);
    if (!lock || !state.session) return;
    auto& session = *state.session;
    if (session.inDraw.load(std::memory_order_relaxed) || session.thread != GetCurrentThreadId() || session.owner.Get() != context ||
        requested.load(std::memory_order_acquire) != session.revision || !session.authorize(context)) return;
    context_ = context;
    bind_ = bind;
    for (unsigned word = 0; word < session.active.size(); ++word)
    {
        for (auto mask = session.active[word] & ~explicitSlots[word]; mask; mask &= mask - 1)
        {
            const auto slot = word * 64 + std::countr_zero(mask);
            auto& source = session.slots[slot];
            if (!source.tag.source.valid->load(std::memory_order_acquire))
            { session.active[word] &= ~Bit(slot); continue; }
            auto& entry = session.entries[source.tag.asset];
            if (entry.failed || (!source.ready && entry.views.bytes)) continue;
            if (entry.queued || session.job == source.tag.asset)
            {
                entry.last = session.frame;
                continue;
            }
            ComPtr<ID3D11ShaderResourceView> actual;
            context->PSGetShaderResources(slot, 1, &actual);
            if (actual.Get() != source.original.Get()) continue;
            entry.last = session.frame;
            auto* view = source.ready;
            if (!view)
            {
                if (session.demand.size() < MaxDemand)
                {
                    entry.queued = true;
                    session.demand.push_back(source.tag.asset);
                }
                continue;
            }
            original_[used_++] = {slot, actual.Detach()};
            bind(context_, slot, 1, &view);
        }
    }
    if (used_)
    {
        drawing_ = &session.inDraw;
        drawing_->store(true, std::memory_order_release);
        ++state.stats.draws;
    }
    PublishCandidateMask(session);
}

void DrawScope::Restore() noexcept
{
    if (!used_) return;
    for (unsigned index = 0; index < used_; ++index)
    {
        auto& previous = original_[index];
        bind_(context_, previous.slot, 1, &previous.view);
        previous.view->Release();
    }
    used_ = 0;
    drawing_->store(false, std::memory_order_release);
    drawing_ = nullptr;
}
DrawScope::~DrawScope() { Restore(); }
}

extern "C" __declspec(dllexport) BOOL WINAPI F6MiReadTextureEvidenceV1(mi::textures::Evidence* output) noexcept
{
    if (!output || output->size != sizeof(*output) || output->version != 1) return FALSE;
    try
    {
        const auto stats = mi::textures::ReadStatistics();
        output->revision = stats.generation;
        output->reads = stats.requests;
        output->ready = stats.uploaded;
        output->draws = stats.draws;
        output->gpuStorage = stats.gpuStorage;
        output->residentBytes = stats.residentBytes;
        output->incomingBytes = stats.incomingBytes;
        output->retiredBytes = stats.retiredBytes;
        output->mappings = stats.mappings;
        output->missing = stats.missing;
        return TRUE;
    }
    catch (...) { return FALSE; }
}
