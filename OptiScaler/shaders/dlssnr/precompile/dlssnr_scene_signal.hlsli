#ifndef DLSSNR_SCENE_SIGNAL_INCLUDED
#define DLSSNR_SCENE_SIGNAL_INCLUDED

float NrSceneLuma(float3 colour) { return dot(colour, float3(0.2126, 0.7152, 0.0722)); }
float3 NrSourceGuide(float3 colour) { return colour / (1.0 + abs(colour)); }
float NrGuideDistance(float3 current, float3 previous)
{
    const float3 error = abs(current - previous);
    return max(error.r, max(error.g, error.b));
}
float NrDepthDistance(float current, float previous)
{
    return abs(current - previous) / max(max(current, previous), 1e-7);
}
float NrSceneColourLimit(float setting) { return clamp(setting, 0.008, 2.0); }
float NrSceneDepthLimit(float setting) { return clamp(setting, 1e-5, 1.60); }
float NrSceneMotionLimit(float setting) { return clamp(setting, 0.05, 256.0); }

bool NrPriorDepthPlane(Texture2D<float4> prior, int2 base, float2 phase, int2 size, float expected, float strict)
{
    if (any(base < 1) || any(base + 1 >= size) || !(expected > 0.0)) return false;
    const float origin = prior.Load(int3(base, 0)).a;
    const float right = prior.Load(int3(base + int2(1,0), 0)).a;
    const float down = prior.Load(int3(base + int2(0,1), 0)).a;
    const float diagonal = prior.Load(int3(base + 1, 0)).a;
    const float left = prior.Load(int3(base - int2(1,0), 0)).a;
    const float up = prior.Load(int3(base - int2(0,1), 0)).a;
    const float4 corners = float4(origin, right, down, diagonal);
    if (!all(corners > 0.0) || !all(corners <= 1.0) || !(left > 0.0 && left <= 1.0 && up > 0.0 && up <= 1.0)) return false;
    const float2 slope = float2(right, down) - origin;
    const float epsilon = expected * min(strict * 0.25, 0.004);
    // An isolated depth step can interpolate to the expected Z too. Require
    // the same slope beyond the footprint on each axis before interpolating.
    return abs(origin + dot(slope, phase) - expected) <= epsilon &&
        abs(diagonal - (right + down - origin)) <= epsilon &&
        all(abs(origin - float2(left, up) - slope) <= epsilon);
}

float NrSceneMotionError(float2 current, float2 previous, float3 common, out bool explained)
{
    const float2 change = current - previous;
    const float original = length(change);
    const float local = length(change - common.xy);
    explained = common.z > 0.0 && local < original && local < 1.25 + 0.10 * length(common.xy);
    return explained ? local : original;
}
// For translation along the view axis, previous screen radius and canonical
// inverse depth both scale by Z_current / Z_previous. Measure the scale in
// the motion field independently of the two depths being compared. Tangential
// projection cancels the radial derivative on a sloping surface.
float NrTurnDepthScale(float2 radius, float2 motion, float2 longitudinal, float2 transverse, float neighbourScale)
{
    const float scale = 1.0 + transverse.y;
    if (abs(transverse.y) < 0.01 || abs(transverse.y) > 0.35 ||
        abs(transverse.x) > 0.004 || abs(motion.x) < 1.0 ||
        abs(motion.y - transverse.y * radius.y) > 0.16 + 0.002 * abs(radius.y)) return 1.0;
    if (abs(1.0 + longitudinal.x - scale * neighbourScale) > 0.008 + 0.08 * abs(transverse.y)) return 1.0;
    return scale;
}

float NrCross2(float2 a, float2 b) { return a.x * b.y - a.y * b.x; }

// A 10-bit signed-square velocity has discrete steps even when transported
// through an FP16 texture. Recognize the decoded samples before using their
// quantization error in a correspondence test. Other sources keep the local fit.
bool NrSignedSquareMotion(float2 uv)
{
    const float2 code = round(1023.0 * (0.498039 - 0.5 * sign(uv) * sqrt(abs(uv))));
    if (any(code < 0.0) || any(code > 1023.0)) return false;
    const float2 d = code / 1023.0 - 0.498039;
    return all(abs(-sign(d) * 4.0 * d*d - uv) <= 6e-8 + abs(uv) * 0.00050);
}

