#pragma once
#include "HoYoShadeDepthSemantics.h"
#include "HoYoShadeEditor.h"
#include "HoYoShadeSelection.h"
#include <runtime/PrivateGraphicsScope.h>
#include <SimpleIni.h>
#include <ShlObj.h>
#include <charconv>
#include <cmath>
#include <iterator>
#include <mutex>
#include <type_traits>

#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Ole32.lib")

namespace HoYoShade::Editor
{
namespace api = reshade::api;
namespace fs = std::filesystem;

inline bool WriteIni(const CSimpleIniA& ini, const fs::path& path)
{
    std::string data;
    if (ini.Save(data, false) < 0) return false;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    file.close();
    return bool(file);
}
inline std::unique_ptr<CSimpleIniA> CopyIni(const CSimpleIniA& ini)
{
    std::string data;
    if (ini.Save(data, false) < 0) return {};
    auto copy = std::make_unique<CSimpleIniA>(true);
    return copy->LoadData(data) >= 0 ? std::move(copy) : nullptr;
}
inline bool ReadIni(CSimpleIniA& ini, const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    const std::string data((std::istreambuf_iterator<char>(file)), {});
    return !file.bad() && ini.LoadData(data) >= 0;
}
inline std::vector<std::string> SplitList(std::string_view list)
{
    std::vector<std::string> result;
    std::string item;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i] != ',') item += list[i];
        else if (i + 1 < list.size() && list[i + 1] == ',') { item += ','; ++i; }
        else { result.push_back(std::move(item)); item.clear(); }
    }
    if (!item.empty()) result.push_back(std::move(item));
    return result;
}
inline std::string JoinList(const std::vector<std::string>& items)
{
    std::string result;
    for (const auto& item : items) {
        if (!result.empty()) result += ',';
        for (char c : item) { result += c; if (c == ',') result += c; }
    }
    return result;
}
inline std::string_view Trim(std::string_view value)
{
    const auto start = value.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return {};
    return value.substr(start, value.find_last_not_of(" \t\r\n") - start + 1);
}
inline bool SetManagedDepthDefaults(CSimpleIniA& settings)
{
    using namespace Depth::Semantics;
    constexpr const char* key = "PreprocessorDefinitions";
    auto definitions = SplitList(settings.GetValue("GENERAL", key, ""));
    const auto count = definitions.size();
    const auto addDefault = [&](std::string_view name, char value) {
        const auto defines = [name](std::string_view item) { return Trim(item.substr(0, item.find('='))) == name; };
        if (std::none_of(definitions.begin(), definitions.end(), defines))
            definitions.emplace_back(std::string(name) + '=' + value);
    };
    // Declare the conventional ReShade shader input explicitly so the reload
    // callback can verify it even when the launcher supplies no definitions.
    // The current frame's depth still has to match or be transformed to it.
    addDefault(Reversed, '1');
    addDefault(UpsideDown, '0');
    return definitions.size() == count || settings.SetValue("GENERAL", key, JoinList(definitions).c_str()) >= 0;
}
inline fs::path PrivateDirectory(const fs::path& root, const wchar_t* prefix)
{
    GUID guid{};
    wchar_t id[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, int(std::size(id)))) return {};
    const auto path = root / (std::wstring(prefix) + id);
    std::error_code error;
    return fs::create_directory(path, error) ? path : fs::path{};
}
inline fs::path UserPreset(const fs::path& executable)
{
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &path))) return {};
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> known(path, CoTaskMemFree);
    if (!known) return {};
    return fs::path(known.get()) / L"OptiScaler" / L"HoYoShade" / executable.stem() / L"BeforeSR.ini";
}

enum class AssetLayout { ExistingCore, DllBundle };

inline fs::path BundleAsset(const fs::path& base, const fs::path& relative)
{
    if (!base.is_absolute() || relative.empty() || relative.has_root_path()) return {};
    const auto path = relative.lexically_normal();
    if (path.empty() || *path.begin() == L"..") return {};
    return base / path;
}

inline bool ResolveBundleSearch(CSimpleIniA& settings, const fs::path& base, const char* key, const char* fallback,
    std::vector<fs::path>* paths = nullptr)
{
    std::vector<std::string> resolved;
    for (const auto& item : SplitList(settings.GetValue("GENERAL", key, fallback))) {
        const auto search = BundleAsset(base, fs::u8path(item));
        std::error_code error;
        const auto directory = search.filename() == L"**" ? search.parent_path() : search;
        if (search.empty() || !fs::is_directory(directory, error)) return false;
        resolved.push_back(Selection::Utf8(search));
        if (paths) paths->push_back(search);
    }
    return !resolved.empty() && settings.SetValue("GENERAL", key, JoinList(resolved).c_str()) >= 0;
}

inline bool SetLauncherSearchDefault(CSimpleIniA& settings, const fs::path& coreDirectory,
    const char* key, const wchar_t* folder)
{
    if (!coreDirectory.is_absolute() || *settings.GetValue("GENERAL", key, "")) return true;
    const auto directory = coreDirectory / L"reshade-shaders" / folder;
    std::error_code error;
    if (!fs::is_directory(directory, error)) return true;
    const auto value = JoinList({Selection::Utf8(directory / L"**")});
    return settings.SetValue("GENERAL", key, value.c_str()) >= 0;
}

inline bool ResolveExistingSearch(CSimpleIniA& settings, const fs::path& base, const char* key,
    std::vector<fs::path>* paths = nullptr)
{
    const auto items = SplitList(settings.GetValue("GENERAL", key, "."));
    std::vector<std::string> resolved;
    resolved.reserve(items.size());
    bool rewritten = false;
    for (const auto& item : items) {
        auto search = fs::u8path(item);
        if (search.empty()) continue;
        if (!search.is_absolute() && base.is_absolute()) {
            search = (base / search).lexically_normal();
            rewritten = true;
        }
        resolved.push_back(Selection::Utf8(search));
        if (paths) paths->push_back(std::move(search));
    }
    if (!rewritten || resolved.empty()) return true;
    return settings.SetValue("GENERAL", key, JoinList(resolved).c_str()) >= 0;
}

struct Workspace {
    std::shared_ptr<Selection::Files> files;
    fs::path config, saved;
    std::vector<fs::path> effectSearchPaths;
    std::unique_ptr<CSimpleIniA> draft;
    bool sourceValues = false;

