cbuffer Params : register(b0)
{
    uint workWidth : packoffset(c0.y);
    uint workHeight : packoffset(c0.z);
    float clipGamma : packoffset(c3.w);
#ifdef FINISHED_RESIDUAL_INSPECT
    uint debugView : packoffset(c4.w);
#endif
    uint sceneColourContract : packoffset(c11.z);
    float feedbackDeltaSeconds : packoffset(c12.y);
    uint feedbackHistoryValid : packoffset(c13.y);
    float feedbackStabilitySeconds : packoffset(c14.x);
    float reconstructionStrength : packoffset(c15.x);
    float reconstructionSpatial : packoffset(c15.y);
    float reconstructionResponse : packoffset(c15.z);
};

Texture2D<float4> rawPicture : register(t0);
Texture2D<float4> freshPicture : register(t1);
Texture2D<float4> previousEdit : register(t2);
Texture2D<float4> pictureMotion : register(t3);
Texture2D<float4> pictureDistrust : register(t4);
Texture2D<float4> previousRawPicture : register(t5);
Texture2D<float4> halfPictureMotion : register(t6);
RWTexture2D<float4> correctedPicture : register(u0);
#ifndef FINISHED_RESIDUAL_INSPECT
RWTexture2D<float4> currentEdit : register(u1);
#endif

static const float MinPreviousTrust = 1e-5;
static const float VisibilitySoftLimit = .040;
static const float VisibilityHardLimit = .065;
static const float StationaryHistoryTimeScale = 1.6;
static const float ReprojectedHistoryTimeScale = 2.4;

#ifdef FINISHED_RESIDUAL_INSPECT
static const uint Accepted = 0u;
static const uint NoPrevious = 1u;
static const uint Expired = 2u;
static const uint NoEdit = 3u;
static const uint InvalidInput = 4u;
static const uint InvalidMotion = 5u;
static const uint OutOfBounds = 6u;
static const uint MaskRejected = 7u;
static const uint InvalidPrevious = 8u;
static const uint ColourMismatch = 9u;
static const uint InvalidCorrection = 10u;
static const uint Unchanged = 11u;
#endif

#define InvalidEdit(raw, fresh, edit) (!all(isfinite(raw)) || !all(isfinite(fresh)) || !all(isfinite(edit)) || Peak(abs(edit)) > 65504.0)
#define ValidCorrection(corrected, representable, resolvedEdit) (all(isfinite(corrected)) && representable && Peak(abs(resolvedEdit)) <= 65504.0)

float Peak(float3 value)
{
    return max(value.x, max(value.y, value.z));
}

float ReadFlowTrust(uint2 pixel, float2 motion)
{
    uint width, height, motionWidth, motionHeight;
    pictureDistrust.GetDimensions(width, height);
    halfPictureMotion.GetDimensions(motionWidth, motionHeight);
    if (width * 2u != workWidth || height * 2u != workHeight || width != motionWidth || height != motionHeight) return 0.0;
    const float2 samplePosition = (float2(pixel) + .5) * .5 - .5;
    const int2 base = int2(floor(samplePosition));
    float distrust = 0.0;
    float nearest = 65504.0;
    [unroll] for (int tap = 0; tap < 4; ++tap)
    {
        const int2 samplePixel = clamp(base + int2(tap & 1, tap >> 1), int2(0, 0), int2(width, height) - 1);
        const float sampleValue = pictureDistrust.Load(int3(samplePixel, 0)).r;
        if (!isfinite(sampleValue) || sampleValue < 0.0 || sampleValue >= 1.0) return 0.0;
        const float2 sampleMotion = halfPictureMotion.Load(int3(samplePixel, 0)).xy;
        if (!all(isfinite(sampleMotion))) return 0.0;
        const float2 distance = abs(sampleMotion - motion);
        nearest = min(nearest, max(distance.x, distance.y));
        distrust = max(distrust, sampleValue);
    }
    return (1.0 - distrust) * (1.0 - smoothstep(.5, 1.0, nearest));
}

