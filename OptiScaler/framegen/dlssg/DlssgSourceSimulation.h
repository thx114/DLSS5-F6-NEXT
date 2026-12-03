#pragma once

#include <framegen/DlssgPacingLifetime.h>
#include <limits>

namespace dlssg::simulation
{
struct Source
{
    const void* queue = nullptr;
    const void* drawDevice = nullptr;

    bool Matches(const void* submitQueue, const void* device, const void* alias) const noexcept
    {
        return queue ? submitQueue == queue : !submitQueue && drawDevice &&
            (device == drawDevice || alias == drawDevice);
    }
};

struct Ticket
{
    std::weak_ptr<framegen::DlssgPacingLifetime> lifetime;
    uint64_t epoch = 0;
    uint64_t presentedFrame = 0;
    const void* chain = nullptr;
    void* reflexDevice = nullptr;
    Source source;

    bool Current() const noexcept
    {
        const auto owner = lifetime.lock();
        return owner && owner->MarkerEpoch() == epoch;
    }
};

struct Sample
{
    uint64_t frame = 0;
    const void* device = nullptr;
    uint64_t simulationStart = 0, simulationEnd = 0, presentStart = 0, presentEnd = 0;
};

struct Observation
{
    Ticket ticket;
    uint64_t start = 0, end = 0;

    Sample Bind(const Ticket& presented, uint64_t presentStart, uint64_t presentEnd) const noexcept
    {
        if (!start || start >= end || end > presentStart || presentStart >= presentEnd ||
            presented.presentedFrame != ticket.presentedFrame + 1 || ticket.epoch != presented.epoch ||
            ticket.chain != presented.chain || ticket.reflexDevice != presented.reflexDevice ||
            ticket.source.queue != presented.source.queue || ticket.source.drawDevice != presented.source.drawDevice ||
            ticket.lifetime.owner_before(presented.lifetime) || presented.lifetime.owner_before(ticket.lifetime) ||
            !ticket.Current()) return {};
        return {presented.presentedFrame, presented.reflexDevice, start, end, presentStart, presentEnd};
    }
};

class SourceThread
{
    Observation pending_;
public:
    Observation Take() noexcept { return std::exchange(pending_, {}); }

    void AfterSleep(const Ticket& ticket, bool slept, uint64_t tick) noexcept
    {
        if (!slept || !tick || !ticket.Current() || !ticket.chain || !ticket.reflexDevice ||
            (!ticket.source.queue && !ticket.source.drawDevice) ||
            !ticket.presentedFrame || ticket.presentedFrame >= (std::numeric_limits<uint32_t>::max)()) return;
        pending_ = {ticket, tick, 0};
    }

    bool Awaits(const void* queue, const void* device, const void* alias) const noexcept
    {
        return pending_.start && !pending_.end && pending_.ticket.source.Matches(queue, device, alias);
    }

    void FirstSubmit(uint64_t tick) noexcept
    {
        if (pending_.start && !pending_.end && tick > pending_.start && pending_.ticket.Current()) pending_.end = tick;
    }
};
}
