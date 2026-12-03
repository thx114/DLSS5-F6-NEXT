#pragma once

#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace DlssNr::ZzzFinishedResidual
{
inline constexpr uint32_t Mode = 101u;
enum class Route : uint8_t { None, NativeDx12, Dx11Bridge };
Route SelectedRoute();
inline constexpr bool ConflictingBridgeSource(const void* selected, const void* captured) noexcept
{
    return selected && captured && selected != captured;
}
inline constexpr bool AdmitsSource(Route selected, Route endpoint, bool sourceAuthenticated, bool directQueue)
{
    return selected != Route::None && selected == endpoint && sourceAuthenticated && directQueue;
}
inline constexpr bool HasFinalWrite(bool currentComposed, bool requiresPqEncode, bool pqCopyRecorded)
{
    return currentComposed && (!requiresPqEncode || pqCopyRecorded);
}
inline constexpr bool FullCurrentAnswer(bool fullModelRequired, bool composed, bool reused,
                                        bool plannedPassesComplete, unsigned modelCalls,
                                        bool spatial, bool spatialUnpacked)
{
    return fullModelRequired && composed && !reused && plannedPassesComplete && modelCalls != 0 &&
           (!spatial || spatialUnpacked);
}
enum class Status : uint8_t { Off, CurrentOnly, Seeded, Reprojected, UnsupportedFormat };
inline std::atomic<Status> status { Status::Off };

enum class PresentReason : uint8_t
{
    Unobserved, SourceUnavailable, Preparation, InputUnavailable, Format, BaseIncomplete,
    PictureGuideUnavailable, BucketUnavailable, SubmissionFailed, SeedOnly, HistorySubmitted
};

struct PresentObservation
{
    PresentReason reason = PresentReason::Unobserved;
    Status lastSubmission = Status::Off;
    bool packedCurrentModel = false;

    constexpr unsigned Encode() const noexcept
    { return unsigned(reason) | (unsigned(lastSubmission) << 8) | (unsigned(packedCurrentModel) << 16); }

    static constexpr PresentObservation Decode(unsigned bits) noexcept
    { return {PresentReason(bits & 255u), Status((bits >> 8) & 255u), (bits & 65536u) != 0}; }

    constexpr PresentObservation WithResult(PresentReason next, bool packed) const noexcept
    {
        return { next, next == PresentReason::HistorySubmitted ? Status::Reprojected :
            next == PresentReason::SeedOnly ? Status::Seeded : lastSubmission, packed };
    }
};

inline std::atomic<unsigned> nativePresentObservation { PresentObservation{}.Encode() };

inline constexpr bool ObserveNativeEndpoint(bool sourcePresent, bool ownsEndpoint, uint64_t attempt, uint64_t claimed)
{
    return sourcePresent && ownsEndpoint && (!attempt || attempt != claimed);
}

inline constexpr uint64_t HistoryConfiguration(uint64_t lookRevision, uint32_t encoding, float clipGamma,
    float strength, float spatial, float response, float stabilitySeconds) noexcept
{
    uint64_t revision = lookRevision * 1000003ull ^ encoding;
    for (const float setting : {clipGamma, strength, spatial, response, stabilitySeconds})
        revision = revision * 1000003ull ^ std::bit_cast<uint32_t>(setting);
    return revision;
}

struct Source
{
    uintptr_t endpoint = 0, queue = 0;
    uint64_t ordinal = 0, guideEpoch = 0, configuration = 0, microseconds = 0;
    bool AdjacentTo(const Source& older) const
    {
        return endpoint != 0 && queue != 0 && endpoint == older.endpoint && queue == older.queue &&
            guideEpoch != 0 && guideEpoch != UINT64_MAX && guideEpoch == older.guideEpoch &&
            configuration == older.configuration && older.ordinal != 0 && older.ordinal != UINT64_MAX &&
            ordinal == older.ordinal + 1 && microseconds > older.microseconds;
    }
    float SecondsSinceAdjacent(const Source& older) const
    {
        return AdjacentTo(older) ? (microseconds - older.microseconds) / 1'000'000.0f : 0.0f;
    }
};

inline uint64_t TickMicroseconds()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

inline bool WantsFilter(bool enabled, bool apply, bool diagnostic, float strength, uint32_t window)
{
    return enabled && apply && !diagnostic && strength > 0.0f && window != 0;
}
}
