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
[[vk::binding(13, 0)]] RWTexture2D<float4> uOutImg;
[[vk::binding(14, 0)]] Texture2D<float4> uSubsurfaceTex;
[[vk::binding(15, 0)]] Texture2D<float4> uCoatTex;
[[vk::binding(16, 0)]] Texture2D<float4> uSurfaceFxTex;
[[vk::binding(17, 0)]] Texture2D<float4> uTintMaskTex;
[[vk::binding(18, 0)]] Texture2D<float4> uDetailNormalTex;
[[vk::binding(19, 0)]] Texture2D<float4> uBentNormalTex;
[[vk::binding(20, 0)]] Texture2D<float4> uExtraMasksTex;
[[vk::binding(21, 0)]] RWTexture2D<float4> uAlbedoImg;
[[vk::binding(22, 0)]] RWTexture2D<float4> uNormalImg;

static const float PI = 3.14159265359;

uint pcgHash(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float rand01(inout uint rng) {
    return float(pcgHash(rng)) / 4294967296.0;
}

float3 srgbToLinear(float3 c) { return pow(max(c, 0.0), 2.2); }

float3 rotateY(float3 v, float angle) {
    float c = cos(angle), s = sin(angle);
    return float3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

float3 sampleEnv(float3 dir, float lod) {
    float3 r = rotateY(dir, uEnvParams.x);
    float3 cubeDir = float3(r.x, r.z, -r.y);
    return uEnvTex.SampleLevel(uLinearClamp, cubeDir, lod).rgb * uKeyColor.w;
}

void buildOrthonormalBasis(float3 n, out float3 t, out float3 b) {
    float3 up = abs(n.y) < 0.999 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float3 sampleCosineHemisphere(float3 n, inout uint rng) {
    float u1 = rand01(rng);
    float u2 = rand01(rng);
    float r = sqrt(u1);
    float phi = 2.0 * PI * u2;
    float3 t, b;
    buildOrthonormalBasis(n, t, b);
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(1.0 - u1, 0.0)));
}

float3 sampleGgxHalfVector(float3 n, float roughness, inout uint rng) {
    float a = max(roughness * roughness, 0.002);
    float u1 = rand01(rng);
    float u2 = rand01(rng);
    float phi = 2.0 * PI * u1;
    float cosTheta = sqrt((1.0 - u2) / max(1.0 + (a * a - 1.0) * u2, 1e-6));
    float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
    float3 t, b;
    buildOrthonormalBasis(n, t, b);
    return normalize(t * (sinTheta * cos(phi)) + b * (sinTheta * sin(phi)) + n * cosTheta);
}

float dGgx(float nDotH, float a) {
    float a2 = a * a;
    float d = nDotH * nDotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-6);
}

float gSmith(float nDotV, float nDotL, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return (nDotV / max(nDotV * (1.0 - k) + k, 1e-6)) * (nDotL / max(nDotL * (1.0 - k) + k, 1e-6));
}

