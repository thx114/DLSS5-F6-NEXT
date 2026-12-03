#include "GimiDrawCache.h"
#include "GimiDx11Plan.h"
#include "GimiIndexContent.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace gimi
{
namespace
{
bool SameSemantic(std::string_view expected, const char* actual) noexcept
{
    if (!actual) return false;
    for (const auto c : expected)
    {
        auto a = *actual++;
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
        if (a != c) return false;
    }
    return !*actual;
}
bool KnownBuffer(const ResourceIdentity& r, Binding b, std::uint64_t device, bool index = false) noexcept
{
    constexpr UINT writes = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL;
    constexpr UINT shared = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    return r.knowledge == Knowledge::Known && r.kind == IdentityKind::Buffer && (r.contentKnown || r.gpuOrdered) && r.hashKnown &&
        r.object && r.object == b.object && r.deviceGeneration == device && b.generation == device &&
        r.buffer.ByteWidth == b.byteSize && !(r.buffer.MiscFlags & shared) &&
        (!(r.buffer.BindFlags & (r.gpuOrdered ? (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL) : writes)) ||
         (index && !b.view && !b.stride && HasObservedIndexContent(r, b.format)));
}
struct CacheKey
{
    // Only numeric lease IDs/generations/arguments, never content hashing.
    std::array<std::uint64_t, 176> words{};
    std::uint32_t count = 0;
    void Add(std::uint64_t v) noexcept { words[count++] = v; }
    bool operator==(const CacheKey& b) const noexcept
    {
        return count == b.count && std::equal(words.begin(), words.begin() + count, b.words.begin());
    }
};
std::uint64_t Pair(std::uint32_t a, std::uint32_t b) noexcept { return a | (std::uint64_t(b) << 32); }
void AddBinding(CacheKey& k, Binding b) noexcept
{
    k.Add(b.object); k.Add(b.view); k.Add(b.generation);
    k.Add(Pair(b.stride, b.offset)); k.Add(Pair(b.format, b.byteSize));
}
void AddIdentity(CacheKey& k, const ResourceIdentity& r) noexcept
{
    k.Add(r.object); k.Add(r.deviceGeneration); k.Add(r.contentGeneration); k.Add(r.descriptorGeneration);
    k.Add(std::uint64_t(r.upstreamHash) | (std::uint64_t(r.knowledge) << 32) | (std::uint64_t(r.kind) << 40) |
        (std::uint64_t(r.hashKnown) << 48) | (std::uint64_t(r.contentKnown) << 49) | (std::uint64_t(r.origin) << 50) |
        (std::uint64_t(r.gpuOrdered) << 53) | (std::uint64_t(r.creationHashKnown) << 54) |
        (std::uint64_t(r.stableTextureCreationHash) << 55));
    k.Add(r.buffer.ByteWidth);
}
void AddShader(CacheKey& k, ShaderIdentity s) noexcept
{
    k.Add(std::uint64_t(s.knowledge)); k.Add(s.hash); k.Add(s.object); k.Add(s.generation);
}
void KeyOf(CacheKey& k, const IndexedDrawSnapshot& d, const MatchSubject& s, std::uint32_t vertexSlots) noexcept
{
    k.count = 0; // reuse allocated scratch; no full fixed-array clear per draw
    k.Add(d.epochs.plan); k.Add(d.epochs.consumer); k.Add(d.epochs.device); k.Add(d.epochs.context); k.Add(d.epochs.bindings);
    k.Add(std::uint64_t(d.immediate) | (std::uint64_t(d.drawIndexed) << 1) | (std::uint64_t(d.internal) << 2) |
        (std::uint64_t(d.draw.drawIndexed) << 3) | (std::uint64_t(d.draw.instanced) << 4) |
        (std::uint64_t(d.draw.physicalCall) << 5));
    k.Add(Pair(d.draw.firstIndex, d.draw.indexCount)); k.Add(Pair(static_cast<std::uint32_t>(d.draw.baseVertex), d.draw.instanceCount));
    k.Add(Pair(d.draw.firstInstance, d.draw.vertexCount)); k.Add(d.draw.firstVertex);
    k.Add(d.layout.object); k.Add(d.layout.contract); k.Add(d.layout.deviceGeneration); k.Add(std::uint64_t(d.layout.knowledge));
    k.Add(d.topology); AddShader(k, d.vertexShader); AddShader(k, d.pixelShader);
    AddBinding(k, d.indexBinding); AddIdentity(k, d.indexIdentity);
    const auto& w = d.indices;
    k.Add(w.known); k.Add(w.object); k.Add(w.contentGeneration); k.Add(Pair(w.offset, w.first));
    k.Add(Pair(w.count, w.minimum)); k.Add(Pair(w.maximum, w.format));
    for (unsigned slot = 0; slot < GimiVertexSlots; ++slot)
        if (vertexSlots & (1u << slot)) { AddBinding(k, d.vertices[slot]); AddIdentity(k, d.vertexIdentities[slot]); }
    k.Add(Pair(static_cast<std::uint32_t>(s.target.kind), s.target.index));
    AddBinding(k, s.binding); AddIdentity(k, s.resource); AddShader(k, s.shader);
    // Candidate readiness can change at Present without a content write.
    const auto* prepared = s.descriptors;
    k.Add(prepared ? prepared->planGeneration : 0);
    k.Add(prepared ? prepared->object : 0); k.Add(prepared ? prepared->deviceGeneration : 0);
    k.Add(prepared ? prepared->descriptorGeneration : 0);
    k.Add(prepared ? (std::uint64_t(prepared->count) | (std::uint64_t(prepared->ready) << 32) |
        (std::uint64_t(prepared->overflow) << 33)) : 0);
    if (prepared)
    {
        const auto& o = prepared->output;
        k.Add(o.view); k.Add(o.generation); k.Add(Pair(o.dimension, o.mip)); k.Add(Pair(o.firstSlice, o.sliceCount));
        k.Add(Pair(o.firstSubresource, o.flags)); k.Add(Pair(o.format, o.depth));
    }
    // Maximum 163 words including query mode with all eight slots, under capacity.
}
constexpr DrawMatches Disabled{MatchStatus::Disabled};
} // namespace
ShaderEntryResult LinkShaderEntry(const Plan& plan, ShaderIdentity original, ShaderModel model, Target stage,
                                 const ShaderGroupMatches* preparedPatterns)
{
    ShaderEntryResult result;
    auto& link = result.link;
    link.original = original; link.model = model; link.stage = stage;
    const auto source = plan.Entries().empty() ? SourceLocation{} : plan.Programs()[plan.Entries().front()].source;
    const auto fail = [&](const SourceLocation& at, const char* message) {
        result.diagnostics.push_back({DiagnosticCode::Unsupported, at, message});
    };
    const bool vertex = stage.kind == TargetKind::VertexShader;
    if ((!vertex && stage.kind != TargetKind::PixelShader) || stage.index)
    { fail(source, "Automatic shader entry supports only exact VS/PS stages"); return result; }
    if (original.knowledge == Knowledge::Null && !original.hash && !original.object && !original.generation && !vertex)
    { link.filterIndex = -0.0f; link.valid = true; return result; }
    const bool vertexModel = model >= ShaderModel::VS40 && model <= ShaderModel::VS51;
    const bool pixelModel = model >= ShaderModel::PS40 && model <= ShaderModel::PS51;
    if (original.knowledge != Knowledge::Known || !original.object || !original.generation ||
        (vertex ? !vertexModel : !pixelModel))
    { fail(source, "Unknown original shader identity/reflected model; no automatic entry inferred"); return result; }
    const auto append = [&](Id program, const SourceLocation& at) {
        if (program >= plan.Programs().size() || link.count >= link.programs.size() ||
            link.count >= plan.Limits().matchesPerCheck)
        { fail(at, "Automatic shader entry exceeds bounded program capacity"); return false; }
        // No resource is being checked at a shader root; this is established
        // only by the interpreter's actual Check and restored on its return.
        link.programs[link.count++] = {program, {}};
        return true;
    };
    const auto overrides = plan.Candidates(original.hash, true);
    for (std::size_t i = 0; i < overrides.second; ++i)
        if (!append(overrides.first[i].program, overrides.first[i].source)) return result;
    bool explicitFilter = false;
    if (overrides.second)
    {
        // Each section's default is part of the shader filter merge.
        const auto& last = overrides.first[overrides.second - 1];
        explicitFilter = last.hasFilterIndex;
        link.filterIndex = ShaderOverrideFilter(overrides.first, overrides.second);
    }
    for (const auto& group : plan.ShaderRegexGroups())
        if (std::find(group.models.begin(), group.models.end(), model) != group.models.end())
        {
            if (group.RequiresBytecode())
            {
                if (!preparedPatterns || preparedPatterns->count > GimiCachedMatches ||
                    (preparedPatterns->count && !preparedPatterns->programs))
                { fail(group.source, "Pattern groups require authentic prepared bytecode matches"); return result; }
                bool matched = false;
                for (std::uint32_t i = 0; i < preparedPatterns->count; ++i) matched |= preparedPatterns->programs[i] == group.program;
                if (!matched) continue;
            }
            const auto& program = plan.Programs()[group.program];
            if (program.commands[0].empty() && program.commands[1].empty() && !group.hasFilterIndex && !group.cameraFade) continue;
            if (!append(group.program, group.source)) return result;
            if (group.cameraFade) continue;
            if (!explicitFilter && group.hasFilterIndex) { link.filterIndex = group.filterIndex; explicitFilter = true; }
            else if (!explicitFilter) link.filterIndex = 1.0f;
        }
    link.valid = true;
    return result;
}

struct LayoutCompiler
{
    static LayoutResult Compile(LayoutRequest request)
    {
        const auto bad = [&](const char* message) -> LayoutResult {
            return {nullptr, {{DiagnosticCode::Unsupported, request.source, message}}};
        };
        if (!request.contract || request.elements.empty() || request.elements.size() > D3D11_IA_VERTEX_INPUT_STRUCTURE_ELEMENT_COUNT)
            return bad("Exact nonempty bounded layout and unique contract ID required");
        auto contract = std::make_shared<LayoutContract>();
        const auto color = request.inheritedColor;
        const bool inherit = color.source != ApmiColorSource::None;
        if ((color.source != ApmiColorSource::Bound && color.offset) ||
            (inherit && ((color.source != ApmiColorSource::Bound && color.source != ApmiColorSource::Null) ||
                request.strides[ApmiColorSlot] || !request.apmiReplacementSlots)))
            return bad("Unsupported inherited IA color binding");
        if (request.apmiReplacementSlots & ~ApmiReplacementVertexSlots)
            return bad("Unsupported APMI replacement vertex slot");
        for (std::size_t index = 0; index < request.elements.size(); ++index)
        {
            auto& element = request.elements[index];
            if (element.semantic.empty() || element.semantic.size() > 64 || element.semantic.find('\0') != std::string::npos ||
                element.slot >= GimiVertexSlots || element.offset == D3D11_APPEND_ALIGNED_ELEMENT)
                return bad("Unsupported layout semantic/slot/APPEND offset");
            element.semantic = LowerAscii(element.semantic);
            const auto bytes = FormatElementBytes(element.format);
            const auto replacementOnly = (request.replacementOnlySlots & (1u << element.slot)) != 0;
            const auto stride = request.strides[element.slot];
            const auto end = std::uint64_t(element.offset) + bytes;
            if (!bytes || end > D3D11_REQ_MULTI_ELEMENT_STRUCTURE_SIZE_IN_BYTES)
                return bad("Unsupported layout format or element exceeds the IA structure limit");
            if (!(request.readElements & (1u << index))) continue;
            const bool nativeColor = inherit && element.slot == ApmiColorSlot;
            if (nativeColor && (element.semantic != "color" || element.semanticIndex || element.offset != 4 ||
                element.format != DXGI_FORMAT_R8G8B8A8_UNORM || contract->ends_[ApmiColorSlot]))
                return bad("Unsupported inherited IA color element");
            const bool deferred = (request.apmiReplacementSlots & (1u << element.slot)) && end > stride;
            if (deferred) contract->deferredSlots_ |= 1u << element.slot;
            if (replacementOnly ? stride != 0 : end > stride && !deferred && !nativeColor)
            {
                const auto reason = "IA element " + element.semantic + std::to_string(element.semanticIndex) + " slot=" +
                    std::to_string(element.slot) + " offset=" + std::to_string(element.offset) + " format=" +
                    std::to_string(element.format) + " end=" + std::to_string(end) + " stride=" +
                    std::to_string(stride) + " replacementOnly=" + std::to_string(replacementOnly);
                return bad(reason.c_str());
            }
            contract->ends_[element.slot] = (std::max)(contract->ends_[element.slot], element.offset + bytes);
            contract->slots_ |= 1u << element.slot;
        }
        if (!contract->slots_ || ((request.replacementOnlySlots | request.apmiReplacementSlots) & ~contract->slots_))
            return bad("Missing read element for vertex layout or replacement-only slot");
        if (inherit && (!(contract->slots_ & (1u << ApmiColorSlot)) || (request.replacementOnlySlots & (1u << ApmiColorSlot))))
            return bad("Missing or conflicting inherited IA color element");
        contract->request_ = std::move(request);
        return {std::move(contract), {}};
    }
};
LayoutResult CompileLayout(LayoutRequest request)
{
    try { return LayoutCompiler::Compile(std::move(request)); }
    catch (const std::exception& e) { return {nullptr, {{DiagnosticCode::Io, {}, e.what()}}}; }
}
QualifiedLayout LayoutContract::Qualify(std::uint64_t lease, std::uint64_t device,
    const D3D11_INPUT_ELEMENT_DESC* elements, std::uint32_t count, ShaderIdentity shader) const noexcept
{
    if (!lease || !device || !elements || count != request_.elements.size() ||
        shader.knowledge != Knowledge::Known || !shader.object || !shader.generation || shader.hash != request_.vertexShaderHash) return {};
    for (unsigned i = 0; i < count; ++i)
    {
        const auto& a = elements[i]; const auto& b = request_.elements[i];
        if (!SameSemantic(b.semantic, a.SemanticName) || a.SemanticIndex != b.semanticIndex || a.InputSlot != b.slot ||
            a.AlignedByteOffset != b.offset || a.Format != b.format ||
            a.InputSlotClass != D3D11_INPUT_PER_VERTEX_DATA || a.InstanceDataStepRate) return {};
    }
    return {Knowledge::Known, lease, request_.contract, device};
}
bool CompileIndexWindow(const ResourceIdentity& index, CpuImage cpu, DXGI_FORMAT format,
    std::uint32_t offset, std::uint32_t first, std::uint32_t count, IndexWindow& out) noexcept
{
    out = {};
    if (index.knowledge != Knowledge::Known || index.kind != IdentityKind::Buffer || !index.contentKnown ||
        (!index.hashKnown && index.origin != ResourceOrigin::Custom) || !index.object || !cpu.data || cpu.bytes < index.buffer.ByteWidth || !count ||
        (format != DXGI_FORMAT_R16_UINT && format != DXGI_FORMAT_R32_UINT)) return false;
    const auto element = FormatElementBytes(format);
    const auto begin = std::uint64_t(offset) + std::uint64_t(first) * element;
    const auto end = begin + std::uint64_t(count) * element;
    if (offset % element || end > index.buffer.ByteWidth || ResourceCrc32c(0, cpu.data, index.buffer.ByteWidth) != index.dataHash) return false;
    auto minimum = UINT32_MAX, maximum = 0u;
    const auto* bytes = static_cast<const std::uint8_t*>(cpu.data) + static_cast<std::size_t>(begin);
    for (std::uint32_t n = 0; n < count; ++n)
    {
        std::uint32_t value;
        if (element == 2) { std::uint16_t v; std::memcpy(&v, bytes, 2); value = v; }
        else std::memcpy(&value, bytes, 4);
        minimum = (std::min)(minimum, value); maximum = (std::max)(maximum, value);
        bytes += element;
    }
    out = {true, index.object, index.contentGeneration, offset, first, count, minimum, maximum, format};
    return true;
}
namespace
{
constexpr std::array BufferUsages{D3D11_USAGE_DEFAULT, D3D11_USAGE_IMMUTABLE, D3D11_USAGE_DYNAMIC, D3D11_USAGE_STAGING};
}
BufferDescriptorTable::BufferDescriptorTable(const Plan& plan) noexcept
{
    const auto candidates = plan.BufferDescriptorCandidates();
    active_ = candidates.second != 0;
    for (std::size_t usage = 0; usage < BufferUsages.size(); ++usage)
    {
        D3D11_BUFFER_DESC descriptor{};
        descriptor.BindFlags = D3D11_BIND_INDEX_BUFFER;
        descriptor.Usage = BufferUsages[usage];
        auto& out = byUsage_[usage];
        for (std::size_t i = 0; i < candidates.second; ++i)
        {
            const auto& rule = candidates.first[i];
            if (!MatchesDx11Descriptor(rule, descriptor)) continue;
            if (out.count >= out.programs.size() || out.count >= plan.Limits().matchesPerCheck)
            { out.count = 0; out.overflow = true; break; }
            out.programs[out.count++] = rule.program;
        }
    }
}
const DescriptorPrograms* BufferDescriptorTable::Find(const ResourceIdentity& resource) const noexcept
{
    if (resource.knowledge != Knowledge::Known || resource.kind != IdentityKind::Buffer ||
        resource.origin != ResourceOrigin::Game || !resource.object || !resource.deviceGeneration ||
        !resource.descriptorGeneration) return nullptr;
    // All bind bits are significant. SRV/VB buffers are known nonmatches.
    if (resource.buffer.BindFlags != D3D11_BIND_INDEX_BUFFER) return &empty_;
    const auto usage = std::find(BufferUsages.begin(), BufferUsages.end(), resource.buffer.Usage);
    return usage == BufferUsages.end() ? &empty_ : &byUsage_[usage - BufferUsages.begin()];
}
DescriptorMatches PrepareTextureDescriptorMatches(const Plan& plan, std::uint64_t generation,
    const ResourceIdentity& resource, OutputViewMetadata output) noexcept
{
    DescriptorMatches out;
    if (!generation || resource.knowledge != Knowledge::Known || resource.kind != IdentityKind::Texture2D ||
        resource.origin != ResourceOrigin::Game || !resource.object || !resource.deviceGeneration ||
        !resource.descriptorGeneration || !output.view || !output.generation || !output.sliceCount) return out;
    out.planGeneration = generation; out.object = resource.object;
    out.deviceGeneration = resource.deviceGeneration; out.descriptorGeneration = resource.descriptorGeneration;
    out.output = output;
    const auto candidates = plan.TextureDescriptorCandidates();
    for (std::size_t i = 0; i < candidates.second; ++i)
    {
        const auto& rule = candidates.first[i];
        // Whole resource descriptor, including ALL bind bits; NOT RTV/DSV Format.
        if (!MatchesDx11Descriptor(rule, resource.texture)) continue;
        if (out.count >= out.programs.size() || out.count >= plan.Limits().matchesPerCheck)
        { out.count = 0; out.overflow = true; out.ready = true; return out; }
        out.programs[out.count++] = rule.program;
    }
    out.ready = true; return out;
}
struct DrawCache::Storage
{
    struct Entry { bool valid = false; CacheKey key; DrawMatches result; };
    std::shared_ptr<const Plan> plan;
    std::shared_ptr<const LayoutContract> layout;
    D3D11_PRIMITIVE_TOPOLOGY topology;
    std::uint64_t generation;
    BufferDescriptorTable bufferDescriptors;
    bool textureDescriptorRules = false;
    std::vector<Entry> entries;
    CacheKey scratch;

    explicit Storage(const BufferDescriptorTable& descriptors) : bufferDescriptors(descriptors) {}

    MatchStatus Qualify(const IndexedDrawSnapshot& d, bool requireNativeVertices = true) const noexcept
    {
        if (!d.immediate || d.drawIndexed != d.draw.drawIndexed || d.internal || (!d.draw.instanced && (d.draw.instanceCount != 1 || d.draw.firstInstance)) ||
            (d.draw.instanced && !d.drawIndexed &&
                (!SingleInstancedStreamDraw(d.draw) || d.topology != D3D11_PRIMITIVE_TOPOLOGY_POINTLIST)) ||
            d.topology != topology) return MatchStatus::Unsupported;
        if (d.epochs.plan != generation || !d.epochs.consumer || !d.epochs.device || !d.epochs.context ||
            d.layout.knowledge != Knowledge::Known || !d.layout.object || d.layout.contract != layout->IdValue() ||
            d.layout.deviceGeneration != d.epochs.device || d.vertexShader.knowledge != Knowledge::Known ||
            !d.vertexShader.object || !d.vertexShader.generation || d.vertexShader.hash != layout->VertexShaderHash()) return MatchStatus::Unknown;
        std::uint64_t last = 0;
        if (d.drawIndexed)
        {
            if (!KnownBuffer(d.indexIdentity, d.indexBinding, d.epochs.device, true)) return MatchStatus::Unknown;
            const auto& w = d.indices;
            if (!w.known || w.object != d.indexBinding.object || w.contentGeneration != d.indexIdentity.contentGeneration ||
                w.first != d.draw.firstIndex || w.count != d.draw.indexCount || w.offset != d.indexBinding.offset ||
                std::uint32_t(w.format) != d.indexBinding.format) return MatchStatus::Unknown;
            const auto element = FormatElementBytes(w.format);
            if (!d.draw.indexCount || (w.format != DXGI_FORMAT_R16_UINT && w.format != DXGI_FORMAT_R32_UINT) ||
                d.indexBinding.offset % element || std::uint64_t(d.indexBinding.offset) +
                (std::uint64_t(d.draw.firstIndex) + d.draw.indexCount) * element > d.indexBinding.byteSize)
                return MatchStatus::Unsupported;
            const auto first = std::int64_t(w.minimum) + d.draw.baseVertex;
            const auto maximum = std::int64_t(w.maximum) + d.draw.baseVertex;
            if (first < 0 || maximum < first || maximum > UINT32_MAX) return MatchStatus::Unsupported;
            last = static_cast<std::uint64_t>(maximum);
        }
        else
        {
            if (!d.draw.vertexCount) return MatchStatus::Unsupported;
            last = std::uint64_t(d.draw.firstVertex) + d.draw.vertexCount - 1;
            if (last > UINT32_MAX) return MatchStatus::Unsupported;
        }
        if (!requireNativeVertices) return MatchStatus::Matched;
        if (layout->DeferredSlots() || layout->InheritedColor().source != ApmiColorSource::None) return MatchStatus::Unsupported;
        for (unsigned slot = 0; slot < GimiVertexSlots; ++slot)
            if (layout->Slots() & (1u << slot))
            {
                const auto& b = d.vertices[slot];
                if (!KnownBuffer(d.vertexIdentities[slot], b, d.epochs.device)) return MatchStatus::Unknown;
                if (!b.stride || b.stride != layout->Strides()[slot] || std::uint64_t(b.offset) + std::uint64_t(last) * b.stride + layout->Ends()[slot] > b.byteSize)
                    return MatchStatus::Unsupported;
            }
        return MatchStatus::Matched;
    }
    DrawMatches Match(const IndexedDrawSnapshot& draw, const MatchSubject& subject, Query query) const noexcept
    {
        DrawMatches result;
        const bool metadataQuery = query != Query::Raster;
        const bool apmiIndexCheck = query == Query::ApmiIndexCheck;
        const bool textureCheck = query == Query::Check || query == Query::PackageCheck || apmiIndexCheck;
        // Metadata queries are not raster eligibility. The executor still
        // authenticates the current pipeline/getter and preflights every draw.
        // The public Lookup used by root selection retains full qualification.
        if (!metadataQuery)
        {
            result.status = Qualify(draw);
            if (result.status != MatchStatus::Matched) return result;
        }
        else if (!draw.immediate || draw.internal || draw.drawIndexed != draw.draw.drawIndexed ||
            draw.epochs.plan != generation || !draw.epochs.consumer || !draw.epochs.device || !draw.epochs.context)
            return result;
        const bool shader = subject.target.kind == TargetKind::VertexShader || subject.target.kind == TargetKind::PixelShader;
        std::uint64_t hash = 0;
        bool queryHash = true;
        const DescriptorPrograms* descriptors = nullptr;
        if (shader)
        {
            if (subject.shader.knowledge == Knowledge::Null && !subject.binding.object && !subject.binding.view)
            {
                result.status = MatchStatus::NoMatch; result.filterKnown = true; result.filterIndex = -0.0f; return result;
            }
            if (subject.shader.knowledge != Knowledge::Known || !subject.shader.object ||
                subject.shader.object != subject.binding.object || subject.shader.generation != subject.binding.generation)
            { result.status = MatchStatus::Unknown; return result; }
            hash = subject.shader.hash;
        }
        else
        {
            if (subject.resource.knowledge == Knowledge::Null && !subject.binding.object && !subject.binding.view)
            {
                result.status = MatchStatus::NoMatch; result.filterKnown = true; result.filterIndex = -0.0f; return result;
            }
            const auto& r = subject.resource;
            if (r.knowledge == Knowledge::Known && r.origin == ResourceOrigin::Custom && r.object == subject.binding.object && r.object &&
                r.deviceGeneration == draw.epochs.device && subject.binding.generation == draw.epochs.device)
            {
                // Known bound custom MOD object, matching real XXMI's empty
                // candidates, not Unknown and not a fake hash=0 candidate.
                result.status = MatchStatus::NoMatch; result.filterKnown = true; result.filterIndex = 0.0f; return result;
            }
            if (r.knowledge != Knowledge::Known || r.origin != ResourceOrigin::Game || r.kind == IdentityKind::Unknown ||
                r.object != subject.binding.object || !r.object || !r.descriptorGeneration ||
                r.deviceGeneration != draw.epochs.device || subject.binding.generation != draw.epochs.device)
            { result.status = MatchStatus::Unknown; return result; }
            // Reading a texture's filter can use its observed creation identity
            // even when sample/rebind permission was revoked by a write.
            const bool sampledTexture = r.kind == IdentityKind::Texture2D &&
                (subject.target.kind == TargetKind::PixelTexture || subject.target.kind == TargetKind::VertexTexture);
            const bool textureFilter = query == Query::Filter && sampledTexture;
            // The package host keeps an initialized object's creation hash with
            // track_texture_updates=0. This authorizes lookup only.
            const bool creationMatch = query == Query::PackageCheck && sampledTexture && r.stableTextureCreationHash;
            const bool vertexFilter = query == Query::ApmiVertexFilter;
            if (vertexFilter && (r.kind != IdentityKind::Buffer || !r.creationHashKnown || subject.binding.view ||
                subject.binding.format || !(r.buffer.BindFlags & D3D11_BIND_VERTEX_BUFFER) ||
                subject.binding.byteSize != r.buffer.ByteWidth || subject.binding.offset > r.buffer.ByteWidth))
            { result.status = MatchStatus::Unknown; return result; }
            queryHash = vertexFilter || (r.hashKnown && (r.contentKnown || r.gpuOrdered ||
                (textureFilter && r.creationHashKnown) || creationMatch));
            if (!queryHash && (!metadataQuery || textureFilter)) { result.status = MatchStatus::Unknown; return result; }
            if (apmiIndexCheck && (!queryHash || r.contentGeneration != draw.indexIdentity.contentGeneration))
            { result.status = MatchStatus::Unknown; return result; }
            const bool output = subject.target.kind == TargetKind::RenderTarget || subject.target.kind == TargetKind::DepthTarget;
            if (output && textureDescriptorRules)
            {
                const auto* view = subject.descriptors;
                if (!view || !view->ready || view->planGeneration != generation ||
                    view->object != r.object || view->deviceGeneration != r.deviceGeneration ||
                    view->descriptorGeneration != r.descriptorGeneration ||
                    r.kind != IdentityKind::Texture2D || !subject.binding.view ||
                    view->output.view != subject.binding.view || !view->output.generation ||
                    view->output.format != static_cast<DXGI_FORMAT>(subject.binding.format) ||
                    view->output.depth != (subject.target.kind == TargetKind::DepthTarget))
                { result.status = MatchStatus::Unknown; return result; }
                descriptors = view;
            }
            else if (r.kind == IdentityKind::Buffer && bufferDescriptors.Active())
            {
                descriptors = bufferDescriptors.Find(r);
                if (!descriptors) { result.status = MatchStatus::Unknown; return result; }
            }
            if (descriptors && (descriptors->overflow || descriptors->count > GimiCachedMatches ||
                descriptors->count > plan->Limits().matchesPerCheck))
            { result.status = MatchStatus::Limit; return result; }
            constexpr UINT writes = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL;
            constexpr UINT shared = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
            const auto binds = r.kind == IdentityKind::Buffer ? r.buffer.BindFlags : r.texture.BindFlags;
            const auto misc = r.kind == IdentityKind::Buffer ? r.buffer.MiscFlags : r.texture.MiscFlags;
            const bool indexRead = subject.target.kind == TargetKind::IndexBuffer && !subject.binding.view &&
                !subject.binding.stride && HasObservedIndexContent(r, subject.binding.format);
            const auto refusedWrites = vertexFilter || r.gpuOrdered ? (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL) : writes;
            if (queryHash && !indexRead && ((binds & refusedWrites) || (misc & shared)))
            { result.status = MatchStatus::Unsupported; return result; }
            if (subject.target.kind == TargetKind::VertexBuffer || subject.target.kind == TargetKind::IndexBuffer)
            {
                if (r.kind != IdentityKind::Buffer || (subject.target.kind == TargetKind::VertexBuffer && subject.target.index >= 32) ||
                    (subject.target.kind == TargetKind::IndexBuffer && subject.target.index != 0))
                { result.status = MatchStatus::Unsupported; return result; }
            }
            else if (output)
            {
                if (r.kind != IdentityKind::Texture2D || !subject.binding.view ||
                    (subject.target.kind == TargetKind::RenderTarget ? subject.target.index >= 8 : subject.target.index != 0))
                { result.status = MatchStatus::Unsupported; return result; }
            }
            else if (((subject.target.kind == TargetKind::PixelTexture || subject.target.kind == TargetKind::VertexTexture) &&
                       ((!subject.binding.view && (!textureCheck || r.kind != IdentityKind::Texture2D)) ||
                        subject.target.index >= 128)) ||
                (subject.target.kind != TargetKind::PixelTexture && subject.target.kind != TargetKind::VertexTexture &&
                 subject.target.kind != TargetKind::Resource))
            { result.status = MatchStatus::Unsupported; return result; }
            hash = vertexFilter ? r.creationHash : r.upstreamHash;
        }
        if (queryHash && textureCheck)
        {
            result.status = Qualify(draw, !apmiIndexCheck);
            if (result.status != MatchStatus::Matched) return result;
        }
        const auto candidates = queryHash ? plan->Candidates(hash, shader) : std::pair<const OverrideSpec*, std::size_t>{nullptr, 0};
        const auto total = candidates.second + (descriptors ? descriptors->count : 0);
        if (total > plan->Limits().matchesPerCheck || total > GimiCachedMatches)
        { result.status = MatchStatus::Limit; return result; }
        result.filterKnown = true; result.filterIndex = 0.0f;
        bool hasFilter = false;
        const auto vertex = DrawMatchVertex(draw.draw);
        for (std::size_t i = 0; i < candidates.second; ++i)
        {
            const auto& match = candidates.first[i];
            if (!match.MatchesDraw(draw.drawIndexed, draw.draw.firstIndex, draw.draw.indexCount, vertex)) continue;
            result.programs[result.count++] = match.program;
            if (match.hasFilterIndex || shader) { result.filterIndex = match.filterIndex; hasFilter = match.hasFilterIndex; }
        }
        // Do not globally sort the concatenation: hash matches precede the
        // descriptor subset even when a descriptor has priority -9999.
        for (std::uint32_t i = 0; descriptors && i < descriptors->count; ++i)
        {
            const auto* match = plan->OverrideForProgram(descriptors->programs[i]);
            if (!match || match->shader || match->matchKind != (subject.resource.kind == IdentityKind::Buffer ?
                    OverrideMatchKind::BufferDescriptor : OverrideMatchKind::Texture2DDescriptor) ||
                (i && match <= plan->OverrideForProgram(descriptors->programs[i - 1])))
            { result = {}; return result; }
            if (!match->MatchesDraw(draw.drawIndexed, draw.draw.firstIndex, draw.draw.indexCount, vertex)) continue;
            result.programs[result.count++] = match->program;
            if (match->hasFilterIndex) { result.filterIndex = match->filterIndex; hasFilter = true; }
        }
        result.status = result.count ? MatchStatus::Matched : MatchStatus::NoMatch;
        if (result.count && !hasFilter) result.filterIndex = 1.0f; // real process_texture_filter fallback
        return result;
    }
};
DrawCache::DrawCache(std::shared_ptr<const Plan> plan, std::shared_ptr<const LayoutContract> layout,
    const BufferDescriptorTable& bufferDescriptors, D3D11_PRIMITIVE_TOPOLOGY topology,
    std::uint64_t generation, std::uint32_t slots)
    : state_(std::make_unique<Storage>(bufferDescriptors))
{
    if (!plan || !layout || !generation || !slots || slots > 4096 || (slots & (slots - 1)) ||
        (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && topology != D3D11_PRIMITIVE_TOPOLOGY_POINTLIST) ||
        plan->Limits().matchesPerCheck > GimiCachedMatches)
        throw std::invalid_argument("Invalid exact Draw/DrawIndexed cache request");
    state_->plan = std::move(plan); state_->layout = std::move(layout);
    state_->textureDescriptorRules = state_->plan->TextureDescriptorCandidates().second != 0;
    state_->topology = topology; state_->generation = generation; state_->entries.resize(slots);
}
DrawCache::~DrawCache() = default;
const DrawMatches& DrawCache::Lookup(bool enabled, const IndexedDrawSnapshot& draw, const MatchSubject& subject) noexcept
{
    return LookupQuery(enabled, draw, subject, Query::Raster);
}
const DrawMatches& DrawCache::LookupQuery(bool enabled, const IndexedDrawSnapshot& draw,
                                        const MatchSubject& subject, Query query) noexcept
{
    if (!enabled) return Disabled;
    auto& s = *state_;
    KeyOf(s.scratch, draw, subject, s.layout->Slots());
    s.scratch.Add(Pair(static_cast<std::uint32_t>(query), query == Query::ApmiVertexFilter ? subject.resource.creationHash : 0u));
    const auto& key = s.scratch;
    // Numeric bucket selection only. Collision always compares the entire key.
    const auto first = draw.drawIndexed ? draw.draw.firstIndex : draw.draw.firstVertex;
    const auto count = draw.drawIndexed ? draw.draw.indexCount : draw.draw.vertexCount;
    auto bucket = subject.binding.object ^ subject.shader.hash ^ draw.indexBinding.object ^
        (std::uint64_t(first) << 11) ^ count ^ draw.layout.object ^ (std::uint64_t(draw.drawIndexed) << 63);
    bucket ^= bucket >> 33; bucket *= 0xff51afd7ed558ccdULL; bucket ^= bucket >> 33;
    auto& entry = s.entries[static_cast<std::size_t>(bucket) & (s.entries.size() - 1)];
    if (entry.valid && entry.key == key) return entry.result;
    entry.key.count = key.count;
    std::copy_n(key.words.data(), key.count, entry.key.words.data());
    entry.result = s.Match(draw, subject, query); entry.valid = true;
    return entry.result;
}
bool DrawCache::CopyTextureMatches(bool enabled, const IndexedDrawSnapshot& draw, const MatchSubject& subject,
    Id* output, std::uint32_t capacity, std::uint32_t& count, CheckMode mode) noexcept
{
    count = 0;
    if (!enabled) return false;
    if (subject.target.kind == TargetKind::VertexShader || subject.target.kind == TargetKind::PixelShader) return false;
    const bool originalIndex = mode == CheckMode::ApmiOriginalIndex && subject.target == Target{TargetKind::IndexBuffer, 0} &&
        subject.binding.object && subject.binding == draw.indexBinding && ApmiSkinIndexed(draw.draw);
    const auto query = originalIndex ? Query::ApmiIndexCheck :
        mode != CheckMode::Standard ? Query::PackageCheck : Query::Check;
    const auto& result = LookupQuery(enabled, draw, subject, query);
    if ((result.status != MatchStatus::Matched && result.status != MatchStatus::NoMatch) ||
        result.count > capacity || (result.count && !output)) return false;
    if (result.count) std::copy_n(result.programs.data(), result.count, output);
    count = result.count; return true;
}
bool DrawCache::Filter(bool enabled, const IndexedDrawSnapshot& draw, const MatchSubject& subject, float& out, bool apmiRaster) noexcept
{
    const bool vertex = apmiRaster && subject.target.kind == TargetKind::VertexBuffer && ApmiSkinIndexed(draw.draw);
    const auto& result = LookupQuery(enabled, draw, subject, vertex ? Query::ApmiVertexFilter : Query::Filter);
    if (!result.filterKnown) return false;
    out = result.filterIndex; return true;
}
DrawCacheResult CreateDrawCache(std::shared_ptr<const Plan> plan, std::shared_ptr<const LayoutContract> layout,
    const BufferDescriptorTable& bufferDescriptors, D3D11_PRIMITIVE_TOPOLOGY topology,
    std::uint64_t generation, std::uint32_t slots)
{
    if (!plan) return {nullptr, {{DiagnosticCode::InvalidSyntax, {}, "Plan required"}}};
    try { return {std::make_unique<DrawCache>(plan, std::move(layout), bufferDescriptors, topology, generation, slots), {}}; }
    catch (const std::exception& e)
    {
        const auto source = plan->Entries().empty() ? SourceLocation{} : plan->Programs()[plan->Entries().front()].source;
        return {nullptr, {{DiagnosticCode::Unsupported, source, e.what()}}};
    }
}
bool DrawQueryAdapter::Subject(const Plan& plan, const MatchQuery& query, MatchSubject& out) const noexcept
{
    if (!enabled_ || &plan != plan_ || !query.draw || query.draw->firstIndex != draw_->draw.firstIndex ||
        query.draw->indexCount != draw_->draw.indexCount || query.draw->baseVertex != draw_->draw.baseVertex ||
        query.draw->drawIndexed != draw_->draw.drawIndexed || query.draw->instanced != draw_->draw.instanced || query.draw->firstVertex != draw_->draw.firstVertex ||
        query.draw->vertexCount != draw_->draw.vertexCount ||
        query.draw->firstInstance != draw_->draw.firstInstance || query.draw->instanceCount != draw_->draw.instanceCount)
        return false;
    out = {}; out.target = query.target; out.binding = query.binding;
    const bool shader = query.target.kind == TargetKind::VertexShader || query.target.kind == TargetKind::PixelShader;
    if (!query.binding.object && !query.binding.view)
    {
        out.resource = ResourceIdentity::KnownNull(); out.shader.knowledge = Knowledge::Null; return true;
    }
    if (shader) return queries_.shader && queries_.shader(queries_.owner, query.target, query.binding, out.shader);
    if (!queries_.resource || !queries_.resource(queries_.owner, query.binding, out.resource)) return false;
    if (queries_.descriptorMatches && (query.target.kind == TargetKind::RenderTarget || query.target.kind == TargetKind::DepthTarget))
        out.descriptors = queries_.descriptorMatches(queries_.owner, query.binding);
    return true;
}
bool DrawQueryAdapter::Read(void* context, Target target, Binding& binding) noexcept
{
    const auto& self = *static_cast<DrawQueryAdapter*>(context);
    return self.enabled_ && self.queries_.readBinding && self.queries_.readBinding(self.queries_.owner, target, binding);
}
bool DrawQueryAdapter::FilterQuery(void* context, const Plan& plan, const MatchQuery& query, float& value) noexcept
{
    auto& self = *static_cast<DrawQueryAdapter*>(context);
    MatchSubject subject;
    if (!self.Subject(plan, query, subject)) return false;
    if ((query.target.kind == TargetKind::VertexShader || query.target.kind == TargetKind::PixelShader) &&
        self.queries_.shaderFilter)
        return self.queries_.shaderFilter(self.queries_.owner, query.target, query.binding, value);
    return self.cache_->Filter(self.enabled_, *self.draw_, subject, value, self.package_.apmiRaster);
}
bool DrawQueryAdapter::TextureQuery(void* context, const Plan& plan, const MatchQuery& query, Id* output,
    std::uint32_t capacity, std::uint32_t& count) noexcept
{
    auto& self = *static_cast<DrawQueryAdapter*>(context);
    count = 0;
    MatchSubject subject;
    const auto& package = self.package_;
    const auto mode = package.apmiRaster ? DrawCache::CheckMode::ApmiOriginalIndex :
        package.programFlags ? DrawCache::CheckMode::Package : DrawCache::CheckMode::Standard;
    if (!self.Subject(plan, query, subject) ||
        !self.cache_->CopyTextureMatches(self.enabled_, *self.draw_, subject, output, capacity, count, mode)) return false;
    if (count && package.usesInput && package.programFlags && !package.usesInput(package.drawInputs, query.target))
        count = static_cast<std::uint32_t>(std::remove_if(output, output + count, [&](Id program) {
            return (package.programFlags[program] & SelectPackageCheck) != 0;
        }) - output);
    return true;
}
bool DrawQueryAdapter::Constant(void* raw, Id slot, Id scalar, float& value) noexcept
{
    const auto& q = *static_cast<DrawQueryAdapter*>(raw);
    return q.enabled_ && q.queries_.readPixelConstant &&
        q.queries_.readPixelConstant(q.queries_.owner, slot, scalar, value);
}
bool DrawQueryAdapter::Native(void* raw, NativeValue operand, Binding binding, float& value) noexcept
{
    const auto& q = *static_cast<DrawQueryAdapter*>(raw);
    return q.enabled_ && q.queries_.nativeValue &&
        q.queries_.nativeValue(q.queries_.owner, operand, binding, value);
}
CommandQueries DrawQueryAdapter::Commands() noexcept
{
    CommandQueries out;
    out.context = this; out.readBinding = &Read; out.filterIndex = &FilterQuery; out.textureMatches = &TextureQuery;
    out.readPixelConstant = &Constant; out.nativeValue = &Native; return out;
}
Diagnostic DescribeMatchFailure(const Plan& plan, Id selected, MatchStatus status)
{
    const auto source = selected < plan.Programs().size() ? plan.Programs()[selected].source : SourceLocation{};
    switch (status)
    {
    case MatchStatus::Unknown: return {DiagnosticCode::Unsupported, source, "Selected component requires known CPU-content identity, exact qualified layout and precompiled index range; current dependency is Unknown"};
    case MatchStatus::Unsupported: return {DiagnosticCode::Unsupported, source, "Selected component is outside the supported immediate, stable, bounded triangle/point-list Draw/DrawIndexed slice"};
    case MatchStatus::Limit: return {DiagnosticCode::Unsupported, source, "Selected component exceeds the bounded match range; no truncated/partial execution is available"};
    default: return {DiagnosticCode::InvalidSyntax, source, "DescribeMatchFailure requires an actual Unknown/Unsupported/Limit result"};
    }
}
} // namespace gimi
