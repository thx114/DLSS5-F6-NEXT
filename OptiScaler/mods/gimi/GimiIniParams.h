#pragma once

#include "GimiPlan.h"
#include <cstring>

namespace gimi
{
inline std::uint32_t IniParameterBits(float value) noexcept
{
    std::uint32_t bits; std::memcpy(&bits, &value, sizeof(bits)); return bits;
}
inline float IniParameterFloat(std::uint32_t bits) noexcept
{
    float value; std::memcpy(&value, &bits, sizeof(value)); return value;
}
using IniParameterImage = std::array<float, IniParameterScalars>;

// Parameters are session CPU state. Each actual reader receives a frozen image
// in its submission packet; possible runtime values are never enumerated.
struct IniParameterSpec
{
    SourceLocation source;
    bool required = false;
    std::array<std::uint32_t, IniParameterScalars> defaults{};
};
} // namespace gimi
