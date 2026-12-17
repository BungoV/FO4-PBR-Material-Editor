#pragma once

#include "previewmesh.h"
#include "vkcontext.h"

#include <QColor>
#include <QHash>
#include <QImage>
#include <QMatrix4x4>
#include <QPair>
#include <QString>
#include <QVector3D>
#include <QVector4D>

#include <cstdint>
#include <memory>

class OptixDenoiserEngine;

struct VkPbrFrameUniforms {
    float uModel[16];
    float uViewProj[16];
    float uLightViewProj[16];
    float uCameraPos[4];         // xyz = pos, w = exposure
    float uKeyDirIntensity[4];   // xyz = dir to light, w = intensity
    float uKeyColor[4];          // rgb = key color, w = envIntensity
    float uEnvParams[4];         // x = envYaw, y = prefilterMaxLod, z = shadowIntensity, w = shadowsEnabled
    float uBaseColorWeight[4];   // rgb = base fallback, w = base_weight
    float uBaseTintOpacity[4];   // rgb = base tint, w = geometry_opacity
    float uRmaosFallback[4];     // x = specular_roughness, y = base_metalness, z = ao, w = specular_weight
    float uSpecColorIor[4];      // rgb = specular_color, w = specular_ior
    float uEmissiveColorLum[4];  // rgb = emission_color, w = emission_luminance / 100.0
    float uCoatParams[4];        // x = coat_weight, y = coat_roughness, z = coat_ior, w = coat_darkening
    float uCoatColorAbs[4];      // rgb = coat_color, w = coat_absorption
    float uFuzzColorRough[4];    // rgb = fuzz_color, w = fuzz_roughness
    float uFilmFuzzWeights[4];   // x = fuzz_weight, y = thin_film_weight, z = thin_film_thickness, w = thin_film_ior
    float uSubsurfaceColorW[4];  // rgb = subsurface_color, w = subsurface_weight
    float uSubsurfaceParams[4];  // x = thin_walled, y = scatter_anisotropy, z = base_diffuse_roughness, w = normal_strength
    float uFlags0[4];            // x = useBaseMap, y = useNormalMap, z = useRmaosMap, w = useEmissiveMap
    float uFlags1[4];            // x = debugView, y = debugViewLeft, z = debugSplit, w = tonemapOp
    float uViewportSize[4];      // xy = pixel width/height, z = alphaTestThreshold, w = alphaTestEnabled
    float uParallaxParams[4];    // x = parallaxActive, y = parallaxDepth, z = heightCenter, w = heightFlags (bit0=blue, bit1=invert, bit2=emissiveAlphaTint)
    float uRmaosMapMask[4];      // x = useRoughMap, y = useMetalMap, z = useAoMap, w = useSpecWeightMap
    float uStateTint[4];         // rgb = multiply darken/tint, a = coat overlay blend (0..1)
    float uStateCoatColor[4];    // rgb = coat overlay sRGB color, a = roughness pull weight (0..1)
    float uStateParams[4];       // x = roughness target, y = metalness kill (0..1), z = thermal glow intensity, w = wet clearcoat boost (0..1)
    float uStateGlowColor[4];    // rgb = thermal glow sRGB color, a = up-facing directionality bias (0..1)
    float uSubsurfaceBaseShape[4]; // x = useBaseColor (0/1), y = saturation (0..4), z = brightness (0..4), w = texFlags2
    float uCustomEffects0[4];      // x = glints_weight, y = retro_weight, z = retro_roughness, w = spec_anisotropy
    float uCustomEffects1[4];      // x = geom_tangent, y = rim_intensity, z = rim_power, w = customFlags (bit0=rimUseNorm, bits1..2=rimLightMode, bit3=hasGlintsMap)
    float uFresnelRimColor0[4];    // rgb = rim start color (sRGB), w = rim_start
    float uFresnelRimColor1[4];    // rgb = rim end color (sRGB), w = rim_end
    float uTintColorR[4];          // rgb = tint color R (sRGB), w = active (0/1)
    float uTintColorG[4];          // rgb = tint color G (sRGB), w = active (0/1)
    float uTintColorB[4];          // rgb = tint color B (sRGB), w = active (0/1)
    float uTintColorA[4];          // rgb = tint color A (sRGB), w = active (0/1)
    float uDetailBentParams[4];    // x = detailStrength, y = detailScale, z = hasDetailNormal, w = hasBentNormal
    float uSubsurfaceExtra[4];     // x = subsurface_scale, y = specAaScale, z = rimOpacityFalloff, w = detail_normal_mask
    float uTransmissionParams[4];  // x = transmission_weight, y = transmission_depth, z = transmission_scatter_anisotropy, w = coat_roughness_anisotropy
    float uTransmissionColor[4];   // rgb = transmission_color (sRGB), w = distortion_strength
    float uTransmissionScatter[4]; // rgb = transmission_scatter (sRGB), w = subsurface_thickness_atten
    float uSurfaceDataExtra[4];    // x = curvature_val, y = curvature_mode (0=off,1=const,2=map), z = porosity_val, w = porosity_mode (0=off,1=const,2=map)
    float uPreviewExtra[4];        // x = uvTiling, y = wireframeOverlay, z = 0, w = 0
    float uFillDirIntensity[4];    // xyz = dir to fill light, w = fill intensity (0 = off)
    float uFillColor[4];           // rgb = fill light color (linear), w = 0
    float uRimDirIntensity[4];     // xyz = dir to rim/back light, w = rim intensity (0 = off)
    float uRimColor[4];            // rgb = rim light color (linear), w = 0
    float uUvTransform[4];         // xy = uvScale (incl. tiling + osc), zw = uvOffset (incl. scroll + osc)
    float uUvAnimExtra[4];         // x = uvRotRad, y = texFlags3 (20-bit mask), z = oscEmissiveMul, w = oscOpacityMul
};

