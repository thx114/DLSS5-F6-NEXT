#pragma once

#include <d3d12.h>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace zzmi
{
enum class PipelineOrigin { Graphics, Stream, LibraryGraphics, LibraryStream };
enum class SignatureSource { Unknown, Reflection, ISGN, ISG1 };
enum class BindingSource { Unknown, Reflection, PSV0 };
enum class ViewIssue { None, NoBinding, InvalidFormat, Untracked, OutsideBuffer, Aliased, OwnerChanged, DrawOutsideView };
struct VertexElement
{
    std::string name;
    UINT index, slot, offset;
    DXGI_FORMAT format;
    D3D12_INPUT_CLASSIFICATION classification;
    UINT step;
    int declaredMask = -1, readMask = -1;
};
struct VertexBinding
{
    std::string name;
    UINT type, space, first, count, bufferBytes;
    char registerClass;
};
struct VertexPipeline
{
    struct InputSpan { UINT vertexEnd = 0, instanceEnd = 0; };
    PipelineOrigin origin;
    std::uint32_t shaderHash;
    std::uint32_t pixelHash = 0;
    bool rangePipeline = false;
    SignatureSource signature = SignatureSource::Unknown;
    BindingSource bindings = BindingSource::Unknown;
    std::vector<VertexElement> elements;
    std::vector<VertexBinding> resources;
    std::array<InputSpan, 8> required{};
    unsigned requiredSlots = 0;
    bool spansKnown = false;
};
struct VertexStream
{
    D3D12_GPU_VIRTUAL_ADDRESS address = 0;
    UINT bytes = 0;
    UINT64 resource = 0, offset = 0;
    D3D12_HEAP_TYPE heap{};
    D3D12_RESOURCE_FLAGS flags{};
    bool placed = false;
    ViewIssue issue = ViewIssue::NoBinding;
    UINT64 copySource = 0, copyBytes = 0;
    D3D12_RESOURCE_STATES before{}, after{};
    bool transition = false, fullCopy = false;
    bool operator==(const VertexStream&) const = default;
};
struct VertexDraw
{
    std::shared_ptr<const VertexPipeline> pipeline;
    std::array<VertexStream, 8> streams{};
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    bool operator==(const VertexDraw&) const = default;
};
bool ReadVertexContract(D3D12_SHADER_BYTECODE shader, const D3D12_INPUT_LAYOUT_DESC& layout, PipelineOrigin origin, VertexPipeline& contract);
}
