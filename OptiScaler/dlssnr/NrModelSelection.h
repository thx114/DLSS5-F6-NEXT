#pragma once
#include <optional>

namespace DlssNr::Fp8
{
inline constexpr unsigned ModelTwoDouble4k = 23, ModelTwoTriple4k = 24;
inline constexpr unsigned ModelACarrierPreset = 1;

constexpr std::optional<unsigned> WeightSet(unsigned preset) noexcept
{
    switch (preset)
    {
    case ModelTwoDouble4k: return 5;
    case ModelTwoTriple4k: return 6;
    default: return std::nullopt;
    }
}
}

// Model IDs from wilsjo2 v0.9.0, 4016cd4b08903cd4d658840620ba52c1580a98ec.
// Preserve the requested ID in feature/history keys; only NGX receives preset 1.
namespace DlssNr::Nvfp4
{
inline constexpr unsigned ModelANvfp4 = 4, ModelTwoTriple = 15, ModelTwoDouble = 16;
constexpr bool IsPassInOne(unsigned preset) { return preset == ModelTwoTriple || preset == ModelTwoDouble; }
constexpr bool IsKnown(unsigned preset) { return preset == ModelANvfp4 || IsPassInOne(preset); }
constexpr bool IsNvfp4(unsigned preset) { return preset >= ModelANvfp4 && !Fp8::WeightSet(preset); }
constexpr unsigned WeightSet(unsigned preset) { return IsPassInOne(preset) ? preset - 3 : 0; }
constexpr unsigned RuntimePreset(unsigned preset) { return IsNvfp4(preset) ? 1u : preset; }
}

namespace DlssNr::Models
{
constexpr bool NeedsFullModel(unsigned preset) { return Nvfp4::IsNvfp4(preset) || Fp8::WeightSet(preset).has_value(); }
constexpr unsigned RuntimePreset(unsigned preset)
{
    return Fp8::WeightSet(preset) ? Fp8::ModelACarrierPreset : Nvfp4::RuntimePreset(preset);
}
inline constexpr unsigned ModelValues[] = { 0, 1, 2, Nvfp4::ModelANvfp4, Nvfp4::ModelTwoDouble,
                                            Nvfp4::ModelTwoTriple, Fp8::ModelTwoDouble4k, Fp8::ModelTwoTriple4k };
}
