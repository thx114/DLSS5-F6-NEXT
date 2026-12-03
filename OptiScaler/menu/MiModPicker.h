#pragma once

#include <mods/MiWorkLane.h>
#include <mods/gimi/GimiSelection.h>
#include <cstdint>
#include <optional>

namespace gimi { enum class HostGraphicsApi; }

class MiModPicker final
{
    using Result = std::optional<gimi::runtime::Selection>;
    mi::WorkLane work_;
    std::shared_ptr<mi::WorkLane::Task<Result>> task_;
    std::uint64_t revision_ = 0;
    std::optional<gimi::HostGraphicsApi> api_;

public:
    bool Pending() const noexcept { return bool(task_); }

    template<class Pick>
    bool Start(std::uint64_t revision, std::optional<gimi::HostGraphicsApi> api, Pick&& pick)
    {
        if (task_) return false;
        task_ = work_.Submit(std::forward<Pick>(pick));
        if (!task_) return false;
        revision_ = revision;
        api_ = api;
        return true;
    }

    Result Poll(std::uint64_t revision, std::optional<gimi::HostGraphicsApi> api, bool conflict)
    {
        if (!task_ || !task_->Ready()) return {};
        auto ready = std::move(task_);
        if (conflict || revision_ != revision || api_ != api) return {};
        return ready->Take();
    }
};
