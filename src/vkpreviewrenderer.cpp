#include "vkpreviewrenderer.h"
#include "previewenvironmentsettings.h"
#include "glareweights.h"

#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QVector3D>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

constexpr uint32_t kShadowMapSize = 2048u;
constexpr uint32_t kBrdfLutSize = 256u;
constexpr uint32_t kPrefilterSize = 128u;
constexpr uint32_t kPrefilterMips = 6u;

VkSampleCountFlagBits clampSampleCount(int requested, int maxSupported)
{
    const int s = std::min(requested, maxSupported);
    if (s >= 8) return VK_SAMPLE_COUNT_8_BIT;
    if (s >= 4) return VK_SAMPLE_COUNT_4_BIT;
    if (s >= 2) return VK_SAMPLE_COUNT_2_BIT;
    return VK_SAMPLE_COUNT_1_BIT;
}

void copyMat4(float dst[16], const QMatrix4x4& m)
{
    // QMatrix4x4::constData() is column-major; HLSL mul(M, v) with default
    // column-major packing matches QMatrix4x4 layout directly.
    std::memcpy(dst, m.constData(), sizeof(float) * 16);
}

QVector3D defaultStudioDir(int face, float u, float v)
{
    if (face == 0) return QVector3D( 1.0f, -v, -u).normalized();
    if (face == 1) return QVector3D(-1.0f, -v,  u).normalized();
    if (face == 2) return QVector3D( u,  1.0f,  v).normalized();
    if (face == 3) return QVector3D( u, -1.0f, -v).normalized();
    if (face == 4) return QVector3D( u, -v,  1.0f).normalized();
    return QVector3D(-u, -v, -1.0f).normalized();
}

QVector<QImage> makeDefaultStudioCubemap()
{
    constexpr int size = 64;
    QVector<QImage> faces(6);
    for (int f = 0; f < 6; ++f) {
        QImage img(size, size, QImage::Format_RGBA8888);
        for (int y = 0; y < size; ++y) {
            uchar* row = img.scanLine(y);
            for (int x = 0; x < size; ++x) {
                const QVector3D d = defaultStudioDir(f, 2.0f * (x + 0.5f) / size - 1.0f, 2.0f * (y + 0.5f) / size - 1.0f);
                const float up = std::clamp(d.z() * 0.5f + 0.5f, 0.0f, 1.0f);
                const float r = std::clamp(0.18f + 0.55f * up, 0.0f, 1.0f);
                const float g = std::clamp(0.20f + 0.58f * up, 0.0f, 1.0f);
                const float b = std::clamp(0.24f + 0.64f * up, 0.0f, 1.0f);
                row[x * 4 + 0] = uchar(r * 255.0f);
                row[x * 4 + 1] = uchar(g * 255.0f);
                row[x * 4 + 2] = uchar(b * 255.0f);
                row[x * 4 + 3] = 255;
            }
        }
        faces[f] = std::move(img);
    }
    return faces;
}

struct BgPushConstants {
    float invViewProj[16];
    int32_t backgroundMode;
    float envYaw;
    float envIntensity;
    float exposure;
    int32_t tonemapOp;
    float envMaxLod;
    float pad0;
    float pad1;
};

struct GridPushConstants {
    float mvp[16];
    float constantColor[4];
    uint32_t useConstantColor;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};

struct ShadowPushConstants {
    float lightViewProj[16];
    float model[16];
};

struct PrefilterPushConstants {
    float roughness;
    float sourceMaxLod;
    uint32_t mipSize;
    uint32_t sampleCount;
};

struct PostBloomPushConstants {
    uint32_t outW;
    uint32_t outH;
    uint32_t srcW;
    uint32_t srcH;
    uint32_t mode;
    float strength;
    float threshold;
    float pad;
};

struct GlarePushConstants {
    uint32_t outW;
    uint32_t outH;
    uint32_t srcW;
    uint32_t srcH;
    uint32_t mode;
    float sigma;
    int32_t tonemapOp;
    uint32_t hasCoarser;
    float weight[4];
    float keep[4];
};
static_assert(sizeof(GlarePushConstants) == 64, "GlarePush layout must match glare.hlsl");

struct PtPushConstants {
    float invViewProj[16];
    uint32_t width;
    uint32_t height;
    uint32_t sampleIndex;
    uint32_t backgroundMode;
    uint32_t maxBounces;
    float fireflyClamp;
    uint32_t drawGround;
    uint32_t pad2;
};

} // namespace

VkPreviewRenderer::VkPreviewRenderer()
{
    for (int i = 0; i < 13; ++i) m_slotKeys[i] = {-1, 0};
}

VkPreviewRenderer::~VkPreviewRenderer()
{
    shutdown();
}

