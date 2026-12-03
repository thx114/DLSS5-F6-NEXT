#include "ZzmiMaterial.h"
#include "ZzmiReflection.h"
#include "ZzmiShaderParts.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <stdexcept>

namespace zzmi
{
using Microsoft::WRL::ComPtr;
namespace
{
template<class Desc> bool Describe(const Desc& desc, MaterialLayout& out) noexcept
{
    if (!desc.NumParameters || desc.NumParameters > 64 || !desc.pParameters ||
        (desc.Flags & (D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | D3D12_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE |
                       D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS))) return false;
    MaterialLayout layout;
    for (UINT root = 0; root < desc.NumParameters; ++root)
    {
        const auto& param = desc.pParameters[root];
        if (param.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) continue;
        const auto& table = param.DescriptorTable;
        if (!table.NumDescriptorRanges || !table.pDescriptorRanges) return false;
        const auto& first = table.pDescriptorRanges[0];
        if (first.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER) { layout.samplers |= 1ull << root; continue; }
        if (param.ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL || first.BaseShaderRegister >= PixelSlots) return false;
        UINT count = 0;
        for (UINT index = 0; index < table.NumDescriptorRanges; ++index)
        {
            const auto& range = table.pDescriptorRanges[index];
            if (range.RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_SRV || range.RegisterSpace || !range.NumDescriptors ||
                range.BaseShaderRegister != first.BaseShaderRegister + count || range.NumDescriptors > PixelSlots - range.BaseShaderRegister ||
                (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND && range.OffsetInDescriptorsFromTableStart != count)) return false;
            count += range.NumDescriptors;
        }
        const auto slots = ((1u << count) - 1) << first.BaseShaderRegister;
        if (layout.slots & slots) return false;
        layout.slots |= slots; layout.textures |= 1ull << root;
        layout.first[root] = static_cast<unsigned char>(first.BaseShaderRegister); layout.count[root] = static_cast<unsigned char>(count);
    }
    out = layout; return layout.slots != 0;
}

void Check(HRESULT result, const char* message) { if (FAILED(result)) throw std::runtime_error(message); }
}

bool DescribeMaterial(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& desc, MaterialLayout& out) noexcept
{
    if (desc.Version == D3D_ROOT_SIGNATURE_VERSION_1_0) return Describe(desc.Desc_1_0, out);
    if (desc.Version == D3D_ROOT_SIGNATURE_VERSION_1_1) return Describe(desc.Desc_1_1, out);
    if (desc.Version == D3D_ROOT_SIGNATURE_VERSION_1_2) return Describe(desc.Desc_1_2, out);
    return false;
}

template<class Desc> bool DescribeVolatile(const Desc& desc, VolatileMaterialLayout& out) noexcept
{
    constexpr auto unsupported = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
        D3D12_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE | D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS;
    if (!desc.NumParameters || desc.NumParameters > out.tables.size() || !desc.pParameters || (desc.Flags & unsupported)) return false;
    VolatileMaterialLayout layout;
    for (UINT root = 0; root < desc.NumParameters; ++root)
    {
        const auto& param = desc.pParameters[root];
        if (param.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) continue;
        const auto& table = param.DescriptorTable;
        if (!table.NumDescriptorRanges || !table.pDescriptorRanges) return false;
        if (table.pDescriptorRanges[0].RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER)
        {
            layout.samplers |= 1ull << root;
            continue;
        }
        auto& target = layout.tables[root];
        target.first = layout.size;
        layout.views |= 1ull << root;
        for (UINT index = 0; index < table.NumDescriptorRanges; ++index)
        {
            const auto& range = table.pDescriptorRanges[index];
            if (range.RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_SRV && range.RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_CBV) return false;
            if constexpr (requires { range.Flags; })
                if (!(range.Flags & D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE)) return false;
            if (!range.NumDescriptors || range.NumDescriptors > VolatileMaterialLayout::MaxDescriptors - layout.size ||
                (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND &&
                 range.OffsetInDescriptorsFromTableStart != target.count)) return false;
            if (range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV && !range.RegisterSpace &&
                param.ShaderVisibility == D3D12_SHADER_VISIBILITY_PIXEL)
            {
                for (UINT slot = range.BaseShaderRegister, offset = 0; slot < PixelSlots && offset < range.NumDescriptors; ++slot, ++offset)
                {
                    if (layout.pixel[slot]) return false;
                    layout.pixel[slot] = layout.size + offset + 1;
                    layout.slots |= 1u << slot;
                }
            }
            layout.size += range.NumDescriptors;
            target.count += range.NumDescriptors;
        }
    }
    if (!layout.slots) return false;
    out = layout;
    return true;
}

bool DescribeVolatileMaterial(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& desc, VolatileMaterialLayout& out) noexcept
{
    switch (desc.Version)
    {
    case D3D_ROOT_SIGNATURE_VERSION_1_0: return DescribeVolatile(desc.Desc_1_0, out);
    case D3D_ROOT_SIGNATURE_VERSION_1_1: return DescribeVolatile(desc.Desc_1_1, out);
    case D3D_ROOT_SIGNATURE_VERSION_1_2: return DescribeVolatile(desc.Desc_1_2, out);
    default: return false;
    }
}

unsigned ReflectPixelTextures(D3D12_SHADER_BYTECODE shader) noexcept
{
    if (!shader.pShaderBytecode || !shader.BytecodeLength) return 0;
    ShaderReflection reflection(shader);
    D3D12_SHADER_DESC desc{};
    unsigned mask = 0;
    if (!reflection || FAILED(reflection->GetDesc(&desc)) || !desc.BoundResources)
    {
        const auto parts = shader::Inspect({static_cast<const std::uint8_t*>(shader.pShaderBytecode), shader.BytecodeLength});
        const bool parsed = shader::ResourceRanges(parts, [&](UINT type, UINT kind, UINT space, UINT first, UINT last) {
            // PSVResourceType::SRVTyped and DXIL::ResourceKind::Texture2D.
            if (type != 3 || kind != 2 || space || first >= PixelSlots || last >= PixelSlots) return;
            mask |= ((1u << (last - first + 1)) - 1) << first;
        });
        return parsed ? mask : 0;
    }
    if (D3D12_SHVER_GET_TYPE(desc.Version) != D3D12_SHVER_PIXEL_SHADER) return 0;
    for (UINT index = 0; index < desc.BoundResources; ++index)
    {
        D3D12_SHADER_INPUT_BIND_DESC bind{};
        if (FAILED(reflection->GetResourceBindingDesc(index, &bind))) return 0;
        if (bind.Type != D3D_SIT_TEXTURE || bind.Space || bind.Dimension != D3D_SRV_DIMENSION_TEXTURE2D ||
            (bind.ReturnType != D3D_RETURN_TYPE_FLOAT && bind.ReturnType != D3D_RETURN_TYPE_UNORM && bind.ReturnType != D3D_RETURN_TYPE_SNORM) ||
            bind.BindPoint >= PixelSlots || !bind.BindCount || bind.BindCount > PixelSlots - bind.BindPoint) continue;
        mask |= ((1u << bind.BindCount)-1) << bind.BindPoint;
    }
    return mask;
}

struct MaterialUpload::Flight
{
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    std::vector<ComPtr<ID3D12Resource>> owners;
    UINT64 bytes = 0;
    bool uncertain = false;
    explicit Flight(ID3D12Device* owner) : device(owner)
    {
        D3D12_COMMAND_QUEUE_DESC desc{}; desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
        Check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "Create DX12 texture upload queue failed");
        Check(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)), "Create texture upload allocator failed");
        Check(device->CreateCommandList(0, desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "Create texture upload list failed");
        Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "Create texture upload fence failed");
    }
};
struct MaterialUpload::Tracker
{
    std::mutex mutex;
    std::vector<std::unique_ptr<Flight>> flights;
    std::atomic<bool> pending{false};
};
MaterialUpload::Tracker& MaterialUpload::Uploads() { static auto* uploads = new Tracker; return *uploads; }
MaterialUpload::MaterialUpload() = default;
MaterialUpload::~MaterialUpload() = default;

