#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>

// Getters return owned references. Keep them across interop work and restore
// bindings before releasing them, including when the bridge leaves early.
class Dx11BridgeStateGuard
{
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    ID3D11ShaderResourceView* srvs_[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
    ID3D11SamplerState* samplers_[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT]{};
    ID3D11Buffer* buffers_[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT]{};
    ID3D11UnorderedAccessView* uavs_[D3D11_1_UAV_SLOT_COUNT]{};
    ID3D11RenderTargetView* targets_[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* depth_ = nullptr;
    ID3D11ComputeShader* shader_ = nullptr;
    ID3D11ClassInstance* classes_[D3D11_SHADER_MAX_INTERFACES]{};
    UINT classCount_ = D3D11_SHADER_MAX_INTERFACES;
    UINT uavCount_ = 0;
    bool restored_ = false;

    template<class T, unsigned N> static void Release(T* (&objects)[N]) noexcept
    {
        for (auto* object : objects) if (object) object->Release();
    }

public:
    Dx11BridgeStateGuard(ID3D11DeviceContext* context, D3D_FEATURE_LEVEL featureLevel) : context_(context),
        uavCount_(featureLevel >= D3D_FEATURE_LEVEL_11_1 ? D3D11_1_UAV_SLOT_COUNT
                                                     : D3D11_PS_CS_UAV_REGISTER_COUNT)
    {
        context_->CSGetShader(&shader_, classes_, &classCount_);
        context_->CSGetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, srvs_);
        context_->CSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers_);
        context_->CSGetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, buffers_);
        context_->CSGetUnorderedAccessViews(0, uavCount_, uavs_);
        context_->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets_, &depth_);
        ID3D11RenderTargetView* empty[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
        context_->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, empty, nullptr);
        // 2026-11-17：先解除游戏写绑定，否则桥/滤镜读取同一纹理时 SRV 会被 D3D11 静默置空。
        ID3D11UnorderedAccessView* emptyUavs[D3D11_1_UAV_SLOT_COUNT]{};
        context_->CSSetUnorderedAccessViews(0, uavCount_, emptyUavs, nullptr);
    }
    Dx11BridgeStateGuard(const Dx11BridgeStateGuard&) = delete;
    Dx11BridgeStateGuard& operator=(const Dx11BridgeStateGuard&) = delete;
    ~Dx11BridgeStateGuard() { Restore(); }

    void Restore() noexcept
    {
        if (restored_) return;
        restored_ = true;
        // 2026-11-17：先解除临时写绑定再恢复游戏读取；nullptr 保留 append/consume 的隐藏计数。
        ID3D11UnorderedAccessView* emptyUavs[D3D11_1_UAV_SLOT_COUNT]{};
        context_->CSSetUnorderedAccessViews(0, uavCount_, emptyUavs, nullptr);
        context_->CSSetShader(shader_, classes_, classCount_);
        context_->CSSetShaderResources(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, srvs_);
        context_->CSSetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers_);
        context_->CSSetConstantBuffers(0, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, buffers_);
        context_->CSSetUnorderedAccessViews(0, uavCount_, uavs_, nullptr);
        context_->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets_, depth_);
        Release(srvs_); Release(samplers_); Release(buffers_); Release(uavs_); Release(targets_);
        Release(classes_);
        if (shader_) shader_->Release();
        if (depth_) depth_->Release();
    }
};
