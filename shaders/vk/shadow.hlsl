// Vulkan Graphics Shader: Depth-Only Shadow Map Pass

struct PushConstants {
    float4x4 lightViewProj;
    float4x4 model;
};
[[vk::push_constant]] PushConstants pc;

struct VSIn {
    [[vk::location(0)]] float3 position : POSITION;
};

float4 VSMain(VSIn input) : SV_Position {
    return mul(pc.lightViewProj, mul(pc.model, float4(input.position, 1.0)));
}
