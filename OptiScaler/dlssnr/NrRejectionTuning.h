#pragma once
#include <runtime/GameIdentity.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <mutex>

namespace NrRejection
{
enum class EndpointVariant { Legacy, Tuned, Genshin };

inline constexpr EndpointVariant SelectEndpoint(GameRouting::Identity game, bool finishedPicture, bool dx11Bridge)
{
    using enum GameRouting::Identity;
    if (!finishedPicture) return EndpointVariant::Legacy;
    if (game == Genshin && dx11Bridge) return EndpointVariant::Genshin;
    if (game == StarRail || game == ZenlessZoneZero) return EndpointVariant::Tuned;
    return EndpointVariant::Legacy;
}

struct Control { const char *key, *label; float baseline, low, high; };
inline constexpr Control controls[] = {
    {"ClosurePixels", "往返误差固定容差 (px)", 1.5f,.25f,4}, {"ClosureSlope","往返误差速度容差",.1f,0,.3f},
    {"ConfidenceFloor","最低光流置信度",0,0,.9f}, {"CurrentEdge","当前帧轮廓容差",.065f,.015f,.15f},
    {"HistoryEdge","历史帧轮廓容差",.065f,.015f,.15f}, {"LightAbsolute","原画光变绝对门槛",.006f,.001f,.03f},
    {"LightRelative","原画光变相对门槛",.12f,.02f,.40f}, {"EditAbsolute","随光编辑绝对容差",.004f,0,.02f},
    {"EditRelative","随光编辑相对容差",.35f,0,1}, {"CenterAbsolute","中心匹配绝对容差",.012f,.002f,.05f},
    {"CenterRelative","中心匹配相对容差",.12f,.02f,.40f}, {"CrossAbsolute","邻域匹配绝对容差",.012f,.002f,.05f},
    {"CrossRelative","邻域匹配相对容差",.12f,.02f,.40f}
};
inline const char* Section(GameRouting::Identity game) {
    return game == GameRouting::Identity::StarRail ? "DlssNr.Rejection.StarRail" :
        game == GameRouting::Identity::ZenlessZoneZero ? "DlssNr.Rejection.ZZZ" : nullptr;
}
struct Snapshot {
    std::array<float,std::size(controls)> values{};
    unsigned mode=0, focus=0; float opacity=.5f;
    bool textureHistory = false;
    Snapshot() { for(size_t index=0; index<values.size(); ++index) values[index]=controls[index].baseline; }
    void Set(size_t index,float value) { const auto& spec=controls[index]; values[index]=std::isfinite(value)?std::clamp(value,spec.low,spec.high):spec.baseline; }
    uint64_t HistoryKey(uint64_t key) const { for(auto value:values) key=(key^std::bit_cast<uint32_t>(value))*1099511628211ull; return key; }
};
inline std::mutex guard;
inline Snapshot starRailSettings, zzzSettings, genshinSettings;
inline Snapshot* Settings(GameRouting::Identity game)
{
    switch (game)
    {
    case GameRouting::Identity::StarRail: return &starRailSettings;
    case GameRouting::Identity::ZenlessZoneZero: return &zzzSettings;
    case GameRouting::Identity::Genshin: return &genshinSettings;
    default: return nullptr;
    }
}

inline Snapshot Read(GameRouting::Identity game)
{
    std::scoped_lock lock(guard);
    if (const auto* settings = Settings(game)) return *settings;
    return {};
}

template<class Fn> void Update(GameRouting::Identity game, Fn change)
{
    std::scoped_lock lock(guard);
    if (auto* settings = Settings(game)) change(*settings);
}

// Live tuning & rejection-overlay state for Unified ReconstructV2 (all games/routes).
namespace V2
{
struct Control { const char *key, *label, *labelEn; float baseline, low, high; };
inline constexpr Control controls[] = {
    { "DepthSlopeScale", "深度斜率补偿",     "Depth slope allowance",      2.5f,   0.0f,   6.0f },
    { "ContrastScale",   "原画对比度宽容",   "Raw contrast allowance",     1.4f,   0.0f,   4.0f },
    { "HudThreshold",    "静态界面保护阈值", "Static HUD threshold",       0.025f, 0.0f,   0.10f },
    { "MotionJumpScale", "运动突变宽容度",   "Motion jump allowance",      0.50f,  0.0f,   2.0f },
    { "CatmullTrust",    "锐利重投影门槛",   "Sharp Catmull-Rom trust",    0.75f,  0.10f,  1.00f },
    { "AntiLagGain",     "防拖影触发门限",   "Anti-lag trigger threshold", 1.00f,  0.25f,  3.00f },
    { "DepthEdgeFloor",  "前景运动扩张阈值", "Foreground MV dilation",     0.015f, 0.002f, 0.10f },
    { "FireflyClamp",    "孤立噪点抑制倍数", "Firefly spike clamp",        3.50f,  1.0f,   8.0f },
};
struct Snapshot
{
    std::array<float, std::size(controls)> values { 2.5f, 1.4f, 0.025f, 0.50f, 0.75f, 1.00f, 0.015f, 3.50f };
    unsigned mode = 0;   // 0 = Off, 1 = Overlay, 2 = Colours only
    unsigned focus = 0;  // 0 = All reasons, 1..10 = single V2 reason ID
    float opacity = 0.5f;

    void Set(size_t index, float value)
    {
        if (index >= values.size()) return;
        const auto& spec = controls[index];
        values[index] = std::isfinite(value) ? std::clamp(value, spec.low, spec.high) : spec.baseline;
    }
    void ResetThresholds()
    {
        for (size_t i = 0; i < values.size(); ++i) values[i] = controls[i].baseline;
    }
};
inline std::mutex v2Guard;
inline Snapshot v2Settings;

inline Snapshot Read()
{
    std::scoped_lock lock(v2Guard);
    return v2Settings;
}

template<class Fn> void Update(Fn change)
{
    std::scoped_lock lock(v2Guard);
    change(v2Settings);
}
} // namespace V2
}
