#pragma once
#include <cstdint>

class IFGFeature;

namespace framegen
{
// All producers, consumers and invalidation paths name the virtual base.
// Converting before integer erasure preserves the adjusted base address.
inline uintptr_t ProviderIdentity(const IFGFeature* provider) noexcept
{
    return reinterpret_cast<uintptr_t>(provider);
}
}
