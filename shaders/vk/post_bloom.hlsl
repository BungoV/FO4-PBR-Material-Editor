// Vulkan Compute Shader: Separable Bloom + Depth SSAO Post-Process

[[vk::push_constant]] struct PostPush {
    uint2 outSize;
    uint2 srcSize;
    uint mode;         // 0 = bright extract (half-res), 1 = blurH, 2 = blurV, 3 = composite, 4 = SSAO
    float strength;
    float threshold;
    float isOrtho;
} pc;

[[vk::binding(0, 0)]] Texture2D<float4> uSrc0;
[[vk::binding(1, 0)]] Texture2D<float4> uSrc1;
[[vk::binding(2, 0)]] SamplerState uLinearClamp;
[[vk::binding(3, 0)]] RWTexture2D<float4> uDst;

float3 srgbToLinear(float3 c) { return pow(max(c, 0.0), 2.2); }
float3 linearToSrgb(float3 c) { return pow(max(c, 0.0), 1.0 / 2.2); }

float linearizeDepth(float d) {
    if (pc.isOrtho > 0.5) return d * 200.0 - 100.0;
    return (0.02 * 100.0) / max(100.0 - d * (100.0 - 0.02), 1e-4);
}

static const float kWeights[5] = { 0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216 };

// 8 symmetric direction pairs (16 taps) for crease/contact SSAO
static const float2 kAoDirs[8] = {
    float2( 1.000,  0.000), float2( 0.707,  0.707),
    float2( 0.000,  1.000), float2(-0.707,  0.707),
    float2( 0.924,  0.383), float2( 0.383,  0.924),
    float2(-0.383,  0.924), float2(-0.924,  0.383)
};

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.outSize.x || id.y >= pc.outSize.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(pc.outSize);

    if (pc.mode == 0u) {
        // Bright-pass downsample
        float3 col = srgbToLinear(uSrc0.SampleLevel(uLinearClamp, uv, 0.0).rgb);
        float lum = max(max(col.r, col.g), col.b);
        float knee = 0.25;
        float soft = clamp(lum - pc.threshold + knee, 0.0, 2.0 * knee);
        soft = (soft * soft) / max(4.0 * knee, 1e-4);
        float contrib = max(soft, lum - pc.threshold) / max(lum, 1e-4);
        uDst[id.xy] = float4(col * max(contrib, 0.0), 1.0);
    } else if (pc.mode == 1u || pc.mode == 2u) {
        // Separable 9-tap Gaussian blur
        float2 texel = 1.0 / float2(pc.srcSize);
        float2 dir = (pc.mode == 1u) ? float2(texel.x * 2.2, 0.0) : float2(0.0, texel.y * 2.2);
        float3 sum = uSrc0.SampleLevel(uLinearClamp, uv, 0.0).rgb * kWeights[0];
        [unroll]
        for (int i = 1; i < 5; ++i) {
            float2 off = dir * float(i);
            sum += uSrc0.SampleLevel(uLinearClamp, uv + off, 0.0).rgb * kWeights[i];
            sum += uSrc0.SampleLevel(uLinearClamp, uv - off, 0.0).rgb * kWeights[i];
        }
        uDst[id.xy] = float4(sum, 1.0);
    } else if (pc.mode == 4u) {
        // Symmetric-pair depth SSAO (uSrc0 = color, uSrc1 = D32F depth)
        float4 base = uSrc0.SampleLevel(uLinearClamp, uv, 0.0);
        float rawD = uSrc1.SampleLevel(uLinearClamp, uv, 0.0).r;
        if (rawD >= 0.9999) {
            uDst[id.xy] = base;
            return;
        }
        float centerZ = linearizeDepth(rawD);
        float2 texel = 1.0 / float2(pc.outSize);
        // Subtle per-pixel rotation to eliminate banding
        float ang = frac(sin(dot(float2(id.xy), float2(12.9898, 78.233))) * 43758.5453) * 6.2831853;
        float ca = cos(ang), sa = sin(ang);
        float occ = 0.0;
        const float maxWorldRange = 0.45;
        const float bias = 0.008;
        [unroll]
        for (int i = 0; i < 8; ++i) {
            float ring = (i < 4) ? 7.0 : 15.0;
            float2 d = kAoDirs[i];
            float2 rd = float2(d.x * ca - d.y * sa, d.x * sa + d.y * ca) * ring * texel;
            float2 uvA = uv + rd;
            float2 uvB = uv - rd;
            // Skip pairs where either tap falls outside the viewport or hits the sky/background:
            // substituting centerZ breaks symmetric slope cancellation and causes dark halos
            // along the far edges of sloped flat surfaces such as the ground plane.
            if (uvA.x < 0.0 || uvA.x > 1.0 || uvA.y < 0.0 || uvA.y > 1.0 ||
                uvB.x < 0.0 || uvB.x > 1.0 || uvB.y < 0.0 || uvB.y > 1.0)
                continue;
            float dA = uSrc1.SampleLevel(uLinearClamp, uvA, 0.0).r;
            float dB = uSrc1.SampleLevel(uLinearClamp, uvB, 0.0).r;
            if (dA >= 0.9999 || dB >= 0.9999)
                continue;
            float zA = linearizeDepth(dA);
            float zB = linearizeDepth(dB);
            float diffA = centerZ - zA;
            float diffB = centerZ - zB;
            // Symmetric concavity: cancels linear depth gradient on sloped flat planes
            float avgConcave = 0.5 * (diffA + diffB);
            if (avgConcave > bias) {
                float rangeW = smoothstep(maxWorldRange, 0.0, max(abs(diffA), abs(diffB)));
                occ += saturate((avgConcave - bias) / 0.12) * rangeW;
            }
        }
        float ao = 1.0 - saturate((occ / 8.0) * 1.45 * pc.strength);
        if (pc.threshold > 0.5) {
            // Glare HDR target: colour is exposed linear light already, keep it unclamped.
            uDst[id.xy] = float4(base.rgb * ao, base.a);
            return;
        }
        float3 lin = srgbToLinear(base.rgb) * ao;
        uDst[id.xy] = float4(clamp(linearToSrgb(lin), 0.0, 1.0), base.a);
    } else if (pc.mode == 5u) {
        // Firefly-rejecting edge-aware 3x3 bilateral denoise for young path-traced frames (pc.strength = blend 0..1)
        float4 center = uSrc0.SampleLevel(uLinearClamp, uv, 0.0);
        float2 texel = 1.0 / float2(pc.outSize);
        float3 nMin = float3(1e9, 1e9, 1e9);
        float3 nMax = float3(0.0, 0.0, 0.0);
        float3 nAvg = float3(0.0, 0.0, 0.0);
        [unroll]
        for (int dy0 = -1; dy0 <= 1; ++dy0) {
            [unroll]
            for (int dx0 = -1; dx0 <= 1; ++dx0) {
                if (dx0 == 0 && dy0 == 0) continue;
                float3 nb = uSrc0.SampleLevel(uLinearClamp, uv + float2(dx0, dy0) * texel, 0.0).rgb;
                nMin = min(nMin, nb);
                nMax = max(nMax, nb);
                nAvg += nb;
            }
        }
        nAvg /= 8.0;
        // Clamp isolated single-pixel firefly outliers to the 8-neighbor envelope
        float cLum = dot(center.rgb, float3(0.2126, 0.7152, 0.0722));
        float maxLum = dot(nMax, float3(0.2126, 0.7152, 0.0722));
        float avgLum = dot(nAvg, float3(0.2126, 0.7152, 0.0722));
        float3 cleanCenter = center.rgb;
        if (cLum > max(maxLum * 1.15, avgLum * 2.2) + 0.08) {
            cleanCenter = clamp(center.rgb, nMin, nMax);
        }
        float3 sum = cleanCenter;
        float wSum = 1.0;
        const float sigmaC = 0.14;
        [unroll]
        for (int dy = -1; dy <= 1; ++dy) {
            [unroll]
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                float3 n = uSrc0.SampleLevel(uLinearClamp, uv + float2(dx, dy) * texel, 0.0).rgb;
                float3 diff = n - cleanCenter;
                float dist2 = dot(diff, diff);
                float spatial = (dx == 0 || dy == 0) ? 0.75 : 0.5;
                float w = spatial * exp(-dist2 / (2.0 * sigmaC * sigmaC));
                sum += n * w;
                wSum += w;
            }
        }
        float3 denoised = lerp(cleanCenter, sum / max(wSum, 1e-4), saturate(pc.strength));
        uDst[id.xy] = float4(denoised, center.a);
    } else {
        // Additive linear bloom composite back to sRGB RGBA8
        float4 base = uSrc0.SampleLevel(uLinearClamp, uv, 0.0);
        float3 bloom = uSrc1.SampleLevel(uLinearClamp, uv, 0.0).rgb;
        float3 lin = srgbToLinear(base.rgb) + bloom * pc.strength * 1.55;
        uDst[id.xy] = float4(clamp(linearToSrgb(lin), 0.0, 1.0), base.a);
    }
}