struct VkPbrVertex {
    float pos[3];
    float normal[3];
    float uv0[2];
    float tangent[4];
    float color[4];
};

struct VkGridVertex {
    float pos[3];
    float color[4];
};

class VkPreviewRenderer {
public:
    VkPreviewRenderer();
    ~VkPreviewRenderer();

    bool initialize(QString* error = nullptr);
    void shutdown();
    bool isReady() const { return m_ready; }
    bool supportsRayQuery() const { return m_ready && m_ptPipeline != VK_NULL_HANDLE && VkContext::shared().supportsRayQuery(); }
    QString lastError() const { return m_lastError; }

    void setMesh(const PreviewMesh& mesh);
    void setEnvironment(const QVector<QImage>& faces);
    void setTextures(const QImage& base, const QColor& baseFallback,
                     const QImage& normal, const QColor& normalFallback,
                     const QImage& rmaos, const QColor& rmaosFallback,
                     const QImage& emissive, const QColor& emissiveFallback,
                     const QImage& specColor, const QColor& specColorFallback,
                     const QImage& height = QImage(), const QColor& heightFallback = QColor(128, 128, 128),
                     const QImage& subsurface = QImage(), const QColor& subsurfaceFallback = QColor(255, 255, 255, 255),
                     const QImage& coat = QImage(), const QColor& coatFallback = QColor(128, 128, 25, 255),
                     const QImage& surfaceFx = QImage(), const QColor& surfaceFxFallback = QColor(255, 255, 128, 255),
                     const QImage& tintMask = QImage(), const QColor& tintMaskFallback = QColor(0, 0, 0, 0),
                     const QImage& detailNormal = QImage(), const QColor& detailNormalFallback = QColor(128, 128, 255, 255),
                     const QImage& bentNormal = QImage(), const QColor& bentNormalFallback = QColor(128, 128, 255, 255),
                     const QImage& extraMasks = QImage(), const QColor& extraMasksFallback = QColor(255, 0, 255, 255),
                     const QImage& transmission = QImage(), const QColor& transmissionFallback = QColor(255, 255, 255, 255),
                     const QImage& txScatter = QImage(), const QColor& txScatterFallback = QColor(0, 0, 0, 64),
                     const QImage& coatColor = QImage(), const QColor& coatColorFallback = QColor(255, 255, 255, 0),
                     const QImage& fuzzColor = QImage(), const QColor& fuzzColorFallback = QColor(255, 255, 255, 128),
                     const QImage& sssParams = QImage(), const QColor& sssParamsFallback = QColor(255, 255, 128, 255),
                     const QImage& miscParams = QImage(), const QColor& miscParamsFallback = QColor(255, 0, 255, 51),
                     const QImage& miscParams2 = QImage(), const QColor& miscParams2Fallback = QColor(77, 255, 0, 128));