    static Workspace Prepare(const fs::path& config, const fs::path& base, const fs::path& saved,
        AssetLayout layout = AssetLayout::ExistingCore, const fs::path& managedCoreDirectory = {}, bool isolateAddons = false)
    {
        CSimpleIniA settings(true);
        if (!ReadIni(settings, config) || !SetManagedDepthDefaults(settings)) return {};
        Workspace out;
        out.draft = std::make_unique<CSimpleIniA>(true);
        auto& seed = *out.draft;
        out.saved = saved;
        const bool bundled = layout == AssetLayout::DllBundle;
        if (bundled) {
            if (!ResolveBundleSearch(settings, base, "EffectSearchPaths", "reshade-shaders/Shaders/**", &out.effectSearchPaths) ||
                !ResolveBundleSearch(settings, base, "TextureSearchPaths", "reshade-shaders/Textures/**")) return {};
        } else {
            // The launcher's per-game INI can contain input settings only.
            // Give the private runtime INI and the editor the same library.
            if (!SetLauncherSearchDefault(settings, managedCoreDirectory, "EffectSearchPaths", L"Shaders") ||
                !SetLauncherSearchDefault(settings, managedCoreDirectory, "TextureSearchPaths", L"Textures")) return {};
            if (!ResolveExistingSearch(settings, base, "EffectSearchPaths", &out.effectSearchPaths) ||
                !ResolveExistingSearch(settings, base, "TextureSearchPaths")) return {};
        }
        fs::path initialPreset;
        if (const auto* initial = settings.GetValue("GENERAL", "PresetPath"); initial && *initial) {
            initialPreset = fs::u8path(initial);
            if (bundled) {
                initialPreset = BundleAsset(base, initialPreset);
                if (initialPreset.empty()) return {};
            } else if (initialPreset.is_relative()) initialPreset = base / initialPreset;
        }
        out.sourceValues = std::string_view(settings.GetValue("F6_BEFORE_SR", "UnknownTransfer", "")) == "SourceValues";
        std::error_code ec;
        if (!saved.empty() && fs::is_regular_file(saved, ec)) {
            if (!ReadIni(seed, saved) || !seed.GetValue("", "Techniques")) return {};
            if (const auto* value = seed.GetValue("F6_BEFORE_SR", "UnknownTransfer"))
                out.sourceValues = std::string_view(value) == "SourceValues";
        } else if (!initialPreset.empty()) {
            const auto exists = fs::is_regular_file(initialPreset, ec);
            if ((bundled && !exists) || (exists && !ReadIni(seed, initialPreset))) return {};
        }
        if (!out.Materialize(settings, bundled || isolateAddons)) return {};
        return out;
    }

    bool Materialize(CSimpleIniA& settings, bool isolateAddons)
    {
        auto owner = std::make_shared<Selection::Files>();
        std::error_code ec;
        const auto temp = fs::temp_directory_path(ec);
        if (ec || temp.empty()) return false;
        owner->directory = PrivateDirectory(temp, L"F6-HoYoShade-");
        if (owner->directory.empty()) return false;
        const auto configPath = owner->directory / L"ReShade.ini";
        const auto live = owner->directory / L"Live.ini";
        auto& seed = *draft;
        if (!seed.GetValue("", "Techniques")) seed.SetValue("", "Techniques", "");
        // Empty ReShade presets normally compile the full catalog on startup.
        settings.SetValue("GENERAL", "NoReloadOnInit", *seed.GetValue("", "Techniques", "") ? "0" : "1");
        settings.SetValue("GENERAL", "SkipLoadingDisabledEffects", "1");
        settings.SetValue("GENERAL", "PerformanceMode", "0");
        settings.SetValue("GENERAL", "StartupPresetPath", "");
        settings.SetValue("GENERAL", "PresetShortcutKeys", "");
        settings.SetValue("GENERAL", "PresetShortcutPaths", "");
        const auto preset = Selection::Utf8(live);
        settings.SetValue("GENERAL", "PresetPath", preset.c_str());
        if (isolateAddons) {
            const auto directory = Selection::Utf8(owner->directory);
            settings.SetValue("ADDON", "AddonPath", directory.c_str());
            settings.SetValue("ADDON", "LoadFromDllMain", "");
        }
        if (!WriteIni(seed, live) || !WriteIni(settings, configPath)) return false;
        config = configPath;
        files = std::move(owner);
        return true;
    }
};

inline std::string_view Token(std::string_view& value)
{
    value = Trim(value);
    const auto end = value.find_first_of(" \t");
    const auto token = value.substr(0, end);
    value = end == std::string_view::npos ? std::string_view{} : Trim(value.substr(end));
    return token;
}
inline bool DefinitionName(std::string_view name)
{
    constexpr std::string_view start = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_";
    constexpr std::string_view rest = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789";
    return !name.empty() && name.size() <= 128 && start.find(name.front()) != std::string_view::npos &&
        name.find_first_not_of(rest) == std::string_view::npos;
}
inline fs::path FindEffectSource(const Workspace& workspace, const std::string& effect)
{
    const auto name = fs::u8path(effect);
    if (name != name.filename() || name.extension() != L".fx") return {};
    for (auto search : workspace.effectSearchPaths) {
        const bool recursive = search.filename() == L"**";
        if (recursive) search = search.parent_path();
        std::error_code error;
        if (fs::is_regular_file(search / name, error)) return search / name;
        if (recursive) {
            auto directory = fs::recursive_directory_iterator(search, fs::directory_options::skip_permission_denied, error);
            const auto end = fs::recursive_directory_iterator{};
            for (; !error && directory != end; directory.increment(error))
                if (directory->is_regular_file(error) && _wcsicmp(directory->path().filename().c_str(), name.c_str()) == 0)
                    return directory->path();
        }
    }
    return {};
}
inline std::vector<Definition> SourceDefinitions(const Workspace& workspace, const std::string& effect)
{
    // The public SDK does not expose the compiler's default-definition table.
    // Reflect conventional object-like defaults in this effect's own source.
    std::ifstream file(FindEffectSource(workspace, effect));
    std::vector<Definition> defs;
    std::string line, guard;
    while (std::getline(file, line)) {
        auto text = Trim(line);
        if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
        text = Trim(text.substr(0, (std::min)(text.find("//"), text.find("/*"))));
        if (text.empty()) continue;
        if (!text.starts_with('#')) { guard.clear(); continue; }
        text.remove_prefix(1);
        const auto directive = Token(text);
        if (directive == "ifndef" && DefinitionName(text)) { guard = text; continue; }
        if (directive == "define" && !guard.empty() && Token(text) == guard && !text.empty() &&
            text.size() <= 1024 && !text.ends_with('\\') && std::none_of(defs.begin(), defs.end(),
                [&](const auto& def) { return def.name == guard; }))
            defs.push_back({guard, std::string(text)});
        guard.clear();
    }
    return defs;
}

inline std::string PresetPath(api::effect_runtime* runtime)
{
    std::array<char, 32768> path{};
    size_t size = path.size();
    runtime->get_current_preset_path(path.data(), &size);
    return size < path.size() - 1 && path.back() == '\0' ? path.data() : std::string{};
}

