// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "UpscalerFrameParameters.h"
#include <wrl/client.h>
namespace fg_inputs {
template<class Resource> struct GameHudless {
    Microsoft::WRL::ComPtr<Resource> resource;
    unsigned state=0;
    bool flip=false;
};
template<class Resource> std::optional<GameHudless<Resource>> ReadGameHudless(
    const NVSDK_NGX_Parameter& p,bool requireState) {
    auto* resource=ReadResource<Resource>(p,"Opti.Hudless");
    if(!resource)return {};
    GameHudless<Resource> value; value.resource=resource;
    // COMMON=0 is explicit and valid; absence is not COMMON.
    if(p.Get("Opti.Hudless.State",&value.state)!=NVSDK_NGX_Result_Success&&requireState)return {};
    unsigned flip=0;
    if(p.Get("Opti.Hudless.Flip",&flip)==NVSDK_NGX_Result_Success)value.flip=flip!=0;
    return value;
}
}
