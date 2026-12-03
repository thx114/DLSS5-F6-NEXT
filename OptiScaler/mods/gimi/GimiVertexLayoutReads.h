#pragma once

#include "GimiShaderSource.h"
#include <cstring>

namespace gimi
{
struct VertexLayoutRegister
{
    UINT index = UINT_MAX;
    D3D_REGISTER_COMPONENT_TYPE component = D3D_REGISTER_COMPONENT_UNKNOWN;
    BYTE mask = 0;
};
struct VertexLayoutReads
{
    std::uint32_t elements = 0, slots = 0;
};

inline VertexLayoutReads ResolveVertexLayoutReads(std::span<const LayoutElement> elements,
    std::span<const VertexLayoutRegister> registers, std::span<const ShaderSignatureParameter> inputs) noexcept
{
    VertexLayoutReads declared, read;
    if (elements.size() > D3D11_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT) return {};
    for (std::size_t index = 0; index < elements.size(); ++index)
    {
        if (elements[index].slot >= GimiVertexSlots) return {};
        declared.elements |= 1u << index;
        declared.slots |= 1u << elements[index].slot;
    }
    if (registers.size() != elements.size()) return declared;
    for (const auto& input : inputs)
    {
        if (input.systemValue != D3D_NAME_UNDEFINED || !input.readWriteMask) continue;
        std::uint32_t matched = 0, slot = 0;
        for (std::size_t index = 0; index < elements.size(); ++index)
        {
            const auto& element = elements[index];
            if (element.semanticIndex != input.semanticIndex || _stricmp(element.semantic.c_str(), input.semantic.data())) continue;
            const auto& reg = registers[index];
            if (matched || input.stream || reg.index != input.registerIndex || reg.component != input.component ||
                reg.mask != input.mask || (input.readWriteMask & ~reg.mask)) return declared;
            matched = 1u << index;
            slot = element.slot;
        }
        if (!matched || (read.elements & matched)) return declared;
        read.elements |= matched;
        read.slots |= 1u << slot;
    }
    return read.elements ? read : declared;
}
}
