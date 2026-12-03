#pragma once

#include <climits>
#include <d3d11.h>
#include <wrl/client.h>

struct Dx11FeatureSource
{
    Microsoft::WRL::ComPtr<ID3D11Device> sourceDevice;
    int evaluationsSinceInit = 0;

    bool OwnsContext(ID3D11DeviceContext* context) const
    {
        if (!context || !sourceDevice) return false;
        Microsoft::WRL::ComPtr<ID3D11Device> caller;
        context->GetDevice(&caller);
        if (caller.Get() == sourceDevice.Get()) return true;
        Microsoft::WRL::ComPtr<IUnknown> callerOwner, sourceOwner;
        return caller && SUCCEEDED(caller.As(&callerOwner)) && SUCCEEDED(sourceDevice.As(&sourceOwner)) &&
               callerOwner.Get() == sourceOwner.Get();
    }

    bool SkipEvaluation(int firstFrames)
    {
        if (evaluationsSinceInit < INT_MAX) ++evaluationsSinceInit;
        return evaluationsSinceInit < firstFrames;
    }
};
