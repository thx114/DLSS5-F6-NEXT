// SPDX-License-Identifier: GPL-3.0-or-later
// NR residual reconstruction, independent of persistent-detail ancestry.
// References: SVGF (Schied et al., HPG 2017); NVIDIA NRD RELAX history clamping
// and antilag. This implementation filters signed model edits, not radiance.
// Low-frequency illumination has separate geometry-authenticated state.
// No extra dispatch, readback, wait, model cache or displayed-frame feedback.
#ifndef DLSSNR_RECONSTRUCTION_INCLUDED
#define DLSSNR_RECONSTRUCTION_INCLUDED

#include "dlssnr_illumination.hlsli"

struct NrLocal
{
    float3 mean;
    float variance;
    float3 signalSlope;
    float3 signalTrust;
    float3 signalVariance;
};

// Spatial support is CURRENT source only. Original scene colour is never blurred.
// Both depth and appearance stop edges; motion prevents support from another
// independently moving surface. Device Z is not presented as a shading normal.
NrLocal NrNeighbourhood(uint2 p, float3 raw, float3 edit, float z, float2 mv)
{
    NrLocal local;
    local.mean = edit;
    local.signalSlope = 0.0;
    local.signalTrust = 0.0;
    float3 rawSum = 0.0, editSum = 0.0, rawSecond = 0.0;
    float3 editSecond = 0.0, crossMoment = 0.0;
    float signalCount = 1.0;
    float3 second = edit * edit;
    float total = 1.0;
    const float colourLimit = 0.015 + 0.04 * min(DhPeak(abs(raw)), 1.0);
    const float depthLimit = max(min(depthTolerance, 0.015), 1e-5);
    [loop] for (int y = -1; y <= 1; ++y)
    {
        [loop] for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0) continue;
            const int2 q = int2(p) + int2(x, y);
            float tapZ; float2 tapMv; float3 tapRaw, tapEdit;
            if (reconstruction == 2u)
            {
                const NrLightSource tap = NrLightNeighbour(p, int2(x, y));
                if ((tap.valid & kNrLightEdit) == 0u) continue;
                tapZ = tap.depth; tapMv = tap.motion; tapRaw = tap.raw; tapEdit = tap.edit;
            }
            else
            {
                if (!DhInside(q)) continue;
                const float2 uv = (float2(q) + 0.5) / float2(workWidth, workHeight);
                if (!DhDepth(t5, uv, tapZ) || !DhMotion(uv, tapMv)) continue;
                const float4 colour = t0.Load(int3(q, 0)), fresh = t1.Load(int3(q, 0));
                if (!DhFinite4(colour) || !DhFinite4(fresh)) continue;
                tapRaw = colour.rgb; tapEdit = fresh.rgb - tapRaw;
                if (!DhFinite3(tapEdit)) continue;
            }
            const float relative = abs(z - tapZ) / max(max(z, tapZ), 1e-6);
            if (relative >= depthLimit) continue;
            const float motionDistance = length((tapMv - mv) * float2(workWidth, workHeight));
            if (motionDistance >= 0.75) continue;
            const float colourDistance = DhPeak(abs(tapRaw - raw));
            // Estimate the part of the signed edit explained by current scene
            // structure. Geometry and motion have already authenticated this
            // tap. Colour edges supply the regression, never spatial blending.
            const float3 rawDelta = tapRaw - raw;
            const float3 editDelta = tapEdit - edit;
            rawSum += rawDelta; editSum += editDelta;
            rawSecond += rawDelta * rawDelta;
            editSecond += editDelta * editDelta;
            crossMoment += rawDelta * editDelta;
            signalCount += 1.0;
            const float edge = 1.0 - smoothstep(colourLimit * 0.5, colourLimit, colourDistance);
            const float w = (x == 0 || y == 0 ? 0.5 : 0.25) * edge *
                (1.0 - relative / depthLimit) * (1.0 - motionDistance / 0.75);
            if (w <= 0.0) continue;
            local.mean += w * tapEdit;
            second += w * tapEdit * tapEdit;
            total += w;
        }
    }
    local.mean /= total;
    local.variance = DhPeak(max(second / total - local.mean * local.mean, 0.0));
    const float3 rawVariance = max(rawSecond / signalCount - rawSum * rawSum / (signalCount * signalCount), 0.0);
    const float3 editVariance = max(editSecond / signalCount - editSum * editSum / (signalCount * signalCount), 0.0);
    local.signalVariance = editVariance;
    const float3 covariance = crossMoment / signalCount - rawSum * editSum / (signalCount * signalCount);
    local.signalSlope = clamp(covariance / max(rawVariance, 1e-6), -8.0, 8.0);
    local.signalTrust = smoothstep(0.8, 0.98, saturate(covariance * covariance /
        max(rawVariance * editVariance, 1e-10))) * smoothstep(1e-5, 1e-4, rawVariance);
    local.signalTrust *= 1.0 - smoothstep(7.0, 8.0, abs(local.signalSlope));
    return local;
}

