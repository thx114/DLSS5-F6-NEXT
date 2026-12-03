#include "ZzmiVertexContract.h"
#include "ZzmiReflection.h"
#include "ZzmiShaderParts.h"
#include <mods/MiCrc32c.h>
#include <mods/gimi/GimiFormats.h>
#include <algorithm>
#include <cstring>

namespace zzmi
{
namespace
{
bool DescribeReads(VertexPipeline& result)
{
    std::array<UINT, D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> previousEnd{};
    for (const auto& element : result.elements)
    {
        if (element.slot >= previousEnd.size()) return false;
        auto& end = previousEnd[element.slot];
        const auto bytes = gimi::FormatElementBytes(element.format);
        const auto offset = element.offset == D3D12_APPEND_ALIGNED_ELEMENT ? end : element.offset;
        const auto limit = D3D12_REQ_MULTI_ELEMENT_STRUCTURE_SIZE_IN_BYTES;
        const auto alignment = (std::min)(bytes, 4u);
        end = !bytes || offset > limit || bytes > limit - offset ||
            (element.offset == D3D12_APPEND_ALIGNED_ELEMENT && offset % alignment) ? UINT_MAX : offset + bytes;
        if (element.declaredMask == 0 || element.readMask == 0) continue;
        if (end == UINT_MAX || element.slot >= result.required.size()) return false;
        auto& span = result.required[element.slot];
        if (element.classification == D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA) span.vertexEnd = (std::max)(span.vertexEnd, end);
        else if (element.classification == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA) span.instanceEnd = (std::max)(span.instanceEnd, end);
        else return false;
        result.requiredSlots |= 1u << element.slot;
    }
    return true;
}
}
bool ReadVertexContract(D3D12_SHADER_BYTECODE shader, const D3D12_INPUT_LAYOUT_DESC& layout, PipelineOrigin origin, VertexPipeline& contract)
{
    if (!shader.pShaderBytecode || !shader.BytecodeLength || layout.NumElements > D3D12_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT ||
        (layout.NumElements && !layout.pInputElementDescs)) return false;
    VertexPipeline result{};
    result.origin = origin; result.shaderHash = gimi::ResourceCrc32c(0,shader.pShaderBytecode,shader.BytecodeLength);
    for (UINT index = 0; index < layout.NumElements; ++index)
    {
        const auto& element = layout.pInputElementDescs[index];
        if (!element.SemanticName) return false;
        result.elements.push_back({element.SemanticName,element.SemanticIndex,element.InputSlot,element.AlignedByteOffset,
            element.Format,element.InputSlotClass,element.InstanceDataStepRate});
    }
    const auto parts = shader::Inspect({static_cast<const std::uint8_t*>(shader.pShaderBytecode), shader.BytecodeLength});
    const auto masks = [&](int value) { for (auto& element : result.elements) element.declaredMask = element.readMask = value; };
    const auto inputMask = [&](const char* semantic, UINT index, UINT mask, UINT read) {
        for (auto& element : result.elements)
            if (element.index == index && !_stricmp(element.name.c_str(), semantic))
            { element.declaredMask |= mask; element.readMask |= read; }
    };
    masks(0);
    if (shader::Inputs(parts, inputMask)) result.signature = parts.extended ? SignatureSource::ISG1 : SignatureSource::ISGN;
    else masks(-1);
    ShaderReflection reflection(shader);
    D3D12_SHADER_DESC desc{};
    if (reflection && SUCCEEDED(reflection->GetDesc(&desc)) && D3D12_SHVER_GET_TYPE(desc.Version) == D3D12_SHVER_VERTEX_SHADER)
    {
        if (result.signature == SignatureSource::Unknown && desc.InputParameters)
        {
            masks(0); result.signature = SignatureSource::Reflection;
            for (UINT index = 0; index < desc.InputParameters; ++index)
            {
                D3D12_SIGNATURE_PARAMETER_DESC input{};
                if (FAILED(reflection->GetInputParameterDesc(index,&input)) || !input.SemanticName)
                { masks(-1); result.signature = SignatureSource::Unknown; break; }
                inputMask(input.SemanticName, input.SemanticIndex, input.Mask, input.ReadWriteMask);
            }
        }
        if (desc.BoundResources || parts.resourceDefinitions) result.bindings = BindingSource::Reflection;
        for (UINT index = 0; index < desc.BoundResources; ++index)
        {
            D3D12_SHADER_INPUT_BIND_DESC binding{};
            if (FAILED(reflection->GetResourceBindingDesc(index,&binding))) { result.bindings = BindingSource::Unknown; result.resources.clear(); break; }
            D3D12_SHADER_BUFFER_DESC buffer{};
            if (binding.Name && binding.Type == D3D_SIT_CBUFFER)
                if (auto cb = reflection->GetConstantBufferByName(binding.Name)) cb->GetDesc(&buffer);
            const char reg = binding.Type == D3D_SIT_CBUFFER ? 'b' : binding.Type == D3D_SIT_SAMPLER ? 's' :
                binding.Type == D3D_SIT_TBUFFER || binding.Type == D3D_SIT_TEXTURE || binding.Type == D3D_SIT_STRUCTURED ||
                binding.Type == D3D_SIT_BYTEADDRESS || binding.Type == D3D_SIT_RTACCELERATIONSTRUCTURE ? 't' : 'u';
            result.resources.push_back({binding.Name ? binding.Name : "", static_cast<UINT>(binding.Type),binding.Space,binding.BindPoint,binding.BindCount,buffer.Size,reg});
        }
    }
    if (result.bindings == BindingSource::Unknown)
    {
        if (shader::RegisterRanges(parts, [&](char reg, UINT space, UINT first, UINT last) {
            result.resources.push_back({{}, UINT_MAX, space, first, last == UINT_MAX ? 0u : last - first + 1, 0, reg});
        })) result.bindings = BindingSource::PSV0;
        else result.resources.clear();
    }
    result.spansKnown = DescribeReads(result);
    contract = std::move(result); return true;
}
}
