#include "MiTextureCatalog.h"
#include <mods/gimi/GimiConfig.h>
#include <Windows.h>
#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <unordered_set>

namespace mi::textures
{
namespace
{
namespace fs = std::filesystem;

[[noreturn]] void Refuse(const gimi::SourceLocation& source, std::string_view detail)
{
    throw std::runtime_error(gimi::PathUtf8(source.file) + ":" + std::to_string(source.line) + ": " + std::string(detail));
}

bool Contains(const fs::path& root, const fs::path& path)
{
    auto item = path.begin();
    for (const auto& part : root)
    {
        if (item == path.end() || CompareStringOrdinal(part.c_str(), -1, item->c_str(), -1, TRUE) != CSTR_EQUAL)
            return false;
        ++item;
    }
    return item != path.end();
}

fs::path TexturePath(const gimi::ConfigEntry& entry, const fs::path& root)
{
    const auto relative = fs::u8path(entry.value);
    if (relative.empty() || relative.has_root_path() || entry.value.find(':') != std::string::npos ||
        std::find(relative.begin(), relative.end(), fs::path(L"..")) != relative.end())
        Refuse(entry.source, "Texture filename must be relative to the selected package");
    const auto path = fs::weakly_canonical(entry.source.file.parent_path() / relative);
    if (!Contains(root, path)) Refuse(entry.source, "Texture filename leaves the selected package");
    const auto extension = gimi::LowerAscii(gimi::PathUtf8(path.extension()));
    if (extension != ".dds" && extension != ".png") Refuse(entry.source, "Expected a DDS or PNG texture filename");
    return path;
}

template<class Value> Value Number(const gimi::ConfigEntry& entry, int radix)
{
    auto text = std::string_view(entry.value);
    Value value{};
    const auto digits = std::from_chars(text.data(), text.data() + text.size(), value, radix);
    if (digits.ec != std::errc{} || digits.ptr != text.data() + text.size()) Refuse(entry.source, "Invalid texture hash or priority");
    return value;
}

struct Rule
{
    AssetFile asset;
    std::int32_t priority = 0;
};

void CheckNotice(const gimi::ConfigSection& section, const std::string& name)
{
    for (const auto& entry : section.entries)
    {
        auto line = gimi::LowerAscii(entry.raw);
        std::erase_if(line, [](char value) { return value == ' ' || value == '\t'; });
        if (name == "constants" && line == "global$info=0") continue;
        if (name == "present" && entry.key == "run" && gimi::LowerAscii(entry.value) == "commandlistinfo") continue;
        if (name == "commandlistinfo" && (line == "if$info==0" || line == "$info=1" || line == "endif" ||
            line == "preresource\\shaderfixes\\help.ini\\notification=resourceinfo" ||
            line == "prerun=customshader\\shaderfixes\\help.ini\\formattext" ||
            line == "pre$\\shaderfixes\\help.ini\\notification_timeout=time+5.0")) continue;
        Refuse(entry.source, "Material packages cannot include executable MOD commands");
    }
}
}

std::vector<std::filesystem::path> ParsePackList(std::string_view list)
{
    if (list.empty()) return {};
    if (list.size() > 32768) throw std::runtime_error("Texture pack list is too long");
    std::vector<std::filesystem::path> result;
    while (!list.empty())
    {
        const auto end = list.find('|');
        auto path = fs::u8path(gimi::Trim(list.substr(0, end)));
        if (result.size() == MaxPacks || !path.is_absolute() ||
            gimi::LowerAscii(gimi::PathUtf8(path.extension())) != ".ini")
            throw std::runtime_error("Select up to 16 absolute texture pack INI paths");
        result.push_back(std::move(path));
        if (end == list.npos) break;
        list.remove_prefix(end + 1);
        if (list.empty()) throw std::runtime_error("Empty texture pack path");
    }
    return result;
}

Catalog LoadCatalog(const std::vector<std::filesystem::path>& order)
{
    Catalog catalog;
    std::unordered_map<std::uint32_t, Rule> effective;
    std::unordered_set<std::string> selected;
    for (const auto& input : order)
    {
        const auto ini = fs::weakly_canonical(input);
        const auto root = ini.parent_path();
        if (!ini.is_absolute() || !selected.insert(gimi::LowerAscii(gimi::PathUtf8(ini))).second)
            Refuse({input, 1}, "Select each texture pack only once");
        gimi::LoadRequest request;
        request.root = root;
        request.files = {ini.filename()};
        request.limits.files = 1;
        auto loaded = gimi::LoadConfig(request);
        if (!loaded) Refuse(loaded.diagnostics.front().source, loaded.diagnostics.front().message);
        std::unordered_map<std::string, const gimi::ConfigEntry*> filenames;
        for (const auto& section : loaded.config->sections)
        {
            const auto name = gimi::LowerAscii(section.name);
            if (name.starts_with("textureoverride")) continue;
            if (name == "constants" || name == "present" || name == "commandlistinfo")
            { CheckNotice(section, name); continue; }
            if (!name.starts_with("resource")) Refuse(section.source, "Not a static texture pack section");
            const gimi::ConfigEntry* file = nullptr;
            for (const auto& entry : section.entries)
            {
                if (entry.key == "filename" && !file) file = &entry;
                else if (entry.key == "type" && gimi::LowerAscii(entry.value) == "texture2d") continue;
                else if (name == "resourceinfo" && (entry.key == "type" || entry.key == "data")) continue;
                else Refuse(entry.source, "Not a static texture resource");
            }
            if (file) filenames.emplace(section.canonicalName, file);
            else if (name != "resourceinfo") Refuse(section.source, "Expected one texture filename");
        }
        std::unordered_set<std::uint32_t> hashes;
        for (const auto& section : loaded.config->sections)
        {
            if (!gimi::LowerAscii(section.name).starts_with("textureoverride")) continue;
            const gimi::ConfigEntry* hash = nullptr;
            const gimi::ConfigEntry* target = nullptr;
            const gimi::ConfigEntry* priority = nullptr;
            for (const auto& entry : section.entries)
            {
                if (entry.key == "hash" && !hash) hash = &entry;
                else if (entry.key == "this" && !target) target = &entry;
                else if (entry.key == "match_priority" && !priority) priority = &entry;
                else Refuse(entry.source, "Only hash, this and match_priority are allowed in a static texture rule");
            }
            if (!hash || !target || hash->value.size() != 8) Refuse(section.source, "Expected an eight-digit hash and a texture resource");
            const auto id = Number<std::uint32_t>(*hash, 16);
            if (!hashes.insert(id).second) Refuse(hash->source, "Ambiguous duplicate hash inside one pack");
            const auto resource = filenames.find(gimi::SectionName(target->value, target->nameSpace));
            if (resource == filenames.end()) Refuse(target->source, "Texture resource not declared in this INI");
            const auto rank = priority ? Number<std::int32_t>(*priority, 10) : 0;
            auto path = TexturePath(*resource->second, root);
            if (!fs::is_regular_file(path)) { ++catalog.missing; continue; }
            const auto bytes = fs::file_size(path);
            if (!bytes || bytes > MaxPayloadBytes) { ++catalog.missing; continue; }
            const auto existing = effective.find(id);
            if (existing != effective.end())
            {
                ++catalog.shadowed;
                if (existing->second.priority >= rank) continue;
                existing->second = {{std::move(path), bytes}, rank};
            }
            else effective.emplace(id, Rule{{std::move(path), bytes}, rank});
        }
        if (hashes.empty()) Refuse({ini, 1}, "No static texture mappings");
    }
    std::unordered_map<std::string, std::uint32_t> assets;
    for (auto& [hash, rule] : effective)
    {
        const auto slot = static_cast<std::uint32_t>(catalog.assets.size());
        const auto [where, inserted] = assets.emplace(gimi::LowerAscii(gimi::PathUtf8(rule.asset.path)), slot);
        if (inserted) catalog.assets.push_back(std::move(rule.asset));
        catalog.matches.emplace(hash, where->second);
    }
    return catalog;
}
}
