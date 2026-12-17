// Vulkan Graphics Shader: OpenPBR 1.1.1 Material Preview

[[vk::binding(0, 0)]] cbuffer FrameUniforms {
    float4x4 uModel;
    float4x4 uViewProj;
    float4x4 uLightViewProj;
    float4 uCameraPos;         // xyz = pos, w = exposure
    float4 uKeyDirIntensity;   // xyz = dir to light, w = intensity
    float4 uKeyColor;          // rgb = key color, w = envIntensity
    float4 uEnvParams;         // x = envYaw, y = prefilterMaxLod, z = shadowIntensity, w = shadowsEnabled
    float4 uBaseColorWeight;   // rgb = base fallback, w = base_weight
    float4 uBaseTintOpacity;   // rgb = base tint, w = geometry_opacity
    float4 uRmaosFallback;     // x = specular_roughness, y = base_metalness, z = ao, w = specular_weight
    float4 uSpecColorIor;      // rgb = specular_color, w = specular_ior
    float4 uEmissiveColorLum;  // rgb = emission_color, w = emission_luminance / 100.0
    float4 uCoatParams;        // x = coat_weight, y = coat_roughness, z = coat_ior, w = coat_darkening
    float4 uCoatColorAbs;      // rgb = coat_color, w = coat_absorption
    float4 uFuzzColorRough;    // rgb = fuzz_color, w = fuzz_roughness
    float4 uFilmFuzzWeights;   // x = fuzz_weight, y = thin_film_weight, z = thin_film_thickness, w = thin_film_ior
    float4 uSubsurfaceColorW;  // rgb = subsurface_color, w = subsurface_weight
    float4 uSubsurfaceParams;  // x = thin_walled, y = scatter_anisotropy, z = base_diffuse_roughness, w = normal_strength
    float4 uFlags0;            // x = useBaseMap, y = useNormalMap, z = useRmaosMap, w = useEmissiveMap
    float4 uFlags1;            // x = debugView, y = debugViewLeft, z = debugSplit, w = tonemapOp
    float4 uViewportSize;      // xy = pixel width/height, z = alphaTestThreshold, w = alphaTestEnabled
    float4 uParallaxParams;    // x = parallaxActive, y = parallaxDepth, z = heightCenter, w = heightFlags (bit0=blue, bit1=invert, bit2=emissiveAlphaTint)
    float4 uRmaosMapMask;      // x = useRoughMap, y = useMetalMap, z = useAoMap, w = useSpecWeightMap
    float4 uStateTint;         // rgb = multiply darken/tint, a = coat overlay blend (0..1)
    float4 uStateCoatColor;    // rgb = coat overlay sRGB color, a = roughness pull weight (0..1)
    float4 uStateParams;       // x = roughness target, y = metalness kill (0..1), z = thermal glow intensity, w = wet clearcoat boost (0..1)
    float4 uStateGlowColor;    // rgb = thermal glow sRGB color, a = up-facing directionality bias (0..1)
    float4 uSubsurfaceBaseShape; // x = useBaseColor, y = saturation, z = brightness, w = texFlags2
    float4 uCustomEffects0;    // x = glints_weight, y = retro_weight, z = retro_roughness, w = spec_anisotropy
    float4 uCustomEffects1;    // x = geom_tangent, y = rim_intensity, z = rim_power, w = customFlags
    float4 uFresnelRimColor0;  // rgb = rim start color (sRGB), w = rim_start
    float4 uFresnelRimColor1;  // rgb = rim end color (sRGB), w = rim_end
    float4 uTintColorR;        // rgb = tint R (sRGB), w = active
    float4 uTintColorG;        // rgb = tint G (sRGB), w = active
    float4 uTintColorB;        // rgb = tint B (sRGB), w = active
    float4 uTintColorA;        // rgb = tint A (sRGB), w = active
    float4 uDetailBentParams;  // x = detailStrength, y = detailScale, z = hasDetailNormal, w = hasBentNormal
    float4 uSubsurfaceExtra;   // x = subsurface_scale, y = specAaScale, z = rimOpacityFalloff, w = detail_normal_mask
    float4 uTransmissionParams; // x = transmission_weight, y = transmission_depth, z = transmission_scatter_anisotropy, w = coat_roughness_anisotropy
    float4 uTransmissionColor;  // rgb = transmission_color (sRGB), w = distortion_strength
    float4 uTransmissionScatter; // rgb = transmission_scatter (sRGB), w = subsurface_thickness_atten
    float4 uSurfaceDataExtra;   // x = curvature_val, y = curvature_mode, z = porosity_val, w = porosity_mode
    float4 uPreviewExtra;       // x = uvTiling, y = wireframeOverlay, z = 0, w = 0
    float4 uFillDirIntensity;   // xyz = dir to fill light, w = intensity (0 = off)
    float4 uFillColor;          // rgb = fill color (linear), w = 0
    float4 uRimDirIntensity;    // xyz = dir to rim/back light, w = intensity (0 = off)
    float4 uRimColor;           // rgb = rim color (linear), w = 0
    float4 uUvTransform;        // xy = uvScale (incl. tiling + osc), zw = uvOffset (incl. scroll + osc)
    float4 uUvAnimExtra;        // x = uvRotRad, y = texFlags3 (20-bit mask), z = oscEmissiveMul, w = oscOpacityMul
};

[[vk::binding(1, 0)]] Texture2D<float4> uBaseTex;
[[vk::binding(2, 0)]] Texture2D<float4> uNormalTex;
[[vk::binding(3, 0)]] Texture2D<float4> uRmaosTex;
[[vk::binding(4, 0)]] Texture2D<float4> uEmissiveTex;
[[vk::binding(5, 0)]] Texture2D<float4> uSpecColorTex;
[[vk::binding(6, 0)]] Texture2D<float4> uBrdfLutTex;
[[vk::binding(7, 0)]] TextureCube<float4> uEnvPrefilterTex;
[[vk::binding(8, 0)]] Texture2D<float>  uShadowMapTex;
[[vk::binding(9, 0)]] SamplerState uLinearWrap;
[[vk::binding(10, 0)]] SamplerState uLinearClamp;
[[vk::binding(11, 0)]] SamplerState uNearestClamp;
[[vk::binding(12, 0)]] Texture2D<float4> uHeightTex;
[[vk::binding(13, 0)]] Texture2D<float4> uSubsurfaceTex;
[[vk::binding(14, 0)]] Texture2D<float4> uCoatTex;
[[vk::binding(15, 0)]] Texture2D<float4> uSurfaceFxTex;
[[vk::binding(16, 0)]] Texture2D<float4> uTintMaskTex;
[[vk::binding(17, 0)]] Texture2D<float4> uDetailNormalTex;
[[vk::binding(18, 0)]] Texture2D<float4> uBentNormalTex;
[[vk::binding(19, 0)]] Texture2D<float4> uExtraMasksTex;
[[vk::binding(20, 0)]] Texture2D<float4> uTransmissionTex;
[[vk::binding(21, 0)]] Texture2D<float4> uTxScatterTex;
[[vk::binding(22, 0)]] Texture2D<float4> uCoatColorTex;
[[vk::binding(23, 0)]] Texture2D<float4> uFuzzColorTex;
[[vk::binding(24, 0)]] Texture2D<float4> uSssParamsTex;
[[vk::binding(25, 0)]] Texture2D<float4> uMiscParamsTex;
[[vk::binding(26, 0)]] Texture2D<float4> uMiscParams2Tex;

