#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

namespace DlssNr
{
class CaptureTrigger
{
    enum class Result { Busy, Absent, Requested };
    struct Ticket
    {
        std::atomic<Result> result{Result::Busy};
        std::atomic<bool> cancelled{false};
    };
    std::shared_ptr<Ticket> ticket_;

public:
    template<class Schedule> bool Tick(uint64_t dispatch, Schedule&& schedule) noexcept
    {
        bool requested = false;
        if (ticket_)
        {
            const auto result = ticket_->result.load(std::memory_order_acquire);
            if (result == Result::Busy) return false;
            requested = result == Result::Requested && !ticket_->cancelled.load(std::memory_order_relaxed);
            ticket_.reset();
        }
        if (dispatch % 60 != 0) return requested;
        try
        {
            auto ticket = std::make_shared<Ticket>();
            if (schedule([ticket](auto&& probe) noexcept {
                    const bool found = !ticket->cancelled.load(std::memory_order_acquire) && probe();
                    ticket->result.store(found ? Result::Requested : Result::Absent, std::memory_order_release);
                })) ticket_ = std::move(ticket);
        }
        catch (...) {}
        return requested;
    }

    void Reset() noexcept
    {
        if (ticket_) ticket_->cancelled.store(true, std::memory_order_release);
    }
};
}