// Recover a local homography from current-to-previous correspondences. Fit
// independent horizontal/vertical offsets and verify a fifth point inside
// the patch. All coordinates are pixels on the actual motion grid.
float NrProjectiveDepthScale(Texture2D<float4> vectors, int2 q, int2 p, int2 extent,
                             float2 motion, float2 mvScale, bool packed)
{
    const int2 span = packed ? extent / 2 : clamp(extent / 12, 4, 96);
    const int2 h = int2(p.x < extent.x / 2 ? span.x : -span.x, p.y < extent.y / 2 ? span.y : -span.y);
    if (any(p + h < 0) || any(p + h >= extent)) return 1.0;
    const float2 u = float2(h.x, 0) + vectors.Load(int3(q + int2(h.x, 0), 0)).xy * mvScale - motion;
    const float2 v = float2(0, h.y) + vectors.Load(int3(q + int2(0, h.y), 0)).xy * mvScale - motion;
    const float2 w = float2(h) + vectors.Load(int3(q + h, 0)).xy * mvScale - motion;
    const float det = NrCross2(w-u, w-v);
    if (abs(det) < 0.4 * abs(float(h.x*h.y))) return 1.0;
    const float2 g = float2(NrCross2(u+v-w, w-v), NrCross2(w-u, u+v-w)) / (det * float2(h));
    const float2 jx = u * (1.0/h.x + g.x), jy = v * (1.0/h.y + g.y);
    const int2 t = h / 2;
    const float2 observed = float2(t) + vectors.Load(int3(q+t,0)).xy * mvScale - motion;
    const float2 predicted = (jx*t.x + jy*t.y) / (1.0 + dot(g,float2(t)));
    // The derivative of 4*d^2 over half an input code gives the
    // per-component error of each decoded correspondence in guide pixels.
    const float2 quantum = packed ? 2.0 * sqrt(abs(motion * mvScale)) / 1023.0 : 0.0;
    const float agreement = 0.12 + 0.001 * length(motion) + 2.0 * length(quantum);
    if (!(length(observed-predicted) <= agreement)) return 1.0;
    if (packed)
    {
        // Verify a nearby pixel as well. The long baseline may cross an
        // independently moving silhouette even when its distant taps agree.
        const int2 nearOffset = h / 12;
        const float2 nearObserved = float2(nearOffset) + vectors.Load(int3(q+nearOffset,0)).xy * mvScale - motion;
        const float2 nearPredicted = (jx*nearOffset.x + jy*nearOffset.y) / (1.0 + dot(g,float2(nearOffset)));
        if (!(length(nearObserved-nearPredicted) <= agreement)) return 1.0;
    }

    // Translation across a planar surface has J = s I + motion * k^T and
    // denominator gradient g = (1-s)/s * k, also for an off-centre epipole.
    const float m2 = dot(motion,motion);
    if (m2 < 0.25) return 1.0;
    const float2 n = float2(-motion.y,motion.x) * rsqrt(m2);
    const float s = dot(n,float2(dot(n,jx),dot(n,jy)));
    if (s > 0.65 && s < 1.35 && abs(s-1.0) >= 0.01)
    {
        const float2 x = jx-float2(s,0), y = jy-float2(0,s);
        const float2 k = float2(dot(x,motion),dot(y,motion))/m2;
        if (length(float2(dot(x,n),dot(y,n))) < 0.003 &&
            length((g - (1.0-s)/s*k) * h) < 0.003) return s;
    }

    // For a pinhole rotation H = s K R K^-1, hence det J = s^3. Verify
    // the inferred focal length and the orthonormal camera axes before using
    // the ratio. Dilation alone also occurs on moving objects and zooms.
    const float jacobian = NrCross2(jx,jy);
    if (!(jacobian > 0.275 && jacobian < 2.46)) return 1.0;
    const float turn = pow(jacobian, 1.0/3.0), s2 = turn*turn;
    if (abs(turn-1.0) < 0.01) return 1.0;
    const float2 r = float2(p) + 0.5 - 0.5 * float2(extent), rOld = r+motion;
    const float f2 = (dot(rOld,rOld) - s2*dot(r,r))/(s2-1.0);
    const float side = max(extent.x, extent.y);
    if (!(f2 > 0.04*side*side && f2 < 16.0*side*side)) return 1.0;
    const float f = sqrt(f2);
    const float3 ax = float3(jx+rOld*g.x, f*g.x), ay = float3(jy+rOld*g.y, f*g.y);
    const float3 az = float3((rOld-ax.xy*r.x-ay.xy*r.y)/f, 1.0-dot(r,g));
    const float3 norms = float3(dot(ax,ax),dot(ay,ay),dot(az,az));
    const float3 crossTerms = float3(dot(ax,ay),dot(ax,az),dot(ay,az));
    return all(abs(norms-s2) < 0.012*s2) && all(abs(crossTerms) < 0.008*s2) ? turn : 1.0;
}