ComPtr<ID3D12Resource> MaterialUpload::Add(ID3D12Device* device, const gimi::detail::DdsImage& image, const std::vector<std::uint8_t>& bytes)
{
    if (!flight_) flight_ = std::make_unique<Flight>(device);
    const auto& texture = image.descriptor;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{texture.Format};
    const auto required = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
    if (!gimi::FloatTextureSampleFormat(texture.Format) || FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) ||
        (support.Support1 & required) != required) throw std::runtime_error("DDS is not a supported float-sampleable DX12 Texture2D");
    D3D12_RESOURCE_DESC desc{}; desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; desc.Width = texture.Width;
    desc.Height = texture.Height; desc.Format = texture.Format; desc.DepthOrArraySize = 1; desc.SampleDesc.Count = 1;
    desc.MipLevels = static_cast<UINT16>(texture.MipLevels);
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layouts(desc.MipLevels);
    std::vector<UINT> rows(desc.MipLevels); std::vector<UINT64> pitches(desc.MipLevels); UINT64 size = 0;
    device->GetCopyableFootprints(&desc, 0, desc.MipLevels, 0, layouts.data(), rows.data(), pitches.data(), &size);
    if (!size || size > (256ull<<20) - flight_->bytes || layouts.size() != image.mips.size()) throw std::runtime_error("DX12 texture upload budget or mip layout exceeded");
    for (size_t mip = 0; mip < image.mips.size(); ++mip)
    {
        const auto& file = image.mips[mip];
        if (pitches[mip] != file.rowPitch || UINT64(rows[mip]) * file.rowPitch != file.slicePitch)
            throw std::runtime_error("DDS and device mip footprints disagree");
    }
    D3D12_HEAP_PROPERTIES heap{}; heap.CreationNodeMask = heap.VisibleNodeMask = 1; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ComPtr<ID3D12Resource> destination, staging;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&destination)), "Allocate DX12 DDS texture failed");
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; desc.Width = size; desc.Height = desc.MipLevels = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; desc.Format = DXGI_FORMAT_UNKNOWN;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)), "Allocate DDS staging failed");
    unsigned char* mapped = nullptr; const D3D12_RANGE noRead{};
    Check(staging->Map(0, &noRead, reinterpret_cast<void**>(&mapped)), "Map DDS staging failed");
    for (UINT mip = 0; mip < layouts.size(); ++mip)
    {
        const auto& file = image.mips[mip]; const auto& layout = layouts[mip];
        for (UINT row = 0; row < rows[mip]; ++row)
            std::memcpy(mapped + layout.Offset + UINT64(row)*layout.Footprint.RowPitch,
                        bytes.data() + file.offset + size_t(row)*file.rowPitch, file.rowPitch);
        D3D12_TEXTURE_COPY_LOCATION from{}, to{}; from.pResource = staging.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = layout; to.pResource = destination.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; to.SubresourceIndex = mip;
        flight_->list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    staging->Unmap(0, nullptr); flight_->bytes += size;
    flight_->owners.push_back(std::move(staging)); flight_->owners.push_back(destination); return destination;
}

