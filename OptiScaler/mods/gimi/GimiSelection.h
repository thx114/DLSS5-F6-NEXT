#pragma once

#include "MiGame.h"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace gimi::runtime
{
// Explicit ingress, not a discovered character/LOD or shader ABI.
struct ComponentSelection
{
    std::string component, trigger;
    bool operator==(const ComponentSelection&) const = default;
};
// Selection capacity is independent of the existing 32 requirements per tape:
// one package can have more parts than one physical draw can consume. Vodyanitsa
// plus Mermaid has 33 actionable resource entries. No implicit part discovery.
inline constexpr std::uint32_t MaxComponentSelections = 64;
// Legacy component accepts 1..64 exact names separated by '|' at one trigger,
// within the existing 255-byte UI field. Qualified tokens instead declare
// vb0@canonicalName|vb1@canonicalName|ib@canonicalName (at most 8192 bytes).
// Tokens must be all qualified or all unqualified. API callers can instead use
// entries below with component empty. All parsing happens outside the hook.
// Each live matched resource entry needs a real PRE Check of its exact original
// binding in ONE complete transactional tape. No discovery or automatic callback
// is granted by selection. Real shader entries come from explicitly loaded INIs.
// One ShaderOverride retains vs/ps; mixed/multiple shader roots reject.
struct Selection
{
    bool enabled = false;
    // Explicit INI files or MOD directories separated by '|'. Multiple paths
    // require a common host or scan folder and package mode. Empty never means cwd.
    // Directory defaults are relative-path namespaces, including the filename;
    // entries must use those exact canonical names. No override auto-selection.
    std::string ini, component, trigger = "ib";
    // Optional explicit absolute dependency INIs separated by '|'. Empty adds
    // no libraries. Parsed once at Present preparation.
    std::string libraries;
    // Optional explicit ORIGINAL XXMI root INI, for first-time read-only import.
    // Empty means declaration defaults. Never infer authority from a component.
    // F6 always owns an independent LocalAppData sidecar, never XXMI output.
    std::string importRoot;
    // Optional structured equivalent of the qualified list. 1..64 distinct
    // canonical names, each at most 255 bytes, at ib/vb0..7/ps-t0..127/vs-t0..127 or one vs/ps shader.
    // Appended to preserve existing aggregate callers and default-off behavior.
    std::vector<ComponentSelection> entries;
    // Optional explicit original XXMI directory for upstream default namespace
    // identity. Applies to the selected MOD and explicit libraries/includes;
    // all must be inside it, but their IO sandboxes do not expand. This only
    // derives names. Host import below is the separate explicit authorization
    // for original root declarations, core and the selected MOD only.
    // Appended for source-compatible aggregate callers. Empty keeps old names.
    std::string namespaceRoot;
    // Original root INI; imports its real declarations through F6's explicit
    // host adapter. Optional namespaceRoot must then equal its parent directory.
    // Empty preserves the existing standalone/library contract.
    std::string hostRoot;
    std::string modsRoot; // optional explicit host recursive container
    std::string scanRoot; // explicit external catalog directory
    std::string bundledHost; // session-only, derived from the loaded DLL
    std::string launchSource, launchScanRoot;
    bool PackageMode() const noexcept
    {
        return entries.empty() && component.find_first_not_of(" \t\r\n") == component.npos;
    }
    bool operator==(const Selection&) const = default;
};

inline bool IsLocalMeshSelection(Game game, const Selection& selection) noexcept
{
    return game == Game::Genshin && selection.enabled && !selection.ini.empty() && selection.PackageMode();
}

inline constexpr std::pair<const char*, std::string Selection::*> SelectionFields[] = {
    {"Ini", &Selection::ini}, {"Component", &Selection::component}, {"Trigger", &Selection::trigger},
    {"Libraries", &Selection::libraries}, {"ImportRoot", &Selection::importRoot},
    {"NamespaceRoot", &Selection::namespaceRoot}, {"HostRoot", &Selection::hostRoot}, {"ModsRoot", &Selection::modsRoot},
    {"ScanRoot", &Selection::scanRoot}, {"LaunchSource", &Selection::launchSource},
    {"LaunchScanRoot", &Selection::launchScanRoot}
};
}
