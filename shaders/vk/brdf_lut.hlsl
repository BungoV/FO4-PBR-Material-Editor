// Vulkan Compute Shader: GGX + Multi-Scatter BRDF Integration LUT (256x256 RGBA16F)

[[vk::image_format("rgba16f")]] [[vk::binding(0, 0)]] RWTexture2D<float4> outLut;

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

float3 importanceSampleGGX(float2 xi, float roughness) {
    float a = roughness * roughness;
    float phi = 2.0 * PI * xi.x;
    float cosTheta = sqrt((1.0 - xi.y) / max(1.0 + (a * a - 1.0) * xi.y, 1e-6));
    float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
    return float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
}

float g1SchlickIbl(float nDotX, float k) {
    return nDotX / max(nDotX * (1.0 - k) + k, 1e-6);
}

float geometrySmithIbl(float nDotV, float nDotL, float roughness) {
    float a = roughness;
    float k = (a * a) * 0.5;
    return g1SchlickIbl(nDotV, k) * g1SchlickIbl(nDotL, k);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID) {
    uint width, height;
    outLut.GetDimensions(width, height);
    if (dtid.x >= width || dtid.y >= height) return;

    float nDotV = max((float(dtid.x) + 0.5) / float(width), 0.001);
    float roughness = max((float(dtid.y) + 0.5) / float(height), 0.001);

    float3 V = float3(sqrt(max(1.0 - nDotV * nDotV, 0.0)), 0.0, nDotV);
    float A = 0.0;
    float B = 0.0;
    const uint SAMPLE_COUNT = 256u;

    for (uint i = 0u; i < SAMPLE_COUNT; ++i) {
        float2 xi = hammersley(i, SAMPLE_COUNT);
        float3 H = importanceSampleGGX(xi, roughness);
        float3 L = normalize(2.0 * dot(V, H) * H - V);

        float nDotL = max(L.z, 0.0);
        float nDotH = max(H.z, 0.0);
        float vDotH = max(dot(V, H), 0.0);

        if (nDotL > 0.0) {
            float G = geometrySmithIbl(nDotV, nDotL, roughness);
            float G_Vis = (G * vDotH) / max(nDotH * nDotV, 1e-5);
            float Fc = pow(1.0 - vDotH, 5.0);
            A += (1.0 - Fc) * G_Vis;
            B += Fc * G_Vis;
        }
    }

    A /= float(SAMPLE_COUNT);
    B /= float(SAMPLE_COUNT);
    outLut[dtid.xy] = float4(A, B, 0.0, 1.0);
}
