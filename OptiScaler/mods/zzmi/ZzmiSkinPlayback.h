#pragma once

#include "ZzmiSkinBindings.h"
#include "ZzmiSkinPages.h"
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <variant>
#include <vector>

namespace zzmi
{
struct PooledSkinBuffer
{
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    ID3D12Device* device = nullptr;
    UINT bytes = 0;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    bool recyclable = true;
};

struct SkinDispatch
{
    std::weak_ptr<SkinDescriptorHeap> heap;
    UINT64 inputs, output;
    UINT groups;
};

struct SkinWrite
{
    // Zero also covers an operation whose affected buffers cannot be identified.
    UINT64 serial = 0;
};

struct SkinStream
{
    std::shared_ptr<PooledSkinBuffer> buffer;
    D3D12_VERTEX_BUFFER_VIEW view{};
};

struct SkinPreparation
{
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> queryHeap;
    Microsoft::WRL::ComPtr<ID3D12Resource> queryReadback;
    ID3D12Device* device = nullptr;
    bool closed = false;
    bool timestampBegan = false;
    bool timestampResolved = false;
    std::vector<std::shared_ptr<PooledSkinBuffer>> buffers;

    void BeginTimestamp() noexcept
    {
        if (!list || !queryHeap || !queryReadback) return;
        list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        timestampBegan = true;
    }

    void EndAndResolveTimestamp() noexcept
    {
        if (!timestampBegan || !list || !queryHeap || !queryReadback) return;
        list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, queryReadback.Get(), 0);
        timestampResolved = true;
    }

    double ReadTimestampMs(ID3D12CommandQueue* queue) noexcept
    {
        if (!timestampResolved || !queryReadback || !queue) return 0.0;
        timestampResolved = false;
        UINT64 freq = 0;
        if (FAILED(queue->GetTimestampFrequency(&freq)) || !freq) return 0.0;
        constexpr D3D12_RANGE readRange{0, 2 * sizeof(UINT64)};
        constexpr D3D12_RANGE writeRange{0, 0};
        void* mapped = nullptr;
        if (FAILED(queryReadback->Map(0, &readRange, &mapped)) || !mapped) return 0.0;
        const auto* ticks = static_cast<const UINT64*>(mapped);
        const UINT64 t0 = ticks[0], t1 = ticks[1];
        queryReadback->Unmap(0, &writeRange);
        if (!t0 || t1 < t0) return 0.0;
        return static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(freq);
    }
};

struct SkinMaterial
{
    std::shared_ptr<const VolatileMaterialLayout> layout;
    std::weak_ptr<SkinDescriptorHeap> source;
    std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 64> originalTables{};
    std::shared_ptr<SkinMaterialPage> descriptors;
    UINT increment = 0;
    struct Binding
    {
        UINT offset;
        std::array<ID3D12Resource*, PixelSlots> textures;
    };
    std::map<gimi::Id, Binding> palettes;

    bool Refresh(ID3D12Device* device, SkinDescriptors& tracker) const
    {
        const auto heap = source.lock();
        if (!heap || !descriptors) return false;
        for (const auto& [id, palette] : palettes)
            if (!tracker.CopyMaterial(device, *heap, descriptors->heap.Get(), *layout, originalTables, palette.offset, palette.textures))
                return false;
        return true;
    }
};

struct SkinPacket
{
    struct Header { UINT original = 1, replacement = 0; D3D12_DRAW_INDEXED_ARGUMENTS args{}; };
    const MeshPart* part;
    std::pair<std::uint32_t, std::uint32_t> shaders;
    UINT64 sourceSerial;
    std::weak_ptr<BufferSource> source, previous, index;
    D3D12_VERTEX_BUFFER_VIEW originalVertex, previousVertex;
    D3D12_INDEX_BUFFER_VIEW originalIndex;
    struct Streams { std::shared_ptr<SkinStream> current, previous; };
    bool motion = false;
    std::unique_ptr<SkinMaterial> material;
    std::shared_ptr<SkinArgumentPage> indirect;
    UINT indirectBase = 0;
    unsigned char* mapped = nullptr;
    std::vector<Streams> streams;
    std::shared_ptr<SkinPreparation> preparation;

