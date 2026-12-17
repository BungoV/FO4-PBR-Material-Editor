// Vulkan Compute Shader: physical glare (Fraunhofer/Airy PSF as a sum of Gaussians)
//
// Runs on the HDR scene (exposed linear light) before tone mapping:
//   mode 0  downsample: 2x2 box of uSrc0 -> uDst (pyramid level k from level k-1)
//   mode 1  blur H:     Gaussian of uSrc0 along x, sigma in this level's pixels
//   mode 2  blur V + accumulate: weight * Gaussian_y(uSrc0) + bilinear(uSrc1) if hasCoarser
//   mode 3  composite:  curve(scene * keep + glare) -> display, uSrc0 = scene, uSrc1 = glare sum
// Weights and sigmas come from src/glareweights.h (energy-conserving: keep + sum(weight) = 1).

#include "tonemap_ops.hlsli"

[[vk::push_constant]] struct GlarePush {
    uint2 outSize;
    uint2 srcSize;
    uint mode;
    float sigma;
    int tonemapOp;
    uint hasCoarser;
    float4 weight;
    float4 keep;
} pc;

[[vk::binding(0, 0)]] Texture2D<float4> uSrc0;
[[vk::binding(1, 0)]] Texture2D<float4> uSrc1;
[[vk::binding(2, 0)]] SamplerState uLinearClamp;
[[vk::image_format("unknown")]] [[vk::binding(3, 0)]] RWTexture2D<float4> uDst;

static const int kMaxRadius = 8;

float3 sanitize(float3 c) {
    c = max(c, 0.0);
    c = min(c, 60000.0);
    return float3(isnan(c.r) ? 0.0 : c.r, isnan(c.g) ? 0.0 : c.g, isnan(c.b) ? 0.0 : c.b);
}

float3 blur1D(int2 p, int2 axis) {
    const float s = max(pc.sigma, 0.05);
    const int radius = min(int(ceil(3.0 * s)), kMaxRadius);
    const int2 last = int2(pc.srcSize) - 1;
    float3 sum = 0.0;
    float wsum = 0.0;
    [loop] for (int i = -radius; i <= radius; ++i) {
        const float w = exp(-float(i * i) / (2.0 * s * s));
        sum += w * uSrc0.Load(int3(clamp(p + axis * i, int2(0, 0), last), 0)).rgb;
        wsum += w;
    }
    return sum / wsum;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.outSize.x || id.y >= pc.outSize.y) return;
    const float2 uv = (float2(id.xy) + 0.5) / float2(pc.outSize);
    const int2 p = int2(id.xy);

    if (pc.mode == 0u) {
        uDst[id.xy] = float4(sanitize(uSrc0.SampleLevel(uLinearClamp, uv, 0.0).rgb), 1.0);
    } else if (pc.mode == 1u) {
        uDst[id.xy] = float4(blur1D(p, int2(1, 0)), 1.0);
    } else if (pc.mode == 2u) {
        float3 c = pc.weight.rgb * blur1D(p, int2(0, 1));
        if (pc.hasCoarser != 0u)
            c += uSrc1.SampleLevel(uLinearClamp, uv, 0.0).rgb;
        uDst[id.xy] = float4(c, 1.0);
    } else {
        const float4 scene = uSrc0.Load(int3(p, 0));
        const float3 glare = uSrc1.SampleLevel(uLinearClamp, uv, 0.0).rgb;
        // Scene may hold negative components (AgX inverse of saturated display colours): keep them.
        const float3 s = clamp(scene.rgb, -60000.0, 60000.0);
        const float3 sceneSafe = float3(isnan(s.r) ? 0.0 : s.r, isnan(s.g) ? 0.0 : s.g, isnan(s.b) ? 0.0 : s.b);
        const float3 lin = sceneSafe * pc.keep.rgb + glare;
        uDst[id.xy] = float4(tmCurve(lin, pc.tonemapOp), scene.a);
    }
}
