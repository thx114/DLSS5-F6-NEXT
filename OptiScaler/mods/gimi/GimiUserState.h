#pragma once

#include "GimiCommands.h"
#include "GimiSelection.h"
#include "MiGame.h"
#include <map>

namespace gimi
{
std::filesystem::path PerGameUserStatePath(const std::filesystem::path& localDataRoot, runtime::Game);
std::filesystem::path ProductUserStatePath(runtime::Game, std::string& error);
// First entry is the applied selection. An empty applied path can coexist with
// previous packages. Keep it separate from mod-owned persistent variables.
std::filesystem::path ProductSelectionPath(runtime::Game, std::string& error);
bool LoadSelections(const std::filesystem::path&, std::vector<runtime::Selection>&, std::string& error);
bool SaveSelection(const std::filesystem::path&, const runtime::Selection&,
                   std::vector<runtime::Selection>&, std::string& error);
// Reconcile remembered host/container roots with the selected package. This
// repairs stale fixture paths only when the launcher's sibling Config tree is
// present; all other authorities remain explicit.
bool RepairSelectionPaths(runtime::Selection&, runtime::Game, HostGraphicsApi api = HostGraphicsApi::Dx11);
// F6 independent, per-game user state. Never writes any package/XXMI INI.
// Owner calls Load last, then PollDirty/Save only outside draw/native pairs.
// The sidecar is an append-only, bounded transaction document; no compaction
// silently discards unknown content. A torn transaction is a hard refusal.
class PersistentState final
{
public:
    bool Load(CommandState&, const std::filesystem::path& sidecar, std::string_view originalRoot,
              std::string& error, const Config* importedConfig = nullptr);
    bool PollDirty(const CommandState&) noexcept;
    bool Save(CommandState&, std::string& error);
    bool Dirty() const noexcept { return dirty_; }
    bool InitialSave() const noexcept { return seed_; }
    const std::filesystem::path& Path() const noexcept { return path_; }
    std::uint64_t LastLoadedUtc() const noexcept { return loadedUtc_; }
    std::uint64_t LastSavedUtc() const noexcept { return savedUtc_; }
    bool Imported() const noexcept { return imported_; }
private:
    std::filesystem::path path_;
    std::vector<Id> ids_;
    std::vector<float> saved_;
    std::map<std::string, std::string> baseline_;
    bool existed_ = false, seed_ = false, dirty_ = false, imported_ = false;
    std::uint64_t loadedUtc_ = 0, savedUtc_ = 0;
};
} // namespace gimi
