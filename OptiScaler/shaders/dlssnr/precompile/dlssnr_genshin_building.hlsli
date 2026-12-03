float2 GenshinChroma(float3 rgb)
{
    return rgb.rb - rgb.gg;
}

float GenshinChromaCode(float3 rgb)
{
    const uint2 code = uint2(round((GenshinChroma(rgb) + 1.0) * 15.5));
    return float(code.x | (code.y << 5));
}

bool GenshinEndpoint(int2 base, float2 phase, bool needEdit, out float4 sample)
{
    sample = 0.0;
    [unroll] for (int row = 0; row < 2; ++row)
    {
        [unroll] for (int column = 0; column < 2; ++column)
        {
            const float weight = (row ? phase.y : 1.0 - phase.y) * (column ? phase.x : 1.0 - phase.x);
            if (weight > 0.0)
            {
                const float4 payload = previousEndpoint.Load(int3(base + int2(column, row), 0));
                if (!ValidStoredEndpoint(payload) || !all(isfinite(payload.xyz))) return false;
                sample.x += weight * payload.x;
                if (needEdit)
                {
                    const uint code = uint(payload.z);
                    sample.yzw += weight * float3(payload.y, float2(code & 31u, code >> 5) / 15.5 - 1.0);
                }
            }
        }
    }
    return true;
}

bool GenshinContourMatch(int2 base, float2 phase, uint2 center, float4 slopes, float3 rawRgb,
                        float rawY, float localEdit, out float weightedInnovation, out uint reason, out bool phaseMismatch)
{
    weightedInnovation = 0.0;
    phaseMismatch = false;
    float4 history;
    reason = WhyHistory;
    if (!GenshinEndpoint(base, phase, true, history)) return false;
    const float innovation = history.y - localEdit;
    const float rawStep = rawY - history.x;
    reason = WhyLighting;
    if (abs(rawStep) >= max(light.y, light.z * abs(history.x)) &&
        abs(innovation) <= max(light.w, matchParams.x * abs(rawStep))) return false;
    reason = WhyCenter;
    float worst = abs(rawStep) / max(matchParams.y, matchParams.z * rawY);
    if (any(abs(history.zw - GenshinChroma(rawRgb)) > .075)) return false;
    if (worst >= 1.0) { phaseMismatch = true; return false; }

    [unroll] for (uint tap = 0; tap < 4; ++tap)
    {
        const int2 offset = Cross[tap];
        float4 neighbour;
        reason = WhyHistory;
        if (!GenshinEndpoint(base + offset, phase, false, neighbour)) return false;
        const float previousSlope = neighbour.x - history.x;
        reason = WhyCrossMatch;
        if (abs(slopes[tap]) >= currentEdge && previousSlope * slopes[tap] <= 0.0) return false;
        const float nowY = work[SharedAddress(center + offset)].x;
        const float tolerance = max(matchParams.w, crossRelative * nowY);
        worst = max(worst, max(abs(nowY - neighbour.x), abs(previousSlope - slopes[tap])) / tolerance);
        if (worst >= 1.0) { phaseMismatch = true; return false; }
    }
    reason = WhySmall;
    weightedInnovation = innovation * (1.0 - worst);
    return true;
}

