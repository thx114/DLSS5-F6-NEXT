#pragma once

#include "ZzmiVertexContract.h"
#include <d3d12.h>
#include <array>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace zzmi
{
enum class CapturePhase { Idle, Pending, Recording, Complete, Unavailable };
inline const char* ViewIssueName(ViewIssue issue) noexcept
{
    switch (issue)
    {
    case ViewIssue::NoBinding: return "no-index-view";
    case ViewIssue::InvalidFormat: return "invalid-index-format";
    case ViewIssue::Untracked: return "no-live-buffer";
    case ViewIssue::OutsideBuffer: return "view-outside-buffer";
    case ViewIssue::Aliased: return "overlapping-buffers";
    case ViewIssue::OwnerChanged: return "owner-changed";
    case ViewIssue::DrawOutsideView: return "draw-outside-view";
    default: return "resolved";
    }
}
struct DrawIdentity
{
    std::uint32_t hash = 0;
    UINT first = 0, count = 0;
    INT base = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    unsigned known = 0;
    std::array<UINT, 8> strides{};
    bool ambiguous = false;
    bool placed = false;
    UINT viewBytes = 0;
    ViewIssue issue = ViewIssue::None;
    bool operator==(const DrawIdentity&) const = default;
};
struct CaptureReport
{
    struct VertexVariants
    {
        struct Sample { VertexDraw draw; UINT64 calls = 0; };
        std::array<Sample, 8> samples{};
        unsigned size = 0;
        bool Observe(const VertexDraw& draw) noexcept
        {
            for (unsigned index = 0; index < size; ++index)
                if (samples[index].draw == draw) { ++samples[index].calls; return true; }
            if (size == samples.size()) return false;
            samples[size++] = {draw, 1}; return true;
        }
    };
    struct Entry
    {
        DrawIdentity draw;
        UINT64 calls = 0;
        bool canHide = false;
        std::shared_ptr<const VertexVariants> vertices;
        UINT64 unlistedVertexCalls = 0;
    };
    CapturePhase phase = CapturePhase::Idle;
    std::array<Entry, 64> entries{};
    std::array<Entry, 8> missing{};
    unsigned missingSize = 0;
    UINT64 unlistedUnknown = 0, sequence = 0;
    unsigned size = 0;
    UINT filterCount = 0;
    UINT64 unknownViews = 0, overflowCalls = 0;
    std::optional<unsigned> hiddenRow;
    std::optional<unsigned> rangeRow;
    UINT64 hiddenCalls = 0;
    UINT64 rangeCalls = 0;
};

struct BufferSource;
struct CapturedView
{
    std::weak_ptr<BufferSource> source;
    D3D12_GPU_VIRTUAL_ADDRESS address = 0;
    bool Matches(const std::shared_ptr<BufferSource>& current, D3D12_GPU_VIRTUAL_ADDRESS location) const noexcept
    { return address == location && current && source.lock() == current; }
};

struct DrawPreview
{
    enum class Mode { Hide, OriginalRanges };
    CapturedView view;
    DrawIdentity draw;
    Mode mode;
    mutable std::atomic<UINT64> calls{0};
    DrawPreview(const CapturedView& origin, const DrawIdentity& identity, Mode selection) : view(origin), draw(identity), mode(selection) {}
    bool SameView(const DrawIdentity& current) const noexcept
    {
        return current.issue == ViewIssue::None && !current.ambiguous && current.hash == draw.hash && current.format == draw.format &&
            current.viewBytes == draw.viewBytes && current.first == draw.first && current.count == draw.count && current.base == draw.base;
    }
};

class CaptureWindow
{
    mutable std::mutex mutex_;
    CaptureReport report_;
    std::array<CapturedView, std::tuple_size_v<decltype(CaptureReport::entries)>> origins_{};
    std::array<std::shared_ptr<CaptureReport::VertexVariants>, std::tuple_size_v<decltype(CaptureReport::entries)>> collecting_{};
    std::shared_ptr<const DrawPreview> preview_;
    std::atomic<const DrawPreview*> selected_{nullptr};
    UINT64 serial_ = 0;
    ID3D12Device* owner_ = nullptr;
    std::atomic<UINT64> active_{0};
    std::atomic<UINT> count_{0};
    std::atomic<bool> pending_{false};
    void Restore() noexcept
    {
        selected_.store(nullptr); preview_.reset(); report_.hiddenRow.reset(); report_.rangeRow.reset();
    }
public:
    UINT64 Active() const noexcept { return active_.load(std::memory_order_relaxed); }
    bool Accepts(UINT64 token, UINT count) const noexcept
    { const auto filter = count_.load(std::memory_order_relaxed); return token && token == Active() && (!filter || filter == count); }
    const DrawPreview* Selected() const noexcept { return selected_.load(std::memory_order_relaxed); }
    std::shared_ptr<const DrawPreview> Preview() const noexcept
    {
        if (!Selected()) return {};
        std::lock_guard lock(mutex_); return preview_;
    }
    bool Select(UINT64 sequence, unsigned row, DrawPreview::Mode mode, bool enable)
    {
        std::lock_guard lock(mutex_);
        if (report_.phase != CapturePhase::Complete || report_.sequence != sequence || row >= report_.size) return false;
        auto& selectedRow = mode == DrawPreview::Mode::Hide ? report_.hiddenRow : report_.rangeRow;
        if (!enable)
        {
            if (selectedRow != row) return false;
            Restore(); return true;
        }
        if (!report_.entries[row].canHide || origins_[row].source.expired()) return false;
        if (selectedRow == row) return true;
        auto next = std::make_shared<DrawPreview>(origins_[row], report_.entries[row].draw, mode);
        Restore(); preview_ = std::move(next);
        selectedRow = row; selected_.store(preview_.get()); return true;
    }
    void DeviceChanged() noexcept
    {
        std::lock_guard lock(mutex_);
        if (report_.phase == CapturePhase::Complete) { Restore(); report_.phase = CapturePhase::Unavailable; }
    }
    bool Request(UINT count) noexcept
    {
        std::lock_guard lock(mutex_);
        if (pending_.load() || active_.load() || serial_ == UINT64_MAX) return false;
        Restore(); origins_ = {}; collecting_ = {};
        report_ = {}; report_.sequence = ++serial_; report_.filterCount = count; report_.phase = CapturePhase::Pending;
        count_.store(count); pending_.store(true); return true;
    }
    void Cancel() noexcept
    {
        std::lock_guard lock(mutex_);
        Restore(); origins_ = {}; collecting_ = {}; pending_.store(false); active_.store(0); owner_ = nullptr; report_ = {};
    }
    UINT64 Boundary(ID3D12Device* device, void (*completed)(const CaptureReport&) noexcept) noexcept
    {
        if (!pending_.load() && !Active()) return 0;
        std::unique_lock lock(mutex_);
        if (active_.exchange(0))
        {
            report_.phase = owner_ == device ? CapturePhase::Complete : CapturePhase::Unavailable;
            owner_ = nullptr;
            for (unsigned row = 0; row < report_.size; ++row) report_.entries[row].vertices = std::move(collecting_[row]);
            if (completed)
            {
                const auto snapshot = report_;
                lock.unlock();
                completed(snapshot);
                return 0;
            }
        }
        return pending_.load() ? serial_ : 0;
    }
    void Begin(UINT64 token, ID3D12Device* device) noexcept
    {
        std::lock_guard lock(mutex_);
        if (serial_ != token || !pending_.load()) return;
        pending_.store(false); owner_ = device;
        report_.phase = device ? CapturePhase::Recording : CapturePhase::Unavailable;
        active_.store(device ? token : 0);
    }
    void Observe(UINT64 token, const DrawIdentity& draw, const std::shared_ptr<BufferSource>& source, D3D12_GPU_VIRTUAL_ADDRESS address, const VertexDraw& vertices) noexcept
    {
        std::lock_guard lock(mutex_);
        if (active_.load() != token || !token || (report_.filterCount && report_.filterCount != draw.count)) return;
        const auto record = [&](auto& rows, unsigned& size, UINT64& overflow) -> unsigned {
            for (unsigned index = 0; index < size; ++index)
                if (rows[index].draw == draw) { ++rows[index].calls; return index; }
            if (size < rows.size()) { rows[size] = {draw, 1}; return size++; }
            ++overflow; return size;
        };
        if (draw.issue == ViewIssue::None)
        {
            const auto row = record(report_.entries, report_.size, report_.overflowCalls);
            if (row == report_.size) return;
            auto& entry = report_.entries[row];
            auto& variants = collecting_[row];
            if (!variants)
                try { variants = std::make_shared<CaptureReport::VertexVariants>(); } catch (const std::bad_alloc&) {}
            if (!variants || !variants->Observe(vertices)) ++entry.unlistedVertexCalls;
            if (draw.ambiguous) return;
            if (entry.calls == 1) { origins_[row] = {source, address}; entry.canHide = source != nullptr; }
            else if (entry.canHide && !origins_[row].Matches(source, address)) entry.canHide = false;
        }
        else
        {
            ++report_.unknownViews;
            record(report_.missing, report_.missingSize, report_.unlistedUnknown);
        }
    }
    CaptureReport Report() const noexcept
    {
        std::lock_guard lock(mutex_);
        auto snapshot = report_;
        for (unsigned row = 0; row < snapshot.size; ++row)
            if (origins_[row].source.expired()) snapshot.entries[row].canHide = false;
        if (preview_) (snapshot.rangeRow ? snapshot.rangeCalls : snapshot.hiddenCalls) = preview_->calls.load(std::memory_order_relaxed);
        return snapshot;
    }
};
}
