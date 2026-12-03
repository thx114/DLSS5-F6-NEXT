#pragma once

#include "ZzmiBufferRanges.h"
#include "ZzmiCpuTiming.h"
#include <runtime/PrivateGraphicsScope.h>
#include <functional>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace zzmi
{
inline constexpr GUID VolatileLayoutId{0xd847ba07,0x0871,0x403e,{0xb3,0x2d,0x8d,0x00,0xb7,0x88,0x00,0xc2}};
inline constexpr GUID SkinRootId{0x8d5ae3b2,0x0f6d,0x4fca,{0x88,0x49,0xf9,0xc8,0x96,0xad,0xd2,0x20}};
inline constexpr GUID ReadOnlyGraphicsRootId{0x83c472b3,0xba3f,0x4a25,{0xae,0xba,0x00,0xcf,0xdf,0x56,0x6f,0x9c}};
inline constexpr UINT SkinProducerCrc = 0xED1F63C4;
inline constexpr UINT BodyVertexStride = 40, MatrixStride = 64;

// ED1F63C4 reads its structured palette at t2 and writes the current IA stream at u0.
inline bool DescribeSkinProducer(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& desc) noexcept
{
    const auto match = [](const auto& layout) {
        if (layout.NumParameters != 2 || layout.NumStaticSamplers || layout.Flags) return false;
        const auto& inputs = layout.pParameters[0];
        const auto& output = layout.pParameters[1];
        if (inputs.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE ||
            output.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE ||
            inputs.ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL || output.ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL ||
            inputs.DescriptorTable.NumDescriptorRanges != 2 || output.DescriptorTable.NumDescriptorRanges != 1) return false;
        const auto at = [](const auto& range, auto type, UINT count, UINT offset) {
            return range.RangeType == type && range.NumDescriptors == count && !range.BaseShaderRegister &&
                !range.RegisterSpace && (range.OffsetInDescriptorsFromTableStart == offset ||
                    range.OffsetInDescriptorsFromTableStart == D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND);
        };
        return at(inputs.DescriptorTable.pDescriptorRanges[0], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0) &&
            at(inputs.DescriptorTable.pDescriptorRanges[1], D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 3) &&
            at(output.DescriptorTable.pDescriptorRanges[0], D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
    };
    switch (desc.Version)
    {
    case D3D_ROOT_SIGNATURE_VERSION_1_0: return match(desc.Desc_1_0);
    case D3D_ROOT_SIGNATURE_VERSION_1_1: return match(desc.Desc_1_1);
    case D3D_ROOT_SIGNATURE_VERSION_1_2: return match(desc.Desc_1_2);
    default: return false;
    }
}

struct SkinBufferView
{
    std::weak_ptr<BufferSource> source;
    UINT64 first = 0;
    UINT count = 0, stride = 0;
    bool writable = false;
};

struct SkinDescriptorHeap
{
    SIZE_T cpu;
    UINT64 gpu;
    UINT count, increment;
    mutable std::mutex mutex;
    std::unordered_map<UINT, SkinBufferView> views;
    static constexpr UINT PageSize = 1024;
    static constexpr UINT RevisionSpan = 64;
    static constexpr UINT MaxProofSpan = 32;
    static constexpr UINT MaxProofPages = 64;
    bool writerCoverage = false;
    UINT proofId = 0, proofPages = 0;
    struct Revision { UINT64 serial = 0, observed = 0; };
    std::vector<Revision> revisions;

    void Revise(UINT first, UINT length, bool known) noexcept
    {
        if (!proofId || !length) return;
        while (length)
        {
            const UINT bit = first % RevisionSpan, chunk = (std::min)(RevisionSpan - bit, length);
            const auto mask = (UINT64_MAX >> (RevisionSpan - chunk)) << bit;
            auto& block = revisions[first / RevisionSpan];
            if (!++block.serial) { proofId = 0; return; }
            if (known) block.observed |= mask; else block.observed &= ~mask;
            first += chunk;
            length -= chunk;
        }
    }

    struct CopyStamp
    {
        UINT64 revision = 0;
        UINT heap = 0, slot = 0;
        bool operator==(const CopyStamp&) const = default;
    };
    struct Page
    {
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
        SIZE_T cpu = 0;
        static_assert(PageSize % 64 == 0);
        std::array<UINT64, PageSize / 64> initialized{};
        std::unique_ptr<std::array<CopyStamp, PageSize>> copies;

        template<class Visit> static bool Words(UINT first, UINT count, Visit visit) noexcept
        {
            while (count)
            {
                const UINT bit = first % 64, length = (std::min)(64u - bit, count);
                const auto mask = (UINT64_MAX >> (64 - length)) << bit;
                if (!visit(first / 64, mask)) return false;
                first += length;
                count -= length;
            }
            return true;
        }
        void Mark(UINT first, UINT count, bool valid) noexcept
        {
            Words(first, count, [&](UINT word, UINT64 mask) {
                if (valid) initialized[word] |= mask; else initialized[word] &= ~mask;
                return true;
            });
        }
        bool Contains(UINT first, UINT count) const noexcept
        {
            return Words(first, count, [&](UINT word, UINT64 mask) { return (initialized[word] & mask) == mask; });
        }
    };
    std::unordered_map<UINT, Page> pages;

    std::optional<UINT> Slot(UINT64 start, UINT64 handle) const noexcept
    {
        if (handle < start) return {};
        const auto delta = handle - start;
        if (delta % increment || delta / increment >= count) return {};
        return static_cast<UINT>(delta / increment);
    }
};

class SkinDescriptors
{
    using Key = std::pair<ID3D12Device*, SIZE_T>;
    mutable std::shared_mutex directoryMutex_;
    std::map<Key, std::weak_ptr<SkinDescriptorHeap>> heaps_;
    UINT nextProofId_ = 0;
    std::atomic<bool> copyProofEnabled_{true};
    std::atomic<std::uint64_t> mirrorAttempts_{0}, mirrorCreated_{0}, mirrorBypassed_{0};
    class MutationLock
    {
        std::unique_lock<std::mutex> lock_;
        DescriptorWork* work_;
        std::int64_t acquired_ = 0;

    public:
        MutationLock(std::mutex& mutex, DescriptorWork* work) : lock_(mutex, std::defer_lock), work_(work)
        {
            const auto start = work_ ? HookCpuTiming::Tick() : 0;
            lock_.lock();
            if (work_)
            {
                acquired_ = HookCpuTiming::Tick();
                work_->lockWaitTicks += HookCpuTiming::Span(start, acquired_);
            }
        }
        ~MutationLock() { if (work_) work_->lockHoldTicks += HookCpuTiming::Span(acquired_, HookCpuTiming::Tick()); }
    };
    class DualMutationLock
    {
        std::unique_lock<std::mutex> first_, second_;
        DescriptorWork* work_;
        std::int64_t acquired_ = 0;

    public:
        DualMutationLock(SkinDescriptorHeap& to, SkinDescriptorHeap* from, DescriptorWork* work) : work_(work)
        {
            auto* first = &to;
            auto* second = from && from != first ? from : nullptr;
            if (second && std::less<const SkinDescriptorHeap*>{}(second, first)) std::swap(first, second);
            first_ = std::unique_lock<std::mutex>(first->mutex, std::defer_lock);
            if (second) second_ = std::unique_lock<std::mutex>(second->mutex, std::defer_lock);
            const auto start = work_ ? HookCpuTiming::Tick() : 0;
            first_.lock();
            if (second) second_.lock();
            if (work_)
            {
                acquired_ = HookCpuTiming::Tick();
                work_->lockWaitTicks += HookCpuTiming::Span(start, acquired_);
            }
        }
        ~DualMutationLock() { if (work_) work_->lockHoldTicks += HookCpuTiming::Span(acquired_, HookCpuTiming::Tick()); }
    };
    struct Location { std::shared_ptr<SkinDescriptorHeap> heap; UINT slot = 0; };
    Location Find(ID3D12Device* device, SIZE_T handle) const
    {
        std::shared_lock lock(directoryMutex_);
        const auto upper = heaps_.upper_bound({device, handle});
        if (upper == heaps_.begin()) return {};
        const auto entry = std::prev(upper);
        if (entry->first.first != device) return {};
        auto heap = entry->second.lock();
        if (heap) if (const auto slot = heap->Slot(heap->cpu, handle)) return {std::move(heap), *slot};
        return {};
    }
    static void Write(SkinDescriptorHeap& heap, UINT slot, const SkinBufferView& view)
    {
        if (view.count) heap.views.insert_or_assign(slot, view);
        else if (!heap.views.empty()) heap.views.erase(slot);
    }
    static auto Stamp(const SkinDescriptorHeap& heap, UINT slot) noexcept
    {
        constexpr auto span = SkinDescriptorHeap::RevisionSpan;
        const auto& block = heap.revisions[slot / span];
        return SkinDescriptorHeap::CopyStamp{block.observed & (UINT64_C(1) << (slot % span)) ? block.serial : 0, heap.proofId, slot};
    }
    // D3D12 only allows descriptor copies from CPU-only heaps. Keep a CPU
    // copy for the lifetime of the shader-visible heap. A package can start
    // using descriptors the game populated before activation or reloading.
    template<class Copy> void WriteMirror(ID3D12Device* device, SkinDescriptorHeap& heap, UINT slot, UINT count,
                                        DescriptorWork* work, Copy copy, bool copying = false,
                                        const SkinDescriptorHeap* source = nullptr, UINT sourceSlot = 0)
    {
        if (!heap.gpu) return;
        PrivateGraphics::DescriptorMirror mirror;
        for (UINT done = 0; done < count;)
        {
            constexpr auto pageSize = SkinDescriptorHeap::PageSize;
            auto& page = heap.pages[(slot + done) / pageSize];
            const auto withinPage = (slot + done) % pageSize;
            const auto length = (std::min)(pageSize - withinPage, count - done);
            const UINT first = sourceSlot + done;
            const auto* proof = length <= SkinDescriptorHeap::MaxProofSpan ? source : nullptr;
            if (proof && page.copies && page.Contains(withinPage, length))
            {
                UINT same = 0;
                for (; same < length; ++same)
                {
                    const auto stamp = Stamp(*proof, first + same);
                    if (!stamp.revision || (*page.copies)[withinPage + same] != stamp) break;
                }
                if (same == length)
                {
                    if (work) work->copyMirrorSkipped += length;
                    done += length;
                    continue;
                }
            }
            if (!page.heap)
            {
                const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, pageSize,
                    D3D12_DESCRIPTOR_HEAP_FLAG_NONE};
                const auto start = work ? HookCpuTiming::Tick() : 0;
                mirror.BeginHeapCreation(&desc);
                const auto result = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&page.heap));
                const bool bypassed = mirror.EndHeapCreation();
                mirrorAttempts_.fetch_add(1, std::memory_order_relaxed);
                if (SUCCEEDED(result) && page.heap)
                {
                    page.cpu = page.heap->GetCPUDescriptorHandleForHeapStart().ptr;
                    mirrorCreated_.fetch_add(1, std::memory_order_release);
                    if (bypassed) mirrorBypassed_.fetch_add(1, std::memory_order_release);
                }
                if (work) work->mirrorPageTicks += HookCpuTiming::Span(start, HookCpuTiming::Tick());
            }
            const bool copied = page.cpu && copy({page.cpu + SIZE_T(withinPage) * heap.increment}, done, length);
            page.Mark(withinPage, length, copied);
            if (copied && proof && !page.copies && heap.proofPages < SkinDescriptorHeap::MaxProofPages &&
                Stamp(*proof, first).revision)
            {
                page.copies.reset(new (std::nothrow) std::array<SkinDescriptorHeap::CopyStamp, pageSize>{});
                if (page.copies) ++heap.proofPages;
            }
            UINT unknown = length;
            if (copied && proof && page.copies)
            {
                unknown = 0;
                for (UINT index = 0; index < length; ++index)
                {
                    const auto stamp = Stamp(*proof, first + index);
                    (*page.copies)[withinPage + index] = stamp;
                    unknown += !stamp.revision;
                }
            }
            else if (page.copies) std::fill_n(page.copies->begin() + withinPage, length, SkinDescriptorHeap::CopyStamp{});
            if (work && copying) work->copyMirrorFallback += unknown;
            if (copied && work) { ++work->mirrorWrites; work->mirrorDescriptors += length; }
            done += length;
        }
    }