struct VSIn {
    [[vk::location(0)]] float3 position  : POSITION;
    [[vk::location(1)]] float3 normal    : NORMAL;
    [[vk::location(2)]] float2 uv0       : TEXCOORD0;
    [[vk::location(3)]] float4 tangent   : TANGENT;
    [[vk::location(4)]] float4 color     : COLOR;
};

struct VSOut {
    float4 pos       : SV_Position;
    [[vk::location(0)]] float3 worldPos  : TEXCOORD0;
    [[vk::location(1)]] float3 worldN    : TEXCOORD1;
    [[vk::location(2)]] float3 worldT    : TEXCOORD2;
    [[vk::location(3)]] float3 worldB    : TEXCOORD3;
    [[vk::location(4)]] float2 uv0       : TEXCOORD4;
    [[vk::location(5)]] float4 color     : COLOR;
    [[vk::location(6)]] float4 lightPos  : TEXCOORD5;
};

static const float PI = 3.14159265359;

VSOut VSMain(VSIn input) {
    VSOut o;
    float4 wp = mul(uModel, float4(input.position, 1.0));
    o.worldPos = wp.xyz;
    o.pos = mul(uViewProj, wp);
    float3x3 nMat = (float3x3)uModel;
    o.worldN = normalize(mul(nMat, input.normal));
    o.worldT = normalize(mul(nMat, input.tangent.xyz));
    o.worldB = cross(o.worldN, o.worldT) * input.tangent.w;
    float2 uvCentered = input.uv0 - 0.5;
    float rotC = cos(uUvAnimExtra.x), rotS = sin(uUvAnimExtra.x);
    float2 uvRot = float2(uvCentered.x * rotC - uvCentered.y * rotS, uvCentered.x * rotS + uvCentered.y * rotC) + 0.5;
    o.uv0 = uvRot * max(uUvTransform.xy, float2(0.01, 0.01)) + uUvTransform.zw;
    o.color = input.color;
    o.lightPos = mul(uLightViewProj, wp);
    return o;
}

float3 srgbToLinear(float3 c) {
    return pow(max(c, 0.0), 2.2);
}

float3 rotateY(float3 v, float angle) {
    float c = cos(angle), s = sin(angle);
    return float3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

float3 samplePrefiltered(float3 dir, float lod) {
    float3 r = rotateY(dir, uEnvParams.x);
    float3 cubeDir = float3(r.x, r.z, -r.y);
    return uEnvPrefilterTex.SampleLevel(uLinearClamp, cubeDir, clamp(lod, 0.0, uEnvParams.y)).rgb * uKeyColor.w;
}

float dGgx(float nDotH, float a) {
    float nh = saturate(nDotH);
    float a2 = a * a;
    float d = nh * nh * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-10);
}

float gSmith(float nDotV, float nDotL, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    float gv = nDotV / max(nDotV * (1.0 - k) + k, 1e-6);
    float gl = nDotL / max(nDotL * (1.0 - k) + k, 1e-6);
    return gv * gl;
}

float3 fresnelSchlick(float cosTheta, float3 f0) {
    return f0 + (1.0 - f0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

float3 fresnelSchlickRoughness(float cosTheta, float3 f0, float roughness) {
    return f0 + (max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), f0) - f0)
              * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// OpenPBR F82 conductor Fresnel (specular_color tints the 82-degree grazing edge)
float3 fresnelF82(float cosTheta, float3 f0, float3 f82Tint) {
    float mu = clamp(cosTheta, 0.0, 1.0);
    float mu5 = pow(1.0 - mu, 5.0);
    float3 fSchlick = f0 + (1.0 - f0) * mu5;
    static const float muBar = 1.0 / 7.0;
    float denom = muBar * pow(1.0 - muBar, 6.0);
    float3 b = (f0 + (1.0 - f0) * pow(1.0 - muBar, 5.0)) * (1.0 - f82Tint) / max(denom, 1e-5);
    return clamp(fSchlick - b * mu * pow(1.0 - mu, 6.0), 0.0, 1.0);
}

float3 thinFilmColor(float noV, float thickness, float ior) {
    float phase = (1.0 - noV) * ior * 3.0 + thickness * 6.0;
    return 0.5 + 0.5 * cos(6.2831853 * (float3(0.0, 0.333, 0.667) + phase));
}

float sampleShadow(float4 lightPos, float nDotL) {
    if (uEnvParams.w < 0.5) return 1.0;
    float3 proj = lightPos.xyz / max(lightPos.w, 1e-5);
    float2 uv = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || proj.z > 1.0) return 1.0;
    float bias = max(0.0025 * (1.0 - nDotL), 0.0006);
    float texel = 1.0 / 2048.0;
    float lit = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            float d = uShadowMapTex.SampleLevel(uNearestClamp, uv + float2(x, y) * texel * 1.5, 0.0);
            lit += (proj.z - bias <= d) ? 1.0 : 0.0;
        }
    }
    lit /= 9.0;
    return lerp(1.0, lit, uEnvParams.z);
}

#include "tonemap_ops.hlsli"

float sampleHeightVal(float2 uv, int hFlags) {
    float4 hs = ((hFlags & 1) != 0) ? uNormalTex.SampleLevel(uLinearWrap, uv, 0.0)
                                    : uHeightTex.SampleLevel(uLinearWrap, uv, 0.0);
    float h = ((hFlags & 1) != 0) ? hs.b : hs.r;
    return ((hFlags & 2) != 0) ? (1.0 - h) : h;
}