float NrAxialDepthScale(Texture2D<float4> vectors, uint2 base, uint2 extent,
                        float2 sampleUv, float2 mvScale)
{
    if (any(extent < 5u) || any(sampleUv < 0.0) || any(sampleUv >= 1.0)) return 1.0;
    const int2 p = int2(sampleUv * extent);
    const int2 step = int2(p.x + 4 < int(extent.x) ? 4 : -4,
                           p.y + 4 < int(extent.y) ? 4 : -4);
    if (any(p + step < 0)) return 1.0;
    const int2 q = int2(base) + p;
    const float2 rawMotion = vectors.Load(int3(q, 0)).xy;
    const float2 m = rawMotion * mvScale;
    const float2 dx = (vectors.Load(int3(q + int2(step.x, 0), 0)).xy * mvScale - m) / step.x;
    const float2 dy = (vectors.Load(int3(q + int2(0, step.y), 0)).xy * mvScale - m) / step.y;
    if (any((asuint(float4(dx, dy)) & 0x7f800000u) == 0x7f800000u)) return 1.0;
    const float2 radius = float2(p) + 0.5 - 0.5 * float2(extent);
    const float distance = length(radius);
    const float2 tangent = distance > 0.01 ? float2(-radius.y, radius.x) / distance : float2(1, 0);
    const float2 gradient = float2(dot(tangent, dx), dot(tangent, dy));
    const float dilation = dot(gradient, tangent);
    const float tolerance = 0.003 + 0.12 * abs(dilation);
    if (abs(dilation) < 0.01 || abs(dilation) > 0.35 ||
        length(gradient - dilation * tangent) > tolerance ||
        length(m - dilation * radius) > 0.16 + tolerance * distance ||
        (distance < 2.0 && abs(dx.x - dy.y) > tolerance))
    {
        const float2 diagonal = vectors.Load(int3(q + step, 0)).xy * mvScale;
        if (any((asuint(diagonal) & 0x7f800000u) == 0x7f800000u)) return 1.0;
        const float yaw = NrTurnDepthScale(radius, m, dx, dy, 1.0 + (diagonal.y - (m.y + dx.y * step.x)) / step.y);
        if (yaw != 1.0) return yaw;
        const float pitch = NrTurnDepthScale(radius.yx, m.yx, dy.yx, dx.yx, 1.0 + (diagonal.x - (m.x + dy.x * step.y)) / step.x);
        if (pitch != 1.0) return pitch;
        const bool packed = all(extent >= 256u) && length(m) > 1.5 &&
            NrSignedSquareMotion(rawMotion);
        if (packed)
        {
            const float wide = NrProjectiveDepthScale(vectors, q, p, int2(extent), m, mvScale, true);
            if (wide != 1.0) return wide;
        }
        if (max(length(dx), length(dy)) < 0.005) return 1.0;
        return NrProjectiveDepthScale(vectors, q, p, int2(extent), m, mvScale, false);
    }
    return 1.0 + dilation;
}

float NrFittedScale(Texture2D<float4> fit,float norm,float2 sampleUv,uint2 extent,uint2 picture,float2 motionUv,float depth)
{
    if (!(norm>0 && depth>1e-5 && depth<=1 && all(sampleUv>=0) && all(sampleUv<1))) return 1.0;
    const float2 aspect=float2(1.0,float(picture.y)/picture.x);
    const float4 sample=float4(((floor(sampleUv*extent)+.5)/extent-.5)*aspect,1,depth*12.5);
    const float divisor=dot(fit.Load(int3(2,0,0)),sample);
    const float scale=norm/divisor;
    if (!(scale>.65 && scale<1.35)) return 1.0;
    const float2 mapped=float2(dot(fit.Load(int3(0,0,0)),sample),dot(fit.Load(int3(1,0,0)),sample))/divisor;
    return length(mapped-sample.xy-motionUv*aspect)<=min(3.0/picture.x,.001172) ? scale : 1.0;
}

