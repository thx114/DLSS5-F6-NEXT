#pragma once

#include "ZzmiMesh.h"
#include "ZzmiBufferRanges.h"
#include "ZzmiCpuTiming.h"
#include "ZzmiSkinPlayback.h"
#include <runtime/PipelineTiming.h>
#include <algorithm>
#include <atomic>
#include <mutex>

namespace zzmi
{
using Microsoft::WRL::ComPtr;

template<class Value, PrivateLookup Kind = PrivateLookup::Other> class PrivateValue final : public IUnknown
{
    std::atomic<ULONG> refs_{1};
public:
    Value value;
    template<class... Args> explicit PrivateValue(Args&&... args) : value(std::forward<Args>(args)...) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override
    {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown) return E_NOINTERFACE;
        *out = static_cast<IUnknown*>(this); AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { const auto refs = --refs_; if (!refs) delete this; return refs; }
    static ComPtr<PrivateValue> Get(ID3D12Object* object, REFGUID key) noexcept
    {
        ComPtr<PrivateValue> result;
        if (!object) return result;
        IUnknown* value = nullptr; UINT bytes = sizeof(value);
        const bool found = SUCCEEDED(object->GetPrivateData(key, &bytes, &value)) && value;
        CpuTiming::Scope::ObservePrivateLookup(Kind, found);
        if (found) result.Attach(static_cast<PrivateValue*>(value));
        return result;
    }
    template<class... Args> static ComPtr<PrivateValue> Put(ID3D12Object* object, REFGUID key, Args&&... args)
    {
        ComPtr<PrivateValue> result; result.Attach(new PrivateValue(std::forward<Args>(args)...));
        if (FAILED(object->SetPrivateDataInterface(key, result.Get()))) result.Reset();
        return result;
    }
};

struct QueueTimeline
{
    ComPtr<ID3D12Fence> fence;
    UINT64 issued = 0, checked = 0, completed = 0;
};
using QueueCompletion = PrivateValue<QueueTimeline>;

// An allocator epoch owns executable command memory. A list Reset can reuse
// the list while its old command memory is still running on another queue.
struct Epoch
{
    struct Execution
    {
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<QueueCompletion> timeline;
        UINT64 target = 0;
    };
    std::array<Execution, 8> uses{};
    std::vector<std::shared_ptr<const MeshPackage>> meshes;
    std::vector<std::shared_ptr<const MeshVariant>> materials;
    std::vector<std::shared_ptr<SkinPacket>> skinPackets;
    std::shared_ptr<SkinPreparation> skinPreparation;
    SkinEpochPages skinPages;
    std::atomic<bool> closed{false};
    unsigned submitting = 0;
    bool uncertain = false;
};
struct AllocatorSeat
{
    std::shared_ptr<Epoch> epoch = std::make_shared<Epoch>();
    ~AllocatorSeat() { epoch->closed.store(true, std::memory_order_release); }
};
struct Recording
{
    std::shared_ptr<Epoch> epoch;
    std::weak_ptr<BufferSource> source;
    ViewIssue issue = ViewIssue::NoBinding;
    D3D12_INDEX_BUFFER_VIEW ib{};
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    std::array<D3D12_VERTEX_BUFFER_VIEW, 8> vertices{};
    unsigned known = 0;
    std::weak_ptr<const MeshPackage> package;
    std::weak_ptr<const MeshVariant> variant;
    UINT64 captureToken;
    std::shared_ptr<const DrawPreview> preview;
    std::shared_ptr<const VertexPipeline> vertexPipeline;
    struct BufferEvent
    {
        UINT64 copySource = 0, destinationOffset = 0, bytes = 0;
        bool copied = false, transition = false;
        D3D12_RESOURCE_STATES before{}, after{};
    };
    std::map<UINT64, BufferEvent> bufferEvents;
    std::uint32_t indexKey = 0;
    struct MaterialState
    {
        ID3D12RootSignature* graphics = nullptr;
        ID3D12RootSignature* compute = nullptr;
        ID3D12DescriptorHeap* views = nullptr;
        ID3D12DescriptorHeap* samplers = nullptr;
        std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 64> graphicsTables{}, computeTables{};
        std::uint64_t graphicsSet = 0, computeSet = 0;
        MaterialLayout layout;
        std::shared_ptr<const VolatileMaterialLayout> volatileLayout;
        unsigned reflected = 0;
        bool heapsKnown = false, computeKnown = true, skinRoot = false, readOnlyGraphics = false;
        std::weak_ptr<SkinDescriptorHeap> skinHeap;

