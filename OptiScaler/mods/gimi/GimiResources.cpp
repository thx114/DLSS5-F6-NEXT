#include "GimiResources.h"
#include <mods/MiIndexRange.h>
#include "GimiDds.h"
#include "GimiPng.h"
#include "GimiExpression.h"
#include <fstream>
#include <limits>
#include <stdexcept>
#include <algorithm>
#include <sstream>
#include <locale>
#include <cstring>

namespace gimi
{
namespace
{
struct ResourceFailure { Diagnostic diagnostic; HRESULT hr = S_OK; };
[[noreturn]] void Fail(const SourceLocation& source, std::string message,
                       DiagnosticCode code = DiagnosticCode::Unsupported, HRESULT hr = S_OK)
{
    throw ResourceFailure{{code, source, std::move(message)}, hr};
}
SourceLocation FieldSource(const Plan& plan, const ResourceSpec& resource, std::string_view field)
{
    for (const auto& section : plan.Configuration()->sections)
        if (section.canonicalName == resource.name)
            for (const auto& entry : section.entries) if (entry.key == field) return entry.source;
    return resource.source;
}
// Output aliases need an owning RTV/DSV at execution, not an immutable SRV.
// Keep this use separate and propagate it through every alias predecessor; a
// file/inline resource must never acquire OM permission via an alias chain.
struct Usage { bool vertex = false, index = false, texture = false, dynamic = false, output = false; };
bool Merge(Usage& a, Usage b) noexcept
{
    const auto old = a;
    a.vertex |= b.vertex; a.index |= b.index; a.texture |= b.texture; a.dynamic |= b.dynamic; a.output |= b.output;
    return old.vertex != a.vertex || old.index != a.index || old.texture != a.texture ||
        old.dynamic != a.dynamic || old.output != a.output;
}
std::vector<Usage> CollectResourceUsage(const Plan& plan)
{
    std::vector<Usage> usage(plan.Resources().size());
    std::vector<std::pair<Id, Id>> edges;
    // Only the final startup binding feeds runtime uses. Earlier snapshots
    // already carry their canonical source, including alias-to-alias copies.
    std::vector<Id> initialized(plan.Resources().size(), InvalidId);
    for (const auto& initial : plan.InitialResources())
    {
        if (initial.destination >= initialized.size() ||
            (initial.resource != InvalidId && initial.resource >= initialized.size()))
            Fail(initial.source, "Invalid static resource initializer", DiagnosticCode::InvalidSyntax);
        initialized[initial.destination] = initial.resource;
    }
    for (Id id = 0; id < initialized.size(); ++id)
        if (initialized[id] != InvalidId) edges.emplace_back(initialized[id], id);
    for (const auto& format : plan.FormatTexts())
        for (const auto id : {format.font, format.text, format.parameters, format.positions})
        {
            if (id >= usage.size()) Fail(format.source, "Invalid FormatText resource");
            usage[id].texture = true;
        }
    for (const auto& program : plan.Programs())
        for (const auto& list : program.commands)
            for (const auto& command : list)
            {
                if (command.op != CommandOp::Reference || command.sourceTarget.kind != TargetKind::Resource) continue;
                const Id id = command.sourceTarget.index;
                if (id >= usage.size()) Fail(command.source, "Invalid compiled resource reference", DiagnosticCode::InvalidSyntax);
                switch (command.destination.kind)
                {
                case TargetKind::Resource:
                    if (plan.Resources()[id].kind == ResourceKind::WritableTypedBuffer)
                        Fail(command.source, "Typed RWBuffer aliases need a typed consumer contract");
                    edges.emplace_back(id, command.destination.index); break;
                case TargetKind::VertexBuffer: usage[id].vertex = true; break;
                case TargetKind::IndexBuffer: usage[id].index = true; break;
                case TargetKind::PixelTexture: case TargetKind::VertexTexture: case TargetKind::ComputeTexture:
                    usage[id].texture = true; break;
                case TargetKind::ComputeOutput:
                    if (plan.Resources()[id].kind == ResourceKind::WritableTypedBuffer &&
                        ((command.destination.index == 1 && plan.Resources()[id].format == "r32_float") ||
                         (command.destination.index == 2 && plan.Resources()[id].format == "r32g32b32a32_float"))) break;
                    if (plan.Resources()[id].kind != ResourceKind::Alias &&
                        plan.Resources()[id].kind != ResourceKind::WritableStructuredBuffer &&
                        plan.Resources()[id].kind != ResourceKind::PositionsBuffer &&
                        plan.Resources()[id].kind != ResourceKind::WritableRawBuffer)
                        Fail(command.source, "Compute output needs a writable structured, raw or alias resource");
                    break;
                case TargetKind::This: usage[id].dynamic = true; break;
                case TargetKind::RenderTarget: case TargetKind::DepthTarget:
                    usage[id].output = true; break;
                default: Fail(command.source, "Unsupported static resource destination");
                }
            }
    // Fixed-point propagation is Load-only and has at most five bits per node.
    bool changed;
    do
    {
        changed = false;
        for (const auto edge : edges)
        {
            if (edge.second >= usage.size()) Fail({}, "Invalid compiled alias destination", DiagnosticCode::InvalidSyntax);
            changed |= Merge(usage[edge.first], usage[edge.second]);
        }
    } while (changed);
    return usage;
}
IniParameterSpec ParameterUsage(const Plan& plan)
{
    IniParameterSpec spec;
    if (!plan.Touches().iniParameters) return spec;
    spec.required = true;
    for (const auto& initial : plan.InitialParameters())
    {
        if (initial.scalar >= IniParameterScalars) Fail(initial.source, "Invalid initial IniParams scalar", DiagnosticCode::InvalidSyntax);
        spec.defaults[initial.scalar] = IniParameterBits(initial.value);
        if (spec.source.file.empty()) spec.source = initial.source;
    }
    for (const auto& program : plan.Programs())
    for (const auto& phase : program.commands) for (const auto& command : phase)
    {
        if (command.op == CommandOp::SetParameter)
        {
            if (command.index >= IniParameterScalars) Fail(command.source, "Invalid IniParams write", DiagnosticCode::InvalidSyntax);
            if (spec.source.file.empty()) spec.source = command.source;
        }
        for (const auto target : {command.destination, command.sourceTarget})
            if ((target.kind == TargetKind::PixelTexture || target.kind == TargetKind::VertexTexture) && target.index == IniParameterRegister)
                Fail(command.source, "IniParams t120 conflicts with an explicit resource command");
    }
    for (const auto& expression : plan.Expressions()) for (const auto& token : expression.code)
    {
        if (token.op == ExprOp::Parameter && spec.source.file.empty()) spec.source = expression.source;
        if (token.op == ExprOp::Filter && (token.target.kind == TargetKind::PixelTexture ||
            token.target.kind == TargetKind::VertexTexture) && token.target.index == IniParameterRegister)
            Fail(expression.source, "IniParams t120 cannot also be a game-resource filter");
    }
    return spec;
}
std::vector<std::uint8_t> ReadFile(const ResourceSpec& spec, const SourceLocation& source,
                                    PreloadLimits limits, std::uint64_t& total)
{
    std::ifstream input(spec.filename, std::ios::binary | std::ios::ate);
    if (!input) Fail(source, "Cannot open resource: " + PathUtf8(spec.filename), DiagnosticCode::Io);
    const auto end = input.tellg();
    if (end <= 0) Fail(source, "Empty or unreadable resource", DiagnosticCode::Io);
    const auto size = static_cast<std::uint64_t>(end);
    if (size > limits.perFileBytes || total > limits.totalBytes || size > limits.totalBytes - total ||
        size > static_cast<std::uint64_t>((std::numeric_limits<std::streamsize>::max)()) || size > SIZE_MAX)
        Fail(source, "Resource preload byte budget exceeded", DiagnosticCode::Limit);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)) || input.peek() != std::char_traits<char>::eof())
        Fail(source, "Resource changed or incomplete read during preload", DiagnosticCode::Io);
    total += size;
    return bytes;
}
} // namespace
struct ResourceFileLoader
{
    static std::shared_ptr<const ResourceFiles> Load(std::shared_ptr<const Plan> plan, PreloadLimits limits)
    {
        if (!plan || !limits.perFileBytes || !limits.totalBytes) Fail({}, "Plan and nonzero resource budgets required", DiagnosticCode::InvalidSyntax);
        const auto usage = CollectResourceUsage(*plan);
        auto files = std::make_shared<ResourceFiles>();
        files->plan_ = plan;
        files->parameters_ = ParameterUsage(*plan);
        files->resources_.resize(plan->Resources().size());
        const auto& parameters = files->parameters_;
        // CPU defaults and startup aliases are load-owned. Actual reader pages
        // claim their byte budget when the execution flights are constructed.
        std::uint64_t total = std::uint64_t(plan->InitialResources().size()) * sizeof(ResourceInitializer);
        if (parameters.required) total += sizeof(IniParameterSpec);
        const auto& budgetSource = parameters.source.file.empty() && !plan->InitialResources().empty() ?
            plan->InitialResources().front().source : parameters.source;
        if (total > limits.totalBytes) Fail(budgetSource, "Static initialization/IniParams defaults exceed resource preload budget", DiagnosticCode::Limit);
        for (Id id = 0; id < plan->Resources().size(); ++id)
        {
            const auto& spec = plan->Resources()[id];
            auto& item = files->resources_[id]; item.kind = spec.kind;
            if (spec.kind == ResourceKind::Alias || IsBufferCopyDestination(spec.kind)) continue;
            if (usage[id].output)
                Fail(spec.source, "Immutable static resource cannot supply an owning RTV/DSV, including through aliases");
            const auto source = FieldSource(*plan, spec, "filename");
            if (!spec.filename.empty())
            {
                if (!spec.absentFile) item.bytes = ReadFile(spec, source, limits, total);
            }
            else if (spec.kind == ResourceKind::PositionsBuffer || spec.kind == ResourceKind::WritableStructuredBuffer ||
                     spec.kind == ResourceKind::WritableTypedBuffer)
            {
                const auto bytes = std::uint64_t(spec.stride) * spec.array;
                if (bytes > limits.perFileBytes || bytes > limits.totalBytes - total)
                    Fail(spec.source, "Writable resource exceeds preload budget", DiagnosticCode::Limit);
                item.bytes.resize(static_cast<std::size_t>(bytes));
            }
            else if (spec.kind == ResourceKind::WritableRawBuffer)
            {
                if (!spec.byteWidth || (spec.byteWidth % 4) || spec.byteWidth > limits.perFileBytes || spec.byteWidth > limits.totalBytes - total)
                    Fail(spec.source, "Writable raw buffer exceeds preload budget", DiagnosticCode::Limit);
                item.bytes.resize(spec.byteWidth);
            }
            else if (!spec.data.empty())
            {
                const auto data = Trim(spec.data);
                if (data.size() >= 2 && data.front() == '"' && data.back() == '"')
                {
                    if (spec.kind != ResourceKind::InlineBuffer) Fail(spec.source, "String data requires a typed byte buffer");
                    // Fixed ConstructInitialDataString copies bytes between the
                    // quotes verbatim, WITHOUT a synthetic NUL or escape decode.
                    item.bytes.assign(data.begin() + 1, data.end() - 1);
                }
                else
                {
                    std::istringstream values(data); values.imbue(std::locale::classic());
                    std::string type; values >> type;
                    if (spec.kind != ResourceKind::StructuredBuffer || LowerAscii(type) != "r32_float")
                        Fail(spec.source, "Only explicit R32_FLOAT structured initial data is supported");
                    float value;
                    while (values >> value)
                    {
                        if (!std::isfinite(value) || item.bytes.size() >= 4096u * 2048u) Fail(spec.source, "Invalid/oversize structured initial data");
                        const auto offset = item.bytes.size(); item.bytes.resize(offset + sizeof(value));
                        std::memcpy(item.bytes.data() + offset, &value, sizeof(value));
                    }
                    if (!values.eof()) Fail(spec.source, "Malformed structured initial data");
                }
            }
            if (spec.filename.empty())
            {
                if (item.bytes.empty() || item.bytes.size() > limits.perFileBytes || total > limits.totalBytes || item.bytes.size() > limits.totalBytes - total)
                    Fail(spec.source, "Inline/structured resource budget exceeded", DiagnosticCode::Limit);
                total += item.bytes.size();
            }
            auto format = ParseResourceFormat(spec.format);
            if (spec.kind == ResourceKind::InlineBuffer && spec.format.empty()) format = DXGI_FORMAT_R8_UINT;
            if (!spec.format.empty() && format == DXGI_FORMAT_UNKNOWN)
                Fail(FieldSource(*plan, spec, "format"), "Unsupported resource format: " + spec.format);
            const auto use = usage[id];
            if (spec.kind == ResourceKind::FileTexture)
            {
                if (use.vertex || use.index) Fail(spec.source, "Texture2D cannot supply vertex/index buffer bindings");
                if (spec.stride) Fail(FieldSource(*plan, spec, "stride"), "Texture2D stride override unsupported");
                if (spec.absentFile) continue;
                detail::DdsImage image;
                std::string error;
                const auto extension = LowerAscii(PathUtf8(spec.filename.extension()));
                if (extension == ".png")
                {
                    const auto encoded = item.bytes.size();
                    if (!detail::DecodePng(item.bytes, image, (std::min)(limits.perFileBytes, limits.totalBytes - total), error)) Fail(source, std::move(error));
                    total = total - encoded + item.bytes.size();
                }
                else if (extension != ".dds") Fail(source, "Expected a DDS or PNG Texture2D");
                else if (!detail::DecodeDds(item.bytes, image, error)) Fail(source, std::move(error));
                if (format != DXGI_FORMAT_UNKNOWN && format != image.descriptor.Format)
                    Fail(FieldSource(*plan, spec, "format"), "Unsupported texture format reinterpretation/conversion");
                item.texture = image.descriptor; item.viewFormat = image.descriptor.Format;
                for (const auto mip : image.mips) item.mips.push_back({mip.offset, mip.rowPitch, mip.slicePitch});
                continue;
            }
            if (spec.kind == ResourceKind::WritableTypedBuffer)
            {
                if (use.index || use.vertex || use.dynamic || (format != DXGI_FORMAT_R32G32B32A32_FLOAT && format != DXGI_FORMAT_R32_FLOAT))
                    Fail(spec.source, "Typed RWBuffer cannot provide index, vertex or untyped caller bindings");
                item.stride = FormatElementBytes(format);
                const bool srv = use.texture || format == DXGI_FORMAT_R32G32B32A32_FLOAT;
                item.buffer = {static_cast<UINT>(item.bytes.size()), D3D11_USAGE_DEFAULT,
                               UINT(D3D11_BIND_UNORDERED_ACCESS | (srv ? D3D11_BIND_SHADER_RESOURCE : 0)), 0, 0, 0};
                item.viewFormat = format;
                continue;
            }
            if (spec.kind == ResourceKind::StructuredBuffer || spec.kind == ResourceKind::PositionsBuffer || spec.kind == ResourceKind::WritableStructuredBuffer)
            {
                if (use.vertex || use.index || item.bytes.empty() || item.bytes.size() > UINT32_MAX ||
                    (spec.array ? item.bytes.size() % spec.array : !spec.stride || item.bytes.size() % spec.stride))
                    Fail(spec.source, "Structured resource has incompatible bindings/array/data");
                const auto stride = spec.array ? item.bytes.size() / spec.array : spec.stride;
                if (!stride || stride > 2048 || stride % 4 || (spec.stride && spec.stride != stride))
                    Fail(spec.source, "StructuredBuffer requires exact data-derived stride");
                item.stride = static_cast<UINT>(stride);
                const bool writable=spec.kind==ResourceKind::PositionsBuffer || spec.kind==ResourceKind::WritableStructuredBuffer;
                item.buffer = {static_cast<UINT>(item.bytes.size()),
                    writable ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE,
                    UINT(D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_UNORDERED_ACCESS : 0)),
                    0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, item.stride};
                item.viewFormat = DXGI_FORMAT_UNKNOWN;
                continue;
            }
            if (spec.kind == ResourceKind::RawFileBuffer || spec.kind == ResourceKind::WritableRawBuffer)
            {
                if (item.bytes.empty() || item.bytes.size() > UINT32_MAX || (item.bytes.size() % 4) ||
                    (spec.stride && (item.bytes.size() % spec.stride)) ||
                    (!spec.format.empty() && format != DXGI_FORMAT_R32_TYPELESS))
                    Fail(spec.source, "Raw ByteAddressBuffer requires 4-byte aligned size and optional R32_TYPELESS format");
                item.stride = spec.stride ? spec.stride : 4u;
                const bool writable = spec.kind == ResourceKind::WritableRawBuffer;
                const UINT defaultBind = D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_UNORDERED_ACCESS : 0u);
                const UINT bindFlags = spec.bindFlags ? spec.bindFlags : defaultBind;
                item.buffer = {static_cast<UINT>(item.bytes.size()), writable ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE,
                    bindFlags, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
                item.viewFormat = DXGI_FORMAT_R32_TYPELESS;
                continue;
            }
            if (spec.kind != ResourceKind::FileBuffer && spec.kind != ResourceKind::InlineBuffer) Fail(spec.source, "Unsupported resource kind");
            if (item.bytes.size() > UINT32_MAX) Fail(source, "DX11 Buffer exceeds UINT ByteWidth", DiagnosticCode::Limit);
            const auto element = FormatElementBytes(format);
            if (format != DXGI_FORMAT_UNKNOWN && !element)
                Fail(FieldSource(*plan, spec, "format"), "Unsupported block-compressed/typeless buffer format");
            item.stride = spec.stride ? spec.stride : element;
            if (!item.stride || item.bytes.size() % item.stride)
                Fail(FieldSource(*plan, spec, "stride"), "Buffer requires exact nonzero stride/format and integral element count");
            if (use.index && format != DXGI_FORMAT_R16_UINT && format != DXGI_FORMAT_R32_UINT)
                Fail(FieldSource(*plan, spec, "format"), "Index buffer requires explicit R16_UINT or R32_UINT");
            if (use.index && item.stride != element) Fail(spec.source, "Index-buffer stride must equal the declared index format size");
            const bool srv = use.texture || (use.dynamic && element);
            if (srv && (!element || item.bytes.size() % element))
                Fail(FieldSource(*plan, spec, "format"), "Typed buffer SRV requires a supported format and exact elements");
            // Vertex and index creation flags are inexpensive, immutable and
            // legal together. Actual bind destination still needs tape preflight.
            const UINT defaultBind = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER;
            const UINT bindFlags = (spec.bindFlags ? spec.bindFlags : defaultBind) | (srv ? D3D11_BIND_SHADER_RESOURCE : 0u);
            item.buffer = {static_cast<UINT>(item.bytes.size()), D3D11_USAGE_IMMUTABLE,
                bindFlags, 0, 0, 0};
            item.viewFormat = format;
            if (format == DXGI_FORMAT_R16_UINT || format == DXGI_FORMAT_R32_UINT)
            {
                // Format alone is not sufficient: a typed SRV may use the
                // same scalar type with a different declared stride.
                if (item.stride != element) continue;
                const auto count = item.bytes.size() / item.stride;
                const auto indexBytes = mi::indices::Nodes(count) * sizeof(mi::indices::Bounds);
                if (indexBytes > limits.totalBytes - total)
                    Fail(source, "Index range table exceeds MOD preload budget", DiagnosticCode::Limit);
                total += indexBytes;
                item.indexTree = mi::indices::Build(item.bytes, item.stride);
            }
        }
        files->totalBytes_ = total; files->byteLimit_ = limits.totalBytes;
        return files;
    }
};
FilePreloadResult PreloadResources(std::shared_ptr<const Plan> plan, PreloadLimits limits)
{
    try { return {ResourceFileLoader::Load(std::move(plan), limits), {}}; }
    catch (const ResourceFailure& e) { return {nullptr, {e.diagnostic}}; }
    catch (const std::exception& e) { return {nullptr, {{DiagnosticCode::Io, {}, e.what()}}}; }
}
struct Dx11ResourceLoader
{
    static std::shared_ptr<const Dx11StaticResources> Create(std::shared_ptr<const ResourceFiles> files,
        ID3D11Device* device, std::uint64_t generation, std::uint64_t first, HashPolicy policy)
    {
        if (!files || !device || !generation || !first || files->Resources().size() > UINT64_MAX - first || policy.textureVersion > 1)
            Fail({}, "Invalid device/publication lease range/hash policy", DiagnosticCode::InvalidSyntax);
        if (policy.trackRegionHashes)
        {
            const auto& plan = files->Commands();
            const auto source = plan.Entries().empty() ? SourceLocation{} : plan.Programs()[plan.Entries().front()].source;
            Fail(source, "Unsupported XXMI track_region_hashes mode; this slice uses exact full-resource identity and separately compiled draw/index ranges");
        }
        auto set = std::make_shared<Dx11StaticResources>();
        if (files->Commands().Touches().debugOverlay || !files->Commands().SoftwareMouse().empty() || !files->Commands().BackbufferShaders().empty())
        {
            std::vector<Diagnostic> diagnostics;
            set->debugOverlay_ = CreateDebugOverlayLibrary(files->PlanOwner(), device, diagnostics);
            if (!set->debugOverlay_)
            {
                if (!diagnostics.empty()) throw ResourceFailure{std::move(diagnostics.front()), E_FAIL};
                Fail({}, "DebugShaderOutput resource preparation failed", DiagnosticCode::Unsupported);
            }
        }
        if (files->Commands().Touches().rasterCustom)
        {
            // ParseRSState defaults, NOT a merge with the game's state.
            D3D11_RASTERIZER_DESC desc{}; desc.FillMode = D3D11_FILL_SOLID; desc.DepthClipEnable = TRUE;
            for (unsigned i = 0; i < set->raster_.size(); ++i)
            {
                desc.CullMode = i ? D3D11_CULL_BACK : D3D11_CULL_NONE; desc.FrontCounterClockwise = !i;
                const auto hr = device->CreateRasterizerState(&desc, set->raster_[i].GetAddressOf());
                if (FAILED(hr) || !set->raster_[i]) Fail({}, "Exact TexFx raster state creation failed", DiagnosticCode::Unsupported, hr);
            }
        }
        if (files->Commands().Touches().blendCustom)
        {
            static_assert(D3D11_BLEND_OP_ADD == 1 && D3D11_BLEND_OP_MAX == 5 &&
                          D3D11_BLEND_ZERO == 1 && D3D11_BLEND_ONE == 2 &&
                          D3D11_BLEND_BLEND_FACTOR == 14 && D3D11_BLEND_INV_BLEND_FACTOR == 15 &&
                          D3D11_BLEND_INV_SRC1_ALPHA == 19, "Blend enum ABI mismatch");
            set->blendStates_.resize(files->Commands().BlendStates().size());
            for (std::size_t i = 0; i < set->blendStates_.size(); ++i)
            {
                const auto& bs = files->Commands().BlendStates()[i];
                D3D11_BLEND_DESC desc{};
                desc.AlphaToCoverageEnable = FALSE;
                desc.IndependentBlendEnable = FALSE;
                desc.RenderTarget[0].BlendEnable = bs.blendEnable ? TRUE : FALSE;
                desc.RenderTarget[0].BlendOp = static_cast<D3D11_BLEND_OP>(bs.blendOp);
                desc.RenderTarget[0].SrcBlend = static_cast<D3D11_BLEND>(bs.srcBlend);
                desc.RenderTarget[0].DestBlend = static_cast<D3D11_BLEND>(bs.destBlend);
                desc.RenderTarget[0].BlendOpAlpha = static_cast<D3D11_BLEND_OP>(bs.blendOpAlpha);
                desc.RenderTarget[0].SrcBlendAlpha = static_cast<D3D11_BLEND>(bs.srcBlendAlpha);
                desc.RenderTarget[0].DestBlendAlpha = static_cast<D3D11_BLEND>(bs.destBlendAlpha);
                desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
                const auto hr = device->CreateBlendState(&desc, set->blendStates_[i].GetAddressOf());
                if (FAILED(hr) || !set->blendStates_[i])
                    Fail({}, "CustomShader blend state creation failed", DiagnosticCode::Unsupported, hr);
            }
        }
        set->files_ = files; set->firstLease_ = first; set->deviceGeneration_ = generation;
        set->leases_.resize(files->Resources().size());
        for (Id id = 0; id < files->Resources().size(); ++id)
        {
            const auto& input = files->Resources()[id];
            const auto& spec = files->Commands().Resources()[id];
            auto& lease = set->leases_[id];
            lease.identity = ResourceIdentity::KnownNull();
            if (spec.InitiallyNull()) continue;
            const auto source = FieldSource(files->Commands(), spec, "filename");
            const auto object = first + id;
            HRESULT hr;
            IdentityRecord identity;
            if (input.kind != ResourceKind::FileTexture)
            {
                D3D11_SUBRESOURCE_DATA initial{input.bytes.data(), 0, 0};
                hr = device->CreateBuffer(&input.buffer, &initial, lease.buffer.GetAddressOf());
                if (FAILED(hr)) Fail(source, "DX11 immutable CreateBuffer failed", DiagnosticCode::Unsupported, hr);
                hr = lease.buffer.As(&lease.resource);
                if (FAILED(hr)) Fail(source, "DX11 buffer resource interface unavailable", DiagnosticCode::Unsupported, hr);
                if (input.buffer.BindFlags & D3D11_BIND_SHADER_RESOURCE)
                {
                    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
                    if (input.buffer.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS)
                    {
                        view.Format = DXGI_FORMAT_R32_TYPELESS;
                        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
                        view.BufferEx.NumElements = input.buffer.ByteWidth / 4;
                        view.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
                    }
                    else
                    {
                        view.Format = input.viewFormat; view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                        const UINT element = (input.buffer.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) ?
                            input.buffer.StructureByteStride : FormatElementBytes(input.viewFormat);
                        if (!element || input.buffer.ByteWidth % element) Fail(source, "Invalid structured/typed view element size");
                        view.Buffer.NumElements = input.buffer.ByteWidth / element;
                    }
                    hr = device->CreateShaderResourceView(lease.resource.Get(), &view, lease.srv.GetAddressOf());
                    if (FAILED(hr)) Fail(source, "DX11 typed/raw buffer SRV unsupported by device/format", DiagnosticCode::Unsupported, hr);
                }
                if (input.buffer.BindFlags & D3D11_BIND_UNORDERED_ACCESS)
                {
                    D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
                    if (input.buffer.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS)
                    {
                        view.Format = DXGI_FORMAT_R32_TYPELESS;
                        view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                        view.Buffer.NumElements = input.buffer.ByteWidth / 4;
                        view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
                    }
                    else
                    {
                        view.Format = input.viewFormat; view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                        const auto element = view.Format == DXGI_FORMAT_UNKNOWN ? input.buffer.StructureByteStride : FormatElementBytes(view.Format);
                        if (!element || input.buffer.ByteWidth % element) Fail(source, "Invalid writable buffer element size");
                        view.Buffer.NumElements = input.buffer.ByteWidth / element;
                    }
                    hr = device->CreateUnorderedAccessView(lease.resource.Get(), &view, lease.uav.GetAddressOf());
                    if (FAILED(hr)) Fail(source, "DX11 declared buffer UAV creation failed", DiagnosticCode::Unsupported, hr);
                }
                if (!identity.CreateBuffer(object, generation, input.buffer, {input.bytes.data(), input.bytes.size(), 0}))
                    Fail(source, "Unsupported buffer identity descriptor/CPU image");
                lease.binding = {object, lease.srv.Get() ? object : 0, generation, input.stride, 0,
                    static_cast<std::uint32_t>(input.viewFormat), input.buffer.ByteWidth};
            }
            else
            {
                std::vector<D3D11_SUBRESOURCE_DATA> initial;
                initial.reserve(input.mips.size());
                for (const auto mip : input.mips)
                    initial.push_back({input.bytes.data() + mip.offset, mip.rowPitch, mip.slicePitch});
                Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
                hr = device->CreateTexture2D(&input.texture, initial.data(), texture.GetAddressOf());
                if (FAILED(hr)) Fail(source, "DX11 immutable CreateTexture2D failed", DiagnosticCode::Unsupported, hr);
                hr = texture.As(&lease.resource);
                if (FAILED(hr)) Fail(source, "DX11 texture resource interface unavailable", DiagnosticCode::Unsupported, hr);
                D3D11_SHADER_RESOURCE_VIEW_DESC view{};
                view.Format = input.viewFormat; view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                view.Texture2D.MipLevels = input.texture.MipLevels;
                hr = device->CreateShaderResourceView(lease.resource.Get(), &view, lease.srv.GetAddressOf());
                if (FAILED(hr)) Fail(source, "DX11 texture SRV unsupported by device/format", DiagnosticCode::Unsupported, hr);
                UINT support = 0;
                lease.sampleableFloat2D = FloatTextureSampleFormat(view.Format) &&
                    SUCCEEDED(device->CheckFormatSupport(view.Format, &support)) &&
                    (support & D3D11_FORMAT_SUPPORT_TEXTURE2D) && (support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE);
                // A non-sampleable resource can still serve an existing exact
                // integer/load consumer. Only the new Outline path requires
                // this proof; no global resource/default semantics change.
                const auto mip = input.mips.front();
                if (!identity.CreateTexture2D(object, generation, input.texture,
                    {input.bytes.data() + mip.offset, mip.slicePitch, mip.rowPitch}, policy))
                    Fail(source, "Unsupported texture hash policy/descriptor/CPU layout");
                lease.binding = {object, object, generation, 0, 0, static_cast<std::uint32_t>(input.viewFormat), 0};
            }
            lease.identity = identity.Snapshot();
            // XXMI custom resources bypass HackerDevice creation registration.
            // Keep the computed CPU/descriptor creation fingerprint for bounds
            // and offline index windows, but NEVER turn it into game triggers.
            lease.identity.origin = ResourceOrigin::Custom;
            lease.identity.upstreamHash = 0;
            lease.identity.hashKnown = false;
        }
        // All immutable objects exist before startup aliases are materialized.
        // Copy the real lease/COM references and canonical source identity;
        // never allocate another texture or mint an alias-specific object ID.
        // Get(), Initialize() and Session's owning alias journal then start
        // from the same binding. Nothing is published on any earlier failure.
        for (const auto& initial : files->Commands().InitialResources())
        {
            if (initial.destination >= set->leases_.size() ||
                files->Resources()[initial.destination].kind != ResourceKind::Alias ||
                (initial.resource != InvalidId && (initial.resource >= set->leases_.size() ||
                 files->Resources()[initial.resource].kind == ResourceKind::Alias ||
                 IsBufferCopyDestination(files->Resources()[initial.resource].kind) ||
                 files->Resources()[initial.resource].kind == ResourceKind::PositionsBuffer ||
                 files->Resources()[initial.resource].kind == ResourceKind::WritableTypedBuffer ||
                 files->Resources()[initial.resource].kind == ResourceKind::WritableRawBuffer)))
                Fail(initial.source, "Invalid immutable startup resource binding", DiagnosticCode::InvalidSyntax);
            auto& destination = set->leases_[initial.destination];
            if (initial.resource != InvalidId) destination = set->leases_[initial.resource];
            else { destination = {}; destination.identity = ResourceIdentity::KnownNull(); }
        }
        return set;
    }
};
namespace
{
bool SameApmiDevice(ID3D11Device* expected, ID3D11DeviceChild* child) noexcept
{
    if (!expected || !child) return false;
    Microsoft::WRL::ComPtr<ID3D11Device> actual;
    child->GetDevice(actual.GetAddressOf());
    return actual.Get() == expected;
}
}

