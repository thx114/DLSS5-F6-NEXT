#include "ZzmiMesh.h"
#include "ZzmiOverlay.h"
#include <mods/MiCrc32c.h>
#include <mods/MiIndexRange.h>
#include <mods/gimi/GimiPng.h>
#include <mods/gimi/GimiUserState.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace zzmi
{
using namespace gimi;

std::uint32_t IndexKey(const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE heap, UINT64 offset, DXGI_FORMAT format)
{
    const char tag[] = "DXIA";
    auto crc = ResourceCrc32c(0, tag, 4);
    const auto append = [&](auto field) { crc = ResourceCrc32c(crc, &field, sizeof(field)); };
    append(desc.Dimension); append(desc.Width); append(desc.Height); append(desc.DepthOrArraySize);
    append(desc.MipLevels); append(desc.Format); append(desc.SampleDesc.Count); append(desc.SampleDesc.Quality);
    append(desc.Layout); append(desc.Flags); append(heap); append(offset); append(desc.Width - offset);
    append(0u); append(format); append(0u);
    return crc;
}

const MeshPart* MeshVariant::Find(std::uint32_t key, UINT first, UINT count, INT baseVertex, bool& ambiguous, ShaderPass pass) const noexcept
{
    ambiguous = false;
    const auto bucket = parts.find(key);
    if (bucket == parts.end()) return nullptr;
    const MeshPart* result = nullptr;
    for (const auto& part : bucket->second)
        if (part.match.MatchesDraw(true, first, count, static_cast<std::uint32_t>(baseVertex)) &&
            (part.match.meshPasses.empty() || std::find(part.match.meshPasses.begin(), part.match.meshPasses.end(), pass) != part.match.meshPasses.end()))
        {
            if (result) { ambiguous = true; return nullptr; }
            result = &part;
        }
    return result;
}

void MeshPackage::RecordSkin(ID3D12GraphicsCommandList* list, const MeshDraw& draw, SkinPalette palette,
                             const D3D12_VERTEX_BUFFER_VIEW& output) const
{
    if (!skinning) throw std::logic_error("Mesh has no skinning pipeline");
    const auto& rest = buffers.at(draw.vertices[0]);
    const auto& weights = buffers.at(draw.vertices[2]);
    skinning->Record(list,rest.vertex,weights.vertex,palette,weights.requiredBones,output);
}

namespace
{
[[noreturn]] void Refuse(const SourceLocation& at, const std::string& reason)
{
    throw std::runtime_error(PathUtf8(at.file) + ":" + std::to_string(at.line) + ": " + reason);
}

struct FileBuffer
{
    std::vector<unsigned char> bytes;
    mi::indices::Tree ranges;
    gimi::detail::DdsImage image;
    bool alias = false;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    unsigned stride = 0, indexBytes = 0, size = 0;
    UINT requiredBones = 0;
};

FileBuffer Read(const ResourceSpec& spec, size_t& total)
{
    constexpr size_t Budget = 256u << 20;
    FileBuffer file;
    if (spec.kind == ResourceKind::Alias) { file.alias = true; return file; }
    const bool texture = spec.kind == ResourceKind::FileTexture;
    if ((!texture && spec.kind != ResourceKind::FileBuffer) || spec.absentFile)
        Refuse(spec.source, "Native DX12 mesh needs a file buffer, Texture2D or alias");
    if (texture && (!spec.format.empty() || spec.stride || spec.array)) Refuse(spec.source, "Unsupported DX12 texture view override");
    file.stride = spec.stride;
    if (spec.format == "r16_uint" || spec.format == "dxgi_format_r16_uint")
    { file.format = DXGI_FORMAT_R16_UINT; file.indexBytes = 2; }
    else if (spec.format == "r32_uint" || spec.format == "dxgi_format_r32_uint")
    { file.format = DXGI_FORMAT_R32_UINT; file.indexBytes = 4; }
    else if (!spec.format.empty()) Refuse(spec.source, "Unsupported DX12 mesh buffer format");
    if (file.indexBytes && file.stride && file.stride != file.indexBytes)
        Refuse(spec.source, "DX12 index stride does not match its format");
    std::ifstream input(spec.filename, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > Budget - total ||
        (!texture && !file.stride && !file.indexBytes) || file.stride > D3D12_REQ_MULTI_ELEMENT_STRUCTURE_SIZE_IN_BYTES ||
        (file.stride && size % file.stride) || (file.indexBytes && size % file.indexBytes))
        Refuse(spec.source, "Invalid DX12 mesh buffer size, stride or package byte budget");
    file.bytes.resize(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(file.bytes.data()), static_cast<std::streamsize>(size)))
        Refuse(spec.source, "Cannot read mesh buffer: " + PathUtf8(spec.filename));
    if (texture)
    {
        std::string error;
        const auto extension = LowerAscii(PathUtf8(spec.filename.extension()));
        const bool decoded = extension == ".png"
            ? gimi::detail::DecodePng(file.bytes, file.image, Budget - total, error)
            : gimi::detail::DecodeDds(file.bytes, file.image, error);
        if (!decoded) Refuse(spec.source, error);
    }
    total += file.bytes.size();
    file.size = static_cast<unsigned>(file.bytes.size());
    if (file.indexBytes)
    {
        const auto bytes = mi::indices::Nodes(file.size / file.indexBytes) * sizeof(mi::indices::Bounds);
        if (bytes > Budget - total) Refuse(spec.source, "DX12 index range table exceeds package byte budget");
        total += bytes; file.ranges = mi::indices::Build(file.bytes, file.indexBytes);
    }
    return file;
}

MeshBuffer Upload(ID3D12Device* device, const ResourceSpec& spec, const FileBuffer& file)
{
    MeshBuffer buffer;
    buffer.requiredBones = file.requiredBones;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD; heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; desc.Width = file.bytes.size(); desc.Height = 1;
    desc.DepthOrArraySize = desc.MipLevels = 1; desc.SampleDesc.Count = 1; desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                               nullptr, IID_PPV_ARGS(&buffer.resource))))
        Refuse(spec.source, "Cannot allocate DX12 mesh buffer");
    void* mapped = nullptr;
    const D3D12_RANGE noRead{};
    if (FAILED(buffer.resource->Map(0, &noRead, &mapped))) Refuse(spec.source, "Cannot upload DX12 mesh buffer");
    std::memcpy(mapped, file.bytes.data(), file.bytes.size());
    buffer.resource->Unmap(0, nullptr);
    const auto address = buffer.resource->GetGPUVirtualAddress();
    if (!address) Refuse(spec.source, "Missing DX12 mesh buffer address");
    buffer.vertex = {address, static_cast<UINT>(desc.Width), file.stride};
    buffer.index = {address, static_cast<UINT>(desc.Width), file.format};
    return buffer;
}

