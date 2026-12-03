#pragma once

struct IDXGISwapChain;

// A source wrapper and its nested FG proxy describe the same source picture.
// The SDK's physical output runs without this authority, including on workers.
namespace SourcePresent
{
template<class Owner> class ExclusiveScope final
{
    inline static thread_local bool active_ = false;
    bool owns_;
public:
    explicit ExclusiveScope(bool source) noexcept : owns_(source && !active_)
    {
        if (owns_) active_ = true;
    }
    ~ExclusiveScope() { if (owns_) active_ = false; }
    ExclusiveScope(const ExclusiveScope&) = delete;
    ExclusiveScope& operator=(const ExclusiveScope&) = delete;
    bool Owns() const noexcept { return owns_; }
    static bool Active() noexcept { return active_; }
};

using Scope = ExclusiveScope<struct FrameBookkeepingOwner>;
using HookTimingScope = ExclusiveScope<struct HookTimingOwner>;

inline constexpr bool IsMainDxgiChain(const void* current, const void* presented,
                                      const void* underlying = nullptr) noexcept
{
    return current != nullptr && (current == presented || current == underlying);
}

void PublishHookTiming(IDXGISwapChain* interopFgChain = nullptr) noexcept;

// For a native DX12 FG proxy with no outer source wrapper. Uses the same
// clocks/feature tick/epoch as LocalPresent; callers must own a source Scope.
void ObserveProxySource(IDXGISwapChain*, unsigned syncInterval, unsigned flags);
}
