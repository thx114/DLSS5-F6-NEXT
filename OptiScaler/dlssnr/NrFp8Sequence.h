#pragma once

#include "NrFp8WeightManifest.h"
#include <cstring>

namespace DlssNr::Fp8
{
class EvaluationSequence
{
    const WeightManifest& _manifest;
    size_t _observed = 0;
    unsigned _patched = 0;
    bool _failed = false;

public:
    enum class Action { Forward, Replace, Reject };
    explicit EvaluationSequence(const WeightManifest& manifest) noexcept : _manifest(manifest) {}

    Action Observe(std::string_view name, unsigned count, const void* parameters, size_t bytes,
                   LaunchPatch& patch) noexcept
    {
        if (_failed)
            return Action::Reject;
        const auto reject = [this] { _failed = true; return Action::Reject; };
        if (!count)
            return reject();
        if (name == "cc_cb_clear")
        {
            if (_observed || count != 1)
                return reject();
            _observed = 1;
            return Action::Forward;
        }
        if (!_observed || _observed >= _manifest.launches.size())
            return Action::Forward;
        if (count > _manifest.launches.size() - _observed)
            return reject();
        const size_t first = _observed;
        _observed += count;
        if (count > 1)
        {
            for (size_t index = first; index < _observed; ++index)
                if (_manifest.launches[index])
                    return reject();
            return Action::Forward;
        }
        const auto& entry = _manifest.launches[first];
        if (!entry)
            return Action::Forward;
        const auto match = MatchWeightedLaunch(*entry, name, bytes);
        if (!parameters || !match)
            return reject();
        patch = *match;
        return Action::Replace;
    }

    void Receipt(Action action, bool succeeded) noexcept
    {
        _failed |= !succeeded;
        if (succeeded && action == Action::Replace)
            ++_patched;
    }

    bool Complete() const noexcept { return WholeEvaluation(_manifest, _observed, _patched, _failed); }
};

inline void ReplaceWeightPointers(void* parameters, const LaunchPatch& patch, uint64_t base, uint64_t blend) noexcept
{
    auto* bytes = static_cast<unsigned char*>(parameters);
    const uint64_t record = base + patch.recordOffset;
    std::memcpy(bytes + patch.recordPointerOffset, &record, sizeof(record));
    if (patch.blendPointerOffset)
    {
        uint64_t originalBlend = 0;
        std::memcpy(&originalBlend, bytes + patch.blendPointerOffset, sizeof(originalBlend));
        if (originalBlend)
            std::memcpy(bytes + patch.blendPointerOffset, &blend, sizeof(blend));
    }
}
}
