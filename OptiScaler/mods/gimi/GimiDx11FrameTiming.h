// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <runtime/HookCpuTiming.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <array>

namespace gimi
{
// Measures a bounded subset of one source frame on its immediate context.
// An unread query slot is never reused and a slow frame never holds up Present.
class Dx11FrameTiming
{
    static constexpr UINT SpansPerWork = 6;
    static constexpr std::uint64_t SamplePeriod = 64;
    using Query = Microsoft::WRL::ComPtr<ID3D11Query>;

public:
    enum class Work { OriginalDispatch, Skinning, VertexCopy, Draw, Count };
    static constexpr std::size_t WorkCount = static_cast<std::size_t>(Work::Count);
    struct Row
    {
        double gpuMs = 0.0;
        UINT spans = 0;
        std::uint64_t bytes = 0;
        UINT dropped = 0;
    };
    struct Result
    {
        std::uint64_t frame = 0;
        std::int64_t beginQpc = 0, endQpc = 0;
        std::array<Row, WorkCount> rows{};
        bool valid = false;
    };

private:
    struct Span
    {
        Query first, last;
        UINT bytes = 0;
    };
    enum class State { Idle, Recording, Pending, Failed };
    State state_ = State::Idle;
    Query disjoint_;
    std::array<std::array<Span, SpansPerWork>, WorkCount> spans_;
    std::uint64_t sampleFrame_ = 0, eligibleAt_ = 0, boundary_ = 0, fallbackBoundary_ = 0;
    std::int64_t beginQpc_ = 0, endQpc_ = 0;
    std::array<UINT, WorkCount> used_{}, dropped_{};

    bool Prepare(ID3D11Device* device) noexcept
    {
        if (disjoint_) return true;
        const D3D11_QUERY_DESC timestamp{D3D11_QUERY_TIMESTAMP, 0};
        const D3D11_QUERY_DESC disjoint{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        if (FAILED(device->CreateQuery(&disjoint, &disjoint_))) return false;
        for (auto& row : spans_) for (auto& span : row)
            if (FAILED(device->CreateQuery(&timestamp, &span.first)) ||
                FAILED(device->CreateQuery(&timestamp, &span.last))) return false;
        return true;
    }

public:
    bool Samples(std::uint64_t frame) const noexcept
    {
        return frame && frame == sampleFrame_ && (state_ == State::Idle || state_ == State::Recording);
    }

    bool AdmitFallback(std::uint64_t frame) noexcept
    {
        if (!Samples(frame)) return false;
        if (fallbackBoundary_ == boundary_) return true;
        if (fallbackBoundary_ && boundary_ - fallbackBoundary_ < SamplePeriod) return false;
        fallbackBoundary_ = boundary_;
        return true;
    }

    void CloseFrame(ID3D11DeviceContext* context, std::uint64_t renderedFrame) noexcept
    {
        ++boundary_;
        if (state_ == State::Recording)
        {
            context->End(disjoint_.Get());
            endQpc_ = HookCpuTiming::Tick();
            state_ = State::Pending;
            if (sampleFrame_ != renderedFrame) sampleFrame_ = 0;
        }
        else if (state_ == State::Idle) sampleFrame_ = 0;
    }

    void Arm(ID3D11Device* device, std::uint64_t nextFrame) noexcept
    {
        if (state_ != State::Idle || boundary_ < eligibleAt_ || !nextFrame) return;
        if (!Prepare(device)) { state_ = State::Failed; return; }
        used_ = {};
        dropped_ = {};
        sampleFrame_ = nextFrame;
        beginQpc_ = 0;
    }

    bool Read(ID3D11DeviceContext* context, Result& out) noexcept
    {
        if (state_ != State::Pending) return false;
        constexpr UINT flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        const auto status = context->GetData(disjoint_.Get(), &clock, sizeof(clock), flags);
        if (status == S_FALSE) return false;
        if (FAILED(status)) { state_ = State::Failed; return false; }
        out = {};
        out.frame = sampleFrame_;
        out.beginQpc = beginQpc_;
        out.endQpc = endQpc_;
        out.valid = sampleFrame_ && !clock.Disjoint && clock.Frequency && beginQpc_ > 0 && endQpc_ >= beginQpc_;
        for (std::size_t work = 0; work < WorkCount; ++work)
        {
            auto& row = out.rows[work];
            row.dropped = dropped_[work];
            for (UINT i = 0; i < used_[work]; ++i)
            {
                const auto& span = spans_[work][i];
                UINT64 from = 0, to = 0;
                const auto begin = context->GetData(span.first.Get(), &from, sizeof(from), flags);
                const auto end = context->GetData(span.last.Get(), &to, sizeof(to), flags);
                if (FAILED(begin) || FAILED(end)) { state_ = State::Failed; return false; }
                if (begin != S_OK || end != S_OK) return false;
                ++row.spans;
                row.bytes += span.bytes;
                if (to >= from && clock.Frequency) row.gpuMs += double(to - from) * 1000.0 / double(clock.Frequency);
                else out.valid = false;
            }
        }
        state_ = State::Idle;
        sampleFrame_ = 0;
        return true;
    }

    class Scope
    {
        ID3D11DeviceContext* context_ = nullptr;
        ID3D11Query* end_ = nullptr;

    public:
        Scope(Dx11FrameTiming& sampler, ID3D11DeviceContext* context, std::uint64_t frame,
              Work work, UINT bytes = 0) noexcept
        {
            if (!sampler.Samples(frame)) return;
            const auto workIndex = static_cast<std::size_t>(work);
            auto& used = sampler.used_[workIndex];
            if (used == SpansPerWork) { ++sampler.dropped_[workIndex]; return; }
            if (sampler.state_ == State::Idle)
            {
                sampler.beginQpc_ = HookCpuTiming::Tick();
                sampler.eligibleAt_ = sampler.boundary_ + SamplePeriod;
                sampler.state_ = State::Recording;
                context->Begin(sampler.disjoint_.Get());
            }
            auto& span = sampler.spans_[workIndex][used++];
            span.bytes = bytes;
            context_ = context;
            end_ = span.last.Get();
            context_->End(span.first.Get());
        }
        ~Scope() { if (end_) context_->End(end_); }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    };
};
} // namespace gimi