Dx11ApmiCopySource Dx11ApmiCopySource::Raw(ID3D11Device* device, ID3D11ShaderResourceView* source) noexcept
{
    return RawWindow(device, source, std::nullopt);
}

Dx11ApmiCopySource Dx11ApmiCopySource::Pose(ID3D11Device* device, ID3D11ShaderResourceView* source, UINT capturedBackingBytes) noexcept
{
    return RawWindow(device, source, capturedBackingBytes);
}

Dx11ApmiCopySource Dx11ApmiCopySource::RawWindow(ID3D11Device* device, ID3D11ShaderResourceView* source, std::optional<UINT> poseBackingBytes) noexcept
{
    if (!SameApmiDevice(device, source)) return {};
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    source->GetResource(resource.GetAddressOf());
    Dx11ApmiCopySource window;
    if (!resource || FAILED(resource.As(&window.buffer_))) return {};
    D3D11_BUFFER_DESC buffer{};
    window.buffer_->GetDesc(&buffer);
    if (!(buffer.BindFlags & D3D11_BIND_SHADER_RESOURCE) || buffer.CPUAccessFlags ||
        (buffer.MiscFlags & ~(D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_BUFFER_STRUCTURED)) ||
        (buffer.Usage != D3D11_USAGE_DEFAULT && buffer.Usage != D3D11_USAGE_IMMUTABLE)) return {};
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    source->GetDesc(&view);
    UINT first = 0, count = 0, element = 0;
    if (view.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX && view.Format == DXGI_FORMAT_R32_TYPELESS &&
        view.BufferEx.Flags == D3D11_BUFFEREX_SRV_FLAG_RAW && (buffer.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS) && !buffer.StructureByteStride)
    {
        first = view.BufferEx.FirstElement; count = view.BufferEx.NumElements; element = 4;
    }
    else if (view.ViewDimension == D3D11_SRV_DIMENSION_BUFFER)
    {
        first = view.Buffer.FirstElement; count = view.Buffer.NumElements;
        if (view.Format == DXGI_FORMAT_UNKNOWN && (buffer.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED))
            element = buffer.StructureByteStride;
        else if (!buffer.StructureByteStride) element = FormatElementBytes(view.Format);
    }
    const auto begin = std::uint64_t(first) * element, bytes = std::uint64_t(count) * element;
    if (!bytes || bytes > ApmiCopyByteLimit || begin % 4 || bytes % 4 ||
        begin >= buffer.ByteWidth || bytes > buffer.ByteWidth - begin) return {};
    window.firstByte_ = static_cast<UINT>(begin);
    window.bytes_ = static_cast<UINT>(bytes);
    if (poseBackingBytes && view.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX)
    {
        if (*poseBackingBytes != buffer.ByteWidth) return {};
        const UINT suffix = buffer.ByteWidth - window.firstByte_;
        if (suffix % 4 || suffix > ApmiCopyByteLimit) return {};
        window.bytes_ = suffix;
    }
    window.destination_ = ResourceKind::RawCopyBuffer;
    return window;
}