public:
    void DisableCopyProof() noexcept { copyProofEnabled_.store(false, std::memory_order_release); }
    struct MirrorTotals { std::uint64_t attempts, created, bypassed; };
    MirrorTotals MirrorHeapTotals() const noexcept
    {
        const auto bypassed = mirrorBypassed_.load(std::memory_order_acquire);
        const auto created = mirrorCreated_.load(std::memory_order_acquire);
        return {mirrorAttempts_.load(std::memory_order_relaxed), created, bypassed};
    }

    void Add(ID3D12Device* device, const std::shared_ptr<SkinDescriptorHeap>& heap, bool writerCoverage = false)
    {
        heap->writerCoverage = writerCoverage;
        if (writerCoverage && !heap->gpu && heap->count <= (1u << 20))
            try { heap->revisions.resize(heap->count / SkinDescriptorHeap::RevisionSpan + 1); }
            catch (const std::bad_alloc&) {}
        std::unique_lock lock(directoryMutex_);
        if (!heap->revisions.empty() && nextProofId_ != UINT_MAX) heap->proofId = ++nextProofId_;
        std::erase_if(heaps_, [](const auto& item) { return item.second.expired(); });
        heaps_.insert_or_assign({device, heap->cpu}, heap);
    }
    template<class Create> void Store(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE cpu, const SkinBufferView& view,
                                      Create create, DescriptorWork* work = nullptr)
    {
        if (work) ++work->createCalls;
        const auto to = Find(device, cpu.ptr);
        if (!to.heap) return;
        const MutationLock lock(to.heap->mutex, work);
        to.heap->Revise(to.slot, 1, true);
        WriteMirror(device, *to.heap, to.slot, 1, work, [&](D3D12_CPU_DESCRIPTOR_HANDLE target, UINT, UINT) {
            create(target);
            return true;
        });
        Write(*to.heap, to.slot, view);
    }
    void Copy(ID3D12Device* device, UINT numDest, const D3D12_CPU_DESCRIPTOR_HANDLE* dest, const UINT* destSizes,
              UINT numSrc, const D3D12_CPU_DESCRIPTOR_HANDLE* src, const UINT* srcSizes, DescriptorWork* work = nullptr)
    {
        if (work) ++work->copyCalls;
        UINT sourceRange = 0, sourceIndex = 0;
        UINT locatedRange = UINT_MAX;
        Location from;
        const auto size = [](const UINT* sizes, UINT index) { return sizes ? sizes[index] : 1u; };
        for (UINT range = 0; range < numDest; ++range)
        {
            const UINT destCount = size(destSizes, range);
            if (!destCount) continue;
            const auto to = Find(device, dest[range].ptr);
            const bool tracked = to.heap && destCount <= to.heap->count - to.slot;
            for (UINT index = 0; index < destCount;)
            {
                while (sourceRange < numSrc && sourceIndex == size(srcSizes, sourceRange))
                {
                    ++sourceRange;
                    sourceIndex = 0;
                }
                if (sourceRange == numSrc) return;
                const UINT sourceCount = size(srcSizes, sourceRange);
                const UINT length = (std::min)(destCount - index, sourceCount - sourceIndex);
                const UINT destOffset = index, sourceOffset = sourceIndex;
                index += length;
                sourceIndex += length;
                if (!tracked) continue;
                const UINT increment = to.heap->increment, destSlot = to.slot + destOffset;
                const SIZE_T sourceBase = src[sourceRange].ptr;
                if (locatedRange != sourceRange)
                {
                    from = Find(device, sourceBase);
                    locatedRange = sourceRange;
                }
                const bool sourceFits = sourceBase && sourceBase <= SIZE_MAX - SIZE_T(sourceCount - 1) * increment &&
                    (!from.heap || sourceCount <= from.heap->count - from.slot);
                const DualMutationLock lock(*to.heap, sourceFits ? from.heap.get() : nullptr, work);
                to.heap->Revise(destSlot, length, sourceFits && (!from.heap || !from.heap->gpu));
                if (work && to.heap->gpu) work->copyMirrorRequested += length;
                const auto* proof = to.heap->writerCoverage && sourceFits && from.heap && !from.heap->gpu && from.heap->proofId &&
                    copyProofEnabled_.load(std::memory_order_acquire) ?
                    from.heap.get() : nullptr;
                WriteMirror(device, *to.heap, destSlot, length, work, [&](D3D12_CPU_DESCRIPTOR_HANDLE target, UINT offset, UINT count) {
                    if (!sourceFits || (from.heap && from.heap->gpu)) return false;
                    device->CopyDescriptorsSimple(count, target, {sourceBase + SIZE_T(sourceOffset + offset) * increment},
                        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                    return true;
                }, true, proof, proof ? from.slot + sourceOffset : 0);
                if (to.heap->views.empty() && (!from.heap || from.heap->views.empty())) continue;
                if (from.heap != to.heap && to.heap->views.size() + (sourceFits && from.heap ? from.heap->views.size() : 0) < length)
                {
                    std::erase_if(to.heap->views, [&](const auto& entry) {
                        return entry.first >= destSlot && entry.first - destSlot < length;
                    });
                    if (sourceFits && from.heap)
                    {
                        const auto first = from.slot + sourceOffset;
                        for (const auto& [slot, view] : from.heap->views)
                            if (slot >= first && slot - first < length) Write(*to.heap, destSlot + (slot - first), view);
                    }
                    continue;
                }
                for (UINT i = 0; i < length; ++i)
                {
                    SkinBufferView value;
                    if (sourceFits && from.heap)
                        if (const auto found = from.heap->views.find(from.slot + sourceOffset + i); found != from.heap->views.end()) value = found->second;
                    Write(*to.heap, destSlot + i, value);
                }
            }
        }
    }
    bool CopyMaterial(ID3D12Device* device, const SkinDescriptorHeap& source, ID3D12DescriptorHeap* destination,
                      const VolatileMaterialLayout& layout, const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 64>& tables,
                      UINT offset, const std::array<ID3D12Resource*, PixelSlots>& textures)
    {
        if (!source.gpu || !layout.size || layout.size > VolatileMaterialLayout::MaxDescriptors) return false;
        std::lock_guard lock(source.mutex);
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, VolatileMaterialLayout::MaxDescriptors> sources;
        std::array<UINT, VolatileMaterialLayout::MaxDescriptors> sizes;
        constexpr auto pageSize = SkinDescriptorHeap::PageSize;
        const UINT increment = source.increment;
        UINT ranges = 0, packed = 0;
        for (unsigned root = 0; root < layout.tables.size(); ++root)
        {
            const auto& table = layout.tables[root];
            if (!table.count) continue;
            const auto first = source.Slot(source.gpu, tables[root].ptr);
            if (!first || table.count > source.count - *first || table.first != packed || table.count > layout.size - packed)
                return false;
            for (UINT copied = 0; copied < table.count;)
            {
                const auto slot = *first + copied;
                const auto withinPage = slot % pageSize;
                const auto length = (std::min)(pageSize - withinPage, table.count - copied);
                const auto page = source.pages.find(slot / pageSize);
                if (page == source.pages.end() || !page->second.cpu || !page->second.Contains(withinPage, length)) return false;
                const D3D12_CPU_DESCRIPTOR_HANDLE handle{page->second.cpu + SIZE_T(withinPage) * increment};
                if (!handle.ptr) return false;
                sources[ranges] = handle;
                sizes[ranges++] = length;
                copied += length;
            }
            packed += table.count;
        }
        if (packed != layout.size) return false;
        const D3D12_CPU_DESCRIPTOR_HANDLE start{destination->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(offset) * increment};
        PrivateGraphics::DescriptorMirror mirror;
        device->CopyDescriptors(1, &start, &layout.size, ranges, sources.data(), sizes.data(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        for (UINT slot = 0; slot < PixelSlots; ++slot)
            if (textures[slot])
                device->CreateShaderResourceView(textures[slot], nullptr, {start.ptr + SIZE_T(layout.pixel[slot] - 1) * increment});
        return true;
    }
    std::array<SkinBufferView, 2> Resolve(const SkinDescriptorHeap& heap, UINT64 inputs, UINT64 output)
    {
        std::lock_guard lock(heap.mutex);
        const auto at = [&](UINT64 handle, UINT offset) -> SkinBufferView {
            if (!heap.gpu) return {};
            const auto slot = heap.Slot(heap.gpu, handle);
            if (!slot || offset >= heap.count - *slot) return {};
            const auto found = heap.views.find(*slot + offset);
            return found == heap.views.end() ? SkinBufferView{} : found->second;
        };
        return {at(inputs, 2), at(output, 0)};
    }
};
}
