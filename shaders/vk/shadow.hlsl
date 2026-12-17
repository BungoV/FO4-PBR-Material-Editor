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
    float4 uFillDirIntensity;
    float4 uFillColor;
    float4 uRimDirIntensity;
    float4 uRimColor;
    float4 uUvTransform;
    float4 uUvAnimExtra;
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

float applyAddress1D(float c, int mode, out bool outOfBorder) {
    outOfBorder = false;
    if (mode == 1) { float t = frac(c * 0.5) * 2.0; return (t > 1.0) ? (2.0 - t) : t; }
    if (mode == 2) return clamp(c, 0.0, 1.0);
    if (mode == 3) { outOfBorder = (c < 0.0 || c > 1.0); return clamp(c, 0.0, 1.0); }
    if (mode == 4) return clamp(abs(c), 0.0, 1.0);
    return frac(c);
}

VSOut VSMain(VSIn input) {
    VSOut o;
    o.pos = mul(pc.lightViewProj, mul(pc.model, float4(input.position, 1.0)));
    float2 centered = input.uv0 - float2(0.5, 0.5);
    float s = sin(uUvAnimExtra.x), c = cos(uUvAnimExtra.x);
    float2 rotated = float2(centered.x * c - centered.y * s, centered.x * s + centered.y * c) + float2(0.5, 0.5);
    o.uv0 = rotated * uUvTransform.xy + uUvTransform.zw;
    return o;
}

void PSMain(VSOut input) {
    int alphaField = int(uViewportSize.w + 0.5);
    int alphaMode = alphaField & 7;
    if (alphaMode == 1 || alphaMode == 2 || alphaMode == 3) {
        int texFlags2 = int(uSubsurfaceBaseShape.w + 0.5);
        int hFlags = int(uParallaxParams.w + 0.5);
        int addrU = (hFlags >> 3) & 7;
        int addrV = (hFlags >> 6) & 7;
        int flatTiles = (hFlags >> 9) & 15;
        float2 rawUv = (flatTiles > 0) ? (input.uv0 * float(flatTiles)) : input.uv0;
        bool borderU = false, borderV = false;
        float2 uv = float2(applyAddress1D(rawUv.x, addrU, borderU), applyAddress1D(rawUv.y, addrV, borderV));
        bool isBorder = borderU || borderV;
        float sampledA = isBorder ? 1.0 : uBaseColorTex.Sample(uLinearWrap, uv).a;
        float opacity = saturate((((texFlags2 & 4) != 0) ? sampledA : uBaseTintOpacity.w) * uUvAnimExtra.w);
        if ((alphaField & 8) != 0 && alphaMode == 1) {
            float bayer = frac(dot(floor(input.pos.xy), float2(0.75487766, 0.56984029)));
            if (opacity < bayer) discard;
        } else {
            float thresh = (alphaMode == 1) ? uViewportSize.z : max(uViewportSize.z, 0.25);
            if (opacity < thresh) discard;
        }
    }
}
