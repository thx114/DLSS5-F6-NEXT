#include "GimiCommands.h"
#include "GimiRasterObservers.h"
#include "GimiExpression.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace gimi
{
const SourceLocation* ExecutionSource(const Plan& plan, const PrepareResult& result) noexcept
{
    if (result.program >= plan.Programs().size()) return nullptr;
    const auto& program = plan.Programs()[result.program];
    const auto phase = static_cast<unsigned>(result.phase);
    if (phase > 1 || result.command >= program.commands[phase].size()) return &program.source;
    return &program.commands[phase][result.command].source;
}

namespace
{
constexpr std::size_t VertexTextureBase = 32 + 1 + 128 + 2 + 8 + 1;
constexpr std::size_t ComputeTextureBase = VertexTextureBase + 128;
constexpr std::size_t ComputeOutputBase = ComputeTextureBase + 128;
constexpr std::size_t PipelineSlots = ComputeOutputBase + 8;
constexpr std::size_t ParameterSlots = IniParameterScalars;
std::size_t PipelineSlot(Target target) noexcept
{
    switch (target.kind)
    {
    case TargetKind::VertexBuffer: return target.index < 32 ? target.index : PipelineSlots;
    case TargetKind::IndexBuffer: return 32;
    case TargetKind::PixelTexture: return target.index < 128 ? 33 + target.index : PipelineSlots;
    case TargetKind::VertexShader: return 161;
    case TargetKind::PixelShader: return 162;
    case TargetKind::RenderTarget: return target.index < 8 ? 163 + target.index : PipelineSlots;
    case TargetKind::DepthTarget: return !target.index ? 171 : PipelineSlots;
    case TargetKind::VertexTexture: return target.index < 128 ? VertexTextureBase + target.index : PipelineSlots;
    case TargetKind::ComputeTexture: return target.index < 128 ? ComputeTextureBase + target.index : PipelineSlots;
    case TargetKind::ComputeOutput: return target.index < 8 ? ComputeOutputBase + target.index : PipelineSlots;
    default: return PipelineSlots;
    }
}
bool SameDraw(const DrawContext& a, const DrawContext& b) noexcept
{
    return a.firstIndex == b.firstIndex && a.indexCount == b.indexCount && a.firstVertex == b.firstVertex &&
           a.vertexCount == b.vertexCount && a.firstInstance == b.firstInstance && a.instanceCount == b.instanceCount &&
           a.baseVertex == b.baseVertex && a.drawIndexed == b.drawIndexed && a.instanced == b.instanced &&
           a.physicalCall == b.physicalCall && a.groups == b.groups;
}
bool UnsignedDraw(float v, std::uint32_t& out) noexcept
{
    if (!std::isfinite(v) || std::trunc(v) != v || v < 0 || static_cast<double>(v) > 4294967295.0) return false;
    out = static_cast<std::uint32_t>(v); return true;
}
bool SignedDraw(float v, std::int32_t& out) noexcept
{
    if (!std::isfinite(v) || std::trunc(v) != v || static_cast<double>(v) < -2147483648.0 ||
        static_cast<double>(v) > 2147483647.0) return false;
    out = static_cast<std::int32_t>(v); return true;
}
} // namespace

bool ValidatePresentVariables(const Plan& plan, Id program, Diagnostic& failure,
                              PresentValueRequirements& required, bool* compute)
{
    struct Check
    {
        const Plan& plan;
        Diagnostic& failure;
        std::vector<std::array<std::uint8_t, 4>> visited;
        std::vector<std::array<std::uint16_t, 4>> uses;
        bool native = false;
        bool Reject(const SourceLocation& at, const char* reason)
        { failure = {DiagnosticCode::Unsupported, at, reason}; return false; }
        bool ExpressionOf(Id id, const SourceLocation& at, std::uint16_t& mask, bool parameter)
        {
            if (id >= plan.Expressions().size()) return Reject(at, "Unsupported Present expression");
            for (const auto& token : plan.Expressions()[id].code)
            {
                if (DrawExpressionOperand(token.op) &&
                    !(parameter && (token.op == ExprOp::Parameter ||
                        (token.op == ExprOp::Filter && token.target.kind == TargetKind::Resource))))
                    return Reject(plan.Expressions()[id].source, "Unsupported native draw/filter/parameter value");
                if (parameter && (token.op == ExprOp::Parameter ||
                    (token.op == ExprOp::Filter && token.target.kind == TargetKind::Resource)))
                    native = true; // needs the authentic parameter/alias query adapter, even without a GPU action
                if (token.op == ExprOp::NativeValue)
                {
                    if (token.index >= static_cast<Id>(NativeValue::Count)) return Reject(at, "Invalid native value");
                    mask |= NativeValueBit(static_cast<NativeValue>(token.index));
                }
            }
            return true;
        }
        bool Visit(Id id, Phase phase, Phase physical, unsigned depth)
        {
            if (id >= plan.Programs().size()) return Reject({}, "Invalid native run target");
            const auto& p = plan.Programs()[id];
            if (depth >= plan.Limits().callDepth) return Reject(p.source, "Native run depth exceeded");
            const auto slot = static_cast<unsigned>(phase) + 2 * static_cast<unsigned>(physical);
            auto& state = visited[id][slot];
            if (state == 2) return true;
            if (state == 1) return Reject(p.source, "Native run cycle");
            if (p.kind != ProgramKind::Present && p.kind != ProgramKind::CommandList &&
                p.kind != ProgramKind::EmptyCustomShader && p.kind != ProgramKind::FormatText && p.kind != ProgramKind::RenderText && p.kind != ProgramKind::DebugOverlay &&
                p.kind != ProgramKind::BackbufferShader && p.kind != ProgramKind::SoftwareMouse && p.kind != ProgramKind::SoftwareMouseBW)
                return Reject(p.source, "Unsupported native run kind");
            const bool overlayPre = physical == Phase::Pre && plan.Touches().backbufferViewport && !plan.DebugOverlays().empty();
            const bool gpuPre = physical == Phase::Pre && !plan.FormatTexts().empty() && plan.NativeOnly(id);
            const bool mousePre = physical == Phase::Pre && !plan.SoftwareMouse().empty();
            const bool backbufferPre = physical == Phase::Pre && !plan.BackbufferShaders().empty();
            const bool parameterPre = gpuPre || overlayPre || mousePre || backbufferPre;
            const bool targetPost = physical == Phase::Post && plan.Touches().clearTargets;
            if ((p.kind == ProgramKind::FormatText || p.kind == ProgramKind::RenderText) && !gpuPre)
                return Reject(p.source, "Text shaders require exclusive native PRE; GPU POST/raster is not implemented");
            state = 1; auto& mask = uses[id][slot];
            for (const auto& c : p.commands[static_cast<unsigned>(phase)])
            {
                switch (c.op)
                {
                case CommandOp::Assign: case CommandOp::BranchFalse:
                    // Parameters come from the committed CPU image, independent
                    // of which native GPU effects this program happens to use.
                    if (!ExpressionOf(c.expressions[0], c.source, mask, true)) return false;
                    break;
                case CommandOp::Jump: break;
                case CommandOp::Run:
                    if (c.index >= plan.Programs().size()) return Reject(c.source, "Invalid Mouse run target");
                    if (plan.Programs()[c.index].kind == ProgramKind::SoftwareMouse ||
                        plan.Programs()[c.index].kind == ProgramKind::SoftwareMouseBW)
                    {
                        if (physical != Phase::Pre) return Reject(c.source, "Mouse CustomShader cannot run in native POST");
                        if (!Visit(c.index, Phase::Pre, physical, depth + 1) || !Visit(c.index, Phase::Post, physical, depth + 1)) return false;
                        mask |= uses[c.index][0] | uses[c.index][1];
                    }
                    else if (c.together)
                    {
                        if (!Visit(c.index, Phase::Pre, physical, depth + 1) || !Visit(c.index, Phase::Post, physical, depth + 1)) return false;
                        mask |= uses[c.index][2 * static_cast<unsigned>(physical)] | uses[c.index][1 + 2 * static_cast<unsigned>(physical)];
                    }
                    else
                    {
                        if (!Visit(c.index, phase, physical, depth + 1)) return false;
                        mask |= uses[c.index][slot];
                    }
                    break;
                case CommandOp::SetParameter:
                    if (c.index >= IniParameterScalars)
                        return Reject(c.source, "Native parameter index is outside the complete parameter image");
                    if (!ExpressionOf(c.expressions[0], c.source, mask, true)) return false;
                    native = true; break;
                case CommandOp::StoreBuffer:
                    if (c.sourceTarget.kind != TargetKind::Resource) return Reject(c.source,"Native store requires a private buffer");
                    native = true; break;
                case CommandOp::ClearBuffer:
                    if (physical != Phase::Post || c.sourceTarget.kind != TargetKind::Resource)
                        return Reject(c.source,"Native buffer clear requires the actual POST");
                    native = true; break;
                case CommandOp::ClearTarget:
                    if (!targetPost || c.sourceTarget.kind != TargetKind::Resource)
                        return Reject(c.source, "Native clear requires the actual POST and a private target alias");
                    native = true; break;
                case CommandOp::ReferenceConstantIdentity:
                    if (physical != Phase::Post || phase != Phase::Post || (c.sourceTarget.kind != TargetKind::Resource &&
                        c.sourceTarget.kind != TargetKind::Null))
                        return Reject(c.source, "APMI constant identity rollover requires native Present POST");
                    break;
                case CommandOp::Reference:
                {
                    const auto mouseSlot = [](Target t) { return (t.kind == TargetKind::VertexTexture || t.kind == TargetKind::PixelTexture) &&
                        (t.index == 100 || t.index == 101); };
                    if (!((mousePre && ((c.destination.kind == TargetKind::Resource && mouseSlot(c.sourceTarget)) ||
                          (mouseSlot(c.destination) && (c.sourceTarget.kind == TargetKind::Resource || c.sourceTarget.kind == TargetKind::Null)) ||
                          ((c.destination.kind == TargetKind::RenderTarget || c.destination.kind == TargetKind::DepthTarget) && c.sourceTarget.kind == TargetKind::Null))) ||
                          (backbufferPre && c.destination == Target{TargetKind::PixelTexture, 100} &&
                           (c.sourceTarget.kind == TargetKind::Resource || c.sourceTarget.kind == TargetKind::Null)) ||
                          (parameterPre && c.destination.kind == TargetKind::Resource &&
                           (c.sourceTarget.kind == TargetKind::Resource || c.sourceTarget.kind == TargetKind::Null)) ||
                          (overlayPre && c.destination.kind == TargetKind::PixelTexture && c.destination.index >= 20 &&
                           c.destination.index <= 23 && (c.sourceTarget.kind == TargetKind::Resource || c.sourceTarget.kind == TargetKind::Null)) ||
                          (overlayPre && (c.destination.kind == TargetKind::RenderTarget || c.destination.kind == TargetKind::DepthTarget) &&
                           c.sourceTarget.kind == TargetKind::Null)))
                        return Reject(c.source, "Native PRE requires custom aliases, overlay t20..23, or explicit null outputs");
                    native = true; break;
                }
                case CommandOp::BackbufferViewport:
                    if (!(overlayPre || mousePre) || !(c.destination == Target{TargetKind::RenderTarget, 0}))
                        return Reject(c.source, "Backbuffer viewport requires native overlay PRE");
                    native = true; break;
                case CommandOp::BackbufferDraw:
                    if (!backbufferPre || p.kind != ProgramKind::BackbufferShader || c.index >= plan.BackbufferShaders().size())
                        return Reject(c.source, "Backbuffer draw requires native PRE");
                    native = true; break;
                case CommandOp::MouseDraw:
                    if (!mousePre || (p.kind != ProgramKind::SoftwareMouse && p.kind != ProgramKind::SoftwareMouseBW))
                        return Reject(c.source, "Mouse draw requires its original native PRE scope");
                    native = true; break;
                case CommandOp::DebugOverlay:
                    if (!overlayPre || c.index >= plan.DebugOverlays().size())
                        return Reject(c.source, "Debug overlay requires real backbuffer native PRE");
                    native = true; break;
                case CommandOp::FormatText:
                    if (!gpuPre || c.index >= plan.FormatTexts().size()) return Reject(c.source, "Unsupported native compute stage");
                    native = true; break;
                case CommandOp::RenderText:
                    if (!gpuPre || c.index >= plan.RenderTexts().size()) return Reject(c.source, "Unsupported native text draw stage");
                    native = true; break;
                default:
                    return Reject(c.source, "Unsupported required native command or GPU stage");
                }
            }
            state = 2; return true;
        }
    } check{plan, failure, std::vector<std::array<std::uint8_t, 4>>(plan.Programs().size()),
             std::vector<std::array<std::uint16_t, 4>>(plan.Programs().size())};
    required = {}; if (compute) *compute = false;
    if (!check.Visit(program, Phase::Pre, Phase::Pre, 0) || !check.Visit(program, Phase::Post, Phase::Post, 0)) return false;
    required[0] = check.uses[program][0]; required[1] = check.uses[program][3];
    if (compute) *compute = check.native;
    return true;
}

struct CommandState::Storage
{
    struct CachedBinding { Binding value; std::uint64_t epoch = 0; };
    struct CachedParameter { float value = 0; std::uint64_t epoch = 0; };
    enum class FrameKind : std::uint8_t { Program, Run, Check };
    enum class ScopeKind : std::uint8_t { None, Raster, Mouse, Blend };
    struct Frame
    {
        FrameKind kind = FrameKind::Program;
        ScopeKind scope = ScopeKind::None;
        Id program = InvalidId;
        Phase phase = Phase::Pre;
        unsigned depth = 0, step = 0;
        std::uint32_t pc = 0, next = 0, count = 0;
        bool paired = false, savedBackbuffer = false;
        Target savedThis;
        const MatchQuery* savedCallback = nullptr;
        MatchQuery query;
        std::array<Binding, 9> outputs{};
    };
    std::vector<Frame> frames;
    std::vector<CachedBinding> mousePipelines;
    std::size_t frameCount = 0;
    bool drawActive = false, drawOrdered = false, drawFinal = false, effectBoundary = false;
    bool requirePackageCheck = false, packageCheckReached = false;
    bool nativeReturnDependency = false;
    std::uint32_t rootCursor = 0, batchStart = 0;
    Id requiredDrawProgram = InvalidId;
    std::array<OverrideRequirement, MaxOverrideRequirements> drawRequirements{};

    enum class JournalSlot : std::uint8_t { Variable, Resource, ConstantIdentity };
    struct Journal
    {
        Id index = 0;
        JournalSlot slot = JournalSlot::Variable;
        bool known = false;
        float value = 0;
        Binding binding;
        std::uint64_t identity = 0;
    };
    std::shared_ptr<const Plan> plan;
    std::vector<float> variables;
    std::vector<float> presentPre; // allocated with the immutable plan
    struct KeyCursor { int position = -1; bool previous = false, holding = false; };
    std::vector<KeyCursor> keyCursors, keyScratch;
    struct HeldVariable { float saved = 0; unsigned owners = 0; };
    std::vector<HeldVariable> heldVariables, heldScratch;
    const NativePresentValues* nativeValues = nullptr;
    std::uint32_t presentPreInstructions = 0;
    std::vector<Binding> resources;
    std::vector<std::uint64_t> constantIdentities;
    struct CachedConstantIdentity { std::uint64_t object = 0, epoch = 0; };
    std::vector<CachedConstantIdentity> constantBindings;
    std::vector<std::uint8_t> resourceKnown;
    std::vector<std::uint64_t> variableEpoch, resourceEpoch, programEpoch;
    std::array<CachedBinding, PipelineSlots> pipeline{};
    std::vector<CachedParameter> parameters;
    IniParameterImage committedParameters{};
    std::uint64_t parameterRevision = 1;
    std::vector<Journal> journal;
    std::vector<Action> actions;
    std::vector<float> expressionStack;
    std::vector<Id> matchStack;
    std::vector<ProgramInvocation> invocation;
    std::vector<Id> backupAliases;
    std::vector<std::uint64_t> backupEpoch;
    struct OriginalMetadata { Binding value; std::uint64_t epoch = 0; bool noCandidates = false; };
    std::array<OriginalMetadata, 128> originalPixelMetadata{};
    std::array<OriginalMetadata, 32> originalVertexMetadata{};
    OriginalMetadata originalIndexMetadata{};
    std::uint32_t journalCount = 0, actionCount = 0, instructions = 0, invocationCount = 0;
    std::uint64_t epoch = 0;
    bool pending = false, skip = false, open = false, postAccepted = false, combined = false;
    bool purePresent = false, presentOpen = false, nativeCompute = false, nativePending = false;
    Phase physicalPhase = Phase::Pre;
    bool nativeBackbuffer = false;
    DrawContext draw{}, invocationDraw{};
    const CommandQueries* queries = nullptr;
    const OverrideRequirement* requiredOverrides = nullptr; // synchronous PrepareDraw only
    std::uint32_t requiredOverrideCount = 0;
    const std::uint8_t* observationPrograms = nullptr; // synchronous original-tape guard
    const std::uint8_t* selectionPrograms = nullptr; // load-owned callback authority
    Id selectedShader = InvalidId;
    const MatchQuery* callbackQuery = nullptr; // original binding of this Check, before sibling edits
    std::array<bool, MaxOverrideRequirements> overrideReached{};
    PrepareResult result;

    explicit Storage(std::shared_ptr<const Plan> p) : plan(std::move(p))
    {
        if (!plan) throw std::invalid_argument("CommandState requires a compiled Plan");
        const auto& limits = plan->Limits();
        variables.reserve(plan->Variables().size());
        for (const auto& v : plan->Variables()) variables.push_back(v.initial);
        presentPre.resize(variables.size());
        keyCursors.resize(plan->KeyCycles().size()); keyScratch.resize(keyCursors.size());
        if (std::any_of(plan->KeyCycles().begin(), plan->KeyCycles().end(),
                        [](const auto& key) { return key.mode == KeyMode::Hold; }))
        {
            heldVariables.resize(variables.size()); heldScratch.resize(variables.size());
        }
        resources.resize(plan->Resources().size()); resourceKnown.resize(resources.size());
        if (plan->Touches().apmiConstantIdentity)
        {
            constantIdentities.resize(resources.size());
            constantBindings.resize(2 * ConstantBufferSlots);
        }
        for (std::size_t i = 0; i < resources.size(); ++i)
            resourceKnown[i] = plan->Resources()[i].InitiallyNull();
        variableEpoch.resize(variables.size()); resourceEpoch.resize(resources.size());
        parameters.resize(ParameterSlots);
        for (const auto& initial : plan->InitialParameters())
            committedParameters[initial.scalar] = initial.value;
        journal.resize(variables.size() + resources.size());
        actions.resize(limits.actions); expressionStack.resize(limits.expressionStack);
        matchStack.resize(static_cast<std::size_t>(limits.callDepth) * limits.matchesPerCheck);
        frames.resize(static_cast<std::size_t>(limits.callDepth) * 2 + 1);
        mousePipelines.resize(static_cast<std::size_t>(limits.callDepth) * PipelineSlots);

        invocation.resize(limits.matchesPerCheck);
        backupAliases.reserve(resources.size()); backupEpoch.resize(resources.size());
        programEpoch.resize(plan->Programs().size());
    }
    bool Error(ExecutionError error) noexcept { result.error = error; return false; }
    bool UnknownBinding(Target target) noexcept
    {
        result.failedBinding = target;
        return Error(ExecutionError::UnknownBinding);
    }
    void ReachedOverride(Id program, Target target, Binding binding, Phase phase) noexcept
    {
        if (physicalPhase != Phase::Pre || phase != Phase::Pre) return;
        for (std::uint32_t i = 0; i < requiredOverrideCount; ++i)
        {
            const auto& r = requiredOverrides[i]; const auto& b = r.binding;
            if (r.program == program && r.target == target && b.object == binding.object &&
                b.view == binding.view && b.generation == binding.generation &&
                b.stride == binding.stride && b.offset == binding.offset &&
                b.format == binding.format && b.byteSize == binding.byteSize)
                overrideReached[i] = true;
        }
    }
    bool Tick() noexcept
    {
        if (instructions >= plan->Limits().instructions) return Error(ExecutionError::InstructionLimit);
        ++instructions; return true;
    }
    Target ResolveThis(Target target) const noexcept
    {
        return target.kind == TargetKind::This ? draw.thisTarget : target;
    }
    bool ConstantIdentityAlias(Id index) const noexcept
    { return index < constantIdentities.size() && plan->Resources()[index].constantIdentity; }
    bool ApmiConstantDraw() const noexcept
    {
        return drawActive && !drawOrdered && requirePackageCheck && packageCheckReached && callbackQuery &&
            physicalPhase == Phase::Pre && result.phase == Phase::Pre && ApmiSkinIndexed(draw);
    }
    bool ConstantIdentityOf(Target target, std::uint64_t& value) noexcept
    {
        if (target.kind == TargetKind::Null) { value = 0; return true; }
        if (target.kind == TargetKind::Resource && ConstantIdentityAlias(target.index))
        { value = constantIdentities[target.index]; return true; }
        if (!IsRasterConstant(target) || target.index >= ConstantBufferSlots || constantBindings.empty() || !ApmiConstantDraw())
            return UnknownBinding(target);
        auto& cached = constantBindings[(target.kind == TargetKind::PixelConstant ? ConstantBufferSlots : 0) + target.index];
        if (cached.epoch != epoch)
        {
            if (!queries->readConstantIdentity || !queries->readConstantIdentity(queries->context, target, cached.object) || cached.object == UINT64_MAX)
                return UnknownBinding(target);
            cached.epoch = epoch;
        }
        value = cached.object; return true;
    }
    bool ObjectBinding(Target target, Binding& binding) noexcept
    {
        target = ResolveThis(target);
        binding = {};
        if (target.kind == TargetKind::Null) return true;
        if (target.kind == TargetKind::Resource && ConstantIdentityAlias(target.index))
        { binding.object = constantIdentities[target.index]; return true; }
        if (IsRasterConstant(target)) return ConstantIdentityOf(target, binding.object);
        return MetadataBinding(target, binding);
    }
    bool ObjectIdentityOf(Target target, std::uint64_t& value) noexcept
    {
        Binding binding;
        if (!ObjectBinding(target, binding)) return false;
        if (binding.IsOriginalBinding()) return UnknownBinding(ResolveThis(target));
        value = binding.object;
        return true;
    }
    bool BindingOf(Target target, Binding& binding) noexcept
    {
        target = ResolveThis(target);
        if (target.kind == TargetKind::Null) { binding = {}; return true; }
        if (target.kind == TargetKind::Resource)
        {
            if (target.index >= resources.size() || !resourceKnown[target.index] || ConstantIdentityAlias(target.index)) return UnknownBinding(target);
            binding = resources[target.index]; return true;
        }
        const auto index = PipelineSlot(target);
        if (index == PipelineSlots) return UnknownBinding(target);
        auto& cached = pipeline[index];
        if (cached.epoch != epoch)
        {
            if (!queries->readBinding) return Error(ExecutionError::QueryUnavailable);
            if (!queries->readBinding(queries->context, target, cached.value)) return UnknownBinding(target);
            cached.epoch = epoch;
        }
        binding = cached.value; return true;
    }
    void SaveVariable(Id index) noexcept
    {
        if (physicalPhase == Phase::Post) nativeReturnDependency = true;
        if (variableEpoch[index] == epoch) return;
        variableEpoch[index] = epoch;
        auto& saved = journal[journalCount++];
        saved.index = index; saved.slot = JournalSlot::Variable; saved.value = variables[index];
    }
    void SaveResource(Id index) noexcept
    {
        if (resourceEpoch[index] == epoch) return;
        resourceEpoch[index] = epoch;
        auto& saved = journal[journalCount++];
        saved.index = index; saved.slot = JournalSlot::Resource; saved.binding = resources[index]; saved.known = resourceKnown[index] != 0;
    }
    void SetConstantIdentity(Id index, std::uint64_t object) noexcept
    {
        if (resourceEpoch[index] != epoch)
        {
            resourceEpoch[index] = epoch;
            auto& saved = journal[journalCount++];
            saved.index = index; saved.slot = JournalSlot::ConstantIdentity; saved.identity = constantIdentities[index];
        }
        constantIdentities[index] = object;
    }
    void Rollback() noexcept
    {
        while (journalCount)
        {
            const auto& saved = journal[--journalCount];
            switch (saved.slot)
            {
            case JournalSlot::Variable: variables[saved.index] = saved.value; break;
            case JournalSlot::Resource: resources[saved.index] = saved.binding; resourceKnown[saved.index] = saved.known; break;
            case JournalSlot::ConstantIdentity: constantIdentities[saved.index] = saved.identity; break;
            }
        }
    }
    bool ActionOf(Action action) noexcept
    {
        if (actionCount == actions.size()) return Error(ExecutionError::ActionLimit);
        action.program = result.program; action.command = result.command; action.phase = result.phase;
        actions[actionCount++] = action;
        switch (action.op)
        {
        case ActionOp::CopyDepth: case ActionOp::CopyBuffer: case ActionOp::ClearTarget:
        case ActionOp::Draw: case ActionOp::DrawIndexed: case ActionOp::DrawIndexedInstanced:
        case ActionOp::OriginalDrawBoundary: case ActionOp::DebugOverlay:
        case ActionOp::FormatText: case ActionOp::RenderText: case ActionOp::MouseDraw: case ActionOp::BackbufferDraw:
        case ActionOp::Compute: case ActionOp::ClearBuffer:
        case ActionOp::ApmiMaterialCapture: case ActionOp::ApmiMaterialBegin: case ActionOp::ApmiMaterialEnd:
            effectBoundary = true; break;
        default: break;
        }
        return true;
    }
    bool ApmiSkinDraw() const noexcept
    {
        return plan->Touches().apmiSkin && ApmiSkinIndexed(draw) &&
            !purePresent && !drawOrdered && physicalPhase == Phase::Pre;
    }
    bool SetBinding(Target target, Binding binding, bool rawView = false) noexcept
    {
        target = ResolveThis(target);
        if (IsComputeBinding(target) && draw.physicalCall != PhysicalDrawCall::Dispatch &&
            (!ApmiSkinDraw() || ApmiSkinSlot(target) == ApmiSkinSlots || result.program >= plan->Programs().size() ||
             plan->Programs()[result.program].kind != ProgramKind::Compute)) return UnknownBinding(target);
        if (target.kind == TargetKind::Resource)
        {
            if (target.index >= resources.size() || ConstantIdentityAlias(target.index)) return UnknownBinding(target);
            Action action; action.op = ActionOp::SetResource; action.destination = target;
            // The persistent owner never receives the draw-local capability.
            action.binding = binding.IsOriginalBinding() ? Binding{} : binding;
            const auto previous = resources[target.index];
            action.previous = previous.IsOriginalBinding() ? Binding{} : previous;
            if (!ActionOf(action)) return false;
            if (binding.IsOriginalBinding() && backupEpoch[target.index] != epoch)
            {
                backupEpoch[target.index] = epoch;
                backupAliases.push_back(target.index);
            }
            SaveResource(target.index); resources[target.index] = binding; resourceKnown[target.index] = true;
            return true;
        }
        if (binding.IsOriginalBinding() && (binding.view != target.index + 1ull ||
            !((target.kind == TargetKind::PixelTexture && binding.IsOriginalPixel()) ||
              (target.kind == TargetKind::VertexBuffer && binding.IsOriginalVertex()) ||
              (target.kind == TargetKind::IndexBuffer && binding.IsOriginalIndex()) ||
              (target.kind == TargetKind::ComputeTexture && binding.IsOriginalComputeSrv() && draw.physicalCall == PhysicalDrawCall::Dispatch) ||
              (target.kind == TargetKind::ComputeOutput && binding.IsOriginalComputeUav() && draw.physicalCall == PhysicalDrawCall::Dispatch))))
            return UnknownBinding(target);
        const auto index = PipelineSlot(target);
        if (index == PipelineSlots || target.kind == TargetKind::VertexShader || target.kind == TargetKind::PixelShader)
            return UnknownBinding(target);
        const bool output = target.kind == TargetKind::RenderTarget || target.kind == TargetKind::DepthTarget;
        if (output && binding.object)
        {
            Binding typed;
            if (!queries->outputReference || !queries->outputReference(queries->context, binding,
                target.kind == TargetKind::DepthTarget, typed)) return UnknownBinding(target);
            binding = typed;
        }
        Action action;
        action.op = output ? ActionOp::BindOutput : ActionOp::Bind;
        action.destination = target; action.binding = binding; action.rawView = rawView;
        if (!ActionOf(action)) return false;
        pipeline[index] = {binding, epoch};
        if (output && target.kind == TargetKind::RenderTarget && !target.index) nativeBackbuffer = false;
        return true;
    }
    bool ParameterOf(Id index, float& value) noexcept
    {
        nativeReturnDependency = true;
        if (index >= parameters.size()) return Error(ExecutionError::UnknownParameter);
        auto& cached = parameters[index];
        if (cached.epoch != epoch)
        {
            cached.value = committedParameters[index];
            cached.epoch = epoch;
        }
        value = cached.value; return true;
    }
    void CommitParameters() noexcept
    {
        bool written = false;
        for (unsigned i = drawActive ? batchStart : 0; i < actionCount; ++i)
            if (actions[i].op == ActionOp::SetParameter)
            { committedParameters[actions[i].parameter] = actions[i].value; written = true; }
        if (written) ++parameterRevision; // SetParameter refuses exhausted revisions
    }
    bool MetadataBinding(Target target, Binding& binding, bool* noCandidates = nullptr) noexcept
    {
        target=ResolveThis(target);
        if (target.kind==TargetKind::Resource) return BindingOf(target,binding);
        const auto slot=PipelineSlot(target);
        if (slot>=pipeline.size()) return UnknownBinding(target);
        if (pipeline[slot].epoch==epoch)
        {
            binding=pipeline[slot].value;
            if (!binding.IsOriginalBinding()) return true;
            if ((binding.IsOriginalComputeSrv() && target.kind == TargetKind::ComputeTexture) ||
                (binding.IsOriginalComputeUav() && target.kind == TargetKind::ComputeOutput)) return true;
            const OriginalMetadata* original = nullptr;
            if (binding.IsOriginalVertex() && target.kind == TargetKind::VertexBuffer && target.index < originalVertexMetadata.size())
                original = &originalVertexMetadata[target.index];
            else if (binding.IsOriginalIndex() && target.kind == TargetKind::IndexBuffer && target.index == 0)
                original = &originalIndexMetadata;
            else if (binding.IsOriginalPixel() && target.kind == TargetKind::PixelTexture && target.index < originalPixelMetadata.size())
                original = &originalPixelMetadata[target.index];
            else
                return UnknownBinding(target);
            if (original->epoch != epoch) return UnknownBinding(target);
            if (original->noCandidates)
            {
                if (!noCandidates) return UnknownBinding(target);
                *noCandidates = true;
                return true;
            }
            binding = original->value; return true;
        }
        const bool found = noCandidates && queries->readCheckBinding ?
            queries->readCheckBinding(queries->context, target, binding, *noCandidates) :
            queries->readMetadataBinding && queries->readMetadataBinding(queries->context, target, binding);
        if (!found)
            return UnknownBinding(target);
        return true; // do not populate the content-authorized BindingOf cache
    }
    bool Evaluate(Id id, float& value) noexcept
    {
        if (id >= plan->Expressions().size()) return Error(ExecutionError::InvalidExpression);
        const auto& expression = plan->Expressions()[id];
        std::size_t size = 0;
        for (const auto& token : expression.code)
        {
            if (purePresent && DrawExpressionOperand(token.op) &&
                !(nativeCompute && (token.op == ExprOp::Parameter ||
                    (token.op == ExprOp::Filter && token.target.kind == TargetKind::Resource))))
                return Error(ExecutionError::UnsupportedPresent);
            if (!Tick()) return false;
            if (ExpressionOperand(token.op))
            {
                if (size == expressionStack.size()) return Error(ExecutionError::InvalidExpression);
                float v = 0;
                switch (token.op)
                {
                case ExprOp::Literal: v = token.literal; break;
                case ExprOp::Variable:
                    if (token.index >= variables.size()) return Error(ExecutionError::InvalidExpression);
                    v = variables[token.index]; break;
                case ExprOp::Parameter: if (!ParameterOf(token.index, v)) return false; break;
                case ExprOp::Filter:
                {
                    Binding binding;
                    const auto target = ResolveThis(token.target);
                    // Filter predicates identify the original game resource but
                    // do not rebind or read its contents. A PS/VS SRV may have
                    // an authenticated creation hash while its normal binding
                    // lease is unavailable after a write. Use the metadata-only
                    // getter for that query; executable operations keep the
                    // stricter BindingOf ownership contract.
                    const bool vertexFilter = requirePackageCheck && ApmiSkinDraw() && target.kind == TargetKind::VertexBuffer;
                    const bool metadata = queries->readMetadataBinding &&
                        (target.kind == TargetKind::VertexBuffer || target.kind == TargetKind::IndexBuffer ||
                         target.kind == TargetKind::PixelTexture || target.kind == TargetKind::VertexTexture ||
                         IsComputeBinding(target));
                    bool noCandidates = false;
                    if (!(metadata ? MetadataBinding(target, binding, vertexFilter ? nullptr : &noCandidates) :
                        BindingOf(target, binding))) return false;
                    if (noCandidates) v = 0.0f;
                    else if (!binding.object) v = -0.0f; // upstream's known-null marker
                    else
                    {
                        if (!queries->filterIndex) return Error(ExecutionError::QueryUnavailable);
                        const MatchQuery query{target, binding, &draw};
                        if (!queries->filterIndex(queries->context, *plan, query, v))
                        {
                            result.failedBinding = target;
                            return Error(ExecutionError::UnknownFilter);
                        }
                    }
                    break;
                }
                case ExprOp::ResourceProperty:
                {
                    Binding binding;
                    const auto target = ResolveThis(token.target);
                    const auto property = static_cast<ResourceProperty>(token.index);
                    if (!MetadataBinding(target, binding)) return Error(ExecutionError::QueryUnavailable);
                    if (property == ResourceProperty::Format &&
                        (target.kind == TargetKind::RenderTarget || target.kind == TargetKind::DepthTarget))
                    {
                        if (binding == Binding{}) v = -2.0f;
                        else if (binding.object && !binding.IsOriginalBinding() && binding.generation && binding.view && binding.format)
                            v = static_cast<float>(binding.format);
                        else return UnknownBinding(target);
                    }
                    else if (property == ResourceProperty::Size &&
                             (target.kind == TargetKind::VertexBuffer || target.kind == TargetKind::IndexBuffer ||
                              IsComputeBinding(target) || target.kind == TargetKind::Resource))
                    {
                        v = binding.object ? static_cast<float>(binding.byteSize) : 0.0f;
                    }
                    else if (property == ResourceProperty::Offset &&
                             (target.kind == TargetKind::VertexBuffer || target.kind == TargetKind::IndexBuffer))
                    {
                        v = binding.object ? static_cast<float>(binding.offset) : 0.0f;
                    }
                    else if (property == ResourceProperty::Stride && target.kind == TargetKind::VertexBuffer)
                    {
                        v = binding.object ? static_cast<float>(binding.stride) : 0.0f;
                    }
                    else if (property == ResourceProperty::Format && target.kind == TargetKind::IndexBuffer)
                    {
                        v = binding.object ? static_cast<float>(binding.format) : 0.0f;
                    }
                    else if (!queries->resourceProperty || !queries->resourceProperty(queries->context, target, binding, property, v))
                        return Error(ExecutionError::QueryUnavailable);
                    break;
                }
                case ExprOp::ObjectIdentityTruthy:
                {
                    Binding binding;
                    if (!ObjectBinding(token.target, binding)) return false;
                    v = binding.object != 0 ? 1.0f : 0.0f;
                    break;
                }
                case ExprOp::ConstantIdentityTest:
                {
                    if (token.index >= plan->ConstantIdentityTests().size()) return Error(ExecutionError::InvalidExpression);
                    const auto& test = plan->ConstantIdentityTests()[token.index];
                    const bool isConst = IsRasterConstant(test.left) || IsRasterConstant(test.right) ||
                        (test.left.kind == TargetKind::Resource && ConstantIdentityAlias(test.left.index)) ||
                        (test.right.kind == TargetKind::Resource && ConstantIdentityAlias(test.right.index));
                    std::uint64_t left = 0, right = 0;
                    if (isConst)
                    {
                        if (!ApmiConstantDraw()) return Error(ExecutionError::InvalidExpression);
                        if (!ConstantIdentityOf(test.left, left) || !ConstantIdentityOf(test.right, right)) return false;
                    }
                    else
                    {
                        if (!ObjectIdentityOf(test.left, left) || !ObjectIdentityOf(test.right, right)) return false;
                    }
                    v = (left == right) == test.equal ? 1.0f : 0.0f; break;
                }
                case ExprOp::FirstIndex: v = static_cast<float>(draw.firstIndex); break;
                case ExprOp::IndexCount: v = static_cast<float>(draw.indexCount); break;
                case ExprOp::VertexCount: v = static_cast<float>(draw.vertexCount); break;
                case ExprOp::InstanceCount: v = draw.instanced ? static_cast<float>(draw.instanceCount) : 0.0f; break;
                // Fixed XXMI DrawCallInfo stores BaseVertexLocation in unsigned
                // FirstVertex; expression conversion preserves that behavior.
                // from_caller below separately retains the exact signed INT.
                case ExprOp::FirstVertex: v = static_cast<float>(draw.drawIndexed ? static_cast<std::uint32_t>(draw.baseVertex) : draw.firstVertex); break;
                case ExprOp::FirstInstance: v = static_cast<float>(draw.firstInstance); break;
                case ExprOp::ThreadGroupCountX: v = static_cast<float>(draw.groups[0]); break;
                case ExprOp::ThreadGroupCountY: v = static_cast<float>(draw.groups[1]); break;
                case ExprOp::ThreadGroupCountZ: v = static_cast<float>(draw.groups[2]); break;
                case ExprOp::DrawType:
                    if (!PhysicalDrawType(draw, v)) return Error(ExecutionError::QueryUnavailable);
                    break;
                case ExprOp::NativeValue:
                    if (token.index >= static_cast<Id>(NativeValue::Count)) return Error(ExecutionError::QueryUnavailable);
                    if (purePresent)
                    {
                        if (!nativeValues) return Error(ExecutionError::QueryUnavailable);
                        const auto operand = static_cast<NativeValue>(token.index);
                        const bool outputOperand = operand == NativeValue::RenderTargetWidth || operand == NativeValue::RenderTargetHeight;
                        const auto& outputSlot = pipeline[PipelineSlot({TargetKind::RenderTarget, 0})];
                        if (!(outputOperand && (nativeBackbuffer || (outputSlot.epoch == epoch && !outputSlot.value.object))) &&
                            !nativeValues->Has(NativeValueBit(operand))) return Error(ExecutionError::QueryUnavailable);
                        if (operand == NativeValue::RenderTargetWidth || operand == NativeValue::RenderTargetHeight)
                        {
                            if (nativeBackbuffer)
                            {
                                const auto resolution = operand == NativeValue::RenderTargetWidth ? NativeValue::ResolutionWidth : NativeValue::ResolutionHeight;
                                if (!nativeValues->Has(NativeValueBit(resolution))) return Error(ExecutionError::QueryUnavailable);
                                v = nativeValues->values[static_cast<Id>(resolution)];
                            }
                            else if (pipeline[PipelineSlot({TargetKind::RenderTarget, 0})].epoch == epoch &&
                                !pipeline[PipelineSlot({TargetKind::RenderTarget, 0})].value.object) v = -1.0f;
                            else v = nativeValues->values[token.index];
                        }
                        else v = nativeValues->values[token.index];
                    }
                    else
                    {
                        Binding output;
                        const auto operand = static_cast<NativeValue>(token.index);
                        if ((operand == NativeValue::RenderTargetWidth || operand == NativeValue::RenderTargetHeight) &&
                            !BindingOf({TargetKind::RenderTarget, 0}, output)) return false;
                        if (!queries->nativeValue || !queries->nativeValue(queries->context, operand, output, v))
                            return Error(ExecutionError::QueryUnavailable);
                    }
                    if (!std::isfinite(v)) return Error(ExecutionError::InvalidExpression);
                    break;
                default: return Error(ExecutionError::InvalidExpression);
                }
                expressionStack[size++] = v;
            }
            else if (token.op <= ExprOp::Not)
            {
                if (!size || !detail::Unary(token.op, expressionStack[size - 1])) return Error(ExecutionError::InvalidExpression);
            }
            else
            {
                if (size < 2) return Error(ExecutionError::InvalidExpression);
                const float rhs = expressionStack[--size];
                if (!detail::Binary(token.op, expressionStack[size - 1], rhs)) return Error(ExecutionError::InvalidExpression);
            }
        }
        if (size != 1) return Error(ExecutionError::InvalidExpression);
        value = expressionStack[0]; return true;
    }
    bool SelectedCallback(Id id, Phase phase, unsigned depth, bool fromCheck) noexcept
    {
        if (!selectionPrograms || (selectionPrograms[id] & (SelectDependency | SelectPassive))) return true;
        const auto flags = selectionPrograms[id];
        const auto* spec = plan->OverrideForProgram(id);
        if (!spec) return false; // e.g. an unselected package ShaderRegex
        if (flags & SelectPackageDispatch)
            return drawActive && !depth && !fromCheck && draw.physicalCall == PhysicalDrawCall::Dispatch &&
                spec->shader && spec->matchKind == OverrideMatchKind::Hash;
        if (flags & SelectPackageRasterCheck)
            return drawActive && requirePackageCheck && !depth && !fromCheck && ApmiSkinIndexed(draw) &&
                spec->shader && spec->matchKind == OverrideMatchKind::Hash;
        if (flags & SelectPackageRasterShader)
        {
            if (!drawActive || !requirePackageCheck || depth || fromCheck ||
                draw.physicalCall == PhysicalDrawCall::Dispatch || !spec->shader ||
                spec->matchKind != OverrideMatchKind::Hash)
                return false;
            if (physicalPhase == Phase::Pre && phase == Phase::Pre) packageCheckReached = true;
            return true;
        }
        if (flags & SelectPackageCheck)
        {
            // The real Check query authenticated the current resource and draw
            // range. Nested checks may see a different binding than the probe
            // that brought this draw into the VM.
            if (!requirePackageCheck || !fromCheck || !callbackQuery || spec->shader ||
                spec->matchKind != OverrideMatchKind::Hash) return false;
            if (physicalPhase != Phase::Pre || phase != Phase::Pre) return programEpoch[id] == epoch;
            packageCheckReached = true;
            return true;
        }
        if (spec->shader)
        {
            // The selected original shader is the authority for its whole
            // compiler-admitted group. Other MOD shader callbacks stay gated.
            const auto* selected = plan->OverrideForProgram(selectedShader);
            return selected && selected->shader && selected->hash == spec->hash;
        }
        if (!(flags & (SelectExplicit | SelectSkipCompanion))) return false;
        for (std::uint32_t i = 0; i < requiredOverrideCount; ++i)
        {
            const auto& required = requiredOverrides[i];
            const auto* selected = plan->OverrideForProgram(required.program);
            if (!selected || !(required.target == draw.thisTarget) ||
                selected->hash != spec->hash ||
                (!(flags & SelectSkipCompanion) && required.program != id)) continue;
            // POST cleanup may see the replacement binding. Its authority is
            // the exact PRE Check already reached in this same transaction.
            if (physicalPhase == Phase::Post || phase == Phase::Post)
            { if (overrideReached[i]) return true; continue; }
            Binding binding;
            // Earlier ordered siblings may already have replaced the slot.
            // The Check's original exact query authorizes the whole sibling
            // set; never reclassify the new custom binding as the game input.
            if (callbackQuery && callbackQuery->target == required.target) binding = callbackQuery->binding;
            else if (!BindingOf(required.target, binding)) return false;
            const auto& original = required.binding;
            if (binding.object == original.object && binding.view == original.view &&
                binding.generation == original.generation && binding.stride == original.stride &&
                binding.offset == original.offset && binding.format == original.format &&
                binding.byteSize == original.byteSize) return true;
        }
        return false;
    }

    bool Push(const Frame& frame) noexcept
    {
        if (frameCount == frames.size()) return Error(ExecutionError::RecursionLimit);
        frames[frameCount++] = frame; return true;
    }
    bool EnterProgram(Id id, Phase phase, unsigned depth, bool fromCheck = false) noexcept
    {
        if (depth >= plan->Limits().callDepth) return Error(ExecutionError::RecursionLimit);
        if (id >= plan->Programs().size()) return Error(ExecutionError::InvalidProgram);
        if (!SelectedCallback(id, phase, depth, fromCheck))
        {
            result.program = id; result.command = 0; result.phase = phase;
            return Error(ExecutionError::UnselectedOverride);
        }
        if (observationPrograms && (!(observationPrograms[id] & ObservePacketProgram) ||
            (plan->Programs()[id].kind == ProgramKind::TextureOverride &&
             !(observationPrograms[id] & ObserveCpuResource))))
        {
            result.program = id; result.command = 0; result.phase = phase;
            return Error(ExecutionError::ObservationEffect);
        }
        programEpoch[id] = epoch; // actual reached entry, including a real Check
        if (purePresent && plan->Programs()[id].kind != ProgramKind::Present &&
            plan->Programs()[id].kind != ProgramKind::CommandList &&
            plan->Programs()[id].kind != ProgramKind::EmptyCustomShader &&
            !(nativeCompute && (plan->Programs()[id].kind == ProgramKind::FormatText ||
                plan->Programs()[id].kind == ProgramKind::RenderText || plan->Programs()[id].kind == ProgramKind::DebugOverlay ||
                plan->Programs()[id].kind == ProgramKind::BackbufferShader || plan->Programs()[id].kind == ProgramKind::SoftwareMouse || plan->Programs()[id].kind == ProgramKind::SoftwareMouseBW))) return Error(ExecutionError::UnsupportedPresent);

        Frame frame;
        frame.kind = FrameKind::Program; frame.program = id; frame.phase = phase; frame.depth = depth;
        return Push(frame);
    }
    bool Advance(bool yieldEffects = false) noexcept
    {
        effectBoundary = false;
        while (frameCount)
        {
            auto& frame = frames[frameCount - 1];
            if (frame.kind == FrameKind::Run)
            {
                if (frame.step == 0)
                {
                    frame.step = 1;
                    if (!EnterProgram(frame.program, frame.paired ? Phase::Pre : frame.phase, frame.depth + 1))
                        return false;
                    continue;
                }
                if (frame.step == 1 && frame.paired)
                {
                    frame.step = 2;
                    if (!EnterProgram(frame.program, Phase::Post, frame.depth + 1)) return false;
                    continue;
                }
                const auto& callee = plan->Programs()[frame.program];
                if (frame.scope == ScopeKind::Mouse)
                {
                    Action scope; scope.op = ActionOp::EndMouse; scope.debugOverlay = callee.mouse;
                    scope.raster = callee.kind == ProgramKind::SoftwareMouse ? 1u : 2u;
                    if (!ActionOf(scope)) return false;
                    const auto first = mousePipelines.begin() + static_cast<std::size_t>(frame.depth) * PipelineSlots;
                    std::copy(first, first + PipelineSlots, pipeline.begin());
                    nativeBackbuffer = frame.savedBackbuffer;
                }
                else if (frame.scope == ScopeKind::Raster)
                {
                    Action scope; scope.op = ActionOp::EndRasterCustom; scope.raster = callee.raster;
                    if (!ActionOf(scope)) return false;
                    for (unsigned i = 0; i < frame.outputs.size(); ++i)
                    {
                        const Target target{i == 8 ? TargetKind::DepthTarget : TargetKind::RenderTarget,
                            i == 8 ? 0u : i};
                        pipeline[PipelineSlot(target)] = {frame.outputs[i], epoch};
                    }
                }
                else if (frame.scope == ScopeKind::Blend)
                {
                    Action scope; scope.op = ActionOp::EndBlendCustom; scope.blendState = callee.blendState;
                    if (!ActionOf(scope)) return false;
                }
                --frameCount; continue;
            }
            if (frame.kind == FrameKind::Check)
            {
                if (frame.next == frame.count)
                {
                    if (frame.paired && frame.phase == Phase::Pre)
                    { frame.phase = Phase::Post; frame.next = 0; continue; }
                    draw.thisTarget = frame.savedThis; callbackQuery = frame.savedCallback;
                    --frameCount; continue;
                }
                const auto offset = static_cast<std::size_t>(frame.depth) * plan->Limits().matchesPerCheck;
                const Id id = matchStack[offset + frame.next++];
                ReachedOverride(id, frame.query.target, frame.query.binding, frame.phase);
                if (!EnterProgram(id, frame.phase, frame.depth + 1, true)) return false;
                continue;
            }
            const auto& commands = plan->Programs()[frame.program].commands[static_cast<unsigned>(frame.phase)];
            auto& pc = frame.pc;
            if (pc == commands.size()) { --frameCount; continue; }
            if (pc > commands.size()) return Error(ExecutionError::InvalidProgram);
            const auto phase = frame.phase;
            const auto depth = frame.depth;
            result.program = frame.program; result.command = pc; result.phase = phase;
            if (!Tick()) return false;
            const auto& command = commands[pc++];
            if (draw.physicalCall == PhysicalDrawCall::Dispatch &&
                (plan->Touches().apmiAttach || plan->Touches().genericCompute) &&
                (physicalPhase != Phase::Pre || phase != Phase::Pre) &&
                command.op != CommandOp::BranchFalse && command.op != CommandOp::Jump &&
                !(command.op == CommandOp::Run && !command.together))
                return Error(ExecutionError::InvalidPhase);
            if (purePresent && command.op != CommandOp::Assign && command.op != CommandOp::BranchFalse &&
                command.op != CommandOp::Jump && command.op != CommandOp::Run &&
                !(physicalPhase == Phase::Post && phase == Phase::Post && command.op == CommandOp::ReferenceConstantIdentity) &&
                !(nativeCompute && ((physicalPhase == Phase::Pre && (command.op == CommandOp::SetParameter ||
                    command.op == CommandOp::Reference || command.op == CommandOp::FormatText || command.op == CommandOp::RenderText ||
                    command.op == CommandOp::BackbufferDraw || command.op == CommandOp::DebugOverlay || command.op == CommandOp::BackbufferViewport || command.op == CommandOp::MouseDraw || command.op == CommandOp::StoreBuffer)) ||
                    (physicalPhase == Phase::Post && (command.op == CommandOp::ClearTarget || command.op == CommandOp::ClearBuffer ||
                        command.op == CommandOp::StoreBuffer || command.op == CommandOp::SetParameter)))))
                return Error(ExecutionError::UnsupportedPresent);
            float a = 0, b = 0, c = 0;
            switch (command.op)
            {
            case CommandOp::ApmiMaterialCapture:
            case CommandOp::ApmiMaterialBegin:
            case CommandOp::ApmiMaterialEnd:
            {
                if (!plan->Touches().apmiMaterial || !ApmiSkinDraw() || phase != Phase::Pre)
                    return Error(ExecutionError::InvalidPhase);
                const bool capture = command.op == CommandOp::ApmiMaterialCapture;
                Action action;
                action.apmiMaterial = command.index;
                if (capture)
                {
                    if (command.index >= plan->ApmiMaterialSnapshots().size()) return Error(ExecutionError::InvalidProgram);
                    action.op = ActionOp::ApmiMaterialCapture;
                }
                else
                {
                    if (command.index >= plan->ApmiMaterials().size()) return Error(ExecutionError::InvalidProgram);
                    action.op = command.op == CommandOp::ApmiMaterialBegin ? ActionOp::ApmiMaterialBegin : ActionOp::ApmiMaterialEnd;
                    action.constantSlot = plan->ApmiMaterials()[command.index].pixelSlot;
                    if (command.expressions[0] != InvalidId)
                    {
                        if (!Evaluate(command.expressions[0], a)) return false;
                        if (a == 0) break;
                        if (!Evaluate(command.expressions[1], b)) return false;
                        action.constantSlot = b != 0 ? 3 : 2;
                    }
                }
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::Assign:
                if (command.index >= variables.size()) return Error(ExecutionError::InvalidProgram);
                if (!Evaluate(command.expressions[0], a)) return false;
                SaveVariable(command.index); variables[command.index] = a;
                break;
            case CommandOp::Compute:
            {
                if (purePresent || command.index>=plan->Computes().size()) return Error(ExecutionError::UnsupportedPresent);
                const auto& spec=plan->Computes()[command.index];
                const bool nativeDispatch = draw.physicalCall == PhysicalDrawCall::Dispatch;
                const bool skin = spec.mode == ComputeMode::ApmiSkin;
                if (skin ? !ApmiSkinDraw() : ((spec.mode != ComputeMode::VertexFromIa) != nativeDispatch || (!nativeDispatch && !drawOrdered)))
                    return Error(ExecutionError::UnsupportedPresent);
                Action action; action.op=ActionOp::Compute; action.compute=command.index;
                if ((!nativeDispatch && !skin && (!BindingOf({TargetKind::Resource,spec.output},action.binding) ||
                    !MetadataBinding({TargetKind::VertexBuffer,spec.vertexSlot},action.previous))) ||
                    !Evaluate(command.expressions[0],a) || !Evaluate(command.expressions[1],b) || !Evaluate(command.expressions[2],c)) return false;
                if (!UnsignedDraw(a,action.count) || !UnsignedDraw(b,action.first) || !UnsignedDraw(c,action.instances) ||
                    !action.count || !action.first || !action.instances || action.count>65535 || action.first>65535 || action.instances>65535 ||
                    std::uint64_t(action.count)*action.first*action.instances>1048576) return Error(ExecutionError::InvalidDrawArguments);
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::ClearBuffer:
            {
                Action action; action.op=ActionOp::ClearBuffer;
                if (!BindingOf(command.sourceTarget,action.binding) || !action.binding.object || !ActionOf(action)) return false;
                break;
            }
            case CommandOp::StoreBuffer:
            {
                if ((!purePresent && !drawOrdered) || command.index>=variables.size() || !queries->readBufferScalar)
                    return Error(ExecutionError::QueryUnavailable);
                // GPU writers in this unsubmitted segment have no visible result.
                // Ordered draw continuations have already accepted each writer.
                for (unsigned n=drawActive ? batchStart : 0; n<actionCount; ++n)
                    if (actions[n].op!=ActionOp::SetParameter && actions[n].op!=ActionOp::SetResource)
                        return Error(ExecutionError::QueryUnavailable);
                Binding binding;
                if (!BindingOf(command.sourceTarget,binding) || !queries->readBufferScalar(queries->context,binding,command.constantFloat,a) ||
                    !std::isfinite(a)) return Error(ExecutionError::UnknownConstant);
                SaveVariable(command.index); variables[command.index]=a; break;
            }
            case CommandOp::StorePixelConstant:
                if (purePresent) return Error(ExecutionError::UnsupportedPresent);
                if (command.index >= variables.size()) return Error(ExecutionError::InvalidProgram);
                if (!queries->readPixelConstant) return Error(ExecutionError::QueryUnavailable);
                if (!queries->readPixelConstant(queries->context, command.constantSlot, command.constantFloat, a) ||
                    !std::isfinite(a)) return Error(ExecutionError::UnknownConstant);
                SaveVariable(command.index); variables[command.index] = a;
                break;
            case CommandOp::FormatText:
            {
                if (!purePresent || !nativeCompute || physicalPhase != Phase::Pre || command.index >= plan->FormatTexts().size())
                    return Error(ExecutionError::UnsupportedPresent);
                const auto& format = plan->FormatTexts()[command.index];
                Action action; action.op = ActionOp::FormatText; action.formatText = command.index;
                if (!BindingOf({TargetKind::Resource, format.text}, action.formatBindings[1])) return false;
                // Known-null is the source's legal no-dispatch branch, not a
                // fabricated resource or a claim of actual material/CS work.
                if (!action.formatBindings[1].object) break;
                if (!BindingOf({TargetKind::Resource, format.font}, action.formatBindings[0]) ||
                    !BindingOf({TargetKind::Resource, format.parameters}, action.formatBindings[2]) ||
                    !BindingOf({TargetKind::Resource, format.positions}, action.formatBindings[3]) || !ActionOf(action)) return false;
                break;
            }
            case CommandOp::BackbufferViewport:
            {
                if (!purePresent || !nativeCompute || physicalPhase != Phase::Pre || !plan->Touches().backbufferViewport)
                    return Error(ExecutionError::UnsupportedPresent);
                nativeBackbuffer = true;
                Action action; action.op = ActionOp::BackbufferViewport;
                action.destination = {TargetKind::RenderTarget, 0};
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::MouseDraw:
            {
                if (!purePresent || !nativeCompute || physicalPhase != Phase::Pre) return Error(ExecutionError::UnsupportedPresent);
                Action action; action.op = ActionOp::MouseDraw; action.raster = command.index;
                for (unsigned n = 0; n < 4; ++n)
                    if (!BindingOf({n < 2 ? TargetKind::VertexTexture : TargetKind::PixelTexture, 100 + n % 2}, action.overlayBindings[n])) return false;
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::BackbufferDraw:
            {
                if (!purePresent || !nativeCompute || physicalPhase != Phase::Pre || command.index >= plan->BackbufferShaders().size())
                    return Error(ExecutionError::UnsupportedPresent);
                Action action; action.op = ActionOp::BackbufferDraw; action.debugOverlay = command.index;
                if (!BindingOf({TargetKind::PixelTexture, 100}, action.binding) || !ActionOf(action)) return false;
                break;
            }
            case CommandOp::DebugOverlay:
            {
                if ((purePresent && (!nativeCompute || physicalPhase != Phase::Pre || !plan->Touches().backbufferViewport)) ||
                    command.index >= plan->DebugOverlays().size())
                    return Error(ExecutionError::InvalidProgram);
                Action action; action.op = ActionOp::DebugOverlay; action.debugOverlay = command.index;
                for (unsigned i = 0; i < action.overlayBindings.size(); ++i)
                    if (!BindingOf({TargetKind::PixelTexture, 20 + i}, action.overlayBindings[i])) return false;
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::RenderText:
            {
                if (!purePresent || !nativeCompute || physicalPhase != Phase::Pre || command.index >= plan->RenderTexts().size())
                    return Error(ExecutionError::UnsupportedPresent);
                const auto& render = plan->RenderTexts()[command.index];
                Action action; action.op = ActionOp::RenderText; action.renderText = command.index;
                if (!BindingOf({TargetKind::Resource, render.font}, action.renderBindings[0]) ||
                    !BindingOf({TargetKind::Resource, render.text}, action.renderBindings[1]) ||
                    !BindingOf({TargetKind::Resource, render.parameters}, action.renderBindings[2]) ||
                    !BindingOf({TargetKind::Resource, render.positions}, action.renderBindings[3])) return false;
                for (const auto& binding : action.renderBindings) if (!binding.object) return Error(ExecutionError::UnknownBinding);
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::UnbindVertexConstant:
            {
                // Actual Offset post-run reaches both logical callee phases.
                // Qualify the PHYSICAL boundary; never turn Present/PRE into a
                // draw cleanup or silently ignore the setter.
                if (purePresent || physicalPhase != Phase::Post) return Error(ExecutionError::InvalidPhase);
                if (command.index >= ConstantBufferSlots ||
                    !(plan->Touches().vertexConstantNulls & (std::uint32_t{1} << command.index)))
                    return Error(ExecutionError::InvalidProgram);
                Action action; action.op = ActionOp::UnbindVertexConstant; action.constantSlot = command.index;
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::SetParameter:
            {
                if (command.index >= parameters.size()) return Error(ExecutionError::InvalidProgram);
                if (parameterRevision == UINT64_MAX) return Error(ExecutionError::UnknownParameter);
                if (!Evaluate(command.expressions[0], a)) return false;
                if (!std::isfinite(a)) return Error(ExecutionError::InvalidExpression);
                Action action; action.op = ActionOp::SetParameter; action.parameter = command.index; action.value = a;
                if (!ActionOf(action)) return false;
                parameters[command.index] = {a, epoch};
                break;
            }
            case CommandOp::ClearTarget:
            {
                Binding binding;
                if (!BindingOf(command.sourceTarget, binding)) return false;
                if (!binding.object) break; // actual null is the upstream no-op
                Action action; action.op = ActionOp::ClearTarget; action.binding = binding;
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::CopyDescription:
            {
                const auto sourceTarget = ResolveThis(command.sourceTarget);
                const auto alias = ResolveThis(command.destination);
                if (purePresent || alias.kind != TargetKind::Resource ||
                    (sourceTarget.kind != TargetKind::RenderTarget && sourceTarget.kind != TargetKind::DepthTarget))
                    return Error(ExecutionError::UnknownBinding);
                Binding source, destination;
                if (!BindingOf(sourceTarget, source)) return false;
                if (!source.object)
                {
                    if (!command.unlessNull && !SetBinding(alias, {})) return false;
                    break;
                }
                if (!queries->copyDescription || !queries->copyDescription(queries->context, sourceTarget, source, alias.index, destination))
                    return UnknownBinding(sourceTarget);
                Action action; action.op = ActionOp::CopyDescription;
                action.destination = alias; action.binding = destination; action.previous = source;
                if (!ActionOf(action) || !SetBinding(alias, destination)) return false;
                break;
            }
            case CommandOp::CopyBuffer:
            {
                const auto target = command.destination;
                if (purePresent || physicalPhase != Phase::Pre || target.kind != TargetKind::Resource || target.index >= resources.size())
                    return Error(ExecutionError::InvalidPhase);
                const auto kind = plan->Resources()[target.index].kind;
                const bool raw = kind == ResourceKind::RawCopyBuffer;
                const auto call = draw.physicalCall;
                if (raw ? call != PhysicalDrawCall::Dispatch : (kind != ResourceKind::VertexCopyBuffer ||
                    (call != PhysicalDrawCall::DrawIndexed && call != PhysicalDrawCall::DrawIndexedInstanced)))
                    return Error(ExecutionError::InvalidPhase);
                Binding source, destination;
                if (!BindingOf(command.sourceTarget, source)) return false;
                if (!source.object || !source.generation || !source.byteSize || !queries->prepareBufferCopy ||
                    !queries->prepareBufferCopy(queries->context, command.sourceTarget, source, target.index, destination))
                    return UnknownBinding(command.sourceTarget);
                const auto stride = raw ? 4u : ApmiVertexStride;
                if (!destination.object || destination.object == source.object || destination.object == resources[target.index].object ||
                    destination.generation != source.generation || destination.stride != stride || destination.offset ||
                    !destination.byteSize || destination.byteSize > ApmiCopyByteLimit || destination.byteSize % stride ||
                    (raw ? (!destination.view || destination.byteSize > source.byteSize) : (destination.view || destination.byteSize != source.byteSize)))
                    return UnknownBinding(target);
                Action action; action.op = ActionOp::CopyBuffer; action.copySource = command.sourceTarget;
                action.destination = target; action.binding = destination; action.previous = source;
                if (!ActionOf(action) || !SetBinding(target, destination)) return false;
                break;
            }
            case CommandOp::CopyDepth:
            {
                const auto sourceTarget = ResolveThis(command.sourceTarget);
                const auto alias = ResolveThis(command.destination);
                if (purePresent || sourceTarget.kind != TargetKind::DepthTarget || alias.kind != TargetKind::Resource)
                    return Error(ExecutionError::UnknownBinding);
                Binding source, destination;
                if (!BindingOf(sourceTarget, source)) return false;
                if (!source.object)
                {
                    if (!command.unlessNull && !SetBinding(alias, {})) return false;
                    break; // real known-null unless_null leaves the old alias exactly intact
                }
                if (!queries->depthCopy || !queries->depthCopy(queries->context, source, alias.index, destination))
                    return UnknownBinding(sourceTarget);
                Action action; action.op = ActionOp::CopyDepth;
                action.destination = alias; action.binding = destination; action.previous = source;
                if (!ActionOf(action) || !SetBinding(alias, destination)) return false;
                break;
            }
            case CommandOp::Reference:
            {
                const auto source = ResolveThis(command.sourceTarget);
                const auto destination = ResolveThis(command.destination);
                if (purePresent && (source.kind == TargetKind::RenderTarget || source.kind == TargetKind::DepthTarget ||
                    ((destination.kind == TargetKind::RenderTarget || destination.kind == TargetKind::DepthTarget) &&
                     !(nativeCompute && physicalPhase == Phase::Pre && plan->Touches().backbufferViewport && source.kind == TargetKind::Null))))
                    return Error(ExecutionError::UnsupportedPresent);
                Binding binding;
                if (!BindingOf(source, binding))
                {
                    if (result.error != ExecutionError::UnknownBinding || !drawActive || destination.kind != TargetKind::Resource)
                        return false;
                    if (source.kind == TargetKind::VertexBuffer)
                    {
                        if (source.index >= originalVertexMetadata.size() || !requirePackageCheck || !queries->readOriginalVertex ||
                            !queries->readOriginalVertex(queries->context, source, binding) || !binding.IsOriginalVertex()) return false;
                    }
                    else if (source.kind == TargetKind::IndexBuffer)
                    {
                        if (!requirePackageCheck || !queries->readOriginalIndex ||
                            !queries->readOriginalIndex(queries->context, binding) || !binding.IsOriginalIndex()) return false;
                    }
                    else
                    {
                        if (source.kind != TargetKind::PixelTexture || source.index >= originalPixelMetadata.size() || !queries->readOriginalPixel ||
                            !queries->readOriginalPixel(queries->context, source, binding)) return false;
                    }
                    if (source.kind == TargetKind::VertexBuffer || source.kind == TargetKind::IndexBuffer ||
                        source.kind == TargetKind::PixelTexture)
                    {
                        auto& original = source.kind == TargetKind::VertexBuffer ? originalVertexMetadata[source.index] :
                            source.kind == TargetKind::IndexBuffer ? originalIndexMetadata : originalPixelMetadata[source.index];
                        if (original.epoch != epoch)
                        {
                            original.noCandidates = false;
                            const bool described = source.kind == TargetKind::PixelTexture && queries->readCheckBinding ?
                                queries->readCheckBinding(queries->context, source, original.value, original.noCandidates) :
                                queries->readMetadataBinding && queries->readMetadataBinding(queries->context, source, original.value);
                            if (described && (source.kind == TargetKind::PixelTexture ||
                                (original.value.object && !original.value.IsOriginalBinding() && !original.value.view))) original.epoch = epoch;
                        }
                    }
                    result.error = ExecutionError::None; result.failedBinding = {};
                }
                if (command.sourceTarget.kind == TargetKind::Null || !command.unlessNull || binding.object)
                    if (!SetBinding(command.destination, binding, command.rawView)) return false;
                break;
            }

            case CommandOp::ReferenceConstantIdentity:
            {
                const auto destination = command.destination;
                if (destination.kind != TargetKind::Resource || !ConstantIdentityAlias(destination.index) ||
                    (!purePresent && !ApmiConstantDraw())) return Error(ExecutionError::InvalidPhase);
                std::uint64_t object = 0;
                if (!ConstantIdentityOf(command.sourceTarget, object)) return false;
                SetConstantIdentity(destination.index, object);
                break;
            }

            case CommandOp::Run:
            {
                if (command.index >= plan->Programs().size()) return Error(ExecutionError::InvalidProgram);
                const auto& callee = plan->Programs()[command.index];
                Frame call;
                call.kind = FrameKind::Run; call.program = command.index;
                call.phase = phase; call.depth = depth; call.paired = command.together;
                if (callee.kind == ProgramKind::SoftwareMouse || callee.kind == ProgramKind::SoftwareMouseBW)
                {
                    if (!purePresent || !nativeCompute || physicalPhase != Phase::Pre)
                        return Error(ExecutionError::UnsupportedPresent);
                    call.scope = ScopeKind::Mouse; call.paired = true;
                    call.savedBackbuffer = nativeBackbuffer;
                    std::copy(pipeline.begin(), pipeline.end(),
                        mousePipelines.begin() + static_cast<std::size_t>(depth) * PipelineSlots);
                    Action scope; scope.op = ActionOp::BeginMouse; scope.debugOverlay = callee.mouse;
                    scope.raster = callee.kind == ProgramKind::SoftwareMouse ? 1u : 2u;
                    if (!ActionOf(scope)) return false;
                }
                else if (callee.kind == ProgramKind::RasterCustom)
                {
                    if (purePresent) return Error(ExecutionError::UnsupportedPresent);
                    call.scope = ScopeKind::Raster; call.paired = true;
                    for (unsigned i = 0; i < call.outputs.size(); ++i)
                        if (!BindingOf({i == 8 ? TargetKind::DepthTarget : TargetKind::RenderTarget,
                            i == 8 ? 0u : i}, call.outputs[i])) return false;
                    Action scope; scope.op = ActionOp::BeginRasterCustom; scope.raster = callee.raster;
                    if (!ActionOf(scope)) return false;
                }
                else if (callee.kind == ProgramKind::BlendCustom)
                {
                    if (purePresent) return Error(ExecutionError::UnsupportedPresent);
                    call.scope = ScopeKind::Blend; call.paired = true;
                    Action scope; scope.op = ActionOp::BeginBlendCustom; scope.blendState = callee.blendState;
                    if (!ActionOf(scope)) return false;
                }
                if (!Push(call)) return false;
                break;
            }

            case CommandOp::Check:
            {
                const auto target = ResolveThis(command.sourceTarget);
                Binding binding;
                bool noCandidates = false;
                // A lookup needs binding identity, not permission to rebind the resource.
                const bool metadata = queries->readMetadataBinding && (target.kind == TargetKind::VertexBuffer ||
                    target.kind == TargetKind::PixelTexture || target.kind == TargetKind::VertexTexture || IsComputeBinding(target));
                if (!(metadata ? MetadataBinding(target, binding, &noCandidates) : BindingOf(target, binding))) return false;
                if (noCandidates || !binding.object) break;
                if (!queries->textureMatches) return Error(ExecutionError::QueryUnavailable);
                auto* matches = matchStack.data() + static_cast<std::size_t>(depth) * plan->Limits().matchesPerCheck;
                std::uint32_t count = 0;
                const MatchQuery query{target, binding, &draw};
                if (!queries->textureMatches(queries->context, *plan, query, matches,
                    plan->Limits().matchesPerCheck, count) || count > plan->Limits().matchesPerCheck)
                    return Error(ExecutionError::MatchFailure);
                const OverrideSpec* previous = nullptr;
                // Authenticate the complete ordered set before entering any callback.
                const auto vertex = DrawMatchVertex(draw);
                for (std::uint32_t i = 0; i < count; ++i)
                {
                    const auto* spec = plan->OverrideForProgram(matches[i]);
                    if (!spec || spec->shader || !spec->MatchesDraw(draw.drawIndexed, draw.firstIndex, draw.indexCount, vertex) ||
                        (previous && (spec <= previous ||
                         (previous->matchKind != OverrideMatchKind::Hash && spec->matchKind != previous->matchKind) ||
                         (previous->matchKind == OverrideMatchKind::Hash && spec->matchKind == OverrideMatchKind::Hash &&
                          previous->hash != spec->hash))))
                        return Error(ExecutionError::InvalidMatch);
                    previous = spec;
                }
                if (!count) break;
                Frame check;
                check.kind = FrameKind::Check; check.depth = depth; check.count = count;
                check.paired = command.together; check.phase = command.together ? Phase::Pre : phase;
                check.query = query; check.savedThis = draw.thisTarget; check.savedCallback = callbackQuery;
                if (!Push(check)) return false;
                // Frames never reallocate. The exact original Check query remains
                // alive while all siblings and their nested commands execute.
                draw.thisTarget = target;
                callbackQuery = &frames[frameCount - 1].query;
                break;
            }
            case CommandOp::Skip:
                if (physicalPhase == Phase::Post)
                {
                    if (plan->Programs()[frame.program].kind == ProgramKind::BlendCustom) break;
                    return Error(ExecutionError::PostSkip);
                }
                skip = true; break;
            case CommandOp::Draw:
            {
                if (!Evaluate(command.expressions[0], a) || !Evaluate(command.expressions[1], b)) return false;
                Action action; action.op = ActionOp::Draw;
                if (!UnsignedDraw(a, action.count) || !UnsignedDraw(b, action.first))
                    return Error(ExecutionError::InvalidDrawArguments);
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::DrawIndexed:
            {
                if (!Evaluate(command.expressions[0], a) || !Evaluate(command.expressions[1], b) || !Evaluate(command.expressions[2], c)) return false;
                Action action; action.op = ActionOp::DrawIndexed;
                if (!UnsignedDraw(a, action.count) || !UnsignedDraw(b, action.first) || !SignedDraw(c, action.baseVertex))
                    return Error(ExecutionError::InvalidDrawArguments);
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::DrawIndexedInstanced:
            {
                float d = 0, e = 0;
                Action action; action.op = ActionOp::DrawIndexedInstanced;
                if (!Evaluate(command.expressions[0], a) || !Evaluate(command.expressions[1], b) ||
                    !Evaluate(command.expressions[2], c) || !Evaluate(command.expressions[3], d) ||
                    !Evaluate(command.expressions[4], e)) return false;
                if (!UnsignedDraw(a, action.count) || !UnsignedDraw(b, action.instances) ||
                    !UnsignedDraw(c, action.first) || !SignedDraw(d, action.baseVertex) || !UnsignedDraw(e, action.firstInstance))
                    return Error(ExecutionError::InvalidDrawArguments);
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::DrawIndexedAuto:
            case CommandOp::DrawIndexedInstancedAuto:
            {
                Action action; action.autoIndices = true;
                action.op = command.op == CommandOp::DrawIndexedAuto ? ActionOp::DrawIndexed : ActionOp::DrawIndexedInstanced;
                // No float conversion of the exact physical arguments.
                action.instances = draw.instanced ? draw.instanceCount : 0;
                action.firstInstance = draw.instanced ? draw.firstInstance : 0;
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::DrawFromCaller:
            {
                if (draw.physicalCall == PhysicalDrawCall::Dispatch)
                {
                    Action action; action.op = ActionOp::DispatchFromCaller;
                    action.count = draw.groups[0]; action.first = draw.groups[1]; action.instances = draw.groups[2];
                    if (!ActionOf(action)) return false;
                    break;
                }
                // No indirect buffer/count inferred from an indexed binding.
                if (draw.instanced && !draw.drawIndexed) return Error(ExecutionError::InvalidDrawArguments);
                Action action;
                action.op = draw.instanced ? ActionOp::DrawIndexedInstanced : draw.drawIndexed ? ActionOp::DrawIndexed : ActionOp::Draw;
                action.count = draw.drawIndexed ? draw.indexCount : draw.vertexCount;
                action.first = draw.drawIndexed ? draw.firstIndex : draw.firstVertex;
                action.baseVertex = draw.baseVertex; action.instances = draw.instanceCount; action.firstInstance = draw.firstInstance;
                if (!ActionOf(action)) return false;
                break;
            }
            case CommandOp::BranchFalse:
                if (!Evaluate(command.expressions[0], a)) return false;
                if (a) break;
                [[fallthrough]];
            case CommandOp::Jump:
                if (command.index < pc || command.index > commands.size()) return Error(ExecutionError::InvalidProgram);
                pc = command.index; break;
            }
            if (yieldEffects && effectBoundary)
            {
                const bool nextMeshSegment = requirePackageCheck && command.op == CommandOp::DrawIndexed &&
                    pc < commands.size() && commands[pc].op == CommandOp::DrawIndexed;
                if (!nextMeshSegment) return true;
            }
        }
        return true;
    }
    bool Admission() noexcept
    {
        Id missing = InvalidId;
        if (requiredDrawProgram != InvalidId && programEpoch[requiredDrawProgram] != epoch)
            missing = requiredDrawProgram;
        for (std::uint32_t i = 0; missing == InvalidId && i < requiredOverrideCount; ++i)
            if (!overrideReached[i]) missing = requiredOverrides[i].program;
        if (missing == InvalidId && (!requirePackageCheck || packageCheckReached)) return true;
        result.program = missing; result.command = 0; result.phase = Phase::Pre;
        return Error(ExecutionError::RequiredProgramMissing);
    }
    void EndDraw() noexcept
    {
        for (const auto id : backupAliases)
            if (resources[id].IsOriginalBinding()) resources[id] = {};
        backupAliases.clear();
        drawActive = drawOrdered = drawFinal = false;
        requirePackageCheck = packageCheckReached = false;
        open = combined = false; frameCount = 0; invocationCount = 0;
        requiredOverrides = nullptr; requiredOverrideCount = 0;
        requiredDrawProgram = selectedShader = InvalidId;
        observationPrograms = selectionPrograms = nullptr; callbackQuery = nullptr;
        queries = nullptr;
    }
    void CommitJournal() noexcept
    {
        // A later segment may write the same slot. Its rollback baseline is
        // this accepted prefix, rather than the start of the whole invocation.
        for (unsigned i = 0; i < journalCount; ++i)
        {
            const auto& saved = journal[i];
            if (saved.slot != JournalSlot::Variable) resourceEpoch[saved.index] = 0;
            else variableEpoch[saved.index] = 0;
        }
        journalCount = 0;
    }
    bool Execute(Id id, Phase phase, unsigned depth) noexcept
    {
        // One interpreter serves draw and native Present. Frames retain the
        // program counter, phase, call scope and exact callback provenance;
        // no C++ recursion or second execution engine is involved.
        if (frameCount) return Error(ExecutionError::InvalidPhase);
        const Target savedThis = draw.thisTarget;
        const auto* savedCallback = callbackQuery;
        if (!EnterProgram(id, phase, depth)) return false;
        const bool ready = Advance();
        if (!ready)
        {
            frameCount = 0;
            draw.thisTarget = savedThis; callbackQuery = savedCallback;
        }
        return ready;
    }

};

CommandState::CommandState(std::shared_ptr<const Plan> plan) : state_(std::make_unique<Storage>(std::move(plan))) {}
CommandState::~CommandState() = default;
const std::shared_ptr<const Plan>& CommandState::PlanOwner() const noexcept { return state_->plan; }
bool CommandState::CanInitialize() const noexcept { return !state_->pending && !state_->open && !state_->presentOpen; }

bool CommandState::InitializeResource(Id id, Binding binding) noexcept
{
    auto& s = *state_;
    if (s.pending || s.open || s.presentOpen || id >= s.resources.size() ||
        (!binding.object && !s.plan->Resources()[id].InitiallyNull()) || (binding.object && s.ConstantIdentityAlias(id))) return false;
    s.resources[id] = binding; s.resourceKnown[id] = true; return true;
}
bool CommandState::InvalidateConstantIdentities() noexcept
{
    auto& s = *state_;
    if (s.constantIdentities.empty()) return true;
    if (s.pending || s.open || s.drawActive) return false;
    std::fill(s.constantIdentities.begin(), s.constantIdentities.end(), 0);
    return true;
}
bool CommandState::InitializeVariable(Id id, float value) noexcept
{
    auto& s = *state_;
    if (s.pending || s.open || s.presentOpen || id >= s.variables.size() || !s.plan->Variables()[id].persistent ||
        s.plan->Variables()[id].locked || !std::isfinite(value)) return false;
    s.variables[id] = value; return true;
}
bool CommandState::ReadVariable(Id id, float& value) const noexcept
{
    const auto& s = *state_;
    if (s.pending || id >= s.variables.size()) return false;
    value = s.variables[id]; return true;
}
bool CommandState::PendingNativeReturnJournal() const noexcept
{
    const auto& state = *state_;
    const auto& batch = state.result.batch;
    return state.pending && state.drawActive && state.drawFinal && !state.drawOrdered && state.requirePackageCheck &&
        state.packageCheckReached && !state.nativeReturnDependency && batch.final &&
        batch.includesDrawBoundary && !batch.skipOriginal && batch.count == 1 && batch.actions &&
        batch.actions[0].op == ActionOp::OriginalDrawBoundary && !batch.actions[0].skipOriginal &&
        (state.journalCount > 0 || state.plan->Touches().genericCompute || state.plan->Touches().blendCustom || state.plan->Touches().objectIdentity) &&
        std::all_of(state.journal.begin(), state.journal.begin() + state.journalCount,
                    [](const auto& entry) { return entry.slot == Storage::JournalSlot::Variable; });
}
bool CommandState::PendingNativeSnapshotDraw() const noexcept
{
    const auto& state = *state_;
    const auto& batch = state.result.batch;
    if (!state.pending || !state.drawActive || !state.drawFinal || state.drawOrdered || !state.requirePackageCheck ||
        !state.packageCheckReached || state.nativeReturnDependency || !batch.final || batch.ordered || !batch.includesDrawBoundary ||
        batch.skipOriginal || batch.count != 2 || !batch.actions || batch.actions[0].op != ActionOp::ApmiMaterialCapture ||
        batch.actions[0].phase != Phase::Pre || batch.actions[1].op != ActionOp::OriginalDrawBoundary || batch.actions[1].skipOriginal ||
        batch.actions[0].apmiMaterial >= state.plan->ApmiMaterialSnapshots().size() || state.constantBindings.size() < 3) return false;
    const auto& snapshot = state.plan->ApmiMaterialSnapshots()[batch.actions[0].apmiMaterial];
    for (unsigned slot = 0; slot < 3; ++slot)
        if (state.constantBindings[slot].epoch != state.epoch || !state.constantBindings[slot].object) return false;
    unsigned ownerMask = 0;
    for (unsigned index = 0; index < state.journalCount; ++index)
    {
        const auto& entry = state.journal[index];
        if (entry.slot == Storage::JournalSlot::Variable) continue;
        if (entry.slot != Storage::JournalSlot::ConstantIdentity) return false;
        const auto& name = state.plan->Resources()[entry.index].name;
        const unsigned slot = name == snapshot.viewOwner ? 0 : name == snapshot.objectOwner ? 1 : 2;
        if (slot == 2 || state.constantIdentities[entry.index] != state.constantBindings[slot].object) return false;
        ownerMask |= 1u << slot;
    }
    return ownerMask == 3;
}
bool CommandState::ApplyKeyCycles(const std::array<bool, 256>& keyboard, bool includeMods, bool* changed) noexcept
{
    if (changed) *changed = false;
    auto& s = *state_;
    const auto& cycles = s.plan->KeyCycles();
    if (!CanInitialize() || s.drawActive || s.epoch == UINT64_MAX) return false;
    std::copy(s.keyCursors.begin(), s.keyCursors.end(), s.keyScratch.begin());
    std::copy(s.heldVariables.begin(), s.heldVariables.end(), s.heldScratch.begin());
    ++s.epoch; s.result = {}; s.journalCount = s.actionCount = s.instructions = 0;
    for (unsigned i = 0; i < cycles.size(); ++i)
    {
        const auto& cycle = cycles[i];
        auto& cursor = s.keyScratch[i];
        const bool down = KeyChordDown(cycle.chord, keyboard);
        const bool admitted = !cycle.modLocal || includeMods;
        const bool pressed = down && !cursor.previous;
        if (cycle.mode == KeyMode::Hold)
        {
            cursor.previous = down;
            if (cursor.holding && (!down || !admitted))
            {
                for (const auto& assignment : cycle.assignments)
                {
                    auto& held = s.heldScratch[assignment.variable];
                    if (--held.owners) continue;
                    s.SaveVariable(assignment.variable); s.variables[assignment.variable] = held.saved;
                }
                cursor.holding = false;
            }
            if (!admitted || !pressed) continue;
            float condition = 1;
            if (cycle.condition != InvalidId && !s.Evaluate(cycle.condition, condition))
            { s.Rollback(); return false; }
            if (!condition) continue;
            for (const auto& assignment : cycle.assignments)
            {
                auto& held = s.heldScratch[assignment.variable];
                if (!held.owners++) held.saved = s.variables[assignment.variable];
                s.SaveVariable(assignment.variable); s.variables[assignment.variable] = assignment.values.front().value;
            }
            cursor.holding = true;
            continue;
        }
        if (!admitted) continue;
        cursor.previous = down;
        if (!pressed) continue;
        const auto valueAt = [](const KeyCycleAssignment& a, int stage) -> const KeyCycleValue& {
            return a.values[std::min(static_cast<std::size_t>(stage), a.values.size() - 1)];
        };
        const auto matches = [&](int stage) {
            if (stage < 0 || static_cast<unsigned>(stage) >= cycle.stages) return false;
            for (const auto& a : cycle.assignments)
            {
                const auto& value = valueAt(a, stage);
                if (value.write && s.variables[a.variable] != value.value) return false;
            }
            return true;
        };
        // Retain a matching current preset before searching duplicate values.
        // A failed condition still advances the cycle, as in XXMI Activate.
        int current = cursor.position;
        if (cycle.smart && !matches(current))
            for (unsigned j = 0; j < cycle.stages; ++j)
                if (matches(static_cast<int>(j))) { current = static_cast<int>(j); break; }
        cursor.position = current;
        if (current + 1 == static_cast<int>(cycle.stages) && !cycle.wrap) continue;
        const int next = (current + 1) % static_cast<int>(cycle.stages);
        cursor.position = next;
        float condition = 1;
        if (cycle.condition != InvalidId && !s.Evaluate(cycle.condition, condition))
        { s.Rollback(); return false; }
        if (!condition) continue;
        for (const auto& a : cycle.assignments)
        {
            const auto& value = valueAt(a, next);
            if (value.write) { s.SaveVariable(a.variable); s.variables[a.variable] = value.value; }
        }
    }
    if (changed)
        for (unsigned index = 0; index < s.journalCount; ++index)
        {
            const auto& saved = s.journal[index];
            if (std::bit_cast<std::uint32_t>(saved.value) != std::bit_cast<std::uint32_t>(s.variables[saved.index]))
            { *changed = true; break; }
        }
    s.journalCount = 0;
    s.keyCursors.swap(s.keyScratch);
    s.heldVariables.swap(s.heldScratch);
    return true;
}

void CommandState::ReleaseKeyHolds() noexcept
{
    auto& s = *state_;
    if (!CanInitialize() || s.drawActive || s.heldVariables.empty()) return;
    for (std::size_t index = 0; index < s.heldVariables.size(); ++index)
    {
        auto& held = s.heldVariables[index];
        if (held.owners) s.variables[index] = held.saved;
        held.owners = 0;
    }
    for (auto& cursor : s.keyCursors) cursor.holding = false;
}

void CommandState::PrimeKeyEdges(const std::array<bool, 256>& keyboard) noexcept
{
    auto& s = *state_;
    if (!CanInitialize() || s.drawActive) return;
    ReleaseKeyHolds();
    const auto& cycles = s.plan->KeyCycles();
    for (unsigned i = 0; i < cycles.size(); ++i)
        s.keyCursors[i].previous = KeyChordDown(cycles[i].chord, keyboard);
}

bool CommandState::ReadResource(Id id, Binding& value) const noexcept
{
    const auto& s = *state_;
    if (s.pending || id >= s.resources.size() || !s.resourceKnown[id] || s.ConstantIdentityAlias(id)) return false;
    value = s.resources[id]; return true;
}

bool CommandState::PendingResource(Id id, Binding& value) const noexcept
{
    const auto& state = *state_;
    if (!state.pending || id >= state.resources.size() || !state.resourceKnown[id] || state.ConstantIdentityAlias(id)) return false;
    value = state.resources[id]; return true;
}

PrepareResult CommandState::Prepare(Id program, Phase phase, const DrawContext& draw, const CommandQueries& queries) noexcept
{
    const ProgramInvocation entry{program, draw.thisTarget};
    return PrepareSequence(&entry, 1, phase, draw, queries);
}

PrepareResult CommandState::PrepareSequence(const ProgramInvocation* programs, std::uint32_t count, Phase phase,
                                           const DrawContext& draw, const CommandQueries& queries) noexcept
{
    auto& s = *state_;
    PrepareResult failure;
    if (s.pending || s.presentOpen || s.drawActive) { failure.error = ExecutionError::PendingBatch; return failure; }
    if (!programs || !count || count > s.invocation.size() || (phase != Phase::Pre && phase != Phase::Post))
    { failure.error = ExecutionError::InvalidProgram; return failure; }
    if ((phase == Phase::Pre && s.open) || (phase == Phase::Post && (!s.open || s.postAccepted)))
    { failure.error = ExecutionError::InvalidPhase; return failure; }
    for (std::uint32_t i = 0; i < count; ++i)
        if (programs[i].program >= s.plan->Programs().size() || programs[i].thisTarget.kind == TargetKind::This)
        { failure.error = ExecutionError::InvalidProgram; return failure; }
    if (phase == Phase::Post)
    {
        if (count != s.invocationCount || !SameDraw(draw, s.invocationDraw))
        { failure.error = ExecutionError::InvalidPhase; return failure; }
        for (std::uint32_t i = 0; i < count; ++i)
            if (programs[i].program != s.invocation[i].program || !(programs[i].thisTarget == s.invocation[i].thisTarget))
            { failure.error = ExecutionError::InvalidPhase; return failure; }
    }
    // Avoid a once-per-wrap whole-state scan in a hook; reload after uint64 wrap.
    if (s.epoch == (std::numeric_limits<std::uint64_t>::max)())
    { failure.error = ExecutionError::InstructionLimit; return failure; }
    ++s.epoch;
    s.result = {}; s.result.phase = phase;
    s.combined = false;
    s.physicalPhase = phase; s.skip = false;
    s.journalCount = s.actionCount = s.instructions = 0;
    s.draw = draw; s.queries = &queries;
    for (std::uint32_t i = 0; i < count; ++i)
    {
        s.draw.thisTarget = programs[i].thisTarget;
        if (!s.Execute(programs[i].program, phase, 0))
        {
            s.Rollback(); s.actionCount = 0; s.queries = nullptr;
            return s.result;
        }
    }
    s.queries = nullptr;
    if (phase == Phase::Pre)
    {
        for (std::uint32_t i = 0; i < count; ++i) s.invocation[i] = programs[i];
        s.invocationCount = count; s.invocationDraw = draw;
    }
    s.pending = true;
    s.result.batch = {s.plan.get(), s.actions.data(), s.actionCount, s.skip, phase, &s.plan->Touches()};
    return s.result;
}

PrepareResult CommandState::PrepareDraw(const ProgramInvocation* programs, std::uint32_t count,
    const DrawContext& draw, const CommandQueries& queries, Id requiredProgram,
    const OverrideRequirement* requiredOverrides, std::uint32_t requiredOverrideCount,
    const std::uint8_t* observationPrograms, const std::uint8_t* selectionPrograms, bool requirePackageCheck) noexcept
{
    return StartDraw(programs, count, draw, queries, requiredProgram, requiredOverrides,
        requiredOverrideCount, observationPrograms, selectionPrograms, requirePackageCheck, false);
}
PrepareResult CommandState::BeginDraw(const ProgramInvocation* programs, std::uint32_t count,
    const DrawContext& draw, const CommandQueries& queries, Id requiredProgram,
    const OverrideRequirement* requiredOverrides, std::uint32_t requiredOverrideCount,
    const std::uint8_t* observationPrograms, const std::uint8_t* selectionPrograms, bool requirePackageCheck) noexcept
{
    return StartDraw(programs, count, draw, queries, requiredProgram, requiredOverrides,
        requiredOverrideCount, observationPrograms, selectionPrograms, requirePackageCheck, true);
}
PrepareResult CommandState::StartDraw(const ProgramInvocation* programs, std::uint32_t count,
    const DrawContext& draw, const CommandQueries& queries, Id requiredProgram,
    const OverrideRequirement* requiredOverrides, std::uint32_t requiredOverrideCount,
    const std::uint8_t* observationPrograms, const std::uint8_t* selectionPrograms, bool requirePackageCheck, bool ordered) noexcept
{
    auto& s = *state_;
    PrepareResult failure;
    if (s.pending || s.open || s.presentOpen || s.drawActive)
    { failure.error = ExecutionError::PendingBatch; return failure; }
    if (!programs || !count || count > s.invocation.size() ||
        (requiredProgram != InvalidId && requiredProgram >= s.plan->Programs().size()) ||
        requiredOverrideCount > MaxOverrideRequirements || (requiredOverrideCount && !requiredOverrides) ||
        (requirePackageCheck && (!selectionPrograms || observationPrograms || requiredOverrideCount || requiredProgram != InvalidId)))
    { failure.error = ExecutionError::InvalidProgram; return failure; }
    for (std::uint32_t i = 0; i < count; ++i)
        if (programs[i].program >= s.plan->Programs().size() || programs[i].thisTarget.kind == TargetKind::This)
        { failure.error = ExecutionError::InvalidProgram; return failure; }
    const OverrideSpec* previous = nullptr;
    const auto vertex = DrawMatchVertex(draw);
    for (std::uint32_t i = 0; i < requiredOverrideCount; ++i)
    {
        const auto& r = requiredOverrides[i]; const auto* spec = s.plan->OverrideForProgram(r.program);
        if (!spec || spec->shader || spec->matchKind != OverrideMatchKind::Hash ||
            !spec->MatchesDraw(draw.drawIndexed, draw.firstIndex, draw.indexCount, vertex) ||
            (previous && spec <= previous) ||
            !r.binding.object || !r.binding.generation ||
            (r.target.kind != TargetKind::IndexBuffer && r.target.kind != TargetKind::VertexBuffer &&
             r.target.kind != TargetKind::PixelTexture && r.target.kind != TargetKind::VertexTexture))
        { failure.error = ExecutionError::InvalidMatch; return failure; }
        previous = spec;
    }
    if (s.epoch == UINT64_MAX) { failure.error = ExecutionError::InstructionLimit; return failure; }
    ++s.epoch;
    s.result = {}; s.physicalPhase = Phase::Pre; s.skip = false;
    s.journalCount = s.actionCount = s.instructions = s.batchStart = s.rootCursor = 0;
    s.frameCount = 0; s.draw = s.invocationDraw = draw;
    s.invocationCount = count;
    std::copy_n(programs, count, s.invocation.begin());
    std::copy_n(requiredOverrides, requiredOverrideCount, s.drawRequirements.begin());
    s.requiredOverrides = s.drawRequirements.data(); s.requiredOverrideCount = requiredOverrideCount;
    s.requiredDrawProgram = s.selectedShader = requiredProgram;
    s.requirePackageCheck = requirePackageCheck; s.packageCheckReached = false; s.nativeReturnDependency = false;
    s.observationPrograms = observationPrograms; s.selectionPrograms = selectionPrograms;
    s.callbackQuery = nullptr;
    std::fill_n(s.overrideReached.begin(), requiredOverrideCount, false);
    s.open = s.combined = s.drawActive = true; s.drawOrdered = ordered; s.drawFinal = false;
    return ResumeDraw(queries);
}
PrepareResult CommandState::ResumeDraw(const CommandQueries& queries) noexcept
{
    auto& s = *state_;
    PrepareResult failure;
    if (!s.drawActive || s.pending || s.drawFinal)
    { failure.error = s.pending ? ExecutionError::PendingBatch : ExecutionError::InvalidPhase; return failure; }
    s.batchStart = s.actionCount; s.result = {}; s.queries = &queries;
    bool ready = true;
    while (ready)
    {
        if (s.frameCount)
        {
            ready = s.Advance(s.drawOrdered);
            if (!ready) break;
            if (s.drawOrdered && s.effectBoundary) { ready = s.Admission(); break; }
        }
        if (s.rootCursor < s.invocationCount)
        {
            const auto& root = s.invocation[s.rootCursor++];
            s.draw.thisTarget = root.thisTarget;
            ready = s.EnterProgram(root.program, s.physicalPhase, 0);
            continue;
        }
        if (s.physicalPhase == Phase::Pre)
        {
            if (s.drawOrdered && !s.Admission()) { ready = false; break; }
            s.result.program = InvalidId; s.result.command = 0; s.result.phase = Phase::Pre;
            Action boundary; boundary.op = ActionOp::OriginalDrawBoundary; boundary.skipOriginal = s.skip;
            if (!s.ActionOf(boundary)) { ready = false; break; }
            s.physicalPhase = Phase::Post; s.rootCursor = 0;
            if (s.drawOrdered) break;
            continue;
        }
        ready = s.Admission(); s.drawFinal = ready; break;
    }
    s.queries = nullptr;
    if (!ready)
    {
        s.Rollback(); s.actionCount = s.batchStart; s.result.batch = {}; s.EndDraw();
        return s.result;
    }
    bool boundary = false;
    for (unsigned i = s.batchStart; i < s.actionCount; ++i)
        boundary |= s.actions[i].op == ActionOp::OriginalDrawBoundary;
    s.pending = true;
    s.result.batch = {s.plan.get(), s.actions.data() + s.batchStart, s.actionCount - s.batchStart,
        s.skip, Phase::Pre, &s.plan->Touches(), boundary, s.drawOrdered, s.drawFinal};
    return s.result;
}

PrepareResult CommandState::BeginVariablePresent(const ProgramInvocation* programs, std::uint32_t count,
                                                const NativePresentValues& values, bool preflightPost) noexcept
{
    auto& s = *state_;
    s.purePresent = true; s.nativeValues = &values;
    const CommandQueries queries{};
    const DrawContext noDraw{}; // purePresent explicitly rejects every draw-derived operand
    auto result = PrepareSequence(programs, count, Phase::Pre, noDraw, queries);
    if (!result) { s.nativeValues = nullptr; s.purePresent = false; return result; }
    std::copy(s.variables.begin(), s.variables.end(), s.presentPre.begin());
    s.presentPreInstructions = s.instructions;
    // TIME is frozen for this token. A POST depending only on TIME/variables can
    // be preflighted now, preserving the invariant M6 whole-pair early refusal.
    // Future window/DPI/OM/swap-chain values cannot be speculated into POST.
    // The caller only enables this for a phase whose potential reads are invariant.
    s.pending = false; s.physicalPhase = Phase::Post; s.queries = &queries;
    bool ready = s.actionCount == 0;
    if (!ready) s.Error(ExecutionError::UnsupportedPresent);
    if (preflightPost)
        for (std::uint32_t i = 0; ready && i < count; ++i)
        {
            s.draw.thisTarget = programs[i].thisTarget;
            ready = s.Execute(programs[i].program, Phase::Post, 0);
        }
    result = s.result;
    s.Rollback(); s.queries = nullptr; s.nativeValues = nullptr; s.pending = false; s.purePresent = false;
    s.actionCount = 0; s.result.batch = {}; result.batch = {};
    if (!ready) { s.invocationCount = 0; return result; }
    std::copy(s.presentPre.begin(), s.presentPre.end(), s.variables.begin());
    s.presentOpen = true; return result;
}
bool CommandState::CompleteVariablePresent(bool actualReturn, const NativePresentValues& values) noexcept
{
    auto& s = *state_;
    if (!s.presentOpen) return false;
    s.presentOpen = false;
    if (!actualReturn) { s.invocationCount = 0; return true; }
    // A fresh journal epoch is essential: POST may write a variable already
    // written by PRE. Failure must restore the committed PRE, not the old frame.
    if (s.epoch == (std::numeric_limits<std::uint64_t>::max)())
    { s.invocationCount = 0; return false; }
    ++s.epoch;
    s.result = {}; s.result.phase = Phase::Post; s.physicalPhase = Phase::Post;
    s.instructions = s.presentPreInstructions; // one combined bounded native-pair budget
    s.journalCount = s.actionCount = 0; s.purePresent = true; s.nativeValues = &values;
    const CommandQueries queries{}; s.queries = &queries;
    bool ready = true;
    for (std::uint32_t i = 0; ready && i < s.invocationCount; ++i)
    {
        s.draw.thisTarget = s.invocation[i].thisTarget;
        ready = s.Execute(s.invocation[i].program, Phase::Post, 0);
    }
    ready = ready && s.actionCount == 0;
    if (!ready) s.Rollback(); // atomic CPU phase; never a partially published POST
    else s.journalCount = 0;
    s.invocationCount = s.actionCount = 0; s.queries = nullptr; s.nativeValues = nullptr; s.purePresent = false;
    return ready;
}

PrepareResult CommandState::PrepareNativePresent(const ProgramInvocation* programs, std::uint32_t count,
                                               const NativePresentValues& values, const CommandQueries& queries) noexcept
{
    auto& s = *state_;
    if (s.pending || s.presentOpen || s.open) { PrepareResult error; error.error = ExecutionError::PendingBatch; return error; }
    s.purePresent = s.nativeCompute = true; s.nativeBackbuffer = false; s.nativeValues = &values;
    auto result = PrepareSequence(programs, count, Phase::Pre, {}, queries);
    s.nativeValues = nullptr; s.purePresent = s.nativeCompute = false;
    if (result) { s.nativePending = true; s.presentPreInstructions = s.instructions; }
    return result;
}
PrepareResult CommandState::PrepareNativePost(const NativePresentValues& values, const CommandQueries& queries) noexcept
{
    auto& s = *state_;
    if (!s.presentOpen || s.pending || s.nativePending || s.epoch == UINT64_MAX)
    { PrepareResult error; error.error = ExecutionError::PendingBatch; return error; }
    ++s.epoch; s.presentOpen = false;
    s.result = {}; s.result.phase = s.physicalPhase = Phase::Post;
    s.instructions = s.presentPreInstructions; s.journalCount = s.actionCount = 0;
    s.purePresent = s.nativeCompute = true; s.nativeBackbuffer = false; s.nativeValues = &values; s.queries = &queries;
    bool ready = true;
    for (std::uint32_t i = 0; ready && i < s.invocationCount; ++i)
    {
        s.draw.thisTarget = s.invocation[i].thisTarget;
        ready = s.Execute(s.invocation[i].program, Phase::Post, 0);
    }
    s.queries = nullptr; s.nativeValues = nullptr; s.purePresent = s.nativeCompute = false;
    if (!ready) { s.Rollback(); s.actionCount = s.invocationCount = 0; return s.result; }
    s.pending = s.nativePending = true;
    s.result.batch = {s.plan.get(), s.actions.data(), s.actionCount, s.skip, Phase::Post, &s.plan->Touches()};
    return s.result;
}
bool CommandState::AcceptNativePresent(bool openPost) noexcept
{
    auto& s = *state_;
    if (!s.nativePending || !s.pending) return false;
    s.CommitParameters();
    s.journalCount = 0; s.pending = s.nativePending = false;
    s.presentOpen = openPost && s.physicalPhase == Phase::Pre;
    if (!s.presentOpen) s.invocationCount = 0;
    s.result.batch = {}; return true;
}
void CommandState::DiscardNativePresent() noexcept
{
    auto& s = *state_;
    if (!s.nativePending) return;
    Discard(); s.nativePending = false; s.invocationCount = 0;
}

void CommandState::Accept() noexcept
{
    auto& s = *state_;
    if (!s.pending) return;
    s.CommitParameters();
    if (s.drawActive)
    {
        s.CommitJournal(); s.pending = false;
        if (s.drawFinal) s.EndDraw();
        return;
    }
    s.journalCount = 0; s.pending = false;
    if (s.combined) { s.invocationCount = 0; return; }
    if (s.physicalPhase == Phase::Pre) { s.open = true; s.postAccepted = false; }
    else s.postAccepted = true;
}
void CommandState::Discard() noexcept
{
    auto& s = *state_;
    if (!s.pending && !s.drawActive) return;
    if (s.pending) s.Rollback();
    s.actionCount = 0; s.pending = false;
    if (s.drawActive) s.EndDraw();
}
bool CommandState::FinishInvocation() noexcept
{
    auto& s = *state_;
    if (s.pending || !s.open || !s.postAccepted) return false;
    s.open = false; s.postAccepted = false; s.invocationCount = 0;
    return true;
}
const IniParameterImage& CommandState::Parameters() const noexcept { return state_->committedParameters; }
std::uint64_t CommandState::ParameterRevision() const noexcept { return state_->parameterRevision; }
bool CommandState::InitializeParameter(Id scalar, float value) noexcept
{
    if (!CanInitialize() || scalar >= IniParameterScalars || !std::isfinite(value) ||
        state_->parameterRevision == UINT64_MAX) return false;
    state_->committedParameters[scalar] = value; ++state_->parameterRevision; return true;
}
} // namespace gimi
