// Vulkan Graphics Shader: XZ Ground Grid and Triangle Highlight Lines

struct PushConstants {
    float4x4 mvp;
    float4 constantColor;
    uint useConstantColor;
    uint pad0;
    uint pad1;
    uint pad2;
};
[[vk::push_constant]] PushConstants pc;

struct VSIn {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float4 color : COLOR;
};

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] float4 color : COLOR;
};

VSOut VSMain(VSIn input) {
    VSOut o;
    o.pos = mul(pc.mvp, float4(input.position, 1.0));
    o.color = pc.useConstantColor != 0u ? pc.constantColor : input.color;
    return o;
}

#include "tonemap_ops.hlsli"

// pad0 = 0: display target. pad0 = op + 1: glare HDR target, colours inverted through curve op.
float4 PSMain(VSOut input) : SV_Target {
    if (pc.pad0 != 0u)
        return float4(tmInverseCurve(input.color.rgb, int(pc.pad0) - 1), input.color.a);
    return input.color;
}