Dx11ApmiCopySource Dx11ApmiCopySource::Vertex(ID3D11Device* device, ID3D11Buffer* source,
                                             ID3D11UnorderedAccessView* output, UINT producedBytes) noexcept
{
    if (!SameApmiDevice(device, source) || !producedBytes || producedBytes > ApmiCopyByteLimit || producedBytes % ApmiVertexStride) return {};
    D3D11_BUFFER_DESC buffer{};
    source->GetDesc(&buffer);
    if (buffer.ByteWidth != producedBytes || buffer.Usage != D3D11_USAGE_DEFAULT || buffer.MiscFlags || buffer.StructureByteStride || buffer.CPUAccessFlags)
        return {};
    if (output)
    {
        Microsoft::WRL::ComPtr<ID3D11Resource> resource;
        D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
        output->GetResource(resource.GetAddressOf());
        output->GetDesc(&view);
        if (resource.Get() != source || !(buffer.BindFlags & D3D11_BIND_UNORDERED_ACCESS) || view.ViewDimension != D3D11_UAV_DIMENSION_BUFFER ||
            view.Format != DXGI_FORMAT_R32_FLOAT || view.Buffer.Flags || view.Buffer.FirstElement || view.Buffer.NumElements != producedBytes / 4)
            return {};
    }
    else if (buffer.BindFlags != D3D11_BIND_VERTEX_BUFFER) return {};
    Dx11ApmiCopySource window;
    window.buffer_ = source;
    window.bytes_ = producedBytes;
    window.destination_ = ResourceKind::VertexCopyBuffer;
    return window;
}

