cbuffer Params : register(b0)
{
    uint workWidth : packoffset(c0.y);
    uint workHeight : packoffset(c0.z);
    uint sceneColourContract : packoffset(c11.z);
    float feedbackDeltaSeconds : packoffset(c12.y);
    uint feedbackHistoryValid : packoffset(c13.y);
    float reconstructionStrength : packoffset(c15.x);
#ifdef NR_TUNED
    float currentEdge : packoffset(c16.w);
    float4 light : packoffset(c17);
    float4 matchParams : packoffset(c18);
    float crossRelative : packoffset(c19.x);
    uint reasonMode : packoffset(c19.y);
    uint reasonFocus : packoffset(c19.z);
    float reasonOpacity : packoffset(c19.w);
#endif
};

Texture2D<float4> rawPicture : register(t0);
Texture2D<float4> freshPicture : register(t1);
Texture2D<float4> pictureGuide : register(t2);
Texture2D<float4> previousEndpoint : register(t3);
RWTexture2D<float4> correctedPicture : register(u0);
RWTexture2D<float4> nextEndpoint : register(u1);
#ifdef NR_EXPLAIN
RWTexture2D<float4> displayReason : register(u2);
#endif

static const uint TileSize = 16u;
static const uint SharedSize = TileSize + 2u;
static const float TauSeconds = .18;
static const float GeometryEdgeLimit = .065;
static const float3 Luma = float3(.2126, .7152, .0722);
static const int2 Cross[4] = { int2(0, -1), int2(-1, 0), int2(1, 0), int2(0, 1) };
groupshared float3 work[SharedSize * SharedSize];

float3 ToLinear(float3 value)
{
    return select(value <= .04045, value / 12.92, pow((max(value, .04045) + .055) / 1.055, 2.4));
}

float3 ToSrgb(float3 value)
{
    return select(value <= .0031308, value * 12.92, 1.055 * pow(max(value, .0031308), 1.0 / 2.4) - .055);
}

bool LegalSdr(float3 colour)
{
    return all(isfinite(colour)) && all(colour >= 0.0) && all(colour <= 1.0);
}

bool HasHistory()
{
    return feedbackHistoryValid != 0u && isfinite(feedbackDeltaSeconds) &&
        feedbackDeltaSeconds > 0.0 && feedbackDeltaSeconds <= 3.0 * TauSeconds &&
        isfinite(reconstructionStrength) && reconstructionStrength > 0.0;
}

uint SharedAddress(uint2 location)
{
    return location.y * SharedSize + location.x;
}

float3 LoadRawAndEdit(int2 pixel, int2 extent, out float4 fresh, out float3 linearFresh, out float4 guide)
{
    const bool inside = all(pixel >= 0) && all(pixel < extent);
    const int3 coordinate = int3(clamp(pixel, int2(0, 0), extent - 1), 0);
    const float3 raw = rawPicture.Load(coordinate).rgb;
    const bool validRaw = LegalSdr(raw);
    const float rawY = validRaw ? dot(ToLinear(raw), Luma) : -1.0;
    fresh = 0.0;
    guide = 0.0;
    linearFresh = 0.0;
    if (inside)
    {
        fresh = freshPicture.Load(coordinate);
        guide = pictureGuide.Load(coordinate);
        if (validRaw && (sceneColourContract & 1u) == 0u && guide.w == 1.0 && LegalSdr(fresh.rgb) &&
            any(asuint(raw) != asuint(fresh.rgb)))
        {
            linearFresh = ToLinear(fresh.rgb);
            return float3(rawY, dot(linearFresh, Luma) - rawY, 1.0);
        }
    }
    return float3(rawY, 0.0, 0.0);
}

float SceneThreshold(float rawY)
{
    return max(.012, .12 * rawY);
}

float MatchedEdit(uint2 center, float rawY, float centerEdit, float threshold)
{
    float numerator = centerEdit;
    float mass = 1.0;
    [unroll] for (uint tap = 0; tap < 4u; ++tap)
    {
        const float3 neighbour = work[SharedAddress(center + Cross[tap])];
        const float weight = .75 * neighbour.z * saturate(1.0 - abs(rawY - neighbour.x) / threshold);
        numerator += weight * neighbour.y;
        mass += weight;
    }
    return numerator / mass;
}

float EndpointAdjustment(uint2 pixel, uint2 center, float4 guide, float rawY, float localEdit, float threshold)
{
    if (!HasHistory() || !all(isfinite(guide.xyz)) || guide.z <= 0.0 || guide.z > 1.0) return 0.0;
    const float2 endpoint = round(float2(pixel) + guide.xy);
    if (any(endpoint < 0.0) || any(endpoint > float2(workWidth - 1u, workHeight - 1u))) return 0.0;
    const float4 history = previousEndpoint.Load(int3(uint2(endpoint), 0));
    if (history.w != 1.0 || !all(isfinite(history.xy))) return 0.0;

    const float rawStep = rawY - history.x;
    const float innovation = history.y - localEdit;
    if (abs(rawStep) >= max(.006, .12 * abs(history.x)) && abs(innovation) <= max(.004, .35 * abs(rawStep))) return 0.0;
    float worstError = abs(rawStep) / threshold;
    [unroll] for (uint tap = 0; tap < 4u; ++tap)
    {
        const int2 offset = Cross[tap];
        const int2 oldNeighbor = clamp(int2(endpoint) + offset, int2(0, 0), int2(workWidth, workHeight) - 1);
        const float oldY = previousEndpoint.Load(int3(oldNeighbor, 0)).x;
        const float nowY = work[SharedAddress(center + offset)].x;
        if (oldY < 0.0 || nowY < 0.0 || !isfinite(oldY) ||
            abs(nowY - rawY) >= GeometryEdgeLimit || abs(oldY - history.x) >= GeometryEdgeLimit) return 0.0;
        worstError = max(worstError, abs(nowY - oldY) / SceneThreshold(nowY));
    }
    if (worstError >= 1.0) return 0.0;
    const float rawMatch = saturate(1.0 - worstError);
    return innovation * exp(-feedbackDeltaSeconds / TauSeconds) * guide.z * rawMatch * saturate(reconstructionStrength);
}

