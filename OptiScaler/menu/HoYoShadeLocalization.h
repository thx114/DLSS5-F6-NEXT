#pragma once
#include <integration/HoYoShadeEditor.h>
#include <span>
#include <string_view>

namespace HoYoShade::Localization
{
// Presentation only. The shader filename, technique, uniform and option index
// remain the keys used by the effect editor and by existing presets.
struct Text {
    std::string_view key;
    const char* label;
    const char* tooltip = nullptr;
    const char* help = nullptr;
};
struct Effect {
    std::string_view filename;
    std::span<const Text> techniques;
    std::span<const Text> uniforms;
};

inline constexpr const char* PresetSaveMessage(Editor::SaveResult result, bool english)
{
    using Editor::SaveResult;
    switch (result) {
    case SaveResult::Pending: return english ? "Saving filter preset after the current edit…" : "正在等待当前修改完成，然后保存滤镜预设…";
    case SaveResult::Saved: return english ? "F6 filter preset saved." : "F6 滤镜预设已保存。";
    case SaveResult::IoError: return english ? "Could not write the F6 filter preset." : "无法写入 F6 滤镜预设。";
    case SaveResult::EditFailed: return english ? "Filter preset was not saved because the current edit failed." : "当前修改未生效，滤镜预设未保存。";
    default: return nullptr;
    }
}

inline constexpr Text Definitions[] = {
    {"MXAO_AO_TYPE", "遮蔽算法", "0：GTAO；1：立体角；2：可见性位掩码；3：可见性位掩码＋立体角。"},
    {"MXAO_USE_LAUNCHPAD_NORMALS", "使用 Launchpad 法线", "0：使用 MXAO 的深度法线；1：允许混入 Launchpad 的法线。"},
    {"LAUNCHPAD_DEBUG_OUTPUT", "启用 Launchpad 调试输出"},
    {"SMAA_USE_EXTENDED_EDGE_DETECTION", "扩展边缘检测"},
    {"ENABLE_SOLARIS_REGRADE_PARITY", "启用 Solaris 与 ReGrade 联动"},
    {"SOLARIS_PERF_MODE", "Solaris 性能模式"},
    {"SOLARIS_ARTISTIC_MODE", "Solaris 艺术模式"},
};

inline constexpr Text LaunchpadTechniques[] = {
    {"MartysMods_Launchpad", "iMMERSE: Launchpad 前置处理", "为其他滤镜准备法线、光流等数据。需要这些数据的滤镜应排在 Launchpad 之后。"},
};
inline constexpr Text LaunchpadUniforms[] = {
    {"OPTICAL_FLOW_Q", "光流质量", "提高运动估计的准确度；启用光流时会增加开销。"},
    {"HOYO_NORMAL_RADIUS", "法线平滑半径", "调整空间平滑的范围。1 为原始半径；需选择平滑法线模式。增大可柔化低面数模型的过渡，不改变模型轮廓。"},
    {"NORMALS_MODE", "法线模式", "基础：仅从深度计算法线。\n平滑：减少模型表面的块状明暗过渡，开销较高。\n平滑＋纹理：额外加入表面凹凸细节。"},
    {"TEXTURED_NORMALS_QUALITY_ENUM", "纹理法线质量"},
    {"TEXTURED_NORMALS_RADIUS", "纹理法线采样半径"},
    {"TEXTURED_NORMALS_INTENSITY", "纹理法线强度", "数值越高，表面凹凸越明显。"},
    {"DEBUG_MODE", "调试输出"},
};

inline constexpr Text MxaoTechniques[] = {
    {"MartysMods_MXAO", "iMMERSE: MXAO 环境光遮蔽", "根据屏幕深度模拟墙角、缝隙和接触处的阴影。"},
};
inline constexpr Text MxaoUniforms[] = {
    {"HOYO_NORMAL_BLEND", "平滑法线混合量", "0 使用深度直接计算的法线，1 使用 Launchpad 提供的法线。需启用 MXAO_USE_LAUNCHPAD_NORMALS，并将 Launchpad 排在 MXAO 前。"},
    {"MXAO_GLOBAL_SAMPLE_QUALITY_PRESET", "采样质量", "主要的性能选项。质量越高，采样越多；较大的半径通常需要更高质量。"},
    {"SHADING_RATE", "每帧采样比例", "每帧计算全部、二分之一或四分之一像素的遮蔽。"},
    {"MXAO_SAMPLE_RADIUS", "遮蔽采样半径", "半径越大，越强调大范围遮蔽，细小的接触阴影可能减弱。"},
    {"MXAO_WORLDSPACE_ENABLE", "随距离增加半径"},
    {"MXAO_SSAO_AMOUNT", "环境光遮蔽强度", "调整阴影强度。过高可能使暗部压成纯黑。"},
    {"MXAO_FADE_DEPTH", "淡出距离", "数值越大，越远的物体仍会有环境光遮蔽。"},
    {"MXAO_FILTER_SIZE", "滤波质量"},
    {"MXAO_DEBUG_VIEW_ENABLE", "仅显示遮蔽图"},
    {"HELP1", nullptr, nullptr,
        "MXAO_AO_TYPE（遮蔽算法）\n"
        "0：GTAO，反差较高，速度快。\n"
        "1：立体角，过渡更平滑，速度最快。\n"
        "2：可见性位掩码，质量更高，速度较慢（DX11 及以上）。\n"
        "3：可见性位掩码＋立体角，过渡更平滑。\n\n"
        "MXAO_USE_LAUNCHPAD_NORMALS（法线来源）\n"
        "0：根据深度直接计算法线。\n"
        "1：使用 Launchpad 的法线，支持平滑处理，开销更高。"},
};

inline constexpr Text FilmGrainTechniques[] = {
    {"MartyMods_FilmGrain", "iMMERSE: 胶片颗粒", "模拟真实胶片颗粒，也可切换为数码相机感光噪点。"},
};
inline constexpr Text FilmGrainUniforms[] = {
    {"GRAIN_TYPE", "颗粒类型"}, {"FILM_MODE", "胶片模式"},
    {"GRAIN_FPS", "颗粒刷新速率", "降低颗粒刷新速率可减少过快闪动，显示器的响应特性可能使亮度略有变化。"},
    {"GRAIN_INTENSITY_ANALOG", "胶片颗粒强度", "强度越低，每像素的颗粒越多，平均后的颜色越均匀。"},
    {"GRAIN_DISPERSION_ANALOG", "颗粒离散度", "0 表示各像素模拟相同数量的颗粒。增大后，染料云大小与噪点强度的差异更明显。"},
    {"GRAIN_SIZE", "卤化银晶粒大小", "模拟胶片扫描时染料云跨像素扩散。晶粒越大，扩散越明显。"},
    {"FILM_CURVE_GAMMA", "胶片曲线肩部", "提高数值可提亮画面。"},
    {"FILM_CURVE_TOE", "胶片曲线趾部", "控制暗部亮度。"},
    {"GRAIN_INTENSITY_DIGITAL", "感光噪点强度"}, {"GRAIN_SAT", "噪点饱和度"},
    {"GRAIN_USE_BAYER", "使用拜耳阵列的 RGB 权重", "模拟传感器中较多的绿色采样点，降低绿色通道噪点，使暗部颗粒略偏粉色。黑白模式下无效。"},
};

inline constexpr Text SharpenTechniques[] = {
    {"MartyMods_Sharpen", "iMMERSE: 锐化", "利用深度增强局部对比度，突出纹理细节并减轻 TAA 模糊。"},
};
inline constexpr Text SharpenUniforms[] = {
    {"SHARP_AMT", "锐化强度"}, {"QUALITY", "锐化预设"},
};

inline constexpr Text SmaaTechniques[] = {
    {"MartysMods_AntiAliasing", "iMMERSE: SMAA 抗锯齿", "检测锯齿边缘并沿边缘进行混合。"},
    {"MartysMods_AntiAliasing_Prepass", "iMMERSE: SMAA 预处理"},
};
inline constexpr Text SmaaUniforms[] = {
    {"EDGE_DETECTION_MODE", "边缘检测方式"},
    {"SMAA_THRESHOLD", "边缘检测阈值", "漏检边缘时可略微降低。"},
    {"SMAA_DEPTH_THRESHOLD", "深度边缘阈值", "深度边缘漏检时可略微降低。"},
    {"SMAA_MAX_SEARCH_STEPS", "水平及垂直搜索步数", "限制沿水平和垂直方向搜索边缘的距离。"},
    {"SMAA_MAX_SEARCH_STEPS_DIAG", "对角搜索步数", "限制沿对角线搜索边缘的距离。"},
    {"SMAA_CORNER_ROUNDING", "拐角平滑度", "控制拐角处的抗锯齿比例。"},
    {"SMAA_PREDICATION", "启用自适应阈值"},
    {"SMAA_PREDICATION_THRESHOLD", "辅助缓冲阈值", "控制用于局部判断的辅助缓冲阈值。"},
    {"SMAA_PREDICATION_SCALE", "全局阈值倍率", "缩放亮度或色彩边缘的全局检测阈值。"},
    {"SMAA_PREDICATION_STRENGTH", "局部阈值调节强度", "控制局部检测阈值降低的幅度。"},
    {"DebugOutput", "调试输出"},
};

inline constexpr Text SolarisTechniques[] = {
    {"MartysMods_SOLARIS", "iMMERSE: Solaris 泛光", "调整泛光和曝光。与 ReGrade 一起使用时应紧排在 ReGrade 之前。"},
};
inline constexpr Text SolarisUniforms[] = {
    {"HDR_EXPOSURE", "曝光偏移（对数）"}, {"HDR_WHITEPOINT", "HDR 白点（对数）"},
    {"HDR_BLOOM_INT", "泛光强度"}, {"HDR_BLOOM_RADIUS", "泛光半径"},
    {"HDR_BLOOM_BLEND", "混合模式"}, {"HDR_BLOOM_HAZYNESS", "泛光雾化程度"},
    {"BLOOM_HQ_DOWNSAMPLING", "使用高分辨率输入"}, {"BLOOM_DEPTH_MASK", "深度遮罩"},
    {"BLOOM_DEPTH_MASK_STRENGTH", "深度遮罩强度"},
};

inline constexpr Effect Effects[] = {
    {"MartysMods_LAUNCHPAD.fx", LaunchpadTechniques, LaunchpadUniforms},
    {"MartysMods_MXAO.fx", MxaoTechniques, MxaoUniforms},
    {"MartysMods_FILMGRAIN.fx", FilmGrainTechniques, FilmGrainUniforms},
    {"MartysMods_SHARPEN.fx", SharpenTechniques, SharpenUniforms},
    {"MartysMods_SMAA.fx", SmaaTechniques, SmaaUniforms},
    {"MartysMods_SOLARIS.fx", SolarisTechniques, SolarisUniforms},
};

inline constexpr Text Categories[] = {
    {"Global", "全局"}, {"Blending", "混合"}, {"Debug", "调试"},
    {"HoYo Character Smoothing", "角色法线平滑"}, {"Normal Mapping", "法线贴图"},
    {"Textured Normals", "纹理法线"}, {"Motion Estimation / Optical Flow", "运动估计／光流"},
    {"Preprocessor definition Documentation", "编译定义说明"},
    {"Parameters for Analog Film Grain", "胶片颗粒参数"}, {"Parameters for ISO Noise", "感光噪点参数"},
};

inline constexpr Text Choices[] = {
    {"Low", "低"}, {"Medium", "中"}, {"High", "高"}, {"Very High", "很高"},
    {"Ultra", "超高"}, {"Extreme", "极高"}, {"IDGAF", "最高"},
    {"Full Rate", "全量（100%）"}, {"Half Rate", "半量（50%）"}, {"Quarter Rate", "四分之一（25%）"},
    {"Basic", "基础"}, {"Smoothed", "平滑"}, {"Smoothed + Textured", "平滑＋纹理"},
    {"All", "全部"}, {"Optical Flow", "光流"}, {"Optical Flow Vectors", "光流矢量"},
    {"Normals", "法线"}, {"Depth", "深度"},
    {"Analog Film Grain", "胶片颗粒"}, {"Digital ISO Noise", "数码感光噪点"},
    {"Monochrome", "黑白"}, {"Color", "彩色"}, {"Static", "静态"}, {"Native", "随游戏帧率"},
    {"Simple", "简单"}, {"Advanced", "高级"},
    {"Luminance edge detection", "亮度边缘"}, {"Color edge detection (max)", "色彩边缘（最大值）"},
    {"Color edge detection (weighted)", "色彩边缘（加权）"}, {"Depth edge detection", "深度边缘"},
    {"None", "关闭"}, {"View edges", "查看边缘"}, {"View weights", "查看权重"},
    {"Energy Conserving (physically accurate)", "能量守恒（物理准确）"}, {"HDR Drama", "HDR 强对比"},
    {"Orton", "奥顿柔光"}, {"Dreamy", "梦幻"}, {"Depth Blend", "深度混合"}, {"Screen", "滤色"},
};

inline const Effect* FindEffect(std::string_view filename)
{
    for (const auto& effect : Effects)
        if (effect.filename == filename) return &effect;
    return nullptr;
}

inline const Text* Find(std::span<const Text> list, std::string_view key)
{
    for (const auto& text : list)
        if (text.key == key) return &text;
    return nullptr;
}

inline const char* Label(const Text* text, const char* original)
{
    return text && text->label ? text->label : original;
}

template<class AddText>
inline void ForEachChineseText(AddText addText)
{
    const auto add = [&](std::span<const Text> list) {
        for (const auto& text : list) {
            if (text.label) addText(text.label);
            if (text.tooltip) addText(text.tooltip);
            if (text.help) addText(text.help);
        }
    };
    for (const auto& effect : Effects) {
        add(effect.techniques);
        add(effect.uniforms);
    }
    add(Categories);
    add(Choices);
    add(Definitions);
    for (auto status : {Editor::SaveResult::Pending, Editor::SaveResult::Saved, Editor::SaveResult::IoError, Editor::SaveResult::EditFailed})
        addText(PresetSaveMessage(status, false));
}
}
