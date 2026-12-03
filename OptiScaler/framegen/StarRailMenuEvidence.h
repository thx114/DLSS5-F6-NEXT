// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <resource_tracking/DrawObservation_Dx11.h>
#include <dxgi.h>
#include <utility>

namespace framegen::star_rail_menu
{
namespace obs = DrawObservationDx11;

struct RasterSummary
{
    uint64_t epoch = 0;
    uint64_t frame = 0;
    unsigned depthBound = 0;
    unsigned noDepthBound = 0;
    unsigned opaqueWrites = 0;
    uint64_t lastFlatPs = 0;
    uint64_t lastFlatVs = 0;
};

inline thread_local RasterSummary pending, closed;
inline thread_local uint64_t candidatePs, candidateVs;

inline void ObserveDraw(ID3D11DeviceContext* context, const obs::Draw&, const obs::Owner& owner,
    obs::CapturedState& state, uint64_t& cookie) noexcept
{
    // Counts are evidence only. No DSV and a known shader do not prove UI.
    if (pending.epoch != owner.epoch) pending = {owner.epoch, owner.frame};
    obs::ComPtr<ID3D11DepthStencilView> depth;
    context->OMGetRenderTargets(0, nullptr, &depth);
    cookie = depth ? 1 : 2;
    if (cookie == 2) {
        candidatePs = state.PixelIdentity().hash;
        candidateVs = state.VertexIdentity().hash;
    }
}

inline void ObserveReturn(ID3D11DeviceContext*, const obs::Draw&, const obs::Owner& owner,
    uint64_t cookie, obs::Completion completion) noexcept
{
    if (completion != obs::Completion::OriginalReturned || pending.epoch != owner.epoch) return;
    if (cookie == 1) { ++pending.depthBound; return; }
    if (cookie != 2) return;
    ++pending.noDepthBound;
    pending.lastFlatPs = candidatePs;
    pending.lastFlatVs = candidateVs;
}

inline void ObserveClose(ID3D11DeviceContext*, const obs::Owner& owner) noexcept
{
    closed = pending.epoch == owner.epoch ? pending : RasterSummary{};
    pending = {};
}

inline void Revoke() noexcept { pending = {}; closed = {}; }

inline void ObserveOpaque(ID3D11DeviceContext*) noexcept
{
    const auto& owner = obs::owner;
    if (!owner) return;
    if (pending.epoch != owner->epoch) pending = {owner->epoch, owner->frame};
    ++pending.opaqueWrites;
}

inline void BeginSource(bool taaOwned) noexcept
{
    static const bool requested = [] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"OPTI_F6_STAR_RAIL_MENU_FG_EVIDENCE", value, 2) == 1 && value[0] == L'1';
    }();
    if (!requested) return;
    static const obs::Consumer consumer{ObserveDraw, ObserveReturn, ObserveClose, Revoke, ObserveOpaque};
    closed = {};
    if (!taaOwned) Revoke();
    obs::Subscribe(obs::Slot::StarRailMenuEvidence, &consumer, taaOwned);
}

// One completed draw summary travels only through this synchronous source
// call. Physical SDK output, nested Presents and other chains cannot take it.
class SourceScope final
{
    IDXGISwapChain* input_;
    RasterSummary summary_;
    SourceScope* previous_;
    inline static thread_local SourceScope* active_ = nullptr;
public:
    explicit SourceScope(IDXGISwapChain* input) noexcept
        : input_(input), summary_(input ? std::exchange(closed, {}) : RasterSummary{}),
          previous_(std::exchange(active_, this)) {}
    ~SourceScope() { active_ = previous_; }
    SourceScope(const SourceScope&) = delete;
    static RasterSummary Take(IDXGISwapChain* input) noexcept
    {
        return active_ && !active_->previous_ && input == active_->input_
            ? std::exchange(active_->summary_, {}) : RasterSummary{};
    }
};
}