        void BindComputeRoot(ID3D12RootSignature* signature) noexcept
        {
            // A redundant bind preserves tables, including ones we lost track of.
            if (!signature || (compute && signature != compute)) computeKnown = true;
            if (signature != compute) computeSet = 0;
            compute = signature;
        }
    };
    std::unique_ptr<MaterialState> bindings;
    std::vector<SkinEvent> skinEvents;
    bool skin = false, producer = false, skinCoverageLost = false;
    bool used = false, hasSkinPackets = false;
    Recording(std::shared_ptr<Epoch> owner, const std::shared_ptr<const MeshPackage>& mesh, UINT64 token, std::shared_ptr<const DrawPreview> selected)
        : epoch(std::move(owner)), package(mesh), variant(mesh ? mesh->variant.load() : nullptr), captureToken(token), preview(std::move(selected))
    {
        skin = mesh && mesh->skinning;
        if (mesh && (mesh->hasTextures || skin)) bindings = std::make_unique<MaterialState>();
    }
    void Invalidate(bool cleared = false)
    {
        source.reset(); ib = {}; issue = ViewIssue::NoBinding; topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
        known = 0; vertexPipeline.reset(); bufferEvents.clear(); producer = false;
        if (bindings) { *bindings = {}; bindings->computeKnown = cleared; }
    }
    template<class Event> void NoteSkin(Event&& event) noexcept
    {
        if (!skin || skinCoverageLost) return;
        try { skinEvents.emplace_back(std::forward<Event>(event)); }
        catch (...) { skinCoverageLost = true; }
    }
};

class Record
{
    static constexpr GUID RecordingId{0x288baeb1,0xf88b,0x48af,{0x92,0x24,0xf2,0xc2,0x43,0x15,0x32,0x87}};
    inline static std::atomic<std::uint64_t> session_{1};

public:
    struct Snapshot
    {
        Recording value;
        ID3D12Object* const identity;
        const std::uint64_t session;
        std::atomic<bool> published{false};

        template<class... Args> explicit Snapshot(ID3D12Object* owner, Args&&... args)
            : value(std::forward<Args>(args)...), identity(owner), session(session_.load(std::memory_order_acquire)) {}
    };

private:
    struct Attachment
    {
        const std::shared_ptr<Snapshot> slot;
        explicit Attachment(const std::shared_ptr<Snapshot>& value) noexcept : slot(value) {}
        ~Attachment() { slot->published.store(false, std::memory_order_release); }
    };
    using Storage = PrivateValue<Attachment, PrivateLookup::Record>;
    struct Cache
    {
        ID3D12Object* identity = nullptr;
        std::weak_ptr<Snapshot> slot;
    };
    static Cache& Local() noexcept { static thread_local Cache cache; return cache; }
    static bool Current(const Snapshot& slot) noexcept
    {
        return slot.session == session_.load(std::memory_order_acquire) && slot.published.load(std::memory_order_acquire);
    }

public:
    static void AdvanceSession() noexcept { session_.fetch_add(1, std::memory_order_acq_rel); }

    template<class... Args> static std::shared_ptr<Snapshot> Put(ID3D12Object* list, bool cacheable, Args&&... args)
    {
        auto slot = std::make_shared<Snapshot>(cacheable ? list : nullptr, std::forward<Args>(args)...);
        return Storage::Put(list, RecordingId, slot) ? std::move(slot) : nullptr;
    }

    static std::shared_ptr<Snapshot> Get(ID3D12Object* list) noexcept
    {
        const auto attached = Storage::Get(list, RecordingId);
        if (!attached || !attached->value.slot->published.load(std::memory_order_acquire)) return {};
        return attached->value.slot;
    }

