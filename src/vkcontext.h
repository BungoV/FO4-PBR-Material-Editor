#pragma once

#include <vulkan/vulkan.h>

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QString>
#include <QVector>

#include <cstdint>
#include <functional>
#include <mutex>

struct VkBufferHandle {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct VkImageHandle {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
};

class VkContext {
public:
    static VkContext& shared();

    bool initialize(QString* error = nullptr);
    void shutdown();

    bool isReady() const { return m_ready; }
    QString deviceName() const { return m_deviceName; }
    QString lastError() const { return m_lastError; }
    uint32_t apiVersion() const { return m_apiVersion; }
    bool supportsRayQuery() const { return m_supportsRayQuery; }
    bool supportsExternalMemoryWin32() const { return m_supportsExternalMemoryWin32; }
    int maxMsaaSamples() const { return m_maxMsaaSamples; }

    VkInstance instance() const { return m_instance; }
    VkPhysicalDevice physicalDevice() const { return m_physicalDevice; }
    VkDevice device() const { return m_device; }
    VkQueue graphicsQueue() const { return m_graphicsQueue; }
    uint32_t graphicsQueueFamily() const { return m_graphicsQueueFamily; }
    VkCommandPool commandPool() const { return m_commandPool; }

    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags properties) const;

    bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memProps,
                      VkBufferHandle& out, bool mapPersistent = false) const;
    // Creates a DEVICE_LOCAL buffer backed by exportable Win32 opaque external memory (for zero-copy CUDA/OptiX interop).
    bool createExportableBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                VkBufferHandle& out, void** outWin32Handle) const;
    void destroyBuffer(VkBufferHandle& buf) const;

    bool createImage(uint32_t width, uint32_t height, uint32_t mipLevels, uint32_t arrayLayers,
                     VkSampleCountFlagBits samples, VkFormat format, VkImageUsageFlags usage,
                     VkImageCreateFlags flags, VkImageAspectFlags aspect, VkImageViewType viewType,
                     VkImageHandle& out) const;
    void destroyImage(VkImageHandle& img) const;

    bool executeImmediate(const std::function<void(VkCommandBuffer)>& record) const;

    static void transitionImageLayout(VkCommandBuffer cmd, VkImage image,
                                      VkImageLayout oldLayout, VkImageLayout newLayout,
                                      VkImageAspectFlags aspect,
                                      uint32_t baseMip = 0, uint32_t mipCount = 1,
                                      uint32_t baseLayer = 0, uint32_t layerCount = 1);

    bool uploadTexture2D(const QImage& source, bool generateMips, bool srgb, VkImageHandle& out) const;
    bool uploadSolid2D(const QColor& color, VkImageHandle& out) const;
    bool uploadCubemap(const QVector<QImage>& faces, bool generateMips, bool hdr, VkImageHandle& out) const;

    VkSampler createSampler(bool linear = true, bool clampToEdge = false, float maxLod = 16.0f,
                            bool anisotropy = true, VkBorderColor border = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE) const;
    VkShaderModule loadShaderModule(const QString& resourcePath, QString* error = nullptr) const;
    VkShaderModule createShaderModule(const QByteArray& spirv, QString* error = nullptr) const;

    VkDeviceAddress bufferDeviceAddress(VkBuffer buffer) const;

    PFN_vkGetAccelerationStructureBuildSizesKHR pfnGetASBuildSizes() const { return m_pfnGetASBuildSizes; }
    PFN_vkCreateAccelerationStructureKHR pfnCreateAS() const { return m_pfnCreateAS; }
    PFN_vkDestroyAccelerationStructureKHR pfnDestroyAS() const { return m_pfnDestroyAS; }
    PFN_vkCmdBuildAccelerationStructuresKHR pfnCmdBuildAS() const { return m_pfnCmdBuildAS; }
    PFN_vkGetAccelerationStructureDeviceAddressKHR pfnGetASDeviceAddress() const { return m_pfnGetASDeviceAddress; }

    std::mutex& queueMutex() const { return m_queueMutex; }

private:
    VkContext() = default;
    ~VkContext();
    VkContext(const VkContext&) = delete;
    VkContext& operator=(const VkContext&) = delete;

    bool m_ready = false;
    bool m_attempted = false;
    QString m_deviceName;
    QString m_lastError;
    uint32_t m_apiVersion = 0;
    bool m_supportsRayQuery = false;
    bool m_supportsExternalMemoryWin32 = false;
    int m_maxMsaaSamples = 1;
    float m_maxAnisotropy = 1.0f;

    VkInstance m_instance = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueue m_graphicsQueue = VK_NULL_HANDLE;
    uint32_t m_graphicsQueueFamily = UINT32_MAX;
    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    PFN_vkGetAccelerationStructureBuildSizesKHR m_pfnGetASBuildSizes = nullptr;
    PFN_vkCreateAccelerationStructureKHR m_pfnCreateAS = nullptr;
    PFN_vkDestroyAccelerationStructureKHR m_pfnDestroyAS = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR m_pfnCmdBuildAS = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR m_pfnGetASDeviceAddress = nullptr;
    PFN_vkGetBufferDeviceAddress m_pfnGetBufferDeviceAddress = nullptr;
    void* m_pfnGetMemoryWin32Handle = nullptr;
    mutable std::mutex m_queueMutex;
};