    struct CompanionMaterialData {
        QString cacheKey;
        QImage base;
        QImage normal;
        QImage rmaos;
        QImage emissive;
        QVector<QImage> envCubeFaces;
        QColor baseFallback = Qt::white;
        QVector3D tint{1.0f, 1.0f, 1.0f};
        QVector3D specularColor{1.0f, 1.0f, 1.0f};
        float iblIntensity = 1.0f;
        float opacity = 1.0f;
        float colorScale = 1.0f;
        float roughness = 0.5f;
        float metallic = 0.0f;
        float ao = 1.0f;
        float specularWeight = 1.0f;
        float normalStrength = 1.0f;
        QColor normalFallback = QColor(128, 128, 255);
        QColor emissiveColor = Qt::white;
        float emissiveIntensity = 0.0f;
        float emissiveMask = 1.0f;
        QVector4D uvTransform{1.0f, 1.0f, 0.0f, 0.0f};
        float uvRotation = 0.0f;
        int compositionMode = 0;
        float globalOpacity = 1.0f;
        float alphaThreshold = 0.5f;
        bool hasBase = false;
        bool hasNormal = false;
        bool hasRmaos = false;
        bool hasEmissive = false;
        bool overrideBaseColor = true;
        bool overrideOpacity = true;
        bool overrideNormal = true;
        bool useRoughness = false;
        bool useMetallic = false;
        bool useAo = false;
        bool useSpecularWeight = false;
        bool overrideEmissiveColor = true;
        bool overrideEmissiveMask = true;
    };

    void setCompanionMaterials(const QVector<CompanionMaterialData>& companions);

    struct SubmeshDraw {
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        int companionIndex = -1; // -1 = active edited material
    };

    struct RenderParams {
        int width = 512;
        int height = 512;
        int msaaSamples = 4;
        int backgroundMode = 0;
        float backgroundBlur = 0.0f;
        bool drawGround = false;
        QColor groundColor = QColor(0x7f, 0x7f, 0x7f);
        float groundScale = 1.0f;
        bool drawGrid = true;
        bool wireframe = false;
        bool wireframeOverlay = false;
        bool bloomEnabled = false;
        float bloomStrength = 0.4f;
        // Physical glare (Fraunhofer/Airy PSF at this f-number), applied to HDR before the
        // tonemap. Takes the place of the classic bloom when on; raster frames only.
        bool glareEnabled = false;
        float glareFNumber = 8.0f;
        bool ssaoEnabled = false;
        float ssaoStrength = 0.5f;
        QMatrix4x4 model;
        QMatrix4x4 viewProj;
        QMatrix4x4 invViewProj;
        QMatrix4x4 lightViewProj;
        VkPbrFrameUniforms uniforms{};
        QVector<SubmeshDraw> submeshDraws;
    };

    // Renders a full raster frame on the Vulkan GPU and returns the RGBA8 QImage.
    QImage renderFrame(const RenderParams& params);

    enum class TraceDenoiserMode {
        Auto = 0,          // OptiX RTX AI on NVIDIA RTX GPUs, else Vulkan A-Trous G-buffer wavelet
        OptiX = 1,         // NVIDIA OptiX RTX AI Tensor Core denoiser (falls back to Vulkan A-Trous if unavailable)
        VulkanAtrous = 2,  // Pure-Vulkan Albedo/Normal/Depth-guided A-Trous wavelet denoiser (all GPUs)
        Off = 3,           // Raw undenoised Monte Carlo path tracing
    };

