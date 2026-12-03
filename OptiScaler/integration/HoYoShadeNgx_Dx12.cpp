#include "pch.h"
#include <inputs/NVNGX_DLSS.h>
#include <integration/HoYoShade.h>
#include <runtime/GameIdentity.h>
#include <runtime/ZzzSourceCpuTimeline.h>
#include <Util.h>

namespace NgxInput
{
void FilterExternalSrInput(ID3D12GraphicsCommandList *list, const NVSDK_NGX_Parameter *params, uint64_t stream,
                           std::optional<int> flags)
{
    static const bool zzz =
        GameRouting::IdentifyExecutable(Util::ExePath().native()) == GameRouting::Identity::ZenlessZoneZero;
    if (!zzz || !list || !params || !stream)
        return;
    HoYoShade::RenderOwnerScope owner;
    if (!HoYoShade::Selected(HoYoShade::Stage::BeforeSr) || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return;
    HoYoShade::ExternalSrInput f;
    f.stream = stream;
    const auto resource = [&](const char *sr, const char *rr) {
        ID3D12Resource *value = nullptr;
        if (params->Get(sr, &value) == NVSDK_NGX_Result_Success && value)
            return value;
        return params->Get(rr, &value) == NVSDK_NGX_Result_Success ? value : nullptr;
    };
    f.color = resource(NVSDK_NGX_Parameter_Color, "DLSSD.Color");
    f.depth = resource(NVSDK_NGX_Parameter_Depth, "DLSSD.Depth");
    if (!f.color)
        return;
    if (params->Get(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, &f.width) != NVSDK_NGX_Result_Success ||
        !f.width)
        params->Get(NVSDK_NGX_Parameter_Width, &f.width);
    if (params->Get(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, &f.height) != NVSDK_NGX_Result_Success ||
        !f.height)
        params->Get(NVSDK_NGX_Parameter_Height, &f.height);
    params->Get(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, &f.colorX);
    params->Get(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, &f.colorY);
    params->Get(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, &f.depthX);
    params->Get(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, &f.depthY);
    int evaluatedFlags = 0;
    if (!flags &&
        params->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, &evaluatedFlags) == NVSDK_NGX_Result_Success)
        flags = evaluatedFlags;
    f.depthDirectionKnown = flags.has_value();
    f.reversed = (flags.value_or(0) & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
    if (f.width && f.height)
    {
        ZzzSourceCpuTimeline::BeforeSr sourceCpu;
        HoYoShade::RecordExternalBeforeSr(list, f);
    }
}
} // namespace NgxInput
