#pragma once
#include <runtime/NativeObjectContracts.h>
#include <runtime/GameIdentity.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <initializer_list>
#include <iterator>
#include <utility>

namespace HoYoShade::ExternalIdentity
{
inline bool IsZenlessProcess() noexcept
{
    static const bool matches = [] {
        wchar_t path[32768];
        const auto size = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
        return size && size < std::size(path) &&
               GameRouting::IdentifyExecutable(std::wstring_view(path, size)) == GameRouting::Identity::ZenlessZoneZero;
    }();
    return matches;
}

template<class Interface> Microsoft::WRL::ComPtr<Interface> Resolve(IUnknown *object) noexcept
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IUnknown> owner;
    for (size_t depth = 0; object && depth <= NativeObjectContracts::MaxDepth; ++depth)
    {
        ComPtr<IUnknown> next;
        for (const auto &contract : {NativeObjectContracts::Streamline, NativeObjectContracts::ReShade})
        {
            const auto hr = object->QueryInterface(contract, reinterpret_cast<void **>(next.GetAddressOf()));
            if (hr == E_NOINTERFACE && !next) continue;
            if (hr != S_OK || !next) return {};
            break;
        }
        if (!next)
        {
            ComPtr<Interface> typed;
            if (object->QueryInterface(IID_PPV_ARGS(&typed)) != S_OK) return {};
            return typed;
        }
        if (next.Get() == object) return {};
        owner = std::move(next);
        object = owner.Get();
    }
    return {};
}
}
