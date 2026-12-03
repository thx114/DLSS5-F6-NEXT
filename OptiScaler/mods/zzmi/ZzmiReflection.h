#pragma once

#include <d3d12.h>
#include <d3d12shader.h>
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl/client.h>

namespace zzmi
{
class ShaderReflection
{
    HMODULE module_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection_;
public:
    explicit ShaderReflection(D3D12_SHADER_BYTECODE shader) noexcept
    {
        if (!shader.pShaderBytecode || !shader.BytecodeLength ||
            SUCCEEDED(D3DReflect(shader.pShaderBytecode, shader.BytecodeLength, IID_PPV_ARGS(&reflection_)))) return;
        if (!GetModuleHandleExW(0, L"dxcompiler.dll", &module_)) return;
        const auto create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(module_, "DxcCreateInstance"));
        Microsoft::WRL::ComPtr<IDxcUtils> utils;
        DxcBuffer source{shader.pShaderBytecode, shader.BytecodeLength, 0};
        if (create && SUCCEEDED(create(CLSID_DxcUtils, IID_PPV_ARGS(&utils)))) utils->CreateReflection(&source, IID_PPV_ARGS(&reflection_));
    }
    ShaderReflection(const ShaderReflection&) = delete;
    ShaderReflection& operator=(const ShaderReflection&) = delete;
    ~ShaderReflection() { reflection_.Reset(); if (module_) FreeLibrary(module_); }
    explicit operator bool() const noexcept { return reflection_.Get() != nullptr; }
    ID3D12ShaderReflection* operator->() const noexcept { return reflection_.Get(); }
};
}
