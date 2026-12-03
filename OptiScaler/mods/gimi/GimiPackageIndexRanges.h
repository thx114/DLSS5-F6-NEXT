#pragma once

#include "GimiCommands.h"
#include <algorithm>
#include <span>

namespace gimi::runtime
{
inline std::vector<Target> PackageCheckTargets(const Plan& plan)
{
    std::vector<Target> targets;
    std::vector<bool> visited(plan.Programs().size());
    const auto visit = [&](auto&& self, Id id) -> void {
        if (visited[id]) return;
        visited[id] = true;
        for (const auto& command : plan.Programs()[id].commands[0])
        {
            if (command.op == CommandOp::Run) { self(self, command.index); continue; }
            if (command.op != CommandOp::Check) continue;
            const auto target = command.sourceTarget;
            if ((target.kind == TargetKind::IndexBuffer || (target.kind == TargetKind::VertexBuffer && target.index < GimiVertexSlots) ||
                target.kind == TargetKind::VertexTexture || target.kind == TargetKind::PixelTexture) &&
                std::find(targets.begin(), targets.end(), target) == targets.end()) targets.push_back(target);
        }
    };
    for (Id id = 0; id < plan.Programs().size(); ++id)
    {
        const auto kind = plan.Programs()[id].kind;
        if (kind == ProgramKind::ShaderOverride || kind == ProgramKind::ShaderRegex ||
            kind == ProgramKind::TextureOverride) visit(visit, id);
    }
    return targets;
}

class PackageIndexRanges
{
    using Range = std::pair<std::uint32_t, std::uint32_t>;
    std::vector<Range> ranges_;
public:
    void Compile(std::span<const OverrideSpec> rules, std::span<const std::uint8_t> programs,
                 std::span<const Target> ingresses, bool observers, bool cameraOnly)
    {
        ranges_.clear();
        if (observers || cameraOnly || ingresses.size() != 1 || ingresses.front() != Target{TargetKind::IndexBuffer, 0}) return;
        for (const auto& rule : rules)
        {
            if (rule.program >= programs.size()) { ranges_.clear(); return; }
            if (!(programs[rule.program] & SelectPackageCheck)) continue;
            if (rule.shader || rule.matchKind != OverrideMatchKind::Hash || !rule.hasFirstIndex || !rule.hasIndexCount ||
                rule.indexCountComparison != UnsignedComparison::Equal) { ranges_.clear(); return; }
            ranges_.emplace_back(rule.firstIndex, rule.indexCount);
        }
        std::sort(ranges_.begin(), ranges_.end());
        ranges_.erase(std::unique(ranges_.begin(), ranges_.end()), ranges_.end());
    }
    bool Excludes(bool indexed, std::uint32_t first, std::uint32_t count) const noexcept
    {
        return indexed && !ranges_.empty() && !std::binary_search(ranges_.begin(), ranges_.end(), Range{first, count});
    }
};
}