void ValidateDraw(MeshDraw& draw, const std::vector<FileBuffer>& files, const SourceLocation& at)
{
    if (draw.index == InvalidId) Refuse(at, "DX12 replacement draw has no explicit IB");
    const auto& index = files.at(draw.index);
    mi::indices::Bounds bounds;
    if (!mi::indices::Query(index.ranges, index.bytes, index.indexBytes, draw.first, draw.count, bounds))
        Refuse(at, "DX12 replacement index range exceeds IB");
    if (std::int64_t(bounds[0]) + draw.base < 0) Refuse(at, "DX12 replacement has a negative vertex address");
    bool hasVertices = false;
    for (auto resource : draw.vertices) if (resource != InvalidId)
    {
        const auto& vertex = files.at(resource);
        if (!vertex.stride || std::int64_t(bounds[1]) + draw.base >= vertex.size / vertex.stride)
            Refuse(at, "DX12 replacement vertex range exceeds VB");
        hasVertices = true;
    }
    if (!hasVertices) Refuse(at, "DX12 replacement draw requires an explicit vertex stream");
    draw.maxVertex = static_cast<UINT>(std::int64_t(bounds[1]) + draw.base);
}

void ValidateProgram(const Plan& plan, const Program& program, const std::vector<FileBuffer>& files, bool originalRanges,
                     std::vector<bool>& meshVariables)
{
    if (program.kind == ProgramKind::Present && program.commands[0].empty() && program.commands[1].empty()) return;
    if (program.kind != ProgramKind::TextureOverride && program.kind != ProgramKind::CommandList)
        Refuse(program.source, "Expected a native DX12 indexed mesh override or CommandList");
    for (unsigned phase = 0; phase < program.commands.size(); ++phase)
    for (const auto& cmd : program.commands[phase])
    {
        if (originalRanges && (phase || (cmd.op != CommandOp::Skip && cmd.op != CommandOp::DrawIndexed &&
            cmd.op != CommandOp::BranchFalse && cmd.op != CommandOp::Jump)))
            Refuse(cmd.source, "Original triangle ranges may only select subdraws; no bindings, POST, auto or runs");
        if (phase && cmd.op != CommandOp::BranchFalse && cmd.op != CommandOp::Jump && cmd.op != CommandOp::Run)
            Refuse(cmd.source, "Native DX12 mesh does not execute POST effects");
        if (phase && cmd.op == CommandOp::Run && cmd.together)
            Refuse(cmd.source, "Native DX12 mesh does not execute paired POST runs");
        switch (cmd.op)
        {
        case CommandOp::Skip: case CommandOp::BranchFalse: case CommandOp::Jump:
        case CommandOp::DrawIndexed: case CommandOp::DrawIndexedAuto: break;
        case CommandOp::Run:
            if (plan.Programs().at(cmd.index).kind != ProgramKind::CommandList)
                Refuse(cmd.source, "Native DX12 mesh can only run a CommandList");
            break;
        case CommandOp::Reference:
        {
            if (cmd.destination.kind == TargetKind::Resource && files.at(cmd.destination.index).alias && cmd.sourceTarget.kind == TargetKind::Null) break;
            if (cmd.sourceTarget.kind != TargetKind::Resource) Refuse(cmd.source, "Native DX12 binding requires a package resource");
            const auto& file = files.at(cmd.sourceTarget.index);
            if ((file.alias || !file.image.mips.empty()) &&
                ((cmd.destination.kind == TargetKind::Resource && files.at(cmd.destination.index).alias) ||
                 (cmd.destination.kind == TargetKind::PixelTexture && cmd.destination.index < PixelSlots))) break;
            if (!((cmd.destination.kind == TargetKind::IndexBuffer && file.indexBytes) ||
                  (cmd.destination.kind == TargetKind::VertexBuffer && cmd.destination.index < 8 && file.stride)))
                Refuse(cmd.source, "Native DX12 mesh binding requires a typed IB or a strided vb0..7");
            break;
        }
        default: Refuse(cmd.source, "Unsupported command in native DX12 indexed mesh");
        }
        for (const auto expression : cmd.expressions) if (expression != InvalidId)
            for (const auto& token : plan.Expressions().at(expression).code)
            {
                if (token.op == ExprOp::Variable) meshVariables.at(token.index) = true;
                if (ExpressionOperand(token.op) && token.op != ExprOp::Literal && token.op != ExprOp::Variable &&
                    token.op != ExprOp::DrawType && token.op != ExprOp::InstanceCount && token.op != ExprOp::FirstInstance)
                    Refuse(cmd.source, "Native DX12 variant needs an unavailable draw operand");
            }
    }
}

