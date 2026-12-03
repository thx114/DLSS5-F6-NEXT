// SPDX-License-Identifier: GPL-3.0-or-later
// Reconstruction-only broad signed-edit state. Raw scene colour is never
// filtered or fed back. Storage t6/u3 is distinct from legacy detail stability.
#ifndef DLSSNR_ILLUMINATION_INCLUDED
#define DLSSNR_ILLUMINATION_INCLUDED

float NrTemporalDepthLimit()
{
    return clamp(depthTolerance, 1e-5, 1.60);
}

// Source appearance is authenticated at the illumination scale. High-frequency
// bilinear attenuation may change contrast without changing this surface's
// lighting. Signed patch mean detects real brightness changes; correlation and
// centre identity reject replacements that happen to have the same mean.
bool NrIlluminationSourcePrevious(float2 uv, float z, out float3 previous, out float coverage)
{
    previous=0.0; coverage=0.0;
    if(!DhFinite2(uv)||any(uv<0.0)||any(uv>=1.0))return false;
    int2 base;float2 phase;DhFootprint(uv,base,phase);
    const float tolerance=NrTemporalDepthLimit();
    float validMass=0.0;
    [unroll]for(uint i=0u;i<4u;++i)
    {
        const float w=DhTapWeight(i,phase);if(w<=0.0)continue;
        const int2 q=DhTap(base,i);if(!DhInside(q))continue;
        const float4 v=t3.Load(int3(q,0));
        if(!DhFinite4(v)||v.a<0.0||v.a>1.0)return false;
        const float relative=abs(z-v.a)/max(max(z,v.a),1e-6);
        if(relative>=tolerance)continue;
        previous+=w*v.rgb;
        validMass+=w;
    }
    if(validMass<0.5)return false;
    previous/=validMass;
    coverage=saturate(validMass);
    return DhFinite3(previous);
}

// Load each current and reprojected source once per tile, including the halo.
// Cache validity separately: an invalid prior tap must not hide current geometry.
static const int kNrLightRadius = 3;
static const uint kNrLightTile = 8 + 2 * kNrLightRadius;
struct NrLightSource
{
    float3 raw;
    float3 edit;
    float3 previous;
    float2 motion;
    float depth;
    float previousCoverage;
    uint valid;
};
groupshared NrLightSource gNrLight[kNrLightTile * kNrLightTile];
static const uint kNrLightInside = 1u, kNrLightGuides = 2u, kNrLightRaw = 4u,
                  kNrLightEdit = 8u, kNrLightPrevious = 16u, kNrLightMotion = 32u;

bool NrAdjacentHistory()
{
    return feedbackHistoryValid != 0u && DhFinite(feedbackDeltaSeconds) &&
        feedbackDeltaSeconds > 0.0 && feedbackDeltaSeconds < feedbackStabilitySeconds &&
        DhFinite2(float2(feedbackRasterOffsetUvX, feedbackRasterOffsetUvY));
}

void NrLoadIlluminationTile(uint2 p, uint2 thread)
{
    const int2 origin = int2(p - thread) - kNrLightRadius;
    const bool adjacent = NrAdjacentHistory();
    const float2 raster = float2(feedbackRasterOffsetUvX, feedbackRasterOffsetUvY);
    [loop] for (uint i = thread.y * 8u + thread.x; i < kNrLightTile * kNrLightTile; i += 64u)
    {
        const int2 q = origin + int2(i % kNrLightTile, i / kNrLightTile);
        NrLightSource s = (NrLightSource)0;
        if (DhInside(q))
        {
            s.valid = kNrLightInside;
            const float2 uv = WorkUv(uint2(q));
            const bool motionValid = DhMotion(uv, s.motion);
            if (motionValid) s.valid |= kNrLightMotion;
            if (DhDepth(t5, uv, s.depth) && motionValid)
            {
                s.valid |= kNrLightGuides;
                const float4 raw = t0.Load(int3(q, 0)), fresh = t1.Load(int3(q, 0));
                s.raw = raw.rgb;
                s.edit = fresh.rgb - raw.rgb;
                if (DhFinite3(s.raw)) s.valid |= kNrLightRaw;
                if (DhFinite4(raw) && DhFinite4(fresh) && DhFinite3(s.edit)) s.valid |= kNrLightEdit;
                [branch] if (adjacent && (s.valid & kNrLightRaw))
                {
                    if (NrIlluminationSourcePrevious(uv + s.motion + raster, s.depth,
                                                     s.previous, s.previousCoverage))
                        s.valid |= kNrLightPrevious;
                }
            }
        }
        gNrLight[i] = s;
    }
    GroupMemoryBarrierWithGroupSync();
}

