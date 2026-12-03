#pragma once
#include <d3d12.h>
#include <limits>
#include "HoYoShadePolicy.h"

namespace HoYoShade::ExternalState
{
namespace Detail
{
class OpenQueries
{
    unsigned count_ = 0;

  public:
    constexpr bool Begin(D3D12_QUERY_TYPE type) noexcept
    {
        if (type == D3D12_QUERY_TYPE_TIMESTAMP || count_ == (std::numeric_limits<unsigned>::max)())
            return false;
        ++count_;
        return true;
    }
    constexpr bool End(D3D12_QUERY_TYPE type) noexcept
    {
        if (type == D3D12_QUERY_TYPE_TIMESTAMP)
            return true;
        if (!count_)
            return false;
        --count_;
        return true;
    }
    constexpr bool Active() const noexcept { return count_ != 0; }
};
}

// The list must have gone through a successful Reset while observation was active.
using Record = bool (*)(ID3D12GraphicsCommandList *, void *);
std::optional<Reason> Blocked(ID3D12GraphicsCommandList *, unsigned *blockingBindingSlot = nullptr) noexcept;
std::optional<D3D12_RESOURCE_STATES> InputReadState(ID3D12GraphicsCommandList *, ID3D12Resource *) noexcept;
inline bool Ready(ID3D12GraphicsCommandList *list) noexcept { return !Blocked(list); }
bool WithRestoredState(ID3D12GraphicsCommandList *list, Record record, void *context) noexcept;
void Reset(ID3D12CommandList *, ID3D12PipelineState *) noexcept;
void ResetNative(ID3D12GraphicsCommandList *, ID3D12PipelineState *) noexcept;
void Unhook() noexcept;
} // namespace HoYoShade::ExternalState