void ValidateOverlayProgram(const Plan& plan, Id id, const std::vector<FileBuffer>& files)
{
    const auto& program = plan.Programs().at(id);
    // Unqualified CommandList runs also compile into POST. Their flow skeleton
    // is harmless when every native callee has only PRE effects.
    for (const auto& command : program.commands[1])
        if (command.op != CommandOp::BranchFalse && command.op != CommandOp::Jump &&
            !(command.op == CommandOp::Run && !command.together && plan.NativeOnly(command.index)))
            Refuse(command.source, "Native DX12 overlay does not execute POST effects");
    for (const auto& command : program.commands[0])
    {
        switch (command.op)
        {
        case CommandOp::Assign: case CommandOp::BranchFalse: case CommandOp::Jump:
        case CommandOp::SetParameter: case CommandOp::BackbufferDraw: break;
        case CommandOp::Run:
            if (plan.NativeOnly(command.index)) break;
            Refuse(command.source, "Native DX12 overlay cannot run a scene command list");
        case CommandOp::Reference:
            if (command.destination == Target{TargetKind::PixelTexture, 100} &&
                command.sourceTarget.kind == TargetKind::Resource && !files.at(command.sourceTarget.index).image.mips.empty()) break;
            Refuse(command.source, "Native DX12 overlay expects a package texture in ps-t100");
        default: Refuse(command.source, "Unsupported command in native DX12 overlay");
        }
        for (Id expression : command.expressions) if (expression != InvalidId)
            for (const auto& token : plan.Expressions().at(expression).code)
                if (ExpressionOperand(token.op) && token.op != ExprOp::Literal && token.op != ExprOp::Variable &&
                    token.op != ExprOp::NativeValue && token.op != ExprOp::Parameter)
                    Refuse(command.source, "Native DX12 overlay needs an unavailable Present operand");
    }
    if (program.kind == ProgramKind::Present && !program.commands[0].empty())
    {
        Diagnostic error;
        PresentValueRequirements required{};
        if (!ValidatePresentVariables(plan, id, error, required)) Refuse(error.source, error.message);
    }
}
}