struct DraftSnapshot {
    const CSimpleIniA* preset = nullptr;
    uint64_t revision = 0;
    uint64_t graphRevision = 0;
    explicit operator bool() const noexcept { return preset && revision; }
};

enum class SatellitePresetStatus { Ready, Pending, Unavailable };

namespace Detail
{
class SatellitePreset {
    using Status = SatellitePresetStatus;
    fs::path target;
    uint64_t requested = 0, beforeSwitch = 0, approvedPreset = 0;
    bool initial = true, emptySeed = false, approved = false, failed = false;
public:
    SatellitePreset() = default;
    SatellitePreset(fs::path path, uint64_t revision, bool empty)
        : target(std::move(path)), requested(revision), emptySeed(empty) {}

    template<class Runtime>
    Status Advance(Runtime& runtime, DraftSnapshot latest)
    {
        if (latest.revision < requested) return Status::Pending;
        auto events = runtime.Events();
        if (!events.topology) return Status::Pending;
        if (latest.revision > requested) {
            const auto directory = target.parent_path();
            if (runtime.Path().parent_path() != directory) return Status::Unavailable;
            target = directory / (L"Live-" + std::to_wstring(latest.revision) + L".ini");
            requested = latest.revision;
            approved = initial = false;
            failed = true;
            if (!WriteIni(*latest.preset, target)) return Status::Unavailable;
            beforeSwitch = events.revision;
            runtime.Switch(Selection::Utf8(target));
            events = runtime.Events();
            if (runtime.Path() != target) return Status::Unavailable;
            if (events.reloadRevision <= (std::max)(beforeSwitch, events.presetRevision)) runtime.Reload();
            failed = false;
            return Status::Pending;
        }
        if (failed) return Status::Unavailable;
        if (approved) {
            if (events.presetRevision == approvedPreset) return Status::Ready;
            if (runtime.Path() != target) return Status::Unavailable;
            if (events.reloadRevision <= events.presetRevision) return Status::Pending;
            approvedPreset = events.presetRevision;
            return Status::Ready;
        }
        const bool loaded = initial ? events.reloadObserved || emptySeed : events.reloadRevision > (std::max)(beforeSwitch, events.presetRevision);
        if (!loaded || runtime.Path() != target) return Status::Pending;
        approvedPreset = events.presetRevision;
        approved = true;
        return Status::Ready;
    }
};

struct SatelliteRuntime {
    OwnedRuntime::Lease& lease;
    Selection::EventState Events() const noexcept { return Selection::Watch(lease.Runtime()).Read(); }
    fs::path Path() const
    {
        auto* runtime = lease.Runtime();
        const Selection::CallBoundary call;
        std::string path;
        if (!runtime || !call.Invoke([&] { path = PresetPath(runtime); })) return {};
        return fs::u8path(path);
    }
    void Switch(const std::string& path) const
    {
        if (auto* runtime = lease.Runtime()) runtime->set_current_preset_path(path.c_str());
    }
    void Reload() const
    {
        if (auto* runtime = lease.Runtime()) runtime->reload_effect_next_frame(nullptr);
    }
};
}

class SatelliteMirror {
    struct Config {
        std::shared_ptr<Selection::Files> files;
        std::string path;
    };
    std::shared_ptr<Config> config;
    Detail::SatellitePreset preset;
    OwnedRuntime::EntryReceipt entry;
    bool editorBacked = false;

    static SatelliteMirror FromWorkspace(Workspace settings, uint64_t revision, bool fromEditor)
    {
        if (!settings.files || !settings.draft) return {};
        SatelliteMirror lane;
        auto owner = std::make_shared<Config>();
        owner->files = std::move(settings.files);
        owner->path = Selection::Utf8(settings.config);
        lane.preset = Detail::SatellitePreset(owner->files->directory / L"Live.ini", revision,
            !*settings.draft->GetValue("", "Techniques", ""));
        lane.config = std::move(owner);
        lane.editorBacked = fromEditor;
        return lane;
    }
public:
    SatelliteMirror() = default;
    SatelliteMirror(SatelliteMirror&&) noexcept = default;
    SatelliteMirror& operator=(SatelliteMirror&&) noexcept = default;
    SatelliteMirror(const SatelliteMirror&) = delete;
    SatelliteMirror& operator=(const SatelliteMirror&) = delete;

    static SatelliteMirror Prepare(const Workspace& source, DraftSnapshot latest) noexcept
    {
        try {
            if (!source.files || !latest) return {};
            CSimpleIniA settings(true);
            Workspace lane;
            lane.draft = CopyIni(*latest.preset);
            if (!lane.draft || !ReadIni(settings, source.config) || !lane.Materialize(settings, true)) return {};
            return FromWorkspace(std::move(lane), latest.graphRevision, true);
        } catch (...) { return {}; }
    }

    static SatelliteMirror Prepare(const fs::path& configPath, const fs::path& base,
        AssetLayout layout = AssetLayout::ExistingCore) noexcept
    {
        try {
            return FromWorkspace(Workspace::Prepare(configPath, base, {}, layout, {}, true), 0, false);
        } catch (...) { return {}; }
    }

    explicit operator bool() const noexcept { return bool(config); }

    bool Configure(OwnedRuntime::Binding& binding) const noexcept
    {
        if (!config) return false;
        binding.configPathUtf8 = config->path.c_str();
        binding.configLifetime = config;
        return true;
    }

    [[nodiscard]] SatellitePresetStatus Advance(OwnedRuntime::Lease& lease, DraftSnapshot latest = {}) noexcept
    {
        try {
            if (!config || (!editorBacked && (latest.preset || latest.revision))) return SatellitePresetStatus::Unavailable;
            if (editorBacked && !latest) return SatellitePresetStatus::Pending;
            const auto receipt = lease.Receipt();
            if (!receipt || (entry && entry != receipt)) return SatellitePresetStatus::Unavailable;
            entry = receipt;
            PrivateGraphics::Scope privateGraphics;
            Detail::SatelliteRuntime runtime{lease};
            return preset.Advance(runtime, {latest.preset, latest.graphRevision});
        } catch (...) { return SatellitePresetStatus::Unavailable; }
    }
};

