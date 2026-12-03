#pragma once

#include "GimiCommands.h"
#include "GimiDebugOverlay.h"
#include "GimiDrawCache.h"
#include "GimiIdentity.h"
#include "GimiIniParams.h"
#include <wrl/client.h>
#include <atomic>
#include <optional>

namespace gimi
{
struct PreloadLimits
{
    std::uint64_t perFileBytes = 256ull * 1024 * 1024;
    std::uint64_t totalBytes = 2048ull * 1024 * 1024;
};
struct StaticResource
{
    ResourceKind kind = ResourceKind::Alias;
    std::vector<std::uint8_t> bytes;
    struct Mip { std::size_t offset; std::uint32_t rowPitch, slicePitch; };
    std::vector<Mip> mips;
    D3D11_BUFFER_DESC buffer{};
    D3D11_TEXTURE2D_DESC texture{};
    DXGI_FORMAT viewFormat = DXGI_FORMAT_UNKNOWN;
    std::uint32_t stride = 0;
    // Exact range minima and maxima over blocks of immutable index data.
    std::vector<std::array<std::uint32_t, 2>> indexTree;
};
class ResourceFiles final
{
    friend struct ResourceFileLoader;
    std::shared_ptr<const Plan> plan_;
    std::vector<StaticResource> resources_;
    IniParameterSpec parameters_;
    std::uint64_t totalBytes_ = 0, byteLimit_ = 0;
public:
    const Plan& Commands() const noexcept { return *plan_; }
    const auto& PlanOwner() const noexcept { return plan_; }
    const auto& Resources() const noexcept { return resources_; }
    const auto& Parameters() const noexcept { return parameters_; }
    std::uint64_t ParameterPageCapacity() const noexcept
    { return byteLimit_ >= totalBytes_ ? (byteLimit_ - totalBytes_) / (IniParameterScalars * sizeof(float)) : 0; }
};
struct FilePreloadResult
{
    std::shared_ptr<const ResourceFiles> files;
    std::vector<Diagnostic> diagnostics;
    explicit operator bool() const noexcept { return files != nullptr; }
};
// Full required file set and parameter ABI validation. GPU parameter versions
// are prepared separately by the actual execution flights, off the draw path.
FilePreloadResult PreloadResources(std::shared_ptr<const Plan> plan, PreloadLimits limits = {});

struct Dx11LeaseView
{
    ID3D11Resource* resource = nullptr; // borrowed, retained by Dx11StaticResources
    ID3D11Buffer* buffer = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    Binding binding;
    ResourceIdentity identity;
    // Actual format/device proof, never a filename/shader declaration. Set by
    // static texture preparation or the separately owned Present private-texture factory.
    bool sampleableFloat2D = false;
    ID3D11UnorderedAccessView* uav = nullptr; // only declared structured formatter output
};
class Dx11StaticResources final
{
    friend struct Dx11ResourceLoader;
    struct Lease
    {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
        Binding binding;
        ResourceIdentity identity;
        bool sampleableFloat2D = false;
    };
    std::shared_ptr<const ResourceFiles> files_;
    std::vector<Lease> leases_;
    mutable std::atomic<unsigned> parameterPages_{0};
    std::shared_ptr<const DebugOverlayLibrary> debugOverlay_;
    std::array<Microsoft::WRL::ComPtr<ID3D11RasterizerState>, 2> raster_;
    std::vector<Microsoft::WRL::ComPtr<ID3D11BlendState>> blendStates_;
    std::uint64_t firstLease_ = 0, deviceGeneration_ = 0;
public:
    // O(1), no AddRef/GetDesc/GetResource/IO/hash/allocation or upload.
    ID3D11RasterizerState* Raster(unsigned n) const noexcept { return n && n <= raster_.size() ? raster_[n - 1].Get() : nullptr; }
    const auto& DebugOverlay() const noexcept { return debugOverlay_; }
    ID3D11BlendState* BlendState(Id id) const noexcept { return id < blendStates_.size() ? blendStates_[id].Get() : nullptr; }
    bool ClaimParameterPages(unsigned pages) const noexcept
    {
        auto count = parameterPages_.load(std::memory_order_relaxed);
        for (;;)
        {
            if (count > files_->ParameterPageCapacity() || pages > files_->ParameterPageCapacity() - count ||
                pages > UINT32_MAX - count) return false;
            if (parameterPages_.compare_exchange_weak(count, count + pages, std::memory_order_relaxed)) return true;
        }
    }
    void ReleaseParameterPages(unsigned count) const noexcept
    { if (count) parameterPages_.fetch_sub(count, std::memory_order_relaxed); }
    bool Resolve(Binding binding, Dx11LeaseView& out) const noexcept;
    Id SourceId(const Dx11LeaseView& view) const noexcept
    {
        Dx11LeaseView owned;
        return view.binding.object && Resolve(view.binding, owned) && owned.buffer == view.buffer && owned.resource == view.resource ?
            static_cast<Id>(view.binding.object - firstLease_) : InvalidId;
    }
    bool Get(Id resource, Dx11LeaseView& out) const noexcept;
    bool Indices(const Dx11LeaseView&, DXGI_FORMAT, std::uint32_t offset,
                 std::uint32_t first, std::uint32_t count, IndexWindow&) const noexcept;
    bool Initialize(CommandState& state) const noexcept;
    std::uint64_t DeviceGeneration() const noexcept { return deviceGeneration_; }
    const auto& Files() const noexcept { return files_; }
};
struct Dx11PreloadResult
{
    std::shared_ptr<const Dx11StaticResources> resources;
    std::vector<Diagnostic> diagnostics;
    HRESULT deviceResult = S_OK;
    explicit operator bool() const noexcept { return resources != nullptr; }
};
// Initialization only, on the device owner's safe thread, internal-hook
// suppression active. firstLease reserves [firstLease, firstLease+count) in the
// runtime's GLOBAL never-reused lease ID domain. Publish only after full success.
// Hold the returned set through alias references, submissions and GPU retirement;
// destruction releases COM objects but DOES NOT prove GPU completion.
Dx11PreloadResult CreateDx11Resources(std::shared_ptr<const ResourceFiles> files,
                                    ID3D11Device* device, std::uint64_t deviceGeneration,
                                    std::uint64_t firstLease, HashPolicy policy = {});

struct Dx11ApmiCopyTarget
{
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
};

struct ApmiCopyCreateCalls { std::uint64_t buffers = 0, srvs = 0; };

class Dx11ApmiCopySource final
{
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer_;
    UINT firstByte_ = 0, bytes_ = 0;
    ResourceKind destination_ = ResourceKind::Alias;
    static Dx11ApmiCopySource RawWindow(ID3D11Device*, ID3D11ShaderResourceView*, std::optional<UINT> poseBackingBytes) noexcept;
public:
    static Dx11ApmiCopySource Raw(ID3D11Device*, ID3D11ShaderResourceView*) noexcept;
    static Dx11ApmiCopySource Pose(ID3D11Device*, ID3D11ShaderResourceView*, UINT capturedBackingBytes) noexcept;
    static Dx11ApmiCopySource Vertex(ID3D11Device*, ID3D11Buffer*, ID3D11UnorderedAccessView*, UINT producedBytes) noexcept;
    explicit operator bool() const noexcept { return bytes_ != 0; }
    UINT Bytes() const noexcept { return bytes_; }
    ID3D11Buffer* Buffer() const noexcept { return buffer_.Get(); }
    bool Allocate(ID3D11Device*, Dx11ApmiCopyTarget&, ApmiCopyCreateCalls* calls = nullptr) const noexcept;
    void Submit(ID3D11DeviceContext*, const Dx11ApmiCopyTarget&) const noexcept;
};
} // namespace gimi