bool Dx11ApmiCopySource::Allocate(ID3D11Device* device, Dx11ApmiCopyTarget& destination, ApmiCopyCreateCalls* calls) const noexcept
{
    destination = {};
    if (!*this || !SameApmiDevice(device, buffer_.Get())) return false;
    const bool raw = destination_ == ResourceKind::RawCopyBuffer;
    const D3D11_BUFFER_DESC description{bytes_, D3D11_USAGE_DEFAULT, UINT(raw ? D3D11_BIND_SHADER_RESOURCE : D3D11_BIND_VERTEX_BUFFER), 0,
        raw ? D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS : 0u, 0};
    Dx11ApmiCopyTarget target;
    if (calls) ++calls->buffers;
    if (FAILED(device->CreateBuffer(&description, nullptr, target.buffer.GetAddressOf())) || !target.buffer) return false;
    if (raw)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R32_TYPELESS;
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        view.BufferEx.NumElements = bytes_ / 4;
        view.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        if (calls) ++calls->srvs;
        if (FAILED(device->CreateShaderResourceView(target.buffer.Get(), &view, target.srv.GetAddressOf())) || !target.srv) return false;
    }
    destination = std::move(target);
    return true;
}

void Dx11ApmiCopySource::Submit(ID3D11DeviceContext* context, const Dx11ApmiCopyTarget& destination) const noexcept
{
    const D3D11_BOX window{firstByte_, 0, 0, firstByte_ + bytes_, 1, 1};
    context->CopySubresourceRegion(destination.buffer.Get(), 0, 0, 0, 0, buffer_.Get(), 0, &window);
}