float2 parallaxOcclusionMap(float2 uv, float3 viewDirTS, float depth, float center, int hFlags) {
    float numLayers = lerp(24.0, 10.0, abs(viewDirTS.z));
    float layerDepth = 1.0 / numLayers;
    float2 deltaUv = (viewDirTS.xy / max(abs(viewDirTS.z), 0.15)) * depth / numLayers;
    float2 curUv = uv + (viewDirTS.xy / max(abs(viewDirTS.z), 0.15)) * (depth * center);
    float curLayer = 0.0;
    float curH = 1.0 - sampleHeightVal(curUv, hFlags);
    [loop]
    for (int i = 0; i < 24; ++i) {
        if (curLayer >= curH) break;
        curUv -= deltaUv;
        curH = 1.0 - sampleHeightVal(curUv, hFlags);
        curLayer += layerDepth;
    }
    // 4-step binary refinement
    float2 stepUv = deltaUv * 0.5;
    float stepD = layerDepth * 0.5;
    [unroll]
    for (int j = 0; j < 4; ++j) {
        if (curLayer < curH) {
            curUv -= stepUv;
            curLayer += stepD;
        } else {
            curUv += stepUv;
            curLayer -= stepD;
        }
        curH = 1.0 - sampleHeightVal(curUv, hFlags);
        stepUv *= 0.5;
        stepD *= 0.5;
    }
    return curUv;
}

float applyAddress1D(float c, int mode, out bool outOfBorder) {
    outOfBorder = false;
    if (mode == 1) {
        // Mirror
        float t = frac(c * 0.5) * 2.0;
        return (t > 1.0) ? (2.0 - t) : t;
    }
    if (mode == 2) {
        // Clamp
        return clamp(c, 0.0, 1.0);
    }
    if (mode == 3) {
        // Border
        outOfBorder = (c < 0.0 || c > 1.0);
        return clamp(c, 0.0, 1.0);
    }
    if (mode == 4) {
        // Mirror Once
        return clamp(abs(c), 0.0, 1.0);
    }
    // Wrap (default)
    return frac(c);
}

