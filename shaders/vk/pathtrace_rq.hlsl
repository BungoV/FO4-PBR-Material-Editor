// Vulkan 1.2 Hardware Ray Query Compute Path Tracer (OpenPBR 1.1.1)

[[vk::push_constant]] struct PtPush {
    float4x4 uInvViewProj;
    uint width;
    uint height;
    uint sampleIndex;
    uint backgroundMode;
    uint maxBounces;
    float fireflyClamp;
    uint drawGround;
    uint groundColorRgba;
    float groundScale;
} pc;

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
    float4 uParallaxParams;
    float4 uRmaosMapMask;
    float4 uStateTint;
    float4 uStateCoatColor;
    float4 uStateParams;
    float4 uStateGlowColor;
    float4 uSubsurfaceBaseShape;
    float4 uCustomEffects0;
    float4 uCustomEffects1;
    float4 uFresnelRimColor0;
    float4 uFresnelRimColor1;
    float4 uTintColorR;
    float4 uTintColorG;
    float4 uTintColorB;
    float4 uTintColorA;
    float4 uDetailBentParams;
    float4 uSubsurfaceExtra;
    float4 uTransmissionParams;
    float4 uTransmissionColor;
    float4 uTransmissionScatter;
    float4 uSurfaceDataExtra;
    float4 uPreviewExtra;
    float4 uFillDirIntensity;
    float4 uFillColor;
    float4 uRimDirIntensity;
    float4 uRimColor;
    float4 uUvTransform;
    float4 uUvAnimExtra;
};

struct PtVertex {
    float3 pos;
    float3 normal;
    float2 uv0;
    float4 tangent;
    float4 color;
};

[[vk::binding(1, 0)]] RaytracingAccelerationStructure uSceneTlas;
[[vk::binding(2, 0)]] StructuredBuffer<float4> uVertexData;
[[vk::binding(3, 0)]] StructuredBuffer<uint> uIndices;

PtVertex fetchVertex(uint idx) {
    float4 d0 = uVertexData[idx * 4u + 0u];
    float4 d1 = uVertexData[idx * 4u + 1u];
    float4 d2 = uVertexData[idx * 4u + 2u];
    float4 d3 = uVertexData[idx * 4u + 3u];
    PtVertex v;
    v.pos = d0.xyz;
    v.normal = float3(d0.w, d1.xy);
    v.uv0 = d1.zw;
    v.tangent = d2;
    v.color = d3;
    return v;
}
[[vk::binding(4, 0)]] Texture2D<float4> uBaseTex;
[[vk::binding(5, 0)]] Texture2D<float4> uNormalTex;
[[vk::binding(6, 0)]] Texture2D<float4> uRmaosTex;
[[vk::binding(7, 0)]] Texture2D<float4> uEmissiveTex;
[[vk::binding(8, 0)]] Texture2D<float4> uSpecColorTex;
[[vk::binding(9, 0)]] TextureCube<float4> uEnvTex;
[[vk::binding(10, 0)]] SamplerState uLinearWrap;
[[vk::binding(11, 0)]] SamplerState uLinearClamp;
[[vk::binding(12, 0)]] RWTexture2D<float4> uAccumImg;
[[vk::image_format("rgba8")]] [[vk::binding(13, 0)]] RWTexture2D<float4> uOutImg;
[[vk::binding(14, 0)]] Texture2D<float4> uSubsurfaceTex;
[[vk::binding(15, 0)]] Texture2D<float4> uCoatTex;
[[vk::binding(16, 0)]] Texture2D<float4> uSurfaceFxTex;
[[vk::binding(17, 0)]] Texture2D<float4> uTintMaskTex;
[[vk::binding(18, 0)]] Texture2D<float4> uDetailNormalTex;
[[vk::binding(19, 0)]] Texture2D<float4> uBentNormalTex;
[[vk::binding(20, 0)]] Texture2D<float4> uExtraMasksTex;
[[vk::binding(21, 0)]] RWTexture2D<float4> uAlbedoImg;
[[vk::binding(22, 0)]] RWTexture2D<float4> uNormalImg;
[[vk::binding(23, 0)]] Texture2D<float4> uHeightTex;
[[vk::binding(24, 0)]] Texture2D<float4> uTransmissionTex;
[[vk::binding(25, 0)]] Texture2D<float4> uTxScatterTex;
[[vk::binding(26, 0)]] Texture2D<float4> uCoatColorTex;
[[vk::binding(27, 0)]] Texture2D<float4> uFuzzColorTex;
[[vk::binding(28, 0)]] Texture2D<float4> uSssParamsTex;
[[vk::binding(29, 0)]] Texture2D<float4> uMiscParamsTex;
[[vk::binding(30, 0)]] Texture2D<float4> uMiscParams2Tex;
[[vk::binding(31, 0)]] StructuredBuffer<float> uEnvCdf;

static const float PI = 3.14159265359;
static const uint ENV_CDF_W = 256u;
static const uint ENV_CDF_H = 128u;