bool NrPrevious(float2 uv, float z, out float3 residual,
                out float moment, out float depthTrust, out float3 previousRaw, out uint reason)
{
    residual = 0.0; moment = 0.0; depthTrust = 1.0;
    previousRaw = 0.0;
    reason = 13u;
    if (!DhFinite2(uv) || !DhWorkTexture(t2) || !DhWorkTexture(t3)) return false;
    if (any(uv < 0.0) || any(uv >= 1.0)) { reason = 6u; return false; }
    int2 base; float2 fraction;
    DhFootprint(uv, base, fraction);
    const float tolerance = NrTemporalDepthLimit();
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        const float w = DhTapWeight(i, fraction);
        if (w <= 0.0) continue;
        const int2 q = DhTap(base, i);
        if (!DhInside(q)) { reason = 6u; return false; }
        const float4 s = t2.Load(int3(q, 0));
        const float4 geometry = t3.Load(int3(q, 0));
        if (!DhFinite4(s) || !DhFinite4(geometry) ||
            s.a < 0.0 || geometry.a < 0.0 || geometry.a > 1.0) return false;
        const float relative = abs(z - geometry.a) / max(max(z, geometry.a), 1e-6);
        if (relative >= tolerance) { reason = 9u; return false; }
        depthTrust = min(depthTrust, 1.0 - smoothstep(tolerance * 0.5, tolerance, relative));
        residual += w * s.rgb; moment += w * s.a;
        previousRaw += w * geometry.rgb;
    }
    return DhFinite3(residual) && DhFinite(moment);
}