uint NrLightIndex(uint2 p)
{
    const uint2 local = (p & 7u) + kNrLightRadius;
    return local.y * kNrLightTile + local.x;
}

NrLightSource NrLightNeighbour(uint2 p, int2 offset)
{
    return gNrLight[int(NrLightIndex(p)) + offset.y * int(kNrLightTile) + offset.x];
}

bool NrLightMotionField(uint2 p, float2 mv, out float coverageConfidence)
{
    coverageConfidence = 0.0;
    float2 neighbours[4];
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        const int2 q = clamp(int2(p) + DhCross(i + 1u), int2(0, 0), int2(workWidth, workHeight) - 1);
        const NrLightSource s = NrLightNeighbour(p, q - int2(p));
        if ((s.valid & kNrLightMotion) == 0u) return false;
        neighbours[i] = s.motion;
    }
    float confidence;
    if (!DhMotionField(mv, neighbours, 0.0, confidence)) return false;
    [branch] if (reconstructionFinalStabilityMix > 0.0)
    {
        const float limit = clamp(motionReject, 0.05, 256.0);
        const float2 size = float2(workWidth, workHeight);
        float jump = 0.0;
        [unroll] for (uint index = 0; index < 4; ++index)
            jump = max(jump, length((neighbours[index] - mv) * size));
        coverageConfidence = confidence * (1.0 - smoothstep(limit * 0.5, limit, jump));
    }
    return true;
}

float NrIlluminationRelativeDepth(float a, float b)
{
    return abs(a - b) / max(max(a, b), 1e-6);
}

float NrIlluminationFootprintDepth(float2 uv)
{
    if (!DhFinite2(uv) || any(uv < 0.0) || any(uv >= 1.0)) return -1.0;
    const int2 centre = int2(uv * float2(workWidth, workHeight));
    const float oldDepth = t3.Load(int3(centre, 0)).a;
    return DhFinite(oldDepth) && oldDepth >= 0.0 && oldDepth <= 1.0 ? oldDepth : -1.0;
}

struct NrIlluminationObservation
{
    float3 edit;
    float sourceConfidence;
    float stableSourceLight;
    bool mixedCoverage;
    float foregroundSupport;
    float layerSupport;
};

float NrLightSourceConfidence(float3 reference, float3 previousCentre, float2 previousUv,
    float3 a, float3 b, float3 av, float3 bv, float3 covariance)
{
    const float colourScale = clamp(clipGamma / 0.08, 1.0, 25.0);
    const float brightness = 1.0 - smoothstep(0.004 * colourScale, 0.012 * colourScale, DhPeak(abs(a - b)));
    const float3 correlation = clamp(covariance / sqrt(max(av * bv, 1e-12)), -1.0, 1.0);
    const float3 energy = min(av, bv) / max(max(av, bv), 1e-6);
    int2 base; float2 phase;
    DhFootprint(previousUv, base, phase);
    const float2 attenuation = 4.0 * phase * (1.0 - phase);
    const float footprint = max(attenuation.x, attenuation.y);
    // A fractional footprint can attenuate real source texture. An integer
    // match cannot use this allowance to authenticate a changed centre.
    const float minimumPower = (1.0 - attenuation.x) * (1.0 - attenuation.y);
    const float3 energyTrust = minimumPower > 1e-4 ?
        smoothstep(0.4 * minimumPower, 0.8 * minimumPower, energy) : 1.0.xxx;
    const float3 correlationTrust = lerp(1.0.xxx, smoothstep(0.65, 0.95, correlation),
        smoothstep(1e-6, 1e-5, min(av, bv)));
    const float3 shapeTrust = lerp(1.0.xxx, correlationTrust * energyTrust,
        smoothstep(1e-5, 1e-4, max(av, bv)));
    const float3 centreLimit = 0.015 * colourScale + 1.5 * footprint * sqrt(max(av, bv));
    const float3 trust = shapeTrust * (1.0 - smoothstep(centreLimit, 2.0 * centreLimit,
        abs(reference - previousCentre)));
    return brightness * min(trust.x, min(trust.y, trust.z));
}