struct MeshSession::State
{
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    CommandState commands;
    std::shared_ptr<MeshPackage> mesh = std::make_shared<MeshPackage>();
    std::vector<FileBuffer> files;
    std::vector<ProgramInvocation> present;
    struct WatchedVariable { Id id; float value; bool mesh, persistent; };
    std::vector<WatchedVariable> watched;
    PersistentState persist;
    std::chrono::steady_clock::time_point saved{};
    bool changed = true, persistencePending = false, inputDisabled, toggleDown = false;
    State(ID3D12Device* owner, const std::shared_ptr<const Plan>& plan) : device(owner), commands(plan), inputDisabled(!plan->Configuration()->host.inputEnabled) {}

    std::shared_ptr<MeshVariant> Build()
    {
        const auto& plan = *commands.PlanOwner();
        auto next = std::make_shared<MeshVariant>();
        using Slots = std::array<Id, PixelSlots>;
        std::map<Slots, Id> palettes;
        size_t drawCount = 0;
        for (const auto& match : plan.Overrides())
        {
            const ProgramInvocation root{match.program, {TargetKind::IndexBuffer, 0}};
            DrawContext context; context.instanced = true; context.physicalCall = PhysicalDrawCall::DrawIndexedInstanced;
            const auto prepared = commands.PrepareDraw(&root, 1, context, {});
            if (!prepared)
            {
                const auto* source = ExecutionSource(plan, prepared);
                Refuse(source ? *source : match.source, "MI refused native DX12 mesh variant (error " +
                    std::to_string(static_cast<unsigned>(prepared.error)) + ")");
            }
            struct Preview { CommandState& commands; ~Preview() { commands.Discard(); } } preview{commands};
            MeshPart part; part.match = match; part.skip = prepared.batch.skipOriginal;
            MeshDraw current;
            Slots slots; slots.fill(InvalidId);
            const auto material = [&]() -> Id {
                if (std::all_of(slots.begin(), slots.end(), [](Id value) { return value == InvalidId; })) return InvalidId;
                const auto [entry, inserted] = palettes.try_emplace(slots, static_cast<Id>(palettes.size()));
                if (inserted && palettes.size() > 4096) Refuse(match.source, "DX12 material palette budget exceeded");
                part.textured = true; return entry->second;
            };
            for (unsigned index = 0; index < prepared.batch.count; ++index)
            {
                const auto& action = prepared.batch.actions[index];
                if (action.op == ActionOp::SetResource) continue;
                if (action.op == ActionOp::OriginalDrawBoundary)
                {
                    if (!part.skip && (current.material = material()) != InvalidId)
                    {
                        if (!part.draws.empty() || current.index != InvalidId || std::any_of(current.vertices.begin(), current.vertices.end(),
                            [](Id resource) { return resource != InvalidId; })) Refuse(match.source, "Original geometry material cannot override IA bindings");
                        current.originalGeometry = true; part.draws.push_back(current);
                    }
                    continue;
                }
                const auto& at = plan.Programs()[action.program].commands[static_cast<unsigned>(action.phase)][action.command].source;
                if (action.op == ActionOp::Bind)
                {
                    if (!action.binding.object && action.destination.kind == TargetKind::PixelTexture)
                        Refuse(at, "DX12 material cannot substitute an unresolved texture alias");
                    if (!action.binding.object || action.binding.object > files.size()) Refuse(at, "Missing DX12 mesh buffer");
                    const auto resource = static_cast<Id>(action.binding.object - 1);
                    if (action.destination.kind == TargetKind::IndexBuffer) current.index = resource;
                    else if (action.destination.kind == TargetKind::PixelTexture)
                    {
                        if (files.at(resource).image.mips.empty()) Refuse(at, "Expected a package DDS texture");
                        slots.at(action.destination.index) = resource;
                    }
                    else current.vertices.at(action.destination.index) = resource;
                    continue;
                }
                if (action.op != ActionOp::DrawIndexed) Refuse(at, "Unsupported native DX12 mesh action");
                if (!match.originalPasses.empty())
                {
                    if (action.autoIndices || action.baseVertex || !AppendTriangles(part.originalRanges, match.indexCount, action.first, action.count))
                        Refuse(at, "Expected ordered, disjoint whole triangles inside the original draw, with base 0");
                    if (++drawCount > 131072) Refuse(at, "Expanded DX12 mesh variant exceeds draw budget");
                    continue;
                }
                if (current.index == InvalidId) Refuse(at, "DX12 replacement draw requires an explicit IB");
                const auto& ib = files.at(current.index);
                current.count = action.autoIndices ? ib.size / ib.indexBytes : action.count;
                current.first = action.first; current.base = action.baseVertex;
                ValidateDraw(current, files, at);
                if (match.skinnedMesh)
                {
                    if (current.vertices[0] == InvalidId || current.vertices[2] == InvalidId)
                        Refuse(at,"Skinned mesh requires rest vertices at vb0 and influences at vb2");
                    const auto& rest = files.at(current.vertices[0]);
                    const auto& weights = files.at(current.vertices[2]);
                    if (rest.stride != 40 || weights.stride != sizeof(SkinInfluence) || rest.size/40 != weights.size/32)
                        Refuse(at,"Mismatched skinned mesh position and influence streams");
                    if (!weights.requiredBones) Refuse(at,"Missing validated skin influence buffer");
                }
                current.material = material();
                if (match.skinnedMesh && current.material != InvalidId && match.meshPasses.empty())
                    Refuse(at, "Textured skinning requires explicit f6_mesh_passes");
                if (++drawCount > 131072) Refuse(at, "Expanded DX12 mesh variant exceeds draw budget");
                // The skin path only admits triangle lists without a shader primitive ID input.
                // Consecutive whole triangles with identical bindings can share one indirect draw.
                if (match.skinnedMesh && !part.draws.empty())
                {
                    auto& previous = part.draws.back();
                    if (previous.index == current.index && previous.vertices == current.vertices &&
                        previous.base == current.base && previous.material == current.material &&
                        previous.first + previous.count == current.first && !(previous.count % 3) && !(current.count % 3))
                    {
                        previous.count += current.count;
                        previous.maxVertex = (std::max)(previous.maxVertex, current.maxVertex);
                        continue;
                    }
                }
                part.draws.push_back(current);
                for (unsigned slot = 0; slot < current.vertices.size(); ++slot)
                    if (current.vertices[slot] != InvalidId) part.vertexMask |= 1u << slot;
            }
            if (!part.skip && !part.draws.empty() && !part.draws.back().originalGeometry) Refuse(match.source, "Native replacement draws require handling = skip");
            if (!match.originalPasses.empty() && !part.skip) Refuse(match.source, "Original triangle ranges require handling = skip");
            if (match.skinnedMesh)
            {
                const auto range = std::pair{static_cast<UINT>(match.firstIndex), static_cast<UINT>(match.indexCount)};
                if (std::find(next->skinRanges.begin(), next->skinRanges.end(), range) == next->skinRanges.end())
                    next->skinRanges.push_back(range);
            }
            next->parts[static_cast<std::uint32_t>(match.hash)].push_back(std::move(part));
        }
        if (next->parts.empty()) throw std::runtime_error("No native DX12 indexed mesh overrides");
        if (!palettes.empty())
        {
            D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, static_cast<UINT>(palettes.size()) * PixelSlots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
            if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&next->descriptors)))) throw std::runtime_error("Allocate immutable DX12 material descriptors failed");
            next->increment = device->GetDescriptorHandleIncrementSize(desc.Type);
            const auto cpu = next->descriptors->GetCPUDescriptorHandleForHeapStart(); const auto gpu = next->descriptors->GetGPUDescriptorHandleForHeapStart();
            next->palettes.resize(palettes.size());
            for (const auto& [set, id] : palettes)
            {
                auto& palette = next->palettes[id]; const auto offset = UINT64(id)*PixelSlots*next->increment;
                palette.start.ptr = gpu.ptr + offset;
                palette.textures = set;
                for (unsigned slot = 0; slot < PixelSlots; ++slot) if (set[slot] != InvalidId)
                {
                    palette.mask |= 1u << slot;
                    device->CreateShaderResourceView(mesh->buffers.at(set[slot]).resource.Get(), nullptr, {cpu.ptr + offset + slot*next->increment});
                }
            }
        }
        return next;
    }
};