uint pcgHash(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float rand01(inout uint rng) {
    return float(pcgHash(rng)) / 4294967296.0;
}

float ignNoise(uint2 p, uint seed) {
    float2 q = float2(p) + float2(float(seed) * 5.588238, float(seed) * 11.176476);
    return frac(52.9829189 * frac(dot(q, float2(0.06711056, 0.00583715))));
}

float2 r2Blue2D(uint2 pix, uint sampleIdx, uint dimOffset) {
    // Roberts R2 low-discrepancy sequence with per-pixel IGN Cranley-Patterson rotation
    const float a1 = 0.75487766624669276;
    const float a2 = 0.56984029099805327;
    float n = float(sampleIdx + 1u);
    float2 ld = frac(float2(a1 * n, a2 * n));
    float2 shift = float2(ignNoise(pix, dimOffset * 2u), ignNoise(pix, dimOffset * 2u + 1u));
    return frac(ld + shift);
}

float powerHeuristic(float pdfA, float pdfB) {
    float a2 = pdfA * pdfA;
    float b2 = pdfB * pdfB;
    return a2 / max(a2 + b2, 1e-12);
}

float3 srgbToLinear(float3 c) { return pow(max(c, 0.0), 2.2); }

float3 rotateY(float3 v, float angle) {
    float c = cos(angle), s = sin(angle);
    return float3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

float3 worldDirToCube(float3 dir) {
    float3 r = rotateY(dir, uEnvParams.x);
    return normalize(float3(r.x, r.z, -r.y));
}

float3 cubeDirToWorld(float3 cubeDir) {
    float3 r = float3(cubeDir.x, -cubeDir.z, cubeDir.y);
    return normalize(rotateY(r, -uEnvParams.x));
}

float3 sampleEnv(float3 dir, float lod) {
    float3 r = rotateY(dir, uEnvParams.x);
    float3 cubeDir = float3(r.x, r.z, -r.y);
    return uEnvTex.SampleLevel(uLinearClamp, cubeDir, lod).rgb * uKeyColor.w;
}

float envImportancePdf(float3 worldDir) {
    if (uEnvCdf[0] <= 0.0) return 0.0;
    float3 cd = worldDirToCube(worldDir);
    float phi = atan2(cd.z, cd.x);
    if (phi < 0.0) phi += 2.0 * PI;
    float u = saturate(phi / (2.0 * PI));
    float theta = acos(clamp(cd.y, -1.0, 1.0));
    float v = saturate(theta / PI);
    uint y = min(uint(v * float(ENV_CDF_H)), ENV_CDF_H - 1u);
    uint x = min(uint(u * float(ENV_CDF_W)), ENV_CDF_W - 1u);
    float pRow = max(uEnvCdf[1u + y] - ((y > 0u) ? uEnvCdf[y] : 0.0), 0.0);
    uint rowOff = 1u + ENV_CDF_H + y * ENV_CDF_W;
    float pCol = max(uEnvCdf[rowOff + x] - ((x > 0u) ? uEnvCdf[rowOff + x - 1u] : 0.0), 0.0);
    float sinTheta = max(sin(theta), 1e-4);
    return (pRow * pCol * float(ENV_CDF_W * ENV_CDF_H)) / (2.0 * PI * PI * sinTheta);
}

void sampleEnvImportance(float2 xi, out float3 outDir, out float outPdf) {
    uint lo = 0u, hi = ENV_CDF_H - 1u;
    [unroll]
    for (int i = 0; i < 7; ++i) {
        uint mid = (lo + hi) >> 1u;
        if (uEnvCdf[1u + mid] < xi.y) lo = mid + 1u;
        else hi = mid;
    }
    uint y = lo;
    float rowPrev = (y > 0u) ? uEnvCdf[y] : 0.0;
    float pRow = max(uEnvCdf[1u + y] - rowPrev, 0.0);
    float dv = (pRow > 1e-8) ? saturate((xi.y - rowPrev) / pRow) : 0.5;

    uint rowOff = 1u + ENV_CDF_H + y * ENV_CDF_W;
    lo = 0u; hi = ENV_CDF_W - 1u;
    [unroll]
    for (int j = 0; j < 8; ++j) {
        uint mid = (lo + hi) >> 1u;
        if (uEnvCdf[rowOff + mid] < xi.x) lo = mid + 1u;
        else hi = mid;
    }
    uint x = lo;
    float colPrev = (x > 0u) ? uEnvCdf[rowOff + x - 1u] : 0.0;
    float pCol = max(uEnvCdf[rowOff + x] - colPrev, 0.0);
    float du = (pCol > 1e-8) ? saturate((xi.x - colPrev) / pCol) : 0.5;

    float u = (float(x) + du) / float(ENV_CDF_W);
    float v = (float(y) + dv) / float(ENV_CDF_H);
    float phi = u * 2.0 * PI;
    float theta = v * PI;
    float sinTheta = sin(theta);
    float3 cubeDir = float3(sinTheta * cos(phi), cos(theta), sinTheta * sin(phi));
    outDir = cubeDirToWorld(cubeDir);
    outPdf = (pRow * pCol * float(ENV_CDF_W * ENV_CDF_H)) / max(2.0 * PI * PI * sinTheta, 1e-6);
}

void buildOrthonormalBasis(float3 n, out float3 t, out float3 b) {
    float3 up = abs(n.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float3 sampleCosineHemisphereU(float3 n, float2 u) {
    float r = sqrt(u.x);
    float phi = 2.0 * PI * u.y;
    float3 t, b;
    buildOrthonormalBasis(n, t, b);
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(1.0 - u.x, 0.0)));
}

float3 sampleCosineHemisphere(float3 n, inout uint rng) {
    return sampleCosineHemisphereU(n, float2(rand01(rng), rand01(rng)));
}

float3 sampleGgxHalfVectorU(float3 n, float roughness, float2 u) {
    float a = max(roughness * roughness, 0.002);
    float phi = 2.0 * PI * u.x;
    float cosTheta = sqrt((1.0 - u.y) / max(1.0 + (a * a - 1.0) * u.y, 1e-6));
    float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
    float3 t, b;
    buildOrthonormalBasis(n, t, b);
    return normalize(t * (sinTheta * cos(phi)) + b * (sinTheta * sin(phi)) + n * cosTheta);
}

float3 sampleGgxHalfVector(float3 n, float roughness, inout uint rng) {
    return sampleGgxHalfVectorU(n, roughness, float2(rand01(rng), rand01(rng)));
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
    return (nDotV / max(nDotV * (1.0 - k) + k, 1e-6)) * (nDotL / max(nDotL * (1.0 - k) + k, 1e-6));
}

float3 fresnelSchlick(float cosTheta, float3 f0) {
    return f0 + (1.0 - f0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

float3 fresnelF82(float cosTheta, float3 f0, float3 f82Tint) {
    float mu = clamp(cosTheta, 0.0, 1.0);
    float mu5 = pow(1.0 - mu, 5.0);
    float3 fSchlick = f0 + (1.0 - f0) * mu5;
    static const float muBar = 1.0 / 7.0;
    float denom = muBar * pow(1.0 - muBar, 6.0);
    float3 b = (f0 + (1.0 - f0) * pow(1.0 - muBar, 5.0)) * (1.0 - f82Tint) / max(denom, 1e-5);
    return clamp(fSchlick - b * mu * pow(1.0 - mu, 6.0), 0.0, 1.0);
}

float2 transformUv(float2 uv0) {
    float2 c = uv0 - 0.5;
    float rc = cos(uUvAnimExtra.x), rs = sin(uUvAnimExtra.x);
    float2 r = float2(c.x * rc - c.y * rs, c.x * rs + c.y * rc) + 0.5;
    return r * max(uUvTransform.xy, float2(0.01, 0.01)) + uUvTransform.zw;
}

float applyAddress1D(float c, int mode, out bool outOfBorder) {
    outOfBorder = false;
    if (mode == 1) { float t = frac(c * 0.5) * 2.0; return (t > 1.0) ? (2.0 - t) : t; }
    if (mode == 2) return clamp(c, 0.0, 1.0);
    if (mode == 3) { outOfBorder = (c < 0.0 || c > 1.0); return clamp(c, 0.0, 1.0); }
    if (mode == 4) return clamp(abs(c), 0.0, 1.0);
    return frac(c);
}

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
    float2 stepUv = deltaUv * 0.5;
    float stepD = layerDepth * 0.5;
    [unroll]
    for (int j = 0; j < 4; ++j) {
        if (curLayer < curH) { curUv -= stepUv; curLayer += stepD; }
        else { curUv += stepUv; curLayer -= stepD; }
        curH = 1.0 - sampleHeightVal(curUv, hFlags);
        stepUv *= 0.5;
        stepD *= 0.5;
    }
    return curUv;
}

float3 thinFilmColor(float noV, float thickness, float ior) {
    float phase = (1.0 - noV) * ior * 3.0 + thickness * 6.0;
    return 0.5 + 0.5 * cos(6.2831853 * (float3(0.0, 0.333, 0.667) + phase));
}

#include "gt7_tonemap.hlsli"

float3 tonemap(float3 c, float exposure, int op) {
    c *= exp2(exposure);
    if (op == 0) {
        c = (c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14);
    } else if (op == 1) {
        float3x3 m = float3x3(
            0.84247906, 0.07843360, 0.07922375,
            0.04232824, 0.87846864, 0.07916613,
            0.04237565, 0.07843360, 0.87914297);
        c = mul(m, max(c, 1e-6));
        c = clamp((log2(c) + 12.47393) / 16.5, 0.0, 1.0);
        float3 x2 = c * c;
        float3 x4 = x2 * x2;
        c = 15.5 * x4 * x2 - 40.14 * x4 * c + 31.96 * x4 - 6.868 * x2 * c + 0.4298 * x2 + 0.1191 * c - 0.00232;
        return clamp(c, 0.0, 1.0);
    } else if (op == 2) {
        c = c / (c + 1.0);
    } else if (op == 4) {
        c = gt7ToneMapSdrLinear(c);
    } else {
        c = clamp(c, 0.0, 1.0);
    }
    return pow(max(c, 0.0), 1.0 / 2.2);
}

bool alphaTestPass(uint prim, float2 bary, uint2 pixCoord, bool isShadowRay, inout uint rng) {
    int alphaField = int(uViewportSize.w + 0.5);
    int alphaMode = alphaField & 7;
    int texFlags2 = int(uSubsurfaceBaseShape.w + 0.5);
    if (alphaMode == 0) return true;
    float alpha = uBaseTintOpacity.w * uUvAnimExtra.w;
    if ((texFlags2 & 4) != 0) {
        float w0 = 1.0 - bary.x - bary.y;
        PtVertex v0 = fetchVertex(uIndices[prim * 3u + 0u]);
        PtVertex v1 = fetchVertex(uIndices[prim * 3u + 1u]);
        PtVertex v2 = fetchVertex(uIndices[prim * 3u + 2u]);
        float2 rawUv = transformUv(v0.uv0 * w0 + v1.uv0 * bary.x + v2.uv0 * bary.y);
        int hFlags = int(uParallaxParams.w + 0.5);
        int addrU = (hFlags >> 3) & 7;
        int addrV = (hFlags >> 6) & 7;
        int flatTiles = (hFlags >> 9) & 15;
        if (flatTiles > 0) rawUv *= float(flatTiles);
        bool borderU = false, borderV = false;
        float2 uv = float2(applyAddress1D(rawUv.x, addrU, borderU), applyAddress1D(rawUv.y, addrV, borderV));
        bool isBorder = borderU || borderV;
        alpha = (isBorder ? 1.0 : uBaseTex.SampleLevel(uLinearClamp, uv, 0.0).a) * uUvAnimExtra.w;
    }
    alpha = saturate(alpha);
    if (alphaMode >= 2) {
        if (isShadowRay) return rand01(rng) < alpha;
        return alpha > 0.001;
    }
    if ((alphaField & 8) != 0) {
        static const float kBayer4[16] = {
             0.0/16.0,  8.0/16.0,  2.0/16.0, 10.0/16.0,
            12.0/16.0,  4.0/16.0, 14.0/16.0,  6.0/16.0,
             3.0/16.0, 11.0/16.0,  1.0/16.0,  9.0/16.0,
            15.0/16.0,  7.0/16.0, 13.0/16.0,  5.0/16.0
        };
        uint2 p4 = pixCoord & 3u;
        float bayer = kBayer4[p4.y * 4u + p4.x] + (0.5 / 16.0);
        return alpha >= bayer;
    }
    return alpha >= uViewportSize.z;
}

bool traceShadowRay(float3 origin, float3 dir, uint2 pixCoord, inout uint rng) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = 0.0015;
    ray.TMax = 100.0;
    RayQuery<RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> sq;
    sq.TraceRayInline(uSceneTlas, RAY_FLAG_NONE, 0xFF, ray);
    while (sq.Proceed()) {
        if (sq.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            if (alphaTestPass(sq.CandidatePrimitiveIndex(), sq.CandidateTriangleBarycentrics(), pixCoord, true, rng)) {
                sq.CommitNonOpaqueTriangleHit();
                sq.Abort();
                break;
            }
        }
    }
    return sq.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= pc.width || id.y >= pc.height) return;

    uint rng = (id.x + id.y * pc.width) * 1664525u + pc.sampleIndex * 1013904223u + 374761393u;
    float2 jitter = r2Blue2D(id.xy, pc.sampleIndex, 0u);
    float2 uv = (float2(id.xy) + jitter) / float2(pc.width, pc.height);
    // Match negative-height Vulkan raster viewport (Y=0 at top -> NDC Y=+1)
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);

    float4 pNear = mul(pc.uInvViewProj, float4(ndc, 0.0, 1.0));
    float4 pFar  = mul(pc.uInvViewProj, float4(ndc, 1.0, 1.0));
    float3 ro = pNear.xyz / pNear.w;
    float3 rd = normalize((pFar.xyz / pFar.w) - ro);

    float3 radiance = float3(0.0, 0.0, 0.0);
    float3 throughput = float3(1.0, 1.0, 1.0);
    float4 firstAlbedo = float4(1.0, 1.0, 1.0, 0.0);
    float4 firstNormalDepth = float4(0.0, 0.0, 0.0, 0.0);
    bool recordedFirst = false;
    bool prevSssTransmit = false;
    bool isDisplayBg = false;
    float prevBsdfPdf = 0.0;
    bool prevWasEnvMis = false;
    bool envMisActive = (uEnvCdf[0] > 0.0 && uKeyColor.w > 0.001);
    float3x3 nMat = (float3x3)uModel;
    uint bounces = max(pc.maxBounces, 1u);
    uint transparentSteps = 0u;
    static const uint kMaxTransparentSteps = 16u;

    for (uint bounce = 0; bounce < bounces; ++bounce) {
        RayDesc ray;
        ray.Origin = ro;
        ray.Direction = rd;
        ray.TMin = (bounce == 0u) ? 0.0005 : 0.0015;
        ray.TMax = 1000.0;

        RayQuery<RAY_FLAG_NONE> q;
        q.TraceRayInline(uSceneTlas, RAY_FLAG_NONE, 0xFF, ray);
        while (q.Proceed()) {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
                if (alphaTestPass(q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), id.xy, false, rng)) {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
        }

        bool hitMesh = (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT);
        float meshT = hitMesh ? q.CommittedRayT() : 1e30;

        // Analytical studio ground plane intersection (y = -1.002, matching raster ground plane)
        bool hitGround = false;
        float groundT = 1e30;
        if (pc.drawGround != 0u && abs(rd.y) > 1e-5) {
            float tg = (-1.002 - ro.y) / rd.y;
            if (tg > ray.TMin && tg < meshT) {
                float3 gp = ro + rd * tg;
                float gHalf = 5.0 * max(pc.groundScale, 0.1);
                if (abs(gp.x) <= gHalf && abs(gp.z) <= gHalf) {
                    hitGround = true;
                    groundT = tg;
                }
            }
        }

        if (!hitMesh && !hitGround) {
            if (bounce == 0u && pc.backgroundMode >= 1u && pc.backgroundMode <= 5u) {
                isDisplayBg = true;
                float2 uvC = (float2(id.xy) + 0.5) / float2(pc.width, pc.height);
                float2 ndcC = float2(uvC.x * 2.0 - 1.0, 1.0 - uvC.y * 2.0);
                float3 bgCol = float3(0.145, 0.145, 0.148);
                if (pc.backgroundMode == 5u) {
                    // UV-aligned power-of-two subdividing checkerboard for 2D view (matches background.hlsl)
                    float4 wp   = mul(pc.uInvViewProj, float4(ndcC, 0.0, 1.0));
                    float4 wpDx = mul(pc.uInvViewProj, float4(ndcC + float2(2.0 / float(pc.width), 0.0), 0.0, 1.0));
                    float4 wpDy = mul(pc.uInvViewProj, float4(ndcC + float2(0.0, -2.0 / float(pc.height)), 0.0, 1.0));
                    float2 uv0  = (wp.xy   / max(abs(wp.w),   1e-5)) * 0.5 + 0.5;
                    float2 uvDx = (wpDx.xy / max(abs(wpDx.w), 1e-5)) * 0.5 + 0.5;
                    float2 uvDy = (wpDy.xy / max(abs(wpDy.w), 1e-5)) * 0.5 + 0.5;
                    float uvPerPx = max(length(uvDx - uv0), length(uvDy - uv0));
                    float stepUv = exp2(floor(log2(max(uvPerPx * 16.0, 1e-6))));
                    int2 cell = int2(floor(uv0 / stepUv));
                    bool odd = ((cell.x + cell.y) & 1) != 0;
                    bgCol = odd ? float3(38.0 / 255.0, 40.0 / 255.0, 44.0 / 255.0)
                                : float3(31.0 / 255.0, 33.0 / 255.0, 36.0 / 255.0);
                } else if (pc.backgroundMode == 4u) {
                    // Static screen-space symmetric 16x16 checkerboard for 3D Checkerboard background
                    int2 cell = int2(floor((float2(id.xy) + 0.5 - float2(float(pc.width) * 0.5, float(pc.height) * 0.5)) / 16.0));
                    bool odd = ((cell.x + cell.y) & 1) != 0;
                    bgCol = odd ? float3(38.0 / 255.0, 40.0 / 255.0, 44.0 / 255.0)
                                : float3(31.0 / 255.0, 33.0 / 255.0, 36.0 / 255.0);
                } else if (pc.backgroundMode == 3u) {
                    float t = clamp(ndcC.y * 0.5 + 0.5, 0.0, 1.0);
                    bgCol = lerp(float3(0.10, 0.10, 0.105), float3(0.24, 0.24, 0.25), t);
                } else if (pc.backgroundMode == 2u) {
                    bgCol = float3(0.055, 0.055, 0.057);
                } else {
                    bgCol = float3(0.145, 0.145, 0.148);
                }
                radiance += throughput * bgCol;
            } else {
                if (bounce > 0u && prevWasEnvMis && prevBsdfPdf > 0.0) {
                    float3 envSample = sampleEnv(rd, 0.0);
                    float pdfEnv = envImportancePdf(rd);
                    float wMis = powerHeuristic(prevBsdfPdf, pdfEnv);
                    float cap = max(pc.fireflyClamp * 4.0, 32.0);
                    radiance += throughput * min(envSample * wMis, float3(cap, cap, cap));
                } else {
                    float envLod = (bounce == 0u) ? 0.0 : (prevSssTransmit ? 1.5 : ((uPreviewExtra.z > 0.001 && bounce == 1u) ? 0.0 : (bounce == 1u ? 1.0 : 2.0)));
                    float3 envSample = sampleEnv(rd, envLod);
                    if (bounce > 0u) {
                        float cap = prevSssTransmit
                            ? max(pc.fireflyClamp * 2.0, 24.0 * uKeyColor.w)
                            : ((uPreviewExtra.z > 0.001 && !envMisActive)
                                ? max(6.0 * uKeyColor.w, 1.0)
                                : ((bounce == 1u) ? max(pc.fireflyClamp * 4.0, 32.0) : max(pc.fireflyClamp, 8.0)));
                        envSample = min(envSample, float3(cap, cap, cap));
                    }
                    radiance += throughput * envSample;
                }
            }
            break;
        }

        if (hitGround) {
            float3 gPos = ro + rd * groundT;
            float3 gN = (rd.y < 0.0) ? float3(0.0, 1.0, 0.0) : float3(0.0, -1.0, 0.0);
            float3 gSrgb = float3(
                float(pc.groundColorRgba & 255u) / 255.0,
                float((pc.groundColorRgba >> 8u) & 255u) / 255.0,
                float((pc.groundColorRgba >> 16u) & 255u) / 255.0);
            float3 gAlbedo = srgbToLinear(gSrgb);
            if (!recordedFirst) {
                firstAlbedo = float4(max(gAlbedo, float3(0.03, 0.03, 0.03)), 1.0);
                firstNormalDepth = float4(gN, groundT);
                recordedFirst = true;
            }
            for (int gLi = 0; gLi < 3; ++gLi) {
                float4 gLightDirInt = (gLi == 0) ? uKeyDirIntensity : ((gLi == 1) ? uFillDirIntensity : uRimDirIntensity);
                float3 gLightCol = (gLi == 0) ? uKeyColor.rgb : ((gLi == 1) ? uFillColor.rgb : uRimColor.rgb);
                float gInt = (gLi == 0 && gLightDirInt.w <= 0.001) ? (envMisActive ? 0.0 : uPreviewExtra.z) : gLightDirInt.w;
                if (gInt <= 0.001) continue;
                float3 L = normalize(gLightDirInt.xyz);
                float3 lt, lb;
                buildOrthonormalBasis(L, lt, lb);
                float rSun = (gLi == 0 ? 0.035 : 0.09) * sqrt(rand01(rng));
                float phiSun = 2.0 * PI * rand01(rng);
                float3 Ljit = normalize(L + (lt * cos(phiSun) + lb * sin(phiSun)) * rSun);
                float nDotL = max(dot(gN, Ljit), 0.0);
                if (nDotL > 0.0 && traceShadowRay(gPos + gN * 0.002, Ljit, id.xy, rng)) {
                    radiance += throughput * (gAlbedo / PI) * (gLightCol * gInt) * nDotL;
                }
            }
            if (envMisActive) {
                float3 Lenv;
                float pdfEnv;
                sampleEnvImportance(r2Blue2D(id.xy, pc.sampleIndex, 1u + bounce * 3u), Lenv, pdfEnv);
                float nDotL = max(dot(gN, Lenv), 0.0);
                if (nDotL > 0.0 && pdfEnv > 1e-6 && traceShadowRay(gPos + gN * 0.002, Lenv, id.xy, rng)) {
                    float pdfBsdf = nDotL / PI;
                    float wMis = (bounce + 1u >= bounces) ? 1.0 : powerHeuristic(pdfEnv, pdfBsdf);
                    float3 envRad = sampleEnv(Lenv, 0.0);
                    float cap = max(pc.fireflyClamp * 4.0, 32.0);
                    radiance += throughput * min((gAlbedo / PI) * envRad * (nDotL * wMis / pdfEnv), float3(cap, cap, cap));
                }
            }
            throughput *= gAlbedo;
            ro = gPos + gN * 0.002;
            rd = sampleCosineHemisphereU(gN, r2Blue2D(id.xy, pc.sampleIndex, 2u + bounce * 3u));
            prevBsdfPdf = max(dot(gN, rd), 1e-4) / PI;
            prevWasEnvMis = envMisActive;
            continue;
        }

        uint prim = q.CommittedPrimitiveIndex();
        float2 bary = q.CommittedTriangleBarycentrics();
        float w0 = 1.0 - bary.x - bary.y;
        float w1 = bary.x;
        float w2 = bary.y;

        PtVertex v0 = fetchVertex(uIndices[prim * 3u + 0u]);
        PtVertex v1 = fetchVertex(uIndices[prim * 3u + 1u]);
        PtVertex v2 = fetchVertex(uIndices[prim * 3u + 2u]);

        float3 localPos = v0.pos * w0 + v1.pos * w1 + v2.pos * w2;
        float3 hitPos = mul(uModel, float4(localPos, 1.0)).xyz;
        float2 rawUv = transformUv(v0.uv0 * w0 + v1.uv0 * w1 + v2.uv0 * w2);
        float3 geomN = normalize(mul(nMat, v0.normal * w0 + v1.normal * w1 + v2.normal * w2));
        float3 T = normalize(mul(nMat, v0.tangent.xyz * w0 + v1.tangent.xyz * w1 + v2.tangent.xyz * w2));
        float handedness = (v0.tangent.w >= 0.0) ? 1.0 : -1.0;
        bool frontFace = (dot(geomN, -rd) >= 0.0);
        if (!frontFace) geomN = -geomN;
        float3 B = normalize(cross(geomN, T) * handedness);

        int hFlags = int(uParallaxParams.w + 0.5);
        int addrU = (hFlags >> 3) & 7;
        int addrV = (hFlags >> 6) & 7;
        int flatTiles = (hFlags >> 9) & 15;
        if (flatTiles > 0) rawUv *= float(flatTiles);
        if (uParallaxParams.x > 0.5 && uParallaxParams.y > 0.0005 && bounce == 0u) {
            float3 viewTS = normalize(float3(dot(-rd, T), dot(-rd, B), dot(-rd, geomN)));
            rawUv = parallaxOcclusionMap(rawUv, viewTS, uParallaxParams.y, uParallaxParams.z, hFlags);
        }
        bool borderU = false, borderV = false;
        float2 hitUv = float2(applyAddress1D(rawUv.x, addrU, borderU), applyAddress1D(rawUv.y, addrV, borderV));
        bool isBorder = borderU || borderV;

        float3 N = geomN;
        if (uFlags0.y > 0.5 && !isBorder) {
            float2 nxy = uNormalTex.SampleLevel(uLinearClamp, hitUv, 0.0).rg * 2.0 - 1.0;
            nxy *= uSubsurfaceParams.w;
            float nz = sqrt(max(1.0 - dot(nxy, nxy), 0.0));
            N = normalize(T * nxy.x + B * nxy.y + geomN * nz);
            if (dot(N, -rd) < 0.01) N = geomN;
        }
        if (uDetailBentParams.z > 0.5 && !isBorder) {
            float2 dUv = rawUv * max(uDetailBentParams.y, 0.01);
            int cFlagsDet = int(uCustomEffects1.w + 0.5);
            float detMask = ((cFlagsDet & 256) != 0) ? uDetailNormalTex.SampleLevel(uLinearClamp, hitUv, 0.0).a : clamp(uSubsurfaceExtra.w, 0.0, 1.0);
            float2 dxy = (uDetailNormalTex.SampleLevel(uLinearWrap, dUv, 0.0).rg * 2.0 - 1.0) * (uDetailBentParams.x * detMask);
            N = normalize(N + T * dxy.x + B * dxy.y);
            if (dot(N, -rd) < 0.01) N = geomN;
        }

        float3 bentN = N;
        if (uDetailBentParams.w > 0.5 && !isBorder) {
            float2 bxy = uBentNormalTex.SampleLevel(uLinearClamp, hitUv, 0.0).rg * 2.0 - 1.0;
            float bz = sqrt(max(1.0 - dot(bxy, bxy), 0.0));
            bentN = normalize(T * bxy.x + B * bxy.y + geomN * bz);
            if (dot(bentN, -rd) < 0.01) bentN = N;
        }

        int texFlags3 = int(uUvAnimExtra.y + 0.5);
        float4 misc1Sample = (!isBorder && ((texFlags3 & (4096 | 8192 | 16384 | 32768)) != 0))
            ? uMiscParamsTex.SampleLevel(uLinearClamp, hitUv, 0.0) : float4(1.0, 0.0, 1.0, 0.2);
        float4 misc2Sample = (!isBorder && ((texFlags3 & (65536 | 131072 | 262144 | 524288)) != 0))
            ? uMiscParams2Tex.SampleLevel(uLinearClamp, hitUv, 0.0) : float4(0.3, 1.0, 0.0, 0.5);

        float4 baseSample = isBorder ? float4(0.0, 0.0, 0.0, 1.0) : uBaseTex.SampleLevel(uLinearClamp, hitUv, 0.0);
        int texFlags2Early = int(uSubsurfaceBaseShape.w + 0.5);
        int alphaModeEarly = int(uViewportSize.w + 0.5) & 7;
        float opVal = saturate((((texFlags2Early & 4) != 0) ? baseSample.a : uBaseTintOpacity.w) * uUvAnimExtra.w);
        int customFlagsEarly = int(uCustomEffects1.w + 0.5);
        float rimOpFalloff = clamp(uSubsurfaceExtra.z, 0.0, 1.0);
        if (rimOpFalloff > 0.001) {
            float3 rimNE = ((customFlagsEarly & 1) != 0) ? N : geomN;
            float rimFE = pow(1.0 - saturate(dot(rimNE, -rd)), max(uCustomEffects1.z, 0.05));
            float rimTE = smoothstep(uFresnelRimColor0.w, max(uFresnelRimColor1.w, uFresnelRimColor0.w + 1e-4), rimFE);
            opVal *= lerp(1.0, rimTE, rimOpFalloff);
        }
        float baseWeightEff = ((texFlags3 & 4096) != 0) ? misc1Sample.r : uBaseColorWeight.w;
        float3 baseColor = (uFlags0.x > 0.5 ? srgbToLinear(baseSample.rgb) : srgbToLinear(uBaseColorWeight.rgb))
                         * srgbToLinear(uBaseTintOpacity.rgb) * baseWeightEff;
        if (alphaModeEarly == 2) {
            // Alpha Blend: stochastic pass-through (does not consume scattering bounce budget)
            if (rand01(rng) > opVal) {
                ro = hitPos + rd * 0.002;
                if (transparentSteps < kMaxTransparentSteps) { ++transparentSteps; --bounce; }
                continue;
            }
        } else if (alphaModeEarly == 3) {
            // Premultiplied: stochastic pass-through already accounts for opacity
            if (rand01(rng) > opVal) {
                ro = hitPos + rd * 0.002;
                if (transparentSteps < kMaxTransparentSteps) { ++transparentSteps; --bounce; }
                continue;
            }
        } else if (alphaModeEarly == 4) {
            // Additive: emit glowing color*opacity and pass straight through
            radiance += throughput * baseColor * opVal * 1.25;
            ro = hitPos + rd * 0.002;
            if (transparentSteps < kMaxTransparentSteps) { ++transparentSteps; --bounce; }
            continue;
        } else if (alphaModeEarly == 5) {
            // Multiply: tint background transmission by lerp(1, baseColor, opacity) and pass straight through
            throughput *= lerp(float3(1.0, 1.0, 1.0), baseColor, opVal);
            ro = hitPos + rd * 0.002;
            if (transparentSteps < kMaxTransparentSteps) { ++transparentSteps; --bounce; }
            continue;
        }
        // Tint Masks 1..4
        if (!isBorder && (uTintColorR.w > 0.5 || uTintColorG.w > 0.5 || uTintColorB.w > 0.5 || uTintColorA.w > 0.5)) {
            float4 tm = uTintMaskTex.SampleLevel(uLinearClamp, hitUv, 0.0);
            if (uTintColorR.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorR.rgb), tm.r);
            if (uTintColorG.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorG.rgb), tm.g);
            if (uTintColorB.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorB.rgb), tm.b);
            if (uTintColorA.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorA.rgb), tm.a);
        }
        float4 rmaosSample = isBorder ? float4(uRmaosFallback.x, uRmaosFallback.y, uRmaosFallback.z, uRmaosFallback.w)
            : uRmaosTex.SampleLevel(uLinearClamp, hitUv, 0.0);
        bool useRough = (uRmaosMapMask.x > 0.5) || (uFlags0.z > 0.5 && dot(uRmaosMapMask, float4(1, 1, 1, 1)) < 0.5);
        bool useMetal = (uRmaosMapMask.y > 0.5) || (uFlags0.z > 0.5 && dot(uRmaosMapMask, float4(1, 1, 1, 1)) < 0.5);
        bool useAo    = (uRmaosMapMask.z > 0.5) || (uFlags0.z > 0.5 && dot(uRmaosMapMask, float4(1, 1, 1, 1)) < 0.5);
        bool useSpecW = (uRmaosMapMask.w > 0.5) || (uFlags0.z > 0.5 && dot(uRmaosMapMask, float4(1, 1, 1, 1)) < 0.5);
        float roughness  = clamp(useRough ? rmaosSample.r : uRmaosFallback.x, 0.04, 1.0);
        float metalness  = clamp(useMetal ? rmaosSample.g : uRmaosFallback.y, 0.0, 1.0);
        float ao         = clamp(useAo    ? rmaosSample.b : uRmaosFallback.z, 0.0, 1.0);
        float specWeight = clamp(useSpecW ? rmaosSample.a : uRmaosFallback.w, 0.0, 1.0);

        // Curvature & Porosity
        if (uSurfaceDataExtra.y > 0.5) {
            float curvVal = (uSurfaceDataExtra.y > 1.5 && !isBorder) ? uNormalTex.SampleLevel(uLinearClamp, hitUv, 0.0).a : uSurfaceDataExtra.x;
            baseColor *= clamp(1.0 + (clamp(curvVal, 0.0, 1.0) * 2.0 - 1.0) * 0.35, 0.4, 1.45);
        }
        if (uSurfaceDataExtra.w > 0.5) {
            float poroVal = clamp((uSurfaceDataExtra.w > 1.5) ? rmaosSample.a : uSurfaceDataExtra.z, 0.0, 1.0);
            baseColor *= (1.0 - poroVal * 0.35 * (1.0 - metalness));
            roughness = clamp(lerp(roughness, 1.0, poroVal * 0.25), 0.04, 1.0);
        }

        // Dynamic surface state simulation (Wetness, Dust, Frost, Heat, Blood)
        float stateDirW = lerp(1.0, saturate(N.y * 0.55 + 0.55), saturate(uStateGlowColor.a));
        baseColor *= lerp(float3(1.0, 1.0, 1.0), uStateTint.rgb, stateDirW);
        baseColor = lerp(baseColor, srgbToLinear(uStateCoatColor.rgb), saturate(uStateTint.a * stateDirW));
        roughness = clamp(lerp(roughness, uStateParams.x, saturate(uStateCoatColor.a * stateDirW)), 0.04, 1.0);
        metalness = clamp(metalness * (1.0 - saturate(uStateParams.y * stateDirW)), 0.0, 1.0);
        if (!recordedFirst) {
            firstAlbedo = float4(max(baseColor, float3(0.03, 0.03, 0.03)), 1.0);
            firstNormalDepth = float4(N, q.CommittedRayT());
            recordedFirst = true;
        }

        // Emission (with Emission Mask + optional emission_alpha_tint_mask + emission_luminance map + OpenPBR A5 coat transmittance)
        int texFlags2 = int(uSubsurfaceBaseShape.w + 0.5);
        float4 emSample = isBorder ? float4(0.0, 0.0, 0.0, 0.0) : uEmissiveTex.SampleLevel(uLinearClamp, hitUv, 0.0);
        float emMask = ((texFlags2 & 8) != 0) ? emSample.a : 1.0;
        float3 emissiveBase = ((hFlags & 4) != 0)
            ? (srgbToLinear(uEmissiveColorLum.rgb) * emSample.a)
            : ((uFlags0.w > 0.5 ? srgbToLinear(emSample.rgb) : srgbToLinear(uEmissiveColorLum.rgb)) * emMask);
        float emLumEff = ((texFlags3 & 16384) != 0) ? (misc1Sample.b * max(uEmissiveColorLum.w, 1.0)) : uEmissiveColorLum.w;
        float3 emissive = emissiveBase * emLumEff * uUvAnimExtra.z
                        + srgbToLinear(uStateGlowColor.rgb) * uStateParams.z;
        float4 coatSample = isBorder ? float4(0.5, 0.5, 0.1, 1.0) : uCoatTex.SampleLevel(uLinearClamp, hitUv, 0.0);
        float4 coatColSample = (!isBorder && ((texFlags3 & (16 | 32)) != 0))
            ? uCoatColorTex.SampleLevel(uLinearClamp, hitUv, 0.0) : float4(1.0, 1.0, 1.0, 0.0);
        float coatWInit = clamp(((texFlags2 & 256) != 0) ? coatSample.a : uCoatParams.x, 0.0, 1.0);
        float coatRoughEff = clamp(((texFlags2 & 128) != 0) ? coatSample.b : uCoatParams.y, 0.025, 1.0);
        float coatIorEff = max(((texFlags3 & 65536) != 0) ? lerp(1.0, 3.0, misc2Sample.r) : uCoatParams.z, 1.0);
        float coatDarkEff = ((texFlags3 & 131072) != 0) ? misc2Sample.g : uCoatParams.w;
        float coatAnisoEff = clamp(((texFlags3 & 32) != 0) ? coatColSample.a : uTransmissionParams.w, 0.0, 0.98);
        float3 coatN = N;
        if (coatWInit > 0.001 && (texFlags2 & 64) != 0 && !isBorder) {
            float2 cxy = coatSample.rg * 2.0 - 1.0;
            float cz = sqrt(max(1.0 - dot(cxy, cxy), 0.0));
            coatN = normalize(T * cxy.x + B * cxy.y + geomN * cz);
            if (dot(coatN, -rd) < 0.01) coatN = N;
        }
        float3 coatTrans = float3(1.0, 1.0, 1.0);
        if (coatWInit > 0.001) {
            float3 cBaseCol = ((texFlags3 & 16) != 0) ? srgbToLinear(coatColSample.rgb) : srgbToLinear(uCoatColorAbs.rgb);
            float3 cTint = pow(max(cBaseCol, 1e-4), uCoatColorAbs.w);
            coatTrans = lerp(float3(1.0, 1.0, 1.0), cTint * (1.0 - 0.25 * coatDarkEff), coatWInit);
        }
        radiance += throughput * emissive * coatTrans;

        // Extra masks (R=aniso, G=tangent, B=retro, A=rim_mask) & Surface Effects (R=fuzz, G=glints, B=filmThick, A=filmW)
        float4 extraM = isBorder ? float4(1.0, 0.0, 1.0, 1.0) : uExtraMasksTex.SampleLevel(uLinearClamp, hitUv, 0.0);
        float4 sfxSample = isBorder ? float4(1.0, 1.0, 0.5, 1.0) : uSurfaceFxTex.SampleLevel(uLinearClamp, hitUv, 0.0);
        float4 txSample = (!isBorder && ((texFlags3 & (1 | 2)) != 0))
            ? uTransmissionTex.SampleLevel(uLinearClamp, hitUv, 0.0) : float4(1.0, 1.0, 1.0, 1.0);
        float4 txScatSample = (!isBorder && ((texFlags3 & (4 | 8)) != 0))
            ? uTxScatterTex.SampleLevel(uLinearClamp, hitUv, 0.0) : float4(0.0, 0.0, 0.0, 0.25);
        float4 fuzzSample = (!isBorder && ((texFlags3 & (64 | 128)) != 0))
            ? uFuzzColorTex.SampleLevel(uLinearClamp, hitUv, 0.0) : float4(1.0, 1.0, 1.0, 0.5);
        float4 sssParamSample = (!isBorder && ((texFlags3 & (256 | 512 | 1024 | 2048)) != 0))
            ? uSssParamsTex.SampleLevel(uLinearClamp, hitUv, 0.0) : float4(1.0, 0.5, 0.5, 1.0);

        float txWEff = clamp(((texFlags3 & 2) != 0) ? txSample.a : uTransmissionParams.x, 0.0, 1.0);
        float3 txTintEff = ((texFlags3 & 1) != 0) ? srgbToLinear(txSample.rgb) : srgbToLinear(uTransmissionColor.rgb);
        float txDepthEff = ((texFlags3 & 262144) != 0) ? (misc2Sample.b * max(uTransmissionParams.y, 1.0)) : uTransmissionParams.y;
        if (txDepthEff > 0.001) {
            txTintEff = pow(max(txTintEff, float3(1e-4, 1e-4, 1e-4)), 1.0 / max(txDepthEff, 0.05));
        }
        float3 txScatColEff = ((texFlags3 & 4) != 0) ? srgbToLinear(txScatSample.rgb) : srgbToLinear(uTransmissionScatter.rgb);
        float txAnisoEff = clamp(((texFlags3 & 524288) != 0) ? (misc2Sample.a * 2.0 - 1.0) : uTransmissionParams.z, -0.95, 0.95);
        float retroREff = clamp(((texFlags3 & 8) != 0) ? txScatSample.a : uCustomEffects0.z, 0.08, 1.0);
        float diffRoughEff = clamp(((texFlags3 & 8192) != 0) ? misc1Sample.g : uSubsurfaceParams.z, 0.0, 1.0);
        float fuzzWEff = clamp(((texFlags2 & 512) != 0) ? sfxSample.r : uFilmFuzzWeights.x, 0.0, 1.0);
        float3 fuzzColEff = ((texFlags3 & 64) != 0) ? srgbToLinear(fuzzSample.rgb) : srgbToLinear(uFuzzColorRough.rgb);
        float fuzzRoughEff = clamp(((texFlags3 & 128) != 0) ? fuzzSample.a : uFuzzColorRough.w, 0.0, 1.0);
        float filmIorEff = ((texFlags3 & 32768) != 0) ? lerp(1.0, 3.0, misc1Sample.a) : uFilmFuzzWeights.w;

        // Fresnel Rim (Emissive / Lit / Lit Rim + mask)
        int customFlags = int(uCustomEffects1.w + 0.5);
        float rimInt = max(uCustomEffects1.y, 0.0) * (((customFlags & 128) != 0) ? extraM.a : 1.0);
        int rimMode = (customFlags >> 1) & 3;
        float3 rimN = ((customFlags & 1) != 0) ? N : geomN;
        float rimT = 0.0;
        float3 rimCol = float3(0.0, 0.0, 0.0);
        if (rimInt > 0.001) {
            float rimF = pow(1.0 - saturate(dot(rimN, -rd)), max(uCustomEffects1.z, 0.05));
            rimT = smoothstep(uFresnelRimColor0.w, max(uFresnelRimColor1.w, uFresnelRimColor0.w + 1e-4), rimF);
            rimCol = lerp(srgbToLinear(uFresnelRimColor0.rgb), srgbToLinear(uFresnelRimColor1.rgb), rimT);
            if (rimMode == 0) {
                radiance += throughput * rimCol * rimInt * rimT;
            } else if (rimMode == 1) {
                radiance += throughput * rimCol * rimInt * rimT * sampleEnv(rimN, 2.0);
            }
        }

        // Subsurface (Thin-Walled & Thick + Use Base Color + uSubsurfaceTex + uSssParamsTex)
        float4 sssSample = isBorder ? float4(1.0, 1.0, 1.0, 1.0) : uSubsurfaceTex.SampleLevel(uLinearClamp, hitUv, 0.0);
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
        float sssRadiusEff = ((texFlags3 & 256) != 0) ? sssParamSample.r : 1.0;
        float sssScaleEff = ((texFlags3 & 2048) != 0) ? (sssParamSample.a * max(uSubsurfaceExtra.x, 1.0)) : uSubsurfaceExtra.x;
        float sssScale = clamp(sssScaleEff * sssRadiusEff, 0.0, 10.0);
        float sssThickAtten = ((texFlags3 & 512) != 0)
            ? clamp(1.0 - 0.75 * sssParamSample.g, 0.15, 1.0)
            : clamp(uTransmissionScatter.w, 0.05, 1.0);
        float sssAnisoEff = ((texFlags3 & 1024) != 0) ? clamp(sssParamSample.b * 2.0 - 1.0, -1.0, 1.0) : clamp(uSubsurfaceParams.y, -1.0, 1.0);

        float3 V = -rd;
        float nDotV = max(dot(N, V), 1e-4);

        float4 specSample = isBorder ? float4(1.0, 1.0, 1.0, 0.25) : uSpecColorTex.SampleLevel(uLinearClamp, hitUv, 0.0);
        float ior = ((texFlags2 & 32) != 0) ? (specSample.a * max(uSpecColorIor.w, 1e-4)) : max(uSpecColorIor.w, 0.0);
        float iorF0 = (ior > 0.0) ? pow((ior - 1.0) / (ior + 1.0), 2.0) : 1.0;
        float3 specTint = ((texFlags2 & 16) != 0) ? srgbToLinear(specSample.rgb) : srgbToLinear(uSpecColorIor.rgb);
        float3 dielectricF0 = specTint * iorF0 * specWeight;
        float3 F0 = lerp(dielectricF0, baseColor, metalness);
        float filmW = clamp(((texFlags2 & 2048) != 0) ? sfxSample.a : uFilmFuzzWeights.y, 0.0, 1.0);
        float filmThick = ((texFlags2 & 1024) != 0) ? (sfxSample.b * 3.0) : uFilmFuzzWeights.z;
        if (filmW > 0.001) {
            F0 = saturate(F0 * lerp(float3(1.0, 1.0, 1.0), thinFilmColor(nDotV, filmThick, filmIorEff) * 2.0, filmW));
        }

        // Distortion (heat-haze / refraction offset field packed in uBentNormalTex.ba)
        float distStr = max(uTransmissionColor.w, 0.0);
        if (distStr > 0.001 && bounce == 0u && !isBorder) {
            float2 distRg = uBentNormalTex.SampleLevel(uLinearClamp, hitUv, 0.0).ba * 2.0 - 1.0;
            float2 distOff = distRg * distStr;
            float distMag = saturate(length(distOff) * 0.75);
            if (distMag > 0.001) {
                float3 distDir = normalize(-V + T * distOff.x * 0.45 + B * distOff.y * 0.45);
                if (rand01(rng) < distMag) {
                    ro = hitPos + distDir * 0.003;
                    rd = distDir;
                    continue;
                }
            }
        }

        // Next-Event Estimation: three-point directional lights (Key, Fill, Rim) with hardware shadow rays
        for (int ptLi = 0; ptLi < 3; ++ptLi) {
        float4 ptLightDirInt = (ptLi == 0) ? uKeyDirIntensity : ((ptLi == 1) ? uFillDirIntensity : uRimDirIntensity);
        float3 ptLightCol = (ptLi == 0) ? uKeyColor.rgb : ((ptLi == 1) ? uFillColor.rgb : uRimColor.rgb);
        float keyIntensity = (ptLi == 0 && ptLightDirInt.w <= 0.001) ? (envMisActive ? 0.0 : uPreviewExtra.z) : ptLightDirInt.w;
        if (keyIntensity > 0.001) {
            float3 L = normalize(ptLightDirInt.xyz);
            float3 lt, lb;
            buildOrthonormalBasis(L, lt, lb);
            float rSun = 0.035 * sqrt(rand01(rng));
            float phiSun = 2.0 * PI * rand01(rng);
            float3 Ljit = normalize(L + (lt * cos(phiSun) + lb * sin(phiSun)) * rSun);
            float nDotL = max(dot(N, Ljit), 0.0);
            if (nDotL > 0.0 && traceShadowRay(hitPos + geomN * 0.002, Ljit, id.xy, rng)) {
                float3 H = normalize(V + Ljit);
                float nDotH = max(dot(N, H), 0.0);
                float vDotH = max(dot(V, H), 0.0);
                float3 F = lerp(fresnelSchlick(vDotH, dielectricF0), fresnelF82(vDotH, baseColor, specTint), metalness);
                if (filmW > 0.001) {
                    F = saturate(F * lerp(float3(1.0, 1.0, 1.0), thinFilmColor(nDotV, filmThick, filmIorEff) * 2.0, filmW));
                }
                float a = roughness * roughness;
                float aniso = clamp(((customFlags & 16) != 0) ? extraM.r : uCustomEffects0.w, 0.0, 0.98);
                float D = dGgx(nDotH, a);
                if (aniso > 0.001) {
                    float tangAngle = (((customFlags & 32) != 0) ? extraM.g : uCustomEffects1.x) * 6.2831853;
                    float ca = cos(tangAngle), sa = sin(tangAngle);
                    float3 Ta = normalize(T * ca + B * sa);
                    float3 Ba = normalize(cross(N, Ta));
                    float aspect = sqrt(1.0 - 0.9 * aniso);
                    float ax = max(a / aspect, 0.001), ay = max(a * aspect, 0.001);
                    float hT = dot(H, Ta), hB = dot(H, Ba);
                    float dA = (hT * hT) / (ax * ax) + (hB * hB) / (ay * ay) + nDotH * nDotH;
                    D = 1.0 / max(PI * ax * ay * dA * dA, 1e-5);
                }
                float G = gSmith(nDotV, nDotL, roughness);
                float3 spec = (D * G * F) / max(4.0 * nDotV * nDotL, 1e-4);
                // Micro-glints
                float glintsW = clamp(((customFlags & 8) != 0) ? sfxSample.g : uCustomEffects0.x, 0.0, 1.0);
                if (glintsW > 0.001) {
                    float2 cell = floor(hitUv * 256.0);
                    float h1 = frac(sin(dot(cell, float2(127.1, 311.7))) * 43758.5453);
                    float h2 = frac(sin(dot(cell, float2(269.5, 183.3))) * 43758.5453);
                    float3 glintN = normalize(N + (T * (h1 - 0.5) + B * (h2 - 0.5)) * 0.45);
                    spec += glintsW * pow(max(dot(glintN, H), 0.0), 180.0) * smoothstep(0.55, 0.95, h1) * F * 8.0;
                }
                // Retroreflection
                float retroW = clamp(((customFlags & 64) != 0) ? extraM.b : uCustomEffects0.y, 0.0, 1.0);
                if (retroW > 0.001) {
                    spec += retroW * dGgx(max(dot(V, Ljit), 0.0), retroREff) * (1.0 - metalness) * baseColor * 1.5;
                }
                // Oren-Nayar diffuse roughness
                float onFactor = 1.0;
                if (diffRoughEff > 0.001) {
                    float sigma2 = diffRoughEff * diffRoughEff;
                    float onA = 1.0 - 0.5 * (sigma2 / (sigma2 + 0.33));
                    float onB = 0.45 * (sigma2 / (sigma2 + 0.09));
                    float sOn = max(dot(Ljit, V) - nDotL * nDotV, 0.0);
                    float tOn = (sOn > 0.0) ? max(nDotL, nDotV) : 1.0;
                    onFactor = onA + onB * (sOn / max(tOn, 1e-4));
                }
                float3 diff = (1.0 - F) * (1.0 - metalness) * (1.0 - txWEff) * (baseColor / PI) * onFactor;
                if (sssW > 0.001 && sssScale > 0.001) {
                    if (uSubsurfaceParams.x > 0.5) {
                        float3 frontSss = 0.5 * sssColor * (1.0 - sssAnisoEff) / PI;
                        diff = lerp(diff, (1.0 - F) * (1.0 - metalness) * (1.0 - txWEff) * frontSss, sssW);
                    } else {
                        diff = lerp(diff, (1.0 - F) * (1.0 - metalness) * (1.0 - txWEff) * (sssColor / PI), sssW * 0.75);
                    }
                }
                float3 brdf = diff + spec;

                float coatW = coatWInit;
                if (coatW > 0.001) {
                    float cNdotV = max(dot(coatN, V), 1e-4);
                    float cNdotL = max(dot(coatN, Ljit), 0.0);
                    float cNdotH = max(dot(coatN, H), 0.0);
                    float cF0 = pow((coatIorEff - 1.0) / (coatIorEff + 1.0), 2.0);
                    float cF = cF0 + (1.0 - cF0) * pow(1.0 - vDotH, 5.0);
                    float cA = coatRoughEff * coatRoughEff;
                    float cD = dGgx(cNdotH, cA);
                    if (coatAnisoEff > 0.001) {
                        float cAsp = sqrt(1.0 - 0.9 * coatAnisoEff);
                        float cAx = max(cA / cAsp, 0.001), cAy = max(cA * cAsp, 0.001);
                        float3 cTa = normalize(T - coatN * dot(T, coatN));
                        float3 cBa = normalize(cross(coatN, cTa));
                        float hT = dot(H, cTa), hB = dot(H, cBa);
                        float dA = (hT * hT) / (cAx * cAx) + (hB * hB) / (cAy * cAy) + cNdotH * cNdotH;
                        cD = 1.0 / max(PI * cAx * cAy * dA * dA, 1e-5);
                    }
                    float cSpec = (cD * gSmith(cNdotV, cNdotL, coatRoughEff) * cF) / max(4.0 * cNdotV * cNdotL, 1e-4);
                    brdf = brdf * coatTrans + coatW * cSpec * (cNdotL / max(nDotL, 1e-4));
                }
                if (fuzzWEff > 0.001) {
                    float grazing = pow(1.0 - nDotV, lerp(5.0, 1.5, fuzzRoughEff));
                    brdf = brdf * (1.0 - fuzzWEff * grazing * 0.5) + fuzzWEff * grazing * fuzzColEff * 0.5;
                }
                radiance += throughput * brdf * (ptLightCol * keyIntensity) * nDotL;
                if (rimInt > 0.001 && (rimMode == 1 || rimMode == 2)) {
                    radiance += throughput * rimCol * rimInt * rimT * (ptLightCol * keyIntensity) * nDotL;
                }
            }
            // Thin-walled backlit transmission NEE (with back-side shadow ray + forward-scatter view lobe) & Thick SSS wrap/backscatter NEE
            if (sssW > 0.001 && sssScale > 0.001) {
                if (uSubsurfaceParams.x > 0.5) {
                    float nDotLBack = max(dot(-N, Ljit), 0.0);
                    float viewForward = pow(saturate(dot(V, -Ljit)), 3.0);
                    if ((nDotLBack > 0.0 || viewForward > 0.01) && traceShadowRay(hitPos - geomN * 0.002, Ljit, id.xy, rng)) {
                        float backTerm = (nDotLBack / PI) + viewForward * 1.65;
                        float3 backSss = 0.5 * sssColor * (1.0 + sssAnisoEff) * backTerm * sssScale * sssThickAtten;
                        radiance += throughput * (1.0 - metalness) * (1.0 - txWEff) * sssW * backSss * (ptLightCol * keyIntensity);
                    }
                } else {
                    float wrapW = clamp(0.35 + 0.25 * log2(1.0 + sssScale), 0.05, 1.0);
                    float wrapNdotL = saturate((dot(N, Ljit) + wrapW) / (1.0 + wrapW));
                    float backScatter = pow(saturate(dot(V, -Ljit + N * 0.35)), 3.0) * 0.45 * min(sssScale, 4.0) * sssThickAtten;
                    if (wrapNdotL + backScatter > 0.001) {
                        float3 sssOrig = (dot(geomN, Ljit) >= 0.0) ? (hitPos + geomN * 0.002) : (hitPos - geomN * 0.002);
                        if (traceShadowRay(sssOrig, Ljit, id.xy, rng)) {
                            float wrapExtra = max(wrapNdotL - nDotL, 0.0) * 0.55 + backScatter;
                            radiance += throughput * (1.0 - metalness) * (1.0 - txWEff) * sssW * (sssColor / PI) * wrapExtra * (ptLightCol * keyIntensity);
                        }
                    }
                }
            }
            // Volumetric transmission scatter NEE (Henyey-Greenstein phase)
            if (txWEff > 0.001 && dot(txScatColEff, txScatColEff) > 1e-6) {
                float cosTheta = dot(V, -Ljit);
                float denom = max(1.0 + txAnisoEff * txAnisoEff - 2.0 * txAnisoEff * cosTheta, 1e-3);
                float hgPhase = clamp((1.0 - txAnisoEff * txAnisoEff) / (4.0 * PI * denom * sqrt(denom)), 0.05, 4.0);
                radiance += throughput * (1.0 - metalness) * txWEff * txScatColEff * hgPhase * (ptLightCol * keyIntensity);
            }
        }
        }

        // Indirect bounce lobe probabilities (shared with HDRI MIS)
        float coatW = coatWInit;
        float txW = txWEff;
        float3 fView = lerp(fresnelSchlick(nDotV, dielectricF0), fresnelF82(nDotV, baseColor, specTint), metalness);
        float specProb = clamp(lerp(max(fView.r, max(fView.g, fView.b)), 1.0, metalness), 0.08, 0.95);
        float coatProb = coatW * 0.35;
        float remProb = max(1.0 - coatProb, 1e-3);
        float txProb = remProb * (1.0 - specProb) * txW * (1.0 - metalness);
        float diffProb = max(remProb * (1.0 - specProb) - txProb, 1e-3);
        float aSpec = max(roughness * roughness, 0.002);
        float aCoat = max(coatRoughEff * coatRoughEff, 0.002);

        // Next-Event Estimation: HDRI 2D CDF Importance Sampling + Power-Heuristic MIS
        if (envMisActive) {
            float3 Lenv;
            float pdfEnv;
            sampleEnvImportance(r2Blue2D(id.xy, pc.sampleIndex, 1u + bounce * 3u), Lenv, pdfEnv);
            float nDotL = max(dot(N, Lenv), 0.0);
            if (nDotL > 0.0 && dot(geomN, Lenv) > 0.0 && pdfEnv > 1e-6 && traceShadowRay(hitPos + geomN * 0.002, Lenv, id.xy, rng)) {
                float3 H = normalize(V + Lenv);
                float nDotH = max(dot(N, H), 0.0);
                float vDotH = max(dot(V, H), 1e-4);
                float3 F = lerp(fresnelSchlick(vDotH, dielectricF0), fresnelF82(vDotH, baseColor, specTint), metalness);
                if (filmW > 0.001) {
                    F = saturate(F * lerp(float3(1.0, 1.0, 1.0), thinFilmColor(nDotV, filmThick, filmIorEff) * 2.0, filmW));
                }
                float D = dGgx(nDotH, aSpec);
                float Dpdf = D;
                float aniso = clamp(((customFlags & 16) != 0) ? extraM.r : uCustomEffects0.w, 0.0, 0.98);
                if (aniso > 0.001) {
                    float tangAngle = (((customFlags & 32) != 0) ? extraM.g : uCustomEffects1.x) * 6.2831853;
                    float ca = cos(tangAngle), sa = sin(tangAngle);
                    float3 Ta = normalize(T * ca + B * sa);
                    float3 Ba = normalize(cross(N, Ta));
                    float aspect = sqrt(1.0 - 0.9 * aniso);
                    float ax = max(aSpec / aspect, 0.001), ay = max(aSpec * aspect, 0.001);
                    float hT = dot(H, Ta), hB = dot(H, Ba);
                    float dA = (hT * hT) / (ax * ax) + (hB * hB) / (ay * ay) + nDotH * nDotH;
                    D = 1.0 / max(PI * ax * ay * dA * dA, 1e-5);
                }
                float G = gSmith(nDotV, nDotL, roughness);
                float3 spec = (D * G * F) / max(4.0 * nDotV * nDotL, 1e-4);
                float onFactor = 1.0;
                if (diffRoughEff > 0.001) {
                    float sigma2 = diffRoughEff * diffRoughEff;
                    float onA = 1.0 - 0.5 * (sigma2 / (sigma2 + 0.33));
                    float onB = 0.45 * (sigma2 / (sigma2 + 0.09));
                    float sOn = max(dot(Lenv, V) - nDotL * nDotV, 0.0);
                    float tOn = (sOn > 0.0) ? max(nDotL, nDotV) : 1.0;
                    onFactor = onA + onB * (sOn / max(tOn, 1e-4));
                }
                float3 diff = (1.0 - F) * (1.0 - metalness) * (1.0 - txW) * (baseColor / PI) * onFactor * ao;
                if (sssW > 0.001 && sssScale > 0.001) {
                    if (uSubsurfaceParams.x > 0.5) {
                        float3 frontSss = 0.5 * sssColor * (1.0 - sssAnisoEff) / PI;
                        diff = lerp(diff, (1.0 - F) * (1.0 - metalness) * (1.0 - txW) * frontSss * ao, sssW);
                    } else {
                        diff = lerp(diff, (1.0 - F) * (1.0 - metalness) * (1.0 - txW) * (sssColor / PI) * ao, sssW * 0.75);
                    }
                }
                float3 brdf = diff + spec;

                float pdfCoat = 0.0;
                if (coatW > 0.001) {
                    float cNdotV = max(dot(coatN, V), 1e-4);
                    float cNdotL = max(dot(coatN, Lenv), 0.0);
                    float cNdotH = max(dot(coatN, H), 0.0);
                    float cF0 = pow((coatIorEff - 1.0) / (coatIorEff + 1.0), 2.0);
                    float cF = cF0 + (1.0 - cF0) * pow(1.0 - vDotH, 5.0);
                    float cD = dGgx(cNdotH, aCoat);
                    float cDpdf = cD;
                    if (coatAnisoEff > 0.001) {
                        float cAsp = sqrt(1.0 - 0.9 * coatAnisoEff);
                        float cAx = max(aCoat / cAsp, 0.001), cAy = max(aCoat * cAsp, 0.001);
                        float3 cTa = normalize(T - coatN * dot(T, coatN));
                        float3 cBa = normalize(cross(coatN, cTa));
                        float hT = dot(H, cTa), hB = dot(H, cBa);
                        float dA = (hT * hT) / (cAx * cAx) + (hB * hB) / (cAy * cAy) + cNdotH * cNdotH;
                        cD = 1.0 / max(PI * cAx * cAy * dA * dA, 1e-5);
                    }
                    float cSpec = (cD * gSmith(cNdotV, cNdotL, coatRoughEff) * cF) / max(4.0 * cNdotV * cNdotL, 1e-4);
                    brdf = brdf * coatTrans + coatW * cSpec * (cNdotL / max(nDotL, 1e-4));
                    if (cNdotL > 0.0) pdfCoat = cDpdf * cNdotH / max(4.0 * vDotH, 1e-4);
                }
                if (fuzzWEff > 0.001) {
                    float grazing = pow(1.0 - nDotV, lerp(5.0, 1.5, fuzzRoughEff));
                    brdf = brdf * (1.0 - fuzzWEff * grazing * 0.5) + fuzzWEff * grazing * fuzzColEff * 0.5;
                }
                float pdfSpec = Dpdf * nDotH / max(4.0 * vDotH, 1e-4);
                float pdfDiff = max(dot(bentN, Lenv), 0.0) / PI;
                float pdfBsdf = coatProb * pdfCoat + remProb * specProb * pdfSpec + diffProb * pdfDiff;
                float wMis = (bounce + 1u >= bounces) ? 1.0 : powerHeuristic(pdfEnv, pdfBsdf);
                float3 envRad = sampleEnv(Lenv, 0.0);
                float cap = max(pc.fireflyClamp * 4.0, 32.0);
                radiance += throughput * min(brdf * envRad * (nDotL * wMis / pdfEnv), float3(cap, cap, cap));
                if (rimInt > 0.001 && (rimMode == 1 || rimMode == 2)) {
                    radiance += throughput * min(rimCol * rimInt * rimT * envRad * (nDotL * wMis / pdfEnv), float3(cap, cap, cap));
                }
            }
        }

        // Indirect bounce sampling (Coat / Specular GGX / Transmission Refraction / Subsurface / Fuzz / Diffuse)
        float xi = rand01(rng);
        float2 uBsdf = r2Blue2D(id.xy, pc.sampleIndex, 2u + bounce * 3u);

        float3 wi;
        bool transmitted = false;
        bool backSideOrigin = false;
        prevSssTransmit = false;
        if (xi < coatProb) {
            float3 H = sampleGgxHalfVectorU(coatN, coatRoughEff, uBsdf);
            wi = reflect(-V, H);
            if (dot(wi, geomN) <= 0.0) break;
            float cF0 = pow((coatIorEff - 1.0) / (coatIorEff + 1.0), 2.0);
            float cF = cF0 + (1.0 - cF0) * pow(1.0 - max(dot(V, H), 0.0), 5.0);
            throughput *= (coatW * cF) / max(coatProb, 1e-3);
        } else if (xi < coatProb + remProb * specProb) {
            float3 H = sampleGgxHalfVectorU(N, roughness, uBsdf);
            wi = reflect(-V, H);
            if (dot(wi, geomN) <= 0.0) break;
            float nDotL = max(dot(N, wi), 1e-4);
            float nDotH = max(dot(N, H), 1e-4);
            float vDotH = max(dot(V, H), 1e-4);
            float3 F = lerp(fresnelSchlick(vDotH, dielectricF0), fresnelF82(vDotH, baseColor, specTint), metalness);
            if (filmW > 0.001) {
                F *= lerp(float3(1.0, 1.0, 1.0), thinFilmColor(nDotV, filmThick, filmIorEff) * 2.0, filmW);
            }
            float G = gSmith(nDotV, nDotL, roughness);
            float3 weight = F * (G * vDotH) / max(nDotV * nDotH * remProb * specProb, 1e-4);
            throughput *= min(weight, float3(6.0, 6.0, 6.0)) * coatTrans;
        } else if (xi < coatProb + remProb * specProb + txProb) {
            float3 H = sampleGgxHalfVectorU(N, roughness, uBsdf);
            float eta = frontFace ? (1.0 / max(ior, 1.01)) : max(ior, 1.01);
            wi = refract(-V, H, eta);
            if (dot(wi, wi) < 1e-4) {
                wi = reflect(-V, H);
                if (dot(wi, geomN) <= 0.0) break;
            } else {
                wi = normalize(wi);
                transmitted = true;
            }
            throughput *= ((1.0 - fView) * (1.0 - metalness) * txW * txTintEff) / max(txProb, 1e-3) * coatTrans;
        } else {
            float3 bodyWeight = ((1.0 - fView) * (1.0 - metalness) * (1.0 - txW) * coatTrans) / diffProb;

            // Subsurface scattering on indirect / EXR bounces (both thin-walled & thick)
            bool didSssTransmit = false;
            if (sssW > 0.001 && sssScale > 0.001) {
                if (uSubsurfaceParams.x > 0.5) {
                    // Thin-walled: sample back hemisphere (-bentN) for backlit EXR transmission!
                    float backFrac = clamp(sssW * 0.5 * (1.0 + sssAnisoEff), 0.02, 0.92);
                    if (rand01(rng) < backFrac) {
                        float3 hemi = sampleCosineHemisphereU(-bentN, uBsdf);
                        float fwdBias = saturate(sssAnisoEff * 0.5 + 0.45);
                        wi = normalize(lerp(hemi, -V, fwdBias * 0.65));
                        if (dot(wi, -geomN) <= 0.0) wi = hemi;
                        throughput *= bodyWeight * (sssW * 0.5 * (1.0 + sssAnisoEff) * sssColor * min(sssScale, 4.0) * sssThickAtten * 1.35) / max(backFrac, 0.02);
                        transmitted = true;
                        backSideOrigin = true;
                        prevSssTransmit = true;
                        didSssTransmit = true;
                    } else {
                        wi = sampleCosineHemisphereU(bentN, uBsdf);
                        if (dot(wi, geomN) <= 0.0) break;
                        float3 frontAlbedo = lerp(baseColor, sssColor * 0.5 * (1.0 - sssAnisoEff), sssW);
                        throughput *= bodyWeight * frontAlbedo * ao / max(1.0 - backFrac, 0.08);
                        didSssTransmit = true;
                    }
                } else {
                    // Thick / volumetric SSS: stochastic translucent scatter + soft subsurface albedo tint
                    float thickBackProb = clamp(sssW * 0.30 * min(sssScale, 2.0) * sssThickAtten, 0.0, 0.50);
                    if (thickBackProb > 0.01 && rand01(rng) < thickBackProb) {
                        float3 hemi = sampleCosineHemisphereU(-bentN, uBsdf);
                        wi = normalize(lerp(hemi, -V, 0.35));
                        if (dot(wi, -geomN) <= 0.0) wi = hemi;
                        throughput *= bodyWeight * (sssW * sssColor * min(sssScale, 2.5) * sssThickAtten * 0.45) / max(thickBackProb, 0.02);
                        transmitted = true;
                        backSideOrigin = true;
                        didSssTransmit = true;
                    } else {
                        wi = sampleCosineHemisphereU(bentN, uBsdf);
                        if (dot(wi, geomN) <= 0.0) break;
                        float3 sssAlbedo = lerp(baseColor, sssColor, sssW * 0.75);
                        throughput *= bodyWeight * sssAlbedo * ao / max(1.0 - thickBackProb, 0.5);
                        didSssTransmit = true;
                    }
                }
            }
            if (!didSssTransmit) {
                wi = sampleCosineHemisphereU(bentN, uBsdf);
                if (dot(wi, geomN) <= 0.0) break;
                float3 diffAlbedo = baseColor * ao;
                if (fuzzWEff > 0.001) {
                    float grazing = pow(1.0 - nDotV, lerp(5.0, 1.5, fuzzRoughEff));
                    diffAlbedo = diffAlbedo * (1.0 - fuzzWEff * grazing * 0.5) + fuzzWEff * grazing * fuzzColEff;
                }
                throughput *= bodyWeight * diffAlbedo;
            }
        }

        // Record combined BSDF PDF for next-bounce sky MIS (front-hemisphere reflection only)
        if (!transmitted && !backSideOrigin && envMisActive) {
            float3 Hw = normalize(V + wi);
            float vDotHw = max(dot(V, Hw), 1e-4);
            float nDotHw = max(dot(N, Hw), 0.0);
            float pdfCoatW = (coatW > 0.001 && dot(coatN, wi) > 0.0)
                ? (dGgx(max(dot(coatN, Hw), 0.0), aCoat) * max(dot(coatN, Hw), 0.0) / max(4.0 * vDotHw, 1e-4))
                : 0.0;
            float pdfSpecW = (dot(N, wi) > 0.0)
                ? (dGgx(nDotHw, aSpec) * nDotHw / max(4.0 * vDotHw, 1e-4))
                : 0.0;
            float pdfDiffW = max(dot(bentN, wi), 0.0) / PI;
            prevBsdfPdf = coatProb * pdfCoatW + remProb * specProb * pdfSpecW + diffProb * pdfDiffW;
            prevWasEnvMis = (prevBsdfPdf > 1e-6);
        } else {
            prevBsdfPdf = 0.0;
            prevWasEnvMis = false;
        }

        // Russian roulette after bounce 1
        if (bounce >= 1u) {
            float p = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
            if (rand01(rng) > p) break;
            throughput /= p;
        }

        ro = backSideOrigin ? (hitPos - geomN * 0.003) : (transmitted ? (hitPos + wi * 0.003) : (hitPos + geomN * 0.002));
        rd = wi;
    }

    float fc = max(pc.fireflyClamp, 1.0);
    radiance = min(max(radiance, float3(0.0, 0.0, 0.0)), float3(fc, fc, fc));
    float4 accum;
    float4 outAlb;
    float4 outNrm;
    float sampleCov = isDisplayBg ? 0.0 : 1.0;
    if (pc.sampleIndex == 0u) {
        accum = float4(radiance, sampleCov);
        outAlb = firstAlbedo;
        outNrm = firstNormalDepth;
    } else {
        float4 prev = uAccumImg[id.xy];
        float w = 1.0 / float(pc.sampleIndex + 1u);
        accum = lerp(prev, float4(radiance, sampleCov), w);
        outAlb = lerp(uAlbedoImg[id.xy], firstAlbedo, w);
        outNrm = lerp(uNormalImg[id.xy], firstNormalDepth, w);
        float nLen = length(outNrm.xyz);
        if (nLen > 1e-4) outNrm.xyz /= nLen;
    }
    uAccumImg[id.xy] = accum;
    uAlbedoImg[id.xy] = outAlb;
    uNormalImg[id.xy] = outNrm;
    uOutImg[id.xy] = (accum.a < 0.01)
        ? float4(accum.rgb, 1.0)
        : float4(tonemap(accum.rgb, uCameraPos.w, int(uFlags1.w + 0.5)), 1.0);
}
