#pragma once

namespace native::lowlatency::output
{
enum class Choice
{
    Auto,
    XeLL,
    LatencyFlex
};

enum class Route
{
    Unknown,
    DriverReflex,
    FakenvapiReplacement
};

struct Flags
{
    bool forceXell = false;
    bool forceLatencyFlex = false;
};

struct Context
{
    Route route = Route::Unknown;
    bool xefg = false;
    bool standaloneXellSupported = false;
    bool inputOff = false;
};

struct Selection
{
    Choice shown = Choice::Auto;
    bool autoAvailable = false;
    bool xellAvailable = false;
    bool latencyFlexAvailable = false;
    bool restartPending = false;

    constexpr bool Allows(Choice choice) const noexcept
    {
        switch (choice)
        {
        case Choice::Auto:
            return autoAvailable;
        case Choice::XeLL:
            return xellAvailable;
        case Choice::LatencyFlex:
            return latencyFlexAvailable;
        }
        return false;
    }
};

constexpr Selection Select(const Context& context, bool forceXellActive, Flags requested) noexcept
{
    const bool restartPending = requested.forceXell != forceXellActive;
    if (context.xefg && !forceXellActive && !requested.forceXell)
        return { .shown = Choice::XeLL };

    const bool canForceXell = forceXellActive ||
                              (!context.xefg && context.route == Route::FakenvapiReplacement &&
                               context.standaloneXellSupported);
    const bool canForceLatencyFlex = !forceXellActive && !context.xefg && context.route == Route::FakenvapiReplacement;
    const auto shown = requested.forceXell ? Choice::XeLL :
                       requested.forceLatencyFlex && canForceLatencyFlex ? Choice::LatencyFlex : Choice::Auto;

    return { shown,
             !context.inputOff && (canForceXell || canForceLatencyFlex || requested.forceXell),
             !context.inputOff && canForceXell,
             !context.inputOff && canForceLatencyFlex,
             restartPending };
}

struct WritePlan
{
    Flags flags;
    bool stageLatencyFlex;
};

constexpr WritePlan PlanWrite(Choice choice, bool forceXellActive) noexcept
{
    const Flags flags { choice == Choice::XeLL, choice == Choice::LatencyFlex };
    return { flags, flags.forceXell != forceXellActive };
}
}