MeshSession::MeshSession(std::unique_ptr<State> state) : state_(std::move(state)) {}
MeshSession::~MeshSession() = default;
const std::shared_ptr<MeshPackage>& MeshSession::Package() const noexcept { return state_->mesh; }
bool MeshSession::HasKeys() const noexcept { return !state_->commands.PlanOwner()->KeyCycles().empty(); }

void MeshSession::Input(const std::array<bool, 256>& keys, bool prime)
{
    auto& state = *state_;
    const auto& host = state.commands.PlanOwner()->Configuration()->host;
    const bool toggle = (keys[VK_CONTROL] || keys[VK_LCONTROL] || keys[VK_RCONTROL]) &&
        (keys[VK_MENU] || keys[VK_LMENU] || keys[VK_RMENU]) &&
        (keys[VK_SHIFT] || keys[VK_LSHIFT] || keys[VK_RSHIFT]) && keys[VK_END];
    if (prime) { state.commands.PrimeKeyEdges(keys); state.toggleDown = toggle; return; }
    const bool disabled = state.inputDisabled != (host.toggleInput && toggle && !state.toggleDown);
    if ((!disabled || !host.disableAllInput) && !state.commands.ApplyKeyCycles(keys, !disabled))
        throw std::runtime_error("MI refused native DX12 key cycle");
    state.inputDisabled = disabled; state.toggleDown = toggle;
}

