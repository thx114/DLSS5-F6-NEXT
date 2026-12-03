#pragma once

#include "GimiDrawCache.h"
#include <algorithm>

namespace gimi
{
class PackageShaderSkip
{
    std::vector<bool> eligible_;
public:
    enum class Decision { Unqualified, Visible, Hidden };
    void Compile(const Plan& plan, const std::vector<std::uint8_t>& selection)
    {
        eligible_.clear();
        if (std::any_of(plan.ShaderRegexGroups().begin(), plan.ShaderRegexGroups().end(),
            [](const auto& group) { return !group.cameraFade; })) return;
        const auto& programs = plan.Programs();
        std::vector<bool> written(plan.Variables().size());
        for (const auto& program : programs) for (const auto& phase : program.commands) for (const auto& command : phase)
            if (command.op == CommandOp::Assign || command.op == CommandOp::StorePixelConstant || command.op == CommandOp::StoreBuffer)
                written[command.index] = true;
        std::vector<int> memo(programs.size(), -1);
        const auto pure = [&](auto&& visit, Id id) -> bool {
            if (memo[id] >= 0) return memo[id] != 0;
            memo[id] = 0;
            for (const auto& phase : programs[id].commands) for (const auto& command : phase)
            {
                if (command.op == CommandOp::Jump || command.op == CommandOp::Skip) continue;
                if (command.op == CommandOp::Run && programs[command.index].kind == ProgramKind::CommandList && visit(visit, command.index)) continue;
                if (command.op != CommandOp::BranchFalse) return false;
                for (const auto& token : plan.Expressions()[command.expressions[0]].code)
                    if (ExpressionOperand(token.op) && token.op != ExprOp::Literal &&
                        !(token.op == ExprOp::Variable && !written[token.index]) &&
                        !(token.op == ExprOp::Filter && token.target == Target{TargetKind::VertexShader, 0})) return false;
            }
            memo[id] = 1; return true;
        };
        eligible_.resize(programs.size());
        for (Id id = 0; id < programs.size(); ++id)
            eligible_[id] = (selection[id] & SelectPackageRasterShader) && pure(pure, id);
    }

    Decision Evaluate(CommandState& state, const DrawContext& draw, const ShaderIdentity& vertex, const ShaderIdentity& pixel,
                 const std::uint8_t* selection) const noexcept
    {
        if (eligible_.empty() || !selection || vertex.knowledge != Knowledge::Known || pixel.knowledge != Knowledge::Known ||
            !vertex.object || !pixel.object || !vertex.hash || !pixel.hash || !vertex.generation || !pixel.generation) return Decision::Unqualified;
        const auto& plan = *state.PlanOwner();
        const auto [pixelRules, pixelCount] = plan.Candidates(pixel.hash, true);
        if (pixelCount != 1 || !eligible_[pixelRules->program] || !pixelRules->MatchesDraw(draw.drawIndexed, draw.firstIndex,
            draw.indexCount, draw.drawIndexed ? static_cast<std::uint32_t>(draw.baseVertex) : draw.firstVertex)) return Decision::Unqualified;
        const auto [vertexRules, vertexCount] = plan.Candidates(vertex.hash, true);
        for (std::size_t index = 0; index < vertexCount; ++index)
        {
            const auto& program = plan.Programs()[vertexRules[index].program];
            if (!program.commands[0].empty() || !program.commands[1].empty()) return Decision::Unqualified;
        }
        struct Inputs { Binding vertex; float filter; } inputs{{vertex.object, 0, vertex.generation}, ShaderOverrideFilter(vertexRules, vertexCount)};
        CommandQueries queries; queries.context = &inputs;
        queries.readBinding = [](void* self, Target target, Binding& binding) noexcept {
            if (target != Target{TargetKind::VertexShader, 0}) return false;
            binding = static_cast<Inputs*>(self)->vertex; return true;
        };
        queries.filterIndex = [](void* self, const Plan&, const MatchQuery& query, float& value) noexcept {
            const auto& inputs = *static_cast<Inputs*>(self);
            if (query.target != Target{TargetKind::VertexShader, 0} || query.binding != inputs.vertex) return false;
            value = inputs.filter; return true;
        };
        const ProgramInvocation root{pixelRules->program, {}};
        const auto result = state.PrepareDraw(&root, 1, draw, queries, InvalidId, nullptr, 0, nullptr, selection, true);
        if (!result) return Decision::Unqualified;
        const auto& batch = result.batch;
        const bool isolated = batch.final && batch.includesDrawBoundary && batch.count == 1 &&
            batch.actions[0].op == ActionOp::OriginalDrawBoundary && batch.actions[0].skipOriginal == batch.skipOriginal;
        const auto decision = !isolated ? Decision::Unqualified : batch.skipOriginal ? Decision::Hidden : Decision::Visible;
        state.Discard();
        return decision;
    }
};
}
