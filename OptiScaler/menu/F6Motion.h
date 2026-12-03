#pragma once

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

// Framerate-independent lightweight motion primitives for OptiScaler F6's ImGui surface.
// State is stored in the current ImGui window's StateStorage so context recreation and
// headless multi-context tests remain completely isolated without global heap leaks.
namespace F6Motion
{
// Design-token animation speeds (1/seconds for exponential decay: higher = snappier).
inline constexpr float kTabGlideSpeed = 18.0f;
inline constexpr float kToggleSpeed = 20.0f;
inline constexpr float kHoverSpeed = 16.0f;
inline constexpr float kSnapEpsilon = 0.002f;

inline float ClampedDeltaTime()
{
    const ImGuiIO& io = ImGui::GetIO();
    const float dt = io.DeltaTime;
    if (!std::isfinite(dt) || dt <= 0.0f)
        return 1.0f / 60.0f;
    return std::clamp(dt, 1.0f / 240.0f, 1.0f / 20.0f);
}

inline float SmoothFactor(float speed)
{
    return 1.0f - std::exp(-speed * ClampedDeltaTime());
}

// Smoothly approach a scalar target stored in the current window's ImGuiStorage.
// Uses a NaN sentinel so the very first frame snaps directly to the initial target.
inline float Approach(ImGuiID key, float target, float speed = kHoverSpeed, float snapEpsilon = kSnapEpsilon)
{
    auto* storage = ImGui::GetStateStorage();
    const float current = storage->GetFloat(key, NAN);
    float next = target;
    if (std::isfinite(current))
    {
        const float diff = target - current;
        if (std::fabs(diff) <= snapEpsilon)
            next = target;
        else
            next = current + diff * SmoothFactor(speed);
    }
    storage->SetFloat(key, next);
    return next;
}

// Reset an animated scalar immediately (e.g., when a page switches to trigger fade-in).
inline void SetImmediate(ImGuiID key, float value)
{
    ImGui::GetStateStorage()->SetFloat(key, value);
}

inline ImVec4 LerpColor(const ImVec4& a, const ImVec4& b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return ImVec4(a.x + (b.x - a.x) * t,
                  a.y + (b.y - a.y) * t,
                  a.z + (b.z - a.z) * t,
                  a.w + (b.w - a.w) * t);
}

inline ImVec4 WithAlpha(ImVec4 color, float alpha)
{
    color.w = std::clamp(alpha, 0.0f, 1.0f);
    return color;
}

inline ImU32 LerpColorU32(ImGuiCol colA, ImGuiCol colB, float t)
{
    return ImGui::GetColorU32(LerpColor(ImGui::GetStyleColorVec4(colA), ImGui::GetStyleColorVec4(colB), t));
}
} // namespace F6Motion