bool MeshSession::PresentOverlay(const NativePresentValues& values, void* context, PresentSubmit submit, std::string& diagnostic)
{
    auto& state = *state_;
    if (state.present.empty()) return true;
    auto& commands = state.commands;
    const auto prepared = commands.PrepareNativePresent(state.present.data(), static_cast<UINT>(state.present.size()), values, {});
    if (!prepared)
    {
        const auto* source = ExecutionSource(*commands.PlanOwner(), prepared);
        diagnostic = source ? PathUtf8(source->file) + ":" + std::to_string(source->line) + ": " : std::string{};
        diagnostic += "MI refused native DX12 Present (error " + std::to_string(static_cast<unsigned>(prepared.error)) + ")";
        return false;
    }
    struct Candidate { CommandState& commands; ~Candidate() { commands.DiscardNativePresent(); } } candidate{commands};
    if (!submit(context, prepared.batch, commands.Parameters()))
    {
        diagnostic = "Native DX12 overlay submission unavailable";
        return false;
    }
    return commands.AcceptNativePresent(false);
}

bool MeshSession::Refresh(std::string& diagnostic)
{
    auto& state = *state_;
    for (auto& watched : state.watched)
    {
        float value = 0;
        if (!state.commands.ReadVariable(watched.id, value) || watched.value == value) continue;
        watched.value = value;
        state.changed |= watched.mesh;
        state.persistencePending |= watched.persistent;
    }
    if (!std::exchange(state.changed, false)) return static_cast<bool>(state.mesh->variant.load());
    try { state.mesh->variant.store(state.Build()); diagnostic.clear(); return true; }
    catch (const std::exception& error) { state.mesh->variant.store({}); diagnostic = error.what(); return false; }
}

