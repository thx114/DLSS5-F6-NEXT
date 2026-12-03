#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace gimi::dxbc
{
enum class Linkage { Unknown, Static, Dynamic };
struct ComputeBindings
{
    std::uint64_t outputs = 0;
    std::uint32_t constant0Bytes = 0;
};

enum class PixelResource : std::uint8_t { Undeclared, Other, FloatTexture2D };
struct PixelBindings
{
    static constexpr unsigned ResourceSlots = 128, SamplerSlots = 16;
    bool qualified = false;
    std::array<PixelResource, ResourceSlots> resources{};
    std::array<std::uint64_t, ResourceSlots / 64> comparisonResources{};
    std::uint32_t samplers = 0, comparisonSamplers = 0;
    bool comparisonResourcesKnown = true;

    bool DeclaresResource(std::size_t slot) const noexcept
    { return slot < resources.size() && resources[slot] != PixelResource::Undeclared; }

    bool MayCompareResource(std::size_t slot) const noexcept
    {
        return !comparisonResourcesKnown ||
            (slot < resources.size() && (comparisonResources[slot / 64] & (1ull << (slot % 64))));
    }
};

inline bool SupportsPixelDeclarations(std::uint32_t version) noexcept
{ return version == 0x40 || version == 0x41 || version == 0x50; }

// Tokenized SM4/5.0 operands are lengthless. Traverse their extension and
// index tokens to reach the actual comparison instruction's resource operand.
template<class ReadWord>
bool SkipOperand(ReadWord word, std::size_t& pos, std::size_t end, unsigned depth = 0) noexcept
{
    if (pos == end || depth == 4) return false;
    const auto token = word(pos); pos += 4;
    for (auto extended = token; extended >> 31;)
    {
        if (pos == end) return false;
        extended = word(pos); pos += 4;
    }
    const auto dimensions = (token >> 20) & 3;
    for (unsigned d = 0; d < dimensions; ++d)
    {
        const auto representation = (token >> (22 + 3 * d)) & 7;
        if (representation > 4) return false;
        const auto immediateWords = representation == 0 || representation == 3 ? 1u :
            representation == 1 || representation == 4 ? 2u : 0u;
        if (immediateWords > (end - pos) / 4) return false;
        pos += 4 * immediateWords;
        if (representation >= 2 && !SkipOperand(word, pos, end, depth + 1)) return false;
    }
    const auto type = (token >> 12) & 0xff;
    if (type == 4 || type == 5) // Immediate32/64 data
    {
        const auto components = token & 3;
        if (components != 1 && components != 2) return false;
        const auto valueWords = (components == 1 ? 1u : 4u) * (type == 5 ? 2u : 1u);
        if (valueWords > (end - pos) / 4) return false;
        pos += 4 * valueWords;
    }
    return true;
}

template<class ReadWord>
bool ReadComparisonResource(PixelBindings& bindings, std::uint32_t token, std::uint32_t words,
                            ReadWord word, std::size_t pos) noexcept
{
    unsigned resourceOperand = 0;
    switch (token & 0x7ff)
    {
    case 0x46: case 0x47: case 0x7e: resourceOperand = 2; break; // sample_c, sample_c_lz, gather4_c
    case 0x80: case 0xdc: case 0xe5: case 0xe9: resourceOperand = 3; break; // offset or feedback
    case 0xde: resourceOperand = 4; break; // gather4_po_c_feedback
    default: return true;
    }
    const auto end = pos + 4 * words;
    pos += 4;
    for (auto extended = token; extended >> 31;)
    {
        if (pos == end) return false;
        extended = word(pos); pos += 4;
    }
    for (unsigned i = 0; i < resourceOperand; ++i)
        if (!SkipOperand(word, pos, end)) return false;
    if (end - pos < 8 || (word(pos) & 0xfff00000) != 0x00100000 ||
        ((word(pos) >> 12) & 0xff) != 7) return false; // t#, one immediate register index
    const auto slot = word(pos + 4);
    if (slot >= PixelBindings::ResourceSlots) return false;
    bindings.comparisonResources[slot / 64] |= 1ull << (slot % 64);
    return true;
}

template<class ReadWord>
bool ReadPixelDeclaration(PixelBindings& bindings, std::uint32_t token, std::uint32_t words,
                          ReadWord word, std::size_t pos) noexcept
{
    constexpr unsigned typed = 0x58, sampler = 0x5a, raw = 0xa1, structured = 0xa2;
    const auto op = token & 0x7ff;
    if (op == sampler)
    {
        // SM4/5.0 declarations use one immediate sampler index.
        if ((token >> 31) || words != 3 || word(pos + 4) != 0x00106000) return false;
        const auto slot = word(pos + 8);
        const auto mode = (token >> 11) & 0xf;
        if (slot >= PixelBindings::SamplerSlots || mode > 2 || (bindings.samplers & (1u << slot))) return false;
        bindings.samplers |= 1u << slot;
        if (mode == 1) bindings.comparisonSamplers |= 1u << slot;
        return true;
    }
    if (op != typed && op != raw && op != structured) return true;
    if ((token >> 31) || words != (op == raw ? 3u : 4u) || word(pos + 4) != 0x00107000) return false;
    const auto slot = word(pos + 8);
    if (slot >= bindings.resources.size() || bindings.DeclaresResource(slot)) return false;
    auto shape = PixelResource::Other;
    if (op == typed)
    {
        // DXBC dimension 3 is Texture2D. TBuffers declare typed buffer SRVs.
        constexpr unsigned texture2D = 3, floatComponents = 0x5555;
        const auto dimension = (token >> 11) & 0x1f;
        if (!dimension || dimension > 10) return false;
        if (dimension == texture2D && word(pos + 12) == floatComponents) shape = PixelResource::FloatTexture2D;
    }
    bindings.resources[slot] = shape;
    return true;
}

// D3D tokenized program format, SHDR/SHEX. The caller still needs a real
// device shader and reflection to establish the stage's input/output ABI.
inline Linkage InspectLinkage(const void* data, std::size_t size, std::uint32_t version,
                              ComputeBindings* compute = nullptr, PixelBindings* pixel = nullptr) noexcept
{
    ComputeBindings bindings;
    if (compute && version != 0x00050050) return Linkage::Unknown;
    if (!data || size < 36) return Linkage::Unknown;
    const auto* bytes = static_cast<const unsigned char*>(data);
    const auto word = [bytes](std::size_t offset) {
        std::uint32_t value;
        std::memcpy(&value, bytes + offset, sizeof(value));
        return value;
    };
    if (std::memcmp(bytes, "DXBC", 4) || word(20) != 1 || word(24) != size) return Linkage::Unknown;
    const auto count = word(28);
    if (!count || count > 128 || count > (size - 32) / 4) return Linkage::Unknown;
    const std::size_t tableEnd = 32 + 4 * count;
    std::size_t program = 0, end = 0;
    for (std::uint32_t i = 0; i != count; ++i)
    {
        const std::size_t chunk = word(32 + 4 * i);
        if ((chunk & 3) || chunk < tableEnd || chunk > size - 8) return Linkage::Unknown;
        const auto length = word(chunk + 4);
        if (length > size - chunk - 8) return Linkage::Unknown;
        if (std::memcmp(bytes + chunk, "SHDR", 4) && std::memcmp(bytes + chunk, "SHEX", 4)) continue;
        if (program || length < 12 || (length & 3) || word(chunk + 8) != version || word(chunk + 12) != length / 4)
            return Linkage::Unknown;
        program = chunk + 16;
        end = chunk + 8 + length;
    }
    if (!program) return Linkage::Unknown;
    for (auto pos = program; pos < end;)
    {
        const auto token = word(pos);
        const auto op = token & 0x7ff;
        // interface_call, dcl_function_body/table, dcl_interface. Refuse
        // these before decoding length: some use an extended length token.
        if (op == 0x78 || (op >= 0x90 && op <= 0x92)) return Linkage::Dynamic;
        auto words = (token >> 24) & 0x7f;
        if (op == 0x35) // CUSTOMDATA: independent inclusive length DWORD
        {
            if (end - pos < 8) return Linkage::Unknown;
            words = word(pos + 4);
            if (words < 2) return Linkage::Unknown;
        }
        if (!words || words > (end - pos) / 4) return Linkage::Unknown;
        constexpr unsigned typedUav = 0x9c, rawUav = 0x9d, structuredUav = 0x9e;
        if (compute && op >= typedUav && op <= structuredUav)
        {
            // SM5.0 UAV declarations have a single immediate register index.
            if ((token >> 31) || words != (op == rawUav ? 3u : 4u) ||
                word(pos + 4) != 0x0011e000) return Linkage::Unknown;
            const auto slot = word(pos + 8);
            if (slot >= 64 || (bindings.outputs & (1ull << slot))) return Linkage::Unknown;
            bindings.outputs |= 1ull << slot;
        }
        constexpr unsigned declareConstantBuffer = 0x59;
        if (compute && op == declareConstantBuffer && words == 4 && !(token >> 31) &&
            (word(pos + 4) & 0xfffff000u) == 0x00208000 && word(pos + 8) == 0)
        {
            const auto registers = word(pos + 12);
            if (registers > 4096 || bindings.constant0Bytes) return Linkage::Unknown;
            bindings.constant0Bytes = registers * 16;
        }
        if (pixel)
        {
            if (!ReadPixelDeclaration(*pixel, token, words, word, pos)) pixel = nullptr;
            else if (pixel->comparisonResourcesKnown && !ReadComparisonResource(*pixel, token, words, word, pos))
                pixel->comparisonResourcesKnown = false;
        }
        pos += 4 * static_cast<std::size_t>(words);
    }
    if (compute) *compute = bindings;
    if (pixel) pixel->qualified = true;
    return Linkage::Static;
}

inline Linkage InspectPixelBindings(const void* data, std::size_t size, std::uint32_t version,
                                    PixelBindings& bindings) noexcept
{
    bindings = {};
    return InspectLinkage(data, size, version, nullptr, SupportsPixelDeclarations(version) ? &bindings : nullptr);
}
}