    static std::shared_ptr<Snapshot> GetForRecording(ID3D12Object* list) noexcept
    {
        auto& local = Local();
        if (list && local.identity == list)
        {
            if (auto slot = local.slot.lock(); slot && Current(*slot))
            {
                CpuTiming::Scope::ObserveRecordCacheHit();
                return slot;
            }
            local = {};
        }
        auto slot = Get(list);
        if (slot && slot->identity == list && Current(*slot)) local = {list, slot};
        return slot;
    }

    static void Clear(ID3D12Object* list) noexcept
    {
        auto& local = Local();
        if (local.identity == list)
        {
            if (const auto slot = local.slot.lock()) slot->published.store(false, std::memory_order_release);
            local = {};
        }
        if (FAILED(list->SetPrivateData(RecordingId, 0, nullptr)))
            if (const auto slot = Get(list)) slot->published.store(false, std::memory_order_release);
    }
};

class Retirement
{
    static constexpr size_t MaxEpochs = 256;
    static constexpr GUID TimelineId{0xae28d9c7,0xf87c,0x41fd,{0xb1,0xea,0xe9,0x1f,0x7b,0x6a,0x88,0x8b}};
    std::mutex mutex_;
    std::vector<std::shared_ptr<Epoch>> epochs_;
    UINT64 collection_ = 0;
    bool halted_ = false;
    SkinPagePool pages_;

    ComPtr<QueueCompletion> Timeline(ID3D12CommandQueue* queue)
    {
        if (!queue) return {};
        auto timeline = QueueCompletion::Get(queue, TimelineId);
        if (timeline) return timeline;
        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12Fence> fence;
        if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return {};
        return QueueCompletion::Put(queue, TimelineId, QueueTimeline{std::move(fence)});
    }

