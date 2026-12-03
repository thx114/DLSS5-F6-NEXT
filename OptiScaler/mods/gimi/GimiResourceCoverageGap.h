#pragma once

#include "GimiCaptureRouting.h"

namespace gimi::runtime
{
enum class ResourceEventOp : std::uint8_t
{
    None, MapStart, MapFailed, Unmap, ResourceWrite, ViewWrite, DispatchUav, IndexUavBind, TextureEvent
};

constexpr const char* ResourceEventName(ResourceEventOp operation) noexcept
{
    switch (operation)
    {
    case ResourceEventOp::None: return "none";
    case ResourceEventOp::MapStart: return "Map-start";
    case ResourceEventOp::MapFailed: return "Map-failed";
    case ResourceEventOp::Unmap: return "Unmap-return";
    case ResourceEventOp::ResourceWrite: return "resource-write";
    case ResourceEventOp::ViewWrite: return "view-write";
    case ResourceEventOp::DispatchUav: return "dispatch-UAV";
    case ResourceEventOp::IndexUavBind: return "index-UAV-bind";
    case ResourceEventOp::TextureEvent: return "texture-event";
    }
    return "unknown";
}

struct ResourceCoverageGap
{
    CaptureLoss reason = CaptureLoss::None;
    ResourceEventOp operation = ResourceEventOp::None;
    std::int16_t uavSlot = -1;
};

class FirstResourceCoverageGap
{
    static_assert(sizeof(ResourceCoverageGap) == 4 && std::atomic<ResourceCoverageGap>::is_always_lock_free);
    std::atomic<ResourceCoverageGap> first{ResourceCoverageGap{}};
public:
    bool Record(ResourceCoverageGap gap) noexcept
    {
        ResourceCoverageGap expected;
        return first.compare_exchange_strong(expected, gap, std::memory_order_acq_rel);
    }
    ResourceCoverageGap Read() const noexcept { return first.load(std::memory_order_acquire); }
};
}
