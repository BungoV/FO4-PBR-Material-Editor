// Vulkan Graphics Shader: Studio / Skybox / Gradient Background

[[vk::binding(0, 0)]] TextureCube<float4> envTex;
[[vk::binding(1, 0)]] SamplerState envSampler;

struct PushConstants {
    float4x4 invViewProj;
    int backgroundMode;
    float envYaw;
    float envIntensity;
    float exposure;
    int tonemapOp;
    float envMaxLod;
    float pad0;
    float pad1;
};
[[vk::push_constant]] PushConstants pc;

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] float2 ndc : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.ndc = uv * 2.0 - 1.0;
    // Negative-height Vulkan viewport already flips Y so NDC +1 is top of screen.
    o.pos = float4(o.ndc.x, o.ndc.y, 1.0, 1.0);
    return o;
}

#include "tonemap_ops.hlsli"

float3 rotateY(float3 v, float angle) {
    float c = cos(angle), s = sin(angle);
    return float3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

// Modes 1-5 (flat/gradient/checker) return display units; the environment is tonemapped already.
float4 PSMainDisplay(VSOut input) {
    if (pc.backgroundMode == 5) {
        // UV-aligned power-of-two subdividing checkerboard for 2D view
        float4 wp = mul(pc.invViewProj, float4(input.ndc, 0.0, 1.0));
        float2 uv = (wp.xy / max(abs(wp.w), 1e-5)) * 0.5 + 0.5;
        float uvPerPx = max(length(ddx(uv)), length(ddy(uv)));
        float stepUv = exp2(floor(log2(max(uvPerPx * 16.0, 1e-6))));
        int2 cell = int2(floor(uv / stepUv));
        bool odd = ((cell.x + cell.y) & 1) != 0;
        return odd ? float4(38.0 / 255.0, 40.0 / 255.0, 44.0 / 255.0, 1.0)
                   : float4(31.0 / 255.0, 33.0 / 255.0, 36.0 / 255.0, 1.0);
    }
    if (pc.backgroundMode == 4) {
        // Static screen-space symmetric 16x16 checkerboard for 3D Checkerboard background
        int2 cell = int2(floor((input.pos.xy - float2(pc.pad0, pc.pad1)) / 16.0));
        bool odd = ((cell.x + cell.y) & 1) != 0;
        return odd ? float4(38.0 / 255.0, 40.0 / 255.0, 44.0 / 255.0, 1.0)
                   : float4(31.0 / 255.0, 33.0 / 255.0, 36.0 / 255.0, 1.0);
    }
    if (pc.backgroundMode == 1) return float4(0.145, 0.145, 0.148, 1.0);
    if (pc.backgroundMode == 2) return float4(0.055, 0.055, 0.057, 1.0);
    if (pc.backgroundMode == 3) {
        float t = clamp(input.ndc.y * 0.5 + 0.5, 0.0, 1.0);
        return float4(lerp(float3(0.10, 0.10, 0.105), float3(0.24, 0.24, 0.25), t), 1.0);
    }
    float4 worldNear = mul(pc.invViewProj, float4(input.ndc, -1.0, 1.0));
    float4 worldFar  = mul(pc.invViewProj, float4(input.ndc,  1.0, 1.0));
    float3 dir = normalize(worldFar.xyz / worldFar.w - worldNear.xyz / worldNear.w);
    float3 r = rotateY(dir, pc.envYaw);
    // Fallout/DDS cubemap convention (x, z, -y)
    float3 cubeDir = float3(r.x, r.z, -r.y);
    float lod = clamp(pc.envMaxLod, 0.0, 8.0);
    float3 radiance = envTex.SampleLevel(envSampler, cubeDir, lod).rgb * pc.envIntensity;
    return float4(tonemap(radiance, pc.exposure, pc.tonemapOp), 1.0);
}

float4 PSMain(VSOut input) : SV_Target {
    float4 c = PSMainDisplay(input);
    const bool displayUnits = pc.backgroundMode >= 1 && pc.backgroundMode <= 5;
    return float4(displayUnits ? displayToTarget(c.rgb, pc.tonemapOp) : c.rgb, c.a);
}