bool MeshSession::Save(bool force, std::string& diagnostic)
{
    auto& state = *state_;
    if ((!state.persistencePending && !state.persist.InitialSave()) || state.persist.Path().empty() || !state.mesh->variant.load()) return true;
    const auto now = std::chrono::steady_clock::now();
    const auto interval = state.commands.PlanOwner()->Configuration()->host.saveIntervalSeconds;
    if (!force && !state.persist.InitialSave() && (interval < 0 || now - state.saved < std::chrono::seconds(interval))) return true;
    if (!state.persist.Save(state.commands, diagnostic)) return false;
    state.saved = now; state.persistencePending = false; return true;
}

struct MeshSession::Prepared
{
    std::shared_ptr<const Plan> plan;
    std::vector<FileBuffer> files;
    std::vector<ProgramInvocation> present;
    std::vector<bool> meshVariables;
    std::shared_ptr<OverlayShaders> overlayShaders;
};

std::shared_ptr<MeshSession::Prepared> MeshSession::Prepare(const LoadRequest& request)
{
    auto native = request; native.hostApi = HostGraphicsApi::Dx12;
    auto config = LoadConfig(native);
    if (!config) Refuse(config.diagnostics.front().source, config.diagnostics.front().message);
    if (!config.config->host.AcceptsGame(runtime::Game::ZenlessZoneZero))
        Refuse({request.hostRoot, 1}, "Host target is not Zenless Zone Zero");
    CompileRequest compile; compile.config = config.config; compile.package = true; compile.hostApi = HostGraphicsApi::Dx12;
    auto compiled = CompilePlan(compile);
    if (!compiled) Refuse(compiled.diagnostics.front().source, compiled.diagnostics.front().message);
    const auto& plan = *compiled.plan;
    if (!plan.InitialParameters().empty() || plan.HideCursor())
        throw std::runtime_error("Native DX12 mesh does not initialize shader parameters or cursor commands");
    auto prepared = std::make_shared<Prepared>();
    prepared->plan = compiled.plan;
    prepared->meshVariables.resize(plan.Variables().size());
    size_t total = 0;
    for (const auto& spec : plan.Resources()) prepared->files.push_back(Read(spec, total));
    // A conditional or nested command list can select a different vb2 after the first pose.
    // Visit only command lists reachable from a skin override while the file bytes are still available.
    std::vector<Id> pending;
    for (const auto& rule : plan.Overrides()) if (rule.skinnedMesh) pending.push_back(rule.program);
    std::vector<bool> visited(plan.Programs().size());
    while (!pending.empty())
    {
        const auto program = pending.back();
        pending.pop_back();
        if (visited.at(program)) continue;
        visited[program] = true;
        for (const auto& phase : plan.Programs()[program].commands)
        for (const auto& command : phase)
        {
            if (command.op == CommandOp::Run) pending.push_back(command.index);
            if (command.op != CommandOp::Reference || command.destination.kind != TargetKind::VertexBuffer ||
                command.destination.index != 2 || command.sourceTarget.kind != TargetKind::Resource) continue;
            auto& file = prepared->files.at(command.sourceTarget.index);
            if (file.stride != sizeof(SkinInfluence)) Refuse(command.source,"Skin influences must have 32-byte stride");
            if (!file.requiredBones) file.requiredBones = SkinningPipeline::RequiredBones(file.bytes);
        }
    }
    for (Id programId = 0; programId < plan.Programs().size(); ++programId)
    {
        const auto& program = plan.Programs()[programId];
        if (program.kind == ProgramKind::Present || plan.NativeOnly(programId))
        {
            ValidateOverlayProgram(plan, programId, prepared->files);
            if (program.kind == ProgramKind::Present && !program.commands[0].empty())
                prepared->present.push_back({programId, {}});
            continue;
        }
        const auto* match = plan.OverrideForProgram(programId);
        ValidateProgram(plan, program, prepared->files, match && !match->originalPasses.empty(), prepared->meshVariables);
        if (program.kind == ProgramKind::TextureOverride && (!match || match->matchKind != OverrideMatchKind::Hash ||
            match->hasFilterIndex || match->priority || match->resize.vertexCount || match->resize.byteStride || match->resize.uavStride))
            Refuse(program.source, "Expected a native DX12 IB hash and draw range");
    }
    prepared->overlayShaders = PrepareOverlayShaders(plan.BackbufferShaders());
    return prepared;
}