bool ReadPrevious(float2 coordinate, float3 raw, out float3 edit, out float trust
#ifdef FINISHED_RESIDUAL_INSPECT
                  , out float validTapWeight
#endif
)
{
    edit = 0.0;
    trust = 0.0;
#ifdef FINISHED_RESIDUAL_INSPECT
    validTapWeight = 0.0;
#endif
    const int2 base = int2(floor(coordinate));
    const float2 fraction = frac(coordinate);
    const int2 dominantTap = int2(fraction >= 0.5);
    const float threshold = clamp(clipGamma, .005, .30);
    const float appearanceSoftLimit = min(VisibilitySoftLimit, .55 * threshold);
    const float appearanceHardLimit = min(VisibilityHardLimit, threshold);
    float visibility = 0.0;
    [unroll] for (int tap = 0; tap < 4; ++tap)
    {
        const int2 offset = int2(tap & 1, tap >> 1);
        const float2 weights = lerp(1.0 - fraction, fraction, float2(offset));
        const float weight = weights.x * weights.y;
        if (weight <= 0.0) continue;
        const int2 samplePixel = base + offset;
        const float4 stored = previousEdit.Load(int3(samplePixel, 0));
        if (!all(isfinite(stored)) || stored.a != 1.0 || Peak(abs(stored.rgb)) > 65504.0) continue;
        const float3 previousRaw = previousRawPicture.Load(int3(samplePixel, 0)).rgb;
        if (!all(isfinite(previousRaw))) continue;
#ifdef FINISHED_RESIDUAL_INSPECT
        validTapWeight += weight;
#endif
        float3 error = abs(previousRaw - raw);
        if ((sceneColourContract & 1u) != 0u)
            error /= 1.0 + max(abs(previousRaw), abs(raw));
        const float peakError = Peak(error);
        if (all(offset == dominantTap))
            visibility = 1.0 - smoothstep(appearanceSoftLimit, appearanceHardLimit, peakError);
        const float support = weight * (1.0 - smoothstep(.35 * threshold, threshold, peakError));
        trust += support;
        edit += support * stored.rgb;
    }
    if (trust <= MinPreviousTrust) return false;
    edit /= trust;
    trust *= visibility;
    return trust > MinPreviousTrust && all(isfinite(edit));
}

float3 ResolvePicture(uint2 pixel, float3 raw, float3 fresh, float3 edit
#ifdef FINISHED_RESIDUAL_INSPECT
                      , out uint reason
#endif
)
{
    if (feedbackHistoryValid == 0u || !isfinite(feedbackDeltaSeconds) || feedbackDeltaSeconds <= 0.0 ||
        !isfinite(feedbackStabilitySeconds) || feedbackDeltaSeconds >= feedbackStabilitySeconds ||
        !isfinite(reconstructionStrength) || reconstructionStrength <= 0.0 ||
        !isfinite(clipGamma) || !isfinite(reconstructionResponse) || !isfinite(reconstructionSpatial) ||
        Peak(abs(edit)) <= 1e-5)
    {
#ifdef FINISHED_RESIDUAL_INSPECT
        if (isfinite(feedbackDeltaSeconds) && feedbackDeltaSeconds > 0.0 &&
            isfinite(feedbackStabilitySeconds) && feedbackDeltaSeconds >= feedbackStabilitySeconds)
            reason = Expired;
        else if (feedbackHistoryValid == 0u || !isfinite(feedbackDeltaSeconds) || feedbackDeltaSeconds <= 0.0 ||
            !isfinite(feedbackStabilitySeconds))
            reason = NoPrevious;
        else if (!isfinite(reconstructionStrength) || !isfinite(clipGamma) || !isfinite(reconstructionResponse) ||
            !isfinite(reconstructionSpatial))
            reason = InvalidInput;
        else
            reason = NoEdit;
#endif
        return fresh;
    }
#ifdef FINISHED_RESIDUAL_INSPECT
    reason = InvalidMotion;
#endif
    uint flowWidth, flowHeight;
    pictureMotion.GetDimensions(flowWidth, flowHeight);
    if (flowWidth != workWidth || flowHeight != workHeight) return fresh;
    const float2 motion = pictureMotion.Load(int3(pixel, 0)).xy;
    const float2 coordinate = float2(pixel) + motion;
    if (!all(isfinite(motion)) || any(coordinate < 0.0) ||
        any(coordinate > float2(workWidth - 1u, workHeight - 1u)))
    {
#ifdef FINISHED_RESIDUAL_INSPECT
        reason = all(isfinite(motion)) ? OutOfBounds : InvalidMotion;
#endif
        return fresh;
    }
    const float flowTrust = ReadFlowTrust(pixel, motion);
    float3 history;
    float colourTrust;
#ifdef FINISHED_RESIDUAL_INSPECT
    float validTapWeight = 0.0;
#endif
    if (flowTrust <= 0.0 || !ReadPrevious(coordinate, raw, history, colourTrust
#ifdef FINISHED_RESIDUAL_INSPECT
                                        , validTapWeight
#endif
    ))
    {
#ifdef FINISHED_RESIDUAL_INSPECT
        reason = flowTrust <= 0.0 ? MaskRejected : validTapWeight > MinPreviousTrust ? ColourMismatch : InvalidPrevious;
#endif
        return fresh;
    }
    const float3 difference = history - edit;
    const float magnitude = max(Peak(abs(edit)), Peak(abs(history)));
    const float innovationFloor = 4.0 / 255.0;
    const float envelope = max(innovationFloor, magnitude * lerp(.25, .60, saturate(reconstructionSpatial)));
    const float correspondence = flowTrust * saturate(colourTrust);
    const float response = 1.0 - .75 * saturate(reconstructionResponse) * (1.0 - correspondence) *
        smoothstep(envelope, 4.0 * envelope, Peak(abs(difference)));
    const float timeScale = lerp(StationaryHistoryTimeScale, ReprojectedHistoryTimeScale, smoothstep(.25, 1.25, length(motion)));
    const float timeConstant = max(1e-6, timeScale * feedbackStabilitySeconds * saturate(reconstructionStrength));
    const float weight = exp(-feedbackDeltaSeconds / timeConstant) * correspondence * response;
    const float3 adjustment = weight * difference;
    const bool fp16 = (sceneColourContract & 2u) != 0u;
    const float lowerBound = fp16 ? -65504.0 : 0.0;
    const float upperBound = fp16 ? 65504.0 : 1.0;
    const bool representable = all(adjustment >= lowerBound - fresh) && all(adjustment <= upperBound - fresh) &&
        all(adjustment >= -65504.0 - edit) && all(adjustment <= 65504.0 - edit);
    const float3 corrected = fresh + adjustment;
    const float3 resolvedEdit = corrected - raw;
#ifdef FINISHED_RESIDUAL_INSPECT
    const bool valid = ValidCorrection(corrected, representable, resolvedEdit);
    reason = valid ? Accepted : InvalidCorrection;
    return valid ? corrected : fresh;
#else
    return ValidCorrection(corrected, representable, resolvedEdit) ? corrected : fresh;
#endif
}

