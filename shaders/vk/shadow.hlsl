// Vulkan Graphics Shader: Depth-Only / Alpha-Cutout Shadow Map & SSAO Depth Pass

[[vk::binding(0, 0)]] cbuffer FrameUniforms {
    float4x4 uModel;
    float4x4 uViewProj;
    float4x4 uLightViewProj;
    float4 uCameraPos;
    float4 uKeyDirIntensity;
    float4 uKeyColor;
    float4 uEnvParams;
    float4 uBaseColorWeight;
    float4 uBaseTintOpacity;
    float4 uRmaosFallback;
    float4 uSpecColorIor;
    float4 uEmissiveColorLum;
    float4 uCoatParams;
    float4 uCoatColorAbs;
    float4 uFuzzColorRough;
    float4 uFilmFuzzWeights;
    float4 uSubsurfaceColorW;
    float4 uSubsurfaceParams;
    float4 uFlags0;
    float4 uFlags1;
    float4 uViewportSize;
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
};

[[vk::binding(1, 0)]] Texture2D<float4> uBaseColorTex;
[[vk::binding(9, 0)]] SamplerState uLinearWrap;

struct PushConstants {
    float4x4 lightViewProj;
    float4x4 model;
};
[[vk::push_constant]] PushConstants pc;

struct VSIn {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(2)]] float2 uv0      : TEXCOORD0;
};

struct VSOut {
    float4 pos : SV_Position;
    [[vk::location(0)]] float2 uv0 : TEXCOORD0;
};

VSOut VSMain(VSIn input) {
    VSOut o;
    o.pos = mul(pc.lightViewProj, mul(pc.model, float4(input.position, 1.0)));
    o.uv0 = input.uv0 * max(uPreviewExtra.x, 0.01);
    return o;
}

void PSMain(VSOut input) {
    int alphaMode = int(uViewportSize.w + 0.5) & 7;
    if (alphaMode == 1 || alphaMode == 2 || alphaMode == 3) {
        int texFlags2 = int(uSubsurfaceBaseShape.w + 0.5);
        float opacity = ((texFlags2 & 4) != 0)
            ? uBaseColorTex.Sample(uLinearWrap, input.uv0).a
            : uBaseTintOpacity.w;
        float thresh = (alphaMode == 1) ? uViewportSize.z : max(uViewportSize.z, 0.25);
        if (opacity < thresh)
            discard;
    }
}