    template<class T> void Store(UINT offset, const T& value) noexcept { std::memcpy(mapped + offset, &value, sizeof(value)); }
    UINT ViewBytes() const noexcept { return (motion ? 2u : 1u) * sizeof(D3D12_VERTEX_BUFFER_VIEW); }
    UINT Offset(UINT draw) const noexcept { return sizeof(Header) + draw * (ViewBytes() + sizeof(D3D12_DRAW_INDEXED_ARGUMENTS)); }
    void Fallback() noexcept
    {
        const std::array<UINT, 2> counts{1, 0};
        Store(0, counts);
        streams.clear();
        preparation.reset();
    }
    void Activate(std::vector<Streams> ready) noexcept
    {
        streams = std::move(ready);
        for (UINT draw = 0; draw < streams.size(); ++draw)
        {
            Store(Offset(draw), streams[draw].current->view);
            if (motion) Store(Offset(draw) + sizeof(D3D12_VERTEX_BUFFER_VIEW), streams[draw].previous->view);
        }
        const std::array<UINT, 2> counts{0, streams.empty() ? 0u : 1u};
        Store(0, counts);
    }
};

using SkinEvent = std::variant<SkinDispatch, SkinWrite, std::weak_ptr<SkinPacket>>;

class SkinPlayback
{
    std::mutex boundaryMutex_;
    ID3D12CommandQueue* boundaryQueue_ = nullptr;
    UINT64 boundaryFrame_ = 0;

public:
    struct Pose
    {
        std::weak_ptr<BufferSource> output, palette;
        UINT64 producerList, frame;
        UINT matrixCount;
        std::shared_ptr<PooledSkinBuffer> snapshot;
        using MeshStreams = std::pair<gimi::Id, gimi::Id>;
        std::map<MeshStreams, std::shared_ptr<SkinStream>> streams;
    };
    std::mutex mutex;
    ID3D12CommandQueue* queue = nullptr;
    UINT64 listSerial = 0, frame = 0;
    std::weak_ptr<const MeshPackage> package;
    std::unordered_map<UINT64, Pose> poses;

    void Present(ID3D12CommandQueue* next)
    {
        std::lock_guard lock(boundaryMutex_);
        boundaryQueue_ = next;
        ++boundaryFrame_;
    }
    void Begin(const std::shared_ptr<const MeshPackage>& mesh)
    {
        ID3D12CommandQueue* next;
        UINT64 nextFrame;
        {
            std::lock_guard lock(boundaryMutex_);
            next = boundaryQueue_;
            nextFrame = boundaryFrame_;
        }
        if (frame == nextFrame && package.lock() == mesh) return;
        if (queue != next || package.lock() != mesh) poses.clear();
        queue = next;
        package = mesh;
        frame = nextFrame;
        std::erase_if(poses, [this](const auto& entry) {
            const auto& pose = entry.second;
            return !pose.snapshot || pose.frame + 1 < frame || pose.output.expired();
        });
    }
    void Write(UINT64 serial)
    {
        if (!serial) { poses.clear(); return; }
        poses.erase(serial);
        for (auto& [id, pose] : poses)
        {
            const auto palette = pose.palette.lock();
            if (palette && palette->serial == serial) pose.palette.reset();
        }
    }
};

// Fence-retired scratch pool for native DX12 skinning.
// Buffers and command allocator/list pairs return to the pool ONLY via shared_ptr
// custom deleters after BOTH real D3D12 queue fence retirement (Retirement::Collect)
// AND pose-history eviction drop the last reference. Eliminates per-frame WDDM
// CreateCommittedResource / CreateCommandAllocator stalls and VRAM churn.
class SkinScratchPool final : public std::enable_shared_from_this<SkinScratchPool>
{
    static constexpr size_t MaxPooledBuffers = 48;
    static constexpr UINT64 MaxPooledBytes = 64ull * 1024ull * 1024ull;
    static constexpr size_t MaxPooledPreps = 16;

    struct PrepShell
    {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
        Microsoft::WRL::ComPtr<ID3D12QueryHeap> queryHeap;
        Microsoft::WRL::ComPtr<ID3D12Resource> queryReadback;
    };

    std::mutex mutex_;
    ID3D12Device* device_ = nullptr;
    std::vector<PooledSkinBuffer> freeBuffers_;
    UINT64 pooledBytes_ = 0;
    std::vector<PrepShell> freePreps_;

    void ResetForDeviceLocked(ID3D12Device* device) noexcept
    {
        if (device_ == device) return;
        freeBuffers_.clear();
        pooledBytes_ = 0;
        freePreps_.clear();
        device_ = device;
    }

    void ReturnBuffer(PooledSkinBuffer* raw) noexcept
    {
        if (!raw) return;
        PooledSkinBuffer item = std::move(*raw);
        delete raw;
        if (!item.recyclable || !item.resource || !item.device || !item.bytes) return;
        std::lock_guard lock(mutex_);
        if (device_ != item.device || freeBuffers_.size() >= MaxPooledBuffers ||
            pooledBytes_ + item.bytes > MaxPooledBytes)
            return;
        pooledBytes_ += item.bytes;
        freeBuffers_.push_back(std::move(item));
    }