    // Hardware-detected safe upper bound on path-trace samples per GPU submit (adapts to discrete/iGPU & VRAM).
    int maxTraceBatchSize() const;
    double targetTraceFrameMs() const;
    bool supportsOptixDenoiser() const;
    QString activeDenoiserName(TraceDenoiserMode mode) const;
    // Renders `batchSamples` progressive hardware Ray Query path-traced samples in one command buffer (sampleIndex == 0 resets accumulator).
    QImage renderPathTracedFrame(const RenderParams& params, int sampleIndex, int maxBounces = 4, float fireflyClamp = 20.0f, TraceDenoiserMode denoiserMode = TraceDenoiserMode::Auto, int batchSamples = 1);

private:
    bool createPipelines(QString* error);
    bool generateBrdfLut(QString* error);
    bool prefilterEnvironment(QString* error);
    void buildEnvironmentCdf(const QVector<QImage>& faces);
    bool ensureRenderTargets(uint32_t width, uint32_t height, VkSampleCountFlagBits samples, bool hdr = false);
    void destroyRenderTargets();
    bool createDefaultGrid();
    bool createGroundPlane();
    void updateTextureSlot(int slotIndex, const QImage& img, const QColor& fallback, bool srgb);
    bool buildBlas();
    bool buildTlas(const QMatrix4x4& model);
    void destroyRayTracingResources();

    bool m_ready = false;
    QString m_lastError;

