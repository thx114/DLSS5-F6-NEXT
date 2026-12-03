#pragma once

#include "GimiPlan.h"
#include "GimiSelection.h"
#include <algorithm>

namespace gimi::runtime
{
struct SelectedComponent
{
    std::string component;
    Target target;
};

enum class ComponentError { None, InvalidName, TooLong, MixedSyntax, InvalidTarget, DuplicateName, MixedInput };

inline const char* ComponentErrorMessage(ComponentError error)
{
    switch (error)
    {
    case ComponentError::None: return "";
    case ComponentError::InvalidName: return "Use 1-64 nonempty component names, up to 255 bytes each.";
    case ComponentError::TooLong: return "Qualified component lists allow 8192 bytes and legacy lists allow 255.";
    case ComponentError::MixedSyntax: return "Use all plain names or all target@name, with one @ per entry.";
    case ComponentError::InvalidTarget: return "Use ib, vb0..7, ps-t0..127, vs-t0..127, vs or ps.";
    case ComponentError::DuplicateName: return "Canonical component names must be distinct.";
    case ComponentError::MixedInput: return "Choose serialized components or structured entries.";
    }
    return "Invalid component selection.";
}

inline Target SelectionTarget(std::string_view text)
{
    if (text == "ib") return {TargetKind::IndexBuffer, 0};
    if (text == "vs") return {TargetKind::VertexShader, 0};
    if (text == "ps") return {TargetKind::PixelShader, 0};

    struct Binding { std::string_view prefix; unsigned limit; TargetKind kind; };
    constexpr Binding bindings[] = {{"vb", GimiVertexSlots, TargetKind::VertexBuffer},
        {"ps-t", 128, TargetKind::PixelTexture}, {"vs-t", 128, TargetKind::VertexTexture}};
    for (const auto& binding : bindings)
    {
        if (!text.starts_with(binding.prefix)) continue;
        const auto digits = text.substr(binding.prefix.size());
        if (digits.empty() || digits.size() > 3) break;
        unsigned slot = 0;
        for (const char ch : digits)
        {
            if (ch < '0' || ch > '9') return {};
            slot = slot * 10 + ch - '0';
        }
        if (slot < binding.limit) return {binding.kind, slot};
    }
    return {};
}

struct ParsedComponents
{
    std::vector<SelectedComponent> entries;
    ComponentError error = ComponentError::None;
};

inline ParsedComponents ParseComponents(const Selection& selection)
{
    ParsedComponents parsed;
    if (selection.PackageMode()) return parsed;
    const auto append = [&](std::string_view name, std::string_view trigger) {
        auto component = LowerAscii(Trim(name));
        if (component.empty() || component.size() > 255 || parsed.entries.size() >= MaxComponentSelections)
            return ComponentError::InvalidName;
        const auto target = SelectionTarget(LowerAscii(Trim(trigger)));
        if (target.kind == TargetKind::Null) return ComponentError::InvalidTarget;
        if (std::any_of(parsed.entries.begin(), parsed.entries.end(), [&](const auto& existing) {
                return existing.component == component;
            })) return ComponentError::DuplicateName;
        parsed.entries.push_back({std::move(component), target});
        return ComponentError::None;
    };

    if (!selection.entries.empty())
    {
        if (!selection.component.empty()) return {{}, ComponentError::MixedInput};
        for (const auto& entry : selection.entries)
            if (const auto error = append(entry.component, entry.trigger); error != ComponentError::None)
                return {{}, error};
        return parsed;
    }

    std::string_view remaining = selection.component;
    const bool qualified = remaining.find('@') != remaining.npos;
    if (remaining.size() > (qualified ? 8192u : 255u)) return {{}, ComponentError::TooLong};
    for (;;)
    {
        const auto delimiter = remaining.find('|');
        const auto token = remaining.substr(0, delimiter);
        auto trigger = std::string_view(selection.trigger);
        auto name = token;
        if (qualified)
        {
            const auto at = token.find('@');
            if (at == token.npos || token.find('@', at + 1) != token.npos) return {{}, ComponentError::MixedSyntax};
            trigger = token.substr(0, at);
            name = token.substr(at + 1);
        }
        if (const auto error = append(name, trigger); error != ComponentError::None) return {{}, error};
        if (delimiter == remaining.npos) return parsed;
        remaining.remove_prefix(delimiter + 1);
    }
}
} // namespace gimi::runtime