NrIlluminationObservation NrObserveIllumination(uint2 p, float3 edit, float z, float2 mv,
                                                float2 previousUv, bool checkSource)
{
    const int centre = int(NrLightIndex(p));
    const NrLightSource c = gNrLight[centre];
    const float3 raw = c.raw;
    checkSource = checkSource && (c.valid & kNrLightPrevious) != 0u;
    float3 sum = 0.0;
    float total = 0.0;
    float3 layerSum = 0.0;
    float layerTotal = 0.0;
    uint separated = 0u;
    float farther = 0.0;
    float3 currentSum = 0.0, previousSum = 0.0, currentSecond = 0.0, previousSecond = 0.0, cross = 0.0;
    float paired = 0.0, available = 0.0;
    bool missingGuide = false;
    const float2 size = float2(workWidth, workHeight);
    const float tolerance = max(min(depthTolerance, 0.015), 1e-5);
    const float layerDepth = min(depthTolerance, 0.075);
    // Share the depth/motion admission and tile read across both estimates.
    [loop] for (int y = -kNrLightRadius; y <= kNrLightRadius; ++y)
    [loop] for (int x = -kNrLightRadius + ((y + kNrLightRadius) & 1); x <= kNrLightRadius; x += 2)
    {
        const NrLightSource s = gNrLight[centre + y * int(kNrLightTile) + x];
        if ((s.valid & kNrLightInside) == 0u) continue;
        missingGuide = missingGuide || (s.valid & kNrLightGuides) == 0u;
        const float relative = NrIlluminationRelativeDepth(z, s.depth);
        const float2 motionDelta = (s.motion - mv) * size;
        const bool sameSurface = relative < tolerance && dot(motionDelta, motionDelta) < 0.75 * 0.75;
        const float kernel = 2 * (4 - abs(x)) * (4 - abs(y));
        if (checkSource && sameSurface && (s.valid & kNrLightGuides) != 0u)
        {
            available += kernel;
            if ((s.valid & kNrLightPrevious) != 0u)
            {
                const float3 a = s.raw - raw, b = s.previous - raw;
                const float pairedKernel = kernel * s.previousCoverage;
                currentSum += a * pairedKernel; previousSum += b * pairedKernel;
                currentSecond += a * a * pairedKernel; previousSecond += b * b * pairedKernel;
                cross += a * b * pairedKernel; paired += pairedKernel;
            }
        }
        if ((s.valid & kNrLightEdit) == 0u) continue;
        const float colour = DhPeak(abs(s.raw - raw));
        if (s.depth < z)
            farther += kernel * smoothstep(0.025, 0.075, relative) * smoothstep(0.027, 0.05, colour);
        // A narrow layer may cover several disconnected image samples. Keep
        // those samples together, while excluding the source behind them.
        if (relative < layerDepth && colour < 0.027)
        {
            const float layer = kernel * (1.0 - smoothstep(0.012, 0.027, colour)) *
                (1.0 - smoothstep(layerDepth * (0.035 / 0.075), layerDepth, relative));
            layerSum += s.edit * layer;
            layerTotal += layer;
        }
        else if (relative > 0.025 && colour > 0.027)
            separated |= (x < 0 ? 1u : x > 0 ? 2u : 0u) | (y < 0 ? 4u : y > 0 ? 8u : 0u);
        if (!sameSurface) continue;
        const float weight = kernel * (1.0 - smoothstep(0.12, 0.20, colour));
        sum += s.edit * weight;
        total += weight;
    }
    NrIlluminationObservation result;
    result.mixedCoverage = z > 0.0 && layerTotal >= 22.0 && ((separated & 3u) == 3u || (separated & 12u) == 12u);
    result.foregroundSupport = smoothstep(0.0, 6.0, farther) * smoothstep(16.0, 22.0, layerTotal);
    result.layerSupport = smoothstep(22.0, 72.0, layerTotal);
    const float3 regular = total > 0.0 ? sum / total : edit;
    result.edit = layerTotal > 0.0 ? lerp(regular, layerSum / layerTotal,
        max(result.foregroundSupport, result.mixedCoverage ? 1.0 : 0.0)) : regular;
    result.sourceConfidence = 0.0;
    result.stableSourceLight = 0.0;
    if (checkSource && !missingGuide && paired > 0.0 && paired >= 0.75 * available)
    {
        const float inv = rcp(paired);
        const float3 a = currentSum * inv, b = previousSum * inv;
        result.sourceConfidence = NrLightSourceConfidence(raw, c.previous, previousUv, a, b,
            max(currentSecond * inv - a * a, 0.0), max(previousSecond * inv - b * b, 0.0), cross * inv - a * b);
        result.stableSourceLight = 1.0 - smoothstep(0.006, 0.018, DhPeak(abs(a - b)));
    }
    return result;
}