    VkSampler m_linearWrap = VK_NULL_HANDLE;
    VkSampler m_linearClamp = VK_NULL_HANDLE;
    VkSampler m_nearestClamp = VK_NULL_HANDLE;

    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_meshDescLayout = VK_NULL_HANDLE;
    VkDescriptorSet m_meshDescSet = VK_NULL_HANDLE;
    VkDescriptorSet m_groundDescSet = VK_NULL_HANDLE;
    VkDescriptorSet m_wireOverlayDescSet = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_bgDescLayout = VK_NULL_HANDLE;
    VkDescriptorSet m_bgDescSet = VK_NULL_HANDLE;
    bool m_bgBoundPrefilter = false;
    VkDescriptorSetLayout m_bloomDescLayout = VK_NULL_HANDLE;
    VkDescriptorSet m_bloomDescSets[4] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet m_bloomSsaoDescSets[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDescriptorSet m_ssaoDescSet = VK_NULL_HANDLE;
    // Glare pyramid sets: [0..5] downsample into level k+1 ([0] from the resolve, [6] its from-SSAO twin),
    // [7..12] blur H at level k+1, [13..18] blur V + accumulate at level k+1, [19]/[20] composite (resolve / SSAO).
    static constexpr int kGlareLevels = 6;
    static constexpr int kGlareSetCount = 21;
    VkDescriptorSet m_glareDescSets[kGlareSetCount] = {};
    VkDescriptorSetLayout m_ptDescLayout = VK_NULL_HANDLE;
    VkDescriptorSet m_ptDescSet = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_ptAtrousDescLayout = VK_NULL_HANDLE;
    VkDescriptorSet m_ptAtrousDescSets[5] = {};

    VkPipelineLayout m_meshPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_bgPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_gridPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_shadowPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_bloomPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_glarePipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_ptPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_ptAtrousPipelineLayout = VK_NULL_HANDLE;

    VkRenderPass m_shadowRenderPass = VK_NULL_HANDLE;
    VkRenderPass m_mainRenderPass = VK_NULL_HANDLE;
    VkSampleCountFlagBits m_mainRenderPassSamples = VK_SAMPLE_COUNT_1_BIT;
    VkSampleCountFlagBits m_pipelineSamples = VK_SAMPLE_COUNT_1_BIT;
    bool m_mainRenderPassHdr = false; // RGBA16F scene target for physical glare
    bool m_pipelineHdr = false;

    VkPipeline m_shadowPipeline = VK_NULL_HANDLE;
    VkPipeline m_bgPipeline = VK_NULL_HANDLE;
    VkPipelineCache m_pipelineCache = VK_NULL_HANDLE;
    VkPipeline m_meshPipeline = VK_NULL_HANDLE;
    VkPipeline m_meshPremulPipeline = VK_NULL_HANDLE;
    VkPipeline m_meshAddPipeline = VK_NULL_HANDLE;
    VkPipeline m_meshMulPipeline = VK_NULL_HANDLE;
    VkPipeline m_meshWirePipeline = VK_NULL_HANDLE;
    VkPipeline m_gridPipeline = VK_NULL_HANDLE;
    VkPipeline m_bloomPipeline = VK_NULL_HANDLE;
    VkPipeline m_glarePipeline = VK_NULL_HANDLE;
    VkPipeline m_ptPipeline = VK_NULL_HANDLE;
    VkPipeline m_ptAtrousPipeline = VK_NULL_HANDLE;

    // Shadow map (2048x2048 D32F)
    VkImageHandle m_shadowDepth;
    VkFramebuffer m_shadowFb = VK_NULL_HANDLE;

    // Offscreen main render targets + bloom scratch + RT accumulator + readback staging
    VkImageHandle m_msaaColor;
    VkImageHandle m_resolveColor;
    VkImageHandle m_depth;
    VkImageHandle m_bloomA;
    VkImageHandle m_bloomB;
    VkImageHandle m_ssaoOut;
    VkImageHandle m_postOut;
    VkImageHandle m_sceneDepth;
    VkImageHandle m_ptAccum;
    VkImageHandle m_ptAlbedo;
    VkImageHandle m_ptNormal;
    VkImageHandle m_ptDenoiseA;
    VkImageHandle m_ptDenoiseB;
    VkBufferHandle m_ptHdrStaging;
    VkBufferHandle m_ptInteropBuf;
    void* m_ptInteropHandle = nullptr;
    VkImageHandle m_glareA[kGlareLevels]; // level k+1: downsampled scene, then the accumulated glare
    VkImageHandle m_glareB[kGlareLevels]; // level k+1: horizontal blur scratch
    VkFramebuffer m_mainFb = VK_NULL_HANDLE;
    VkFramebuffer m_sceneDepthFb = VK_NULL_HANDLE;
    VkBufferHandle m_readbackStaging;
    mutable std::unique_ptr<OptixDenoiserEngine> m_optixDenoiser;
    mutable bool m_optixChecked = false;
    uint32_t m_rtWidth = 0;
    uint32_t m_rtHeight = 0;
    VkSampleCountFlagBits m_rtSamples = VK_SAMPLE_COUNT_1_BIT;
    bool m_rtHdr = false;
    bool m_bloomDescDirty = true;
    bool m_ptDescDirty = true;
    bool m_ptImagesInitialized = false;

    // Uniform buffers (persistently mapped)
    VkBufferHandle m_uniformBuffer;
    VkBufferHandle m_groundUbo;
    VkBufferHandle m_wireOverlayUbo;

    struct CompanionSlot {
        VkBufferHandle ubo;
        VkImageHandle tex[4]; // 0=base, 1=normal, 2=rmaos, 3=emissive
        VkImageHandle envCube;
        float envCubeMaxMip = 0.0f;
        VkDescriptorSet descSet = VK_NULL_HANDLE;
        CompanionMaterialData data;
        QString uploadedKey;
        bool active = false;
    };
    static constexpr int kMaxCompanionSlots = 32;
    QVector<CompanionSlot> m_companionSlots;
    bool m_companionsDescDirty = false;

    // Mesh, ground & grid geometry
    VkBufferHandle m_meshVbo;
    VkBufferHandle m_meshIbo;
    uint32_t m_meshVertexCount = 0;
    uint32_t m_meshIndexCount = 0;
    VkBufferHandle m_groundVbo;
    VkBufferHandle m_groundIbo;
    VkBufferHandle m_gridVbo;
    uint32_t m_gridVertexCount = 0;

    // Hardware Ray Query acceleration structures (BLAS / TLAS)
    VkAccelerationStructureKHR m_blas = VK_NULL_HANDLE;
    VkBufferHandle m_blasBuffer;
    VkAccelerationStructureKHR m_tlas = VK_NULL_HANDLE;
    VkBufferHandle m_tlasBuffer;
    VkBufferHandle m_tlasInstanceBuffer;
    QMatrix4x4 m_tlasModel;
    bool m_blasDirty = true;
    bool m_tlasDirty = true;

    // Textures (0..12 core + 13..19 extended scalar/color maps)
    static constexpr int kSlotTextureCount = 20;
    VkImageHandle m_slotTextures[kSlotTextureCount];
    QPair<qint64, QRgb> m_slotKeys[kSlotTextureCount];
    VkImageHandle m_brdfLut;
    VkImageHandle m_envSource;
    VkImageHandle m_envPrefilter;
    VkBufferHandle m_envCdfBuffer;
    bool m_meshDescDirty = true;
    bool m_bgDescDirty = true;
};