#ifndef FINISHED_RESIDUAL_INSPECT
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint2 pixel = id.xy;
    if (pixel.x >= workWidth || pixel.y >= workHeight) return;
    const float4 raw = rawPicture.Load(int3(pixel, 0));
    const float4 fresh = freshPicture.Load(int3(pixel, 0));
    const float3 edit = fresh.rgb - raw.rgb;
    if (InvalidEdit(raw, fresh, edit))
    {
        correctedPicture[pixel] = fresh;
        currentEdit[pixel] = float4(0.0, 0.0, 0.0, -1.0);
        return;
    }
    const float3 corrected = ResolvePicture(pixel, raw.rgb, fresh.rgb, edit);
    correctedPicture[pixel] = float4(corrected, fresh.a);
    currentEdit[pixel] = float4(corrected - raw.rgb, 1.0);
}
#else
float3 StoredColour(float3 colour)
{
    if ((sceneColourContract & 2u) != 0u) return f16tof32(f32tof16(colour));
    const float maxCode = (sceneColourContract & 4u) != 0u ? 1023.0 : 255.0;
    return round(saturate(colour) * maxCode) / maxCode;
}

float3 ReasonColour(uint reason)
{
    switch (reason)
    {
    case NoPrevious:        return float3(.16, .16, .16);
    case Expired:           return float3(.48, .48, .48);
    case NoEdit:            return float3(.0, .06, .24);
    case InvalidInput:      return float3(1.0, .72, .0);
    case InvalidMotion:     return float3(.13, .32, 1.0);
    case OutOfBounds:       return float3(.0, .72, 1.0);
    case MaskRejected:      return float3(1.0, .08, .08);
    case InvalidPrevious:   return float3(.52, .22, .08);
    case ColourMismatch:    return float3(1.0, .08, .78);
    case InvalidCorrection: return float3(1.0, .38, .06);
    case Unchanged:         return float3(1.0, 1.0, 1.0);
    default:                return float3(.1, .86, .23);
    }
}

[numthreads(8, 8, 1)]
void CSInspect(uint3 id : SV_DispatchThreadID)
{
    const uint2 pixel = id.xy;
    if (pixel.x >= workWidth || pixel.y >= workHeight) return;
    const float4 raw = rawPicture.Load(int3(pixel, 0));
    const float4 fresh = freshPicture.Load(int3(pixel, 0));
    const float3 edit = fresh.rgb - raw.rgb;
    uint reason = InvalidInput;
    float contribution = 0.0;
    if (!InvalidEdit(raw, fresh, edit))
    {
        const float3 corrected = ResolvePicture(pixel, raw.rgb, fresh.rgb, edit, reason);
        if (reason == Accepted)
        {
            const float3 storedFresh = StoredColour(fresh.rgb);
            const float3 storedCorrected = StoredColour(corrected);
            float3 change = abs(storedCorrected - storedFresh);
            if ((sceneColourContract & 1u) != 0u)
                change /= 1.0 + max(abs(storedCorrected), abs(storedFresh));
            contribution = Peak(change);
            if (contribution == 0.0) reason = Unchanged;
        }
    }
    float3 visual = 0.0;
    if (debugView == 1u) visual = ReasonColour(reason);
    if (debugView == 6u) visual = saturate(contribution * 16.0);
    if (debugView == 7u) visual = reason == Accepted ? ReasonColour(Accepted) : ReasonColour(NoPrevious);
    correctedPicture[pixel] = float4(visual, 1.0);
}
#endif