Dx11PreloadResult CreateDx11Resources(std::shared_ptr<const ResourceFiles> files, ID3D11Device* device,
    std::uint64_t generation, std::uint64_t firstLease, HashPolicy policy)
{
    try { return {Dx11ResourceLoader::Create(std::move(files), device, generation, firstLease, policy), {}, S_OK}; }
    catch (const ResourceFailure& e) { return {nullptr, {e.diagnostic}, e.hr}; }
    catch (const std::exception& e) { return {nullptr, {{DiagnosticCode::Io, {}, e.what()}}, E_FAIL}; }
}
bool Dx11StaticResources::Get(Id id, Dx11LeaseView& out) const noexcept
{
    out = {};
    if (id >= leases_.size()) return false;
    const auto& l = leases_[id];
    out = {l.resource.Get(), l.buffer.Get(), l.srv.Get(), l.binding, l.identity, l.sampleableFloat2D, l.uav.Get()};
    return true;
}
bool Dx11StaticResources::Resolve(Binding binding, Dx11LeaseView& out) const noexcept
{
    out = {};
    if (!binding.object) { out.identity = ResourceIdentity::KnownNull(); return !binding.view; }
    if (binding.generation != deviceGeneration_ || binding.object < firstLease_ || binding.object - firstLease_ >= leases_.size()) return false;
    const auto& lease = leases_[static_cast<std::size_t>(binding.object - firstLease_)];
    if (binding.object != lease.binding.object || binding.view != lease.binding.view ||
        binding.byteSize != lease.binding.byteSize || binding.format != lease.binding.format || binding.stride != lease.binding.stride ||
        (lease.buffer.Get() ? binding.offset > binding.byteSize : binding.offset != 0)) return false;
    out = {lease.resource.Get(), lease.buffer.Get(), lease.srv.Get(), binding, lease.identity, lease.sampleableFloat2D, lease.uav.Get()};
    return true;
}
bool Dx11StaticResources::Indices(const Dx11LeaseView& view, DXGI_FORMAT format, std::uint32_t offset,
    std::uint32_t first, std::uint32_t count, IndexWindow& out) const noexcept
{
    out = {};
    Dx11LeaseView owner;
    if (!view.buffer || view.identity.origin != ResourceOrigin::Custom || !view.identity.contentKnown || !count ||
        !Resolve(view.binding, owner) || owner.buffer != view.buffer || owner.resource != view.resource ||
        owner.identity.contentGeneration != view.identity.contentGeneration || !owner.identity.contentKnown) return false;
    const auto& file = files_->Resources()[static_cast<std::size_t>(view.binding.object - firstLease_)];
    if (file.indexTree.empty() || file.viewFormat != format || offset % file.stride) return false;
    const auto begin = static_cast<std::size_t>(offset / file.stride) + first;
    mi::indices::Bounds result;
    if (!mi::indices::Query(file.indexTree, file.bytes, file.stride, begin, count, result)) return false;
    out = {true, view.binding.object, owner.identity.contentGeneration, offset, first, count, result[0], result[1], format};
    return true;
}
bool Dx11StaticResources::Initialize(CommandState& state) const noexcept
{
    // State must be freshly created for this exact plan and have no pending
    // batch. The explicit plan identity check prevents partial initialization.
    if (state.PlanOwner().get() != files_->PlanOwner().get() || !state.CanInitialize()) return false;
    for (Id id = 0; id < leases_.size(); ++id)
        if (!state.InitializeResource(id, leases_[id].binding)) return false;
    return true;
}
} // namespace gimi
