#pragma once

#include "GimiDx11Resources.h"
#include "GimiDxbcLinkage.h"
#include <bitset>
#include <span>

namespace gimi
{
using ApmiBoneMask = std::bitset<1024>;
struct ApmiPaletteWrite
{
    Id resource = InvalidId;
    ApmiBoneMask bones;
    Id mapResource = InvalidId;
};

class Dx11ApmiAttachShader final
{
    friend class Dx11ApmiAttach;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_;
    DXGI_FORMAT mapFormat_ = DXGI_FORMAT_UNKNOWN;
public:
    static Dx11ApmiAttachShader Create(ID3D11Device*, ID3DBlob&) noexcept;
    explicit operator bool() const noexcept { return shader_ != nullptr; }
    DXGI_FORMAT MapFormat() const noexcept { return mapFormat_; }
};

class Dx11ApmiSkinShader final
{
    friend class Dx11ApmiSkin;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_;
    UINT blocks_ = 0;
    bool morph_ = false;
public:
    static Dx11ApmiSkinShader Create(ID3D11Device*, ID3DBlob&, UINT blocks, bool morph) noexcept;
    explicit operator bool() const noexcept { return shader_ != nullptr; }
};

enum class ApmiMaterialKind : std::uint8_t { Stocking, Body };
inline constexpr UINT ApmiMaterialRows = 89;
inline constexpr UINT ApmiMaterialBytes = ApmiMaterialRows * 16;

class Dx11ApmiMaterialShader final
{
    friend class Dx11ApmiMaterial;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_;
    ApmiMaterialKind kind_ = ApmiMaterialKind::Stocking;
public:
    static Dx11ApmiMaterialShader Load(ID3D11Device*, const std::filesystem::path&, ApmiMaterialKind);
    explicit operator bool() const noexcept { return shader_ != nullptr; }
};

class Dx11ApmiMaterialStorage final
{
    friend class Dx11ApmiMaterial;
    struct Allocation
    {
        Microsoft::WRL::ComPtr<ID3D11Buffer> work, constants;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output;
        bool offsets = false;
    };
    std::shared_ptr<const Allocation> allocation_;
public:
    Dx11ApmiMaterialStorage() = default;
    Dx11ApmiMaterialStorage(const Dx11ApmiMaterialStorage&) = delete;
    Dx11ApmiMaterialStorage& operator=(const Dx11ApmiMaterialStorage&) = delete;
    bool Initialize(ID3D11Device*);
};

class Dx11ApmiMaterialSnapshot;
class Dx11ApmiMaterial final
{
    friend class Dx11ApmiMaterialSnapshot;
    struct Constant
    {
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
        UINT first = 0, count = D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT;
        bool Covers(UINT bytes, ID3D11Device*) const noexcept;
    } vertex_, pixel_, body_;
    std::array<Constant, 2> computeConstants_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranges_;
    std::shared_ptr<const Dx11ApmiMaterialStorage::Allocation> storage_;
    std::shared_ptr<const Dx11ApmiMaterialSnapshot> snapshot_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> originalOutput_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_, originalShader_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> sceneShader_, originalPixel_;
    UINT pixelSlot_ = 0, inputs_ = 0;
    enum class State : std::uint8_t { Empty, Prepared, Bound, Restored } state_ = State::Empty;
public:
    Dx11ApmiMaterial() = default;
    Dx11ApmiMaterial(const Dx11ApmiMaterial&) = delete;
    Dx11ApmiMaterial& operator=(const Dx11ApmiMaterial&) = delete;
    const char* Prepare(ID3D11DeviceContext*, const Dx11ApmiMaterialShader&, const Dx11ApmiMaterialStorage&,
        UINT pixelSlot, ID3D11Buffer* body, std::shared_ptr<const Dx11ApmiMaterialSnapshot> snapshot = {},
        ID3D11PixelShader* scene = nullptr) noexcept;
    bool SubmitAndBind() noexcept;
    bool ReplacesPixelShader() const noexcept { return sceneShader_ != nullptr; }
    bool Restore() noexcept;
};

class Dx11ApmiMaterialSnapshot final
{
    friend class Dx11ApmiMaterial;
public:
    class Storage final
    {
        friend class Dx11ApmiMaterialSnapshot;
        struct Allocation
        {
            Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
            bool offsets = false;
        };
        std::shared_ptr<const Allocation> allocation_;
    public:
        Storage() = default;
        Storage(const Storage&) = delete;
        Storage& operator=(const Storage&) = delete;
        bool Initialize(ID3D11Device*);
    };
private:
    std::shared_ptr<const Storage::Allocation> storage_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 2> owners_;
    Dx11ApmiMaterial::Constant source_;
    bool submitted_ = false;
    ID3D11Buffer* Match(ID3D11DeviceContext*) const noexcept;
public:
    Dx11ApmiMaterialSnapshot() = default;
    Dx11ApmiMaterialSnapshot(const Dx11ApmiMaterialSnapshot&) = delete;
    Dx11ApmiMaterialSnapshot& operator=(const Dx11ApmiMaterialSnapshot&) = delete;
    const char* Prepare(ID3D11DeviceContext*, const Storage&) noexcept;
    bool SourceCurrent() const noexcept;
    bool Submit() noexcept;
    bool Matches(ID3D11DeviceContext* context) const noexcept { return Match(context) != nullptr; }
    void ResetAfterRetirement() noexcept;
};

struct Dx11ApmiMaterialProgram
{
    Dx11ApmiMaterialShader compute;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel;
    Microsoft::WRL::ComPtr<ID3D11Buffer> defaults;
    dxbc::PixelBindings pixelInputs;
    std::uint64_t originalPixel = 0;
    UINT slot = 0;
    bool Load(ID3D11Device*, const ApmiMaterialSpec&);
    bool Matches(std::uint64_t hash, UINT pixelSlot) const noexcept;
};

class Dx11GenericComputeShader final
{
    friend class Dx11GenericCompute;
public:
    struct Slot
    {
        UINT slot = 0;
        bool raw = false, structured = false;
        D3D_SRV_DIMENSION dimension = D3D_SRV_DIMENSION_UNKNOWN;
        D3D_RESOURCE_RETURN_TYPE returnType{};
    };
private:
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_;
    std::vector<Slot> inputs_, outputs_;
public:
    static Dx11GenericComputeShader Create(ID3D11Device*, ID3DBlob&, std::string* error = nullptr);
    explicit operator bool() const noexcept { return shader_ != nullptr; }
};

struct BufferComputeShader
{
    struct DispatchLayout
    {
        std::array<UINT, 3> inputStrides{};
        std::array<UINT, 8> outputStrides{};
        UINT threads = 0, firstPose = 0, lastPose = 0;
        bool batched = false;
    } native;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    Dx11ApmiAttachShader attach;
    Dx11ApmiSkinShader skin;
    Dx11GenericComputeShader generic;
    std::array<UINT, 14> constantBytes{};
    UINT structuredStride = 0;
    bool parameters = false;
    std::string error;
};
struct BufferComputeLibrary
{
    struct SkinData
    {
        ApmiBoneMask bones;
        UINT weights = 0;
    };
    std::shared_ptr<const Plan> plan;
    std::shared_ptr<const ResourceFiles> skinFiles;
    std::vector<BufferComputeShader> shaders;
    std::vector<Dx11ApmiMaterialProgram> materials;
    std::vector<SkinData> skinData;
};
std::shared_ptr<const BufferComputeLibrary> CreateBufferComputeLibrary(
    std::shared_ptr<const Plan>, ID3D11Device*, std::vector<Diagnostic>&, std::shared_ptr<const ResourceFiles> = {});
bool NoComputeOutputConflict(ID3D11DeviceContext*, ID3D11Resource*) noexcept;

class Dx11ApmiDrawSource
{
public:
    virtual ~Dx11ApmiDrawSource() = default;
    virtual std::uint64_t ApmiFrame() const noexcept = 0;
    virtual std::uint64_t ApmiPresentedFrame() const noexcept = 0;
    virtual std::uint64_t ApmiResourceGap() const noexcept = 0;
    virtual bool ApmiPalette(Id, ApmiBoneMask&) const noexcept = 0;
    virtual std::shared_ptr<const Dx11ApmiCopyTarget> ApmiMorph(Binding) const noexcept = 0;
    virtual bool ApmiVertex(Id, Dx11RetainedBinding&) const noexcept = 0;
    virtual bool ResolveApmiVertex(Binding, Dx11RetainedBinding&) const noexcept = 0;
    virtual bool AcquireApmiVertex(Id, UINT bytes, Dx11RetainedBinding&) noexcept = 0;
    virtual std::shared_ptr<Dx11ApmiMaterialSnapshot> AcquireApmiMaterialSnapshot(Id, ID3D11DeviceContext*) noexcept { return {}; }
    virtual std::shared_ptr<const Dx11ApmiMaterialSnapshot> ApmiMaterialSnapshot(Id) const noexcept { return {}; }
};

class Dx11ApmiSkin final
{
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_, original_;
    std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, ApmiSkinInputs> inputs_, originalInputs_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output_, originalOutput_;
    std::shared_ptr<const Dx11ApmiCopyTarget> morph_;
    Dx11ApmiCopySource vertices_;
    Binding outputBinding_;
    UINT groups_ = 0;
    UINT inputCount_ = 0;
public:
    const char* Prepare(ID3D11DeviceContext*, const BufferComputeLibrary&, const Dx11StaticResources&,
        const Dx11ApmiDrawSource&, const Action&, const std::array<Binding, ApmiSkinSlots>&) noexcept;
    void Submit(ID3D11DeviceContext*) const noexcept;
    const Dx11ApmiCopySource& Vertices() const noexcept { return vertices_; }
    Binding Output() const noexcept { return outputBinding_; }
    bool KeepOwners(class Dx11RasterOwners&) const noexcept;
};

class Dx11ApmiAttach final
{
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_, original_;
    std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 2> inputs_, originalInputs_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> output_, originalOutput_;
    UINT groups_ = 0;
public:
    bool Prepare(ID3D11DeviceContext*, const Dx11ApmiAttachShader&, ID3D11ShaderResourceView* pose,
                 ID3D11ShaderResourceView* map, ID3D11UnorderedAccessView*, UINT groups) noexcept;
    void Submit() noexcept;
};

struct Dx11ComputeViewMismatch
{
    Target slot;
    D3D_RESOURCE_RETURN_TYPE expected{};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

class Dx11GenericCompute final
{
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader_, original_;
    struct InputBinding { UINT slot = 0; Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv, original; };
    struct OutputBinding { UINT slot = 0; Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav, original; };
    std::vector<InputBinding> inputs_;
    std::vector<OutputBinding> outputs_;
    std::array<Id, D3D11_PS_CS_UAV_REGISTER_COUNT> writtenResources_{};
    std::array<UINT, 3> groups_{};
public:
    const char* Prepare(ID3D11DeviceContext*, const Dx11GenericComputeShader&, const Dx11StaticResources&,
                        std::span<const Binding, 128> inputBindings, std::span<const Binding, 8> outputBindings,
                        std::span<const bool, 128> inputRaw, std::span<const bool, 8> outputRaw,
                        const void* copiesPtr, unsigned copyCount,
                        std::span<const Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> callerInputs,
                        std::span<const Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>> callerOutputs,
                        std::array<UINT, 3> groups, Dx11ComputeViewMismatch& mismatch);
    std::span<const Id> WrittenResources() const noexcept { return {writtenResources_.data(), outputs_.size()}; }
    void Submit() noexcept;
};

class Dx11ApmiDispatch final
{
public:
    using Original = void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT);
    struct Copy
    {
        Target slot;
        Id resource = InvalidId;
        Binding original, binding, replaced;
        Dx11ApmiCopySource source;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> originalView;
        std::shared_ptr<const Dx11ApmiCopyTarget> target;
    };
    static constexpr unsigned CopyCapacity = 64;
    bool AddCopy(ID3D11Device*, Target, Id resource, Binding original, ID3D11ShaderResourceView*,
                 std::uint64_t object, Binding& destination) noexcept;
    bool SetCopyTarget(unsigned, std::shared_ptr<const Dx11ApmiCopyTarget>) noexcept;
    std::span<const Copy> Copies() const noexcept { return {copies_.data(), copyCount_}; }
    std::span<const ApmiPaletteWrite> PaletteWrites() const noexcept { return writes_; }
    const Dx11ComputeViewMismatch& ViewMismatch() const noexcept { return viewMismatch_; }
    bool HasGpuWork() const noexcept { return !steps_.empty(); }
    const char* Prepare(ID3D11DeviceContext*, const BatchView&, const BufferComputeLibrary&,
                        const Dx11StaticResources&, std::array<UINT, 3> callerGroups,
                        std::span<const Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> callerInputs = {},
                        std::span<const Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView>> callerOutputs = {},
                        std::span<const Binding> callerInputBindings = {},
                        std::span<const Binding> callerOutputBindings = {});
    void Submit(Original) noexcept;
private:
    struct Step
    {
        enum class Kind : std::uint8_t { Copy, Attach, Generic };
        Kind kind = Kind::Copy;
        Id copy = InvalidId;
        Dx11ApmiAttach attach;
        Dx11GenericCompute generic;
    };
    std::array<Copy, CopyCapacity> copies_;
    std::vector<ApmiPaletteWrite> writes_;
    std::vector<Step> steps_;
    Dx11ComputeViewMismatch viewMismatch_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    std::array<UINT, 3> callerGroups_{};
    unsigned copyCount_ = 0;
    bool ready_ = false;
};

// A typed float view of the exact IA byte range. Source ownership belongs to
// each dispatch, never to an untyped pointer or an assumed immutable VB hash.
struct BufferComputeInput
{
    Microsoft::WRL::ComPtr<ID3D11Buffer> copy;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    UINT sourceBytes = 0, offset = 0;
};
struct BufferComputeDispatch
{
    std::shared_ptr<const BufferComputeLibrary> library;
    std::shared_ptr<const Dx11StaticResources> statics;
    std::shared_ptr<const BufferComputeInput> input;
    Dx11VertexReadLease vertex;
    std::array<Dx11VertexReadLease, 14> constants;
    std::array<UINT, 14> first{}, count{}, savedFirst{}, savedCount{};
    std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 14> savedConstants;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranges;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> savedShader;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> savedInput, savedParameters;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> savedOutput;
    Dx11LeaseView output;
    Id shader = InvalidId;
    UINT x = 0, y = 0, z = 0;
};
struct BufferStoreResult
{
    bool ready = false, issued = false;
    std::uint64_t invocation = 0, writeVersion = 0, microseconds = 0;
};

// One serial immediate-context session. Shader/staging creation is load-owned;
// requested VB copy shapes are created at the existing Present preparation.
// Dispatch objects are packet-owned until the existing real queue/fence retires.
class Dx11BufferCompute final
{
    struct Storage;
    std::unique_ptr<Storage> state_;
public:
    Dx11BufferCompute(ID3D11Device*, std::shared_ptr<const Dx11StaticResources>,
                      std::shared_ptr<const BufferComputeLibrary>);
    ~Dx11BufferCompute();
    void PrepareInputs(); // off draw, existing internal suppression required
    bool Prepare(ID3D11DeviceContext*, const Action&, Dx11ResourceProvider&,
                 BufferComputeDispatch&) noexcept;
    bool Submit(ID3D11DeviceContext*, const BufferComputeDispatch*, ID3D11ShaderResourceView*) noexcept;
    bool CanClear(Binding, Dx11LeaseView&) const noexcept;
    bool Clear(ID3D11DeviceContext*, Binding) noexcept;
    // Caller reserves failure retention BEFORE this synchronous GPU copy/Map.
    // A successful Map proves this copy complete, not an unrelated retirement.
    BufferStoreResult ReadScalar(ID3D11DeviceContext*, Binding, Id floatIndex,
                                 std::uint64_t invocation, float&) noexcept;
};
}
