#pragma once
#include "GimiOutlineContract.h"
#include <algorithm>
#include <string_view>

namespace gimi { namespace diffuse {
// Exact supplied TexFx template, content-qualified at Load/Present only.
// Adapted from third_party/texfx-diffuse; see SOURCE.md and LICENSE.
inline constexpr std::string_view Pattern = R"gimiDiffuse((?(DEFINE)(?# This is where the Contract Demons are stored.)(?'fl'-?\d+\.?\d{0,6})(?'cmp'\.[xyzw]{1,4})(?'l1'l\((?&fl)\))(?'l4'l\((?&fl),\h(?&fl),\h(?&fl),\h(?&fl)\))(?'r'-?r\d\d?\.[xyzw]{1,4})(?'v'-?v\d\d?\.[xyzw]{1,4})(?'rv'-?[rv]\d\d?\.[xyzw]{1,4})(?'cb'-?cb\d\[\d+\]\.[xyzw]{1,4})(?'icb'icb\[-?r\d\d?\.[xyzw]{1,4}\h\+\h-?\d+\]\.[xyzw]{1,4})(?'dcl2d'dcl_resource_texture[12dcube]{2,4}\h\(float,float,float,float\)\ht\d\d?\n)(?'dclin'dcl_input_ps[\w\h]+(?&v)\n)(?'s2d'sample_[b_]{0,2}(aoffimmi_)?indexable(\(\d,\d,\d\))?\(texture2d\)\(float,float,float,float\))((?'oop'\w+\h(?'oo1'o1(?&cmp))|(?'oo2'o2(?&cmp))|(?'oo4'o4(?&cmp)|o\d(?&cmp)),\h.+))(?'br'(?:.*\n)*?)(?'r3'-?r\d\d?\.[xyzw]{3})(?'txcp'-?[rv]\d\d?\.[xyz][yzw][xyz][xyz]))(?s)(?'MatchDiffuse'(?&dcl2d){3,}(?&dclin){3,}(?'backface'dcl_input_ps_sgv\hconstant\hv\d{1,2}\.x,\his_front_face\n)?dcl_output\ho0\.xyzw\ndcl_output\ho1\.xyzw\ndcl_output\ho2\.xyzw\ndcl_output\ho3\.x\ndcl_output\ho4\.x\ndcl_output\ho5\.x\ndcl_temps\h\d\d?.*)(?'ModestyA'\h*lt\h(?&r),\h((?&cb)|(?&r)),\h)l\(0\.950000\)\n(?'ModestyB'\h*if_nz\h(?&r)\n\h+div\h(?&r),\h(?&v),\h(?&v)\n\h+mul\h(?&r),\h(?&r),\h(?&cb)\n\h+mul\h(?&r),\h(?&r),\h(?&l4)\n\h+ge\h(?&r),\h(?&r),\h(?&r)\n\h+frc\h(?&r),\h\|(?&r)\|\n\h+movc\h(?&r),\h(?&r),\h(?&r),\h(?&r)\n\h+mul\h(?&r),\h(?&r),\h(?&l4)\n\h+ftou\h(?&r),\h(?&r)\n\h+dp\d\h(?&r),\h(?&cb),\h(?&icb)\n\h+dp\d\h(?&r),\h(?&cb),\h(?&icb)\n\h+dp\d\h(?&r),\h(?&cb),\h(?&icb)\n\h+dp\d\h(?&r),\h(?&cb),\h(?&icb)\n\h+dp\d\h(?&r),\h(?&r),\h(?&icb)\n\h+mad\h(?&r),\h((?&cb)|(?&r)),\h(?&l1),\h(?&r)\n\h+add\h(?&r),\h(?&r),\h(?&l1)\n\h+lt\h(?&r),\h(?&r),\h(?&l1)\n)(?'Modesty'\h*discard_n?z\h(?&r)\n)(?'TillTexcord'.*)(?!\w+\nne+?)(?'sample'^(?&s2d)(?'clr'\h(?&r3))[xyzw]?,\h(?'txc'(?&txcp)),\ht[012]\.[xyzw]{4},\h(?'s's\d)(,\h(?'bias'((?&cb)|(?&r))))?)\n(?'Tillo1w'.*)(?'o1w'^\h*(?'o1wop'\w+)\ho1.(?'o1c'[xyz]{1,3})?)w,\h(?'o1wreg'(?&r))\n(?'Tillo4'.*)(?'Bloom'^mov\ho4.x,\h)(?'o4xReg'(?&r))\n(?'TillRet'.*)ret)gimiDiffuse";
inline constexpr std::string_view Replacement = R"gimiDiffuse(${MatchDiffuse}ld_indexable(texture1d)(float,float,float,float) ${ini69}.xyzw, l(69,0), t120.xyzw\nftou ${msg}.x, ${ini69}.x\nand ${msg}.y, ${msg}.x, l(0x20)\nmovc ${r0}.x, ${msg}.y, l(0.1), l(0.95)\n${ModestyA}${r0}.x\n${ModestyB}and ${msg}.z, ${msg}.x, l(0x10)\nor ${msg}.z, ${msg}.z, ${msg}.y\nif_nz ${msg}.z\n${Modesty}endif\n${TillTexcord}\nmov ${texcoord}.xyzw, ${txc}\n${sample}\n${clr:+ld_indexable(texture1d)(float,float,float,float) ${ini69}.xyzw, l(69,0), t120.xyzw\nftou ${msg}.x, ${ini69}.x\nand ${msg}.y, ${msg}.x, l(0x3)\nieq ${msg}.y, ${msg}.y, l(0x2)\nif_nz ${msg}.y\nresinfo_indexable(texture2d)(float,float,float,float) ${dim}.xyyy, l(0), t69.xyzw\nif_nz ${dim}.xyyy\nsample_indexable(texture2d)(float,float,float,float) ${tex69}.xyzw, ${texcoord}.xyzw, t69.xyzw, ${s}\nge ${r2}.w, ${tex69}.w, l(0.03125)\nif_nz ${r2}.w\nlt ${r2}.w, ${tex69}.w, l(0.25)\nendif\nif_nz ${r2}.w\nld_indexable(texture1d)(float,float,float,float) ${ini70}.xyzw, l(70,0), t120.xyzw\nmov ${r0}.zw, l(0.000000, 0.000000, -1.000000, 0.666667)\nmov ${r1}.zw, l(0.000000, 0.000000, 0.000000, -0.333333)\nmov ${r2}.xyz, ${clr}\nmov ${r0}.xy, ${r2}.zyzz\nmov ${r1}.xy, ${r0}.yxyy\nlt ${r2}.y, ${r0}.y, ${r2}.z\nmovc ${r0}.xyzw, ${r2}.yyyy, ${r0}.xyzw, ${r1}.xyzw\nlt ${r1}.x, ${r2}.x, ${r0}.x\nmov r3.xyz, ${r0}.xywx\nmov r3.w, ${r2}.x\nmov ${r0}.xyw, r3.wywx\nmovc ${r0}.xyzw, ${r1}.xxxx, r3.xyzw, ${r0}.xyzw\nmin ${r1}.x, ${r0}.y, ${r0}.w\nadd ${r1}.x, ${r0}.x, -${r1}.x\nmad ${r1}.y, ${r1}.x, l(6.000000), l(0.000000)\nadd ${r0}.y, -${r0}.y, ${r0}.w\ndiv ${r0}.y, ${r0}.y, ${r1}.y\nadd ${r0}.y, ${r0}.y, ${r0}.z\nadd ${r0}.z, ${ini70}.y, |${r0}.y|\nge ${r0}.w, ${r0}.z, -${r0}.z\nfrc ${r0}.z, |${r0}.z|\nmovc ${r0}.z, ${r0}.w, ${r0}.z, -${r0}.z\nge ${r0}.w, |${r0}.y|, l(0.266000)\nmov ${r0}.w, l(1.0)\nmovc ${r0}.y, ${r0}.w, ${r0}.z, |${r0}.y|\nadd ${r0}.yzw, ${r0}.yyyy, l(0.000000, 1.000000, 0.666667, 0.333333)\nfrc ${r0}.yzw, ${r0}.yyzw\nmad ${r0}.yzw, ${r0}.yyzw, l(0.000000, 6.000000, 6.000000, 6.000000), l(0.000000, -3.000000, -3.000000, -3.000000)\nadd_sat ${r0}.yzw, |${r0}.yyzw|, l(0.000000, -1.000000, -1.000000, -1.000000)\nadd ${r0}.yzw, ${r0}.yyzw, l(0.000000, -1.000000, -1.000000, -1.000000)\nadd ${r1}.y, ${r0}.x, l(0.000000)\nadd ${r0}.x, ${r0}.x, ${ini70}.w\ndiv ${r1}.x, ${r1}.x, ${r1}.y\nadd ${r1}.x, ${r1}.x, ${ini70}.z\nmad ${r0}.yzw, ${r1}.xxxx, ${r0}.yyzw, l(0.000000, 1.000000, 1.000000, 1.000000)\nmul ${clr}, ${r0}.yzwy, ${r0}.xxxx\nendif\nendif\nendif\n}${Tillo1w}${o1wop} ${storage}.w, ${o1wreg}\n${o1c:+${o1w}, ${o1wreg}\n}${Tillo4}mov ${storage}.x, ${o4xReg}\n${TillRet}ld_indexable(texture1d)(float,float,float,float) ${ini69}.xyzw, l(69,0), t120.xyzw\nftou ${msg}.x, ${ini69}.x\nand ${msg}.y, ${msg}.x, l(0x1)\nif_z ${msg}.y\nmov ${tex69}.xyzw, l(0.000000, 0.000000, 0.000000, 0.000000)\nresinfo_indexable(texture2d)(float,float,float,float) ${dim}.xyyy, l(0), t69.xyzw\nif_nz ${dim}.xyyy\nsample_indexable(texture2d)(float,float,float,float) ${tex69}.xyzw, ${texcoord}.xyzw, t69.xyzw, ${s}\nendif\nmovc ${tex69}.x, ${tex69}.x, ${tex69}.x, ${ini69}.w\ndp3 ${r0}.x, ${tex69}.xyzx, ${tex69}.xyzx\nne ${r0}.x, ${r0}.x, l(0.000000)\nand ${r0}.x, ${r0}.x, l(0x3f800000)\nif_nz ${r0}.x\nld_indexable(texture1d)(float,float,float,float) ${ini70}.xyzw, l(70,0), t120.xyzw\nlt ${msg}.y, ${ini70}.x, l(-1.000000)\nmovc ${ini70}.x, ${msg}.y, ${ini70}.x, l(0.0)\nif_nz ${ini70}.x\neq ${ini70}.w, ${tex69}.x, l(0.000000)\ndiscard_nz ${ini70}.w\neq ${ini70}.w, ${tex69}.x, l(1.000000)\ndiscard_nz ${ini70}.w\neq ${ini70}.w, ${ini70}.x, l(-20.000000)\nif_z ${ini70}.w\nmov o6.x, ${tex69}.x\nmov o6.y, l(0.0)\nelse\nmov o6.y, ${tex69}.x\nmov o6.x, l(0.0)\nendif\nmov o6.w, ${tex69}.x\nmov o6.z, l(0.0)\nelse\ndiscard_nz ${tex69}.x\nendif\nif_nz ${tex69}.y\nmad_sat o1.w, ${tex69}.y, ${ini69}.y, ${storage}.w\nelse\nmov o1.w, ${storage}.w\nendif\nif_nz ${tex69}.z\nmad_sat o4.x, ${tex69}.z, ${ini69}.z, ${storage}.x\nelse\nmov o4.x, ${storage}.x\nendif\nelse\nmov o1.w, ${storage}.w\nmov o4.x, ${storage}.x\nendif\nelse\nmov o1.w, ${storage}.w\nmov o4.x, ${storage}.x\nendif\nret)gimiDiffuse";
inline constexpr std::array<std::string_view, 10> Temps = {"dim", "ini69", "ini70", "msg", "r0", "r1", "r2", "storage", "tex69", "texcoord"};
inline constexpr std::array<std::string_view, 4> Declarations = {"dcl_resource_texture1d(float,float,float,float)t120", "dcl_resource_texture2d(float,float,float,float)t72", "dcl_resource_texture2d(float,float,float,float)t69", "dcl_outputo6.xyzw"};
inline bool ExactTemplate(const ShaderRegexGroup& group)
{
    if (group.models.size() != 1 || group.models.front() != ShaderModel::PS50 ||
        group.patterns.size() != 1 || !group.patterns.front().replace ||
        group.patterns.front().pattern != Pattern || group.patterns.front().replacement != Replacement ||
        group.temps.size() != Temps.size() || group.declarations.size() != Declarations.size()) return false;
    for (std::size_t i = 0; i < Temps.size(); ++i) if (group.temps[i] != Temps[i]) return false;
    for (std::size_t i = 0; i < Declarations.size(); ++i)
        if (outline::CompactDeclaration(group.declarations[i]) != Declarations[i]) return false;
    return true;
}
// Ordered literals from the pinned pattern. A missing literal proves no
// match; keep PCRE2 responsible for all captures, whitespace, and syntax.
inline bool MayMatch(std::string_view text) noexcept
{
    const auto asciiLower = [](unsigned char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
    };
    const auto equal = [&](unsigned char a, unsigned char b) { return asciiLower(a) == b; };
    const auto starts = [&](std::string_view line, std::string_view literal) {
        return line.size() >= literal.size() && std::equal(literal.begin(), literal.end(), line.begin(),
            [&](unsigned char a, unsigned char b) { return equal(b, a); });
    };
    // This literal ends at a newline, so the remaining view starts on an
    // actual assembly line. The case-insensitive PCRE2 rule has LF anchors.
    constexpr std::string_view threshold = "l(0.950000)\n";
    const auto found = std::search(text.begin(), text.end(), threshold.begin(), threshold.end(), equal);
    if (found == text.end()) return false;
    auto tail = text.substr(static_cast<std::size_t>(found - text.begin()) + threshold.size());
    bool sampled = false;
    const auto hspace = [](unsigned char c) { return c == ' ' || c == '\t' || c == 0xa0; };
    while (!tail.empty())
    {
        const auto end = tail.find('\n');
        const auto line = tail.substr(0, end);
        if (sampled && line.size() >= 6 && starts(line, "mov") && hspace(static_cast<unsigned char>(line[3])) &&
            starts(line.substr(4), "o4")) return true;
        sampled |= starts(line, "sample_");
        if (end == tail.npos) break;
        tail.remove_prefix(end + 1);
    }
    return false;
}
} } // namespace gimi::diffuse