float NrTranslationProbe(Texture2D<float4> vectors,uint2 base,float2 mvScale,Texture2D<float4> depth,
                         uint2 depthBase,bool inverted,float centreDepth,int2 pixel,float2 motion,int2 stride)
{
    float2 baselines[3], differences[3];
    float bounds[3];
    float numerator=0, denominator=0;
    [unroll] for (uint tap=0; tap<3; ++tap)
    {
        const int2 offset = int2(tap==1 ? 0 : stride.x, tap==0 ? 0 : stride.y);
        const float sampleZ = depth.Load(int3(int2(depthBase)+pixel+offset,0)).r;
        const float z = inverted ? sampleZ : 1.0-sampleZ;
        if (!(z>1e-6 && z<=1)) return 1.0;
        const float ratio=centreDepth/z;
        if (!(ratio>=0.5 && ratio<=2.0)) return 1.0;
        const float2 other=vectors.Load(int3(int2(base)+pixel+offset,0)).xy*mvScale;
        baselines[tap]=float2(offset)+other-motion;
        differences[tap]=motion-other*ratio;
        bounds[tap]=0.12+2.0/1023.0*(length(sqrt(abs(motion*mvScale)))+ratio*length(sqrt(abs(other*mvScale))));
        numerator+=dot(baselines[tap],differences[tap]);
        denominator+=dot(baselines[tap],baselines[tap]);
    }
    // Translation predicts motion/z = Txy - Tz * previousPixel. Fit Tz
    // from the current guides only; old depth remains an independent veto.
    const float travel=numerator/max(denominator,1.0);
    const float scale=1.0/(1.0+travel);
    if (!(scale>0.65 && scale<1.35 && abs(travel)>0.01)) return 1.0;
    [unroll] for (uint check=0; check<3; ++check)
        if (!(length(differences[check]-travel*baselines[check])<=bounds[check])) return 1.0;
    return scale;
}

float NrSurfaceDepthScale(Texture2D<float4> vectors, uint2 base, uint2 extent, float2 uv, float2 mvScale,
                          Texture2D<float4> depth, uint2 depthBase, bool aligned, bool inverted, float centreDepth)
{
    const float prior = NrAxialDepthScale(vectors, base, extent, uv, mvScale);
    if (prior != 1.0 || !aligned || any(extent < 256u) || !(centreDepth > 1e-6) ||
        any(uv < 0.0) || any(uv >= 1.0)) return prior;
    const int2 pixel = int2(uv * extent);
    const float2 motion = vectors.Load(int3(int2(base)+pixel,0)).xy * mvScale;
    if (length(motion) < 2.0) return 1.0;
    const int2 stride = int2(extent/16u) * int2(pixel.x < int(extent.x/2u) ? 1 : -1,
                                                  pixel.y < int(extent.y/2u) ? 1 : -1);
    const float scale=NrTranslationProbe(vectors,base,mvScale,depth,depthBase,inverted,centreDepth,pixel,motion,stride);
    if(scale!=1.0 || pixel.x-stride.x<0 || pixel.x-stride.x>=int(extent.x)) return scale;
    return NrTranslationProbe(vectors,base,mvScale,depth,depthBase,inverted,centreDepth,pixel,motion,int2(-stride.x,stride.y));
}

// Preserve the shared acceleration flag and compact reject reason in their
// existing texel. Zero and one are the original no-dilation encodings.
float NrPackMotionSupport(float acceleration, float scale)
{
    return scale == 1.0 ? acceleration : (acceleration > 0.0 ? 2.0 + scale : -scale);
}
float NrMotionDepthScale(float support)
{
    return support < 0.0 ? -support : support > 2.0 ? support - 2.0 : 1.0;
}
float NrSceneEdit(float fresh, float raw)
{
    return log2(max(fresh, 1.0 / 1024.0) / max(raw, 1.0 / 1024.0));
}
uint NrPackDepthSpan(float span)
{
    return uint(min(31.0, span < 0.125 ? floor(max(0.0, span) * 128.0) : 16.0 + floor((span - 0.125) * 48.0)));
}
float NrUnpackDepthSpan(uint span)
{
    return span < 16u ? span / 128.0 : 0.125 + (span - 16u) / 48.0;
}
float NrPackLightFootprint(float2 span, bool moving)
{
    const float packed = float(1u + NrPackDepthSpan(span.x) + 32u * NrPackDepthSpan(span.y));
    return moving ? -packed : packed;
}
float2 NrLightFootprint(float packed)
{
    if(abs(packed)>1024.0) return 0.0;
    const uint bits = uint(max(0.0, abs(packed) - 1.0));
    return float2(NrUnpackDepthSpan(bits & 31u), NrUnpackDepthSpan(bits >> 5u));
}

static const uint NrInvalidSceneMotion = 15u;
static const uint NrSceneVisibilityVeto = 16u;

#endif