inline std::string Annotation(api::effect_runtime* runtime, api::effect_uniform_variable uniform,
    const char* key, const Selection::CallBoundary& call, bool binary = false)
{
    size_t size = 0;
    bool ok = false;
    if (!call.Invoke([&] { ok = runtime->get_annotation_string_from_uniform_variable(uniform, key, nullptr, &size); }) ||
        !ok || size == 0 || size > 16384)
        return {};
    // ui_items contains NUL separators. Leave room for a terminator even
    // when the core reports a length that excludes it.
    std::string value(size + 1, '\0');
    size = value.size();
    if (!call.Invoke([&] { ok = runtime->get_annotation_string_from_uniform_variable(uniform, key, value.data(), &size); }) ||
        !ok || size >= value.size())
        return {};
    if (binary) {
        while (size && value[size - 1] == '\0') --size;
        value.resize(size);
    } else value.resize((std::min)(size, value.find('\0')));
    return value;
}
inline std::string TechniqueAnnotation(api::effect_runtime* runtime, api::effect_technique technique, const char* key)
{
    char text[1024]{};
    size_t size = sizeof(text);
    return runtime->get_annotation_string_from_technique(technique, key, text, &size) &&
        size < sizeof(text) - 1 && text[sizeof(text) - 1] == '\0' ? text : "";
}
inline bool Type(api::effect_runtime* runtime, api::effect_uniform_variable uniform, Uniform& out)
{
    api::format type{};
    runtime->get_uniform_variable_type(uniform, &type, &out.rows, &out.columns, &out.arrayLength);
    const auto arrays = (std::max)(1u, out.arrayLength);
    if (!out.rows || !out.columns || out.rows > 4096 || out.columns > 4096 / out.rows ||
        arrays > 4096 / (out.rows * out.columns)) return false;
    const auto size = out.rows * out.columns * arrays;
    switch (type) {
    case api::format::r16_float: case api::format::r32_float: out.value = std::vector<float>(size); return true;
    case api::format::r16_sint: case api::format::r32_sint: out.value = std::vector<int32_t>(size); return true;
    case api::format::r16_uint: case api::format::r32_uint: out.value = std::vector<uint32_t>(size); return true;
    case api::format::r32_typeless: out.value = std::vector<uint8_t>(size); return true;
    default: return false;
    }
}
template<class T> void ReadValues(api::effect_runtime* runtime, api::effect_uniform_variable h,
    std::vector<T>& values, size_t width, const Selection::CallBoundary& call)
{
    for (size_t offset = 0; offset < values.size() && call.Current(); offset += width) {
        const size_t array = offset / width;
        auto* p = values.data() + offset;
        if constexpr (std::is_same_v<T, uint8_t>) {
            auto data = std::make_unique<bool[]>(width);
            runtime->get_uniform_value_bool(h, data.get(), width, array);
            std::copy_n(data.get(), width, p);
        } else if constexpr (std::is_same_v<T, float>) runtime->get_uniform_value_float(h, p, width, array);
        else if constexpr (std::is_same_v<T, int32_t>) runtime->get_uniform_value_int(h, p, width, array);
        else runtime->get_uniform_value_uint(h, p, width, array);
    }
}
inline std::vector<Technique> Techniques(api::effect_runtime* runtime,
    std::vector<api::effect_technique>& handles, const Selection::CallBoundary& call)
{
    Selection::CaptureReason reason{};
    size_t visited = 0;
    std::vector<Technique> result;
    if (!Selection::EnumerateTechniques(runtime, handles, visited, reason, call)) return {};
    result.reserve(handles.size());
    for (const auto handle : handles) {
        Technique item;
        if (!Selection::Identity([&](char* p, size_t* n) { runtime->get_technique_effect_name(handle, p, n); },
              item.effect, reason, Selection::CaptureReason::TechniqueIdentity, call) ||
            !Selection::Identity([&](char* p, size_t* n) { runtime->get_technique_name(handle, p, n); },
              item.name, reason, Selection::CaptureReason::TechniqueIdentity, call)) return {};
        bool hidden = false, mandated = false;
        if (!call.Invoke([&] { item.label = TechniqueAnnotation(runtime, handle, "ui_label"); }) ||
            !call.Invoke([&] { item.tooltip = TechniqueAnnotation(runtime, handle, "ui_tooltip"); }) ||
            !call.Invoke([&] { runtime->get_annotation_bool_from_technique(handle, "hidden", &hidden, 1); }) ||
            !call.Invoke([&] { runtime->get_annotation_bool_from_technique(handle, "enabled", &mandated, 1); }) ||
            !call.Invoke([&] { item.editable = !hidden && !mandated &&
                runtime->find_technique(item.effect.c_str(), item.name.c_str()) == handle; }) ||
            !call.Invoke([&] { item.enabled = runtime->get_technique_state(handle); })) return {};
        result.push_back(std::move(item));
        if (!call.Current()) return {};
    }
    for (size_t i = 0; i < result.size(); ++i) for (size_t j = 0; j < i; ++j)
        if (result[i].effect == result[j].effect && result[i].name == result[j].name)
            result[i].editable = result[j].editable = false;
    return result;
}

