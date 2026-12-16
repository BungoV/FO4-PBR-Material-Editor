// Vulkan Compute Shader: G-Buffer Guided A-Trous Wavelet Path-Trace Denoiser
// Works on every GPU (NVIDIA / AMD / Intel) with albedo demodulation + normal/depth edge-stopping.

[[vk::push_constant]] struct AtrousPush {
    uint width;
    uint height;
    uint mode;        // 0 = firefly reject + albedo demodulate, 1 = A-Trous wavelet step, 2 = remodulate + tonemap
    int  stepSize;    // 1, 2, 4 for A-Trous passes
    float blend;      // 0..1 denoise strength (fades down at high spp)
    float exposure;
    int   tonemapOp;
    float sigmaL;     // luminance edge-stopping scale
} pc;

[[vk::binding(0, 0)]] Texture2D<float4> uBeautyIn;
[[vk::binding(1, 0)]] Texture2D<float4> uAlbedoTex;
[[vk::binding(2, 0)]] Texture2D<float4> uNormalDepthTex;
[[vk::binding(3, 0)]] Texture2D<float4> uRawAccumTex;
[[vk::binding(4, 0)]] RWTexture2D<float4> uDstImg;

#include "tonemap_ops.hlsli"

float luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

int2 clampCoord(int2 p) {
    return int2(clamp(p.x, 0, int(pc.width) - 1), clamp(p.y, 0, int(pc.height) - 1));
}

static const float kKernel1D[3] = { 1.0, 2.0 / 3.0, 1.0 / 6.0 };

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.width || id.y >= pc.height) return;
    int2 p = int2(id.xy);

    float4 alb = uAlbedoTex.Load(int3(p, 0));
    float4 nrm = uNormalDepthTex.Load(int3(p, 0));
    bool isSurface = (alb.a > 0.5);

    if (pc.mode == 0u) {
        // Pass 0: 3x3 neighborhood firefly rejection + albedo demodulation into linear irradiance
        float3 c = uBeautyIn.Load(int3(p, 0)).rgb;
        if (!isSurface) {
            uDstImg[p] = float4(c, 0.0);
            return;
        }
        float3 safeAlb = max(alb.rgb, float3(0.03, 0.03, 0.03));
        float3 cDemod = c / safeAlb;

        float3 nMin = float3(1e9, 1e9, 1e9);
        float3 nSum = float3(0.0, 0.0, 0.0);
        float3 max1 = float3(0.0, 0.0, 0.0);
        float3 max2 = float3(0.0, 0.0, 0.0);
        float max1L = -1.0;
        float max2L = -1.0;
        float valid = 0.0;
        [unroll]
        for (int dy = -1; dy <= 1; ++dy) {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int2 q = clampCoord(p + int2(dx, dy));
                float4 qAlb = uAlbedoTex.Load(int3(q, 0));
                if (qAlb.a <= 0.5) continue;
                float3 qDemod = uBeautyIn.Load(int3(q, 0)).rgb / max(qAlb.rgb, float3(0.03, 0.03, 0.03));
                float qL = luminance(qDemod);
                nMin = min(nMin, qDemod);
                nSum += qDemod;
                if (qL > max1L) {
                    max2L = max1L; max2 = max1;
                    max1L = qL;    max1 = qDemod;
                } else if (qL > max2L) {
                    max2L = qL;    max2 = qDemod;
                }
                valid += 1.0;
            }
        }
        if (valid >= 4.0) {
            // Trimmed neighborhood average (drops top 2 outliers so even adjacent firefly pairs are caught)
            float3 trimAvg = (nSum - max1 - max2) / max(valid - 2.0, 1.0);
            float trimL = luminance(trimAvg);
            float cL = luminance(cDemod);
            float capL = max(trimL * 1.85, 0.18) + 0.10;
            if (cL > capL) {
                cDemod *= (capL / max(cL, 1e-5));
            }
        }
        uDstImg[p] = float4(cDemod, 1.0);
        return;
    }

    if (pc.mode == 1u) {
        // Pass 1..N: 5x5 A-Trous edge-stopping wavelet filter in demodulated irradiance space
        float4 center = uBeautyIn.Load(int3(p, 0));
        if (!isSurface) {
            uDstImg[p] = center;
            return;
        }
        float3 cIrr = center.rgb;
        float cLum = luminance(cIrr);
        float3 cN = nrm.xyz;
        float cZ = nrm.w;
        float3 cA = alb.rgb;

        float3 sum = cIrr;
        float wSum = 1.0;
        float sigmaL = max(pc.sigmaL * (0.35 + cLum * 0.65), 0.08);
        int step = max(pc.stepSize, 1);

        [unroll]
        for (int dy = -2; dy <= 2; ++dy) {
            [unroll]
            for (int dx = -2; dx <= 2; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int2 q = clampCoord(p + int2(dx, dy) * step);
                float4 qAlb = uAlbedoTex.Load(int3(q, 0));
                if (qAlb.a <= 0.5) continue;
                float4 qNrm = uNormalDepthTex.Load(int3(q, 0));
                float3 qIrr = uBeautyIn.Load(int3(q, 0)).rgb;

                float kW = kKernel1D[abs(dx)] * kKernel1D[abs(dy)];
                float nDot = max(dot(cN, qNrm.xyz), 0.0);
                float wN = pow(nDot, 32.0);
                float zDiff = abs(cZ - qNrm.w) / max(0.05 * cZ * float(step), 0.015);
                float wZ = exp(-zDiff * zDiff);
                float3 aDiff = cA - qAlb.rgb;
                float wA = exp(-dot(aDiff, aDiff) * 14.0);
                float lDiff = abs(cLum - luminance(qIrr)) / sigmaL;
                float wL = exp(-lDiff);

                float w = kW * wN * wZ * wA * wL;
                sum += qIrr * w;
                wSum += w;
            }
        }
        uDstImg[p] = float4(sum / max(wSum, 1e-5), 1.0);
        return;
    }

    if (pc.mode == 3u) {
        // Direct HDR tonemap (used after external AI denoisers such as NVIDIA OptiX)
        float4 rawAccum = uRawAccumTex.Load(int3(p, 0));
        if (rawAccum.a < 0.01) {
            uDstImg[p] = float4(rawAccum.rgb, 1.0);
            return;
        }
        float3 hdr = uBeautyIn.Load(int3(p, 0)).rgb;
        uDstImg[p] = float4(tonemap(hdr, pc.exposure, pc.tonemapOp), 1.0);
        return;
    }

    // Pass 2: Remodulate albedo, blend with raw accumulated HDR, and tonemap to RGBA8 output
    float4 rawAccum = uRawAccumTex.Load(int3(p, 0));
    if (rawAccum.a < 0.01) {
        uDstImg[p] = float4(rawAccum.rgb, 1.0);
        return;
    }
    float3 rawHdr = rawAccum.rgb;
    float3 finalHdr = rawHdr;
    if (isSurface) {
        float3 safeAlb = max(alb.rgb, float3(0.03, 0.03, 0.03));
        float3 denoisedHdr = uBeautyIn.Load(int3(p, 0)).rgb * safeAlb;
        finalHdr = lerp(rawHdr, denoisedHdr, saturate(pc.blend));
    }
    uDstImg[p] = float4(tonemap(finalHdr, pc.exposure, pc.tonemapOp), 1.0);
}
