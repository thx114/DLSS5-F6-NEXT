#include "MiHostAvailability.h"
#include "gimi/GimiPlan.h"
#include "gimi/MiRocketCatalog.h"

namespace gimi
{
namespace
{
constexpr auto unavailable = "The optional MOD loader is not included in this public source build.";
}

bool IsMiAsiAvailable() noexcept { return false; }
bool IsMiAsiStartupComplete() noexcept { return true; }
bool IsMiAuthorized() noexcept { return false; }
mi::auth::Status MiAuthorizationStatus() noexcept { return mi::auth::Status::Unavailable; }
void RestoreMiAuthorization() noexcept {}
void RequestMiAuthorization(const char*) noexcept {}

LoadResult LoadConfig(const LoadRequest& request)
{
    return {nullptr, {{DiagnosticCode::Unsupported, {request.root, 1}, unavailable}}};
}

CompileResult CompilePlan(const CompileRequest&)
{
    return {nullptr, {{DiagnosticCode::Unsupported, {}, unavailable}}};
}

BufferResizeResult CompileBufferResizeRules(const Config&)
{
    return {{}, {{DiagnosticCode::Unsupported, {}, unavailable}}};
}

std::vector<RocketPackage> ScanModCatalog(runtime::Game, HostGraphicsApi,
    const std::filesystem::path&, const std::filesystem::path&, ModCatalogSource)
{
    return {};
}

std::vector<RocketPackage> DiscoverRocketPackages(runtime::Game, HostGraphicsApi, const std::filesystem::path&)
{
    return {};
}

ModSelectionAssessment AssessModSelection(runtime::Game, HostGraphicsApi, const runtime::Selection&)
{
    ModSelectionAssessment result;
    result.error = unavailable;
    return result;
}

std::filesystem::path SelectionCatalogRoot(runtime::Game, const runtime::Selection&)
{
    return {};
}

const char* ToggleCatalogPackage(runtime::Selection&, const RocketPackage&)
{
    return unavailable;
}

std::shared_ptr<const RocketCatalogScan> RocketCatalogScan::Start(runtime::Game game, HostGraphicsApi api,
    std::filesystem::path host, std::filesystem::path root, ModCatalogSource source)
{
    auto result = std::unique_ptr<RocketCatalogScan>(new RocketCatalogScan(game, api, std::move(host), std::move(root), source));
    result->failed_ = true;
    result->ready_.store(true, std::memory_order_relaxed);
    return result;
}
}
