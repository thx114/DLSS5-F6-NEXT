#include "GimiPlan.h"
#include "GimiExpression.h"
#include "GimiOutlineContract.h"
#include "GimiDiffuseContract.h"
#include "GimiVertexContract.h"
#include "GimiCameraFade.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace gimi
{
bool KeyChordDown(const std::vector<KeyButton>& chord, const std::array<bool, 256>& keys) noexcept
{
    if (chord.empty()) return false;
    for (const auto& button : chord)
    {
        bool down = keys[button.code];
        if (button.code == 0x10) down = down || keys[0xa0] || keys[0xa1];
        else if (button.code == 0x11) down = down || keys[0xa2] || keys[0xa3];
        else if (button.code == 0x12) down = down || keys[0xa4] || keys[0xa5];
        if (down == button.inverted) return false;
    }
    return true;
}

bool QualifyApmiDispatch(const Plan& plan, std::vector<bool>& roots, Diagnostic& failure)
{
    enum : unsigned { Copy = 1, Attach = 2, Filter = 4, Unsupported = 8, Generic = 16, Skin = 32 };
    constexpr unsigned qualified = Copy | Attach | Filter;
    const auto& programs = plan.Programs();
    std::array<std::vector<int>, 2> closure{std::vector<int>(programs.size(), -1), std::vector<int>(programs.size(), -1)};
    const auto inspectPhase = [&](auto&& self, Id id, unsigned depth, unsigned phase) -> unsigned {
        if (depth == plan.Limits().callDepth) return Unsupported;
        if (closure[phase][id] >= 0) return static_cast<unsigned>(closure[phase][id]);
        const auto& program = programs[id];
        unsigned result = 0;
        for (const auto& command : program.commands[phase])
        {
            if (phase)
            {
                if (command.op == CommandOp::Run && !command.together) result |= self(self, command.index, depth + 1, phase);
                else if (command.op != CommandOp::BranchFalse && command.op != CommandOp::Jump) result |= Unsupported;
                continue;
            }
            switch (command.op)
            {
            case CommandOp::Run: result |= self(self, command.index, depth + 1, phase); break;
            case CommandOp::Assign: case CommandOp::BranchFalse: case CommandOp::Jump:
            case CommandOp::SetParameter: break;
            case CommandOp::CopyBuffer:
                result |= plan.Resources()[command.destination.index].kind == ResourceKind::RawCopyBuffer ? Copy : Unsupported;
                break;
            case CommandOp::Compute:
            {
                const auto mode = plan.Computes()[command.index].mode;
                if (mode == ComputeMode::ApmiAttach) result |= Attach;
                else if (mode == ComputeMode::Generic) result |= Generic;
                else if (mode == ComputeMode::ApmiSkin) result |= Skin;
                else result |= Unsupported;
                break;
            }
            case CommandOp::Reference:
                if (command.destination == Target{TargetKind::ComputeTexture, 10} ||
                    command.destination == Target{TargetKind::ComputeTexture, 14} ||
                    command.destination == Target{TargetKind::ComputeOutput, 2}) break;
                if (IsComputeBinding(command.destination) || IsComputeBinding(command.sourceTarget))
                {
                    result |= Generic;
                    break;
                }
                if (command.destination.kind == TargetKind::Resource && command.sourceTarget.kind == TargetKind::Null)
                    break;
                result |= Unsupported;
                break;
            default: result |= Unsupported; break;
            }
            if (command.op == CommandOp::BranchFalse)
                for (const auto& token : plan.Expressions()[command.expressions[0]].code)
                {
                    if (token.op == ExprOp::Filter && IsComputeBinding(token.target)) result |= Filter;
                    if (token.op == ExprOp::ThreadGroupCountX || token.op == ExprOp::ThreadGroupCountY ||
                        token.op == ExprOp::ThreadGroupCountZ ||
                        (token.op == ExprOp::ResourceProperty && IsComputeBinding(token.target)))
                        result |= Generic;
                }
            for (const auto expression : command.expressions) if (expression != InvalidId)
                for (const auto& token : plan.Expressions()[expression].code)
                    if (token.op == ExprOp::ConstantIdentityTest &&
                        (IsRasterConstant(plan.ConstantIdentityTests()[token.index].left) ||
                         IsRasterConstant(plan.ConstantIdentityTests()[token.index].right)))
                        result |= Unsupported;
        }
        closure[phase][id] = static_cast<int>(result);
        return result;
    };
    const auto inspect = [&](Id id) -> unsigned {
        return inspectPhase(inspectPhase, id, 0, 0) | inspectPhase(inspectPhase, id, 0, 1);
    };
    std::vector<bool> admitted(programs.size());
    for (Id id = 0; id < programs.size(); ++id)
    {
        const auto& program = programs[id];
        if (program.kind == ProgramKind::Compute || program.kind == ProgramKind::CommandList ||
            program.kind == ProgramKind::Present) continue;
        const auto effects = inspect(id);
        if (!(effects & (Copy | Attach | Generic))) continue;
        if (program.kind == ProgramKind::TextureOverride && (effects & Skin) && !(effects & (Attach | Copy))) continue;
        const auto* spec = plan.OverrideForProgram(id);
        const auto& configuration = *plan.Configuration();
        const auto* origin = configuration.RootFor(program.source.file);
        const bool attachOk = (effects & Attach) ? (effects == qualified) : !(effects & Unsupported);
        if (!attachOk || program.kind != ProgramKind::ShaderOverride || !spec || !spec->shader ||
            spec->matchKind != OverrideMatchKind::Hash || !origin || !configuration.IsSelectedPackage(*origin))
        {
            failure = {DiagnosticCode::Unsupported, program.source,
                "APMI dispatch requires a selected PRE shader-hash and CS resource closure"};
            return false;
        }
        admitted[id] = true;
    }
    if (std::find(admitted.begin(), admitted.end(), true) != admitted.end())
    {
        roots = std::move(admitted);
        return true;
    }
    failure = {DiagnosticCode::Unsupported, {}, "No exact APMI Attach or compute dispatch root"};
    return false;
}

bool QualifyApmiRaster(const Plan& plan, std::vector<bool>& rasterChecks, Diagnostic& failure)
{
    const auto& programs = plan.Programs();
    const auto& resources = plan.Resources();
    const auto& config = *plan.Configuration();
    const auto refuse = [&](const SourceLocation& source, const char* reason) {
        failure = {DiagnosticCode::Unsupported, source, reason}; return false;
    };
    std::vector<bool> vertexAliases(resources.size()), outputs(resources.size());
    for (const auto& spec : plan.Computes()) if (spec.mode == ComputeMode::ApmiSkin)
    {
        if (spec.output >= resources.size() || outputs[spec.output])
            return refuse(spec.source, "APMI Skin requires a distinct scalar output per vertex pair");
        outputs[spec.output] = true;
        for (const auto alias : {spec.apmiPosition, spec.apmiPrevious})
        {
            if (alias >= resources.size() || resources[alias].kind != ResourceKind::VertexCopyBuffer || vertexAliases[alias])
                return refuse(spec.source, "APMI Skin requires exclusive current/previous vertex aliases");
            vertexAliases[alias] = true;
        }
    }
    constexpr unsigned SkinEffect = 1, ConstantEffect = 2, MaterialEffect = 4;
    std::vector<std::array<unsigned, 2>> localEffects(programs.size());
    for (Id id = 0; id < programs.size(); ++id)
    {
        const auto& program = programs[id];
        for (unsigned phase = 0; phase < program.commands.size(); ++phase)
        {
            auto& effects = localEffects[id][phase];
            for (const auto& command : program.commands[phase])
            {
                if (command.op == CommandOp::Compute && plan.Computes()[command.index].mode == ComputeMode::ApmiSkin)
                    effects |= SkinEffect;
                if (command.op == CommandOp::ReferenceConstantIdentity && program.kind != ProgramKind::Present)
                    effects |= ConstantEffect;
                if (command.op == CommandOp::ApmiMaterialCapture || command.op == CommandOp::ApmiMaterialBegin || command.op == CommandOp::ApmiMaterialEnd)
                    effects |= MaterialEffect;
                for (const auto expression : command.expressions) if (expression != InvalidId)
                    if (std::any_of(plan.Expressions()[expression].code.begin(), plan.Expressions()[expression].code.end(),
                        [&](const ExprToken& token) {
                            if (token.op != ExprOp::ConstantIdentityTest || token.index >= plan.ConstantIdentityTests().size()) return false;
                            const auto& test = plan.ConstantIdentityTests()[token.index];
                            const auto isConst = [&](Target t) {
                                return IsRasterConstant(t) || (t.kind == TargetKind::Resource && resources[t.index].constantIdentity);
                            };
                            return isConst(test.left) || isConst(test.right);
                        })) effects |= ConstantEffect;
            }
            for (const auto& command : program.commands[phase])
                if (command.op == CommandOp::CopyBuffer && resources[command.destination.index].kind == ResourceKind::VertexCopyBuffer &&
                    (phase || !(effects & SkinEffect) || program.kind != ProgramKind::Compute || !vertexAliases[command.destination.index]))
                    return refuse(command.source, "Vertex copy must belong to its APMI Skin PRE producer");
        }
    }
    std::vector<std::array<int, 2>> memo(programs.size(), {-1, -1});
    const auto closure = [&](auto&& self, Id id, unsigned phase) -> unsigned {
        auto& cached = memo[id][phase];
        if (cached >= 0) return static_cast<unsigned>(cached);
        auto effects = localEffects[id][phase];
        for (const auto& command : programs[id].commands[phase]) if (command.op == CommandOp::Run)
        {
            const auto kind = programs[command.index].kind;
            const bool paired = command.together || kind == ProgramKind::RasterCustom ||
                kind == ProgramKind::SoftwareMouse || kind == ProgramKind::SoftwareMouseBW;
            effects |= paired ? self(self, command.index, 0) | self(self, command.index, 1) : self(self, command.index, phase);
        }
        cached = static_cast<int>(effects);
        return effects;
    };
    const auto indexCheck = [](const Command& command) {
        return command.op == CommandOp::Check && command.sourceTarget == Target{TargetKind::IndexBuffer, 0} && !command.together;
    };
    const auto branch = [](const Command& command) { return command.op == CommandOp::BranchFalse || command.op == CommandOp::Jump; };
    const auto checkOnly = [&](const Command& command) { return indexCheck(command) || branch(command); };
    const auto sets = [&](const Command& command, float value) {
        if (command.op != CommandOp::Assign) return false;
        const auto& expression = plan.Expressions()[command.expressions[0]].code;
        return expression.size() == 1 && expression.front().op == ExprOp::Literal && expression.front().literal == value;
    };
    const auto rasterIngress = [&](const Program& program) {
        const auto& pre = program.commands[0];
        const auto& post = program.commands[1];
        if (!std::any_of(pre.begin(), pre.end(), indexCheck) || !std::all_of(post.begin(), post.end(), checkOnly)) return false;
        if (std::all_of(pre.begin(), pre.end(), checkOnly)) return true;

        std::vector<bool> scopeInterior(pre.size() + 1);
        for (std::size_t position = 0; position < pre.size(); ++position)
        {
            const auto& command = pre[position];
            if (checkOnly(command)) continue;
            if ((!sets(command, 1.0f) && !sets(command, 2.0f)) || position + 2 >= pre.size() ||
                !indexCheck(pre[position + 1]) || !sets(pre[position + 2], 0.0f) || pre[position + 2].index != command.index)
                return false;
            const auto& variable = plan.Variables()[command.index];
            if (variable.persistent || variable.local || variable.initial != 0.0f) return false;
            scopeInterior[position + 1] = scopeInterior[position + 2] = true;
            position += 2;
        }
        return std::none_of(pre.begin(), pre.end(), [&](const Command& command) {
            return branch(command) && (command.index >= scopeInterior.size() || scopeInterior[command.index]);
        });
    };
    std::vector<bool> admitted(programs.size());
    unsigned selectedEffects = 0;
    for (Id id = 0; id < programs.size(); ++id)
    {
        const auto& program = programs[id];
        if (program.kind != ProgramKind::TextureOverride && program.kind != ProgramKind::ShaderOverride &&
            program.kind != ProgramKind::ShaderRegex && program.kind != ProgramKind::Present) continue;
        const auto* origin = config.RootFor(program.source.file);
        const auto* spec = plan.OverrideForProgram(id);
        const bool selected = origin && config.IsSelectedPackage(*origin) && spec && spec->matchKind == OverrideMatchKind::Hash;
        const auto pre = closure(closure, id, 0), post = closure(closure, id, 1);
        if (post || (pre && (!selected || program.kind != ProgramKind::TextureOverride)))
            return refuse(program.source, "APMI Skin and constant identity require an exact selected raster resource Check in PRE");
        selectedEffects |= pre;
        admitted[id] = selected && program.kind == ProgramKind::ShaderOverride && rasterIngress(program);
    }
    if (plan.Touches().apmiSkin && !(selectedEffects & SkinEffect)) return refuse({}, "No exact APMI Skin raster resource callback");
    if (plan.Touches().apmiMaterial && !(selectedEffects & MaterialEffect)) return refuse({}, "No exact APMI material raster resource callback");
    if (plan.Touches().apmiConstantIdentity && (!(selectedEffects & ConstantEffect) || std::find(admitted.begin(), admitted.end(), true) == admitted.end()))
        return refuse({}, "No exact APMI constant identity raster callback and shader ingress");
    rasterChecks = std::move(admitted);
    return true;
}

std::pair<const OverrideSpec*, std::size_t> Plan::Candidates(std::uint64_t hash, bool shader) const noexcept
{
    const auto key = std::make_tuple(shader, OverrideMatchKind::Hash, hash);
    const auto first = std::lower_bound(overrides_.begin(), overrides_.end(), key,
        [](const auto& entry, const auto& k) { return std::make_tuple(entry.shader, entry.matchKind, entry.hash) < k; });
    const auto last = std::upper_bound(first, overrides_.end(), key,
        [](const auto& k, const auto& entry) { return k < std::make_tuple(entry.shader, entry.matchKind, entry.hash); });
    return {first == last ? nullptr : &*first, static_cast<std::size_t>(last - first)};
}
std::pair<const OverrideSpec*, std::size_t> Plan::BufferDescriptorCandidates() const noexcept
{
    const auto key = std::make_pair(false, OverrideMatchKind::BufferDescriptor);
    const auto first = std::lower_bound(overrides_.begin(), overrides_.end(), key,
        [](const auto& entry, const auto& k) { return std::make_pair(entry.shader, entry.matchKind) < k; });
    const auto last = std::upper_bound(first, overrides_.end(), key,
        [](const auto& k, const auto& entry) { return k < std::make_pair(entry.shader, entry.matchKind); });
    return {first == last ? nullptr : &*first, static_cast<std::size_t>(last - first)};
}
std::pair<const OverrideSpec*, std::size_t> Plan::TextureDescriptorCandidates() const noexcept
{
    const auto key = std::make_pair(false, OverrideMatchKind::Texture2DDescriptor);
    const auto first = std::lower_bound(overrides_.begin(), overrides_.end(), key,
        [](const auto& entry, const auto& k) { return std::make_pair(entry.shader, entry.matchKind) < k; });
    const auto last = std::upper_bound(first, overrides_.end(), key,
        [](const auto& k, const auto& entry) { return k < std::make_pair(entry.shader, entry.matchKind); });
    return {first == last ? nullptr : &*first, static_cast<std::size_t>(last - first)};
}
} // namespace gimi