inline bool ReadUniform(api::effect_runtime* runtime, api::effect_uniform_variable handle,
                        Uniform& out, const Selection::CallBoundary& call)
{
    bool hidden = false, transient = false;
    if (!call.Invoke([&] { runtime->get_annotation_bool_from_uniform_variable(handle, "hidden", &hidden, 1); }) || hidden ||
        !call.Invoke([&] { runtime->get_annotation_bool_from_uniform_variable(handle, "nosave", &transient, 1); }) || transient ||
        !Annotation(runtime, handle, "source", call).empty() || !call.Current() || !Type(runtime, handle, out)) return false;
    Selection::CaptureReason reason{};
    if (!Selection::Identity([&](char* p, size_t* n) { runtime->get_uniform_variable_name(handle, p, n); },
            out.name, reason, Selection::CaptureReason::UniformIdentity, call)) return false;
    const auto annotation = [&](const char* key, bool binary = false) {
        return call.Current() ? Annotation(runtime, handle, key, call, binary) : std::string{};
    };
    out.label = annotation("ui_label");
    out.tooltip = annotation("ui_tooltip");
    out.category = annotation("ui_category");
    out.widget = annotation("ui_type");
    const auto options = annotation("ui_items", true);
    for (size_t start = 0; start < options.size();) {
        const auto end = options.find('\0', start);
        out.choices.push_back(options.substr(start, end == std::string::npos ? end : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (out.widget == "radio" && out.choices.empty()) out.help = annotation("ui_text");
    const auto numeric = [&](const char* name) -> std::optional<double> {
        if (!call.Current()) return {};
        float value = 0;
        if (!runtime->get_annotation_float_from_uniform_variable(handle, name, &value, 1) || !std::isfinite(value)) return {};
        return value;
    };
    out.min = numeric("ui_min"); out.max = numeric("ui_max"); out.step = numeric("ui_step");
    if (!call.Current()) return false;
    std::visit([&](auto& values) { ReadValues(runtime, handle, values, out.rows * out.columns, call); }, out.value);
    return call.Current();
}

enum class RenderChange { None, Edited, Values, Reloading };

class Controller {
    std::mutex mailbox;
    std::shared_ptr<const Edit> pending, applying;
    std::shared_ptr<const View> view;
    Result result = Result::None;
    SaveResult saveResult = SaveResult::None;
    std::optional<bool> deferredSave, savedSourceValues;
    bool presetDirty = false;
    std::atomic<uint64_t> interestedUntil{0};
    uint64_t nextRead = 0, reflectedTopology = 0, activeLifetime = 0, editSlot = 0, draftRevision = 1, graphRevision = 1;
    std::string effect;
    std::vector<Definition> sourceDefinitions;
    struct PresetConfirmation {
        uint64_t presetRevision;
        std::string path;
        bool mxao;
        std::string requiredEffect;
        std::unique_ptr<CSimpleIniA> draft;
    };
    struct ToggleConfirmation {
        std::string effect, name;
        bool enabled;
    };
    struct Confirmation {
        uint64_t deadline;
        std::variant<PresetConfirmation, ToggleConfirmation> expected;
    };
    std::optional<Confirmation> confirmation;
    bool draftChanged = false;
    std::vector<std::pair<std::string, std::string>> editedUniforms;
    static constexpr const char* Launchpad = "MartysMods_LAUNCHPAD.fx";
    static constexpr const char* MxaoEffect = "MartysMods_MXAO.fx";

    static bool SameUniformSet(const Edit& a, const Edit& b)
    {
        return a.action == Action::Set && b.action == Action::Set && a.lifetime == b.lifetime &&
            a.topology == b.topology && a.effect == b.effect && a.name == b.name;
    }
public:
    Workspace workspace; // published once by the managed core connection worker

    bool HasValueEdit(const Selection::Uniform& uniform) const noexcept
    {
        return std::any_of(editedUniforms.begin(), editedUniforms.end(), [&](const auto& key) {
            return key.first == uniform.effect && key.second == uniform.name;
        });
    }

    DraftSnapshot ReadSatelliteDraft() const noexcept
    {
        return confirmation || !workspace.files || !workspace.draft ? DraftSnapshot{} : DraftSnapshot{workspace.draft.get(), draftRevision, graphRevision};
    }

    Status Read(bool managed, bool available, bool sourceValues) noexcept
    {
        interestedUntil.store(GetTickCount64() + 500, std::memory_order_relaxed);
        std::lock_guard lock(mailbox);
        const auto& latest = pending ? pending : applying;
        return {managed, available, sourceValues, bool(latest) || result == Result::Loading,
            result, view, latest && latest->action == Action::Set ? latest : nullptr};
    }
    bool Request(Edit edit) noexcept
    {
        try {
            auto request = std::make_shared<const Edit>(std::move(edit));
            std::lock_guard lock(mailbox);
            const auto& latest = pending ? pending : applying;
            // Only newer values for the same uniform can replace an unconsumed edit.
            if (deferredSave || result == Result::Loading || (latest && !SameUniformSet(*latest, *request))) return false;
            pending = std::move(request);
            result = Result::Pending;
            interestedUntil.store(GetTickCount64() + 500, std::memory_order_relaxed);
            return true;
        } catch (...) { return false; }
    }
    SaveResult ReadPresetSave() noexcept
    {
        std::lock_guard lock(mailbox);
        return saveResult;
    }
    SaveResult SavePreset(bool sourceValues) noexcept
    {
        std::lock_guard lock(mailbox);
        if (workspace.saved.empty()) return saveResult = SaveResult::IoError;
        if (pending || applying || result == Result::Loading) {
            deferredSave = sourceValues;
            return saveResult = SaveResult::Pending;
        }
        // Settled settings can be saved even if the game is no longer providing SR frames.
        return CommitSave(sourceValues);
    }
    RenderChange OnRender(api::effect_runtime* runtime, const CoreApi& core, uint64_t lifetime) noexcept
    {
        try {
            if (!workspace.files || !runtime) return RenderChange::None;
            const auto now = GetTickCount64();
            std::shared_ptr<const Edit> edit;
            {
                std::unique_lock lock(mailbox, std::try_to_lock);
                if (!lock.owns_lock()) return confirmation ? RenderChange::Reloading : RenderChange::None;
                edit.swap(pending);
                applying = edit;
            }
            const auto observed = Selection::Watch(runtime).Read();
            const bool replaced = activeLifetime != lifetime;
            const bool interrupted = replaced && confirmation.has_value();
            if (replaced) {
                activeLifetime = lifetime;
                confirmation.reset();
                nextRead = 0;
                reflectedTopology = 0;
            }
            const bool restoring = replaced && draftChanged;
            if (!edit && !interrupted && !restoring &&
                (confirmation ? observed.topology == reflectedTopology && now < nextRead && now < confirmation->deadline :
                 (observed.topology == reflectedTopology && now < nextRead) || now > interestedUntil.load(std::memory_order_relaxed)))
                return confirmation ? RenderChange::Reloading : RenderChange::None;
            PrivateGraphics::Scope privateGraphics;
            auto verdict = Result::None;
            std::unique_ptr<CSimpleIniA> candidate;
            if (restoring) verdict = ApplyDraft(runtime, *workspace.draft);
            else if (edit) verdict = observed.topology ? Apply(runtime, core, lifetime, *edit, candidate) : Result::Rejected;
            if (verdict == Result::Loading) {
                const auto deadline = now + 60000;
                if (!restoring && edit && edit->action == Action::Toggle)
                    confirmation = Confirmation{deadline, ToggleConfirmation{edit->effect, edit->name, edit->enabled}};
                else
                    confirmation = Confirmation{deadline, PresetConfirmation{observed.presetRevision, PresetPath(runtime),
                        !restoring && edit && edit->action == Action::EnableMxao,
                        !restoring && edit && edit->action == Action::SetDefinition ? edit->effect : std::string{}, std::move(candidate)}};
            }
            auto* preset = confirmation ? std::get_if<PresetConfirmation>(&confirmation->expected) : nullptr;
            auto snapshot = Snapshot(runtime, lifetime, preset && preset->draft ? *preset->draft : *workspace.draft);
#ifdef HOYOSHADE_STAGE_TEST
            if (preset) std::printf("editor pending event=%llu preset=%llu after=%llu techniques=%zu ready=%d\n",
                observed.revision, observed.presetRevision, preset->presetRevision,
                snapshot ? snapshot->techniques.size() : 0, snapshot && snapshot->catalogReady);
#endif
            std::unique_ptr<CSimpleIniA> appliedDraft;
            bool toggleApplied = false;
            if (preset) {
                // The preset event precedes GPU creation. Confirm the new catalog
                // instead of guessing when the core has finished compiling it.
                const bool presetApplied = observed.presetRevision > preset->presetRevision &&
                    PresetPath(runtime) == preset->path;
                if (presetApplied && snapshot && snapshot->catalogReady &&
                    (!preset->mxao || snapshot->mxaoSelected)) {
                    const auto& expected = preset->requiredEffect;
                    verdict = expected.empty() || std::any_of(snapshot->techniques.begin(), snapshot->techniques.end(),
                        [&](const auto& technique) { return technique.effect == expected; }) ? Result::Applied : Result::NoEffects;
                } else if (now >= confirmation->deadline) {
                    verdict = presetApplied && snapshot && snapshot->catalogReady ? Result::NoEffects : Result::LoadTimeout;
                }
                if (verdict != Result::None && verdict != Result::Loading) {
                    if (verdict == Result::Applied) {
                        appliedDraft = std::move(preset->draft);
                        if (!appliedDraft) NoteDraftEdit();
                    }
                    else if (preset->draft) snapshot = Snapshot(runtime, lifetime, *workspace.draft);
                }
            } else if (confirmation) {
                // First enable can suspend enumeration while the effect's GPU state is created.
                // Confirm by name on the current catalog; never keep the old handles across frames.
                const auto& target = std::get<ToggleConfirmation>(confirmation->expected);
                if (snapshot && snapshot->catalogReady) {
                    const auto actual = std::find_if(snapshot->techniques.begin(), snapshot->techniques.end(), [&](const auto& item) {
                        return item.effect == target.effect && item.name == target.name;
                    });
                    if (actual == snapshot->techniques.end() || !actual->editable || actual->enabled != target.enabled)
                        verdict = Result::Rejected;
                    else if (!StoreTechniques(*workspace.draft, snapshot->techniques)) verdict = Result::IoError;
                    else {
                        draftChanged = toggleApplied = true;
                        NoteDraftEdit();
                        verdict = Result::Applied;
                    }
                } else if (now >= confirmation->deadline) verdict = Result::LoadTimeout;
            }
            if (verdict != Result::None && verdict != Result::Loading) confirmation.reset();
            std::lock_guard lock(mailbox);
            const bool edited = toggleApplied || (verdict == Result::Applied && edit &&
                (edit->action == Action::Move || edit->action == Action::Set || edit->action == Action::Reset));
            if (appliedDraft) {
                workspace.draft = std::move(appliedDraft);
                presetDirty = true;
                draftChanged = true;
                NoteDraftEdit();
            }
            if (edited) presetDirty = true;
            reflectedTopology = snapshot ? snapshot->topology : 0;
            view = std::move(snapshot);
            applying.reset();
            if (pending) result = Result::Pending;
            else if (verdict != Result::None) result = verdict;
            else if (!confirmation && result == Result::Loading) result = Result::Stale;
            if (deferredSave) {
                if (interrupted || (replaced && edit && edit->lifetime != lifetime) ||
                    (verdict != Result::None && verdict != Result::Applied && verdict != Result::Loading)) {
                    deferredSave.reset();
                    saveResult = SaveResult::EditFailed;
                } else if (!pending && !confirmation) {
                    const bool mode = *deferredSave;
                    deferredSave.reset();
                    CommitSave(mode);
                }
            }
            nextRead = now + 450;
            if (confirmation) return RenderChange::Reloading;
            if (edited && edit && (edit->action == Action::Set || edit->action == Action::Reset)) return RenderChange::Values;
            if (edited) return RenderChange::Edited;
            return RenderChange::None;
        } catch (...) {
            confirmation.reset();
            std::lock_guard lock(mailbox);
            applying.reset();
            result = pending ? Result::Pending : Result::Rejected;
            if (deferredSave) {
                deferredSave.reset();
                saveResult = SaveResult::EditFailed;
            }
            return RenderChange::Edited;
        }
    }
private:
    void NoteDraftEdit(bool graphChanged = true) noexcept
    {
        if (draftRevision) ++draftRevision;
        if (graphChanged) { graphRevision = draftRevision; editedUniforms.clear(); }
    }

    static bool MxaoEnabled(const std::vector<Technique>& techniques)
    {
        bool launchpad = false;
        for (const auto& technique : techniques) {
            if (!technique.enabled) continue;
            if (technique.effect == Launchpad && technique.name == "MartysMods_Launchpad") launchpad = true;
            if (technique.effect == MxaoEffect && technique.name == "MartysMods_MXAO") return launchpad;
        }
        return false;
    }

    void Select(const std::string& name)
    {
        effect = name;
        sourceDefinitions = SourceDefinitions(workspace, effect);
    }

    std::vector<Definition> Definitions(api::effect_runtime* runtime, const CSimpleIniA& preset,
                                      const Selection::CallBoundary& call) const
    {
        auto defs = sourceDefinitions;
        for (const auto& item : SplitList(preset.GetValue(effect.c_str(), "PreprocessorDefinitions", ""))) {
            const auto equal = item.find('=');
            if (equal == std::string::npos || !DefinitionName(std::string_view(item).substr(0, equal))) continue;
            auto name = item.substr(0, equal);
            const auto found = std::find_if(defs.begin(), defs.end(), [&](const auto& def) { return def.name == name; });
            if (found != defs.end()) found->overrideValue = item.substr(equal + 1);
            else defs.push_back({std::move(name), {}, {}, item.substr(equal + 1)});
        }
        for (auto& def : defs) {
            char value[1025]{};
            size_t size = sizeof(value);
            bool found = false;
            if (!call.Invoke([&] { found = runtime->get_preprocessor_definition(def.name.c_str(), value, &size); })) break;
            if (found && size < sizeof(value)) def.inheritedValue = value;
        }
        return defs;
    }

    std::shared_ptr<View> Snapshot(api::effect_runtime* runtime, uint64_t lifetime, const CSimpleIniA& preset)
    {
        const Selection::CallBoundary call;
        auto snapshot = std::make_shared<View>();
        snapshot->lifetime = lifetime;
        const auto events = Selection::Watch(runtime).Read();
        snapshot->topology = events.topology;
        snapshot->effect = effect;
        snapshot->preset = workspace.saved.empty() ? std::string{} : Selection::Utf8(workspace.saved);
        std::vector<api::effect_technique> handles;
        snapshot->techniques = Techniques(runtime, handles, call);
        snapshot->catalogReady = handles.size() == snapshot->techniques.size() && !handles.empty() && events.reloadObserved;
        snapshot->mxaoSelected = snapshot->catalogReady && MxaoEnabled(snapshot->techniques);
        if (!call.Current()) return {};
        if (!effect.empty()) {
            std::vector<api::effect_uniform_variable> uniforms;
            if (!call.Invoke([&] {
                runtime->enumerate_uniform_variables(effect.c_str(), [&](api::effect_runtime* owner, api::effect_uniform_variable uniform) {
                    if (call.Current() && owner == runtime && uniform.handle && uniforms.size() < Selection::MaxItems)
                        uniforms.push_back(uniform);
                });
            })) return {};
            size_t remaining = Selection::MaxScalars;
            for (const auto uniform : uniforms) {
                Uniform item;
                if (ReadUniform(runtime, uniform, item, call)) {
                    const size_t count = std::visit([](const auto& v) { return v.size(); }, item.value);
                    if (count > remaining) break;
                    remaining -= count;
                    snapshot->uniforms.push_back(std::move(item));
                }
                if (!call.Current()) return {};
            }
            std::stable_sort(snapshot->uniforms.begin(), snapshot->uniforms.end(), [](const Uniform& left, const Uniform& right) {
                return left.category < right.category;
            });
            snapshot->definitions = Definitions(runtime, preset, call);
        }
        return call.Current() ? snapshot : nullptr;
    }

    static bool SetList(CSimpleIniA& preset, const char* section, const char* key, const std::vector<std::string>& list)
    {
        return preset.SetValue(section, key, JoinList(list).c_str()) >= 0;
    }
    static std::string Key(const Technique& technique) { return technique.name + '@' + technique.effect; }

    Result ApplyDraft(api::effect_runtime* runtime, const CSimpleIniA& draft)
    {
        // Never change a path the core may have cached or change the original preset.
        const auto live = fs::u8path(PresetPath(runtime));
        if (live.parent_path() != workspace.files->directory || editSlot == UINT64_MAX) return Result::Rejected;
        const auto file = workspace.files->directory / (L"Live-" + std::to_wstring(++editSlot) + L".ini");
        if (!WriteIni(draft, file)) return Result::IoError;
        const auto path = Selection::Utf8(file);
        const auto topology = Selection::Watch(runtime).Read().topology;
        runtime->set_current_preset_path(path.c_str());
        if (fs::u8path(PresetPath(runtime)) != file) return Result::Rejected;
        // Switching presets can itself destroy/reload the effect graph.
        if (Selection::Watch(runtime).Read().topology == topology) runtime->reload_effect_next_frame(nullptr);
        draftChanged = false;
        return Result::Loading;
    }

    Result Mxao(api::effect_runtime* runtime, std::unique_ptr<CSimpleIniA>& candidate)
    {
        constexpr const char* launchpad = "MartysMods_Launchpad@MartysMods_LAUNCHPAD.fx";
        constexpr const char* mxao = "MartysMods_MXAO@MartysMods_MXAO.fx";
        const auto& current = *workspace.draft;
        const auto pair = [&](std::vector<std::string> list) {
            std::erase_if(list, [&](const auto& name) {
                return name == launchpad || name == mxao || name == "MartysMods_Launchpad" || name == "MartysMods_MXAO";
            });
            list.push_back(launchpad); list.push_back(mxao);
            return list;
        };
        auto active = SplitList(current.GetValue("", "Techniques", ""));
        auto sorting = SplitList(current.GetValue("", "TechniqueSorting", ""));
        const auto definitions = SplitList(current.GetValue(MxaoEffect, "PreprocessorDefinitions", ""));
        Select(MxaoEffect);
        // Selecting an already active pair must not discard an in-progress
        // GPU warmup or reset settings merely to open the MXAO controls.
        if (std::find(definitions.begin(), definitions.end(), "MXAO_USE_LAUNCHPAD_NORMALS=1") != definitions.end()) {
            const Selection::CallBoundary call;
            std::vector<api::effect_technique> handles;
            const auto techniques = Techniques(runtime, handles, call);
            if (call.Current() && handles.size() == techniques.size() && MxaoEnabled(techniques)) return Result::Applied;
        }
        candidate = CopyIni(current);
        if (!candidate) return Result::IoError;
        auto& preset = *candidate;
        const auto enabled = pair(active);
        const auto order = pair(sorting.empty() ? std::move(active) : std::move(sorting));
        if (!SetList(preset, "", "Techniques", enabled) ||
            !SetList(preset, "", "TechniqueSorting", order) ||
            !SetDefinition(preset, MxaoEffect, "MXAO_USE_LAUNCHPAD_NORMALS", "1") ||
            (!preset.GetValue(Launchpad, "NORMALS_MODE") && preset.SetLongValue(Launchpad, "NORMALS_MODE", 1) < 0))
            return Result::IoError;
        return ApplyDraft(runtime, preset);
    }

    static bool SetDefinition(CSimpleIniA& preset, const char* section, const std::string& name, const std::string& value)
    {
        auto definitions = SplitList(preset.GetValue(section, "PreprocessorDefinitions", ""));
        std::erase_if(definitions, [&](const auto& item) { return std::string_view(item).substr(0, item.find('=')) == name; });
        if (!value.empty()) definitions.push_back(name + '=' + value);
        return SetList(preset, section, "PreprocessorDefinitions", definitions);
    }

    static bool StoreTechniques(CSimpleIniA& preset, const std::vector<Technique>& techniques)
    {
        // Preserve entries for effects the core skipped or could not load.
        const auto remaining = [&](const char* field) {
            auto items = SplitList(preset.GetValue("", field, ""));
            std::erase_if(items, [&](const auto& item) {
                return std::any_of(techniques.begin(), techniques.end(), [&](const auto& t) {
                    return t.editable && (item == t.name || item == Key(t));
                });
            });
            return items;
        };
        auto active = remaining("Techniques"), order = remaining("TechniqueSorting");
        for (const auto& t : techniques) if (t.editable) {
            auto key = Key(t);
            if (t.enabled) active.push_back(key);
            order.push_back(std::move(key));
        }
        return SetList(preset, "", "Techniques", active) && SetList(preset, "", "TechniqueSorting", order);
    }

    static bool StoreUniform(CSimpleIniA& preset, const std::string& effect, const Uniform& uniform)
    {
        return std::visit([&](const auto& values) {
            std::string encoded;
            for (auto value : values) {
                if (!encoded.empty()) encoded += ',';
                char text[64];
                const auto [end, error] = std::to_chars(text, text + sizeof(text), value);
                if (error != std::errc{}) return false;
                encoded.append(text, end);
            }
            return preset.SetValue(effect.c_str(), uniform.name.c_str(), encoded.c_str()) >= 0;
        }, uniform.value);
    }

    SaveResult CommitSave(bool sourceValues) noexcept
    {
        if (!presetDirty && sourceValues == savedSourceValues.value_or(workspace.sourceValues))
            return saveResult = savedSourceValues ? SaveResult::Saved : SaveResult::None;
        try {
            const auto saved = CopyIni(*workspace.draft);
            if (!saved || saved->SetValue("F6_BEFORE_SR", "UnknownTransfer", sourceValues ? "SourceValues" : "Reject") < 0)
                return saveResult = SaveResult::IoError;
            std::error_code ec;
            fs::create_directories(workspace.saved.parent_path(), ec);
            if (ec) return saveResult = SaveResult::IoError;
            Selection::Files transaction;
            transaction.directory = PrivateDirectory(workspace.saved.parent_path(), L"save-");
            if (transaction.directory.empty()) return saveResult = SaveResult::IoError;
            const auto path = transaction.directory / L"Preset.ini";
            if (!WriteIni(*saved, path) || !MoveFileExW(path.c_str(), workspace.saved.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return saveResult = SaveResult::IoError;
            presetDirty = false;
            savedSourceValues = sourceValues;
            return saveResult = SaveResult::Saved;
        } catch (...) { return saveResult = SaveResult::IoError; }
    }

    Result Apply(api::effect_runtime* runtime, const CoreApi& core, uint64_t lifetime, const Edit& edit,
                 std::unique_ptr<CSimpleIniA>& candidate)
    {
        const auto before = Selection::Watch(runtime).Read();
        if (edit.lifetime && (edit.lifetime != lifetime || edit.topology != before.topology)) return Result::Stale;
        const Selection::CallBoundary call;
        switch (edit.action) {
        case Action::EnableMxao: return Mxao(runtime, candidate);
        case Action::LoadAll:
            if (!core.setConfigValue) return Result::Rejected;
            core.setConfigValue(nullptr, runtime, "GENERAL", "SkipLoadingDisabledEffects", "0");
            if (!call.Current()) return Result::Stale;
            return ApplyDraft(runtime, *workspace.draft);
        case Action::Reload:
            if (!effect.empty()) Select(effect);
            return ApplyDraft(runtime, *workspace.draft);
        case Action::SelectEffect: Select(edit.effect); return Result::Applied;
        case Action::SetDefinition: {
            if (effect != edit.effect || !DefinitionName(edit.name) || edit.text.size() > 1024 ||
                edit.text.find_first_of("\r\n") != std::string::npos) return Result::Rejected;
            const auto definitions = Definitions(runtime, *workspace.draft, call);
            if (!call.Current()) return Result::Stale;
            const auto found = std::find_if(definitions.begin(), definitions.end(), [&](const auto& def) { return def.name == edit.name; });
            if (found == definitions.end()) return Result::Rejected;
            if (found->overrideValue.value_or("") == edit.text) return Result::Applied;
            candidate = CopyIni(*workspace.draft);
            if (!candidate || !SetDefinition(*candidate, effect.c_str(), edit.name, edit.text)) return Result::IoError;
            return ApplyDraft(runtime, *candidate);
        }
        case Action::Toggle: case Action::Move: {
            std::vector<api::effect_technique> handles;
            const auto techniques = Techniques(runtime, handles, call);
            if (!call.Current() || handles.size() != techniques.size()) return Result::Stale;
            const auto i = std::find_if(techniques.begin(), techniques.end(), [&](const auto& t) {
                return edit.effect == t.effect && edit.name == t.name;
            });
            if (i == techniques.end() || !i->editable) return Result::Rejected;
            const auto index = i - techniques.begin();
            if (edit.action == Action::Toggle) {
                runtime->set_technique_state(handles[index], edit.enabled);
                return Result::Loading;
            }
            if (!i->enabled || edit.direction == 0) return Result::Rejected;
            const ptrdiff_t step = edit.direction > 0 ? 1 : -1;
            auto remaining = std::abs(static_cast<int64_t>(edit.direction));
            ptrdiff_t other = index;
            for (ptrdiff_t cursor = index + step;
                 cursor >= 0 && cursor < static_cast<ptrdiff_t>(techniques.size()) && remaining > 0;
                 cursor += step)
            {
                if (!techniques[cursor].enabled) continue;
                other = cursor;
                --remaining;
            }
            if (other == index || remaining > 0) return Result::Rejected;
            if (index < other)
                std::rotate(handles.begin() + index, handles.begin() + index + 1, handles.begin() + other + 1);
            else
                std::rotate(handles.begin() + other, handles.begin() + index, handles.begin() + index + 1);
            runtime->reorder_techniques(handles.size(), handles.data());
            if (Selection::Watch(runtime).Read().topology != before.topology) return Result::Stale;
            std::vector<api::effect_technique> actualHandles;
            const Selection::CallBoundary updated;
            const auto actual = Techniques(runtime, actualHandles, updated);
            if (!updated.Current() || actualHandles.size() != actual.size() || actual.size() != techniques.size()) return Result::Stale;
            if (actualHandles != handles) return Result::Rejected;
            draftChanged = true;
            if (!StoreTechniques(*workspace.draft, actual)) return Result::IoError;
            NoteDraftEdit();
            return Result::Applied;
        }
        case Action::Set: case Action::Reset: {
            auto h = runtime->find_uniform_variable(edit.effect.c_str(), edit.name.c_str());
            Uniform current;
            if (!h.handle || !call.Current() || !ReadUniform(runtime, h, current, call)) return Result::Rejected;
            if (edit.action == Action::Reset) runtime->reset_uniform_value(h);
            else if (current.value.index() != edit.value.index()) return Result::Stale;
            bool valid = true;
            if (edit.action == Action::Set) std::visit([&](auto& values) {
                using T = typename std::decay_t<decltype(values)>::value_type;
                valid = values.size() == std::get<std::vector<T>>(current.value).size();
                if constexpr (std::is_same_v<T, float>)
                    valid = valid && std::all_of(values.begin(), values.end(), [](float v) { return std::isfinite(v); });
                if (!valid) return;
                const size_t width = current.rows * current.columns;
                for (size_t offset = 0; offset < values.size(); offset += width) {
                    if (Selection::Watch(runtime).Read().topology != before.topology) { valid = false; break; }
                    // Array components are addressed with an explicit SDK array index.
                    const auto index = offset / width;
                    const auto* p = values.data() + offset;
                    if constexpr (std::is_same_v<T, uint8_t>) {
                        auto data = std::make_unique<bool[]>(width);
                        std::copy_n(p, width, data.get());
                        runtime->set_uniform_value_bool(h, data.get(), width, index);
                    } else if constexpr (std::is_same_v<T, float>) runtime->set_uniform_value_float(h, p, width, index);
                    else if constexpr (std::is_same_v<T, int32_t>) runtime->set_uniform_value_int(h, p, width, index);
                    else runtime->set_uniform_value_uint(h, p, width, index);
                }
            }, edit.value);
            if (!valid || Selection::Watch(runtime).Read().topology != before.topology) return Result::Stale;
            const Selection::CallBoundary updated;
            std::visit([&](auto& values) { ReadValues(runtime, h, values, current.rows * current.columns, updated); }, current.value);
            if (!updated.Current()) return Result::Stale;
            draftChanged = true;
            if (!StoreUniform(*workspace.draft, edit.effect, current)) return Result::IoError;
            const auto key = std::make_pair(edit.effect, edit.name);
            if (std::find(editedUniforms.begin(), editedUniforms.end(), key) == editedUniforms.end()) editedUniforms.push_back(key);
            NoteDraftEdit(false);
            return Result::Applied;
        }
        }
        return Result::Rejected;
    }
};
}
