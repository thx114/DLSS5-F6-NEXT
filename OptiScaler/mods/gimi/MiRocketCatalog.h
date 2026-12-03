#pragma once

#include "GimiConfig.h"
#include "GimiSelection.h"
#include <atomic>

namespace gimi
{
enum class ModCatalogSource { Legacy, Xxmi, Rocket };

inline std::string CatalogPathKey(const std::filesystem::path& path)
{
    auto normalized = path.lexically_normal();
    if (normalized.has_relative_path() && !normalized.has_filename()) normalized = normalized.parent_path();
    return LowerAscii(PathUtf8(normalized));
}

struct RocketPackage
{
    std::string name;
    runtime::Selection selection;
};

const char* ToggleCatalogPackage(runtime::Selection& selection, const RocketPackage& package);

struct ModSelectionAssessment
{
    std::uint64_t assetBytes = 0;
    std::size_t assetFiles = 0, missingAssets = 0, drawCommands = 0, computeCommands = 0, sharedHashes = 0;
    std::string error;
};
ModSelectionAssessment AssessModSelection(runtime::Game game, HostGraphicsApi api, const runtime::Selection& selection);

std::vector<RocketPackage> DiscoverRocketPackages(runtime::Game game, HostGraphicsApi api,
    const std::filesystem::path& selectedHost = {});
std::vector<RocketPackage> ScanModCatalog(runtime::Game game, HostGraphicsApi api,
    const std::filesystem::path& selectedHost, const std::filesystem::path& scanRoot, ModCatalogSource source);
std::filesystem::path SelectionCatalogRoot(runtime::Game game, const runtime::Selection& selection);

class RocketCatalogScan
{
public:
    static std::shared_ptr<const RocketCatalogScan> Start(runtime::Game game, HostGraphicsApi api,
        std::filesystem::path selectedHost, std::filesystem::path scanRoot = {}, ModCatalogSource source = ModCatalogSource::Legacy);
    bool Matches(runtime::Game game, HostGraphicsApi api, const std::filesystem::path& selectedHost,
                 const std::filesystem::path& scanRoot = {}, ModCatalogSource source = ModCatalogSource::Legacy) const
    {
        return game == game_ && api == api_ && selectedHost == selectedHost_ && scanRoot == scanRoot_ && source == source_;
    }
    const std::vector<RocketPackage>* Packages() const
    {
        return ready_.load(std::memory_order_acquire) ? &packages_ : nullptr;
    }
    bool Failed() const noexcept { return ready_.load(std::memory_order_acquire) && failed_; }

private:
    RocketCatalogScan(runtime::Game game, HostGraphicsApi api, std::filesystem::path selectedHost,
                      std::filesystem::path scanRoot, ModCatalogSource source)
        : game_(game), api_(api), selectedHost_(std::move(selectedHost)), scanRoot_(std::move(scanRoot)), source_(source) {}
    runtime::Game game_;
    HostGraphicsApi api_;
    std::filesystem::path selectedHost_, scanRoot_;
    ModCatalogSource source_;
    std::vector<RocketPackage> packages_;
    bool failed_ = false;
    std::atomic<bool> ready_ = false;
};
}
