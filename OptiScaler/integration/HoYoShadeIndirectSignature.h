#pragma once
#include <d3d12.h>
#include <detours/detours.h>
#include <mutex>
#include "HoYoShadeExternalIdentity.h"

namespace HoYoShade::IndirectSignature
{
inline constexpr unsigned CreateSlot = 41, ExecuteSlot = 59;
inline constexpr GUID key{0x3be3cccb, 0x7183, 0x4db4, {0x88, 0x2c, 0xc7, 0x92, 0xb9, 0x95, 0x62, 0x9f}};
enum class Kind : UINT { Unknown, ActionOnly, ChangesBindings };
inline Kind Classify(const D3D12_COMMAND_SIGNATURE_DESC& desc) noexcept
{
    if (!desc.pArgumentDescs || !desc.NumArgumentDescs) return Kind::Unknown;
    if (desc.NumArgumentDescs != 1) return Kind::ChangesBindings;
    switch (desc.pArgumentDescs[0].Type)
    {
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH: return Kind::ActionOnly;
    default: return Kind::Unknown;
    }
}
inline Kind Get(ID3D12CommandSignature* signature) noexcept
{
    Kind kind = Kind::Unknown;
    UINT bytes = sizeof(kind);
    if (signature && SUCCEEDED(signature->GetPrivateData(key, &bytes, &kind)) && bytes == sizeof(kind) &&
        (kind == Kind::ActionOnly || kind == Kind::ChangesBindings))
        return kind;
    return Kind::Unknown;
}

namespace Detail
{
using Create = HRESULT(STDMETHODCALLTYPE *)(ID3D12Device *, const D3D12_COMMAND_SIGNATURE_DESC *,
                                            ID3D12RootSignature *, REFIID, void **);
inline std::mutex mutex;
inline Create original = nullptr;
inline HRESULT STDMETHODCALLTYPE Hook(ID3D12Device *device, const D3D12_COMMAND_SIGNATURE_DESC *desc,
                                      ID3D12RootSignature *root, REFIID iid, void **output)
{
    const auto result = original(device, desc, root, iid, output);
    if (SUCCEEDED(result) && desc && output && *output)
    {
        Microsoft::WRL::ComPtr<ID3D12CommandSignature> signature;
        if (SUCCEEDED(static_cast<IUnknown *>(*output)->QueryInterface(IID_PPV_ARGS(&signature))))
        {
            const auto kind = Classify(*desc);
            signature->SetPrivateData(key, sizeof(kind), &kind);
        }
    }
    return result;
}
}

inline bool Install(ID3D12Device *device)
{
    if (!device || !ExternalIdentity::IsZenlessProcess()) return false;
    std::lock_guard lock(Detail::mutex);
    auto &original = Detail::original;
    if (original) return true;
    if (DetourTransactionBegin() != NO_ERROR) return false;
    original = reinterpret_cast<Detail::Create>((*reinterpret_cast<void ***>(device))[CreateSlot]);
    if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR ||
        DetourAttach(&(PVOID &)original, Detail::Hook) != NO_ERROR)
    {
        DetourTransactionAbort();
        original = nullptr;
        return false;
    }
    if (DetourTransactionCommit() == NO_ERROR) return true;
    original = nullptr;
    return false;
}

inline bool Uninstall()
{
    std::lock_guard lock(Detail::mutex);
    auto &original = Detail::original;
    if (!original) return true;
    if (DetourTransactionBegin() != NO_ERROR) return false;
    if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR ||
        DetourDetach(&(PVOID &)original, Detail::Hook) != NO_ERROR)
    {
        DetourTransactionAbort();
        return false;
    }
    if (DetourTransactionCommit() != NO_ERROR) return false;
    original = nullptr;
    return true;
}
}
