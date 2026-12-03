#include "GimiConfig.h"
#include "GimiSelection.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

namespace gimi
{
std::string LowerAscii(std::string_view v)
{
    std::string result(v);
    for (char& c : result)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return result;
}

std::string Trim(std::string_view v)
{
    const auto a = v.find_first_not_of(" \t\r\n");
    if (a == v.npos) return {};
    return std::string(v.substr(a, v.find_last_not_of(" \t\r\n") - a + 1));
}

std::string PathUtf8(const std::filesystem::path& path)
{
    // Works with both C++17 std::string and C++20 std::u8string paths.
    const auto utf8 = path.generic_u8string();
    return std::string(utf8.begin(), utf8.end());
}

static constexpr std::size_t MaxPackages = 64;
std::filesystem::path RelativeBelow(const std::filesystem::path& root, const std::filesystem::path& path)
{
    if (!root.is_absolute() || !path.is_absolute()) return {};
    auto component = path.begin();
    for (const auto& base : root)
    {
        if (base.empty()) continue;
        if (component == path.end() || LowerAscii(PathUtf8(base)) != LowerAscii(PathUtf8(*component))) return {};
        ++component;
    }
    std::filesystem::path relative;
    for (; component != path.end(); ++component)
    {
        if (*component == ".." || component->has_root_path()) return {};
        relative /= *component;
    }
    return relative.empty() ? std::filesystem::path(".") : relative;
}
static constexpr std::size_t MaxLibraries = 16;

static std::vector<std::filesystem::path> ParsePathList(std::string_view value, std::size_t maxPaths, std::size_t maxBytes)
{
    std::vector<std::filesystem::path> paths;
    if (value.size() > maxBytes || value.find_first_of("\r\n\0", 0, 3) != value.npos) return paths;
    for (;;)
    {
        const auto delimiter = value.find('|');
        const auto path = Trim(value.substr(0, delimiter));
        if (path.empty() || paths.size() == maxPaths) return {};
        paths.push_back(std::filesystem::u8path(path));
        if (delimiter == value.npos) return paths;
        value.remove_prefix(delimiter + 1);
    }
}

std::vector<std::filesystem::path> ParsePackagePaths(std::string_view value)
{
    return ParsePathList(value, MaxPackages, 16384);
}

bool IsPlainModPath(const std::filesystem::path& path)
{
    if (!path.is_absolute() || path != path.lexically_normal()) return false;
    for (auto entry = path; entry != entry.root_path(); entry = entry.parent_path())
    {
        std::error_code error;
        const auto status = std::filesystem::symlink_status(entry, error);
        if (error || (!std::filesystem::is_regular_file(status) && !std::filesystem::is_directory(status))) return false;
    }
    return true;
}

bool IsExternalModEntry(const std::filesystem::path& path)
{
    const auto name = LowerAscii(PathUtf8(path.filename()));
    const auto stem = LowerAscii(PathUtf8(path.stem()));
    return !name.empty() && !name.starts_with('.') && !name.starts_with('_') &&
        !name.starts_with("disabled") && !name.ends_with("disabled") && !stem.ends_with("disabled") &&
        name != "core" && name != "desktop.ini" && name != "d3dx.ini" && name != "d3dx_user.ini";
}

bool IsExternalModIni(const std::filesystem::path& path)
{
    return IsExternalModEntry(path) && LowerAscii(PathUtf8(path.extension())) == ".ini";
}

std::filesystem::path NormalizeModDirectory(const std::filesystem::path& directory)
{
    auto path = directory.lexically_normal();
    return path.has_relative_path() && !path.has_filename() ? path.parent_path() : path;
}

bool IsExternalModRoot(const std::filesystem::path& directory)
{
    namespace fs = std::filesystem;
    const auto path = NormalizeModDirectory(directory);
    std::error_code error;
    if (!IsPlainModPath(path) || !fs::is_directory(path, error) || error || LowerAscii(PathUtf8(path.filename())) == "core") return false;
    if (fs::exists(path / "d3dx.ini", error) || error || fs::exists(path / "d3d11.dll", error) || error) return false;
    const auto core = path / "Core";
    return !fs::exists(core, error) ? !error : !fs::is_directory(core, error) && !error;
}

std::filesystem::path RocketHostForMods(const std::filesystem::path& mods)
{
    return mods.parent_path().parent_path() / L"Config" / mods.filename() / L"d3dx.ini";
}

const char* MakeSelectionLoadRequest(const runtime::Selection& selection, HostGraphicsApi api, LoadRequest& output, runtime::Game game)
{
    const bool package = selection.PackageMode();
    if (api == HostGraphicsApi::Dx12 && (!package || !selection.importRoot.empty()))
        return "DX12 mesh requires whole-package mode without a legacy user-state import.";
    LoadRequest request;
    request.hostApi = api;
    request.rocketCompatibility = api == HostGraphicsApi::Dx11 && game == runtime::Game::Genshin;
    request.packages = ParsePackagePaths(selection.ini);
    if (request.packages.empty()) return "Select nonempty MOD files or directories separated by |.";
    if (request.packages.size() > 1 && !package) return "Leave Components blank for multiple MOD packages.";
    if (selection.hostRoot.size() > 32768 || selection.namespaceRoot.size() > 32768 || selection.scanRoot.size() > 32768 ||
        selection.modsRoot.size() > 32768 || selection.importRoot.size() > 32768) return "MI root path is too long.";
    request.hostRoot = std::filesystem::u8path(selection.hostRoot);
    request.namespaceRoot = std::filesystem::u8path(selection.namespaceRoot);
    request.modsRoot = std::filesystem::u8path(selection.modsRoot);
    if (!selection.bundledHost.empty())
    {
        if (selection.scanRoot.empty() || !package || !selection.libraries.empty() || !selection.importRoot.empty())
            return "Select whole Mods from the configured scan folder.";
        request.hostRoot = std::filesystem::u8path(selection.bundledHost);
        request.modsRoot = std::filesystem::u8path(selection.scanRoot);
        request.namespaceRoot.clear();
        request.externalScan = request.bundledHost = true;
    }
    else if (!selection.scanRoot.empty())
    {
        if (!selection.hostRoot.empty() || !selection.modsRoot.empty() || !selection.libraries.empty() ||
            !selection.importRoot.empty())
            return "An external scan folder only admits Mod files.";
        request.namespaceRoot = std::filesystem::u8path(selection.scanRoot);
        request.externalScan = true;
        const auto mods = NormalizeModDirectory(request.namespaceRoot);
        const auto backing = mods.parent_path().parent_path();
        if ((game == runtime::Game::AzurPromilia || game == runtime::Game::Genshin) && api == HostGraphicsApi::Dx11 && package &&
            (selection.launchSource.empty() || LowerAscii(selection.launchSource) == "rocket") &&
            LowerAscii(PathUtf8(mods.filename())) == LowerAscii(PathUtf8(runtime::ProfileFor(game)->rocketDirectory)) &&
            LowerAscii(PathUtf8(mods.parent_path().filename())) == "mods" && LowerAscii(PathUtf8(backing.filename())) == "backing" &&
            IsPlainModPath(backing / L"config.ini") && std::filesystem::is_regular_file(backing / L"config.ini"))
        {
            request.hostRoot = RocketHostForMods(mods);
            request.modsRoot = mods;
            request.namespaceRoot.clear();
        }
    }
    if (!selection.libraries.empty())
    {
        request.libraries = ParsePathList(selection.libraries, MaxLibraries, 32768);
        if (request.libraries.empty() || std::any_of(request.libraries.begin(), request.libraries.end(),
                [](const auto& path) { return !path.is_absolute(); }))
            return "Select 1-16 explicit absolute library INI paths separated by |.";
    }
    output = std::move(request);
    return nullptr;
}

static std::string_view SectionPrefix(std::string_view lower)
{
    // These prefixes are language categories, not heuristics for MOD identity.
    constexpr std::string_view prefixes[] = {"textureoverride", "shaderoverride", "shaderregex",
        "commandlist", "customshader", "resource", "include", "key", "preset", "filter"};
    for (auto prefix : prefixes)
        if (lower.starts_with(prefix)) return prefix;
    return {};
}

std::string SectionName(std::string_view name, std::string_view ns)
{
    const auto n = LowerAscii(name);
    if (!ns.empty())
        if (const auto prefix = SectionPrefix(n); !prefix.empty())
        {
                // Explicit category\namespace\name is already canonical.
                // Never prepend the caller namespace to an absolute reference.
                if (n.size() > prefix.size() && n[prefix.size()] == '\\') return n;
                return std::string(prefix) + "\\" + LowerAscii(ns) + "\\" + n.substr(prefix.size());
        }
    return n;
}

std::string VariableName(std::string_view name, std::string_view ns)
{
    if (ns.empty() || name.size() < 2 || name[1] == '\\') return LowerAscii(name);
    return "$\\" + LowerAscii(ns) + "\\" + LowerAscii(name.substr(1));
}

const std::filesystem::path* Config::RootFor(const std::filesystem::path& file) const
{
    const auto key = LowerAscii(PathUtf8(file));
    for (const auto& known : files)
        if (LowerAscii(PathUtf8(known.path)) == key) return &known.packageRoot;
    return nullptr;
}

bool Config::IsSelectedPackage(const std::filesystem::path& origin) const
{
    const auto key = LowerAscii(PathUtf8(origin));
    return std::any_of(selectedRoots.begin(), selectedRoots.end(), [&](const auto& selected) {
        return LowerAscii(PathUtf8(selected)) == key;
    });
}

} // namespace gimi