    void ReturnPrep(SkinPreparation* raw) noexcept
    {
        if (!raw) return;
        const bool canRecycle = raw->closed && raw->allocator && raw->list && raw->device;
        ID3D12Device* ownerDevice = raw->device;
        PrepShell shell;
        if (canRecycle)
        {
            shell.allocator = std::move(raw->allocator);
            shell.list = std::move(raw->list);
            shell.queryHeap = std::move(raw->queryHeap);
            shell.queryReadback = std::move(raw->queryReadback);
        }
        // Release held buffer refs before locking pool mutex to avoid re-entrant lock.
        raw->buffers.clear();
        delete raw;
        if (!canRecycle) return;
        std::lock_guard lock(mutex_);
        if (device_ != ownerDevice || freePreps_.size() >= MaxPooledPreps) return;
        freePreps_.push_back(std::move(shell));
    }

public:
    void Clear() noexcept
    {
        std::vector<PooledSkinBuffer> dropBuffers;
        std::vector<PrepShell> dropPreps;
        {
            std::lock_guard lock(mutex_);
            dropBuffers.swap(freeBuffers_);
            dropPreps.swap(freePreps_);
            pooledBytes_ = 0;
            device_ = nullptr;
        }
    }

    std::shared_ptr<PooledSkinBuffer> AcquireBuffer(ID3D12Device* device, UINT bytes)
    {
        if (!device || !bytes) return {};
        PooledSkinBuffer item;
        bool reused = false;
        {
            std::lock_guard lock(mutex_);
            ResetForDeviceLocked(device);
            for (auto it = freeBuffers_.begin(); it != freeBuffers_.end(); ++it)
            {
                if (it->bytes == bytes)
                {
                    item = std::move(*it);
                    pooledBytes_ = pooledBytes_ >= bytes ? (pooledBytes_ - bytes) : 0;
                    freeBuffers_.erase(it);
                    reused = true;
                    break;
                }
            }
        }
        if (!reused)
        {
            item.resource = SkinBuffer(device, bytes, D3D12_HEAP_TYPE_DEFAULT,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (!item.resource) return {};
            item.device = device;
            item.bytes = bytes;
            item.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        item.recyclable = true;
        std::weak_ptr<SkinScratchPool> weak = shared_from_this();
        return std::shared_ptr<PooledSkinBuffer>(new PooledSkinBuffer(std::move(item)),
            [weak](PooledSkinBuffer* ptr) noexcept {
                if (const auto pool = weak.lock()) pool->ReturnBuffer(ptr);
                else delete ptr;
            });
    }

    template<class CreateListFn, class AllocResetFn, class ListResetFn>
    std::shared_ptr<SkinPreparation> AcquirePreparation(ID3D12Device* device,
        CreateListFn&& createListFn, AllocResetFn&& allocResetFn, ListResetFn&& listResetFn)
    {
        if (!device) return {};
        PrepShell shell;
        bool haveShell = false;
        {
            std::lock_guard lock(mutex_);
            ResetForDeviceLocked(device);
            while (!freePreps_.empty())
            {
                PrepShell candidate = std::move(freePreps_.back());
                freePreps_.pop_back();
                if (SUCCEEDED(allocResetFn(candidate.allocator.Get())) &&
                    SUCCEEDED(listResetFn(candidate.list.Get(), candidate.allocator.Get(), nullptr)))
                {
                    shell = std::move(candidate);
                    haveShell = true;
                    break;
                }
            }
        }
        if (!haveShell)
        {
            if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&shell.allocator))) ||
                FAILED(createListFn(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, shell.allocator.Get(), nullptr,
                                    IID_PPV_ARGS(&shell.list))))
                return {};
            D3D12_QUERY_HEAP_DESC qd{};
            qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            qd.Count = 2;
            if (SUCCEEDED(device->CreateQueryHeap(&qd, IID_PPV_ARGS(&shell.queryHeap))))
            {
                shell.queryReadback = SkinBuffer(device, 2 * sizeof(UINT64), D3D12_HEAP_TYPE_READBACK,
                    D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
                if (!shell.queryReadback) shell.queryHeap.Reset();
            }
        }
        auto* prep = new SkinPreparation();
        prep->allocator = std::move(shell.allocator);
        prep->list = std::move(shell.list);
        prep->queryHeap = std::move(shell.queryHeap);
        prep->queryReadback = std::move(shell.queryReadback);
        prep->device = device;
        std::weak_ptr<SkinScratchPool> weak = shared_from_this();
        return std::shared_ptr<SkinPreparation>(prep, [weak](SkinPreparation* ptr) noexcept {
            if (const auto pool = weak.lock()) pool->ReturnPrep(ptr);
            else delete ptr;
        });
    }
};
}
