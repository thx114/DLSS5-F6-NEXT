#include <ngx/ProviderDiscovery.h>

extern "C" {
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_Init_Ext(unsigned long long, const wchar_t*, ID3D11Device*, NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo*);
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_GetCapabilityParameters(NVSDK_NGX_Parameter**);
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_DestroyParameters(NVSDK_NGX_Parameter*);
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_CreateFeature(ID3D11DeviceContext*, NVSDK_NGX_Feature, NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
NVSDK_NGX_Result NVSDK_CONV NVSDK_NGX_D3D11_ReleaseFeature(NVSDK_NGX_Handle*);
}
NVSDK_NGX_Result NVSDK_CONV F6HostedEvaluate(ID3D11DeviceContext*, const NVSDK_NGX_Handle*, NVSDK_NGX_Parameter*, PFN_NVSDK_NGX_ProgressCallback, uint64_t, neo::ngx::F6EvalReceiptV1*);

namespace neo::ngx {
const char* provider_mode_name(ProviderMode) noexcept { return "f6_host"; }

ProviderDiscovery discover_provider(ProviderMode mode)
{
    ProviderDiscovery result;
    if (mode != ProviderMode::external) return result;
    result.api.init = &NVSDK_NGX_D3D11_Init_Ext;
    result.api.get_caps = &NVSDK_NGX_D3D11_GetCapabilityParameters;
    result.api.destroy = &NVSDK_NGX_D3D11_DestroyParameters;
    result.api.create = &NVSDK_NGX_D3D11_CreateFeature;
    result.api.release = &NVSDK_NGX_D3D11_ReleaseFeature;
    result.api.evaluate_f6 = &F6HostedEvaluate;
    result.source = L"f6_host";
    result.path = L"self";
    return result;
}
}
