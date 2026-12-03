#pragma once

#include <runtime/GameIdentity.h>
#include <runtime/F6InputPolicy.h>
#include <optional>

namespace GameRouting
{


// Retained INI placement opt-in now selects scene output at successful SR.
inline constexpr bool UseGenshinSourceOutput(Identity identity, bool requested) noexcept
{
    return F6InputPolicy::DirectDlssInputs &&
        identity == Identity::Genshin && requested;
}

enum class NrPlacement { AfterSr, BeforeSr, FinishedPicture, SourceOutput, LegacyGenshinScene };

inline constexpr NrPlacement ResolveNrPlacement(Identity identity, bool taaSourceOnly,
    std::optional<bool> sceneOutput, std::optional<bool> finishedPicture, bool beforeSr, bool deferred) noexcept
{
    const bool legacySceneDefault = !finishedPicture.has_value() && !beforeSr && !deferred;
    if (taaSourceOnly || UseGenshinSourceOutput(identity, sceneOutput.value_or(legacySceneDefault)))
        return NrPlacement::SourceOutput;
    if (beforeSr || (finishedPicture.value_or(false) && deferred))
        return NrPlacement::BeforeSr;
    return finishedPicture.value_or(false) ? NrPlacement::FinishedPicture : NrPlacement::AfterSr;
}

template<class Config>
bool UseLegacyGenshinScene(const Config& config, Identity identity, bool taaSourceOnly) noexcept
{
    return identity == Identity::Genshin && !taaSourceOnly && config.DlssNrLegacyGenshinScene.ObservedValue() &&
        UseGenshinSourceOutput(identity, config.DlssNrGenshinPresentPipeline.ReadObserved().value_or(false)) &&
        !config.DlssNrFinishedPicture.ObservedValue() && !config.DlssNrRunBeforeSr.ObservedValue() &&
        !config.DlssNrDeferredDlss.ObservedValue();
}

template<class Config>
void ClearLegacyGenshinScene(Config& config, Identity identity)
{
    if (identity == Identity::Genshin)
        config.DlssNrLegacyGenshinScene = std::nullopt;
}

template<class Config>
void SetNrPlacement(Config& config, Identity identity, NrPlacement placement)
{
    const bool legacyScene = placement == NrPlacement::LegacyGenshinScene;
    const bool sceneOutput = placement == NrPlacement::SourceOutput || legacyScene;
    if (sceneOutput && identity != Identity::Genshin)
        return;
    ClearLegacyGenshinScene(config, identity);
    config.DlssNrRunBeforeSr = placement == NrPlacement::BeforeSr;
    config.DlssNrDeferredDlss = false;
    config.DlssNrFinishedPicture = placement == NrPlacement::FinishedPicture;
    if (identity == Identity::Genshin)
    {
        config.DlssNrGenshinPresentPipeline = sceneOutput;
        if (legacyScene)
            config.DlssNrLegacyGenshinScene = true;
    }
}
}

namespace DlssNr
{
bool TaaSourceOutputOnly() noexcept;
GameRouting::NrPlacement SelectedPlacement();
}