float GenshinAdjustment(uint2 pixel, uint2 center, float4 guide, float3 rawRgb, float rawY, float localEdit, out uint reason)
{
    float4 slopes;
    [unroll] for (uint tap = 0; tap < 4; ++tap)
        slopes[tap] = work[SharedAddress(center + Cross[tap])].x - rawY;
    if (!any(abs(slopes) >= currentEdge) || max(abs(guide.x), abs(guide.y)) < .125)
        return TunedAdjustment(pixel, center, guide, rawY, localEdit, reason);

    reason = WhyHistory;
    if (!HasHistory()) return 0.0;
    reason = WhyMotion;
    if (!all(isfinite(guide.xyz)) || guide.z <= 0.0 || guide.z > 1.0) return 0.0;
    reason = WhyConfidence;
    if (guide.z < .75) return 0.0;
    const float2 position = float2(pixel) + guide.xy;
    reason = WhyBounds;
    if (any(pixel < 1u) || any(pixel + 1u >= uint2(workWidth, workHeight)) ||
        any(position < 1.0) || any(position > float2(workWidth, workHeight) - 2.0)) return 0.0;

    [unroll] for (uint tap = 0; tap < 4; ++tap)
    {
        reason = WhyInput;
        if (work[SharedAddress(center + Cross[tap])].x < 0.0) return 0.0;
        const float4 adjacent = pictureGuide.Load(int3(int2(pixel) + Cross[tap], 0));
        reason = WhyHalo;
        if (adjacent.w != 1.0 || !all(isfinite(adjacent.xyz)) || adjacent.z < .75 || adjacent.z > 1.0 ||
            any(abs(adjacent.xy - guide.xy) > .5)) return 0.0;
    }
    const int2 base = int2(floor(position));
    float weightedInnovation;
    bool phaseMismatch;
    if (!GenshinContourMatch(base, position - base, center, slopes, rawRgb, rawY, localEdit, weightedInnovation, reason, phaseMismatch))
    {
        const float2 nearest = round(position);
        const float2 displacement = nearest - position;
        const float distanceSq = dot(displacement, displacement);
        if (!phaseMismatch || distanceSq == 0.0 || distanceSq > .35 * .35)
            return 0.0;
        if (!GenshinContourMatch(int2(nearest), 0.0, center, slopes, rawRgb, rawY, localEdit, weightedInnovation, reason, phaseMismatch))
            return 0.0;
        weightedInnovation *= .75;
    }
    return weightedInnovation * min(.80, exp(-feedbackDeltaSeconds / TauSeconds)) * guide.z * saturate(reconstructionStrength);
}

float GenshinTextureAdjustment(uint2 pixel, uint2 center, float4 guide, float3 rawRgb, float baseline)
{
    if (baseline == 0.0 || guide.z < .8 || max(abs(guide.x), abs(guide.y)) < .125 ||
        any(pixel < 1u) || any(pixel + 1u >= uint2(workWidth, workHeight))) return baseline;
    const float2 position = float2(pixel) + guide.xy;
    if (any(position < 1.0) || any(position > float2(workWidth, workHeight) - 2.0)) return baseline;
    const int2 base = int2(floor(position));
    const float2 phase = position - base;
    const float rawY = work[SharedAddress(center)].x;
    const float tolerance = max(.004, .05 * rawY);
    const float code = GenshinChromaCode(rawRgb);
    float total = 0.0, peak = 0.0, minimum = 1.0;
    [unroll] for (uint tap = 0; tap < 5; ++tap)
    {
        const int2 offset = tap < 4 ? Cross[min(tap, 3u)] : int2(0, 0);
        const float3 now = work[SharedAddress(center + offset)];
        if (now.z != 1.0 || abs(now.x - rawY) >= currentEdge * .5) return baseline;
        const int3 location = int3(int2(pixel) + offset, 0);
        const float4 adjacent = pictureGuide.Load(location);
        if (adjacent.w != 1.0 || !all(isfinite(adjacent.xyz)) || adjacent.z < .8 || adjacent.z > 1.0 ||
            any(abs(adjacent.xy - guide.xy) > .375)) return baseline;
        if (GenshinChromaCode(rawPicture.Load(location).rgb) != code) return baseline;
        float2 old = 0.0;
        [unroll] for (int row = 0; row < 2; ++row)
            [unroll] for (int column = 0; column < 2; ++column)
            {
                const float weight = (row ? phase.y : 1.0 - phase.y) * (column ? phase.x : 1.0 - phase.x);
                if (weight > 0.0)
                {
                    const float4 payload = previousEndpoint.Load(int3(base + offset + int2(column,row), 0));
                    if (payload.z != code || !all(isfinite(payload.xw)) || abs(payload.x - now.x) >= currentEdge * .5) return baseline;
                    old += weight * payload.xw;
                }
            }
        if (abs(old.x - now.x) > tolerance) return baseline;
        const float delta = (old.y - now.y) * sign(baseline);
        minimum = min(minimum, delta);
        peak = max(peak, delta);
        total += delta;
    }
    if (minimum <= 0.0 || minimum < .4 * peak) return baseline;
    const float midpoint = .1 * total;
    const float blend = exp(-feedbackDeltaSeconds / TauSeconds) * guide.z * saturate(reconstructionStrength);
    return baseline + sign(baseline) * blend * clamp(midpoint - abs(baseline), -.5 * abs(baseline), .5 * abs(baseline));
}
