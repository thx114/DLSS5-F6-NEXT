#define gInputEncoding (sceneGuideFlags & 255u)
#include "dlssnr_game_colour.hlsli"
#undef gInputEncoding
#include "dlssnr_scene_signal.hlsli"

static const uint NrGenshinSourceVisibility = 8192u;

struct NrLightCell
{
    float3 rawGuide;
    float edit;
    float2 motion;
    float depth;
    float previousDepth;
    float2 depthSpan;
    bool thin;
    float foliageTag, foliageEdit;
};

groupshared float4 NrMotionChanges[64];

float4 NrObserveMotionChange(uint2 pixel, NrLightCell cell)
{
    const float2 previousUv = WorkUv(pixel) + cell.motion + float2(feedbackRasterOffsetUvX, feedbackRasterOffsetUvY);
    if (any(previousUv < 0.0) || any(previousUv >= 1.0)) return 0.0;
    const int2 address = int2(previousUv * WorkSize());
    const float4 context = t3.Load(int3(address, 0));
    const float4 history = t2.Load(int3(address, 0));
    if (!DhFinite4(context) || !DhFinite4(history) || context.a < 0.0 || abs(history.a) < 1.0 ||
        NrDepthDistance(cell.previousDepth, context.a) > max(0.025, NrSceneDepthLimit(depthTolerance) * 0.25) ||
        NrGuideDistance(cell.rawGuide, context.rgb) > NrSceneColourLimit(clipGamma)) return 0.0;
    const float2 change = cell.motion * float2(scenePictureWidth, scenePictureHeight) - history.yz;
    return float4(change, 1.0, 0.0);
}

float3 NrCommonMotion(uint2 thread)
{
    float2 sum = 0.0, low = 1e6, high = -1e6;
    float count = 0.0;
    const int2 local = int2(thread);
    const int2 backward = local + int2(local.x >= 2 ? -2 : 1, local.y >= 2 ? -2 : 1);
    const int2 forward = local + int2(local.x < 6 ? 2 : -1, local.y < 6 ? 2 : -1);
    const uint4 indices = uint4(local.y * 8 + backward.x, local.y * 8 + forward.x,
                                backward.y * 8 + local.x, forward.y * 8 + local.x);
    [unroll] for (uint tap = 0u; tap < 4u; ++tap)
    {
        const float4 value = NrMotionChanges[indices[tap]];
        if (value.z == 0.0) continue;
        sum += value.xy;
        low = min(low, value.xy);
        high = max(high, value.xy);
        count += 1.0;
    }
    const float2 mean = sum / max(count, 1.0);
    const float magnitude = length(mean);
    if (count < 3.0 || magnitude < 1.25 || length(high - low) > 0.75 + 0.08 * magnitude) return 0.0;
    return float3(mean, 1.0);
}

