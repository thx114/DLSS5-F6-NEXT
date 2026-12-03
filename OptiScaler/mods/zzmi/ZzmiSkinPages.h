#pragma once

#include "ZzmiCpuTiming.h"
#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace zzmi
{
inline Microsoft::WRL::ComPtr<ID3D12Resource> SkinBuffer(ID3D12Device* device, UINT bytes,
    D3D12_HEAP_TYPE memory, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
    const D3D12_HEAP_PROPERTIES heap{memory, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    const D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1,
        DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&buffer));
    return buffer;
}

struct SkinMaterialPage
{
    static constexpr UINT StandardCapacity = 1024;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    UINT capacity = 0, used = 0;
    std::uint64_t generation = 0;
};

struct SkinArgumentPage
{
    static constexpr UINT StandardCapacity = 64 * 1024;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    unsigned char* mapped = nullptr;
    UINT capacity = 0, used = 0;
    std::uint64_t generation = 0;
};

class SkinPagePool;
class Retirement;

class SkinEpochPages
{
    friend class SkinPagePool;
    std::mutex mutex_;
    std::vector<std::shared_ptr<SkinMaterialPage>> materials_;
    std::vector<std::shared_ptr<SkinArgumentPage>> arguments_;

    template<class Page, class Acquire>
    std::pair<std::shared_ptr<Page>, UINT> Reserve(std::vector<std::shared_ptr<Page>>& pages, UINT size, Acquire acquire)
    {
        if (!size) return {};
        std::lock_guard lock(mutex_);
        if (pages.empty() || pages.back()->capacity - pages.back()->used < size)
        {
            auto page = acquire();
            if (!page) return {};
            pages.push_back(std::move(page));
        }
        const auto& page = pages.back();
        const auto offset = page->used;
        page->used += size;
        return {page, offset};
    }
};

class SkinPagePool
{
public:
    static constexpr std::size_t Limit = 16;

private:
    friend class Retirement;
    template<class Page> struct Bank
    {
        std::array<std::shared_ptr<Page>, Limit> pages;
        std::size_t count = 0;
    };
    using Materials = Bank<SkinMaterialPage>;
    using Arguments = Bank<SkinArgumentPage>;
    std::mutex mutex_;
    ID3D12Device* device_ = nullptr;
    std::uint64_t generation_ = 0;
    Materials materials_;
    Arguments arguments_;

    template<class Page, class Create>
    std::shared_ptr<Page> Acquire(ID3D12Device* device, UINT size, Bank<Page>& bank, Create create,
                                  std::uint64_t SkinPageWork::* hits, SkinPageWork* work)
    {
        std::uint64_t generation = 0;
        if (size <= Page::StandardCapacity)
        {
            std::lock_guard lock(mutex_);
            if (device == device_)
            {
                generation = generation_;
                if (bank.count)
                {
                    auto page = std::move(bank.pages[--bank.count]);
                    page->used = 0;
                    if (work) ++(work->*hits);
                    return page;
                }
            }
        }
        auto page = std::make_shared<Page>();
        page->capacity = (std::max)(size, Page::StandardCapacity);
        page->generation = generation;
        return create(*page) ? std::move(page) : nullptr;
    }

    template<class Page> void Put(std::vector<std::shared_ptr<Page>>& pages, Bank<Page>& bank,
                                  bool available, SkinPageWork* work) noexcept
    {
        for (auto& page : pages)
        {
            if (available && bank.count < Limit && page->generation == generation_ && page->generation &&
                page.use_count() == 1)
            {
                bank.pages[bank.count++] = std::move(page);
                if (work) ++work->returned;
            }
            else if (work) ++work->discarded;
        }
    }

public:
    void SetDevice(ID3D12Device* device) noexcept
    {
        Materials dropMaterials;
        Arguments dropArguments;
        {
            std::lock_guard lock(mutex_);
            if (device == device_) return;
            device_ = device;
            if (!++generation_) ++generation_;
            std::swap(materials_, dropMaterials);
            std::swap(arguments_, dropArguments);
        }
    }

    template<class CreateHeap>
    auto ReserveMaterial(ID3D12Device* device, SkinEpochPages& owner, UINT size, CreateHeap createHeap,
                         SkinPageWork* work = nullptr)
    {
        return owner.Reserve(owner.materials_, size, [&] {
            return Acquire(device, size, materials_, [&](SkinMaterialPage& page) {
                const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, page.capacity,
                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
                const auto start = work ? HookCpuTiming::Tick() : 0;
                const auto result = createHeap(device, &desc, IID_PPV_ARGS(&page.heap));
                if (work)
                {
                    ++work->materialCreates;
                    work->materialTicks += HookCpuTiming::Span(start, HookCpuTiming::Tick());
                }
                return SUCCEEDED(result) && page.heap;
            }, &SkinPageWork::materialHits, work);
        });
    }

    auto ReserveArguments(ID3D12Device* device, SkinEpochPages& owner, UINT size, SkinPageWork* work = nullptr)
    {
        return owner.Reserve(owner.arguments_, size, [&] {
            return Acquire(device, size, arguments_, [&](SkinArgumentPage& page) {
                const auto start = work ? HookCpuTiming::Tick() : 0;
                page.buffer = SkinBuffer(device, page.capacity, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE,
                                         D3D12_RESOURCE_STATE_GENERIC_READ);
                const D3D12_RANGE noRead{0, 0};
                void* mapped = nullptr;
                if (page.buffer)
                {
                    if (work) ++work->argumentMaps;
                    if (SUCCEEDED(page.buffer->Map(0, &noRead, &mapped))) page.mapped = static_cast<unsigned char*>(mapped);
                }
                if (work)
                {
                    ++work->argumentCreates;
                    work->argumentTicks += HookCpuTiming::Span(start, HookCpuTiming::Tick());
                }
                return page.mapped != nullptr;
            }, &SkinPageWork::argumentHits, work);
        });
    }

    void CancelMaterial(SkinEpochPages& owner, const std::shared_ptr<SkinMaterialPage>& page, UINT offset, UINT size) noexcept
    {
        std::lock_guard lock(owner.mutex_);
        if (!owner.materials_.empty() && owner.materials_.back() == page && page->used == offset + size) page->used = offset;
    }

private:
    bool HasPages(const SkinEpochPages& owner) const noexcept
    {
        return !owner.materials_.empty() || !owner.arguments_.empty();
    }

    void Recycle(SkinEpochPages& owner, ID3D12Device* healthyDevice, SkinPageWork* work) noexcept
    {
        if (!HasPages(owner)) return;
        {
            std::lock_guard lock(mutex_);
            const bool available = healthyDevice && healthyDevice == device_;
            Put(owner.materials_, materials_, available, work);
            Put(owner.arguments_, arguments_, available, work);
        }
        owner.materials_.clear();
        owner.arguments_.clear();
    }
};
}
