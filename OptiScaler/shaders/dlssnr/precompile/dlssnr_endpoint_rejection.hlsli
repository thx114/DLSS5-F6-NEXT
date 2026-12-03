#define NR_REASON(id,name,r,g,b,cn,en) static const uint Why##name = id;
#include "../../../dlssnr/NrRejectionReasons.inc"
#undef NR_REASON

float3 ReasonColour(uint reason) {
    switch(reason) {
#define NR_REASON(id,name,r,g,b,cn,en) case id: return float3(r,g,b)/255.0;
#include "../../../dlssnr/NrRejectionReasons.inc"
#undef NR_REASON
    }
    return 0.0;
}

bool ValidStoredEndpoint(float4 payload) {
#ifdef NR_GENSHIN_BUILDING
    if ((sceneColourContract & 8u) != 0u) return payload.z >= 0.0 && isfinite(payload.w);
#endif
    return payload.w == 1.0;
}

float TunedAdjustment(uint2 pixel,uint2 center,float4 guide,float rawY,float localEdit,out uint reason) {
    reason=WhyHistory;
    if (!HasHistory()) return 0.0;
    reason=WhyMotion;
    if (!all(isfinite(guide.xyz)) || guide.z <= 0.0 || guide.z > 1.0) return 0.0;
    const float2 endpoint=round(float2(pixel)+guide.xy);
    reason=WhyBounds;
    if (any(endpoint<0.0) || any(endpoint>float2(workWidth-1u,workHeight-1u))) return 0.0;
    const float4 history=previousEndpoint.Load(int3(uint2(endpoint),0));
    reason=WhyHistory;
    if (!ValidStoredEndpoint(history) || !all(isfinite(history.xy))) return 0.0;
    const float rawStep=rawY-history.x, innovation=history.y-localEdit;
    reason=WhyLighting;
    if (abs(rawStep)>=max(light.y,light.z*abs(history.x)) && abs(innovation)<=max(light.w,matchParams.x*abs(rawStep))) return 0.0;
    float worst=abs(rawStep)/max(matchParams.y,matchParams.z*rawY);
    reason=WhyCenter;
    if (worst>=1.0) return 0.0;
    [unroll] for(uint tap=0;tap<4u;++tap) {
        const int2 offset=Cross[tap];
        const float oldY=previousEndpoint.Load(int3(clamp(int2(endpoint)+offset,int2(0,0),int2(workWidth,workHeight)-1),0)).x;
        const float nowY=work[SharedAddress(center+offset)].x;
        reason=WhyInput;
        if(oldY<0 || nowY<0 || !isfinite(oldY)) return 0.0;
        reason=WhyNewEdge;
        if(abs(nowY-rawY)>=currentEdge) return 0.0;
        reason=WhyOldEdge;
        if(abs(oldY-history.x)>=light.x) return 0.0;
        worst=max(worst,abs(nowY-oldY)/max(matchParams.w,crossRelative*nowY));
        reason=WhyCrossMatch;
        if(worst>=1.0) return 0.0;
    }
    reason=WhySmall;
#ifdef NR_GENSHIN_BUILDING
    if (all(guide.xy == 0.0) && history.y == f16tof32(f32tof16(localEdit))) return 0.0;
#endif
    return innovation*exp(-feedbackDeltaSeconds/TauSeconds)*guide.z*saturate(1.0-worst)*saturate(reconstructionStrength);
}