#ifdef NR_TUNED
#include "dlssnr_endpoint_rejection.hlsli"
#endif
#ifdef NR_GENSHIN_BUILDING
#include "dlssnr_genshin_building.hlsli"
#endif

float3 Quantize(float3 encoded)
{
    if ((sceneColourContract & 2u) != 0u)
        return f16tof32(f32tof16(encoded));
    const float codeMax = (sceneColourContract & 4u) != 0u ? 1023.0 : 255.0;
    return round(encoded * codeMax) / codeMax;
}

[numthreads(16, 16, 1)]
void CSEndpointCross(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID,
                     uint thread : SV_GroupIndex)
{
    const uint2 pixel = id.xy;
    const int2 extent = int2(workWidth, workHeight);
    const uint2 center = local.xy + 1u;
    float4 fresh, guide;
    float3 linearFresh;
    const float3 sample = LoadRawAndEdit(int2(pixel), extent, fresh, linearFresh, guide);
    work[SharedAddress(center)] = sample;

    if (thread < 4u * TileSize)
    {
        const uint axis = thread / TileSize;
        const uint coordinate = thread % TileSize + 1u;
        const uint outer = (axis & 1u) != 0u ? SharedSize - 1u : 0u;
        const uint2 halo = axis < 2u ? uint2(outer, coordinate) : uint2(coordinate, outer);
        const int2 position = int2(group.xy * TileSize + halo) - 1;
        float4 haloFresh, haloGuide;
        float3 haloLinear;
        work[SharedAddress(halo)] = LoadRawAndEdit(position, extent, haloFresh, haloLinear, haloGuide);
    }
    GroupMemoryBarrierWithGroupSync();

    if (any(pixel >= uint2(extent))) return;
    float4 payload = float4(sample.x, 0.0, 0.0, 0.0);
#ifdef NR_GENSHIN_BUILDING
    if ((sceneColourContract & 8u) != 0u) payload.z = -1.0;
#endif
#ifdef NR_TUNED
    uint reason = WhySmall;
#ifdef NR_EXPLAIN
    const float3 inputRgb = fresh.rgb;
    if (sample.z != 1.0) reason = sample.x < 0 || !LegalSdr(fresh.rgb) ? WhyInput :
        guide.w != 1.0 ? (guide.z < 0 ? uint(-guide.z) : WhyHistory) : WhyNoEdit;
#endif
#endif
    if (sample.z == 1.0)
    {
        const float threshold = SceneThreshold(sample.x);
        const float localEdit = MatchedEdit(center, sample.x, sample.y, threshold);
        const float capacity = .65 * abs(sample.y);
        const float lower = max(-capacity, -min(linearFresh.r, min(linearFresh.g, linearFresh.b)));
        const float upper = min(capacity, 1.0 - max(linearFresh.r, max(linearFresh.g, linearFresh.b)));
#ifdef NR_GENSHIN_BUILDING
        const float3 rawRgb = rawPicture.Load(int3(pixel, 0)).rgb;
        const float measured = clamp(GenshinAdjustment(pixel, center, guide, rawRgb, sample.x, localEdit, reason), lower, upper);
#elif defined(NR_TUNED)
        const float measured = clamp(TunedAdjustment(pixel,center,guide,sample.x,localEdit,reason),lower,upper);
#else
        const float measured = clamp(EndpointAdjustment(pixel, center, guide, sample.x, localEdit, threshold), lower, upper);
#endif
        const float correction = f16tof32(f32tof16(measured));
        float deliveredEdit = localEdit;
        if (correction != 0.0)
        {
            fresh.rgb = Quantize(ToSrgb(saturate(linearFresh + correction)));
            deliveredEdit += dot(ToLinear(fresh.rgb) - linearFresh, Luma);
        }
        payload = float4(sample.x, deliveredEdit, correction, 1.0);
#ifdef NR_GENSHIN_BUILDING
        if (all(guide.xy == 0.0)) payload.y = f16tof32(f32tof16(deliveredEdit));
        payload.z = GenshinChromaCode(rawRgb);
        if ((sceneColourContract & 8u) != 0u) payload.w = sample.y;
        if ((sceneColourContract & 8u) != 0u && correction != 0.0)
        {
            const float adjusted = GenshinTextureAdjustment(pixel, center, guide, rawRgb, correction);
            if (adjusted != correction)
                fresh.rgb = Quantize(ToSrgb(saturate(linearFresh + f16tof32(f32tof16(clamp(adjusted, lower, upper))))));
        }
#endif
    }
    correctedPicture[pixel] = fresh;
    nextEndpoint[pixel] = payload;
#ifdef NR_EXPLAIN
    if (reason == WhySmall && any(asuint(fresh.rgb) != asuint(inputRgb))) reason = WhyChanged;
    bool show = !reasonFocus || reason == reasonFocus;
    float3 colour = ReasonColour(reason);
    displayReason[pixel] = float4(reasonMode == 2 ? (show ? colour : 0.0) :
        lerp(fresh.rgb,colour,show ? reasonOpacity : 0.0),fresh.a);
#endif
}