bool NrReadLightCell(uint2 pixel, out NrLightCell cell, out uint reason)
{
    cell = (NrLightCell)0;
    const float2 uv = WorkUv(pixel);
    reason = 3u;
    if (!DhDepth(t5, uv, cell.depth)) return false;
    reason = NrInvalidSceneMotion;
    if (!DhMotion(uv, cell.motion) || any(abs(cell.motion) > 1.0)) return false;
    uint2 rawSize, freshSize;
    t0.GetDimensions(rawSize.x, rawSize.y);
    t1.GetDimensions(freshSize.x, freshSize.y);
    const bool decodeRaw = (sceneGuideFlags & 256u) != 0u;
    float3 centre = t0.Load(int3(uint2(uv * rawSize), 0)).rgb;
    centre = NrSourceGuide(decodeRaw ? DecodeGameColour(centre) : centre);
    reason = 13u;
    if (!DhFinite3(centre)) return false;
    const float depthLimit = NrSceneDepthLimit(depthTolerance);
    const float colourLimit = NrSceneColourLimit(clipGamma);
    const float motionLimit = NrSceneMotionLimit(motionReject);
    const float strictDepth = min(depthLimit, 0.02);
    const float cellMotionLimit = max(0.75, motionLimit * 0.5);
    const bool sourceOwnership = (sceneGuideFlags & NrGenshinSourceVisibility) != 0u;
    const float radius = lerp(0.20, 0.40, saturate(reconstructionSpatial));
    float rawLight = 0.0, freshLight = 0.0, mass = 0.0;
    float nearest = cell.depth, farthest = cell.depth;
    uint consistent = 0u;
    float4 leafDepth=0;
    float leafEdit=0;
    const float foliage=smoothstep(.5,1.0,reconstructionSpatial);
    [unroll] for (uint tap = 0u; tap < 4u; ++tap)
    {
        const float2 offset = float2(tap & 1u, tap >> 1u) * 2.0 - 1.0;
        const float2 tapUv = uv + offset * radius / WorkSize();
        float depth; float2 motion;
        if (!DhDepth(t5, tapUv, depth) || !DhMotion(tapUv, motion)) continue;
        const float relative = NrDepthDistance(cell.depth, depth);
        const float motionError = length((motion - cell.motion) * float2(scenePictureWidth, scenePictureHeight));
        if (motionError >= motionLimit || (relative >= depthLimit && foliage<=0)) continue;
        float3 raw = t0.Load(int3(uint2(tapUv * rawSize), 0)).rgb;
        if (decodeRaw) raw = DecodeGameColour(raw);
        const float3 fresh = DecodeGameColour(t1.Load(int3(uint2(tapUv * freshSize), 0)).rgb);
        if (!DhFinite3(raw) || !DhFinite3(fresh)) continue;
        const float3 guide = NrSourceGuide(raw);
        const float colourError = NrGuideDistance(centre, guide);
        if(foliage>0 && colourError<min(.08,colourLimit) && motionError<min(1.5,motionLimit))
        {
            leafDepth+=float4(tap==0,tap==1,tap==2,tap==3)*depth;
            leafEdit+=NrSceneEdit(NrSceneLuma(fresh),NrSceneLuma(raw));
        }
        if(relative>=depthLimit) continue;
        const bool depthAmbiguous = relative < strictDepth;
        const float localMotionLimit = sourceOwnership && depthAmbiguous ? min(cellMotionLimit, 1.5) : cellMotionLimit;
        const bool sameSurface = colourError < colourLimit && motionError < localMotionLimit;
        if ((!depthAmbiguous || sourceOwnership) && !sameSurface) continue;
        if (sameSurface)
        {
            nearest = max(nearest, depth);
            farthest = min(farthest, depth);
            ++consistent;
        }
        cell.rawGuide += guide;
        rawLight += max(0.0, NrSceneLuma(raw));
        freshLight += max(0.0, NrSceneLuma(fresh));
        mass += 1.0;
    }
    if (mass < 2.0) { reason = 9u; return false; }
    cell.rawGuide /= mass;
    cell.edit = NrSceneEdit(freshLight / mass, rawLight / mass);
    cell.depthSpan = float2(NrDepthDistance(cell.depth, farthest), NrDepthDistance(cell.depth, nearest));
    cell.thin = consistent >= 2u && NrDepthDistance(nearest, farthest) >= strictDepth;
    if(all(leafDepth>1e-5) && NrDepthDistance(leafDepth.x,leafDepth.w)<.025 && NrDepthDistance(leafDepth.y,leafDepth.z)<.025)
    {
        const float first=.5*(leafDepth.x+leafDepth.w), second=.5*(leafDepth.y+leafDepth.z);
        const float other=NrDepthDistance(cell.depth,first)<NrDepthDistance(cell.depth,second) ? second : first;
        const float separation=NrDepthDistance(cell.depth,other);
        if(min(NrDepthDistance(cell.depth,first),NrDepthDistance(cell.depth,second))<.025 &&
            separation>.10 && separation<lerp(.10,.85,foliage))
        {
            cell.foliageTag=(other>cell.depth ? 1.0 : -1.0)*(1025.0+round(512.0*separation));
            cell.foliageEdit=leafEdit*.25;
        }
    }
    return DhFinite(cell.edit);
}