bool VkPreviewRenderer::initialize(QString* error)
{
    if (m_ready) return true;
    VkContext& ctx = VkContext::shared();
    if (!ctx.initialize(&m_lastError)) {
        if (error) *error = m_lastError;
        return false;
    }

    // Load persisted Vulkan pipeline cache so subsequent launches skip SPIR-V -> GPU ISA recompilation.
    {
        QByteArray cacheBytes;
        const QString cacheDir = PreviewEnvironmentSettings::portableCacheDir();
        const QString cachePath = cacheDir + QStringLiteral("/vk_pipeline_cache.bin");
        QFile f(cachePath);
        if (f.open(QIODevice::ReadOnly)) cacheBytes = f.readAll();
        VkPipelineCacheCreateInfo cacheInfo{};
        cacheInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
        cacheInfo.initialDataSize = size_t(cacheBytes.size());
        cacheInfo.pInitialData = cacheBytes.isEmpty() ? nullptr : cacheBytes.constData();
        vkCreatePipelineCache(ctx.device(), &cacheInfo, nullptr, &m_pipelineCache);
    }

    m_linearWrap = ctx.createSampler(true, false, 16.0f, true);
    m_linearClamp = ctx.createSampler(true, true, 16.0f, false);
    m_nearestClamp = ctx.createSampler(false, true, 0.0f, false);
    if (!m_linearWrap || !m_linearClamp || !m_nearestClamp) {
        m_lastError = QStringLiteral("Failed to create Vulkan samplers.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    if (!ctx.createBuffer(sizeof(VkPbrFrameUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_uniformBuffer, true) ||
        !ctx.createBuffer(sizeof(VkPbrFrameUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_groundUbo, true) ||
        !ctx.createBuffer(sizeof(VkPbrFrameUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_wireOverlayUbo, true)) {
        m_lastError = QStringLiteral("Failed to create Vulkan uniform buffer.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    // Shadow depth image (2048x2048 D32F)
    if (!ctx.createImage(kShadowMapSize, kShadowMapSize, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                         VK_FORMAT_D32_SFLOAT,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         0, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_2D, m_shadowDepth)) {
        m_lastError = QStringLiteral("Failed to create Vulkan shadow depth image.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }
    ctx.executeImmediate([&](VkCommandBuffer cmd) {
        VkContext::transitionImageLayout(cmd, m_shadowDepth.image, VK_IMAGE_LAYOUT_UNDEFINED,
                                         VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT);
    });

    // Default solid fallback textures (0..12)
    const QColor defaults[13] = {
        Qt::white, QColor(128, 128, 255), QColor(128, 0, 255, 255), Qt::black, Qt::white,
        QColor(128, 128, 128), Qt::white, QColor(128, 128, 25, 255), QColor(255, 255, 128, 255),
        QColor(0, 0, 0, 0), QColor(128, 128, 255, 255), QColor(128, 128, 255, 255), QColor(255, 0, 255, 255)
    };
    for (int i = 0; i < 13; ++i) {
        if (!ctx.uploadSolid2D(defaults[i], m_slotTextures[i])) {
            m_lastError = QStringLiteral("Failed to upload fallback Vulkan texture %1.").arg(i);
            if (error) *error = m_lastError;
            shutdown();
            return false;
        }
        m_slotKeys[i] = {0, defaults[i].rgba()};
    }

    if (!generateBrdfLut(&m_lastError)) {
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    // Default studio environment cubemap + prefilter
    setEnvironment(makeDefaultStudioCubemap());

    // Descriptor pool + layouts
    std::vector<VkDescriptorPoolSize> poolSizes{
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 96 + 2 * kGlareSetCount},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 32 + kGlareSetCount},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 24 + kGlareSetCount},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8},
    };
    if (ctx.supportsRayQuery()) {
        poolSizes.push_back({VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 4});
    }
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 20 + kGlareSetCount;
    poolInfo.poolSizeCount = uint32_t(poolSizes.size());
    poolInfo.pPoolSizes = poolSizes.data();
    if (vkCreateDescriptorPool(ctx.device(), &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS) {
        m_lastError = QStringLiteral("vkCreateDescriptorPool failed.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    // Mesh descriptor set layout (binding 0 = UBO, 1..8 = sampled images, 9..11 = samplers, 12..19 = extra sampled images)
    std::array<VkDescriptorSetLayoutBinding, 20> meshBindings{};
    meshBindings[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    for (uint32_t i = 1; i <= 8; ++i)
        meshBindings[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    for (uint32_t i = 9; i <= 11; ++i)
        meshBindings[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    for (uint32_t i = 12; i <= 19; ++i)
        meshBindings[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};

    VkDescriptorSetLayoutCreateInfo meshLayoutInfo{};
    meshLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    meshLayoutInfo.bindingCount = uint32_t(meshBindings.size());
    meshLayoutInfo.pBindings = meshBindings.data();
    if (vkCreateDescriptorSetLayout(ctx.device(), &meshLayoutInfo, nullptr, &m_meshDescLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create mesh descriptor set layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    // Background descriptor set layout (binding 0 = env cubemap, 1 = sampler)
    std::array<VkDescriptorSetLayoutBinding, 2> bgBindings{{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo bgLayoutInfo{};
    bgLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    bgLayoutInfo.bindingCount = uint32_t(bgBindings.size());
    bgLayoutInfo.pBindings = bgBindings.data();
    if (vkCreateDescriptorSetLayout(ctx.device(), &bgLayoutInfo, nullptr, &m_bgDescLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create background descriptor set layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    // Bloom post-FX compute descriptor set layout (0=src0, 1=src1, 2=sampler, 3=dst)
    std::array<VkDescriptorSetLayoutBinding, 4> bloomBindings{{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_SAMPLER,       1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo bloomLayoutInfo{};
    bloomLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    bloomLayoutInfo.bindingCount = uint32_t(bloomBindings.size());
    bloomLayoutInfo.pBindings = bloomBindings.data();
    if (vkCreateDescriptorSetLayout(ctx.device(), &bloomLayoutInfo, nullptr, &m_bloomDescLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create bloom descriptor set layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    // Allocate descriptor sets (mesh, ground, bg, 4 bloom stages, 2 bloom-after-ssao stages, ssao, denoise, wireOverlay)
    VkDescriptorSetLayout layouts[12] = {
        m_meshDescLayout, m_meshDescLayout, m_bgDescLayout,
        m_bloomDescLayout, m_bloomDescLayout, m_bloomDescLayout, m_bloomDescLayout,
        m_bloomDescLayout, m_bloomDescLayout, m_bloomDescLayout, m_bloomDescLayout,
        m_meshDescLayout
    };
    VkDescriptorSet sets[12] = {};
    VkDescriptorSetAllocateInfo dsAlloc{};
    dsAlloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsAlloc.descriptorPool = m_descriptorPool;
    dsAlloc.descriptorSetCount = 12;
    dsAlloc.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(ctx.device(), &dsAlloc, sets) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to allocate Vulkan descriptor sets.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }
    m_meshDescSet = sets[0];
    m_groundDescSet = sets[1];
    m_bgDescSet = sets[2];
    for (int i = 0; i < 4; ++i) m_bloomDescSets[i] = sets[3 + i];
    m_bloomSsaoDescSets[0] = sets[7];
    m_bloomSsaoDescSets[1] = sets[8];
    m_ssaoDescSet = sets[9];
    m_denoiseDescSet = sets[10];
    m_wireOverlayDescSet = sets[11];

    // Physical glare pyramid sets (same 4-binding layout as bloom)
    {
        std::array<VkDescriptorSetLayout, kGlareSetCount> glareLayouts;
        glareLayouts.fill(m_bloomDescLayout);
        VkDescriptorSetAllocateInfo gAlloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, m_descriptorPool,
                                           uint32_t(kGlareSetCount), glareLayouts.data()};
        if (vkAllocateDescriptorSets(ctx.device(), &gAlloc, m_glareDescSets) != VK_SUCCESS) {
            m_lastError = QStringLiteral("Failed to allocate glare descriptor sets.");
            if (error) *error = m_lastError;
            shutdown();
            return false;
        }
    }

    // Optional Ray Query Path Tracer descriptor set layout + set
    if (ctx.supportsRayQuery()) {
        std::array<VkDescriptorSetLayoutBinding, 21> ptBindings{{
            {0,  VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,             1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1,  VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {2,  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {3,  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {4,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {5,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {6,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {7,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {8,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {9,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {10, VK_DESCRIPTOR_TYPE_SAMPLER,                    1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {11, VK_DESCRIPTOR_TYPE_SAMPLER,                    1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {12, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {13, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {14, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {15, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {17, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {18, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {19, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {20, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        }};
        VkDescriptorSetLayoutCreateInfo ptLayoutInfo{};
        ptLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ptLayoutInfo.bindingCount = uint32_t(ptBindings.size());
        ptLayoutInfo.pBindings = ptBindings.data();
        if (vkCreateDescriptorSetLayout(ctx.device(), &ptLayoutInfo, nullptr, &m_ptDescLayout) == VK_SUCCESS) {
            VkDescriptorSetAllocateInfo ptAlloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, m_descriptorPool, 1, &m_ptDescLayout};
            vkAllocateDescriptorSets(ctx.device(), &ptAlloc, &m_ptDescSet);
        }
    }

    // Shadow render pass + framebuffer
    VkAttachmentDescription shadowDepthAtt{};
    shadowDepthAtt.format = VK_FORMAT_D32_SFLOAT;
    shadowDepthAtt.samples = VK_SAMPLE_COUNT_1_BIT;
    shadowDepthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    shadowDepthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    shadowDepthAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    shadowDepthAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    shadowDepthAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    shadowDepthAtt.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    VkAttachmentReference shadowDepthRef{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription shadowSubpass{};
    shadowSubpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    shadowSubpass.pDepthStencilAttachment = &shadowDepthRef;

    VkSubpassDependency shadowDepOut{};
    shadowDepOut.srcSubpass = 0;
    shadowDepOut.dstSubpass = VK_SUBPASS_EXTERNAL;
    shadowDepOut.srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    shadowDepOut.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    shadowDepOut.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    shadowDepOut.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo shadowRpInfo{};
    shadowRpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    shadowRpInfo.attachmentCount = 1;
    shadowRpInfo.pAttachments = &shadowDepthAtt;
    shadowRpInfo.subpassCount = 1;
    shadowRpInfo.pSubpasses = &shadowSubpass;
    shadowRpInfo.dependencyCount = 1;
    shadowRpInfo.pDependencies = &shadowDepOut;
    if (vkCreateRenderPass(ctx.device(), &shadowRpInfo, nullptr, &m_shadowRenderPass) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create shadow render pass.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    VkFramebufferCreateInfo shadowFbInfo{};
    shadowFbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    shadowFbInfo.renderPass = m_shadowRenderPass;
    shadowFbInfo.attachmentCount = 1;
    shadowFbInfo.pAttachments = &m_shadowDepth.view;
    shadowFbInfo.width = kShadowMapSize;
    shadowFbInfo.height = kShadowMapSize;
    shadowFbInfo.layers = 1;
    if (vkCreateFramebuffer(ctx.device(), &shadowFbInfo, nullptr, &m_shadowFb) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create shadow framebuffer.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    // Pipeline layouts
    VkPipelineLayoutCreateInfo meshPlInfo{};
    meshPlInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    meshPlInfo.setLayoutCount = 1;
    meshPlInfo.pSetLayouts = &m_meshDescLayout;
    if (vkCreatePipelineLayout(ctx.device(), &meshPlInfo, nullptr, &m_meshPipelineLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create mesh pipeline layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    VkPushConstantRange bgPcRange{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BgPushConstants)};
    VkPipelineLayoutCreateInfo bgPlInfo{};
    bgPlInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    bgPlInfo.setLayoutCount = 1;
    bgPlInfo.pSetLayouts = &m_bgDescLayout;
    bgPlInfo.pushConstantRangeCount = 1;
    bgPlInfo.pPushConstantRanges = &bgPcRange;
    if (vkCreatePipelineLayout(ctx.device(), &bgPlInfo, nullptr, &m_bgPipelineLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create background pipeline layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    VkPushConstantRange gridPcRange{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(GridPushConstants)};
    VkPipelineLayoutCreateInfo gridPlInfo{};
    gridPlInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    gridPlInfo.pushConstantRangeCount = 1;
    gridPlInfo.pPushConstantRanges = &gridPcRange;
    if (vkCreatePipelineLayout(ctx.device(), &gridPlInfo, nullptr, &m_gridPipelineLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create grid pipeline layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    VkPushConstantRange shadowPcRange{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(ShadowPushConstants)};
    VkPipelineLayoutCreateInfo shadowPlInfo{};
    shadowPlInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    shadowPlInfo.setLayoutCount = 1;
    shadowPlInfo.pSetLayouts = &m_meshDescLayout;
    shadowPlInfo.pushConstantRangeCount = 1;
    shadowPlInfo.pPushConstantRanges = &shadowPcRange;
    if (vkCreatePipelineLayout(ctx.device(), &shadowPlInfo, nullptr, &m_shadowPipelineLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create shadow pipeline layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    VkPushConstantRange bloomPcRange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PostBloomPushConstants)};
    VkPipelineLayoutCreateInfo bloomPlInfo{};
    bloomPlInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    bloomPlInfo.setLayoutCount = 1;
    bloomPlInfo.pSetLayouts = &m_bloomDescLayout;
    bloomPlInfo.pushConstantRangeCount = 1;
    bloomPlInfo.pPushConstantRanges = &bloomPcRange;
    if (vkCreatePipelineLayout(ctx.device(), &bloomPlInfo, nullptr, &m_bloomPipelineLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create bloom pipeline layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }
    VkPushConstantRange glarePcRange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(GlarePushConstants)};
    VkPipelineLayoutCreateInfo glarePlInfo = bloomPlInfo;
    glarePlInfo.pPushConstantRanges = &glarePcRange;
    if (vkCreatePipelineLayout(ctx.device(), &glarePlInfo, nullptr, &m_glarePipelineLayout) != VK_SUCCESS) {
        m_lastError = QStringLiteral("Failed to create glare pipeline layout.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }

    if (m_ptDescLayout) {
        VkPushConstantRange ptPcRange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PtPushConstants)};
        VkPipelineLayoutCreateInfo ptPlInfo{};
        ptPlInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        ptPlInfo.setLayoutCount = 1;
        ptPlInfo.pSetLayouts = &m_ptDescLayout;
        ptPlInfo.pushConstantRangeCount = 1;
        ptPlInfo.pPushConstantRanges = &ptPcRange;
        vkCreatePipelineLayout(ctx.device(), &ptPlInfo, nullptr, &m_ptPipelineLayout);
    }

    // Create default render target (512x512, 4x MSAA) and pipelines
    const VkSampleCountFlagBits initSamples = clampSampleCount(4, ctx.maxMsaaSamples());
    if (!ensureRenderTargets(512, 512, initSamples)) {
        m_lastError = QStringLiteral("Failed to create Vulkan offscreen render targets.");
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }
    if (!createPipelines(&m_lastError)) {
        if (error) *error = m_lastError;
        shutdown();
        return false;
    }
    if (m_pipelineCache) {
        size_t dataSize = 0;
        if (vkGetPipelineCacheData(ctx.device(), m_pipelineCache, &dataSize, nullptr) == VK_SUCCESS && dataSize > 0) {
            QByteArray out(int(dataSize), Qt::Uninitialized);
            if (vkGetPipelineCacheData(ctx.device(), m_pipelineCache, &dataSize, out.data()) == VK_SUCCESS) {
                const QString cacheDir = PreviewEnvironmentSettings::portableCacheDir();
                QDir().mkpath(cacheDir);
                QSaveFile sf(cacheDir + QStringLiteral("/vk_pipeline_cache.bin"));
                if (sf.open(QIODevice::WriteOnly)) {
                    sf.write(out.constData(), qint64(dataSize));
                    sf.commit();
                }
            }
        }
    }
    createDefaultGrid();
    createGroundPlane();

    m_meshDescDirty = true;
    m_bgDescDirty = true;
    m_ready = true;
    return true;
}

void VkPreviewRenderer::shutdown()
{
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();
    if (dev != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(dev);
        destroyRenderTargets();
        destroyRayTracingResources();
        if (m_shadowPipeline) { vkDestroyPipeline(dev, m_shadowPipeline, nullptr); m_shadowPipeline = VK_NULL_HANDLE; }
        if (m_bgPipeline) { vkDestroyPipeline(dev, m_bgPipeline, nullptr); m_bgPipeline = VK_NULL_HANDLE; }
        if (m_meshPipeline) { vkDestroyPipeline(dev, m_meshPipeline, nullptr); m_meshPipeline = VK_NULL_HANDLE; }
        if (m_meshPremulPipeline) { vkDestroyPipeline(dev, m_meshPremulPipeline, nullptr); m_meshPremulPipeline = VK_NULL_HANDLE; }
        if (m_meshAddPipeline) { vkDestroyPipeline(dev, m_meshAddPipeline, nullptr); m_meshAddPipeline = VK_NULL_HANDLE; }
        if (m_meshMulPipeline) { vkDestroyPipeline(dev, m_meshMulPipeline, nullptr); m_meshMulPipeline = VK_NULL_HANDLE; }
        if (m_meshWirePipeline) { vkDestroyPipeline(dev, m_meshWirePipeline, nullptr); m_meshWirePipeline = VK_NULL_HANDLE; }
        if (m_gridPipeline) { vkDestroyPipeline(dev, m_gridPipeline, nullptr); m_gridPipeline = VK_NULL_HANDLE; }
        if (m_bloomPipeline) { vkDestroyPipeline(dev, m_bloomPipeline, nullptr); m_bloomPipeline = VK_NULL_HANDLE; }
        if (m_glarePipeline) { vkDestroyPipeline(dev, m_glarePipeline, nullptr); m_glarePipeline = VK_NULL_HANDLE; }
        if (m_ptPipeline) { vkDestroyPipeline(dev, m_ptPipeline, nullptr); m_ptPipeline = VK_NULL_HANDLE; }
        if (m_pipelineCache) { vkDestroyPipelineCache(dev, m_pipelineCache, nullptr); m_pipelineCache = VK_NULL_HANDLE; }
        if (m_shadowFb) { vkDestroyFramebuffer(dev, m_shadowFb, nullptr); m_shadowFb = VK_NULL_HANDLE; }
        if (m_shadowRenderPass) { vkDestroyRenderPass(dev, m_shadowRenderPass, nullptr); m_shadowRenderPass = VK_NULL_HANDLE; }
        if (m_mainRenderPass) { vkDestroyRenderPass(dev, m_mainRenderPass, nullptr); m_mainRenderPass = VK_NULL_HANDLE; }
        if (m_meshPipelineLayout) { vkDestroyPipelineLayout(dev, m_meshPipelineLayout, nullptr); m_meshPipelineLayout = VK_NULL_HANDLE; }
        if (m_bgPipelineLayout) { vkDestroyPipelineLayout(dev, m_bgPipelineLayout, nullptr); m_bgPipelineLayout = VK_NULL_HANDLE; }
        if (m_gridPipelineLayout) { vkDestroyPipelineLayout(dev, m_gridPipelineLayout, nullptr); m_gridPipelineLayout = VK_NULL_HANDLE; }
        if (m_shadowPipelineLayout) { vkDestroyPipelineLayout(dev, m_shadowPipelineLayout, nullptr); m_shadowPipelineLayout = VK_NULL_HANDLE; }
        if (m_bloomPipelineLayout) { vkDestroyPipelineLayout(dev, m_bloomPipelineLayout, nullptr); m_bloomPipelineLayout = VK_NULL_HANDLE; }
        if (m_glarePipelineLayout) { vkDestroyPipelineLayout(dev, m_glarePipelineLayout, nullptr); m_glarePipelineLayout = VK_NULL_HANDLE; }
        if (m_ptPipelineLayout) { vkDestroyPipelineLayout(dev, m_ptPipelineLayout, nullptr); m_ptPipelineLayout = VK_NULL_HANDLE; }
        if (m_meshDescLayout) { vkDestroyDescriptorSetLayout(dev, m_meshDescLayout, nullptr); m_meshDescLayout = VK_NULL_HANDLE; }
        if (m_bgDescLayout) { vkDestroyDescriptorSetLayout(dev, m_bgDescLayout, nullptr); m_bgDescLayout = VK_NULL_HANDLE; }
        if (m_bloomDescLayout) { vkDestroyDescriptorSetLayout(dev, m_bloomDescLayout, nullptr); m_bloomDescLayout = VK_NULL_HANDLE; }
        if (m_ptDescLayout) { vkDestroyDescriptorSetLayout(dev, m_ptDescLayout, nullptr); m_ptDescLayout = VK_NULL_HANDLE; }
        if (m_descriptorPool) { vkDestroyDescriptorPool(dev, m_descriptorPool, nullptr); m_descriptorPool = VK_NULL_HANDLE; }
        if (m_linearWrap) { vkDestroySampler(dev, m_linearWrap, nullptr); m_linearWrap = VK_NULL_HANDLE; }
        if (m_linearClamp) { vkDestroySampler(dev, m_linearClamp, nullptr); m_linearClamp = VK_NULL_HANDLE; }
        if (m_nearestClamp) { vkDestroySampler(dev, m_nearestClamp, nullptr); m_nearestClamp = VK_NULL_HANDLE; }
        ctx.destroyImage(m_shadowDepth);
        ctx.destroyImage(m_brdfLut);
        ctx.destroyImage(m_envSource);
        ctx.destroyImage(m_envPrefilter);
        for (int i = 0; i < 13; ++i) ctx.destroyImage(m_slotTextures[i]);
        ctx.destroyBuffer(m_uniformBuffer);
        ctx.destroyBuffer(m_groundUbo);
        ctx.destroyBuffer(m_wireOverlayUbo);
        ctx.destroyBuffer(m_meshVbo);
        ctx.destroyBuffer(m_meshIbo);
        ctx.destroyBuffer(m_groundVbo);
        ctx.destroyBuffer(m_groundIbo);
        ctx.destroyBuffer(m_gridVbo);
    }
    m_ready = false;
}

bool VkPreviewRenderer::generateBrdfLut(QString* error)
{
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();
    if (!ctx.createImage(kBrdfLutSize, kBrdfLutSize, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                         VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_brdfLut)) {
        if (error) *error = QStringLiteral("Failed to create BRDF LUT Vulkan image.");
        return false;
    }

    VkShaderModule csMod = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/brdf_lut.comp.spv"), error);
    if (!csMod) return false;

    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dslInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(dev, &dslInfo, nullptr, &dsl);

    VkPipelineLayoutCreateInfo plInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &dsl, 0, nullptr};
    VkPipelineLayout pl = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &plInfo, nullptr, &pl);

    VkComputePipelineCreateInfo cpInfo{};
    cpInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpInfo.stage.module = csMod;
    cpInfo.stage.pName = "CSMain";
    cpInfo.layout = pl;
    VkPipeline pipe = VK_NULL_HANDLE;
    const VkResult pipeRes = vkCreateComputePipelines(dev, m_pipelineCache, 1, &cpInfo, nullptr, &pipe);

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1};
    VkDescriptorPoolCreateInfo dpInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &poolSize};
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(dev, &dpInfo, nullptr, &pool);

    VkDescriptorSetAllocateInfo dsAlloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1, &dsl};
    VkDescriptorSet ds = VK_NULL_HANDLE;
    vkAllocateDescriptorSets(dev, &dsAlloc, &ds);

    VkDescriptorImageInfo imgInfo{VK_NULL_HANDLE, m_brdfLut.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &imgInfo, nullptr, nullptr};
    vkUpdateDescriptorSets(dev, 1, &write, 0, nullptr);

    bool ok = (pipeRes == VK_SUCCESS);
    if (ok) {
        ok = ctx.executeImmediate([&](VkCommandBuffer cmd) {
            VkContext::transitionImageLayout(cmd, m_brdfLut.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
            vkCmdDispatch(cmd, (kBrdfLutSize + 7) / 8, (kBrdfLutSize + 7) / 8, 1);
            VkContext::transitionImageLayout(cmd, m_brdfLut.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
        });
    }

    vkDestroyDescriptorPool(dev, pool, nullptr);
    if (pipe) vkDestroyPipeline(dev, pipe, nullptr);
    vkDestroyPipelineLayout(dev, pl, nullptr);
    vkDestroyDescriptorSetLayout(dev, dsl, nullptr);
    vkDestroyShaderModule(dev, csMod, nullptr);
    if (!ok && error) *error = QStringLiteral("BRDF LUT compute dispatch failed.");
    return ok;
}

bool VkPreviewRenderer::prefilterEnvironment(QString* error)
{
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();
    if (!m_envSource.view) return false;

    if (!ctx.createImage(kPrefilterSize, kPrefilterSize, kPrefilterMips, 6, VK_SAMPLE_COUNT_1_BIT,
                         VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                         VK_IMAGE_VIEW_TYPE_CUBE, m_envPrefilter)) {
        if (error) *error = QStringLiteral("Failed to create prefiltered environment cubemap.");
        return false;
    }

    VkShaderModule csMod = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/prefilter_env.comp.spv"), error);
    if (!csMod) return false;

    std::array<VkDescriptorSetLayoutBinding, 3> bindings{{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    }};
    VkDescriptorSetLayoutCreateInfo dslInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, uint32_t(bindings.size()), bindings.data()};
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(dev, &dslInfo, nullptr, &dsl);

    VkPushConstantRange pcRange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PrefilterPushConstants)};
    VkPipelineLayoutCreateInfo plInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &dsl, 1, &pcRange};
    VkPipelineLayout pl = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &plInfo, nullptr, &pl);

    VkComputePipelineCreateInfo cpInfo{};
    cpInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpInfo.stage.module = csMod;
    cpInfo.stage.pName = "CSMain";
    cpInfo.layout = pl;
    VkPipeline pipe = VK_NULL_HANDLE;
    const VkResult pipeRes = vkCreateComputePipelines(dev, m_pipelineCache, 1, &cpInfo, nullptr, &pipe);

    std::array<VkDescriptorPoolSize, 3> poolSizes{{
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kPrefilterMips},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kPrefilterMips},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kPrefilterMips},
    }};
    VkDescriptorPoolCreateInfo dpInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, kPrefilterMips, uint32_t(poolSizes.size()), poolSizes.data()};
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(dev, &dpInfo, nullptr, &pool);

    std::vector<VkImageView> mipViews(kPrefilterMips, VK_NULL_HANDLE);
    std::vector<VkDescriptorSet> sets(kPrefilterMips, VK_NULL_HANDLE);
    std::vector<VkDescriptorSetLayout> setLayouts(kPrefilterMips, dsl);
    VkDescriptorSetAllocateInfo dsAlloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, kPrefilterMips, setLayouts.data()};
    vkAllocateDescriptorSets(dev, &dsAlloc, sets.data());

    for (uint32_t mip = 0; mip < kPrefilterMips; ++mip) {
        VkImageViewCreateInfo vInfo{};
        vInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vInfo.image = m_envPrefilter.image;
        vInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        vInfo.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        vInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 6};
        vkCreateImageView(dev, &vInfo, nullptr, &mipViews[mip]);

        VkDescriptorImageInfo srcInfo{VK_NULL_HANDLE, m_envSource.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo sampInfo{m_linearClamp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkDescriptorImageInfo dstInfo{VK_NULL_HANDLE, mipViews[mip], VK_IMAGE_LAYOUT_GENERAL};
        std::array<VkWriteDescriptorSet, 3> writes{{
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[mip], 0, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &srcInfo, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[mip], 1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &sampInfo, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[mip], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dstInfo, nullptr, nullptr},
        }};
        vkUpdateDescriptorSets(dev, uint32_t(writes.size()), writes.data(), 0, nullptr);
    }

    bool ok = (pipeRes == VK_SUCCESS);
    if (ok) {
        ok = ctx.executeImmediate([&](VkCommandBuffer cmd) {
            VkContext::transitionImageLayout(cmd, m_envPrefilter.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                             VK_IMAGE_ASPECT_COLOR_BIT, 0, kPrefilterMips, 0, 6);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            for (uint32_t mip = 0; mip < kPrefilterMips; ++mip) {
                const uint32_t mipSize = std::max(1u, kPrefilterSize >> mip);
                PrefilterPushConstants pc{};
                pc.roughness = float(mip) / float(kPrefilterMips - 1);
                pc.sourceMaxLod = float(std::max(0, int(m_envSource.mipLevels) - 1));
                pc.mipSize = mipSize;
                pc.sampleCount = (mip == 0) ? 1u : ((mip + 1u == kPrefilterMips) ? 512u : 256u);
                vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &sets[mip], 0, nullptr);
                vkCmdDispatch(cmd, (mipSize + 7) / 8, (mipSize + 7) / 8, 6);
            }
            VkContext::transitionImageLayout(cmd, m_envPrefilter.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                             VK_IMAGE_ASPECT_COLOR_BIT, 0, kPrefilterMips, 0, 6);
        });
    }

    for (VkImageView v : mipViews) if (v) vkDestroyImageView(dev, v, nullptr);
    vkDestroyDescriptorPool(dev, pool, nullptr);
    if (pipe) vkDestroyPipeline(dev, pipe, nullptr);
    vkDestroyPipelineLayout(dev, pl, nullptr);
    vkDestroyDescriptorSetLayout(dev, dsl, nullptr);
    vkDestroyShaderModule(dev, csMod, nullptr);
    m_meshDescDirty = true;
    m_bgDescDirty = true;
    return ok;
}

bool VkPreviewRenderer::ensureRenderTargets(uint32_t width, uint32_t height, VkSampleCountFlagBits samples, bool hdr)
{
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();
    width = std::max(16u, width);
    height = std::max(16u, height);
    if (m_mainFb && m_rtWidth == width && m_rtHeight == height && m_rtSamples == samples && m_rtHdr == hdr)
        return true;

    vkDeviceWaitIdle(dev);
    destroyRenderTargets();

    const bool msaa = samples != VK_SAMPLE_COUNT_1_BIT;
    // Physical glare needs the scene before the tonemap: an RGBA16F target holding exposed linear light.
    const VkFormat sceneFormat = hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    if (m_mainRenderPass == VK_NULL_HANDLE || m_mainRenderPassSamples != samples || m_mainRenderPassHdr != hdr) {
        if (m_mainRenderPass) { vkDestroyRenderPass(dev, m_mainRenderPass, nullptr); m_mainRenderPass = VK_NULL_HANDLE; }
        std::vector<VkAttachmentDescription> atts;
        VkAttachmentDescription colorAtt{};
        colorAtt.format = sceneFormat;
        colorAtt.samples = samples;
        colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        colorAtt.storeOp = msaa ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
        colorAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        colorAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        colorAtt.finalLayout = msaa ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        atts.push_back(colorAtt);

        VkAttachmentDescription depthAtt{};
        depthAtt.format = VK_FORMAT_D32_SFLOAT;
        depthAtt.samples = samples;
        depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depthAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        depthAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depthAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        depthAtt.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        atts.push_back(depthAtt);

        if (msaa) {
            VkAttachmentDescription resolveAtt{};
            resolveAtt.format = sceneFormat;
            resolveAtt.samples = VK_SAMPLE_COUNT_1_BIT;
            resolveAtt.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            resolveAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            resolveAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            resolveAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            resolveAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            resolveAtt.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            atts.push_back(resolveAtt);
        }

        VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkAttachmentReference resolveRef{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colorRef;
        subpass.pDepthStencilAttachment = &depthRef;
        if (msaa) subpass.pResolveAttachments = &resolveRef;

        std::array<VkSubpassDependency, 2> deps{};
        deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        deps[0].dstSubpass = 0;
        deps[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        deps[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        deps[1].srcSubpass = 0;
        deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

        VkRenderPassCreateInfo rpInfo{};
        rpInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpInfo.attachmentCount = uint32_t(atts.size());
        rpInfo.pAttachments = atts.data();
        rpInfo.subpassCount = 1;
        rpInfo.pSubpasses = &subpass;
        rpInfo.dependencyCount = uint32_t(deps.size());
        rpInfo.pDependencies = deps.data();
        if (vkCreateRenderPass(dev, &rpInfo, nullptr, &m_mainRenderPass) != VK_SUCCESS) return false;
        m_mainRenderPassSamples = samples;
        m_mainRenderPassHdr = hdr;
    }

    if (msaa) {
        if (!ctx.createImage(width, height, 1, 1, samples, sceneFormat,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                             0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_msaaColor))
            return false;
    }
    if (!ctx.createImage(width, height, 1, 1, VK_SAMPLE_COUNT_1_BIT, sceneFormat,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_resolveColor))
        return false;
    if (!ctx.createImage(width, height, 1, 1, samples, VK_FORMAT_D32_SFLOAT,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                         0, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_2D, m_depth))
        return false;

    const uint32_t bw = std::max(8u, width / 2u);
    const uint32_t bh = std::max(8u, height / 2u);
    if (!ctx.createImage(bw, bh, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_bloomA))
        return false;
    if (!ctx.createImage(bw, bh, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_R16G16B16A16_SFLOAT,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_bloomB))
        return false;
    // SSAO output feeds the glare pass in HDR mode, so it keeps the scene format.
    if (!ctx.createImage(width, height, 1, 1, VK_SAMPLE_COUNT_1_BIT, sceneFormat,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_ssaoOut))
        return false;
    if (!ctx.createImage(width, height, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_R8G8B8A8_UNORM,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_postOut))
        return false;
    if (!ctx.createImage(width, height, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_D32_SFLOAT,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         0, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_2D, m_sceneDepth))
        return false;
    VkFramebufferCreateInfo sdFbInfo{};
    sdFbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    sdFbInfo.renderPass = m_shadowRenderPass;
    sdFbInfo.attachmentCount = 1;
    sdFbInfo.pAttachments = &m_sceneDepth.view;
    sdFbInfo.width = width;
    sdFbInfo.height = height;
    sdFbInfo.layers = 1;
    if (vkCreateFramebuffer(dev, &sdFbInfo, nullptr, &m_sceneDepthFb) != VK_SUCCESS)
        return false;
    if (ctx.supportsRayQuery()) {
        if (!ctx.createImage(width, height, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_R32G32B32A32_SFLOAT,
                             VK_IMAGE_USAGE_STORAGE_BIT,
                             0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_ptAccum))
            return false;
    }
    for (int k = 0; k < kGlareLevels; ++k) {
        const uint32_t gw = std::max(1u, width >> (k + 1));
        const uint32_t gh = std::max(1u, height >> (k + 1));
        if (!ctx.createImage(gw, gh, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_R16G16B16A16_SFLOAT,
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_glareA[k]))
            return false;
        if (!ctx.createImage(gw, gh, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_FORMAT_R16G16B16A16_SFLOAT,
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             0, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, m_glareB[k]))
            return false;
    }
    m_bloomDescDirty = true;
    m_ptDescDirty = true;

    std::vector<VkImageView> fbViews;
    if (msaa) {
        fbViews = {m_msaaColor.view, m_depth.view, m_resolveColor.view};
    } else {
        fbViews = {m_resolveColor.view, m_depth.view};
    }
    VkFramebufferCreateInfo fbInfo{};
    fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbInfo.renderPass = m_mainRenderPass;
    fbInfo.attachmentCount = uint32_t(fbViews.size());
    fbInfo.pAttachments = fbViews.data();
    fbInfo.width = width;
    fbInfo.height = height;
    fbInfo.layers = 1;
    if (vkCreateFramebuffer(dev, &fbInfo, nullptr, &m_mainFb) != VK_SUCCESS) return false;

    const VkDeviceSize readbackBytes = VkDeviceSize(width) * VkDeviceSize(height) * 4u;
    if (!ctx.createBuffer(readbackBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_readbackStaging, true))
        return false;

    m_rtWidth = width;
    m_rtHeight = height;
    m_rtSamples = samples;
    m_rtHdr = hdr;
    return true;
}

void VkPreviewRenderer::destroyRenderTargets()
{
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();
    if (m_mainFb && dev) { vkDestroyFramebuffer(dev, m_mainFb, nullptr); m_mainFb = VK_NULL_HANDLE; }
    if (m_sceneDepthFb && dev) { vkDestroyFramebuffer(dev, m_sceneDepthFb, nullptr); m_sceneDepthFb = VK_NULL_HANDLE; }
    ctx.destroyImage(m_msaaColor);
    ctx.destroyImage(m_resolveColor);
    ctx.destroyImage(m_depth);
    ctx.destroyImage(m_bloomA);
    ctx.destroyImage(m_bloomB);
    ctx.destroyImage(m_ssaoOut);
    ctx.destroyImage(m_postOut);
    ctx.destroyImage(m_sceneDepth);
    ctx.destroyImage(m_ptAccum);
    for (int k = 0; k < kGlareLevels; ++k) {
        ctx.destroyImage(m_glareA[k]);
        ctx.destroyImage(m_glareB[k]);
    }
    ctx.destroyBuffer(m_readbackStaging);
    m_rtWidth = m_rtHeight = 0;
}

bool VkPreviewRenderer::createPipelines(QString* error)
{
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();
    if (m_shadowPipeline) { vkDestroyPipeline(dev, m_shadowPipeline, nullptr); m_shadowPipeline = VK_NULL_HANDLE; }
    if (m_bgPipeline) { vkDestroyPipeline(dev, m_bgPipeline, nullptr); m_bgPipeline = VK_NULL_HANDLE; }
    if (m_meshPipeline) { vkDestroyPipeline(dev, m_meshPipeline, nullptr); m_meshPipeline = VK_NULL_HANDLE; }
    if (m_meshPremulPipeline) { vkDestroyPipeline(dev, m_meshPremulPipeline, nullptr); m_meshPremulPipeline = VK_NULL_HANDLE; }
    if (m_meshAddPipeline) { vkDestroyPipeline(dev, m_meshAddPipeline, nullptr); m_meshAddPipeline = VK_NULL_HANDLE; }
    if (m_meshMulPipeline) { vkDestroyPipeline(dev, m_meshMulPipeline, nullptr); m_meshMulPipeline = VK_NULL_HANDLE; }
    if (m_meshWirePipeline) { vkDestroyPipeline(dev, m_meshWirePipeline, nullptr); m_meshWirePipeline = VK_NULL_HANDLE; }
    if (m_gridPipeline) { vkDestroyPipeline(dev, m_gridPipeline, nullptr); m_gridPipeline = VK_NULL_HANDLE; }
    if (m_bloomPipeline) { vkDestroyPipeline(dev, m_bloomPipeline, nullptr); m_bloomPipeline = VK_NULL_HANDLE; }
    if (m_glarePipeline) { vkDestroyPipeline(dev, m_glarePipeline, nullptr); m_glarePipeline = VK_NULL_HANDLE; }
    if (m_ptPipeline) { vkDestroyPipeline(dev, m_ptPipeline, nullptr); m_ptPipeline = VK_NULL_HANDLE; }

    VkShaderModule shadowVs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/shadow.vert.spv"), error);
    VkShaderModule shadowFs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/shadow.frag.spv"), error);
    VkShaderModule bgVs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/background.vert.spv"), error);
    VkShaderModule bgFs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/background.frag.spv"), error);
    VkShaderModule meshVs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/pbr_mesh.vert.spv"), error);
    VkShaderModule meshFs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/pbr_mesh.frag.spv"), error);
    VkShaderModule gridVs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/grid_line.vert.spv"), error);
    VkShaderModule gridFs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/grid_line.frag.spv"), error);

    const auto cleanupMods = [&] {
        for (VkShaderModule m : {shadowVs, shadowFs, bgVs, bgFs, meshVs, meshFs, gridVs, gridFs})
            if (m) vkDestroyShaderModule(dev, m, nullptr);
    };
    if (!shadowVs || !shadowFs || !bgVs || !bgFs || !meshVs || !meshFs || !gridVs || !gridFs) {
        cleanupMods();
        return false;
    }

    const std::array<VkDynamicState, 2> dynStates{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynInfo{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, uint32_t(dynStates.size()), dynStates.data()};
    VkPipelineViewportStateCreateInfo vpInfo{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, nullptr, 1, nullptr};

    // 1. Shadow / alpha-cutout depth pipeline
    {
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, shadowVs, "VSMain", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, shadowFs, "PSMain", nullptr},
        }};
        VkVertexInputBindingDescription bind{0, sizeof(VkPbrVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        std::array<VkVertexInputAttributeDescription, 2> attrs{{
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(VkPbrVertex, pos)},
            {2, 0, VK_FORMAT_R32G32_SFLOAT,    offsetof(VkPbrVertex, uv0)},
        }};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 1, &bind, uint32_t(attrs.size()), attrs.data()};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_TRUE, 1.25f, 0.0f, 1.75f, 1.0f};
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, nullptr, 0, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, 0.0f, nullptr, VK_FALSE, VK_FALSE};
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr, 0, VK_TRUE, VK_TRUE, VK_COMPARE_OP_LESS_OR_EQUAL, VK_FALSE, VK_FALSE, {}, {}, 0.0f, 1.0f};

        VkGraphicsPipelineCreateInfo gp{};
        gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp.stageCount = uint32_t(stages.size()); gp.pStages = stages.data();
        gp.pVertexInputState = &vi; gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vpInfo; gp.pRasterizationState = &rs;
        gp.pMultisampleState = &ms; gp.pDepthStencilState = &ds;
        gp.pDynamicState = &dynInfo;
        gp.layout = m_shadowPipelineLayout;
        gp.renderPass = m_shadowRenderPass;
        if (vkCreateGraphicsPipelines(dev, m_pipelineCache, 1, &gp, nullptr, &m_shadowPipeline) != VK_SUCCESS) {
            if (error) *error = QStringLiteral("Failed to create shadow Vulkan pipeline.");
            cleanupMods(); return false;
        }
    }

    VkPipelineColorBlendAttachmentState blendOff{};
    blendOff.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cbOff{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_LOGIC_OP_COPY, 1, &blendOff, {0, 0, 0, 0}};

    VkPipelineColorBlendAttachmentState blendAlpha = blendOff;
    blendAlpha.blendEnable = VK_TRUE;
    blendAlpha.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blendAlpha.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAlpha.colorBlendOp = VK_BLEND_OP_ADD;
    blendAlpha.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blendAlpha.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAlpha.alphaBlendOp = VK_BLEND_OP_ADD;
    VkPipelineColorBlendStateCreateInfo cbAlpha{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_LOGIC_OP_COPY, 1, &blendAlpha, {0, 0, 0, 0}};

    VkPipelineMultisampleStateCreateInfo msMain{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, nullptr, 0, m_mainRenderPassSamples, VK_FALSE, 0.0f, nullptr, VK_FALSE, VK_FALSE};

    // 2. Background fullscreen triangle pipeline
    {
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, bgVs, "VSMain", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, bgFs, "PSMain", nullptr},
        }};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 0, nullptr, 0, nullptr};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f};
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_FALSE, VK_COMPARE_OP_ALWAYS, VK_FALSE, VK_FALSE, {}, {}, 0.0f, 1.0f};
        VkGraphicsPipelineCreateInfo gp{};
        gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp.stageCount = 2; gp.pStages = stages.data();
        gp.pVertexInputState = &vi; gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vpInfo; gp.pRasterizationState = &rs;
        gp.pMultisampleState = &msMain; gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cbOff; gp.pDynamicState = &dynInfo;
        gp.layout = m_bgPipelineLayout; gp.renderPass = m_mainRenderPass;
        if (vkCreateGraphicsPipelines(dev, m_pipelineCache, 1, &gp, nullptr, &m_bgPipeline) != VK_SUCCESS) {
            if (error) *error = QStringLiteral("Failed to create background Vulkan pipeline.");
            cleanupMods(); return false;
        }
    }

    // 3. PBR Mesh pipeline
    {
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, meshVs, "VSMain", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, meshFs, "PSMain", nullptr},
        }};
        VkVertexInputBindingDescription bind{0, sizeof(VkPbrVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        std::array<VkVertexInputAttributeDescription, 5> attrs{{
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(VkPbrVertex, pos)},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(VkPbrVertex, normal)},
            {2, 0, VK_FORMAT_R32G32_SFLOAT,       offsetof(VkPbrVertex, uv0)},
            {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(VkPbrVertex, tangent)},
            {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(VkPbrVertex, color)},
        }};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 1, &bind, uint32_t(attrs.size()), attrs.data()};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f};
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr, 0, VK_TRUE, VK_TRUE, VK_COMPARE_OP_LESS_OR_EQUAL, VK_FALSE, VK_FALSE, {}, {}, 0.0f, 1.0f};
        VkGraphicsPipelineCreateInfo gp{};
        gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp.stageCount = 2; gp.pStages = stages.data();
        gp.pVertexInputState = &vi; gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vpInfo; gp.pRasterizationState = &rs;
        gp.pMultisampleState = &msMain; gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cbAlpha; gp.pDynamicState = &dynInfo;
        gp.layout = m_meshPipelineLayout; gp.renderPass = m_mainRenderPass;
        if (vkCreateGraphicsPipelines(dev, m_pipelineCache, 1, &gp, nullptr, &m_meshPipeline) != VK_SUCCESS) {
            if (error) *error = QStringLiteral("Failed to create PBR mesh Vulkan pipeline.");
            cleanupMods(); return false;
        }
        // Premultiplied (ONE, ONE_MINUS_SRC_ALPHA)
        VkPipelineColorBlendAttachmentState blendPremul = blendAlpha;
        blendPremul.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        VkPipelineColorBlendStateCreateInfo cbPremul = cbAlpha;
        cbPremul.pAttachments = &blendPremul;
        ds.depthWriteEnable = VK_FALSE;
        gp.pColorBlendState = &cbPremul;
        vkCreateGraphicsPipelines(dev, m_pipelineCache, 1, &gp, nullptr, &m_meshPremulPipeline);

        // Additive (SRC_ALPHA, ONE)
        VkPipelineColorBlendAttachmentState blendAdd = blendAlpha;
        blendAdd.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAdd.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        VkPipelineColorBlendStateCreateInfo cbAdd = cbAlpha;
        cbAdd.pAttachments = &blendAdd;
        gp.pColorBlendState = &cbAdd;
        vkCreateGraphicsPipelines(dev, m_pipelineCache, 1, &gp, nullptr, &m_meshAddPipeline);

        // Multiply (DST_COLOR, ZERO)
        VkPipelineColorBlendAttachmentState blendMul = blendAlpha;
        blendMul.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
        blendMul.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendMul.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendMul.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        VkPipelineColorBlendStateCreateInfo cbMul = cbAlpha;
        cbMul.pAttachments = &blendMul;
        gp.pColorBlendState = &cbMul;
        vkCreateGraphicsPipelines(dev, m_pipelineCache, 1, &gp, nullptr, &m_meshMulPipeline);

        ds.depthWriteEnable = VK_FALSE;
        gp.pColorBlendState = &cbAlpha;
        rs.polygonMode = VK_POLYGON_MODE_LINE;
        rs.depthBiasEnable = VK_TRUE;
        rs.depthBiasConstantFactor = -1.5f;
        rs.depthBiasSlopeFactor = -1.5f;
        vkCreateGraphicsPipelines(dev, m_pipelineCache, 1, &gp, nullptr, &m_meshWirePipeline);
    }

    // 4. Grid line pipeline
    {
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{{
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, gridVs, "VSMain", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, gridFs, "PSMain", nullptr},
        }};
        VkVertexInputBindingDescription bind{0, sizeof(VkGridVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        std::array<VkVertexInputAttributeDescription, 2> attrs{{
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT,    offsetof(VkGridVertex, pos)},
            {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(VkGridVertex, color)},
        }};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 1, &bind, uint32_t(attrs.size()), attrs.data()};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_FALSE};
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f};
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr, 0, VK_TRUE, VK_FALSE, VK_COMPARE_OP_LESS_OR_EQUAL, VK_FALSE, VK_FALSE, {}, {}, 0.0f, 1.0f};
        VkGraphicsPipelineCreateInfo gp{};
        gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp.stageCount = 2; gp.pStages = stages.data();
        gp.pVertexInputState = &vi; gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vpInfo; gp.pRasterizationState = &rs;
        gp.pMultisampleState = &msMain; gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cbAlpha; gp.pDynamicState = &dynInfo;
        gp.layout = m_gridPipelineLayout; gp.renderPass = m_mainRenderPass;
        if (vkCreateGraphicsPipelines(dev, m_pipelineCache, 1, &gp, nullptr, &m_gridPipeline) != VK_SUCCESS) {
            if (error) *error = QStringLiteral("Failed to create grid line Vulkan pipeline.");
            cleanupMods(); return false;
        }
    }

    cleanupMods();

    // 5. Bloom compute pipeline (optional if shader present)
    if (VkShaderModule bloomCs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/post_bloom.comp.spv"), nullptr)) {
        VkComputePipelineCreateInfo cpInfo{};
        cpInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpInfo.stage.module = bloomCs;
        cpInfo.stage.pName = "CSMain";
        cpInfo.layout = m_bloomPipelineLayout;
        vkCreateComputePipelines(dev, m_pipelineCache, 1, &cpInfo, nullptr, &m_bloomPipeline);
        vkDestroyShaderModule(dev, bloomCs, nullptr);
    }
    if (m_glarePipelineLayout) {
        if (VkShaderModule glareCs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/glare.comp.spv"), nullptr)) {
            VkComputePipelineCreateInfo cpInfo{};
            cpInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            cpInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            cpInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cpInfo.stage.module = glareCs;
            cpInfo.stage.pName = "CSMain";
            cpInfo.layout = m_glarePipelineLayout;
            vkCreateComputePipelines(dev, m_pipelineCache, 1, &cpInfo, nullptr, &m_glarePipeline);
            vkDestroyShaderModule(dev, glareCs, nullptr);
        }
    }

    // 6. Hardware Vulkan Ray Query Path Tracer compute pipeline
    if (ctx.supportsRayQuery() && m_ptPipelineLayout) {
        if (VkShaderModule ptCs = ctx.loadShaderModule(QStringLiteral(":/shaders/vk/pathtrace_rq.comp.spv"), nullptr)) {
            VkComputePipelineCreateInfo cpInfo{};
            cpInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            cpInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            cpInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cpInfo.stage.module = ptCs;
            cpInfo.stage.pName = "CSMain";
            cpInfo.layout = m_ptPipelineLayout;
            vkCreateComputePipelines(dev, m_pipelineCache, 1, &cpInfo, nullptr, &m_ptPipeline);
            vkDestroyShaderModule(dev, ptCs, nullptr);
        }
    }
    m_pipelineSamples = m_mainRenderPassSamples;
    m_pipelineHdr = m_mainRenderPassHdr;
    return true;
}

bool VkPreviewRenderer::createDefaultGrid()
{
    std::vector<VkGridVertex> verts;
    const float y = -1.0f;
    for (int i = -5; i <= 5; ++i) {
        const float p = float(i);
        const bool axis = (i == 0);
        const float c = axis ? 0.45f : 0.28f;
        const float a = axis ? 0.75f : 0.35f;
        const float xr = axis ? 0.80f : c, xg = axis ? 0.24f : c, xb = axis ? 0.24f : c;
        const float zr = axis ? 0.24f : c, zg = axis ? 0.45f : c, zb = axis ? 0.85f : c;
        verts.push_back({{-5.0f, y, p}, {xr, xg, xb, a}});
        verts.push_back({{ 5.0f, y, p}, {xr, xg, xb, a}});
        verts.push_back({{p, y, -5.0f}, {zr, zg, zb, a}});
        verts.push_back({{p, y,  5.0f}, {zr, zg, zb, a}});
    }
    m_gridVertexCount = uint32_t(verts.size());
    const VkDeviceSize bytes = VkDeviceSize(verts.size()) * sizeof(VkGridVertex);
    VkContext& ctx = VkContext::shared();
    if (!ctx.createBuffer(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_gridVbo, true))
        return false;
    std::memcpy(m_gridVbo.mapped, verts.data(), size_t(bytes));
    return true;
}

bool VkPreviewRenderer::createGroundPlane()
{
    const float y = -1.002f;
    const float s = 5.0f;
    const VkPbrVertex verts[4] = {
        {{-s, y, -s}, {0, 1, 0}, {0, 0}, {1, 0, 0, 1}, {1, 1, 1, 1}},
        {{ s, y, -s}, {0, 1, 0}, {1, 0}, {1, 0, 0, 1}, {1, 1, 1, 1}},
        {{ s, y,  s}, {0, 1, 0}, {1, 1}, {1, 0, 0, 1}, {1, 1, 1, 1}},
        {{-s, y,  s}, {0, 1, 0}, {0, 1}, {1, 0, 0, 1}, {1, 1, 1, 1}},
    };
    const uint32_t indices[6] = {0, 2, 1, 0, 3, 2};
    VkContext& ctx = VkContext::shared();
    if (!ctx.createBuffer(sizeof(verts), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_groundVbo, true))
        return false;
    std::memcpy(m_groundVbo.mapped, verts, sizeof(verts));
    if (!ctx.createBuffer(sizeof(indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_groundIbo, true))
        return false;
    std::memcpy(m_groundIbo.mapped, indices, sizeof(indices));
    return true;
}

void VkPreviewRenderer::setMesh(const PreviewMesh& mesh)
{
    VkContext& ctx = VkContext::shared();
    if (!ctx.isReady() || mesh.vertices.isEmpty() || mesh.indices.isEmpty()) {
        m_meshIndexCount = 0;
        return;
    }
    std::vector<VkPbrVertex> verts(size_t(mesh.vertices.size()));
    for (int i = 0; i < mesh.vertices.size(); ++i) {
        const auto& v = mesh.vertices[i];
        VkPbrVertex& dst = verts[size_t(i)];
        dst.pos[0] = v.position.x(); dst.pos[1] = v.position.y(); dst.pos[2] = v.position.z();
        dst.normal[0] = v.normal.x(); dst.normal[1] = v.normal.y(); dst.normal[2] = v.normal.z();
        dst.uv0[0] = v.uv0.x(); dst.uv0[1] = v.uv0.y();
        dst.tangent[0] = v.tangent.x(); dst.tangent[1] = v.tangent.y(); dst.tangent[2] = v.tangent.z(); dst.tangent[3] = v.tangent.w();
        dst.color[0] = v.color.x(); dst.color[1] = v.color.y(); dst.color[2] = v.color.z(); dst.color[3] = v.color.w();
    }
    const VkDeviceSize vbBytes = VkDeviceSize(verts.size()) * sizeof(VkPbrVertex);
    const VkDeviceSize ibBytes = VkDeviceSize(mesh.indices.size()) * sizeof(quint32);
    const VkBufferUsageFlags rtExtra = ctx.supportsRayQuery()
        ? (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
           | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR)
        : 0u;
    vkDeviceWaitIdle(ctx.device());
    if (ctx.createBuffer(vbBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | rtExtra,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         m_meshVbo, true)) {
        std::memcpy(m_meshVbo.mapped, verts.data(), size_t(vbBytes));
    }
    if (ctx.createBuffer(ibBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | rtExtra,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         m_meshIbo, true)) {
        std::memcpy(m_meshIbo.mapped, mesh.indices.constData(), size_t(ibBytes));
    }
    m_meshVertexCount = uint32_t(verts.size());
    m_meshIndexCount = uint32_t(mesh.indices.size());
    m_blasDirty = true;
    m_tlasDirty = true;
    m_ptDescDirty = true;
}

void VkPreviewRenderer::setEnvironment(const QVector<QImage>& faces)
{
    VkContext& ctx = VkContext::shared();
    if (!ctx.isReady()) return;
    const QVector<QImage> effective = (faces.size() == 6 && !faces.front().isNull()) ? faces : makeDefaultStudioCubemap();
    const bool hdr = effective.front().format() == QImage::Format_RGBA32FPx4;
    vkDeviceWaitIdle(ctx.device());
    if (ctx.uploadCubemap(effective, true, hdr, m_envSource)) {
        prefilterEnvironment(nullptr);
        m_ptDescDirty = true;
    }
}

void VkPreviewRenderer::updateTextureSlot(int slotIndex, const QImage& img, const QColor& fallback, bool srgb)
{
    const QPair<qint64, QRgb> key{img.isNull() ? qint64(0) : img.cacheKey(), img.isNull() ? fallback.rgba() : QRgb(0)};
    if (m_slotTextures[slotIndex].view && m_slotKeys[slotIndex] == key) return;
    VkContext& ctx = VkContext::shared();
    vkDeviceWaitIdle(ctx.device());
    const bool ok = img.isNull()
        ? ctx.uploadSolid2D(fallback, m_slotTextures[slotIndex])
        : ctx.uploadTexture2D(img, true, srgb, m_slotTextures[slotIndex]);
    if (ok) {
        m_slotKeys[slotIndex] = key;
        m_meshDescDirty = true;
        m_ptDescDirty = true;
    }
}

void VkPreviewRenderer::setTextures(const QImage& base, const QColor& baseFallback,
                                    const QImage& normal, const QColor& normalFallback,
                                    const QImage& rmaos, const QColor& rmaosFallback,
                                    const QImage& emissive, const QColor& emissiveFallback,
                                    const QImage& specColor, const QColor& specColorFallback,
                                    const QImage& height, const QColor& heightFallback,
                                    const QImage& subsurface, const QColor& subsurfaceFallback,
                                    const QImage& coat, const QColor& coatFallback,
                                    const QImage& surfaceFx, const QColor& surfaceFxFallback,
                                    const QImage& tintMask, const QColor& tintMaskFallback,
                                    const QImage& detailNormal, const QColor& detailNormalFallback,
                                    const QImage& bentNormal, const QColor& bentNormalFallback,
                                    const QImage& extraMasks, const QColor& extraMasksFallback)
{
    if (!m_ready) return;
    updateTextureSlot(0, base, baseFallback, false);
    updateTextureSlot(1, normal, normalFallback, false);
    updateTextureSlot(2, rmaos, rmaosFallback, false);
    updateTextureSlot(3, emissive, emissiveFallback, false);
    updateTextureSlot(4, specColor, specColorFallback, false);
    updateTextureSlot(5, height, heightFallback, false);
    updateTextureSlot(6, subsurface, subsurfaceFallback, false);
    updateTextureSlot(7, coat, coatFallback, false);
    updateTextureSlot(8, surfaceFx, surfaceFxFallback, false);
    updateTextureSlot(9, tintMask, tintMaskFallback, false);
    updateTextureSlot(10, detailNormal, detailNormalFallback, false);
    updateTextureSlot(11, bentNormal, bentNormalFallback, false);
    updateTextureSlot(12, extraMasks, extraMasksFallback, false);
}

QImage VkPreviewRenderer::renderFrame(const RenderParams& params)
{
    if (!m_ready) return {};
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();

    const VkSampleCountFlagBits samples = clampSampleCount(params.msaaSamples, ctx.maxMsaaSamples());
    const uint32_t targetW = uint32_t(std::max(16, params.width));
    const uint32_t targetH = uint32_t(std::max(16, params.height));
    // Physical glare renders the scene to an HDR target (exposed linear light) and tone maps in the glare composite.
    // Additive (4) and Multiply (5) blend display values; in light before the curve they would change
    // the material's look, so those keep the classic bloom.
    const int glareAlphaMode = int(params.uniforms.uViewportSize[3] + 0.5f) & 7;
    bool glareActive = params.bloomEnabled && params.glareEnabled && m_glarePipelineLayout != VK_NULL_HANDLE
                       && glareAlphaMode != 4 && glareAlphaMode != 5;
    if (!ensureRenderTargets(targetW, targetH, samples, glareActive))
        return {};
    if (m_pipelineSamples != m_mainRenderPassSamples || m_pipelineHdr != m_mainRenderPassHdr) {
        if (!createPipelines(&m_lastError)) return {};
    }
    if (glareActive && m_glarePipeline == VK_NULL_HANDLE) {
        // No glare pipeline: fall back to the display-referred RGBA8 path rather than read back raw HDR.
        glareActive = false;
        if (!ensureRenderTargets(targetW, targetH, samples, false)) return {};
        if (m_pipelineHdr != m_mainRenderPassHdr && !createPipelines(&m_lastError)) return {};
    }
    const int baseTonemapOp = std::clamp(int(params.uniforms.uFlags1[3] + 0.5f), 0, 7);

    // Update descriptors if any texture or environment changed
    if (m_meshDescDirty) {
        VkDescriptorBufferInfo uboInfo{m_uniformBuffer.buffer, 0, sizeof(VkPbrFrameUniforms)};
        std::array<VkDescriptorImageInfo, 8> imgInfos{{
            {VK_NULL_HANDLE, m_slotTextures[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[2].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[3].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[4].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_brdfLut.view,         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_envPrefilter.view,    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_shadowDepth.view,     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
        }};
        std::array<VkDescriptorImageInfo, 8> extraInfos{{
            {VK_NULL_HANDLE, m_slotTextures[5].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[6].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[7].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[8].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[9].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[10].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[11].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[12].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        }};
        std::array<VkDescriptorImageInfo, 3> sampInfos{{
            {m_linearWrap,   VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
            {m_linearClamp,  VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
            {m_nearestClamp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
        }};
        std::array<VkWriteDescriptorSet, 20> writes{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &uboInfo, nullptr};
        for (uint32_t i = 0; i < 8; ++i)
            writes[1 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSet, 1 + i, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &imgInfos[i], nullptr, nullptr};
        for (uint32_t i = 0; i < 3; ++i)
            writes[9 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSet, 9 + i, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &sampInfos[i], nullptr, nullptr};
        for (uint32_t i = 0; i < 8; ++i)
            writes[12 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_meshDescSet, 12 + i, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &extraInfos[i], nullptr, nullptr};
        vkUpdateDescriptorSets(dev, uint32_t(writes.size()), writes.data(), 0, nullptr);

        // Mirror bindings to m_groundDescSet with m_groundUbo at binding 0
        VkDescriptorBufferInfo groundUboInfo{m_groundUbo.buffer, 0, sizeof(VkPbrFrameUniforms)};
        auto groundWrites = writes;
        for (auto& w : groundWrites) w.dstSet = m_groundDescSet;
        groundWrites[0].pBufferInfo = &groundUboInfo;
        vkUpdateDescriptorSets(dev, uint32_t(groundWrites.size()), groundWrites.data(), 0, nullptr);

        // Mirror bindings to m_wireOverlayDescSet with m_wireOverlayUbo at binding 0
        VkDescriptorBufferInfo wireUboInfo{m_wireOverlayUbo.buffer, 0, sizeof(VkPbrFrameUniforms)};
        auto wireWrites = writes;
        for (auto& w : wireWrites) w.dstSet = m_wireOverlayDescSet;
        wireWrites[0].pBufferInfo = &wireUboInfo;
        vkUpdateDescriptorSets(dev, uint32_t(wireWrites.size()), wireWrites.data(), 0, nullptr);
        m_meshDescDirty = false;
    }
    if (m_bloomDescDirty && m_bloomA.view && m_bloomB.view && m_postOut.view && m_ssaoOut.view && m_sceneDepth.view) {
        const auto bindBloom = [&](VkDescriptorSet dstSet, VkImageView s0, VkImageView s1, VkImageLayout s1Layout, VkImageView dst) {
            VkDescriptorImageInfo i0{VK_NULL_HANDLE, s0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkDescriptorImageInfo i1{VK_NULL_HANDLE, s1, s1Layout};
            VkDescriptorImageInfo sm{m_linearClamp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
            VkDescriptorImageInfo io{VK_NULL_HANDLE, dst, VK_IMAGE_LAYOUT_GENERAL};
            std::array<VkWriteDescriptorSet, 4> w{{
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dstSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &i0, nullptr, nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dstSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &i1, nullptr, nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dstSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER,       &sm, nullptr, nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dstSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &io, nullptr, nullptr},
            }};
            vkUpdateDescriptorSets(dev, uint32_t(w.size()), w.data(), 0, nullptr);
        };
        bindBloom(m_bloomDescSets[0], m_resolveColor.view, m_resolveColor.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, m_bloomA.view);
        bindBloom(m_bloomDescSets[1], m_bloomA.view,       m_bloomA.view,       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, m_bloomB.view);
        bindBloom(m_bloomDescSets[2], m_bloomB.view,       m_bloomB.view,       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, m_bloomA.view);
        bindBloom(m_bloomDescSets[3], m_resolveColor.view, m_bloomA.view,       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, m_postOut.view);
        bindBloom(m_bloomSsaoDescSets[0], m_ssaoOut.view,  m_ssaoOut.view,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, m_bloomA.view);
        bindBloom(m_bloomSsaoDescSets[1], m_ssaoOut.view,  m_bloomA.view,       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, m_postOut.view);
        bindBloom(m_ssaoDescSet,      m_resolveColor.view, m_sceneDepth.view,   VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, m_ssaoOut.view);
        bindBloom(m_denoiseDescSet,   m_postOut.view,      m_postOut.view,      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, m_ssaoOut.view);
        if (m_glareA[0].view) {
            constexpr VkImageLayout ro = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            bindBloom(m_glareDescSets[0], m_resolveColor.view, m_resolveColor.view, ro, m_glareA[0].view);
            bindBloom(m_glareDescSets[6], m_ssaoOut.view, m_ssaoOut.view, ro, m_glareA[0].view);
            for (int k = 1; k < kGlareLevels; ++k)
                bindBloom(m_glareDescSets[k], m_glareA[k - 1].view, m_glareA[k - 1].view, ro, m_glareA[k].view);
            for (int k = 0; k < kGlareLevels; ++k) {
                bindBloom(m_glareDescSets[7 + k], m_glareA[k].view, m_glareA[k].view, ro, m_glareB[k].view);
                const VkImageView coarser = (k + 1 < kGlareLevels) ? m_glareA[k + 1].view : m_glareB[k].view;
                bindBloom(m_glareDescSets[13 + k], m_glareB[k].view, coarser, ro, m_glareA[k].view);
            }
            bindBloom(m_glareDescSets[19], m_resolveColor.view, m_glareA[0].view, ro, m_postOut.view);
            bindBloom(m_glareDescSets[20], m_ssaoOut.view, m_glareA[0].view, ro, m_postOut.view);
        }
        m_bloomDescDirty = false;
    }
    const bool wantPrefilterBg = (params.backgroundBlur > 0.001f && m_envPrefilter.view != VK_NULL_HANDLE);
    if (m_bgDescDirty || wantPrefilterBg != m_bgBoundPrefilter) {
        VkDescriptorImageInfo envInfo{VK_NULL_HANDLE, wantPrefilterBg ? m_envPrefilter.view : m_envSource.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo sampInfo{m_linearClamp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        std::array<VkWriteDescriptorSet, 2> writes{{
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_bgDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &envInfo, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_bgDescSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &sampInfo, nullptr, nullptr},
        }};
        vkUpdateDescriptorSets(dev, uint32_t(writes.size()), writes.data(), 0, nullptr);
        m_bgBoundPrefilter = wantPrefilterBg;
        m_bgDescDirty = false;
    }

    // Upload frame uniforms
    VkPbrFrameUniforms ubo = params.uniforms;
    copyMat4(ubo.uModel, params.model);
    copyMat4(ubo.uViewProj, params.viewProj);
    copyMat4(ubo.uLightViewProj, params.lightViewProj);
    ubo.uEnvParams[1] = float(kPrefilterMips - 1);
    ubo.uViewportSize[0] = float(m_rtWidth);
    ubo.uViewportSize[1] = float(m_rtHeight);
    // HDR mode: tonemap op + TONEMAP_HDR_OFFSET (8) tells the shaders to output exposed linear light.
    // The ground and wireframe-overlay UBOs below are copies of this one, so they inherit it.
    if (glareActive) ubo.uFlags1[3] = float(baseTonemapOp + 8);
    std::memcpy(m_uniformBuffer.mapped, &ubo, sizeof(ubo));

    if (params.wireframeOverlay && !params.wireframe && m_wireOverlayUbo.mapped) {
        VkPbrFrameUniforms wUbo = ubo;
        wUbo.uPreviewExtra[1] = 1.0f;
        std::memcpy(m_wireOverlayUbo.mapped, &wUbo, sizeof(wUbo));
    }

    if (params.drawGround) {
        VkPbrFrameUniforms gUbo = ubo;
        copyMat4(gUbo.uModel, QMatrix4x4());
        gUbo.uBaseColorWeight[0] = 1.0f; gUbo.uBaseColorWeight[1] = 1.0f; gUbo.uBaseColorWeight[2] = 1.0f; gUbo.uBaseColorWeight[3] = 1.0f;
        gUbo.uBaseTintOpacity[0] = 1.0f;  gUbo.uBaseTintOpacity[1] = 1.0f;  gUbo.uBaseTintOpacity[2] = 1.0f;   gUbo.uBaseTintOpacity[3] = 1.0f;
        gUbo.uRmaosFallback[0] = 0.85f;   gUbo.uRmaosFallback[1] = 0.0f;    gUbo.uRmaosFallback[2] = 1.0f;     gUbo.uRmaosFallback[3] = 0.25f;
        gUbo.uSpecColorIor[0] = 1.0f;     gUbo.uSpecColorIor[1] = 1.0f;     gUbo.uSpecColorIor[2] = 1.0f;      gUbo.uSpecColorIor[3] = 1.5f;
        gUbo.uEmissiveColorLum[0] = 0.0f; gUbo.uEmissiveColorLum[1] = 0.0f; gUbo.uEmissiveColorLum[2] = 0.0f; gUbo.uEmissiveColorLum[3] = 0.0f;
        gUbo.uCoatParams[0] = 0.0f;       gUbo.uFilmFuzzWeights[0] = 0.0f;  gUbo.uFilmFuzzWeights[1] = 0.0f;   gUbo.uSubsurfaceColorW[3] = 0.0f;
        gUbo.uFlags0[0] = 0.0f; gUbo.uFlags0[1] = 0.0f; gUbo.uFlags0[2] = 0.0f; gUbo.uFlags0[3] = 0.0f;
        gUbo.uFlags1[0] = 0.0f; gUbo.uFlags1[1] = 0.0f; gUbo.uFlags1[2] = 0.0f;
        gUbo.uViewportSize[3] = 0.0f;
        gUbo.uParallaxParams[0] = 0.0f; gUbo.uParallaxParams[3] = 0.0f;
        gUbo.uRmaosMapMask[0] = 0.0f; gUbo.uRmaosMapMask[1] = 0.0f; gUbo.uRmaosMapMask[2] = 0.0f; gUbo.uRmaosMapMask[3] = 0.0f;
        gUbo.uStateTint[0] = 1.0f; gUbo.uStateTint[1] = 1.0f; gUbo.uStateTint[2] = 1.0f; gUbo.uStateTint[3] = 0.0f;
        gUbo.uStateCoatColor[0] = 1.0f; gUbo.uStateCoatColor[1] = 1.0f; gUbo.uStateCoatColor[2] = 1.0f; gUbo.uStateCoatColor[3] = 0.0f;
        gUbo.uStateParams[0] = 0.5f; gUbo.uStateParams[1] = 0.0f; gUbo.uStateParams[2] = 0.0f; gUbo.uStateParams[3] = 0.0f;
        gUbo.uStateGlowColor[0] = 0.0f; gUbo.uStateGlowColor[1] = 0.0f; gUbo.uStateGlowColor[2] = 0.0f; gUbo.uStateGlowColor[3] = 0.0f;
        gUbo.uSubsurfaceBaseShape[0] = 0.0f; gUbo.uSubsurfaceBaseShape[1] = 1.0f; gUbo.uSubsurfaceBaseShape[2] = 1.0f; gUbo.uSubsurfaceBaseShape[3] = 0.0f;
        gUbo.uCustomEffects0[0] = 0.0f; gUbo.uCustomEffects0[1] = 0.0f; gUbo.uCustomEffects0[2] = 0.25f; gUbo.uCustomEffects0[3] = 0.0f;
        gUbo.uCustomEffects1[0] = 0.0f; gUbo.uCustomEffects1[1] = 0.0f; gUbo.uCustomEffects1[2] = 2.0f; gUbo.uCustomEffects1[3] = 0.0f;
        gUbo.uTintColorR[3] = 0.0f; gUbo.uTintColorG[3] = 0.0f; gUbo.uTintColorB[3] = 0.0f; gUbo.uTintColorA[3] = 0.0f;
        gUbo.uDetailBentParams[0] = 0.0f; gUbo.uDetailBentParams[1] = 1.0f; gUbo.uDetailBentParams[2] = 0.0f; gUbo.uDetailBentParams[3] = 0.0f;
        gUbo.uSubsurfaceExtra[0] = 1.0f; gUbo.uSubsurfaceExtra[1] = 0.0f; gUbo.uSubsurfaceExtra[2] = 0.0f; gUbo.uSubsurfaceExtra[3] = 0.0f;
        std::memcpy(m_groundUbo.mapped, &gUbo, sizeof(gUbo));
    }

    const bool ok = ctx.executeImmediate([&](VkCommandBuffer cmd) {
        // 1. Shadow map pass
        if (m_meshIndexCount > 0 && ubo.uEnvParams[3] > 0.5f) {
            VkClearValue depthClear{};
            depthClear.depthStencil = {1.0f, 0};
            VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, m_shadowRenderPass, m_shadowFb, {{0, 0}, {kShadowMapSize, kShadowMapSize}}, 1, &depthClear};
            vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
            VkViewport vp{0.0f, float(kShadowMapSize), float(kShadowMapSize), -float(kShadowMapSize), 0.0f, 1.0f};
            VkRect2D sc{{0, 0}, {kShadowMapSize, kShadowMapSize}};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &sc);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_shadowPipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_shadowPipelineLayout, 0, 1, &m_meshDescSet, 0, nullptr);
            ShadowPushConstants spc{};
            copyMat4(spc.lightViewProj, params.lightViewProj);
            copyMat4(spc.model, params.model);
            vkCmdPushConstants(cmd, m_shadowPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(spc), &spc);
            VkDeviceSize off = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &m_meshVbo.buffer, &off);
            vkCmdBindIndexBuffer(cmd, m_meshIbo.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, m_meshIndexCount, 1, 0, 0, 0);
            vkCmdEndRenderPass(cmd);
        }

        // 1b. Optional 1x camera depth pre-pass for SSAO (works identically across 1x/2x/4x/8x MSAA)
        const bool doSsao = params.ssaoEnabled && params.ssaoStrength > 0.001f && params.uniforms.uViewportSize[3] < 0.5f && m_bloomPipeline != VK_NULL_HANDLE && m_sceneDepthFb != VK_NULL_HANDLE;
        if (doSsao) {
            VkClearValue dClear{};
            dClear.depthStencil = {1.0f, 0};
            VkRenderPassBeginInfo srp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, m_shadowRenderPass, m_sceneDepthFb, {{0, 0}, {m_rtWidth, m_rtHeight}}, 1, &dClear};
            vkCmdBeginRenderPass(cmd, &srp, VK_SUBPASS_CONTENTS_INLINE);
            VkViewport dvp{0.0f, float(m_rtHeight), float(m_rtWidth), -float(m_rtHeight), 0.0f, 1.0f};
            VkRect2D dsc{{0, 0}, {m_rtWidth, m_rtHeight}};
            vkCmdSetViewport(cmd, 0, 1, &dvp);
            vkCmdSetScissor(cmd, 0, 1, &dsc);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_shadowPipeline);
            VkDeviceSize off = 0;
            if (m_meshIndexCount > 0) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_shadowPipelineLayout, 0, 1, &m_meshDescSet, 0, nullptr);
                ShadowPushConstants spc{};
                copyMat4(spc.lightViewProj, params.viewProj);
                copyMat4(spc.model, params.model);
                vkCmdPushConstants(cmd, m_shadowPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(spc), &spc);
                vkCmdBindVertexBuffers(cmd, 0, 1, &m_meshVbo.buffer, &off);
                vkCmdBindIndexBuffer(cmd, m_meshIbo.buffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(cmd, m_meshIndexCount, 1, 0, 0, 0);
            }
            if (params.drawGround && m_groundVbo.buffer && m_groundIbo.buffer) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_shadowPipelineLayout, 0, 1, &m_groundDescSet, 0, nullptr);
                ShadowPushConstants gspc{};
                copyMat4(gspc.lightViewProj, params.viewProj);
                copyMat4(gspc.model, QMatrix4x4());
                vkCmdPushConstants(cmd, m_shadowPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(gspc), &gspc);
                vkCmdBindVertexBuffers(cmd, 0, 1, &m_groundVbo.buffer, &off);
                vkCmdBindIndexBuffer(cmd, m_groundIbo.buffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(cmd, 6, 1, 0, 0, 0);
            }
            vkCmdEndRenderPass(cmd);
        }

        // 2. Main MSAA render pass (Background + Ground + Mesh + Grid)
        std::array<VkClearValue, 2> clears{};
        clears[0].color = {{0.10f, 0.10f, 0.102f, 1.0f}};
        clears[1].depthStencil = {1.0f, 0};
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, m_mainRenderPass, m_mainFb, {{0, 0}, {m_rtWidth, m_rtHeight}}, uint32_t(clears.size()), clears.data()};
        vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

        // Negative-height viewport flips Vulkan's Y-down NDC to match OpenGL's Y-up matrices!
        VkViewport vp{0.0f, float(m_rtHeight), float(m_rtWidth), -float(m_rtHeight), 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {m_rtWidth, m_rtHeight}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);

        // Background
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_bgPipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_bgPipelineLayout, 0, 1, &m_bgDescSet, 0, nullptr);
        BgPushConstants bgPc{};
        copyMat4(bgPc.invViewProj, params.invViewProj);
        bgPc.backgroundMode = params.backgroundMode;
        bgPc.envYaw = ubo.uEnvParams[0];
        bgPc.envIntensity = ubo.uKeyColor[3];
        bgPc.exposure = ubo.uCameraPos[3];
        bgPc.tonemapOp = int32_t(ubo.uFlags1[3] + 0.5f);
        bgPc.envMaxLod = wantPrefilterBg ? (std::clamp(params.backgroundBlur, 0.0f, 1.0f) * float(kPrefilterMips - 1)) : 0.0f;
        bgPc.pad0 = float(m_rtWidth) * 0.5f;
        bgPc.pad1 = float(m_rtHeight) * 0.5f;
        vkCmdPushConstants(cmd, m_bgPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(bgPc), &bgPc);
        vkCmdDraw(cmd, 3, 1, 0, 0);

        // Studio Ground Plane (receives shadows & IBL)
        if (params.drawGround && m_groundVbo.buffer && m_groundIbo.buffer) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshPipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshPipelineLayout, 0, 1, &m_groundDescSet, 0, nullptr);
            VkDeviceSize off = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &m_groundVbo.buffer, &off);
            vkCmdBindIndexBuffer(cmd, m_groundIbo.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, 6, 1, 0, 0, 0);
        }

        // PBR Mesh
        if (m_meshIndexCount > 0) {
            const int alphaMode = int(params.uniforms.uViewportSize[3] + 0.5f) & 7;
            VkPipeline meshPipe = m_meshPipeline;
            if (params.wireframe && m_meshWirePipeline) meshPipe = m_meshWirePipeline;
            else if (alphaMode == 3 && m_meshPremulPipeline) meshPipe = m_meshPremulPipeline;
            else if (alphaMode == 4 && m_meshAddPipeline) meshPipe = m_meshAddPipeline;
            else if (alphaMode == 5 && m_meshMulPipeline) meshPipe = m_meshMulPipeline;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, meshPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshPipelineLayout, 0, 1, &m_meshDescSet, 0, nullptr);
            VkDeviceSize off = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &m_meshVbo.buffer, &off);
            vkCmdBindIndexBuffer(cmd, m_meshIbo.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, m_meshIndexCount, 1, 0, 0, 0);
            if (params.wireframeOverlay && !params.wireframe && m_meshWirePipeline) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshWirePipeline);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_meshPipelineLayout, 0, 1, &m_wireOverlayDescSet, 0, nullptr);
                vkCmdDrawIndexed(cmd, m_meshIndexCount, 1, 0, 0, 0);
            }
        }

        // XZ Ground Grid
        if (params.drawGrid && m_gridVertexCount > 0) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_gridPipeline);
            GridPushConstants gpc{};
            copyMat4(gpc.mvp, params.viewProj);
            gpc.useConstantColor = 0u;
            gpc.pad0 = glareActive ? uint32_t(baseTonemapOp + 1) : 0u; // grid colours are display values: invert the curve
            vkCmdPushConstants(cmd, m_gridPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(gpc), &gpc);
            VkDeviceSize off = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &m_gridVbo.buffer, &off);
            vkCmdDraw(cmd, m_gridVertexCount, 1, 0, 0);
        }

        vkCmdEndRenderPass(cmd);

        VkImage readbackImg = m_resolveColor.image;
        const bool doBloom = !glareActive && params.bloomEnabled && params.bloomStrength > 0.001f && m_bloomPipeline != VK_NULL_HANDLE;
        if (doSsao) {
            VkContext::transitionImageLayout(cmd, m_resolveColor.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            VkContext::transitionImageLayout(cmd, m_ssaoOut.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipeline);
            const float isOrtho = (std::abs(params.viewProj(3, 3) - 1.0f) < 1e-3f && std::abs(params.viewProj(3, 2)) < 1e-3f) ? 1.0f : 0.0f;
            PostBloomPushConstants spc{m_rtWidth, m_rtHeight, m_rtWidth, m_rtHeight, 4u, params.ssaoStrength, glareActive ? 1.0f : 0.0f, isOrtho};
            vkCmdPushConstants(cmd, m_bloomPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(spc), &spc);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipelineLayout, 0, 1, &m_ssaoDescSet, 0, nullptr);
            vkCmdDispatch(cmd, (m_rtWidth + 7) / 8, (m_rtHeight + 7) / 8, 1);
            VkContext::transitionImageLayout(cmd, m_ssaoOut.image, VK_IMAGE_LAYOUT_GENERAL,
                                             (doBloom || glareActive) ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                             VK_IMAGE_ASPECT_COLOR_BIT);
            readbackImg = m_ssaoOut.image;
        }
        if (doBloom) {
            const uint32_t bw = m_bloomA.width;
            const uint32_t bh = m_bloomA.height;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipeline);

            // Stage 0: bright extract (lit -> bloomA)
            if (!doSsao) {
                VkContext::transitionImageLayout(cmd, m_resolveColor.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            }
            VkContext::transitionImageLayout(cmd, m_bloomA.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
            PostBloomPushConstants pc{bw, bh, m_rtWidth, m_rtHeight, 0u, params.bloomStrength, 0.42f, 0.0f};
            vkCmdPushConstants(cmd, m_bloomPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipelineLayout, 0, 1,
                                    doSsao ? &m_bloomSsaoDescSets[0] : &m_bloomDescSets[0], 0, nullptr);
            vkCmdDispatch(cmd, (bw + 7) / 8, (bh + 7) / 8, 1);

            // Stage 1: horizontal blur (bloomA -> bloomB)
            VkContext::transitionImageLayout(cmd, m_bloomA.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            VkContext::transitionImageLayout(cmd, m_bloomB.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
            pc = {bw, bh, bw, bh, 1u, params.bloomStrength, 0.42f, 0.0f};
            vkCmdPushConstants(cmd, m_bloomPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipelineLayout, 0, 1, &m_bloomDescSets[1], 0, nullptr);
            vkCmdDispatch(cmd, (bw + 7) / 8, (bh + 7) / 8, 1);

            // Stage 2: vertical blur (bloomB -> bloomA)
            VkContext::transitionImageLayout(cmd, m_bloomB.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            VkContext::transitionImageLayout(cmd, m_bloomA.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
            pc = {bw, bh, bw, bh, 2u, params.bloomStrength, 0.42f, 0.0f};
            vkCmdPushConstants(cmd, m_bloomPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipelineLayout, 0, 1, &m_bloomDescSets[2], 0, nullptr);
            vkCmdDispatch(cmd, (bw + 7) / 8, (bh + 7) / 8, 1);

            // Stage 3: composite (lit + bloomA -> postOut)
            VkContext::transitionImageLayout(cmd, m_bloomA.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            VkContext::transitionImageLayout(cmd, m_postOut.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
            pc = {m_rtWidth, m_rtHeight, bw, bh, 3u, params.bloomStrength, 0.42f, 0.0f};
            vkCmdPushConstants(cmd, m_bloomPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipelineLayout, 0, 1,
                                    doSsao ? &m_bloomSsaoDescSets[1] : &m_bloomDescSets[3], 0, nullptr);
            vkCmdDispatch(cmd, (m_rtWidth + 7) / 8, (m_rtHeight + 7) / 8, 1);

            VkContext::transitionImageLayout(cmd, m_postOut.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            readbackImg = m_postOut.image;
        }

        if (glareActive) {
            // Physical glare: Airy PSF of the given f-number as 6 Gaussian bands on a half-res pyramid,
            // energy-conserving (keep + sum of weights = 1), then the tonemap curve. See src/glareweights.h.
            const Glare::Bands bands = Glare::computeBands(std::clamp(params.glareFNumber, 1.0f, 32.0f), Glare::kGlarePixelPitchUm);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_glarePipeline);
            const auto toRead = [&](VkImage img) {
                VkContext::transitionImageLayout(cmd, img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            };
            const auto toWrite = [&](VkImage img, VkImageLayout from) {
                VkContext::transitionImageLayout(cmd, img, from, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
            };
            const auto dispatch = [&](VkDescriptorSet set, uint32_t ow, uint32_t oh, uint32_t sw, uint32_t sh,
                                      uint32_t mode, float sigma, uint32_t hasCoarser, const float* w) {
                GlarePushConstants gp{ow, oh, sw, sh, mode, sigma, int32_t(baseTonemapOp), hasCoarser,
                                      {0.0f, 0.0f, 0.0f, 0.0f}, {bands.keep[0], bands.keep[1], bands.keep[2], 1.0f}};
                if (w) { gp.weight[0] = w[0]; gp.weight[1] = w[1]; gp.weight[2] = w[2]; }
                vkCmdPushConstants(cmd, m_glarePipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(gp), &gp);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_glarePipelineLayout, 0, 1, &set, 0, nullptr);
                vkCmdDispatch(cmd, (ow + 7) / 8, (oh + 7) / 8, 1);
            };
            if (!doSsao)
                VkContext::transitionImageLayout(cmd, m_resolveColor.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);

            // Downsample chain: scene -> level 1 -> ... -> level 6
            for (int k = 0; k < kGlareLevels; ++k) {
                const uint32_t sw = k == 0 ? m_rtWidth : m_glareA[k - 1].width;
                const uint32_t sh = k == 0 ? m_rtHeight : m_glareA[k - 1].height;
                toWrite(m_glareA[k].image, VK_IMAGE_LAYOUT_UNDEFINED);
                dispatch(k == 0 && doSsao ? m_glareDescSets[6] : m_glareDescSets[k], m_glareA[k].width, m_glareA[k].height, sw, sh, 0u, 0.0f, 0u, nullptr);
                toRead(m_glareA[k].image);
            }
            // Coarsest to finest: band k = Gaussian blur at level k+1, summed with the bands below it.
            for (int k = kGlareLevels - 1; k >= 0; --k) {
                const uint32_t gw = m_glareA[k].width, gh = m_glareA[k].height;
                toWrite(m_glareB[k].image, VK_IMAGE_LAYOUT_UNDEFINED);
                dispatch(m_glareDescSets[7 + k], gw, gh, gw, gh, 1u, bands.levelSigma[k], 0u, nullptr);
                toRead(m_glareB[k].image);
                toWrite(m_glareA[k].image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                dispatch(m_glareDescSets[13 + k], gw, gh, gw, gh, 2u, bands.levelSigma[k],
                         k + 1 < kGlareLevels ? 1u : 0u, bands.weight[k]);
                toRead(m_glareA[k].image);
            }
            // Composite: curve(scene * keep + glare) -> postOut (display RGBA8)
            toWrite(m_postOut.image, VK_IMAGE_LAYOUT_UNDEFINED);
            dispatch(doSsao ? m_glareDescSets[20] : m_glareDescSets[19], m_rtWidth, m_rtHeight,
                     m_glareA[0].width, m_glareA[0].height, 3u, 0.0f, 0u, nullptr);
            VkContext::transitionImageLayout(cmd, m_postOut.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            readbackImg = m_postOut.image;
        }

        // 3. Copy resolved RGBA8 image to persistently-mapped staging buffer + host-read barrier
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {m_rtWidth, m_rtHeight, 1};
        vkCmdCopyImageToBuffer(cmd, readbackImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_readbackStaging.buffer, 1, &copy);

        VkBufferMemoryBarrier hostBarrier{};
        hostBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        hostBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        hostBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hostBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hostBarrier.buffer = m_readbackStaging.buffer;
        hostBarrier.offset = 0;
        hostBarrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 0, nullptr, 1, &hostBarrier, 0, nullptr);
    });

    if (!ok) return {};
    QImage out(int(m_rtWidth), int(m_rtHeight), QImage::Format_RGBA8888);
    const uchar* src = static_cast<const uchar*>(m_readbackStaging.mapped);
    for (uint32_t y = 0; y < m_rtHeight; ++y)
        std::memcpy(out.scanLine(int(y)), src + VkDeviceSize(y) * m_rtWidth * 4u, m_rtWidth * 4u);
    return out;
}

void VkPreviewRenderer::destroyRayTracingResources()
{
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();
    if (dev != VK_NULL_HANDLE && ctx.pfnDestroyAS()) {
        if (m_tlas) { ctx.pfnDestroyAS()(dev, m_tlas, nullptr); m_tlas = VK_NULL_HANDLE; }
        if (m_blas) { ctx.pfnDestroyAS()(dev, m_blas, nullptr); m_blas = VK_NULL_HANDLE; }
    }
    ctx.destroyBuffer(m_tlasBuffer);
    ctx.destroyBuffer(m_tlasInstanceBuffer);
    ctx.destroyBuffer(m_blasBuffer);
    m_blasDirty = true;
    m_tlasDirty = true;
}

bool VkPreviewRenderer::buildBlas()
{
    VkContext& ctx = VkContext::shared();
    if (!ctx.supportsRayQuery() || m_meshVertexCount == 0 || m_meshIndexCount < 3) return false;
    VkDevice dev = ctx.device();
    vkDeviceWaitIdle(dev);

    if (m_blas) { ctx.pfnDestroyAS()(dev, m_blas, nullptr); m_blas = VK_NULL_HANDLE; }
    ctx.destroyBuffer(m_blasBuffer);

    const uint32_t primCount = m_meshIndexCount / 3u;
    VkAccelerationStructureGeometryTrianglesDataKHR tris{};
    tris.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    tris.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    tris.vertexData.deviceAddress = ctx.bufferDeviceAddress(m_meshVbo.buffer);
    tris.vertexStride = sizeof(VkPbrVertex);
    tris.maxVertex = m_meshVertexCount - 1u;
    tris.indexType = VK_INDEX_TYPE_UINT32;
    tris.indexData.deviceAddress = ctx.bufferDeviceAddress(m_meshIbo.buffer);

    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.flags = 0;
    geom.geometry.triangles = tris;

    VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
    buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    buildInfo.geometryCount = 1;
    buildInfo.pGeometries = &geom;

    VkAccelerationStructureBuildSizesInfoKHR sizeInfo{};
    sizeInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    ctx.pfnGetASBuildSizes()(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &primCount, &sizeInfo);

    if (!ctx.createBuffer(sizeInfo.accelerationStructureSize,
                          VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, m_blasBuffer))
        return false;

    VkAccelerationStructureCreateInfoKHR asCreate{};
    asCreate.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    asCreate.buffer = m_blasBuffer.buffer;
    asCreate.size = sizeInfo.accelerationStructureSize;
    asCreate.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    if (ctx.pfnCreateAS()(dev, &asCreate, nullptr, &m_blas) != VK_SUCCESS) return false;

    VkBufferHandle scratch;
    if (!ctx.createBuffer(sizeInfo.buildScratchSize + 256u,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, scratch))
        return false;
    const VkDeviceAddress scratchAddr = (ctx.bufferDeviceAddress(scratch.buffer) + 255ULL) & ~255ULL;

    buildInfo.dstAccelerationStructure = m_blas;
    buildInfo.scratchData.deviceAddress = scratchAddr;

    VkAccelerationStructureBuildRangeInfoKHR rangeInfo{primCount, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &rangeInfo;

    const bool ok = ctx.executeImmediate([&](VkCommandBuffer cmd) {
        ctx.pfnCmdBuildAS()(cmd, 1, &buildInfo, &pRange);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                           VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                           VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
    });
    ctx.destroyBuffer(scratch);
    if (ok) {
        m_blasDirty = false;
        m_tlasDirty = true;
    }
    return ok;
}

bool VkPreviewRenderer::buildTlas(const QMatrix4x4& model)
{
    VkContext& ctx = VkContext::shared();
    if (!ctx.supportsRayQuery() || m_blas == VK_NULL_HANDLE) return false;
    VkDevice dev = ctx.device();
    vkDeviceWaitIdle(dev);

    VkAccelerationStructureDeviceAddressInfoKHR blasAddrInfo{};
    blasAddrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    blasAddrInfo.accelerationStructure = m_blas;
    const VkDeviceAddress blasAddr = ctx.pfnGetASDeviceAddress()(dev, &blasAddrInfo);

    VkAccelerationStructureInstanceKHR inst{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c)
            inst.transform.matrix[r][c] = model(r, c);
    inst.instanceCustomIndex = 0;
    inst.mask = 0xFF;
    inst.instanceShaderBindingTableRecordOffset = 0;
    inst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    inst.accelerationStructureReference = blasAddr;

    if (!m_tlasInstanceBuffer.buffer) {
        if (!ctx.createBuffer(sizeof(VkAccelerationStructureInstanceKHR),
                              VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                              m_tlasInstanceBuffer, true))
            return false;
    }
    std::memcpy(m_tlasInstanceBuffer.mapped, &inst, sizeof(inst));

    if (m_tlas) { ctx.pfnDestroyAS()(dev, m_tlas, nullptr); m_tlas = VK_NULL_HANDLE; }
    ctx.destroyBuffer(m_tlasBuffer);

    VkAccelerationStructureGeometryInstancesDataKHR instances{};
    instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    instances.arrayOfPointers = VK_FALSE;
    instances.data.deviceAddress = ctx.bufferDeviceAddress(m_tlasInstanceBuffer.buffer);

    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geom.flags = 0;
    geom.geometry.instances = instances;

    const uint32_t instCount = 1u;
    VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
    buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    buildInfo.geometryCount = 1;
    buildInfo.pGeometries = &geom;

    VkAccelerationStructureBuildSizesInfoKHR sizeInfo{};
    sizeInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    ctx.pfnGetASBuildSizes()(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &instCount, &sizeInfo);

    if (!ctx.createBuffer(sizeInfo.accelerationStructureSize,
                          VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, m_tlasBuffer))
        return false;

    VkAccelerationStructureCreateInfoKHR asCreate{};
    asCreate.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    asCreate.buffer = m_tlasBuffer.buffer;
    asCreate.size = sizeInfo.accelerationStructureSize;
    asCreate.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    if (ctx.pfnCreateAS()(dev, &asCreate, nullptr, &m_tlas) != VK_SUCCESS) return false;

    VkBufferHandle scratch;
    if (!ctx.createBuffer(sizeInfo.buildScratchSize + 256u,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, scratch))
        return false;
    const VkDeviceAddress scratchAddr = (ctx.bufferDeviceAddress(scratch.buffer) + 255ULL) & ~255ULL;

    buildInfo.dstAccelerationStructure = m_tlas;
    buildInfo.scratchData.deviceAddress = scratchAddr;

    VkAccelerationStructureBuildRangeInfoKHR rangeInfo{instCount, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &rangeInfo;

    const bool ok = ctx.executeImmediate([&](VkCommandBuffer cmd) {
        ctx.pfnCmdBuildAS()(cmd, 1, &buildInfo, &pRange);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                           VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                           VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
    });
    ctx.destroyBuffer(scratch);
    if (ok) {
        m_tlasModel = model;
        m_tlasDirty = false;
        m_ptDescDirty = true;
    }
    return ok;
}

QImage VkPreviewRenderer::renderPathTracedFrame(const RenderParams& params, int sampleIndex, int maxBounces, float fireflyClamp, bool denoise)
{
    if (!supportsRayQuery() || m_meshIndexCount < 3) return {};
    VkContext& ctx = VkContext::shared();
    VkDevice dev = ctx.device();

    const VkSampleCountFlagBits samples = clampSampleCount(params.msaaSamples, ctx.maxMsaaSamples());
    if (!ensureRenderTargets(uint32_t(std::max(16, params.width)), uint32_t(std::max(16, params.height)), samples))
        return {};
    if (m_blasDirty && !buildBlas()) return {};
    if ((m_tlasDirty || m_tlasModel != params.model) && !buildTlas(params.model)) return {};

    if (m_ptDescDirty && m_ptDescSet && m_tlas && m_ptAccum.view && m_postOut.view) {
        VkDescriptorBufferInfo uboInfo{m_uniformBuffer.buffer, 0, sizeof(VkPbrFrameUniforms)};
        VkWriteDescriptorSetAccelerationStructureKHR asWrite{};
        asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
        asWrite.accelerationStructureCount = 1;
        asWrite.pAccelerationStructures = &m_tlas;
        VkDescriptorBufferInfo vbInfo{m_meshVbo.buffer, 0, m_meshVbo.size};
        VkDescriptorBufferInfo ibInfo{m_meshIbo.buffer, 0, m_meshIbo.size};
        std::array<VkDescriptorImageInfo, 6> texInfos{{
            {VK_NULL_HANDLE, m_slotTextures[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[1].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[2].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[3].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[4].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_envSource.view,       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        }};
        std::array<VkDescriptorImageInfo, 2> sampInfos{{
            {m_linearWrap,  VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
            {m_linearClamp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
        }};
        VkDescriptorImageInfo accumInfo{VK_NULL_HANDLE, m_ptAccum.view, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, m_postOut.view, VK_IMAGE_LAYOUT_GENERAL};
        std::array<VkDescriptorImageInfo, 7> ptExtraTex{{
            {VK_NULL_HANDLE, m_slotTextures[6].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[7].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[8].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[9].view,  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[10].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[11].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {VK_NULL_HANDLE, m_slotTextures[12].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        }};

        std::array<VkWriteDescriptorSet, 21> writes{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_ptDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &uboInfo, nullptr};
        writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &asWrite, m_ptDescSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, nullptr, nullptr, nullptr};
        writes[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_ptDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &vbInfo, nullptr};
        writes[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_ptDescSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ibInfo, nullptr};
        for (uint32_t i = 0; i < 6; ++i)
            writes[4 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_ptDescSet, 4 + i, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &texInfos[i], nullptr, nullptr};
        for (uint32_t i = 0; i < 2; ++i)
            writes[10 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_ptDescSet, 10 + i, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &sampInfos[i], nullptr, nullptr};
        writes[12] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_ptDescSet, 12, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &accumInfo, nullptr, nullptr};
        writes[13] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_ptDescSet, 13, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo, nullptr, nullptr};
        for (uint32_t i = 0; i < 7; ++i)
            writes[14 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_ptDescSet, 14 + i, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ptExtraTex[i], nullptr, nullptr};
        vkUpdateDescriptorSets(dev, uint32_t(writes.size()), writes.data(), 0, nullptr);
        m_ptDescDirty = false;
    }

    VkPbrFrameUniforms ubo = params.uniforms;
    copyMat4(ubo.uModel, params.model);
    copyMat4(ubo.uViewProj, params.viewProj);
    copyMat4(ubo.uLightViewProj, params.lightViewProj);
    ubo.uEnvParams[1] = float(kPrefilterMips - 1);
    ubo.uViewportSize[0] = float(m_rtWidth);
    ubo.uViewportSize[1] = float(m_rtHeight);
    std::memcpy(m_uniformBuffer.mapped, &ubo, sizeof(ubo));

    if (params.wireframeOverlay && !params.wireframe && m_wireOverlayUbo.mapped) {
        VkPbrFrameUniforms wUbo = ubo;
        wUbo.uPreviewExtra[1] = 1.0f;
        std::memcpy(m_wireOverlayUbo.mapped, &wUbo, sizeof(wUbo));
    }

    if (params.drawGround) {
        VkPbrFrameUniforms gUbo = ubo;
        copyMat4(gUbo.uModel, QMatrix4x4());
        gUbo.uBaseColorWeight[0] = 1.0f; gUbo.uBaseColorWeight[1] = 1.0f; gUbo.uBaseColorWeight[2] = 1.0f; gUbo.uBaseColorWeight[3] = 1.0f;
        gUbo.uBaseTintOpacity[0] = 1.0f;  gUbo.uBaseTintOpacity[1] = 1.0f;  gUbo.uBaseTintOpacity[2] = 1.0f;   gUbo.uBaseTintOpacity[3] = 1.0f;
        gUbo.uRmaosFallback[0] = 0.85f;   gUbo.uRmaosFallback[1] = 0.0f;    gUbo.uRmaosFallback[2] = 1.0f;     gUbo.uRmaosFallback[3] = 0.25f;
        gUbo.uSpecColorIor[0] = 1.0f;     gUbo.uSpecColorIor[1] = 1.0f;     gUbo.uSpecColorIor[2] = 1.0f;      gUbo.uSpecColorIor[3] = 1.5f;
        gUbo.uEmissiveColorLum[0] = 0.0f; gUbo.uEmissiveColorLum[1] = 0.0f; gUbo.uEmissiveColorLum[2] = 0.0f; gUbo.uEmissiveColorLum[3] = 0.0f;
        gUbo.uCoatParams[0] = 0.0f;       gUbo.uFilmFuzzWeights[0] = 0.0f;  gUbo.uFilmFuzzWeights[1] = 0.0f;   gUbo.uSubsurfaceColorW[3] = 0.0f;
        gUbo.uFlags0[0] = 0.0f; gUbo.uFlags0[1] = 0.0f; gUbo.uFlags0[2] = 0.0f; gUbo.uFlags0[3] = 0.0f;
        gUbo.uFlags1[0] = 0.0f; gUbo.uFlags1[1] = 0.0f; gUbo.uFlags1[2] = 0.0f;
        gUbo.uViewportSize[3] = 0.0f;
        gUbo.uParallaxParams[0] = 0.0f; gUbo.uParallaxParams[3] = 0.0f;
        gUbo.uRmaosMapMask[0] = 0.0f; gUbo.uRmaosMapMask[1] = 0.0f; gUbo.uRmaosMapMask[2] = 0.0f; gUbo.uRmaosMapMask[3] = 0.0f;
        gUbo.uStateTint[0] = 1.0f; gUbo.uStateTint[1] = 1.0f; gUbo.uStateTint[2] = 1.0f; gUbo.uStateTint[3] = 0.0f;
        gUbo.uStateCoatColor[0] = 1.0f; gUbo.uStateCoatColor[1] = 1.0f; gUbo.uStateCoatColor[2] = 1.0f; gUbo.uStateCoatColor[3] = 0.0f;
        gUbo.uStateParams[0] = 0.5f; gUbo.uStateParams[1] = 0.0f; gUbo.uStateParams[2] = 0.0f; gUbo.uStateParams[3] = 0.0f;
        gUbo.uStateGlowColor[0] = 0.0f; gUbo.uStateGlowColor[1] = 0.0f; gUbo.uStateGlowColor[2] = 0.0f; gUbo.uStateGlowColor[3] = 0.0f;
        gUbo.uSubsurfaceBaseShape[0] = 0.0f; gUbo.uSubsurfaceBaseShape[1] = 1.0f; gUbo.uSubsurfaceBaseShape[2] = 1.0f; gUbo.uSubsurfaceBaseShape[3] = 0.0f;
        gUbo.uCustomEffects0[0] = 0.0f; gUbo.uCustomEffects0[1] = 0.0f; gUbo.uCustomEffects0[2] = 0.25f; gUbo.uCustomEffects0[3] = 0.0f;
        gUbo.uCustomEffects1[0] = 0.0f; gUbo.uCustomEffects1[1] = 0.0f; gUbo.uCustomEffects1[2] = 2.0f; gUbo.uCustomEffects1[3] = 0.0f;
        gUbo.uTintColorR[3] = 0.0f; gUbo.uTintColorG[3] = 0.0f; gUbo.uTintColorB[3] = 0.0f; gUbo.uTintColorA[3] = 0.0f;
        gUbo.uDetailBentParams[0] = 0.0f; gUbo.uDetailBentParams[1] = 1.0f; gUbo.uDetailBentParams[2] = 0.0f; gUbo.uDetailBentParams[3] = 0.0f;
        gUbo.uSubsurfaceExtra[0] = 1.0f; gUbo.uSubsurfaceExtra[1] = 0.0f; gUbo.uSubsurfaceExtra[2] = 0.0f; gUbo.uSubsurfaceExtra[3] = 0.0f;
        std::memcpy(m_groundUbo.mapped, &gUbo, sizeof(gUbo));
    }

    PtPushConstants pc{};
    copyMat4(pc.invViewProj, params.invViewProj);
    pc.width = m_rtWidth;
    pc.height = m_rtHeight;
    pc.sampleIndex = uint32_t(std::max(0, sampleIndex));
    pc.backgroundMode = uint32_t(params.backgroundMode);
    pc.maxBounces = uint32_t(std::clamp(maxBounces, 1, 8));
    pc.fireflyClamp = std::clamp(fireflyClamp, 1.0f, 100.0f);
    pc.drawGround = params.drawGround ? 1u : 0u;

    const bool doDenoise = denoise && sampleIndex < 32 && m_bloomPipeline != VK_NULL_HANDLE && m_denoiseDescSet != VK_NULL_HANDLE && m_ssaoOut.view != VK_NULL_HANDLE;
    if (doDenoise && m_bloomDescDirty && m_postOut.view && m_ssaoOut.view) {
        VkDescriptorImageInfo i0{VK_NULL_HANDLE, m_postOut.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo sm{m_linearClamp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkDescriptorImageInfo io{VK_NULL_HANDLE, m_ssaoOut.view, VK_IMAGE_LAYOUT_GENERAL};
        std::array<VkWriteDescriptorSet, 4> w{{
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_denoiseDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &i0, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_denoiseDescSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &i0, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_denoiseDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER,       &sm, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_denoiseDescSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &io, nullptr, nullptr},
        }};
        vkUpdateDescriptorSets(dev, uint32_t(w.size()), w.data(), 0, nullptr);
    }

    const bool ok = ctx.executeImmediate([&](VkCommandBuffer cmd) {
        if (sampleIndex <= 0) {
            VkContext::transitionImageLayout(cmd, m_ptAccum.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
        }
        VkContext::transitionImageLayout(cmd, m_postOut.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_ptPipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_ptPipelineLayout, 0, 1, &m_ptDescSet, 0, nullptr);
        vkCmdPushConstants(cmd, m_ptPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, (m_rtWidth + 7) / 8, (m_rtHeight + 7) / 8, 1);

        VkImage readbackImg = m_postOut.image;
        if (doDenoise) {
            VkContext::transitionImageLayout(cmd, m_postOut.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            VkContext::transitionImageLayout(cmd, m_ssaoOut.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipeline);
            const float blend = std::clamp(1.0f - float(sampleIndex) / 32.0f, 0.0f, 1.0f);
            PostBloomPushConstants dpc{m_rtWidth, m_rtHeight, m_rtWidth, m_rtHeight, 5u, blend, 0.0f, 0.0f};
            vkCmdPushConstants(cmd, m_bloomPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dpc), &dpc);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloomPipelineLayout, 0, 1, &m_denoiseDescSet, 0, nullptr);
            vkCmdDispatch(cmd, (m_rtWidth + 7) / 8, (m_rtHeight + 7) / 8, 1);
            VkContext::transitionImageLayout(cmd, m_ssaoOut.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
            readbackImg = m_ssaoOut.image;
        } else {
            VkContext::transitionImageLayout(cmd, m_postOut.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
        }

        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {m_rtWidth, m_rtHeight, 1};
        vkCmdCopyImageToBuffer(cmd, readbackImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_readbackStaging.buffer, 1, &copy);

        VkBufferMemoryBarrier hostBarrier{};
        hostBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        hostBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        hostBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hostBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hostBarrier.buffer = m_readbackStaging.buffer;
        hostBarrier.offset = 0;
        hostBarrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 0, nullptr, 1, &hostBarrier, 0, nullptr);
    });

    if (!ok) return {};
    QImage out(int(m_rtWidth), int(m_rtHeight), QImage::Format_RGBA8888);
    const uchar* src = static_cast<const uchar*>(m_readbackStaging.mapped);
    for (uint32_t y = 0; y < m_rtHeight; ++y)
        std::memcpy(out.scanLine(int(y)), src + VkDeviceSize(y) * m_rtWidth * 4u, m_rtWidth * 4u);
    return out;
}
