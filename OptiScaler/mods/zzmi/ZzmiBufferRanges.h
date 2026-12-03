#pragma once

#include "ZzmiCapture.h"
#include "ZzmiMesh.h"
#include <algorithm>
#include <limits>

namespace zzmi
{
struct BufferSource
{
    ID3D12Device* device;
    D3D12_GPU_VIRTUAL_ADDRESS address;
    D3D12_RESOURCE_DESC desc;
    D3D12_HEAP_TYPE heap;
    bool placed;
    UINT64 serial = 0;
    std::atomic<bool> usedBySkin{false};
    std::atomic<UINT64> skinConsumerGeneration{0};
    std::shared_ptr<std::atomic<unsigned>> peers;
    BufferSource(ID3D12Device* owner, UINT64 va, D3D12_RESOURCE_DESC description, D3D12_HEAP_TYPE memory,
                 bool fromHeap, const std::shared_ptr<std::atomic<unsigned>>& group)
        : device(owner), address(va), desc(description), heap(memory), placed(fromHeap), peers(group) { ++*peers; }
    ~BufferSource() { --*peers; }

    void ObserveSkinConsumer(UINT64 generation) noexcept
    {
        auto observed = skinConsumerGeneration.load(std::memory_order_relaxed);
        while (observed < generation &&
               !skinConsumerGeneration.compare_exchange_weak(observed, generation, std::memory_order_relaxed)) {}
    }
};

class BufferRanges
{
    struct Span { UINT64 end; std::vector<std::weak_ptr<BufferSource>> owners; };
    using Spans = std::map<UINT64, Span>;
    std::map<ID3D12Device*, Spans> devices_;
public:
    void Insert(const std::shared_ptr<BufferSource>& source)
    {
        auto& spans = devices_[source->device];
        auto begin = spans.lower_bound(source->address);
        if (begin != spans.begin() && std::prev(begin)->second.end > source->address) --begin;
        auto low = source->address;
        Span merged{source->address + source->desc.Width, {source}};
        auto end = begin;
        for (; end != spans.end() && end->first < merged.end; ++end)
        {
            low = (std::min)(low, end->first);
            merged.end = (std::max)(merged.end, end->second.end);
            for (const auto& weak : end->second.owners)
                if (!weak.expired()) merged.owners.push_back(weak);
        }
        if (begin == end) spans.emplace_hint(begin, low, std::move(merged));
        else if (begin->first == low)
        {
            begin->second = std::move(merged);
            spans.erase(std::next(begin), end);
        }
        else
        {
            spans.emplace_hint(begin, low, std::move(merged));
            spans.erase(begin, end);
        }
    }

    void Prune()
    {
        for (auto& [device, spans] : devices_)
            std::erase_if(spans, [](auto& entry) {
                return std::none_of(entry.second.owners.begin(), entry.second.owners.end(), [](const auto& weak) { return !weak.expired(); });
            });
        std::erase_if(devices_, [](const auto& entry) { return entry.second.empty(); });
    }

    static ViewIssue IndexViewIssue(const D3D12_INDEX_BUFFER_VIEW& view) noexcept
    {
        if (!view.BufferLocation || !view.SizeInBytes) return ViewIssue::NoBinding;
        if (view.Format != DXGI_FORMAT_R16_UINT && view.Format != DXGI_FORMAT_R32_UINT) return ViewIssue::InvalidFormat;
        return ViewIssue::None;
    }

    std::pair<std::shared_ptr<BufferSource>, ViewIssue> Find(ID3D12Device* device, const D3D12_INDEX_BUFFER_VIEW& view) const
    {
        if (const auto issue = IndexViewIssue(view); issue != ViewIssue::None) return {{}, issue};
        return FindBytes(device,view.BufferLocation,view.SizeInBytes);
    }
    std::pair<std::shared_ptr<BufferSource>, ViewIssue> FindBytes(ID3D12Device* device, UINT64 address, UINT bytes) const
    {
        if (!address || !bytes) return {{}, ViewIssue::NoBinding};
        const auto found = devices_.find(device);
        if (found == devices_.end()) return {{}, ViewIssue::Untracked};
        const auto upper = found->second.upper_bound(address);
        if (upper == found->second.begin()) return {{}, ViewIssue::Untracked};
        const auto& span = std::prev(upper)->second;
        if (span.end <= address) return {{}, ViewIssue::Untracked};
        std::shared_ptr<BufferSource> result;
        for (const auto& weak : span.owners)
        {
            auto owner = weak.lock();
            if (!owner || owner->address + owner->desc.Width <= address ||
                (owner->address > address && owner->address - address >= bytes)) continue;
            if (result) return {{}, ViewIssue::Aliased};
            result = std::move(owner);
        }
        if (!result) return {{}, ViewIssue::Untracked};
        if (result->address > address || bytes > result->address + result->desc.Width - address)
            return {{}, ViewIssue::OutsideBuffer};
        return {std::move(result), ViewIssue::None};
    }
};
}
