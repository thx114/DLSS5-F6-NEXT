#pragma once

#include "NrModelSelection.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <locale>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace DlssNr::Fp8
{
inline constexpr uint16_t HistoryBlendWeight = 0x39eb;
inline constexpr uint32_t MaxParameterBytes = 512;

struct ParameterLayout
{
    uint32_t size = 0;
    uint32_t recordPointerOffset = 0;
};

struct WeightedLaunch
{
    std::string name;
    std::vector<ParameterLayout> layouts;
    uint64_t recordOffset = 0;
    uint64_t recordBytes = 0;
    uint32_t blendPointerOffset = 0;
};

struct WeightManifest
{
    unsigned set = 0;
    std::filesystem::path binary;
    uint64_t binaryBytes = 0;
    unsigned weightedCount = 0;
    std::vector<std::optional<WeightedLaunch>> launches;
};

namespace detail
{
template <typename UInt>
bool ReadUnsigned(std::istream& words, UInt& value)
{
    std::string token;
    if (!(words >> token))
        return false;
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, value);
    return result.ec == std::errc {} && result.ptr == end;
}

inline WeightedLaunch ParseLaunch(std::istream& words, uint64_t binaryBytes)
{
    WeightedLaunch entry;
    bool haveOffset = false;
    for (std::string field; words >> field;)
    {
        if (field == "name")
        {
            if (!entry.name.empty() || !(words >> entry.name))
                throw std::runtime_error("expected one kernel name");
        }
        else if (field == "params")
        {
            uint32_t size = 0;
            if (!ReadUnsigned(words, size) || size < 8 || size > MaxParameterBytes ||
                std::any_of(entry.layouts.begin(), entry.layouts.end(),
                            [size](const auto& layout) { return layout.size == size; }))
                throw std::runtime_error("invalid or duplicate parameter size");
            entry.layouts.push_back({ size });
        }
        else if (field == "record")
        {
            uint32_t offset = 0;
            if (entry.layouts.empty() || entry.layouts.back().recordPointerOffset ||
                !ReadUnsigned(words, offset) || offset == 0 || offset > entry.layouts.back().size - 8)
                throw std::runtime_error("invalid record pointer offset");
            entry.layouts.back().recordPointerOffset = offset;
        }
        else if (field == "offset")
        {
            if (haveOffset || !ReadUnsigned(words, entry.recordOffset))
                throw std::runtime_error("invalid or duplicate binary offset");
            haveOffset = true;
        }
        else if (field == "bytes")
        {
            if (entry.recordBytes || !ReadUnsigned(words, entry.recordBytes) || !entry.recordBytes)
                throw std::runtime_error("invalid or duplicate record size");
        }
        else if (field == "blend")
        {
            if (entry.blendPointerOffset || !ReadUnsigned(words, entry.blendPointerOffset) || entry.blendPointerOffset < 8)
                throw std::runtime_error("invalid or duplicate blend pointer offset");
        }
        else
            throw std::runtime_error("unknown launch field: " + field);
    }

    if (entry.name.empty() || entry.layouts.empty() || !haveOffset || !entry.recordBytes)
        throw std::runtime_error("missing name, layout, binary offset, or record size");
    if (entry.recordOffset % 512 || entry.recordOffset > binaryBytes || entry.recordBytes > binaryBytes - entry.recordOffset)
        throw std::runtime_error("weight record must be 512-aligned and inside the binary");
    for (const auto& [size, record] : entry.layouts)
    {
        const auto blend = entry.blendPointerOffset;
        if (!record || (blend && (blend > size - 8 || (record < blend + 8 && blend < record + 8))))
            throw std::runtime_error("incomplete or overlapping pointer layout");
    }
    return entry;
}
}

