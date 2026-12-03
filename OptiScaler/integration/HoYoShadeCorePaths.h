// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <system_error>
#include <vector>
#include <cwchar>

namespace HoYoShade::CorePaths
{
inline bool Named(const std::filesystem::path& path, const wchar_t* name)
{ return !_wcsicmp(path.filename().c_str(), name); }

inline std::filesystem::path AdjacentBundle(const std::filesystem::path& module)
{
    if (!module.is_absolute()) return {};
    const auto root = module.parent_path() / L"HoYoShade";
    // A core-only directory is also used by legacy installations. The
    // bundled config or assets mark this as a self-contained installation.
    std::error_code error;
    if (std::filesystem::exists(root / L"ReShade.ini", error) || error) return root;
    if (std::filesystem::exists(root / L"reshade-shaders", error) || error) return root;
    return {};
}

// Legacy launcher layouts. Only used when no adjacent bundle was selected.
inline std::vector<std::filesystem::path> Candidates(const std::filesystem::path& directory)
{
    namespace fs = std::filesystem;
    std::vector<fs::path> result {directory / L"HoYoShade/ReShade64.dll"};
    const auto parent = directory.parent_path();
    if ((Named(parent, L"local") || Named(parent, L"official")) && Named(parent.parent_path(), L"OptiScaler"))
        result.push_back(parent.parent_path().parent_path() / L"HoYoShade/ReShade64.dll");
    // cache/games/<game>/OptiRuntime/<identity>[/OptiScaler]
    const auto identity = Named(directory, L"OptiScaler") ? parent : directory;
    if (Named(identity.parent_path(), L"OptiRuntime")) {
        const auto games = identity.parent_path().parent_path().parent_path();
        if (Named(games, L"games") && Named(games.parent_path(), L"cache"))
            result.push_back(games.parent_path().parent_path() / L"HoYoShade/ReShade64.dll");
    }
    return result;
}
inline std::filesystem::path Unique(const std::vector<std::filesystem::path>& directories)
{
    namespace fs = std::filesystem;
    fs::path found;
    for (const auto& directory : directories) {
        if (directory.empty()) continue;
        for (const auto& candidate : Candidates(directory)) {
            std::error_code error;
            if (!fs::is_regular_file(candidate, error)) continue;
            const auto path = fs::canonical(candidate, error);
            if (error) return {};
            if (!found.empty() && _wcsicmp(found.c_str(), path.c_str())) return {};
            found = path;
        }
    }
    return found;
}

enum class LauncherConfigStatus { Found, Missing, AccessError };

struct LauncherConfigMatch {
    LauncherConfigStatus status = LauncherConfigStatus::Missing;
    std::filesystem::path config;
    bool coreFallback = false;
    std::error_code error;
};

inline LauncherConfigMatch LauncherConfig(const std::filesystem::path& game, const std::filesystem::path& core)
{
    namespace fs = std::filesystem;
    const auto probe = [](const fs::path& candidate, bool fallback) -> LauncherConfigMatch {
        if (!candidate.is_absolute())
            return {LauncherConfigStatus::AccessError, candidate, fallback, std::make_error_code(std::errc::invalid_argument)};
        std::error_code error;
        const auto st = fs::status(candidate, error);
        if (st.type() == fs::file_type::regular && !error)
            return {LauncherConfigStatus::Found, candidate, fallback, {}};
        if (st.type() != fs::file_type::not_found)
            return {LauncherConfigStatus::AccessError, candidate, fallback,
                error ? error : std::make_error_code(std::errc::is_a_directory)};
        return {LauncherConfigStatus::Missing, {}, fallback, {}};
    };
    if (!game.empty()) {
        const auto match = probe(game / L"ReShade.ini", false);
        if (match.status != LauncherConfigStatus::Missing) return match;
    }
    if (!core.empty()) {
        const auto match = probe(core.parent_path() / L"ReShade.ini", true);
        if (match.status != LauncherConfigStatus::Missing) return match;
    }
    return {};
}
}