bool NrIlluminationPrevious(float2 uv, float z, out float3 illumination, out float samples,
                            out float depthTrust, out float sameLayerTrust)
{
    illumination = 0.0; samples = 1024.0; depthTrust = 1.0;
    sameLayerTrust = 0.0;
    if (!DhFinite2(uv) || any(uv < 0.0) || any(uv >= 1.0) || !DhWorkTexture(t6) || !DhWorkTexture(t3)) return false;
    int2 base; float2 phase;
    DhFootprint(uv, base, phase);
    const float tolerance = NrTemporalDepthLimit();
    float validMass = 0.0;
    float largestDepthChange = 0.0;
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        const float w = DhTapWeight(i, phase);
        if (w <= 0.0) continue;
        const int2 q = DhTap(base, i);
        if (!DhInside(q)) continue;
        const float4 s = t6.Load(int3(q, 0));
        const float4 geometry = t3.Load(int3(q, 0));
        if (!DhFinite4(s) || s.a < 1.0 || s.a > 1024.0 ||
            !DhFinite4(geometry) || geometry.a < 0.0 || geometry.a > 1.0) return false;
        const float relative = abs(z - geometry.a) / max(max(z, geometry.a), 1e-6);
        if (relative >= tolerance) continue;
        depthTrust=min(depthTrust,1.0-smoothstep(tolerance*0.5,tolerance,relative));
        largestDepthChange = max(largestDepthChange, relative);
        samples = min(samples, s.a);
        illumination += w * s.rgb;
        validMass += w;
    }
    if (validMass < 0.25) return false;
    illumination /= validMass;
    depthTrust *= saturate(validMass);
    sameLayerTrust = smoothstep(0.95, 0.999, validMass) * (1.0 - smoothstep(0.012, 0.025, largestDepthChange));
    return DhFinite3(illumination);
}

#ifdef NR_TURN_SUPPRESSION
float NrTurningLightSuppression(float2 motion, float3 previous, float3 filtered, float confidence, float samples)
{
    const float aspect = float(workWidth) / float(workHeight);
    const float speed = length(motion * float2(aspect, 1.0)) / max(feedbackDeltaSeconds, 1e-4);
    const float moving = smoothstep(0.12, 0.4, speed);
    const float trust = smoothstep(0.55, 0.90, confidence) * smoothstep(2.0, 8.0, samples);
    const float3 luma = float3(0.2126, 0.7152, 0.0722);
    const float headroom = clamp(0.004 + 0.16 * feedbackDeltaSeconds, 0.004, 0.02);
    const float ceiling = max(0.0, dot(previous, luma)) + headroom;
    return moving * trust * max(0.0, dot(filtered, luma) - ceiling);
}
#endif

