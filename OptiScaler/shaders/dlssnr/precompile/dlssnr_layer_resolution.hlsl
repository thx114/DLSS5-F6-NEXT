#include "dlssnr_params.hlsli"
#ifdef VK_MODE
#define BIND(slot) [[vk::binding(slot, 0)]]
#else
#define BIND(slot)
#endif
BIND(1) Texture2D<float4> source : register(t0);
BIND(2) Texture2D<float4> modelInput : register(t1);
BIND(3) Texture2D<float4> original : register(t2);
#ifdef VK_MODE
[[vk::image_format("rgba16f")]]
#endif
BIND(5) RWTexture2D<float4> target : register(u0);
BIND(7) SamplerState linearClamp : register(s0);

float4 Filter(Texture2D<float4> image, float2 uv, float2 sourceSize, float2 targetSize)
{
    if (all(sourceSize <= 2 * targetSize)) return image.SampleLevel(linearClamp, uv, 0);
    if (any(sourceSize > 4 * targetSize))
    {
        float4 sum = 0;
        [unroll] for (int row = 0; row < 4; ++row)
            [unroll] for (int column = 0; column < 4; ++column)
                sum += image.SampleLevel(linearClamp, uv + ((float2(column, row) + .5) / 4 - .5) / targetSize, 0);
        return sum / 16;
    }
    float2 step = (.25 / targetSize) * float2(sourceSize > targetSize);
    return .25 * (image.SampleLevel(linearClamp, uv + step, 0) + image.SampleLevel(linearClamp, uv - step, 0) +
                  image.SampleLevel(linearClamp, uv + float2(step.x, -step.y), 0) +
                  image.SampleLevel(linearClamp, uv + float2(-step.x, step.y), 0));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 pixel : SV_DispatchThreadID)
{
    if (pixel.x >= gWidth || pixel.y >= gHeight) return;
    uint width, height;
    source.GetDimensions(width, height);
    float2 size = float2(gWidth, gHeight), uv = (pixel.xy + .5) / size;
    float4 answer = Filter(source, uv, float2(width, height), size);
    if (gMode == 23)
    {
        float4 base = original.Load(int3(pixel.xy, 0));
        float3 delta = answer.rgb - Filter(modelInput, uv, float2(width, height), size).rgb;
        answer = float4(base.rgb + delta, base.a);
    }
    target[pixel.xy] = answer;
}