inline WeightManifest ParseWeightManifest(std::istream& input, uint64_t binaryBytes)
{
    WeightManifest manifest;
    manifest.binaryBytes = binaryBytes;
    size_t lineNumber = 0;
    for (std::string line; std::getline(input, line);)
    {
        ++lineNumber;
        std::istringstream words(line);
        words.imbue(std::locale::classic());
        std::string key;
        if (!(words >> key) || key.starts_with('#'))
            continue;

        try
        {
            unsigned number = 0;
            if (key == "evaluation")
            {
                std::string extra;
                if (!manifest.launches.empty() || !detail::ReadUnsigned(words, number) || number == 0 ||
                    number > 4096 || words >> extra)
                    throw std::runtime_error("expected one evaluation count in 1..4096");
                manifest.launches.resize(number);
            }
            else if (key == "launch")
            {
                if (!detail::ReadUnsigned(words, number) || number == 0 || number >= manifest.launches.size() ||
                    manifest.launches[number])
                    throw std::runtime_error("invalid or duplicate weighted launch index");
                manifest.launches[number] = detail::ParseLaunch(words, binaryBytes);
                ++manifest.weightedCount;
            }
            else
                throw std::runtime_error("unknown manifest directive: " + key);
        }
        catch (const std::runtime_error& error)
        {
            throw std::runtime_error("line " + std::to_string(lineNumber) + ": " + error.what());
        }
    }

    if (input.bad() || !input.eof())
        throw std::runtime_error("could not read the complete FP8 manifest");
    if (!manifest.weightedCount)
        throw std::runtime_error("FP8 manifest has no weighted launches");
    return manifest;
}

inline WeightManifest LoadWeightManifest(const std::filesystem::path& nvfp4Root, unsigned requestedPreset)
{
    const auto set = WeightSet(requestedPreset);
    if (!set)
        throw std::runtime_error("unsupported FP8 weight preset " + std::to_string(requestedPreset));

    const auto stem = "fp8_set" + std::to_string(*set);
    const auto folder = nvfp4Root / "fp8";
    const auto binary = folder / (stem + ".bin");
    const auto sidecar = folder / (stem + ".txt");
    std::error_code error;
    if (!std::filesystem::is_regular_file(binary, error))
        throw std::runtime_error("missing or unreadable FP8 asset " + stem + ".bin");
    std::ifstream records(binary, std::ios::binary | std::ios::ate);
    const std::streamoff bytes = records.tellg();
    if (bytes <= 0)
        throw std::runtime_error("empty or unreadable FP8 asset " + stem + ".bin");

    std::ifstream input(sidecar, std::ios::binary);
    if (!input)
        throw std::runtime_error("missing or unreadable FP8 asset " + stem + ".txt");
    try
    {
        auto manifest = ParseWeightManifest(input, static_cast<uint64_t>(bytes));
        manifest.binary = binary;
        manifest.set = *set;
        return manifest;
    }
    catch (const std::runtime_error& failure)
    {
        throw std::runtime_error(stem + ".txt: " + failure.what());
    }
}

struct LaunchPatch
{
    uint64_t recordOffset;
    uint32_t recordPointerOffset;
    uint32_t blendPointerOffset;
};

inline std::optional<LaunchPatch> MatchWeightedLaunch(const WeightedLaunch& launch, std::string_view name,
                                                     size_t parameterBytes) noexcept
{
    constexpr std::string_view blendSuffix = "_simple_blend_full_rect";
    const auto simpleBlend = launch.blendPointerOffset && name.starts_with(launch.name) &&
                             name.substr(launch.name.size()) == blendSuffix;
    if ((name != launch.name && !simpleBlend) || parameterBytes > MaxParameterBytes)
        return std::nullopt;
    for (const auto& [size, record] : launch.layouts)
        if (parameterBytes == size + (simpleBlend ? 128u : 0u))
            return LaunchPatch { launch.recordOffset, record, launch.blendPointerOffset };
    return std::nullopt;
}

constexpr bool WholeEvaluation(const WeightManifest& manifest, size_t observedLaunches, unsigned patchedLaunches,
                               bool launchFailed) noexcept
{
    return !launchFailed && manifest.weightedCount != 0 && observedLaunches >= manifest.launches.size() &&
           patchedLaunches == manifest.weightedCount;
}
}
