#pragma once

#include <cstdint>

namespace dlssg::recovery
{
enum class Step : unsigned
{
    UiBusy, FreshGuidesMissing, AwaitReleaseOff, AwaitBasePresents, GenerationChanged, EnableBudgetSpent,
    EnableAlreadyAttempted, ProviderUnknown, BasePresentOne, BasePresentTwo, StalePresent, BasePresentRejected,
    GuideContractRejected, CapabilityRejected, PresentColourMissing, EnableAttempt, EnableRejected,
    GeneratedPresentRejected, ChainMismatch, InputAdmissionClosed, OwnerChanged, ConstantsRejected,
    ReflexRejected, TokenRejected, Count
};

struct Trace
{
    uint32_t reported = 0;

    bool First(Step step) noexcept
    {
        static_assert(static_cast<unsigned>(Step::Count) <= 32);
        if (step >= Step::Count) return false;
        const auto mask = uint32_t{1} << static_cast<unsigned>(step);
        const bool unseen = !(reported & mask);
        reported |= mask;
        return unseen;
    }
};

constexpr Step ResumeGate(bool offAccepted, unsigned basePresents, bool budgetSpent, bool sameGeneration, bool attempted)
{
    if (!offAccepted) return Step::AwaitReleaseOff;
    if (basePresents < 2) return Step::AwaitBasePresents;
    if (!sameGeneration) return Step::GenerationChanged;
    if (attempted) return Step::EnableAlreadyAttempted;
    return budgetSpent ? Step::EnableBudgetSpent : Step::Count;
}
}