DhResult NrEvaluate(uint2 p, out float4 illumination)
{
    illumination = float4(0, 0, 0, -1);
    DhResult r = (DhResult)0;
    const float4 raw = t0.Load(int3(p, 0));
    const float4 fresh = t1.Load(int3(p, 0));
    r.answer = DhFinite4(fresh) ? fresh : float4(DhFinite3(raw.rgb) ? raw.rgb : 0.0,
        DhFinite(fresh.a) ? fresh.a : 1.0);
    r.sourceRaw = DhFinite3(raw.rgb) ? raw.rgb : 0.0;
    if ((DhFinite(raw.a) && raw.a < 0.0) || (DhFinite(fresh.a) && fresh.a < 0.0))
    {
        r.answer = float4(DhFinite3(fresh.rgb) ? fresh.rgb : 0.0, -1.0);
        r.detail = float4(0.0, 0.0, 0.0, -1.0);
        r.stabilized = float4(0.0, 0.0, 0.0, -1.0);
        r.context = float4(r.sourceRaw, -1.0);
        r.reprojected = 0.0;
        r.reason = 13u;
        return r;
    }
    const float3 edit = DhFinite3(fresh.rgb - raw.rgb) ? fresh.rgb - raw.rgb : 0.0;
    r.detail = float4(edit, 0.0);
    r.stabilized = float4(edit, 0.0);
    r.sourceSecondMoment = dot(edit, edit) / 3.0;
    r.context = float4(r.sourceRaw, -1.0);
    r.reprojected = raw.rgb;
    r.reason = 1u;
    if (!DhFinite4(raw) || !DhFinite4(fresh) || !DhFinite3(edit) ||
        !DhFinite(reconstructionStrength) || reconstructionStrength <= 0.0 ||
        !DhFinite(reconstructionSpatial) || !DhFinite(reconstructionResponse) ||
        !DhFinite(feedbackStabilitySeconds) || feedbackStabilitySeconds <= 0.0 ||
        !DhFinite(depthTolerance) || depthTolerance < 0.0) return r;
    float z; float2 mv;
    if (!DhDepth(t5, WorkUv(p), z)) { r.reason = 3u; return r; }
    const bool split = reconstruction == 2u;
    r.context.a = z;
    if (!DhMotion(WorkUv(p), mv)) { r.reason = 5u; return r; }
    // A missing or rejected history seeds the exact current edit. This avoids
    // a spatial-blur pulse whenever a moving surface loses its correspondence.
    // The scene adapter can keep its full-resolution resolve verbatim because
    // this branch seeds history without changing even the work-grid answer.
    const bool adjacent = NrAdjacentHistory();
    [branch] if (!adjacent)
    {
        if (feedbackHistoryValid != 0u && DhFinite(feedbackDeltaSeconds) &&
            feedbackDeltaSeconds >= feedbackStabilitySeconds) r.reason = 8u;
        if (split)
        {
            const float3 low = NrObserveIllumination(p, edit, z, mv, 0.0, false).edit;
            if (DhFinite3(low)) illumination = float4(low, 1.0);
        }
        r.sourceSecondMoment = 0.0;
        return r;
    }
    const NrLocal local = NrNeighbourhood(p, raw.rgb, edit, z, mv);
    if (!DhFinite3(local.mean) || !DhFinite(local.variance)) return r;
    const float spatial = saturate(reconstructionSpatial);
    float spatialMix = 0.0;
    float3 previous = edit, previousRaw = raw.rgb;
    float moment = 0.0, depthTrust = 0.0;
    float3 sceneStructure = 0.0, signalVariance = local.signalVariance;
    const float2 previousUv = WorkUv(p) + mv + float2(feedbackRasterOffsetUvX, feedbackRasterOffsetUvY);
    bool history = false;
    history = NrPrevious(previousUv, z, previous, moment, depthTrust, previousRaw, r.reason);
    if (history)
    {
        float confidence, motionConfidence; float3 amplitude, contrast, variance;
        uint rejection;
        history = DhStructure(p, previousUv, mv, confidence, amplitude, contrast,
                              motionConfidence, variance, rejection);
        depthTrust *= confidence * motionConfidence;
        const float noiseFloor = DhFinite(sigmaFloor) ? clamp(sigmaFloor, 1.0 / 1024.0, 0.1) : 0.01;
        sceneStructure = saturate(contrast / max(4.0 * noiseFloor, 0.02));
        // The edge-gated spatial kernel can have zero variance at a sharp
        // texture peak. The already authenticated cross patch still sees
        // its NR signal, including detail absent from the raw image.
        signalVariance = max(signalVariance, variance);
        r.reason = history ? 0u : rejection;
        if (history)
        {
            // Transport the smooth remainder, restoring only interpolation
            // loss explained by verified current scene structure.
            previous += local.signalTrust * local.signalSlope * (raw.rgb - previousRaw);
            // Spatial smoothing rises only with innovation, not coherent texture.
            const float innovation = DhPeak(abs(edit - previous));
            const float noiseFraction = saturate(moment / max(DhPeak(signalVariance), 0.0001));
            spatialMix = spatial * (1.0 - DhPeak(sceneStructure)) * noiseFraction *
                saturate(innovation / max(2.0 * sqrt(local.variance), 0.02));
        }
    }
    float3 lowCurrent = 0.0, lowPrevious = 0.0;
    float3 layerPrevious = 0.0;
    float layerSamples = 0.0;
    float lowSamples = 0.0, lowDepthTrust = 0.0;
    bool lowHistory = false;
    float sourceConfidence = 0.0;
    float sameLayerTrust = 0.0;
    float stableSourceLight = 0.0;
    float layerTrust = 0.0;
    bool lightMotion = false;
    float stabilityMotionTrust = 0.0;
    if (split)
    {
        lightMotion = NrLightMotionField(p, mv, stabilityMotionTrust);
        if (lightMotion)
            lowHistory = NrIlluminationPrevious(previousUv, z, lowPrevious, lowSamples, lowDepthTrust, sameLayerTrust);
        const NrIlluminationObservation observed = NrObserveIllumination(p, edit, z, mv, previousUv, lowHistory);
        lowCurrent = observed.edit;
        sourceConfidence = observed.sourceConfidence;
        if (!observed.mixedCoverage && observed.foregroundSupport <= 0.0)
            stableSourceLight = observed.stableSourceLight;
        // The low band owns its own source/geometry authentication. A fine
        // texture failing DhStructure cannot discard unrelated broad lighting.
        // The exact adjacent published source and real motion remain mandatory.
        [branch] if (lightMotion && (observed.mixedCoverage || observed.foregroundSupport > 0.0 ||
                                    (!lowHistory && observed.layerSupport > 0.0)))
        {
            const float priorDepth = NrIlluminationFootprintDepth(previousUv);
            const float layerBoundary = 0.025;
            const bool changesLayer = NrIlluminationRelativeDepth(priorDepth, z) > layerBoundary;
            const bool obscured = priorDepth > z && changesLayer;
            float support = obscured ? observed.foregroundSupport :
                max(observed.foregroundSupport, observed.mixedCoverage ? 0.96 : 0.0);
            // A coherent foreground now covers a farther prior centre. It may
            // recover illumination from the same material to either side, not
            // from that centre. A newly exposed rear layer gets no such grant.
            const bool newlyCovered = support <= 0.0 && !lowHistory &&
                priorDepth >= 0.0 && priorDepth < z && changesLayer;
            if (newlyCovered) support = observed.layerSupport;
            const float donorDepth = newlyCovered ? layerBoundary : 0.075;
            if (support > 0.0 && NrIlluminationLayerPrevious(previousUv, raw.rgb, z, donorDepth, layerPrevious, layerSamples))
                layerTrust = support;
        }
        if (!lowHistory) history = false;
    }
    const float3 bandEdit = edit - lowCurrent;
    float3 current = lerp(bandEdit, local.mean - lowCurrent, spatialMix);
    if (split && lowHistory) previous -= lowPrevious;
    float3 reconstructed = current;
    float weight = 0.0;
    float newMoment = 0.0;
    if (history && depthTrust > 0.0)
    {
        const float dt = feedbackDeltaSeconds;
        const float window = feedbackStabilitySeconds;
        const float warmup = 0.95;
        const float decay = min(exp(-dt / window), warmup);
        // Innovation energy evolves independently of history acceptance. A
        // single-channel flicker must not lock the variance to a rejected
        // extreme; its signal uses the same peak-channel metric as Antilag.
        const float innovation = DhPeak(abs(bandEdit - previous));
        newMoment = lerp(innovation * innovation, moment, decay);
        const float temporalVariance = max(moment, 0.0);
        // Coherent edits changing outside their observed noise envelope should
        // not wait for the whole history window. Random local variation gets a
        // larger envelope; source-colour changes were already vetoed above.
        const float response = saturate(reconstructionResponse);
        const float sigma = sqrt(max(temporalVariance + local.variance, 0.0001));
        const float threshold = max(0.02, (4.0 - 2.0 * response) * sigma);
        const float change = DhPeak(abs(local.mean - lowCurrent - previous));
        const float antilag = 1.0 - response * smoothstep(threshold, threshold * 2.0, change);
        weight = min(exp(-dt / window), warmup) * depthTrust * antilag * antilag;
        // Repeated bilinear feedback is a low-pass filter even with perfect
        // motion. Bound its contribution on coherent subpixel detail; retain
        // the full temporal window for measured noise and integer reprojection.
        int2 historyBase; float2 phase;
        DhFootprint(previousUv, historyBase, phase);
        const float footprint = 4.0 * max(phase.x*(1.0-phase.x), phase.y*(1.0-phase.y));
        // Each signed colour component has its own signal. A red texture
        // cannot veto denoising of an unrelated green or blue innovation.
        const float3 structure = max(sceneStructure, 1.0 - saturate(temporalVariance / max(signalVariance, 0.0001)));
        const float3 baseCap = 1.0 / (1.0 + 8.0 * footprint * structure);
        const float3 temporalWeight = min(weight, lerp(baseCap, 1.0.xxx, local.signalTrust));
        const float envelope = max(0.015, 2.5 * sqrt(max(temporalVariance + local.variance, 0.0001)));
        const float3 difference = previous - current;
        const float3 rectified = current + difference * min(1.0, envelope / max(DhPeak(abs(difference)), 1e-6));
        reconstructed = lerp(current, rectified, temporalWeight);
        weight = DhPeak(temporalWeight);
    }
    float lowWeight = 0.0;
#ifdef NR_TURN_SUPPRESSION
    float turnSuppression = 0.0;
#endif
    if (split)
    {
        // NR-only illumination variation is not evidence of a scene change.
        // Independent source/geometry/motion rejection still releases history.
        // A longer window applies only to the broad edit, never raw texture.
        const float window = min(4.0 * feedbackStabilitySeconds, 1.0);
        const float confidence = lowDepthTrust * sourceConfidence;
        const float decay = exp(-feedbackDeltaSeconds / window);
        const float ordinary = min(decay, lowSamples / (lowSamples + 1.0)) * confidence;
        const float layer = max(min(decay, layerSamples / (layerSamples + 1.0)) * layerTrust - ordinary, 0.0);
        lowWeight = ordinary + layer;
        float3 filteredLow = lowCurrent + ordinary * (lowPrevious - lowCurrent) + layer * (layerPrevious - lowCurrent);
        float stabilityNoise = 0.0;
        [branch] if (reconstructionFinalStabilityMix > 0.0 && stabilityMotionTrust > 0.0 && lowWeight < decay)
        {
            float priorLight, samples;
            const float trust = NrFinalStabilityLight(previousUv, raw.rgb, z, priorLight, samples);
            const float candidate = min(decay, samples / (1.0 + samples)) * stabilityMotionTrust * trust;
            const float extra = saturate(reconstructionFinalStabilityMix) * max(candidate - lowWeight, 0.0);
            const float difference = priorLight - dot(lowCurrent, float3(0.2126, 0.7152, 0.0722));
            if (extra > 0.0)
            {
                filteredLow += extra * clamp(difference, -0.10, 0.10);
                lowWeight += extra;
                stabilityNoise = extra * rsqrt(samples);
            }
        }
        reconstructed += filteredLow;
#ifdef NR_TURN_SUPPRESSION
        if (lowHistory && layer <= 0.0)
            turnSuppression = NrTurningLightSuppression(mv, lowPrevious, filteredLow,
                confidence * sameLayerTrust * stableSourceLight, lowSamples);
#endif
        // Debias a new sequence before extending its lighting window. Each
        // positive history tap supplied a valid count and same-source depth.
        const float priorNoise = ordinary * rsqrt(max(lowSamples, 1.0)) + layer * rsqrt(max(layerSamples, 1.0)) + stabilityNoise;
        illumination = float4(filteredLow, 1.0 / max((1.0-lowWeight)*(1.0-lowWeight) + priorNoise*priorNoise, 1.0/1024.0));
    }
#ifdef NR_TURN_SUPPRESSION
    const float3 displayEdit = reconstructed - turnSuppression;
#else
    const float3 displayEdit = reconstructed;
#endif
    const float3 answer = raw.rgb + lerp(edit, displayEdit, saturate(reconstructionStrength));
    if (!DhFinite3(answer) || !DhFinite3(reconstructed) || !DhFinite(newMoment)) return r;
    r.answer = float4(answer, fresh.a);
    // Keep the full residual; consumers split it with the matching low-band sample.
    r.detail = float4(reconstructed, newMoment);
    r.sourceSecondMoment = newMoment;
    r.weight = weight; r.stabilityWeight = split ? lowWeight : weight;
    if (history || lowWeight > 0.0) r.reason = DhPeak(abs(answer - fresh.rgb)) > 1e-5 ? 0u : 12u;
    return r;
}

void NrReconstruct(uint2 p, uint2 thread, bool inspect)
{
    // Partial edge tiles must also populate the halo and reach the barrier.
    if (reconstruction == 2u) NrLoadIlluminationTile(p, thread);
    if (p.x >= workWidth || p.y >= workHeight) return;
    float4 illumination;
    const DhResult r = NrEvaluate(p, illumination);
    if (inspect)
    {
        float3 rgb = debugView == 1u ? DhReasonColour(r.reason) :
            debugView == 4u ? t1.Load(int3(p, 0)).rgb :
            debugView == 6u ? (reconstruction == 2u ? float3(r.weight, r.stabilityWeight, 0.0) : float3(r.stabilityWeight, 0.15, 1.0 - r.stabilityWeight)) : r.answer.rgb;
        u0[p] = float4(saturate(rgb), 1.0);
        return;
    }
    u0[p] = r.answer;
    u1[p] = r.detail;
    u2[p] = r.context;
    if (reconstruction == 2u) u3[p] = illumination;
}
#endif