float NrFinalStabilityLight(float2 uv, float3 raw, float z, out float light, out float samples)
{
    light = 0.0;
    samples = 1024.0;
    if (!DhFinite2(uv) || any(uv < 0.0) || any(uv >= 1.0) ||
        !DhWorkTexture(t3) || !DhWorkTexture(t6)) return 0.0;
    const float depthLimit = NrTemporalDepthLimit();
    const float colourLimit = clamp(clipGamma, 0.005, 2.0);
    int2 base; float2 phase;
    DhFootprint(uv, base, phase);
    float mass = 0.0, depthTrust = 1.0, colourError = 0.0;
    [unroll] for (uint index = 0u; index < 4u; ++index)
    {
        const float weight = DhTapWeight(index, phase);
        if (weight <= 0.0) continue;
        const int2 address = DhTap(base, index);
        if (!DhInside(address)) return 0.0;
        const float4 guide = t3.Load(int3(address, 0));
        if (!DhFinite4(guide) || guide.a < 0.0 || guide.a > 1.0) return 0.0;
        const float relative = NrIlluminationRelativeDepth(z, guide.a);
        if (relative >= depthLimit)
        {
            if (guide.a < z) continue;
            return 0.0;
        }
        const float4 prior = t6.Load(int3(address, 0));
        if (!DhFinite4(prior) || prior.a < 1.0 || prior.a > 1024.0) return 0.0;
        colourError = max(colourError, DhPeak(abs(guide.rgb - raw)));
        depthTrust = min(depthTrust, 1.0 - smoothstep(depthLimit * 0.5, depthLimit, relative));
        light += weight * dot(prior.rgb, float3(0.2126, 0.7152, 0.0722));
        samples = min(samples, prior.a);
        mass += weight;
    }
    if (mass < 0.25 || !DhFinite(light)) return 0.0;
    light /= mass;
    return mass * depthTrust * (1.0 - smoothstep(colourLimit * 0.5, colourLimit, colourError));
}

// Reproject the low band of an intermittently covered layer. It may borrow
// from nearby samples of its own layer, never a neighbouring colour/depth
// layer or the full residual. At least two prior samples must corroborate it.
bool NrIlluminationLayerPrevious(float2 uv, float3 source, float z, float maximumRelativeDepth,
                                out float3 illumination, out float samples)
{
    illumination = 0.0; samples = 0.0;
    if (!DhFinite2(uv) || any(uv < 0.0) || any(uv >= 1.0) || !DhWorkTexture(t6)) return false;
    const float2 px = uv * float2(workWidth, workHeight) - 0.5;
    const int2 centre = int2(floor(px + 0.5));
    const float depthLimit = max(min(depthTolerance, maximumRelativeDepth), 1e-5);
    float weight = 0.0, sumMass = 0.0;
    float3 sourceDelta = 0.0;
    uint donors = 0u;
    [loop] for (int y = -2; y <= 2; ++y)
    [loop] for (int x = -2; x <= 2; ++x)
    {
        const int2 q = centre + int2(x, y);
        if (!DhInside(q)) continue;
        const float4 guide = t3.Load(int3(q, 0));
        if (!DhFinite4(guide) || guide.a < 0.0 || guide.a > 1.0) continue;
        const float relative = NrIlluminationRelativeDepth(z, guide.a);
        const float3 delta = guide.rgb - source;
        const float colour = DhPeak(abs(delta));
        if (relative >= depthLimit || colour >= 0.024) continue;
        const float4 prior = t6.Load(int3(q, 0));
        if (!DhFinite4(prior) || prior.a < 1.0 || prior.a > 1024.0) continue;
        const float2 d = float2(q) - px;
        const float w = (1.0 - smoothstep(0.012, 0.024, colour)) *
            (1.0 - smoothstep(depthLimit * 0.55, depthLimit, relative)) / (1.0 + dot(d, d));
        weight += w;
        sourceDelta += w * delta;
        illumination += w * prior.rgb;
        sumMass += w * prior.a;
        donors += w > 0.08 ? 1u : 0u;
    }
    if (donors < 2u || weight < 0.38 || DhPeak(abs(sourceDelta)) >= 0.013 * weight) return false;
    illumination /= weight;
    samples = sumMass / weight;
    return DhFinite3(illumination) && DhFinite(samples);
}

#endif
