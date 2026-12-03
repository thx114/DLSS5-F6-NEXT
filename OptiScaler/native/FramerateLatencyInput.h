#pragma once

#include "NativeLowLatencyRule.h"
#include <string_view>

namespace native::lowlatency
{
enum class FrameInput { Auto, Game, OptiScaler, Off };

inline constexpr FrameInput ReadFrameInput(bool hasInput, std::string_view input, std::string_view legacy)
{
    if (hasInput)
    {
        if (input == "auto") return FrameInput::Auto;
        if (input == "game") return FrameInput::Game;
        if (input == "optiscaler") return FrameInput::OptiScaler;
        if (input == "off") return FrameInput::Off;
    }
    return legacy == "true" ? FrameInput::OptiScaler : legacy == "false" ? FrameInput::Game : FrameInput::Auto;
}

inline constexpr const char* FrameInputText(FrameInput input)
{
    switch (input)
    {
    case FrameInput::Game: return "game";
    case FrameInput::OptiScaler: return "optiscaler";
    case FrameInput::Off: return "off";
    default: return "auto";
    }
}

inline constexpr Setting OwnerSetting(FrameInput input)
{
    return input == FrameInput::Auto ? Setting::Auto : input == FrameInput::OptiScaler ? Setting::On : Setting::Off;
}
}