float NrReprojectLight(uint2 pixel, NrLightCell cell, float3 common, out float estimate, out float newCount, out uint reason, out uint depthGate)
{
    depthGate=0u;
    estimate = cell.edit; newCount = 1.0; reason = 1u;
    if (feedbackHistoryValid == 0u) return 0.0;
    const float window = min(4.0 * feedbackStabilitySeconds, 1.0);
    if (!DhFinite(feedbackDeltaSeconds) || feedbackDeltaSeconds <= 0.0 || feedbackDeltaSeconds >= window)
    { reason = 8u; return 0.0; }
    const float2 previousUv = WorkUv(pixel) + cell.motion + float2(feedbackRasterOffsetUvX, feedbackRasterOffsetUvY);
    if (!DhFinite2(previousUv) || any(previousUv < 0.0) || any(previousUv >= 1.0)) { reason = 6u; return 0.0; }
    int2 base; float2 fraction; DhFootprint(previousUv, base, fraction);
    const int2 primary = base + int2(fraction >= 0.5);
    const float limit = NrSceneDepthLimit(depthTolerance), strict = min(limit, 0.02);
    const float2 currentMotion = cell.motion * float2(scenePictureWidth, scenePictureHeight);
    const float colourLimit = NrSceneColourLimit(clipGamma);
    float mass = 0.0, sum = 0.0, count = 0.0; float3 guide = 0.0;
    bool checkedPlane = false, continuousPlane = false;
    reason = 9u;
    [unroll] for (uint tap = 0u; tap < 4u; ++tap)
    {
        const float weight = DhTapWeight(tap, fraction);
        if (weight <= 0.0) continue;
        const int2 address = DhTap(base, tap);
        const bool ownsSample = all(address == primary);
        if (!DhInside(address)) { if (ownsSample) { reason = 6u; return 0.0; } continue; }
        const float4 context = t3.Load(int3(address, 0));
        const float4 history = t2.Load(int3(address, 0));
        if (!DhFinite4(context) || !DhFinite4(history) || context.a < 0.0 || context.a > 1.0 || abs(history.a) < 1.0)
        { if (ownsSample) { depthGate=2u; return 0.0; } continue; }
        const float relative = NrDepthDistance(cell.previousDepth, context.a);
        bool explained;
        const float speedError = NrSceneMotionError(currentMotion, history.yz, common, explained);
        const float motionLimit = NrSceneMotionLimit(motionReject);
        if (relative >= strict)
        {
            const bool thinPair = cell.thin && history.a < 0.0;
            const bool movingSlope = length(currentMotion) > 1.5 && relative < limit &&
                max(cell.depthSpan.x, cell.depthSpan.y) > 0.003;
            // A sloped cell proves only its measured depth range. Test the
            // transported old sample against the appropriate side of that range.
            const float span = context.a < cell.previousDepth ? cell.depthSpan.x : cell.depthSpan.y;
            bool compatible = relative < limit && relative <= span + strict && (thinPair || movingSlope) &&
                speedError < motionLimit &&
                NrGuideDistance(cell.rawGuide, context.rgb) < colourLimit;
            if (!compatible && relative < limit && speedError < motionLimit &&
                NrGuideDistance(cell.rawGuide, context.rgb) < colourLimit && length(currentMotion) > 0.5)
            {
                if (!checkedPlane) continuousPlane = NrPriorDepthPlane(t3, base, fraction, int2(workWidth,workHeight), cell.previousDepth, strict);
                checkedPlane = true;
                compatible = continuousPlane;
            }
            if (!compatible)
            {
                if (ownsSample && context.a > cell.previousDepth) { depthGate=3u; return 0.0; }
                continue;
            }
        }
        if (speedError >= motionLimit)
        { if (ownsSample) { reason = 5u; return 0.0; } continue; }
        mass += weight; sum += weight * history.x; count += weight * abs(history.a); guide += weight * context.rgb;
    }
    if (mass < 0.25) { depthGate=4u; return 0.0; }
    const float rawChange = NrGuideDistance(cell.rawGuide, guide / mass);
    const float threshold = colourLimit * lerp(0.80, 0.25, saturate(reconstructionResponse));
    const float sourceTrust = 1.0 - smoothstep(threshold * 0.25, threshold, rawChange);
    if (sourceTrust <= 0.0) { reason = 10u; return 0.0; }
    const float samples = count / mass;
    const float retention = exp(-feedbackDeltaSeconds / window);
    const float spatialConfidence = smoothstep(0.15, lerp(0.75, 0.45, saturate(reconstructionFinalStabilityMix)), mass);
    const float weight = min(retention, samples / (samples + 1.0)) * sourceTrust * spatialConfidence;
    estimate = lerp(cell.edit, sum / mass, weight);
    newCount = min(1.0 + samples * sourceTrust * spatialConfidence, 128.0);
    reason = abs(estimate - cell.edit) > 1e-5 ? 0u : 12u;
    return weight;
}