ComPtr<ID3D12Fence> MaterialUpload::Submit()
{
    if (!flight_) return {};
    Check(flight_->list->Close(), "Close DDS upload list failed");
    auto& uploads = Uploads(); std::lock_guard lock(uploads.mutex);
    UINT64 total = flight_->bytes;
    for (const auto& pending : uploads.flights) total += pending->bytes;
    if (total > (512ull<<20) || uploads.flights.size() >= 8) throw std::runtime_error("Previous DX12 DDS uploads still own the staging budget");
    auto& current = *uploads.flights.emplace_back(std::move(flight_));
    ID3D12CommandList* lists[]{current.list.Get()}; current.queue->ExecuteCommandLists(1, lists);
    if (FAILED(current.queue->Signal(current.fence.Get(), 1))) { current.uncertain = true; throw std::runtime_error("DDS upload completion unknown; owners retained"); }
    uploads.pending.store(true); return current.fence;
}
bool MaterialUpload::Pending() noexcept { return Uploads().pending.load(std::memory_order_relaxed); }
void MaterialUpload::Collect() noexcept
{
    if (!Pending()) return;
    auto& uploads = Uploads(); std::lock_guard lock(uploads.mutex);
    std::erase_if(uploads.flights, [](auto& flight) {
        if (flight->uncertain) return false;
        const auto done = flight->fence->GetCompletedValue();
        if (done == UINT64_MAX) flight->uncertain = true;
        return done == 1;
    });
    uploads.pending.store(std::any_of(uploads.flights.begin(), uploads.flights.end(), [](const auto& flight) { return !flight->uncertain; }));
}
}
