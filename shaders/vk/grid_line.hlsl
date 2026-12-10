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

float4 PSMain(VSOut input) : SV_Target {
    return input.color;
}
