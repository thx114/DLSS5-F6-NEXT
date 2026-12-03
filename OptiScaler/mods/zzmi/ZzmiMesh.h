#pragma once

#include <mods/gimi/GimiCommands.h>
#include "ZzmiMaterial.h"
#include "ZzmiOriginalRanges.h"
#include "ZzmiSkinning.h"
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <map>

namespace zzmi
{
class OverlayShaders;
std::uint32_t IndexKey(const D3D12_RESOURCE_DESC&, D3D12_HEAP_TYPE, UINT64 offset, DXGI_FORMAT);

struct MeshDraw
{
    gimi::Id index = gimi::InvalidId;
    std::array<gimi::Id, 8> vertices;
    gimi::Id material = gimi::InvalidId;
    bool originalGeometry = false;
    UINT count = 0, first = 0, maxVertex = 0;
    INT base = 0;
    MeshDraw() { vertices.fill(gimi::InvalidId); }
};

struct MeshPart
{
    gimi::OverrideSpec match;
    std::vector<MeshDraw> draws;
    std::vector<OriginalRange> originalRanges;
    unsigned vertexMask = 0;
    bool textured = false;
    bool skip = false;
};

struct MeshBuffer
{
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    D3D12_VERTEX_BUFFER_VIEW vertex{};
    D3D12_INDEX_BUFFER_VIEW index{};
    UINT requiredBones = 0;
};

struct MeshVariant
{
    struct Palette
    {
        unsigned mask = 0;
        D3D12_GPU_DESCRIPTOR_HANDLE start{};
        std::array<gimi::Id, PixelSlots> textures{};
    };
    std::vector<Palette> palettes;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptors;
    UINT increment = 0;
    std::map<std::uint32_t, std::vector<MeshPart>> parts;
    std::vector<std::pair<UINT, UINT>> skinRanges;
    mutable std::array<std::atomic<unsigned>, 2> skinPoseLogs{};
    using ShaderPass = std::pair<std::uint32_t, std::uint32_t>;
    const MeshPart* Find(std::uint32_t key, UINT first, UINT count, INT baseVertex, bool& ambiguous, ShaderPass pass = {}) const noexcept;
};

struct MeshPackage
{
    std::vector<MeshBuffer> buffers;
    bool hasTextures = false;
    bool hasPresent = false;
    mutable std::atomic<UINT64> lastMatchedSubmission{0};
    std::shared_ptr<OverlayShaders> overlayShaders;
    std::unique_ptr<SkinningPipeline> skinning;
    UINT64 skinGeneration = 0;
    mutable std::atomic<unsigned> skinDrawLogs{0}, skinSubmitLogs{0}, skinStallLogs{0};
    mutable std::atomic<unsigned> skinIndirectLogs{0}, skinProducerBindingLogs{0};
    void RecordSkin(ID3D12GraphicsCommandList*, const MeshDraw&, SkinPalette, const D3D12_VERTEX_BUFFER_VIEW& output) const;
    Microsoft::WRL::ComPtr<ID3D12Fence> uploaded;
    std::atomic<std::shared_ptr<const MeshVariant>> variant;
};

class MeshSession
{
    struct State;
    std::unique_ptr<State> state_;
    explicit MeshSession(std::unique_ptr<State> state);
public:
    struct Prepared;
    ~MeshSession();
    static std::shared_ptr<Prepared> Prepare(const gimi::LoadRequest&);
    static std::unique_ptr<MeshSession> Create(ID3D12Device*, std::shared_ptr<Prepared>, std::string& diagnostic,
                                               const std::filesystem::path& statePath = {});
    static std::unique_ptr<MeshSession> Load(ID3D12Device*, const gimi::LoadRequest&, std::string& diagnostic,
                                             const std::filesystem::path& statePath = {});
    const std::shared_ptr<MeshPackage>& Package() const noexcept;
    bool HasKeys() const noexcept;
    void Input(const std::array<bool, 256>& keys, bool prime);
    using PresentSubmit = bool (*)(void*, const gimi::BatchView&, const gimi::IniParameterImage&);
    bool PresentOverlay(const gimi::NativePresentValues&, void*, PresentSubmit, std::string& diagnostic);
    bool Refresh(std::string& diagnostic);
    bool Save(bool force, std::string& diagnostic);
};
}
