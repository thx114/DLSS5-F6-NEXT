#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#if defined(_M_X64)
#include <intrin.h>
#include <cstring>
#endif

namespace gimi
{
#if defined(_M_X64)
inline bool HardwareCrc32c() noexcept
{
    int features[4]{};
    __cpuid(features, 1);
    return (features[2] & (1 << 20)) != 0;
}
#endif
inline std::uint32_t ResourceCrc32c(std::uint32_t seed, const void* bytes, std::size_t count) noexcept
{
    const auto* data = static_cast<const std::uint8_t*>(bytes);
#if defined(_M_X64)
    static const bool hardware = HardwareCrc32c();
    if (hardware)
    {
        std::uint64_t crc = static_cast<std::uint32_t>(~seed);
        while (count >= sizeof(std::uint64_t))
        {
            std::uint64_t word;
            std::memcpy(&word, data, sizeof(word));
            crc = _mm_crc32_u64(crc, word);
            data += sizeof(word);
            count -= sizeof(word);
        }
        auto tail = static_cast<std::uint32_t>(crc);
        while (count--) tail = _mm_crc32_u8(tail, *data++);
        return ~tail;
    }
#endif
    static constexpr auto table = [] {
        std::array<std::uint32_t, 256> entries{};
        for (std::uint32_t index = 0; index < entries.size(); ++index)
        {
            auto crc = index;
            for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78u : 0u);
            entries[index] = crc;
        }
        return entries;
    }();
    auto crc = ~seed;
    while (count--) crc = table[(crc ^ *data++) & 0xff] ^ (crc >> 8);
    return ~crc;
}
}