float3 fresnelSchlick(float cosTheta, float3 f0) {
    return f0 + (1.0 - f0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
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

bool alphaTestPass(uint prim, float2 bary, uint2 pixCoord) {
    int alphaField = int(uViewportSize.w + 0.5);
    int alphaMode = alphaField & 7;
    int texFlags2 = int(uSubsurfaceBaseShape.w + 0.5);
    if (alphaMode != 1) return true;
    float alpha = uBaseTintOpacity.w;
    if ((texFlags2 & 4) != 0) {
        float w0 = 1.0 - bary.x - bary.y;
        PtVertex v0 = fetchVertex(uIndices[prim * 3u + 0u]);
        PtVertex v1 = fetchVertex(uIndices[prim * 3u + 1u]);
        PtVertex v2 = fetchVertex(uIndices[prim * 3u + 2u]);
        float2 uv = v0.uv0 * w0 + v1.uv0 * bary.x + v2.uv0 * bary.y;
        alpha = uBaseTex.SampleLevel(uLinearWrap, uv, 0.0).a;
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

bool traceShadowRay(float3 origin, float3 dir, uint2 pixCoord) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = 0.0015;
    ray.TMax = 100.0;
    RayQuery<RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> sq;
    sq.TraceRayInline(uSceneTlas, RAY_FLAG_NONE, 0xFF, ray);
    while (sq.Proceed()) {
        if (sq.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            if (alphaTestPass(sq.CandidatePrimitiveIndex(), sq.CandidateTriangleBarycentrics(), pixCoord)) {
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
    float2 jitter = float2(rand01(rng), rand01(rng));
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
    float3x3 nMat = (float3x3)uModel;
    uint bounces = max(pc.maxBounces, 1u);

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
                if (alphaTestPass(q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), id.xy)) {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
        }

        bool hitMesh = (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT);
        float meshT = hitMesh ? q.CommittedRayT() : 1e30;

        // Analytical studio ground plane intersection (y = -1.08, x/z in [-5, 5])
        bool hitGround = false;
        float groundT = 1e30;
        if (pc.drawGround != 0u && abs(rd.y) > 1e-5) {
            float tg = (-1.08 - ro.y) / rd.y;
            if (tg > ray.TMin && tg < meshT) {
                float3 gp = ro + rd * tg;
                if (abs(gp.x) <= 5.0 && abs(gp.z) <= 5.0) {
                    hitGround = true;
                    groundT = tg;
                }
            }
        }

        if (!hitMesh && !hitGround) {
            if (bounce == 0u && pc.backgroundMode == 5u) {
                radiance += throughput * float3(0.0185, 0.022, 0.030);
            } else if (bounce == 0u && pc.backgroundMode == 1u) {
                float t = clamp(rd.y * 0.5 + 0.5, 0.0, 1.0);
                radiance += throughput * lerp(float3(0.03, 0.033, 0.038), float3(0.09, 0.10, 0.12), t);
            } else if (bounce == 0u && pc.backgroundMode == 2u) {
                radiance += throughput * float3(0.18, 0.18, 0.18);
            } else {
                float envLod = (bounce == 0u) ? 0.0 : ((uPreviewExtra.z > 0.001 && bounce == 1u) ? 0.0 : (bounce == 1u ? 1.0 : 2.0));
                float3 envSample = sampleEnv(rd, envLod);
                if (bounce > 0u) {
                    // When EXR Sun NEE is active (uPreviewExtra.z > 0), the excess sun energy above 6.0
                    // is evaluated cleanly via direct NEE shadow rays, so cap indirect sky bounces at 6.0 * envIntensity
                    // for exact energy conservation with ZERO sun fireflies from sample 1!
                    float cap = (uPreviewExtra.z > 0.001)
                        ? max(6.0 * uKeyColor.w, 1.0)
                        : ((bounce == 1u) ? max(pc.fireflyClamp * 4.0, 32.0) : max(pc.fireflyClamp, 8.0));
                    envSample = min(envSample, float3(cap, cap, cap));
                }
                radiance += throughput * envSample;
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
                float gInt = (gLi == 0 && gLightDirInt.w <= 0.001) ? uPreviewExtra.z : gLightDirInt.w;
                if (gInt <= 0.001) continue;
                float3 L = normalize(gLightDirInt.xyz);
                float3 lt, lb;
                buildOrthonormalBasis(L, lt, lb);
                float rSun = (gLi == 0 ? 0.035 : 0.09) * sqrt(rand01(rng));
                float phiSun = 2.0 * PI * rand01(rng);
                float3 Ljit = normalize(L + (lt * cos(phiSun) + lb * sin(phiSun)) * rSun);
                float nDotL = max(dot(gN, Ljit), 0.0);
                if (nDotL > 0.0 && traceShadowRay(gPos + gN * 0.002, Ljit, id.xy)) {
                    radiance += throughput * (gAlbedo / PI) * (gLightCol * gInt) * nDotL;
                }
            }
            throughput *= gAlbedo;
            ro = gPos + gN * 0.002;
            rd = sampleCosineHemisphere(gN, rng);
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
        float2 hitUv = v0.uv0 * w0 + v1.uv0 * w1 + v2.uv0 * w2;
        float3 geomN = normalize(mul(nMat, v0.normal * w0 + v1.normal * w1 + v2.normal * w2));
        float3 T = normalize(mul(nMat, v0.tangent.xyz * w0 + v1.tangent.xyz * w1 + v2.tangent.xyz * w2));
        float handedness = (v0.tangent.w >= 0.0) ? 1.0 : -1.0;
        bool frontFace = (dot(geomN, -rd) >= 0.0);
        if (!frontFace) geomN = -geomN;
        float3 B = normalize(cross(geomN, T) * handedness);

        float3 N = geomN;
        if (uFlags0.y > 0.5) {
            float2 nxy = uNormalTex.SampleLevel(uLinearWrap, hitUv, 0.0).rg * 2.0 - 1.0;
            nxy *= uSubsurfaceParams.w;
            float nz = sqrt(max(1.0 - dot(nxy, nxy), 0.0));
            N = normalize(T * nxy.x + B * nxy.y + geomN * nz);
            if (dot(N, -rd) < 0.01) N = geomN;
        }
        if (uDetailBentParams.z > 0.5) {
            float2 dUv = hitUv * max(uDetailBentParams.y, 0.01);
            int cFlagsDet = int(uCustomEffects1.w + 0.5);
            float detMask = ((cFlagsDet & 256) != 0) ? uDetailNormalTex.SampleLevel(uLinearWrap, hitUv, 0.0).a : clamp(uSubsurfaceExtra.w, 0.0, 1.0);
            float2 dxy = (uDetailNormalTex.SampleLevel(uLinearWrap, dUv, 0.0).rg * 2.0 - 1.0) * (uDetailBentParams.x * detMask);
            N = normalize(N + T * dxy.x + B * dxy.y);
            if (dot(N, -rd) < 0.01) N = geomN;
        }

        float3 bentN = N;
        if (uDetailBentParams.w > 0.5) {
            float2 bxy = uBentNormalTex.SampleLevel(uLinearWrap, hitUv, 0.0).rg * 2.0 - 1.0;
            float bz = sqrt(max(1.0 - dot(bxy, bxy), 0.0));
            bentN = normalize(T * bxy.x + B * bxy.y + geomN * bz);
            if (dot(bentN, -rd) < 0.01) bentN = N;
        }

        float4 baseSample = uBaseTex.SampleLevel(uLinearWrap, hitUv, 0.0);
        int texFlags2Early = int(uSubsurfaceBaseShape.w + 0.5);
        int alphaModeEarly = int(uViewportSize.w + 0.5) & 7;
        float opVal = ((texFlags2Early & 4) != 0) ? baseSample.a : uBaseTintOpacity.w;
        float3 baseColor = (uFlags0.x > 0.5 ? srgbToLinear(baseSample.rgb) : srgbToLinear(uBaseColorWeight.rgb))
                         * srgbToLinear(uBaseTintOpacity.rgb) * uBaseColorWeight.w;
        if (alphaModeEarly == 2) {
            // Alpha Blend: stochastic pass-through
            if (rand01(rng) > opVal) {
                ro = hitPos + rd * 0.002;
                continue;
            }
        } else if (alphaModeEarly == 3) {
            // Premultiplied: body attenuates with pass-through
            if (rand01(rng) > opVal) {
                ro = hitPos + rd * 0.002;
                continue;
            }
            baseColor *= opVal;
        } else if (alphaModeEarly == 4) {
            // Additive: emit glowing color*opacity and pass straight through
            radiance += throughput * baseColor * opVal * 1.25;
            ro = hitPos + rd * 0.002;
            continue;
        } else if (alphaModeEarly == 5) {
            // Multiply: tint background transmission by lerp(1, baseColor, opacity) and pass straight through
            throughput *= lerp(float3(1.0, 1.0, 1.0), baseColor, opVal);
            ro = hitPos + rd * 0.002;
            continue;
        }
        if (!recordedFirst) {
            firstAlbedo = float4(max(baseColor, float3(0.03, 0.03, 0.03)), 1.0);
            firstNormalDepth = float4(N, q.CommittedRayT());
            recordedFirst = true;
        }
        // Tint Masks 1..4
        if (uTintColorR.w > 0.5 || uTintColorG.w > 0.5 || uTintColorB.w > 0.5 || uTintColorA.w > 0.5) {
            float4 tm = uTintMaskTex.SampleLevel(uLinearWrap, hitUv, 0.0);
            if (uTintColorR.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorR.rgb), tm.r);
            if (uTintColorG.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorG.rgb), tm.g);
            if (uTintColorB.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorB.rgb), tm.b);
            if (uTintColorA.w > 0.5) baseColor = lerp(baseColor, baseColor * srgbToLinear(uTintColorA.rgb), tm.a);
        }
        float4 rmaosSample = uRmaosTex.SampleLevel(uLinearWrap, hitUv, 0.0);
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
            float curvVal = (uSurfaceDataExtra.y > 1.5) ? uNormalTex.SampleLevel(uLinearWrap, hitUv, 0.0).a : uSurfaceDataExtra.x;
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

        // Emission (with Emission Mask + optional emission_alpha_tint_mask + OpenPBR A5 coat transmittance)
        int hFlags = int(uParallaxParams.w + 0.5);
        int texFlags2 = int(uSubsurfaceBaseShape.w + 0.5);
        float4 emSample = uEmissiveTex.SampleLevel(uLinearWrap, hitUv, 0.0);
        float emMask = ((texFlags2 & 8) != 0) ? emSample.a : 1.0;
        float3 emissiveBase = ((hFlags & 4) != 0)
            ? (srgbToLinear(uEmissiveColorLum.rgb) * emSample.a)
            : ((uFlags0.w > 0.5 ? srgbToLinear(emSample.rgb) : srgbToLinear(uEmissiveColorLum.rgb)) * emMask);
        float3 emissive = emissiveBase * uEmissiveColorLum.w
                        + srgbToLinear(uStateGlowColor.rgb) * uStateParams.z;
        float4 coatSample = uCoatTex.SampleLevel(uLinearWrap, hitUv, 0.0);
        float coatWInit = clamp(((texFlags2 & 256) != 0) ? coatSample.a : uCoatParams.x, 0.0, 1.0);
        float3 coatTrans = float3(1.0, 1.0, 1.0);
        if (coatWInit > 0.001) {
            float3 cTint = pow(max(srgbToLinear(uCoatColorAbs.rgb), 1e-4), uCoatColorAbs.w);
            coatTrans = lerp(float3(1.0, 1.0, 1.0), cTint * (1.0 - 0.25 * uCoatParams.w), coatWInit);
        }
        radiance += throughput * emissive * coatTrans;

        // Extra masks (R=aniso, G=tangent, B=retro, A=rim_mask) & Surface Effects (R=fuzz, G=glints, B=filmThick, A=filmW)
        float4 extraM = uExtraMasksTex.SampleLevel(uLinearWrap, hitUv, 0.0);
        float4 sfxSample = uSurfaceFxTex.SampleLevel(uLinearWrap, hitUv, 0.0);

        // Fresnel Rim (Emissive / Lit / Lit Rim + mask)
        int customFlags = int(uCustomEffects1.w + 0.5);
        float rimInt = max(uCustomEffects1.y, 0.0) * (((customFlags & 128) != 0) ? extraM.a : 1.0);
        if (rimInt > 0.001) {
            float3 rimN = ((customFlags & 1) != 0) ? N : geomN;
            float rimF = pow(1.0 - saturate(dot(rimN, -rd)), max(uCustomEffects1.z, 0.05));
            float rimT = smoothstep(uFresnelRimColor0.w, max(uFresnelRimColor1.w, uFresnelRimColor0.w + 1e-4), rimF);
            float3 rimCol = lerp(srgbToLinear(uFresnelRimColor0.rgb), srgbToLinear(uFresnelRimColor1.rgb), rimT);
            radiance += throughput * rimCol * rimInt * rimT;
        }

        // Subsurface (Thin-Walled & Thick + Use Base Color + uSubsurfaceTex)
        float4 sssSample = uSubsurfaceTex.SampleLevel(uLinearWrap, hitUv, 0.0);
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

        float3 V = -rd;
        float nDotV = max(dot(N, V), 1e-4);

        float4 specSample = uSpecColorTex.SampleLevel(uLinearWrap, hitUv, 0.0);
        float ior = ((texFlags2 & 32) != 0) ? lerp(1.0, 3.0, specSample.a) : max(uSpecColorIor.w, 0.0);
        float iorF0 = (ior > 0.0) ? pow((ior - 1.0) / (ior + 1.0), 2.0) : 1.0;
        float3 specTint = ((texFlags2 & 16) != 0) ? srgbToLinear(specSample.rgb) : srgbToLinear(uSpecColorIor.rgb);
        float3 F0 = lerp(specTint * iorF0 * specWeight, baseColor, metalness);
        float filmW = clamp(((texFlags2 & 2048) != 0) ? sfxSample.a : uFilmFuzzWeights.y, 0.0, 1.0);
        float filmThick = ((texFlags2 & 1024) != 0) ? (sfxSample.b * 3.0) : uFilmFuzzWeights.z;
        if (filmW > 0.001) {
            F0 *= lerp(float3(1.0, 1.0, 1.0), thinFilmColor(nDotV, filmThick, uFilmFuzzWeights.w) * 2.0, filmW);
        }

        // Distortion (heat-haze / refraction offset field packed in uBentNormalTex.ba)
        float distStr = max(uTransmissionColor.w, 0.0);
        if (distStr > 0.001 && bounce == 0u) {
            float2 distRg = uBentNormalTex.SampleLevel(uLinearWrap, hitUv, 0.0).ba * 2.0 - 1.0;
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
        float keyIntensity = (ptLi == 0 && ptLightDirInt.w <= 0.001) ? uPreviewExtra.z : ptLightDirInt.w;
        if (keyIntensity > 0.001) {
            float3 L = normalize(ptLightDirInt.xyz);
            float3 lt, lb;
            buildOrthonormalBasis(L, lt, lb);
            float rSun = 0.035 * sqrt(rand01(rng));
            float phiSun = 2.0 * PI * rand01(rng);
            float3 Ljit = normalize(L + (lt * cos(phiSun) + lb * sin(phiSun)) * rSun);
            float nDotL = max(dot(N, Ljit), 0.0);
            if (nDotL > 0.0 && traceShadowRay(hitPos + geomN * 0.002, Ljit, id.xy)) {
                float3 H = normalize(V + Ljit);
                float nDotH = max(dot(N, H), 0.0);
                float vDotH = max(dot(V, H), 0.0);
                float3 F = fresnelSchlick(vDotH, F0);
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
                    float rR = clamp(uCustomEffects0.z, 0.08, 1.0);
                    spec += retroW * dGgx(max(dot(V, Ljit), 0.0), rR) * (1.0 - metalness) * baseColor * 1.5;
                }
                float txWNee = clamp(uTransmissionParams.x, 0.0, 1.0);
                float3 diff = (1.0 - F) * (1.0 - metalness) * (1.0 - txWNee) * (baseColor / PI);
                if (sssW > 0.001 && uSubsurfaceParams.x <= 0.5) {
                    diff = lerp(diff, (1.0 - F) * (1.0 - metalness) * (sssColor / PI), sssW * 0.75);
                }
                float3 brdf = diff + spec;

                float coatW = coatWInit;
                if (coatW > 0.001) {
                    float cRough = clamp(((texFlags2 & 128) != 0) ? coatSample.b : uCoatParams.y, 0.025, 1.0);
                    float cIor = max(uCoatParams.z, 1.0);
                    float cF0 = pow((cIor - 1.0) / (cIor + 1.0), 2.0);
                    float cF = cF0 + (1.0 - cF0) * pow(1.0 - vDotH, 5.0);
                    float cA = cRough * cRough;
                    float cD = dGgx(nDotH, cA);
                    float cAniso = clamp(uTransmissionParams.w, 0.0, 0.98);
                    if (cAniso > 0.001) {
                        float cAsp = sqrt(1.0 - 0.9 * cAniso);
                        float cAx = max(cA / cAsp, 0.001), cAy = max(cA * cAsp, 0.001);
                        float hT = dot(H, T), hB = dot(H, B);
                        float dA = (hT * hT) / (cAx * cAx) + (hB * hB) / (cAy * cAy) + nDotH * nDotH;
                        cD = 1.0 / max(PI * cAx * cAy * dA * dA, 1e-5);
                    }
                    float cSpec = (cD * gSmith(nDotV, nDotL, cRough) * cF) / max(4.0 * nDotV * nDotL, 1e-4);
                    brdf = brdf * coatTrans + coatW * cSpec;
                }
                float fuzzW = clamp(((texFlags2 & 512) != 0) ? sfxSample.r : uFilmFuzzWeights.x, 0.0, 1.0);
                if (fuzzW > 0.001) {
                    float grazing = pow(1.0 - nDotV, lerp(5.0, 1.5, uFuzzColorRough.w));
                    brdf += fuzzW * grazing * srgbToLinear(uFuzzColorRough.rgb) * 0.5;
                }
                radiance += throughput * brdf * (ptLightCol * keyIntensity) * nDotL;
            }
            // Thin-walled backlit transmission NEE
            float sssScale = clamp(uSubsurfaceExtra.x, 0.0, 10.0);
            float sssThickAtten = clamp(uTransmissionScatter.w, 0.05, 1.0);
            if (sssW > 0.001 && sssScale > 0.001 && uSubsurfaceParams.x > 0.5) {
                float nDotLBack = max(dot(-N, Ljit), 0.0);
                if (nDotLBack > 0.0) {
                    float g = clamp(uSubsurfaceParams.y, -1.0, 1.0);
                    float3 backSss = 0.5 * sssColor * (1.0 + g) * (nDotLBack / PI) * sssScale * sssThickAtten;
                    radiance += throughput * (1.0 - metalness) * sssW * backSss * (ptLightCol * keyIntensity);
                }
            }
            // Volumetric transmission scatter NEE (Henyey-Greenstein phase)
            float txWScat = clamp(uTransmissionParams.x, 0.0, 1.0);
            float3 txScatCol = srgbToLinear(uTransmissionScatter.rgb);
            if (txWScat > 0.001 && dot(txScatCol, txScatCol) > 1e-6) {
                float gTx = clamp(uTransmissionParams.z, -0.95, 0.95);
                float cosTheta = dot(V, -Ljit);
                float denom = max(1.0 + gTx * gTx - 2.0 * gTx * cosTheta, 1e-3);
                float hgPhase = clamp((1.0 - gTx * gTx) / (4.0 * PI * denom * sqrt(denom)), 0.05, 4.0);
                radiance += throughput * (1.0 - metalness) * txWScat * txScatCol * hgPhase * (ptLightCol * keyIntensity);
            }
        }
        }

        // Indirect bounce sampling (Coat / Specular GGX / Transmission Refraction / Diffuse)
        float coatW = coatWInit;
        float txW = clamp(uTransmissionParams.x, 0.0, 1.0);
        float3 fView = fresnelSchlick(nDotV, F0);
        float specProb = clamp(lerp(max(fView.r, max(fView.g, fView.b)), 1.0, metalness), 0.08, 0.95);
        float coatProb = coatW * 0.35;
        float remProb = max(1.0 - coatProb, 1e-3);
        float txProb = remProb * (1.0 - specProb) * txW * (1.0 - metalness);
        float xi = rand01(rng);

        float3 wi;
        bool transmitted = false;
        if (xi < coatProb) {
            float cRough = clamp(uCoatParams.y, 0.025, 1.0);
            float3 H = sampleGgxHalfVector(N, cRough, rng);
            wi = reflect(-V, H);
            if (dot(wi, geomN) <= 0.0) break;
            float cIor = max(uCoatParams.z, 1.0);
            float cF0 = pow((cIor - 1.0) / (cIor + 1.0), 2.0);
            float cF = cF0 + (1.0 - cF0) * pow(1.0 - max(dot(V, H), 0.0), 5.0);
            throughput *= (coatW * cF) / max(coatProb, 1e-3);
        } else if (xi < coatProb + remProb * specProb) {
            float3 H = sampleGgxHalfVector(N, roughness, rng);
            wi = reflect(-V, H);
            if (dot(wi, geomN) <= 0.0) break;
            float nDotL = max(dot(N, wi), 1e-4);
            float nDotH = max(dot(N, H), 1e-4);
            float vDotH = max(dot(V, H), 1e-4);
            float3 F = fresnelSchlick(vDotH, F0);
            float G = gSmith(nDotV, nDotL, roughness);
            float3 weight = F * (G * vDotH) / max(nDotV * nDotH * remProb * specProb, 1e-4);
            throughput *= min(weight, float3(6.0, 6.0, 6.0));
        } else if (xi < coatProb + remProb * specProb + txProb) {
            float3 H = sampleGgxHalfVector(N, roughness, rng);
            float eta = frontFace ? (1.0 / max(ior, 1.01)) : max(ior, 1.01);
            wi = refract(-V, H, eta);
            if (dot(wi, wi) < 1e-4) {
                wi = reflect(-V, H);
                if (dot(wi, geomN) <= 0.0) break;
            } else {
                wi = normalize(wi);
                transmitted = true;
            }
            float3 txTint = srgbToLinear(uTransmissionColor.rgb);
            if (uTransmissionParams.y > 0.001) {
                txTint = pow(max(txTint, float3(1e-4, 1e-4, 1e-4)), 1.0 / max(uTransmissionParams.y, 0.05));
            }
            throughput *= ((1.0 - fView) * (1.0 - metalness) * txW * txTint) / max(txProb, 1e-3);
        } else {
            wi = sampleCosineHemisphere(bentN, rng);
            if (dot(wi, geomN) <= 0.0) break;
            float diffProb = max(remProb * (1.0 - specProb) - txProb, 1e-3);
            throughput *= ((1.0 - fView) * (1.0 - metalness) * (1.0 - txW) * baseColor * ao) / diffProb;
        }

        // Russian roulette after bounce 1
        if (bounce >= 1u) {
            float p = clamp(max(throughput.r, max(throughput.g, throughput.b)), 0.05, 0.95);
            if (rand01(rng) > p) break;
            throughput /= p;
        }

        ro = transmitted ? (hitPos + wi * 0.003) : (hitPos + geomN * 0.002);
        rd = wi;
    }

    float fc = max(pc.fireflyClamp, 1.0);
    radiance = min(max(radiance, float3(0.0, 0.0, 0.0)), float3(fc, fc, fc));
    float4 accum;
    float4 outAlb;
    float4 outNrm;
    if (pc.sampleIndex == 0u) {
        accum = float4(radiance, 1.0);
        outAlb = firstAlbedo;
        outNrm = firstNormalDepth;
    } else {
        float4 prev = uAccumImg[id.xy];
        float w = 1.0 / float(pc.sampleIndex + 1u);
        accum = lerp(prev, float4(radiance, 1.0), w);
        outAlb = lerp(uAlbedoImg[id.xy], firstAlbedo, w);
        outNrm = lerp(uNormalImg[id.xy], firstNormalDepth, w);
        float nLen = length(outNrm.xyz);
        if (nLen > 1e-4) outNrm.xyz /= nLen;
    }
    uAccumImg[id.xy] = accum;
    uAlbedoImg[id.xy] = outAlb;
    uNormalImg[id.xy] = outNrm;
    uOutImg[id.xy] = float4(tonemap(accum.rgb, uCameraPos.w, int(uFlags1.w + 0.5)), 1.0);
}
