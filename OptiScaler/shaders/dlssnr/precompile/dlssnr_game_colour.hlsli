// The Colour encoding override, at the edges where the game's own frame is read (encode, meters) and written back
// (resolve). Everything between works in the two domains the pass always had -- tone-mapped sRGB (passthrough) and
// linear light -- so a gamma 2.2 frame is re-encoded as sRGB of the same light, and a PQ frame is decoded to linear
// BT.709 light, and both are turned back on the way out. gInputEncoding 0 (and 1, 2) converts nothing.
//
// The sRGB curve here is not clipped at 1: a tone-mapped frame in a float buffer can carry values above white, and
// they must come back as they went in. It selects per channel rather than blending, so +inf stays +inf. PQ is read
// exactly as Finished Picture reads it (dlssnr_pq.hlsli: ST 2084, BT.2020 -> BT.709), then put on the pass's scale
// with the ITU-R BT.2408 reference white (203 nits) at 1.0. Colours outside BT.709 are clipped by the pass, as they
// are on Finished Picture.
#include "dlssnr_pq.hlsli"

static const uint kInputGamma22 = 3u;
static const uint kInputPq = 4u;
static const float kScrgbPerReferenceWhite = 203.0 / 80.0; // scRGB units (80 nits) in one reference white

// Per channel with a scalar ?: -- fxc has no select() and dxc (HLSL 2021) refuses a vector ?:.
float SrgbEncodeUnclipped1(float v)
{
    v = max(v, 0.0);
    return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
}

float SrgbDecodeUnclipped1(float v)
{
    v = max(v, 0.0);
    return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
}

float3 SrgbEncodeUnclipped(float3 v)
{
    return float3(SrgbEncodeUnclipped1(v.r), SrgbEncodeUnclipped1(v.g), SrgbEncodeUnclipped1(v.b));
}

float3 SrgbDecodeUnclipped(float3 v)
{
    return float3(SrgbDecodeUnclipped1(v.r), SrgbDecodeUnclipped1(v.g), SrgbDecodeUnclipped1(v.b));
}

// ST 2084 signal (BT.2020) -> linear BT.709 light, 1.0 = the reference white.
float3 PqToReferenceLinear(float3 e)
{
    return mul(kBt2020To709, DecodePQ(e)) / kScrgbPerReferenceWhite;
}

float3 ReferenceLinearToPq(float3 l)
{
    return EncodePQ(mul(kBt709To2020, l * kScrgbPerReferenceWhite));
}

float3 DecodeGameColour(float3 c)
{
    if (gInputEncoding == kInputGamma22)
        return SrgbEncodeUnclipped(pow(max(c, 0.0), 2.2));
    if (gInputEncoding == kInputPq)
        return PqToReferenceLinear(c);
    return c;
}

float3 EncodeGameColour(float3 c)
{
    if (gInputEncoding == kInputGamma22)
        return pow(SrgbDecodeUnclipped(c), 1.0 / 2.2);
    if (gInputEncoding == kInputPq)
        return ReferenceLinearToPq(c);
    return c;
}

