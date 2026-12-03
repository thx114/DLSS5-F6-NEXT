cbuffer Params : register(b0)
{
    uint2 pictureSize : packoffset(c0.x);
    uint2 halfSize : packoffset(c0.z);
    uint hasCutFlag : packoffset(c4.y);
    uint hasPair : packoffset(c7.x);
    uint hasNativeVeto : packoffset(c7.y);
    uint hasHardDistrust : packoffset(c7.z);
#ifdef NR_TUNED
    float closureBase : packoffset(c1.z);
    float closureSlope : packoffset(c1.w);
    float minConfidence : packoffset(c2.y);
    uint explain : packoffset(c7.w);
#endif
};

Texture2D<float4> Backward : register(t0);
Texture2D<float4> Reverse : register(t1);
Texture2D<float> HardDistrust : register(t2);
Texture2D<float> NativeVeto : register(t3);
Texture2D<uint> Cut : register(t4);
RWTexture2D<float4> Guide : register(u0);

groupshared uint gRejected[100];
#ifdef NR_TUNED
#define NR_REASON(id,name,r,g,b,cn,en) static const uint Why##name = id;
#include "../dlssnr/NrRejectionReasons.inc"
#undef NR_REASON
#endif

bool Inside(float2 pixel)
{
    return all(pixel >= 0.0) && all(pixel <= float2(pictureSize) - 1.0);
}

bool SampleFlow(Texture2D<float4> flow, float2 pixel, out float2 vector)
{
    const float2 samplePosition = clamp((pixel + 0.5) * 0.5 - 0.5, 0.0, float2(halfSize) - 1.0);
    const int2 base = int2(samplePosition);
    const int2 upper = min(base + 1, int2(halfSize) - 1);
    const float2 fraction = samplePosition - base;
    const float2 topLeft = flow.Load(int3(base, 0)).xy;
    const float2 topRight = fraction.x > 0.0 ? flow.Load(int3(upper.x, base.y, 0)).xy : topLeft;
    const float2 bottomLeft = fraction.y > 0.0 ? flow.Load(int3(base.x, upper.y, 0)).xy : topLeft;
    const float2 bottomRight = fraction.y > 0.0 && fraction.x > 0.0 ? flow.Load(int3(upper, 0)).xy :
                              fraction.y > 0.0 ? bottomLeft : topRight;
    vector = lerp(lerp(topLeft, topRight, fraction.x), lerp(bottomLeft, bottomRight, fraction.x), fraction.y);
    return all(isfinite(vector));
}

float3 CheckPair(int2 pixel)
{
    if (!Inside(pixel))
        return 0.0;
#ifdef NR_TUNED
    float2 back, forward;
    if (!SampleFlow(Backward,pixel,back)) return float3(0,0,-float(WhyMotion));
    const float2 previous = pixel + back;
    if (!Inside(previous)) return float3(0,0,-float(WhyBounds));
    if (!SampleFlow(Reverse,previous,forward)) return float3(0,0,-float(WhyMotion));
    if (!Inside(previous+forward)) return float3(0,0,-float(WhyBounds));
    const float error = length(back+forward);
    const float allowance = closureBase + closureSlope*max(length(back),length(forward));
    if (error >= allowance) return float3(0,0,-float(WhyClosure));
    const float confidence = 1.0-error/allowance;
    return float3(back,confidence < minConfidence ? -float(WhyConfidence) : confidence);
#else
    float2 back;
    if (!SampleFlow(Backward, pixel, back))
        return float3(0.0, 0.0, -1.0);
    const float2 previous = pixel + back;
    float2 forward;
    if (!Inside(previous) || !SampleFlow(Reverse, previous, forward) || !Inside(previous + forward))
        return float3(0.0, 0.0, -1.0);

    const float error = length(back + forward);
    const float allowance = 1.5 + 0.1 * max(length(back), length(forward));
    return float3(back, error < allowance ? 1.0 - error / allowance : -1.0);
#endif
}

#ifdef NR_TUNED
uint Protection(int2 pixel)
{
    if (any(pixel == 0) || any(pixel == int2(pictureSize) - 1))
        return 2;
    if (hasNativeVeto && NativeVeto.Load(int3(pixel, 0)) > 0.0)
        return 7;
    if (!hasHardDistrust)
        return false;
    const int2 lo = (pixel - 1) / 2;
    const int2 hi = min((pixel + 1) / 2, int2(halfSize) - 1);
    return max(max(HardDistrust.Load(int3(lo, 0)), HardDistrust.Load(int3(hi.x, lo.y, 0))),
               max(HardDistrust.Load(int3(lo.x, hi.y, 0)), HardDistrust.Load(int3(hi, 0)))) >= 1.0 ? 6 : 0;
}
#else
bool Protected(int2 pixel)
{
    if (any(pixel == 0) || any(pixel == int2(pictureSize) - 1))
        return true;
    if (hasNativeVeto && NativeVeto.Load(int3(pixel, 0)) > 0.0)
        return true;
    if (!hasHardDistrust)
        return false;
    const int2 lo = (pixel - 1) / 2;
    const int2 hi = min((pixel + 1) / 2, int2(halfSize) - 1);
    return max(max(HardDistrust.Load(int3(lo, 0)), HardDistrust.Load(int3(hi.x, lo.y, 0))),
               max(HardDistrust.Load(int3(lo.x, hi.y, 0)), HardDistrust.Load(int3(hi, 0)))) >= 1.0;
}
#endif

[numthreads(8, 8, 1)]
void FinishedGuide(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint thread : SV_GroupIndex)
{
    const int2 origin = int2(group.xy) * 8;
    const int2 pixel = origin + int2(local.xy);
    const bool inside = all(pixel < int2(pictureSize));
    const bool hardCut = hasCutFlag && Cut.Load(int3(0, 0, 0)) != 0;
    if (hardCut || !hasPair)
    {
        if (inside)
#ifdef NR_TUNED
        {
            const uint reason = hardCut ? 1 : Protection(pixel);
            Guide[pixel] = float4(0,0,explain ? -float(reason) : 0,reason ? 0 : 1);
        }
#else
            Guide[pixel] = float4(0.0, 0.0, 0.0, !hardCut && !Protected(pixel) ? 1.0 : 0.0);
#endif
        return;
    }

    const float3 center = CheckPair(pixel);
    const uint centerIndex = (local.y + 1) * 10 + local.x + 1;
    gRejected[centerIndex] = center.z < 0.0;
    if (thread < 36)
    {
        const uint2 halo = thread < 20 ? uint2(thread % 10, (thread / 10) * 9) :
                           uint2(((thread - 20) / 8) * 9, ((thread - 20) % 8) + 1);
        gRejected[halo.y * 10 + halo.x] = CheckPair(origin + int2(halo) - 1).z < 0.0;
    }
    GroupMemoryBarrierWithGroupSync();

    if (!inside)
        return;
    uint veto = 0;
    [unroll]
    for (int row = -1; row <= 1; ++row)
        [unroll]
        for (int col = -1; col <= 1; ++col)
            veto |= gRejected[int(centerIndex) + row * 10 + col];
#ifdef NR_TUNED
    uint reason = center.z < 0 ? uint(-center.z) : veto ? WhyHalo : Protection(pixel);
    Guide[pixel] = reason ? float4(0,0,explain ? -float(reason) : 0,0) : float4(center,1);
#else
    Guide[pixel] = veto != 0 || Protected(pixel) ? float4(0.0, 0.0, 0.0, 0.0) : float4(center, 1.0);
#endif
}