void NrCompactScene(uint2 pixel, uint2 thread, bool inspect)
{
    const bool inside = DhInside(int2(pixel));
    NrLightCell cell = (NrLightCell)0;
    uint reason = 13u;
    bool valid = false;
    if (inside) valid = NrReadLightCell(pixel, cell, reason);
    float3 common = 0.0;
    float scale = 1.0;
    if (feedbackHistoryValid != 0u)
    {
        if (valid && (sceneGuideFlags & 512u)) scale=NrFittedScale(t6,t6.Load(int3(3,0,0)).x,
            WorkUv(pixel)+float2(nativeMotionPhaseUvX,nativeMotionPhaseUvY),uint2(motionWidth,motionHeight),
            uint2(scenePictureWidth,scenePictureHeight),cell.motion,cell.depth);
        if (valid && scale==1.0) scale = NrSurfaceDepthScale(t4, uint2(motionBaseX, motionBaseY), uint2(motionWidth, motionHeight),
            WorkUv(pixel) + float2(nativeMotionPhaseUvX, nativeMotionPhaseUvY), float2(mvScaleX, mvScaleY),
            t5, uint2(depthBaseX, depthBaseY), depthWidth==motionWidth && depthHeight==motionHeight &&
            nativeDepthPhaseUvX==nativeMotionPhaseUvX && nativeDepthPhaseUvY==nativeMotionPhaseUvY,
            depthInverted!=0u, cell.depth);
        cell.previousDepth = cell.depth * scale;
        NrMotionChanges[thread.y * 8u + thread.x] = valid ? NrObserveMotionChange(pixel, cell) : 0.0;
        GroupMemoryBarrierWithGroupSync();
        if (valid) common = NrCommonMotion(thread);
    }
    if (!inside) return;
    float estimate = 0.0, count = 0.0, weight = 0.0;
    uint depthGate=reason==9u ? 1u : 0u;
    if (valid) weight = NrReprojectLight(pixel, cell, common, estimate, count, reason, depthGate);
    const float delta = valid ? (estimate - cell.edit) * saturate(reconstructionStrength) : 0.0;
    if (inspect)
    {
        const float3 diagnostic = debugView == 1u ? (reason == NrInvalidSceneMotion ? 0.82.xxx : DhReasonColour(reason)) : debugView == 6u ?
            float3(0.0, weight, 0.0) : debugView == 2u ? saturate(count / 32.0).xxx : saturate(0.5 + delta).xxx;
        u0[pixel] = float4(diagnostic, 1.0);
        return;
    }
    const bool moving = length(cell.motion * float2(scenePictureWidth, scenePictureHeight)) >= 1.5 || common.z > 0.0;
    u0[pixel] = float4(delta, weight * saturate(reconstructionStrength), cell.edit,
        NrPackLightFootprint(cell.depthSpan, moving));
    if(valid && reason==9u && depthGate>=3u && weight==0 && cell.foliageTag!=0)
        u0[pixel]=float4(0,0,cell.foliageEdit,cell.foliageTag);
    u1[pixel] = float4(estimate, cell.motion * float2(scenePictureWidth, scenePictureHeight), cell.thin ? -count : count);
    u2[pixel] = float4(cell.rawGuide, valid ? cell.depth : -1.0);
    u3[pixel] = float4(common.xy, NrPackMotionSupport(common.z, scale), float(reason)+float(depthGate)/16.0);
}