std::unique_ptr<MeshSession> MeshSession::Create(ID3D12Device* device, std::shared_ptr<Prepared> prepared,
                                                std::string& diagnostic, const std::filesystem::path& statePath)
{
    try
    {
        if (!device || !prepared) throw std::runtime_error("No prepared native D3D12 package/device");
        const auto& plan = *prepared->plan;
        auto state = std::make_unique<State>(device, prepared->plan);
        state->files = std::move(prepared->files);
        state->present = std::move(prepared->present);
        state->mesh->hasPresent = !state->present.empty();
        state->mesh->overlayShaders = std::move(prepared->overlayShaders);
        for (Id id = 0; id < state->files.size(); ++id)
            if (!state->commands.InitializeResource(id, {state->files[id].alias ? 0 : std::uint64_t(id) + 1}))
                Refuse(plan.Resources()[id].source, "Cannot initialize DX12 package resource");
        for (const auto& init : plan.InitialResources())
        {
            Binding binding;
            if (!state->files.at(init.destination).alias || (init.resource != InvalidId &&
                (state->files.at(init.resource).image.mips.empty() || !state->commands.ReadResource(init.resource, binding))) ||
                !state->commands.InitializeResource(init.destination, binding)) Refuse(init.source, "Expected a DDS material alias initializer");
        }
        if (std::any_of(plan.Variables().begin(), plan.Variables().end(), [](const auto& var) { return var.persistent && !var.locked; }))
        {
            auto path = statePath;
            if (path.empty())
            {
                path = ProductUserStatePath(runtime::Game::ZenlessZoneZero, diagnostic);
                if (path.empty()) return {};
                path.replace_filename(L"persist-dx12-v1.ini");
            }
            if (!state->persist.Load(state->commands, path, {}, diagnostic)) return {};
        }
        for (Id id = 0; id < plan.Variables().size(); ++id)
        {
            const auto& variable = plan.Variables()[id];
            const bool persistent = variable.persistent && !variable.locked;
            if (!persistent && !prepared->meshVariables[id]) continue;
            float value = 0;
            if (!state->commands.ReadVariable(id, value)) Refuse(variable.source, "Cannot watch DX12 package variable");
            state->watched.push_back({id, value, prepared->meshVariables[id], persistent});
        }
        auto session = std::unique_ptr<MeshSession>(new MeshSession(std::move(state)));
        auto& loaded = *session->state_;
        if (std::any_of(plan.Overrides().begin(),plan.Overrides().end(),[](const auto& rule){ return rule.skinnedMesh; }))
            loaded.mesh->skinning = std::make_unique<SkinningPipeline>(device);
        MaterialUpload upload;
        loaded.mesh->buffers.resize(loaded.files.size());
        for (size_t index = 0; index < loaded.files.size(); ++index)
        {
            auto& file = loaded.files[index];
            if (!file.image.mips.empty())
            {
                try { loaded.mesh->buffers[index].resource = upload.Add(device, file.image, file.bytes); }
                catch (const std::exception& error) { Refuse(plan.Resources()[index].source, error.what()); }
                loaded.mesh->hasTextures = true;
            }
            else if (!file.alias) loaded.mesh->buffers[index] = Upload(device, plan.Resources()[index], file);
            if (!file.indexBytes) std::vector<unsigned char>{}.swap(file.bytes);
        }
        if (!session->Refresh(diagnostic)) return {};
        loaded.mesh->uploaded = upload.Submit();
        if (!session->HasKeys() && !loaded.mesh->hasPresent) loaded.files.clear();
        diagnostic.clear(); return session;
    }
    catch (const std::exception& error) { diagnostic = error.what(); return {}; }
}

std::unique_ptr<MeshSession> MeshSession::Load(ID3D12Device* device, const LoadRequest& request, std::string& diagnostic,
                                               const std::filesystem::path& statePath)
{
    try { return Create(device, Prepare(request), diagnostic, statePath); }
    catch (const std::exception& error) { diagnostic = error.what(); return {}; }
}
}
