#pragma once
#include "GimiPlan.h"
#include <algorithm>

namespace gimi::cameraFade
{
inline bool ExactPattern(const ShaderRegexGroup& group)
{
    if (group.models.size() != 3 || group.sections.size() != 3 || group.patterns.size() != 1 ||
        !group.temps.empty() || !group.declarations.empty() || group.hasFilterIndex) return false;
    for (auto model : {ShaderModel::PS40, ShaderModel::PS41, ShaderModel::PS50})
        if (std::find(group.models.begin(), group.models.end(), model) == group.models.end()) return false;
    const auto& rule = group.patterns.front();
    if (!rule.replace || rule.replacement != R"(mov ${noise}, l(0.000000)\n)") return false;
    constexpr std::string_view prefix = R"ap(dp2 (?P<noise>r[0-9]+\.[xyzw]), v[0-9]+\.xyxx, l\(0\.0671105608, 0\.00583714992, 0\.000000, 0\.000000\)\nfrc (?P=noise), (?P=noise)\nmul (?P=noise), (?P=noise), l\(52\.982918\)\nfrc (?P=noise), (?P=noise)\nadd (?P=noise), -(?P=noise), (?P<material>cb[0-9]+)\[)ap";
    constexpr std::string_view middle = R"ap(\nlt (?P=noise), (?P=noise), l\(0\.000000\)\ndiscard_nz (?P=noise)\n(?=(?:mul (?P<uv>r[0-9]+)\.xyzw, v[0-9]+\.xyxy, (?P=material)\[)ap";
    constexpr std::string_view sample = R"ap(\]\.xyzw\nsample(?:_indexable\(texture2d\)\(float,float,float,float\))? r[0-9]+\.[xyzw]+, (?P=uv)\.xyxx, t[0-9]+\.[xyzw]+, s[0-9]+\n)ap";
    constexpr std::string_view normal = R"ap(|dp3 (?P<len>r[0-9]+\.[xyzw]), (?P<normal>v[0-9]+\.xyzx), (?P=normal)\nrsq (?P=len), (?P=len)\nmul r[0-9]+\.xyz, r[0-9]+\.[xyzw]{4}, (?P=normal)\n)ap";
    constexpr std::string_view position = R"ap(|mov (?P<pos>r[0-9]+)\.x, v2\.w\nmov (?P=pos)\.y, v3\.w\nmov (?P=pos)\.z, v4\.w\nadd r[0-9]+\.xyz, -(?P=pos)\.xyzx, cb[0-9]+\[5\]\.xyzx\n)ap";
    struct Variant { std::string_view fade, uv, alternative; };
    const Variant variants[] = {{R"(73\]\.z)", "71", {}}, {R"(34\]\.y)", "32", {}}, {R"(32\]\.y)", "30", normal},
                                {R"(17\]\.z)", "22", position}, {R"(4\]\.x)", "9", {}}, {R"(0\]\.y)", "4", {}}};
    for (const auto& variant : variants)
    {
        std::string_view pattern = rule.pattern;
        bool matches = true;
        for (auto part : {prefix, variant.fade, middle, variant.uv, sample, variant.alternative, std::string_view{"))"}})
        {
            if (!pattern.starts_with(part)) { matches = false; break; }
            pattern.remove_prefix(part.size());
        }
        if (matches && pattern.empty()) return true;
    }
    return false;
}
}
