// Vulkan Compute Shader: Prefiltered Specular Environment Cubemap

[[vk::binding(0, 0)]] TextureCube<float4> srcEnv;
[[vk::binding(1, 0)]] SamplerState srcSampler;
[[vk::image_format("rgba16f")]] [[vk::binding(2, 0)]] RWTexture2DArray<float4> dstMip;

struct PushConstants {
    float roughness;
    float sourceMaxLod;
    uint mipSize;
    uint sampleCount;
};
[[vk::push_constant]] PushConstants pc;

static const float PI = 3.14159265359;

float radicalInverseVdC(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float2 hammersley(uint i, uint N) {
    return float2(float(i) / float(N), radicalInverseVdC(i));
}

float3 cubeDir(uint face, float u, float v) {
    if (face == 0u) return normalize(float3( 1.0,   -v,   -u));
    if (face == 1u) return normalize(float3(-1.0,   -v,    u));
    if (face == 2u) return normalize(float3(   u,  1.0,    v));
    if (face == 3u) return normalize(float3(   u, -1.0,   -v));
    if (face == 4u) return normalize(float3(   u,   -v,  1.0));
    return                 normalize(float3(  -u,   -v, -1.0));
}

float3 importanceSampleGGX(float2 xi, float3 N, float roughness) {
    float a = roughness * roughness;
    float phi = 2.0 * PI * xi.x;
    float cosTheta = sqrt((1.0 - xi.y) / max(1.0 + (a * a - 1.0) * xi.y, 1e-6));
    float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
    float3 H = float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
    float3 up = abs(N.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 tangent = normalize(cross(up, N));
    float3 bitangent = cross(N, tangent);
    return normalize(tangent * H.x + bitangent * H.y + N * H.z);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= pc.mipSize || dtid.y >= pc.mipSize || dtid.z >= 6u) return;

    float u = 2.0 * (float(dtid.x) + 0.5) / float(pc.mipSize) - 1.0;
    float v = 2.0 * (float(dtid.y) + 0.5) / float(pc.mipSize) - 1.0;
    float3 N = cubeDir(dtid.z, u, v);
    float3 R = N;
    float3 V = R;

    if (pc.roughness <= 0.001) {
        float3 s = srcEnv.SampleLevel(srcSampler, N, 0.0).rgb;
        s = (any(isnan(s)) || any(isinf(s))) ? float3(0.0, 0.0, 0.0) : clamp(s, 0.0, 10000.0);
        dstMip[dtid] = float4(s, 1.0);
        return;
    }

    float3 prefiltered = float3(0.0, 0.0, 0.0);
    float totalWeight = 0.0;
    uint Nsamples = max(pc.sampleCount, 32u);
    float a = pc.roughness * pc.roughness;
    float a2 = a * a;

    uint srcW = 128u, srcH = 128u, srcLevels = 1u;
    srcEnv.GetDimensions(0, srcW, srcH, srcLevels);
    float srcRes = max(float(srcW), 16.0);
    float saTexel = 4.0 * PI / (6.0 * srcRes * srcRes);

    for (uint i = 0u; i < Nsamples; ++i) {
        float2 xi = hammersley(i, Nsamples);
        float3 H = importanceSampleGGX(xi, N, pc.roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);
        float nDotL = max(dot(N, L), 0.0);
        if (nDotL > 0.0) {
            float nDotH = max(dot(N, H), 0.0);
            float hDotV = max(dot(H, V), 0.0);
            float denom = (nDotH * nDotH * (a2 - 1.0) + 1.0);
            float D = a2 / max(PI * denom * denom, 1e-6);
            float pdf = max((D * nDotH / max(4.0 * hDotV, 1e-5)), 1e-5);
            float saSample = 1.0 / max(float(Nsamples) * pdf, 1e-5);
            float mipLevel = clamp(0.5 * log2(saSample / max(saTexel, 1e-6)) + 1.0, 0.0, pc.sourceMaxLod);
            float3 s = srcEnv.SampleLevel(srcSampler, L, mipLevel).rgb;
            if (!any(isnan(s)) && !any(isinf(s))) {
                prefiltered += clamp(s, 0.0, 10000.0) * nDotL;
                totalWeight += nDotL;
            }
        }
    }

    float3 fallback = srcEnv.SampleLevel(srcSampler, N, pc.sourceMaxLod).rgb;
    fallback = (any(isnan(fallback)) || any(isinf(fallback))) ? float3(0.0, 0.0, 0.0) : clamp(fallback, 0.0, 10000.0);
    prefiltered = totalWeight > 0.0 ? clamp(prefiltered / totalWeight, 0.0, 10000.0) : fallback;
    dstMip[dtid] = float4(prefiltered, 1.0);
}