    void Track(const std::shared_ptr<Epoch>& epoch)
    {
        epochs_.push_back(epoch);
        outstanding.store(static_cast<unsigned>(epochs_.size()), std::memory_order_release);
    }

public:
    using Ticket = std::vector<std::shared_ptr<Epoch>>;
    std::atomic<unsigned> outstanding{0};
    std::atomic<UINT64> submitted{0}, completed{0}, signals{0};
    SkinPagePool& Pages() noexcept { return pages_; }
    bool Retain(const std::shared_ptr<Epoch>& epoch, const std::shared_ptr<const MeshPackage>& mesh,
                const std::shared_ptr<const MeshVariant>& material = {})
    {
        std::lock_guard lock(mutex_);
        if (halted_ || epoch->closed.load()) return false;
        if (epoch->meshes.empty())
        {
            if (epochs_.size() >= MaxEpochs) return false;
            epoch->meshes.push_back(mesh);
            try { Track(epoch); }
            catch (...) { epoch->meshes.pop_back(); throw; }
        }
        if (std::find(epoch->meshes.begin(), epoch->meshes.end(), mesh) == epoch->meshes.end())
            epoch->meshes.push_back(mesh);
        if (material && std::find(epoch->materials.begin(), epoch->materials.end(), material) == epoch->materials.end())
            epoch->materials.push_back(material);
        return true;
    }
    void RetainPacket(const std::shared_ptr<Epoch>& epoch, const std::shared_ptr<SkinPacket>& packet)
    {
        std::lock_guard lock(mutex_);
        epoch->skinPackets.push_back(packet);
    }
    bool RetainPreparation(Ticket& ticket, const std::shared_ptr<const MeshPackage>& mesh,
                           const std::shared_ptr<SkinPreparation>& preparation)
    {
        auto epoch = std::make_shared<Epoch>();
        epoch->meshes.push_back(mesh);
        epoch->skinPreparation = preparation;
        std::lock_guard lock(mutex_);
        if (halted_ || epochs_.size() >= MaxEpochs) return false;
        ticket.push_back(epoch);
        try { Track(epoch); }
        catch (...) { ticket.pop_back(); throw; }
        ++epoch->submitting;
        epoch->closed.store(true);
        return true;
    }
    void Reserve(Ticket& ticket, const std::shared_ptr<Epoch>& epoch)
    {
        if (std::find(ticket.begin(), ticket.end(), epoch) != ticket.end()) return;
        std::lock_guard lock(mutex_);
        if (epoch->closed.load(std::memory_order_acquire)) return;
        ticket.push_back(epoch);
        ++epoch->submitting;
    }
    void Unknown() noexcept { std::lock_guard lock(mutex_); halted_ = true; for (auto& epoch : epochs_) epoch->uncertain = true; }
    void Signal(ID3D12CommandQueue* queue, const Ticket& ticket) noexcept
    {
        if (ticket.empty()) return;
        std::lock_guard lock(mutex_);
        ComPtr<QueueCompletion> timeline;
        UINT64 target = 0;
        try
        {
            timeline = Timeline(queue);
            if (timeline)
            {
                const auto next = ++timeline->value.issued;
                if (SUCCEEDED(queue->Signal(timeline->value.fence.Get(), next)))
                {
                    target = next;
                    ++signals;
                }
            }
        }
        catch (...) {}
        for (const auto& epoch : ticket)
        {
            --epoch->submitting;
            auto use = std::find_if(epoch->uses.begin(), epoch->uses.end(), [queue](const auto& item) { return item.queue.Get() == queue; });
            if (use == epoch->uses.end())
                use = std::find_if(epoch->uses.begin(), epoch->uses.end(), [](const auto& item) { return !item.queue; });
            if (use != epoch->uses.end() && target)
            {
                *use = {queue, timeline, target};
                ++submitted;
            }
            else epoch->uncertain = halted_ = true;
        }
    }
    void Collect(ID3D12Device* device, SkinPageWork* work = nullptr)
    {
        if (!outstanding.load()) return;
        const auto start = work ? HookCpuTiming::Tick() : 0;
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock) return;
        std::array<std::shared_ptr<Epoch>, MaxEpochs> ready;
        ++collection_;
        const auto firstReady = std::partition(epochs_.begin(), epochs_.end(), [&](const auto& epoch) {
            if (!epoch->closed.load() || epoch->submitting || epoch->uncertain) return true;
            for (const auto& use : epoch->uses) if (use.queue)
            {
                auto& clock = use.timeline->value;
                if (clock.checked != collection_)
                {
                    clock.completed = clock.fence->GetCompletedValue();
                    clock.checked = collection_;
                }
                if (clock.completed == UINT64_MAX || clock.completed < use.target) return true;
            }
            return false;
        });
        const auto end = std::move(firstReady, epochs_.end(), ready.begin());
        epochs_.erase(firstReady, epochs_.end());
        outstanding.store(static_cast<unsigned>(epochs_.size()));
        lock.unlock();

        if (device && std::any_of(ready.begin(), end, [&](const auto& epoch) { return pages_.HasPages(epoch->skinPages); }) &&
            FAILED(device->GetDeviceRemovedReason())) device = nullptr;
        for (auto entry = ready.begin(); entry != end; ++entry)
        {
            auto& epoch = *entry;
            ID3D12CommandQueue* timingQueue = nullptr;
            for (const auto& use : epoch->uses)
                if (use.queue) { timingQueue = use.queue.Get(); break; }
            if (timingQueue)
            {
                ++completed;
                double gpuMs = 0.0;
                if (epoch->skinPreparation)
                    gpuMs += epoch->skinPreparation->ReadTimestampMs(timingQueue);
                for (const auto& packet : epoch->skinPackets)
                    if (packet && packet->preparation)
                        gpuMs += packet->preparation->ReadTimestampMs(timingQueue);
                if (gpuMs > 0.0) PipelineTiming::PublishStage(PipelineTiming::Stage::ModGpu, gpuMs);
            }
            epoch->uses = {};
            epoch->skinPreparation.reset(); epoch->skinPackets.clear();
            pages_.Recycle(epoch->skinPages, device, work);
            epoch->materials.clear(); epoch->meshes.clear();
            epoch.reset();
        }
        if (work) work->collectTicks += HookCpuTiming::Span(start, HookCpuTiming::Tick());
    }
};
}