float4 PSMain(VSOut input, bool isFrontFace : SV_IsFrontFace) : SV_Target {
    if (uPreviewExtra.y > 0.5)
        return float4(displayToTarget(float3(0.86, 0.90, 0.96), int(uFlags1.w + 0.5)), 0.42);
    float3 geomN = normalize(input.worldN);
    if (!isFrontFace) geomN = -geomN;
    float3 T = normalize(input.worldT);
    float3 B = normalize(input.worldB);
    float3 V = normalize(uCameraPos.xyz - input.worldPos);

    int hFlags = int(uParallaxParams.w + 0.5);
    int addrU = (hFlags >> 3) & 7;
    int addrV = (hFlags >> 6) & 7;
    int flatTiles = (hFlags >> 9) & 15;
    float2 rawUv = input.uv0;
    if (flatTiles > 1) {
        rawUv = (rawUv - 0.5) * float(flatTiles) + 0.5;
    }
    if (uParallaxParams.x > 0.5 && uParallaxParams.y > 0.0005) {
        float3 viewTS = normalize(float3(dot(V, T), dot(V, B), dot(V, geomN)));
        rawUv = parallaxOcclusionMap(rawUv, viewTS, uParallaxParams.y, uParallaxParams.z, hFlags);
    }
    float2 uvDdx = ddx(rawUv);
    float2 uvDdy = ddy(rawUv);
    bool borderU = false, borderV = false;
    float2 uv = float2(applyAddress1D(rawUv.x, addrU, borderU), applyAddress1D(rawUv.y, addrV, borderV));
    bool isBorder = borderU || borderV;

    int texFlags2 = int(uSubsurfaceBaseShape.w + 0.5);
    int texFlags3 = int(uUvAnimExtra.y + 0.5);
    float4 misc1Sample = (!isBorder && ((texFlags3 & (4096 | 8192 | 16384 | 32768)) != 0))
        ? uMiscParamsTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy) : float4(1.0, 0.0, 1.0, 0.2);
    float4 misc2Sample = (!isBorder && ((texFlags3 & (65536 | 131072 | 262144 | 524288)) != 0))
        ? uMiscParams2Tex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy) : float4(0.3, 1.0, 0.0, 0.5);
    float4 baseSample = isBorder ? float4(0.0, 0.0, 0.0, 1.0) : uBaseTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
    float baseWeightEff = ((texFlags3 & 4096) != 0) ? misc1Sample.r : uBaseColorWeight.w;
    float3 baseColor = (uFlags0.x > 0.5 ? srgbToLinear(baseSample.rgb) : srgbToLinear(uBaseColorWeight.rgb))
                     * srgbToLinear(uBaseTintOpacity.rgb) * baseWeightEff;
    float opacity = saturate((((texFlags2 & 4) != 0) ? baseSample.a : uBaseTintOpacity.w) * uUvAnimExtra.w);
    int alphaField = int(uViewportSize.w + 0.5);
    int alphaMode = alphaField & 7;
    bool ditherCutout = (alphaField & 8) != 0;
    if (alphaMode == 1) {
        if (ditherCutout) {
            static const float kBayer4[16] = {
                 0.0/16.0,  8.0/16.0,  2.0/16.0, 10.0/16.0,
                12.0/16.0,  4.0/16.0, 14.0/16.0,  6.0/16.0,
                 3.0/16.0, 11.0/16.0,  1.0/16.0,  9.0/16.0,
                15.0/16.0,  7.0/16.0, 13.0/16.0,  5.0/16.0
            };
            int2 pix = int2(input.pos.xy) & 3;
            float bayer = kBayer4[pix.y * 4 + pix.x] + (0.5 / 16.0);
            if (opacity < bayer) discard;
        } else if (opacity < uViewportSize.z) {
            discard;
        }
    }
    float outAlpha = (alphaMode == 2 || alphaMode == 3 || alphaMode == 4) ? opacity : 1.0;

    // Tint Masks 1..4 (multiply baseColor by active tint colors weighted by mask RGBA)
    if (!isBorder && (uTintColorR.w > 0.5 || uTintColorG.w > 0.5 || uTintColorB.w > 0.5 || uTintColorA.w > 0.5)) {
        float4 tm = uTintMaskTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
        if (uTintColorR.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorR.rgb), tm.r);
        if (uTintColorG.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorG.rgb), tm.g);
        if (uTintColorB.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorB.rgb), tm.b);
        if (uTintColorA.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorA.rgb), tm.a);
    }

    float4 rmaosSample = isBorder ? float4(uRmaosFallback.x, uRmaosFallback.y, uRmaosFallback.z, uRmaosFallback.w)
                                  : uRmaosTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
    bool useRough = (uRmaosMapMask.x > 0.5) || (uFlags0.z > 0.5 && dot(uRmaosMapMask, float4(1, 1, 1, 1)) < 0.5);
    bool useMetal = (uRmaosMapMask.y > 0.5) || (uFlags0.z > 0.5 && dot(uRmaosMapMask, float4(1, 1, 1, 1)) < 0.5);
    bool useAo    = (uRmaosMapMask.z > 0.5) || (uFlags0.z > 0.5 && dot(uRmaosMapMask, float4(1, 1, 1, 1)) < 0.5);
    bool useSpecW = (uRmaosMapMask.w > 0.5) || (uFlags0.z > 0.5 && dot(uRmaosMapMask, float4(1, 1, 1, 1)) < 0.5);
    float roughness = clamp(useRough ? rmaosSample.r : uRmaosFallback.x, 0.04, 1.0);
    float metalness = clamp(useMetal ? rmaosSample.g : uRmaosFallback.y, 0.0, 1.0);
    float ao        = clamp(useAo    ? rmaosSample.b : uRmaosFallback.z, 0.0, 1.0);
    float specWeight= clamp(useSpecW ? rmaosSample.a : uRmaosFallback.w, 0.0, 1.0);

    // Curvature (micro-cavity crevice darkening < 0.5, convex edge boost > 0.5) & Porosity (micro-pore diffuse absorption)
    if (uSurfaceDataExtra.y > 0.5) {
        float curvVal = (uSurfaceDataExtra.y > 1.5 && !isBorder) ? uNormalTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy).a : uSurfaceDataExtra.x;
        float curvSigned = clamp(curvVal, 0.0, 1.0) * 2.0 - 1.0;
        baseColor *= clamp(1.0 + curvSigned * 0.35, 0.4, 1.45);
    }
    if (uSurfaceDataExtra.w > 0.5) {
        float poroVal = (uSurfaceDataExtra.w > 1.5 && !isBorder) ? rmaosSample.a : uSurfaceDataExtra.z;
        poroVal = clamp(poroVal, 0.0, 1.0);
        baseColor *= (1.0 - poroVal * 0.35 * (1.0 - metalness));
        roughness = clamp(lerp(roughness, 1.0, poroVal * 0.25), 0.04, 1.0);
    }

    float3 N = geomN;
    if (uFlags0.y > 0.5 && !isBorder) {
        float2 nxy = uNormalTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy).rg * 2.0 - 1.0;
        nxy *= uSubsurfaceParams.w;
        float nz = sqrt(max(1.0 - dot(nxy, nxy), 0.0));
        N = normalize(T * nxy.x + B * nxy.y + N * nz);
    }
    if (uDetailBentParams.z > 0.5 && !isBorder) {
        float2 dUv = rawUv * max(uDetailBentParams.y, 0.01);
        int cFlagsDet = int(uCustomEffects1.w + 0.5);
        float detMask = ((cFlagsDet & 256) != 0) ? uDetailNormalTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy).a : clamp(uSubsurfaceExtra.w, 0.0, 1.0);
        float2 dxy = (uDetailNormalTex.Sample(uLinearWrap, dUv).rg * 2.0 - 1.0) * (uDetailBentParams.x * detMask);
        N = normalize(N + T * dxy.x + B * dxy.y);
    }
    float3 bentN = N;
    if (uDetailBentParams.w > 0.5 && !isBorder) {
        float2 bxy = uBentNormalTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy).rg * 2.0 - 1.0;
        float bz = sqrt(max(1.0 - dot(bxy, bxy), 0.0));
        bentN = normalize(T * bxy.x + B * bxy.y + geomN * bz);
    }

    // Dynamic surface state simulation (Wetness, Dust, Frost, Heat, Blood)
    float stateDirW = lerp(1.0, saturate(N.y * 0.55 + 0.55), saturate(uStateGlowColor.a));
    baseColor *= lerp(float3(1.0, 1.0, 1.0), uStateTint.rgb, stateDirW);
    baseColor = lerp(baseColor, srgbToLinear(uStateCoatColor.rgb), saturate(uStateTint.a * stateDirW));
    roughness = clamp(lerp(roughness, uStateParams.x, saturate(uStateCoatColor.a * stateDirW)), 0.04, 1.0);
    metalness = clamp(metalness * (1.0 - saturate(uStateParams.y * stateDirW)), 0.0, 1.0);

    int dbg = int(uFlags1.x + 0.5);
    if (uFlags1.z > 0.001 && (input.pos.x / max(uViewportSize.x, 1.0)) < uFlags1.z)
        dbg = int(uFlags1.y + 0.5);

    if (dbg == 1) return float4(pow(max(baseColor, 0.0), 1.0 / 2.2), 1.0);
    if (dbg == 2) return float4(N * 0.5 + 0.5, 1.0);
    if (dbg == 3) return float4(roughness, roughness, roughness, 1.0);
    if (dbg == 4) return float4(metalness, metalness, metalness, 1.0);
    if (dbg == 5) return float4(ao, ao, ao, 1.0);
    if (dbg == 6) return float4(specWeight, specWeight, specWeight, 1.0);
    if (dbg == 11) { float op = baseSample.a; return float4(op, op, op, 1.0); }
    if (dbg == 12) {
        float2 tn = uNormalTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy).rg;
        float2 txy = tn * 2.0 - 1.0;
        return float4(tn, sqrt(max(1.0 - dot(txy, txy), 0.0)) * 0.5 + 0.5, 1.0);
    }
    if (dbg == 13) { float h = sampleHeightVal(uv, hFlags); return float4(h, h, h, 1.0); }
    if (dbg == 14) return float4(roughness, metalness, 0.0, 1.0);
    if (dbg == 15) return float4(roughness, metalness, ao, 1.0);
    if (dbg == 16) {
        float3 em = (uFlags0.w > 0.5 ? uEmissiveTex.Sample(uLinearWrap, uv).rgb : uEmissiveColorLum.rgb);
        return float4(em, 1.0);
    }
    if (dbg == 19) { float cv = uNormalTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy).a; return float4(cv, cv, cv, 1.0); }
    if (dbg == 20) {
        // PBR Albedo Range Validator:
        // Non-metals: < 30 sRGB = Blue (too dark), > 240 sRGB = Red (too bright), 30..240 = Green (valid)
        // Metals:     < 170 sRGB = Amber (F0 too dark), >= 170 sRGB = Cyan-Green (valid metal)
        float3 bcSrgb = pow(max(baseColor, 0.0), 1.0 / 2.2);
        float maxC = max(bcSrgb.r, max(bcSrgb.g, bcSrgb.b));
        float luma = dot(bcSrgb, float3(0.2126, 0.7152, 0.0722));
        float3 col;
        if (metalness < 0.5) {
            if (luma < 30.0 / 255.0)
                col = lerp(bcSrgb, float3(0.15, 0.45, 1.0), 0.78);
            else if (maxC > 240.0 / 255.0)
                col = lerp(bcSrgb, float3(1.0, 0.18, 0.18), 0.78);
            else
                col = lerp(bcSrgb, float3(0.18, 0.80, 0.32), 0.42);
        } else {
            if (maxC < 170.0 / 255.0)
                col = lerp(bcSrgb, float3(1.0, 0.62, 0.12), 0.78);
            else
                col = lerp(bcSrgb, float3(0.20, 0.85, 0.75), 0.42);
        }
        return float4(col, 1.0);
    }

    float3 L = normalize(uKeyDirIntensity.xyz);
    float3 H = normalize(V + L);

    float nDotV = max(dot(N, V), 1e-4);
    float nDotL = max(dot(N, L), 0.0);
    float nDotH = max(dot(N, H), 0.0);
    float vDotH = max(dot(V, H), 0.0);

    float4 specSample = isBorder ? float4(1.0, 1.0, 1.0, 0.25) : uSpecColorTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
    float ior = ((texFlags2 & 32) != 0) ? (specSample.a * max(uSpecColorIor.w, 1e-4)) : max(uSpecColorIor.w, 0.0);
    float iorF0 = (ior > 0.0) ? pow((ior - 1.0) / (ior + 1.0), 2.0) : 1.0;
    float3 specTint = ((texFlags2 & 16) != 0) ? srgbToLinear(specSample.rgb) : srgbToLinear(uSpecColorIor.rgb);
    float3 dielectricF0 = specTint * iorF0 * specWeight;
    float3 F0 = lerp(dielectricF0, baseColor, metalness);

    // Surface Effects map (R=fuzz_weight, G=glints_weight, B=thin_film_thickness, A=thin_film_weight)
    float4 sfxSample = isBorder ? float4(1.0, 1.0, 0.5, 1.0) : uSurfaceFxTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
    float filmW = clamp(((texFlags2 & 2048) != 0) ? sfxSample.a : uFilmFuzzWeights.y, 0.0, 1.0);
    float filmThick = ((texFlags2 & 1024) != 0) ? (sfxSample.b * 3.0) : uFilmFuzzWeights.z;
    float filmIor = ((texFlags3 & 32768) != 0) ? lerp(1.0, 3.0, misc1Sample.a) : uFilmFuzzWeights.w;
    if (filmW > 0.001) {
        float3 filmTint = lerp(float3(1.0, 1.0, 1.0), thinFilmColor(nDotV, filmThick, filmIor) * 2.0, filmW);
        F0 = saturate(F0 * filmTint);
    }

    // Specular AA (screen-space normal derivative roughness widening)
    float specAaScale = max(uSubsurfaceExtra.y, 0.0);
    if (specAaScale > 0.001) {
        float3 dndu = ddx(N);
        float3 dndv = ddy(N);
        float variance = clamp(dot(dndu, dndu) + dot(dndv, dndv), 0.0, 0.5) * specAaScale * 0.5;
        roughness = clamp(sqrt(roughness * roughness + variance), 0.04, 1.0);
    }

    // Specular GGX (isotropic or anisotropic rotated by geometry_tangent + masks)
    float4 extraM = isBorder ? float4(1.0, 0.0, 1.0, 1.0) : uExtraMasksTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
    int customFlags = int(uCustomEffects1.w + 0.5);
    float a = roughness * roughness;
    float aniso = clamp(((customFlags & 16) != 0) ? extraM.r : uCustomEffects0.w, 0.0, 0.98);
    float D = dGgx(nDotH, a);
    if (aniso > 0.001) {
        float tangAngle = (((customFlags & 32) != 0) ? extraM.g : uCustomEffects1.x) * 6.2831853;
        float ca = cos(tangAngle), sa = sin(tangAngle);
        float3 Ta = normalize(T * ca + B * sa);
        float3 Ba = normalize(cross(N, Ta));
        float aspect = sqrt(1.0 - 0.9 * aniso);
        float ax = max(a / aspect, 0.001);
        float ay = max(a * aspect, 0.001);
        float hDotT = dot(H, Ta);
        float hDotB = dot(H, Ba);
        float denomA = (hDotT * hDotT) / (ax * ax) + (hDotB * hDotB) / (ay * ay) + nDotH * nDotH;
        D = 1.0 / max(PI * ax * ay * denomA * denomA, 1e-5);
    }
    float G = gSmith(nDotV, nDotL, roughness);
    float3 F = lerp(fresnelSchlick(vDotH, dielectricF0), fresnelF82(vDotH, baseColor, specTint), metalness);
    if (filmW > 0.001) {
        F = saturate(F * lerp(float3(1.0, 1.0, 1.0), thinFilmColor(nDotV, filmThick, filmIor) * 2.0, filmW));
    }
    float3 specDirect = (D * G * F) / max(4.0 * nDotV * nDotL, 1e-4);

    // Micro-glints sparkle highlights
    float glintsW = clamp(((customFlags & 8) != 0) ? sfxSample.g : uCustomEffects0.x, 0.0, 1.0);
    if (glintsW > 0.001) {
        float2 cell = floor(uv * 256.0);
        float h1 = frac(sin(dot(cell, float2(127.1, 311.7))) * 43758.5453);
        float h2 = frac(sin(dot(cell, float2(269.5, 183.3))) * 43758.5453);
        float3 glintN = normalize(N + (T * (h1 - 0.5) + B * (h2 - 0.5)) * 0.45);
        float gSpec = pow(max(dot(glintN, H), 0.0), 180.0) * smoothstep(0.55, 0.95, h1);
        specDirect += glintsW * gSpec * F * 8.0;
    }

    // Retroreflection lobe (backscatter when V aligns with L + retroreflection_weight & retroreflection_roughness maps)
    float4 txScatSample = (!isBorder && ((texFlags3 & (4 | 8)) != 0))
        ? uTxScatterTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy) : float4(0.0, 0.0, 0.0, 0.25);
    float retroW = clamp(((customFlags & 64) != 0) ? extraM.b : uCustomEffects0.y, 0.0, 1.0);
    float3 retroIbl = float3(0.0, 0.0, 0.0);
    if (retroW > 0.001) {
        float retroR = clamp(((texFlags3 & 8) != 0) ? txScatSample.a : uCustomEffects0.z, 0.08, 1.0);
        float vDotL = max(dot(V, L), 0.0);
        float retroD = dGgx(vDotL, retroR);
        specDirect += retroW * retroD * (1.0 - metalness) * baseColor * 1.5;
        retroIbl = retroW * (1.0 - metalness) * baseColor * samplePrefiltered(V, retroR * uEnvParams.y) * 0.55;
    }

    // OpenPBR glossy-diffuse energy split + Oren-Nayar diffuse roughness
    float3 kD = (1.0 - F) * (1.0 - metalness);
    float diffRough = clamp(((texFlags3 & 8192) != 0) ? misc1Sample.g : uSubsurfaceParams.z, 0.0, 1.0);
    float onFactor = 1.0;
    if (diffRough > 0.001) {
        float sigma2 = diffRough * diffRough;
        float onA = 1.0 - 0.5 * (sigma2 / (sigma2 + 0.33));
        float onB = 0.45 * (sigma2 / (sigma2 + 0.09));
        float s = max(dot(L, V) - nDotL * nDotV, 0.0);
        float t = (s > 0.0) ? max(nDotL, nDotV) : 1.0;
        onFactor = onA + onB * (s / max(t, 1e-4));
    }
    float3 diffDirect = kD * (baseColor / PI) * onFactor;

    // Emissive (with Emission Mask + optional emission_alpha_tint_mask via bit 2 of hFlags)
    float4 emSample = isBorder ? float4(0.0, 0.0, 0.0, 0.0) : uEmissiveTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
    float emMask = ((texFlags2 & 8) != 0) ? emSample.a : 1.0;
    float3 emissiveBase = ((hFlags & 4) != 0)
        ? (srgbToLinear(uEmissiveColorLum.rgb) * emSample.a)
        : ((uFlags0.w > 0.5 ? srgbToLinear(emSample.rgb) : srgbToLinear(uEmissiveColorLum.rgb)) * emMask);
    float emLumEff = ((texFlags3 & 16384) != 0) ? (misc1Sample.b * max(uEmissiveColorLum.w, 1.0)) : uEmissiveColorLum.w;
    float3 emissive = emissiveBase * emLumEff * uUvAnimExtra.z
                    + srgbToLinear(uStateGlowColor.rgb) * uStateParams.z;

    // OpenPBR Subsurface (both Thin-Walled AND Thick Diffusion — no early return so Coat/Fuzz/Rim still compose!)
    float4 sssSample = isBorder ? float4(1.0, 1.0, 1.0, 1.0) : uSubsurfaceTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
    float sssW = clamp(uSubsurfaceColorW.w * (((texFlags2 & 2) != 0) ? sssSample.a : 1.0), 0.0, 1.0);
    float3 sssColor = srgbToLinear(uSubsurfaceColorW.rgb);
    if (uSubsurfaceBaseShape.x > 0.5) {
        float3 bc = max(baseColor, float3(1e-4, 1e-4, 1e-4));
        float lum0 = dot(bc, float3(0.2126, 0.7152, 0.0722));
        float3 shaped = pow(bc, max(uSubsurfaceBaseShape.y, 0.0));
        float lum1 = dot(shaped, float3(0.2126, 0.7152, 0.0722));
        if (lum1 > 1e-5) shaped *= (lum0 / lum1);
        sssColor = saturate(shaped * max(uSubsurfaceBaseShape.z, 0.0)) * sssColor;
    } else if ((texFlags2 & 1) != 0) {
        sssColor = srgbToLinear(sssSample.rgb) * sssColor;
    }

    float shadow = sampleShadow(input.lightPos, nDotL);
    float3 keyRad = uKeyColor.rgb * uKeyDirIntensity.w;
    float3 keyRadiance = keyRad * shadow;
    float3 color = float3(0.0, 0.0, 0.0);

    // When lighting is derived purely from the EXR (manual key intensity == 0),
    // the shadow map is still rendered from the EXR's dominant sun direction:
    // apply its occlusion to IBL so EXR lighting casts real-time shadows too.
    float iblShadow = (uKeyDirIntensity.w <= 0.001) ? shadow : 1.0;

    float2 brdf = uBrdfLutTex.SampleLevel(uLinearClamp, float2(nDotV, roughness), 0.0).rg;
    float3 fIbl = fresnelSchlickRoughness(nDotV, F0, roughness);
    float3 f90 = clamp(50.0 * F0, 0.0, 1.0);
    float specOcc = clamp(pow(nDotV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
    float3 specIbl = samplePrefiltered(reflect(-V, N), roughness * uEnvParams.y) * (F0 * brdf.x + f90 * brdf.y) * specOcc * lerp(1.0, iblShadow, 0.65);
    float3 diffIbl = (1.0 - fIbl) * (1.0 - metalness) * baseColor * samplePrefiltered(bentN, uEnvParams.y) * ao * iblShadow;

    float4 sssParamSample = (!isBorder && ((texFlags3 & (256 | 512 | 1024 | 2048)) != 0))
        ? uSssParamsTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy) : float4(1.0, 0.5, 0.5, 1.0);
    float sssRadiusEff = ((texFlags3 & 256) != 0) ? sssParamSample.r : 1.0;
    float sssScaleEff = ((texFlags3 & 2048) != 0) ? (sssParamSample.a * max(uSubsurfaceExtra.x, 1.0)) : uSubsurfaceExtra.x;
    float sssScale = clamp(sssScaleEff * sssRadiusEff, 0.0, 10.0);
    float sssThickAtten = ((texFlags3 & 512) != 0)
        ? clamp(1.0 - 0.75 * sssParamSample.g, 0.15, 1.0)
        : clamp(uTransmissionScatter.w, 0.05, 1.0);
    float sssAnisoEff = ((texFlags3 & 1024) != 0) ? clamp(sssParamSample.b * 2.0 - 1.0, -1.0, 1.0) : clamp(uSubsurfaceParams.y, -1.0, 1.0);
    if (sssW > 0.001 && sssScale > 0.001 && uSubsurfaceParams.x > 0.5) {
        // Thin-walled OpenPBR subsurface (v1.1.2 eq. 84-85) scaled by subsurface_scale * subsurface_radius & attenuated by subsurface_thickness
        float g = sssAnisoEff;
        float nDotLBack = max(dot(-N, L), 0.0);
        float3 frontSss = 0.5 * sssColor * (1.0 - g) * (nDotL / PI);
        float3 backSss  = 0.5 * sssColor * (1.0 + g) * (nDotLBack / PI) * sssScale * sssThickAtten;
        diffDirect = lerp(diffDirect, (1.0 - metalness) * (frontSss / max(nDotL, 1e-4)), sssW);
        // Backlit IBL transmission: combine soft hemispherical back-sky irradiance with forward-scattered
        // mid-mip HDRI transmission along the view ray (-V) so an EXR sun behind thin leaves glows through.
        float3 backHemisphere = samplePrefiltered(-N, uEnvParams.y);
        float3 transDir = normalize(lerp(-V, -N, 0.25));
        float transLod = lerp(uEnvParams.y * 0.45, uEnvParams.y * 0.15, saturate(g * 0.5 + 0.5));
        float viewAlign = sqrt(saturate(dot(V, N)));
        float3 backForward = samplePrefiltered(transDir, transLod) * viewAlign;
        float3 backEnv = backHemisphere * 0.45 + backForward * 0.85;
        float3 backIbl = (1.0 - fIbl) * (1.0 - metalness) * sssW * (0.5 * (1.0 + g)) * sssColor * backEnv * sssScale * sssThickAtten;
        color = (diffDirect + specDirect) * keyRadiance * nDotL
              + (1.0 - metalness) * sssW * backSss * keyRad
              + diffIbl * lerp(1.0, 0.5 * (1.0 - g), sssW) + backIbl + specIbl + retroIbl;
    } else {
        color = (diffDirect + specDirect) * keyRadiance * nDotL + diffIbl + specIbl + retroIbl;
        if (sssW > 0.001 && sssScale > 0.001) {
            // Thick subsurface wrap-diffuse + backlit scatter scaled by subsurface_scale
            float wrapW = clamp(0.35 + 0.25 * log2(1.0 + sssScale), 0.05, 1.0);
            float wrapNdotL = saturate((dot(N, L) + wrapW) / (1.0 + wrapW));
            float backScatter = pow(saturate(dot(V, -L + N * 0.35)), 3.0) * 0.5 * min(sssScale, 4.0) * sssThickAtten;
            float3 thickSss = (1.0 - metalness) * (sssColor / PI) * (wrapNdotL * 0.65 + backScatter) * keyRad;
            float3 backEnvThick = samplePrefiltered(normalize(lerp(-V, -N, 0.35)), uEnvParams.y * 0.55) * 0.35 * min(sssScale, 2.0) * sssThickAtten;
            float3 thickIbl = (1.0 - fIbl) * (1.0 - metalness) * sssColor * (samplePrefiltered(bentN, uEnvParams.y) * ao + backEnvThick);
            color = lerp(color, specDirect * keyRadiance * nDotL + specIbl + thickSss + thickIbl, saturate(sssW * min(sssScale, 1.5)) * 0.85);
        }
    }

    // OpenPBR Transmission (dielectric glass refraction + Beer-Lambert tint + volumetric scatter + texture maps)
    float4 txSample = (!isBorder && ((texFlags3 & (1 | 2)) != 0))
        ? uTransmissionTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy) : float4(1.0, 1.0, 1.0, 1.0);
    float txW = clamp(((texFlags3 & 2) != 0) ? txSample.a : uTransmissionParams.x, 0.0, 1.0);
    if (txW > 0.001 && metalness < 0.999) {
        float eta = 1.0 / max(ior, 1.01);
        float3 Rtx = refract(-V, N, eta);
        if (dot(Rtx, Rtx) < 1e-4) Rtx = reflect(-V, N);
        float3 txTint = ((texFlags3 & 1) != 0) ? srgbToLinear(txSample.rgb) : srgbToLinear(uTransmissionColor.rgb);
        float txDepth = ((texFlags3 & 262144) != 0) ? (misc2Sample.b * max(uTransmissionParams.y, 1.0)) : uTransmissionParams.y;
        if (txDepth > 0.001) {
            txTint = pow(max(txTint, float3(1e-4, 1e-4, 1e-4)), 1.0 / max(txDepth, 0.05));
        }
        float3 txIbl = (1.0 - fIbl) * (1.0 - metalness) * txTint * samplePrefiltered(normalize(Rtx), roughness * uEnvParams.y);
        float3 txScat = ((texFlags3 & 4) != 0) ? srgbToLinear(txScatSample.rgb) : srgbToLinear(uTransmissionScatter.rgb);
        if (dot(txScat, txScat) > 1e-6) {
            float gTx = clamp(((texFlags3 & 524288) != 0) ? (misc2Sample.a * 2.0 - 1.0) : uTransmissionParams.z, -0.95, 0.95);
            float cosTheta = dot(V, -L);
            float denom = max(1.0 + gTx * gTx - 2.0 * gTx * cosTheta, 1e-3);
            float hgPhase = (1.0 - gTx * gTx) / (4.0 * PI * denom * sqrt(denom));
            txIbl += (1.0 - fIbl) * (1.0 - metalness) * txScat * (keyRad * clamp(hgPhase, 0.05, 4.0) + samplePrefiltered(N, uEnvParams.y) * 0.35);
        }
        float3 opaqueBody = diffDirect * keyRadiance * nDotL + diffIbl;
        color = (color - opaqueBody) + lerp(opaqueBody, txIbl, txW);
    }

    // Additional Three-Point Lights (Fill Light & Rim/Back Light)
    for (int li = 0; li < 2; ++li) {
        float4 lDirInt = (li == 0) ? uFillDirIntensity : uRimDirIntensity;
        float3 lCol = (li == 0) ? uFillColor.rgb : uRimColor.rgb;
        if (lDirInt.w <= 0.001) continue;
        float3 L2 = normalize(lDirInt.xyz);
        float3 rad2 = lCol * lDirInt.w;
        float nDotL2 = max(dot(N, L2), 0.0);
        if (nDotL2 > 0.0) {
            float3 H2 = normalize(V + L2);
            float nDotH2 = max(dot(N, H2), 0.0);
            float hDotV2 = max(dot(H2, V), 0.0);
            float a2 = roughness * roughness;
            float D2 = dGgx(nDotH2, a2);
            float G2 = gSmith(nDotV, nDotL2, roughness);
            float3 F2 = fresnelSchlick(hDotV2, F0);
            float3 spec2 = (D2 * G2 * F2) / max(4.0 * nDotV * nDotL2, 1e-4);
            float3 diff2 = (1.0 - F2) * (1.0 - metalness) * (baseColor / PI);
            color += (diff2 + spec2) * rad2 * nDotL2;
        }
        if (sssW > 0.001 && sssScale > 0.001 && uSubsurfaceParams.x > 0.5) {
            float g2 = sssAnisoEff;
            float nDotLBack2 = max(dot(-N, L2), 0.0);
            float3 backSss2 = 0.5 * sssColor * (1.0 + g2) * (nDotLBack2 / PI) * sssScale * sssThickAtten;
            color += (1.0 - metalness) * sssW * backSss2 * rad2;
        }
    }

    // Distortion (screen-space heat-haze / refraction offset field packed in uBentNormalTex.ba)
    float distStr = max(uTransmissionColor.w, 0.0);
    if (distStr > 0.001 && !isBorder) {
        float2 distRg = uBentNormalTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy).ba * 2.0 - 1.0;
        float2 distOff = distRg * distStr;
        float distMag = saturate(length(distOff) * 0.75);
        if (distMag > 0.001) {
            float3 distDir = normalize(-V + T * distOff.x * 0.45 + B * distOff.y * 0.45);
            float3 distBg = samplePrefiltered(distDir, 0.0);
            color = lerp(color, distBg + specDirect * keyRadiance * nDotL + specIbl, distMag);
        }
    }

    // Coat layer (OpenPBR A5: supports coat_weight, coat_roughness, and geometry_coat_normal maps!)
    float4 coatSample = isBorder ? float4(0.5, 0.5, 0.1, 1.0) : uCoatTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy);
    float3 coatEmissionTransmittance = float3(1.0, 1.0, 1.0);
    float coatW = clamp(((texFlags2 & 256) != 0) ? coatSample.a : uCoatParams.x, 0.0, 1.0);
    if (coatW > 0.001) {
        float3 coatN = N;
        if ((texFlags2 & 64) != 0 && !isBorder) {
            float2 cxy = coatSample.rg * 2.0 - 1.0;
            float cz = sqrt(max(1.0 - dot(cxy, cxy), 0.0));
            coatN = normalize(T * cxy.x + B * cxy.y + geomN * cz);
        }
        float cNdotV = max(dot(coatN, V), 1e-4);
        float cNdotL = max(dot(coatN, L), 0.0);
        float cNdotH = max(dot(coatN, H), 0.0);
        float coatRough = clamp(((texFlags2 & 128) != 0) ? coatSample.b : uCoatParams.y, 0.025, 1.0);
        float coatIor = max(((texFlags3 & 65536) != 0) ? lerp(1.0, 3.0, misc2Sample.r) : uCoatParams.z, 1.0);
        float coatF0 = pow((coatIor - 1.0) / (coatIor + 1.0), 2.0);
        float coatF = coatF0 + (1.0 - coatF0) * pow(1.0 - vDotH, 5.0);
        float coatA = coatRough * coatRough;
        float coatD = dGgx(cNdotH, coatA);
        float4 coatColSample = (!isBorder && ((texFlags3 & (16 | 32)) != 0))
            ? uCoatColorTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy) : float4(1.0, 1.0, 1.0, 0.0);
        float coatAniso = clamp(((texFlags3 & 32) != 0) ? coatColSample.a : uTransmissionParams.w, 0.0, 0.98);
        if (coatAniso > 0.001) {
            float cAspect = sqrt(1.0 - 0.9 * coatAniso);
            float cAx = max(coatA / cAspect, 0.001);
            float cAy = max(coatA * cAspect, 0.001);
            float3 cTa = normalize(T - coatN * dot(T, coatN));
            float3 cBa = normalize(cross(coatN, cTa));
            float hT = dot(H, cTa);
            float hB = dot(H, cBa);
            float dA = (hT * hT) / (cAx * cAx) + (hB * hB) / (cAy * cAy) + cNdotH * cNdotH;
            coatD = 1.0 / max(PI * cAx * cAy * dA * dA, 1e-5);
        }
        float coatG = gSmith(cNdotV, cNdotL, coatRough);
        float coatSpec = (coatD * coatG * coatF) / max(4.0 * cNdotV * cNdotL, 1e-4);
        float3 coatBaseCol = ((texFlags3 & 16) != 0) ? srgbToLinear(coatColSample.rgb) : srgbToLinear(uCoatColorAbs.rgb);
        float coatDark = ((texFlags3 & 131072) != 0) ? misc2Sample.g : uCoatParams.w;
        float3 coatTint = pow(max(coatBaseCol, 1e-4), uCoatColorAbs.w);
        float3 coatTrans = lerp(float3(1.0, 1.0, 1.0), coatTint * (1.0 - 0.25 * coatDark), coatW);
        coatEmissionTransmittance *= coatTrans;
        color *= coatTrans;
        float2 coatBrdf = uBrdfLutTex.SampleLevel(uLinearClamp, float2(cNdotV, coatRough), 0.0).rg;
        float3 coatIbl = samplePrefiltered(reflect(-V, coatN), coatRough * uEnvParams.y) * (coatF0 * coatBrdf.x + coatBrdf.y);
        color += coatW * (coatSpec * keyRadiance * cNdotL + coatIbl);
    }

    // Fuzz layer (OpenPBR fuzz_weight / fuzz_color / fuzz_roughness + texture maps)
    float fuzzW = clamp(((texFlags2 & 512) != 0) ? sfxSample.r : uFilmFuzzWeights.x, 0.0, 1.0);
    if (fuzzW > 0.001) {
        float4 fuzzSample = (!isBorder && ((texFlags3 & (64 | 128)) != 0))
            ? uFuzzColorTex.SampleGrad(uLinearClamp, uv, uvDdx, uvDdy) : float4(1.0, 1.0, 1.0, 0.5);
        float fuzzRough = clamp(((texFlags3 & 128) != 0) ? fuzzSample.a : uFuzzColorRough.w, 0.0, 1.0);
        float grazing = pow(1.0 - nDotV, lerp(5.0, 1.5, fuzzRough));
        float3 fuzzCol = ((texFlags3 & 64) != 0) ? srgbToLinear(fuzzSample.rgb) : srgbToLinear(uFuzzColorRough.rgb);
        color = color * (1.0 - fuzzW * grazing * 0.5) + fuzzW * grazing * fuzzCol * (keyRadiance * nDotL + samplePrefiltered(N, uEnvParams.y));
    }

    // Fresnel Rim lighting (FO4 custom extension: Emissive / Lit / Lit Rim + fresnel_rim_mask map + opacity falloff)
    float rimInt = max(uCustomEffects1.y, 0.0) * (((customFlags & 128) != 0) ? extraM.a : 1.0);
    float rimOpFalloff = clamp(uSubsurfaceExtra.z, 0.0, 1.0);
    if (rimInt > 0.001 || rimOpFalloff > 0.001) {
        float3 rimN = ((customFlags & 1) != 0) ? N : geomN;
        float rimNdotV = saturate(dot(rimN, V));
        float rimF = pow(1.0 - rimNdotV, max(uCustomEffects1.z, 0.05));
        float rimT = smoothstep(uFresnelRimColor0.w, max(uFresnelRimColor1.w, uFresnelRimColor0.w + 1e-4), rimF);
        if (rimInt > 0.001) {
            float3 rimCol = lerp(srgbToLinear(uFresnelRimColor0.rgb), srgbToLinear(uFresnelRimColor1.rgb), rimT);
            int rimMode = (customFlags >> 1) & 3;
            if (rimMode == 0) {
                color += rimCol * rimInt * rimT;
            } else if (rimMode == 1) {
                color += rimCol * rimInt * rimT * (keyRadiance * nDotL + samplePrefiltered(rimN, uEnvParams.y));
            } else {
                color += rimCol * rimInt * rimT * keyRadiance * nDotL;
            }
        }
        if (rimOpFalloff > 0.001) {
            opacity *= lerp(1.0, rimT, rimOpFalloff);
            outAlpha = (alphaMode == 2 || alphaMode == 3 || alphaMode == 4) ? opacity : outAlpha;
        }
    }

    // Emission tinted by coat transmittance (OpenPBR A5)
    color += emissive * coatEmissionTransmittance;

    const int tmOp = int(uFlags1.w + 0.5);
    float3 tmCol = tonemap(color, uCameraPos.w, tmOp);
    if (alphaMode == 3) {
        // Premultiplied: body premultiplied by opacity, preserving bright highlights
        return float4(tmCol * opacity, opacity);
    }
    if (alphaMode == 5) {
        // Multiply: lerp from neutral white (1.0) toward surface color by opacity.
        // (Never on the glare HDR target: the renderer keeps glare off for Multiply and Additive,
        // whose display-space blends have no faithful equivalent in light before the curve.)
        return float4(lerp(float3(1.0, 1.0, 1.0), tmCol, opacity), 1.0);
    }
    return float4(tmCol, outAlpha);
}
