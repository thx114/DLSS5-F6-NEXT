#pragma once

#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace zzmi::shader
{
using Bytes = std::span<const std::uint8_t>;

inline std::uint32_t Word(Bytes bytes, std::size_t offset) noexcept
{
    std::uint32_t value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

struct Parts
{
    Bytes signature, validation;
    bool extended = false, resourceDefinitions = false, dxil = false;
};

inline Parts Inspect(Bytes bytes) noexcept
{
    if (bytes.size() < 32 || std::memcmp(bytes.data(), "DXBC", 4) || Word(bytes, 20) != 1 || Word(bytes, 24) != bytes.size()) return {};
    const auto count = Word(bytes, 28);
    if (count > (bytes.size() - 32) / 4) return {};
    Parts parts;
    for (std::size_t index = 0; index < count; ++index)
    {
        const std::size_t offset = Word(bytes, 32 + index * 4);
        if (offset < 32 + std::size_t(count) * 4 || offset > bytes.size() - 8) return {};
        const auto length = Word(bytes, offset + 4);
        if (length > bytes.size() - offset - 8) return {};
        const std::string_view name(reinterpret_cast<const char*>(bytes.data() + offset), 4);
        if (name == "ISGN" || name == "ISG1")
        {
            if (parts.signature.data()) return {};
            parts.signature = bytes.subspan(offset + 8, length); parts.extended = name == "ISG1";
        }
        else if (name == "PSV0")
        {
            if (parts.validation.data()) return {};
            parts.validation = bytes.subspan(offset + 8, length);
        }
        else if (name == "RDEF") parts.resourceDefinitions = true;
        else if (name == "DXIL") parts.dxil = true;
    }
    return parts;
}

template<class Visit> bool Inputs(const Parts& parts, Visit visit) noexcept
{
    const auto bytes = parts.signature;
    if (bytes.size() < 8) return false;
    const auto count = Word(bytes, 0);
    const std::size_t start = Word(bytes, 4), stride = parts.extended ? 32 : 24;
    if (start < 8 || start > bytes.size() || count > (bytes.size() - start) / stride) return false;
    const auto names = start + count * stride;
    for (std::size_t index = 0; index < count; ++index)
    {
        const auto field = start + index * stride + (parts.extended ? 4 : 0);
        const auto offset = Word(bytes, field);
        if (offset < names || offset >= bytes.size() || !bytes[offset] || !std::memchr(bytes.data() + offset, 0, bytes.size() - offset)) return false;
        const auto mask = bytes[field + 20], read = bytes[field + 21];
        if ((mask & ~15u) || (read & ~mask)) return false;
        visit(reinterpret_cast<const char*>(bytes.data() + offset), Word(bytes, field + 4), mask, read);
    }
    return true;
}

template<class Visit> bool ResourceRanges(const Parts& parts, Visit visit)
{
    const auto bytes = parts.validation;
    if (!parts.dxil || bytes.size() < 8) return false;
    const std::size_t runtime = Word(bytes, 0);
    if (runtime < 24 || runtime > bytes.size() - 8) return false;
    const auto count = Word(bytes, 4 + runtime);
    if (!count) return true;
    if (bytes.size() - runtime < 12) return false;
    const auto stride = Word(bytes, 8 + runtime);
    const auto start = 12 + runtime;
    if (stride < 16 || count > (bytes.size() - start) / stride) return false;
    for (std::size_t index = 0; index < count; ++index)
    {
        const auto field = start + index * stride;
        const auto kind = Word(bytes, field), first = Word(bytes, field + 8), last = Word(bytes, field + 12);
        if (!kind || kind > 9 || last < first) return false;
        visit(kind, stride >= 24 ? Word(bytes, field + 16) : 0, Word(bytes, field + 4), first, last);
    }
    return true;
}

template<class Visit> bool RegisterRanges(const Parts& parts, Visit visit)
{
    return ResourceRanges(parts, [&](std::uint32_t type, std::uint32_t, std::uint32_t space, std::uint32_t first, std::uint32_t last) {
        constexpr std::string_view classes = "?sbtttuuuu";
        visit(classes[type], space, first, last);
    });
}
}
