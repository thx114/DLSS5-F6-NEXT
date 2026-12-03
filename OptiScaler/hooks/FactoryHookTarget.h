// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <dxgi.h>
#include <wrl/client.h>
#include <initializer_list>
#include <utility>

namespace FactoryHookTarget
{
inline constexpr GUID StreamlineOriginal {0xadec44e2, 0x61f0, 0x45c3, {0xad, 0x9f, 0x1b, 0x37, 0x37, 0x92, 0x84, 0xff}};
inline constexpr GUID ReShadeOriginal {0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};

inline Microsoft::WRL::ComPtr<IDXGIFactory> Resolve(IDXGIFactory* factory)
{
    Microsoft::WRL::ComPtr<IDXGIFactory> target = factory;
    if (!target) return {};
    // 2026-11-17：只更换挂钩目标，不更换返回给游戏的代理；两种公开协议都以 QI 持有引用。
    for (const auto& iid : {StreamlineOriginal, ReShadeOriginal})
    {
        Microsoft::WRL::ComPtr<IUnknown> original;
        if (FAILED(target->QueryInterface(iid, reinterpret_cast<void**>(original.GetAddressOf()))) || !original)
            continue;
        Microsoft::WRL::ComPtr<IDXGIFactory> typed;
        if (FAILED(original.As(&typed))) return {};
        target = std::move(typed);
    }
    return target;
}
}
