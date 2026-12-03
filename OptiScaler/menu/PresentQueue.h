// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <d3d12.h>
#include <wrl/client.h>

namespace MenuPresent
{
inline constexpr GUID NativeInterfaceId { 0xADEC44E2, 0x61F0, 0x45C3,
    { 0xAD, 0x9F, 0x1B, 0x37, 0x37, 0x92, 0x84, 0xFF } };

inline Microsoft::WRL::ComPtr<ID3D12CommandQueue> ResolveQueue(IUnknown* object)
{
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queried;
    if (!object || FAILED(object->QueryInterface(IID_PPV_ARGS(&queried))) || !queried)
        return {};

    // A Streamline native identity can have a different interface address from
    // the command queue. Keep that identity alive through the typed query.
    Microsoft::WRL::ComPtr<IUnknown> native;
    const auto result = queried->QueryInterface(NativeInterfaceId,
        reinterpret_cast<void**>(native.GetAddressOf()));
    if (result == E_NOINTERFACE)
        return queried;
    if (FAILED(result) || !native)
        return {};
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    if (FAILED(native.As(&queue)))
        return {};
    return queue;
}
}
