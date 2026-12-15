#include "vkcontext.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

#include <QFile>
#include <QFloat16>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

int sampleFlagsToMaxInt(VkSampleCountFlags flags)
{
    if (flags & VK_SAMPLE_COUNT_8_BIT) return 8;
    if (flags & VK_SAMPLE_COUNT_4_BIT) return 4;
    if (flags & VK_SAMPLE_COUNT_2_BIT) return 2;
    return 1;
}

void layoutStagesAndAccess(VkImageLayout layout, VkPipelineStageFlags& stage, VkAccessFlags& access)
{
    switch (layout) {
    case VK_IMAGE_LAYOUT_UNDEFINED:
        stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        access = 0;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        access = VK_ACCESS_TRANSFER_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        access = VK_ACCESS_TRANSFER_READ_BIT;
        break;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        access = VK_ACCESS_SHADER_READ_BIT;
        break;
    case VK_IMAGE_LAYOUT_GENERAL:
        stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
        stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        break;
    default:
        stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        break;
    }
}

} // namespace

VkContext& VkContext::shared()
{
    static VkContext instance;
    return instance;
}

VkContext::~VkContext()
{
    shutdown();
}

bool VkContext::initialize(QString* error)
{
    std::lock_guard<std::mutex> lock(m_queueMutex);
    if (m_ready) return true;
    if (m_attempted) {
        if (error) *error = m_lastError;
        return false;
    }
    m_attempted = true;

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "PBRM Editor";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 5, 0);
    appInfo.pEngineName = "PBRM-Vulkan";
    appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    appInfo.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo instInfo{};
    instInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instInfo.pApplicationInfo = &appInfo;

    VkResult res = vkCreateInstance(&instInfo, nullptr, &m_instance);
    if (res != VK_SUCCESS) {
        m_lastError = QStringLiteral("vkCreateInstance failed (%1)").arg(int(res));
        if (error) *error = m_lastError;
        return false;
    }

    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(m_instance, &deviceCount, nullptr);
    if (deviceCount == 0) {
        m_lastError = QStringLiteral("No Vulkan physical devices found.");
        if (error) *error = m_lastError;
        return false;
    }
    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(m_instance, &deviceCount, devices.data());

    auto scoreDevice = [](VkPhysicalDevice dev, uint32_t& outQueueFamily) -> int {
        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qProps(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qCount, qProps.data());
        outQueueFamily = UINT32_MAX;
        for (uint32_t i = 0; i < qCount; ++i) {
            const VkQueueFlags need = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
            if ((qProps[i].queueFlags & need) == need) {
                outQueueFamily = i;
                break;
            }
        }
        if (outQueueFamily == UINT32_MAX) return -1;
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(dev, &props);
        int score = 0;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 10000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 1000;
        score += int(props.limits.maxImageDimension2D / 1024);
        return score;
    };

    int bestScore = -1;
    for (VkPhysicalDevice dev : devices) {
        uint32_t qf = UINT32_MAX;
        const int s = scoreDevice(dev, qf);
        if (s > bestScore) {
            bestScore = s;
            m_physicalDevice = dev;
            m_graphicsQueueFamily = qf;
        }
    }
    if (m_physicalDevice == VK_NULL_HANDLE || m_graphicsQueueFamily == UINT32_MAX) {
        m_lastError = QStringLiteral("No suitable Vulkan graphics+compute device found.");
        if (error) *error = m_lastError;
        return false;
    }

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(m_physicalDevice, &props);
    m_deviceName = QString::fromUtf8(props.deviceName);
    m_apiVersion = props.apiVersion;
    m_maxAnisotropy = props.limits.maxSamplerAnisotropy;
    const VkSampleCountFlags commonSamples =
        props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts;
    m_maxMsaaSamples = sampleFlagsToMaxInt(commonSamples);

    // Probe optional ray-query + acceleration structure support for hardware RT path tracing.
    uint32_t extCount = 0;
    vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &extCount, nullptr);
    std::vector<VkExtensionProperties> exts(extCount);
    vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &extCount, exts.data());
    bool hasRayQuery = false;
    bool hasAccelStruct = false;
    bool hasDeferredOps = false;
    bool hasExtMemWin32 = false;
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0) hasRayQuery = true;
        if (std::strcmp(e.extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0) hasAccelStruct = true;
        if (std::strcmp(e.extensionName, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0) hasDeferredOps = true;
#ifdef Q_OS_WIN
        if (std::strcmp(e.extensionName, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) == 0) hasExtMemWin32 = true;
#endif
    }

    VkPhysicalDeviceRayQueryFeaturesKHR rqFeatures{};
    rqFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR asFeatures{};
    asFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    asFeatures.pNext = &rqFeatures;
    VkPhysicalDeviceBufferDeviceAddressFeatures bdaFeatures{};
    bdaFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
    bdaFeatures.pNext = &asFeatures;
    VkPhysicalDeviceFeatures2 features2{};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.pNext = &bdaFeatures;
    vkGetPhysicalDeviceFeatures2(m_physicalDevice, &features2);

    const bool canEnableRayQuery = hasRayQuery && hasAccelStruct && hasDeferredOps
        && rqFeatures.rayQuery && asFeatures.accelerationStructure && bdaFeatures.bufferDeviceAddress;

    VkPhysicalDeviceFeatures enabledFeatures{};
    enabledFeatures.samplerAnisotropy = features2.features.samplerAnisotropy;
    enabledFeatures.fillModeNonSolid = features2.features.fillModeNonSolid;
    enabledFeatures.imageCubeArray = features2.features.imageCubeArray;
    enabledFeatures.independentBlend = features2.features.independentBlend;

    std::vector<const char*> enabledExtensions;
    VkPhysicalDeviceBufferDeviceAddressFeatures enableBda{};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR enableAs{};
    VkPhysicalDeviceRayQueryFeaturesKHR enableRq{};
    if (canEnableRayQuery) {
        enabledExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        enabledExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        enabledExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        enableRq.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        enableRq.rayQuery = VK_TRUE;
        enableAs.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        enableAs.accelerationStructure = VK_TRUE;
        enableAs.pNext = &enableRq;
        enableBda.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
        enableBda.bufferDeviceAddress = VK_TRUE;
        enableBda.pNext = &enableAs;
    }
#ifdef Q_OS_WIN
    if (hasExtMemWin32) {
        enabledExtensions.push_back(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
    }
#endif

    const float queuePriority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = m_graphicsQueueFamily;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &queuePriority;

    VkDeviceCreateInfo devInfo{};
    devInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    devInfo.pNext = canEnableRayQuery ? static_cast<const void*>(&enableBda) : nullptr;
    devInfo.queueCreateInfoCount = 1;
    devInfo.pQueueCreateInfos = &queueInfo;
    devInfo.enabledExtensionCount = uint32_t(enabledExtensions.size());
    devInfo.ppEnabledExtensionNames = enabledExtensions.empty() ? nullptr : enabledExtensions.data();
    devInfo.pEnabledFeatures = &enabledFeatures;

    res = vkCreateDevice(m_physicalDevice, &devInfo, nullptr, &m_device);
    if (res != VK_SUCCESS && canEnableRayQuery) {
        // Fallback without RT extensions if driver rejects RT features
        devInfo.pNext = nullptr;
        devInfo.enabledExtensionCount = 0;
        devInfo.ppEnabledExtensionNames = nullptr;
        res = vkCreateDevice(m_physicalDevice, &devInfo, nullptr, &m_device);
    }
    if (res != VK_SUCCESS) {
        m_lastError = QStringLiteral("vkCreateDevice failed (%1)").arg(int(res));
        if (error) *error = m_lastError;
        return false;
    }
    vkGetDeviceQueue(m_device, m_graphicsQueueFamily, 0, &m_graphicsQueue);

    if (canEnableRayQuery && devInfo.pNext != nullptr) {
        m_pfnGetASBuildSizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
            vkGetDeviceProcAddr(m_device, "vkGetAccelerationStructureBuildSizesKHR"));
        m_pfnCreateAS = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
            vkGetDeviceProcAddr(m_device, "vkCreateAccelerationStructureKHR"));
        m_pfnDestroyAS = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
            vkGetDeviceProcAddr(m_device, "vkDestroyAccelerationStructureKHR"));
        m_pfnCmdBuildAS = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
            vkGetDeviceProcAddr(m_device, "vkCmdBuildAccelerationStructuresKHR"));
        m_pfnGetASDeviceAddress = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
            vkGetDeviceProcAddr(m_device, "vkGetAccelerationStructureDeviceAddressKHR"));
        m_pfnGetBufferDeviceAddress = reinterpret_cast<PFN_vkGetBufferDeviceAddress>(
            vkGetDeviceProcAddr(m_device, "vkGetBufferDeviceAddress"));
        m_supportsRayQuery = m_pfnGetASBuildSizes && m_pfnCreateAS && m_pfnDestroyAS
                          && m_pfnCmdBuildAS && m_pfnGetASDeviceAddress && m_pfnGetBufferDeviceAddress;
    } else {
        m_supportsRayQuery = false;
    }
#ifdef Q_OS_WIN
    if (hasExtMemWin32 && m_device) {
        m_pfnGetMemoryWin32Handle = reinterpret_cast<void*>(vkGetDeviceProcAddr(m_device, "vkGetMemoryWin32HandleKHR"));
        m_supportsExternalMemoryWin32 = (m_pfnGetMemoryWin32Handle != nullptr);
    }
#endif

    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = m_graphicsQueueFamily;
    res = vkCreateCommandPool(m_device, &poolInfo, nullptr, &m_commandPool);
    if (res != VK_SUCCESS) {
        m_lastError = QStringLiteral("vkCreateCommandPool failed (%1)").arg(int(res));
        if (error) *error = m_lastError;
        return false;
    }

    m_ready = true;
    return true;
}

void VkContext::shutdown()
{
    std::lock_guard<std::mutex> lock(m_queueMutex);
    if (m_device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(m_device);
        if (m_commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(m_device, m_commandPool, nullptr);
            m_commandPool = VK_NULL_HANDLE;
        }
        vkDestroyDevice(m_device, nullptr);
        m_device = VK_NULL_HANDLE;
    }
    if (m_instance != VK_NULL_HANDLE) {
        vkDestroyInstance(m_instance, nullptr);
        m_instance = VK_NULL_HANDLE;
    }
    m_physicalDevice = VK_NULL_HANDLE;
    m_graphicsQueue = VK_NULL_HANDLE;
    m_ready = false;
    m_attempted = false;
}

uint32_t VkContext::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags properties) const
{
    VkPhysicalDeviceMemoryProperties memProps{};
    vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &memProps);
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & properties) == properties)
            return i;
    }
    return UINT32_MAX;
}

VkDeviceAddress VkContext::bufferDeviceAddress(VkBuffer buffer) const
{
    if (!m_device || !buffer || !m_pfnGetBufferDeviceAddress) return 0;
    VkBufferDeviceAddressInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = buffer;
    return m_pfnGetBufferDeviceAddress(m_device, &info);
}

bool VkContext::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memProps,
                             VkBufferHandle& out, bool mapPersistent) const
{
    destroyBuffer(out);
    if (!m_ready || size == 0) return false;

    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(m_device, &info, nullptr, &out.buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(m_device, out.buffer, &req);
    const uint32_t memType = findMemoryType(req.memoryTypeBits, memProps);
    if (memType == UINT32_MAX) {
        destroyBuffer(out);
        return false;
    }

    VkMemoryAllocateFlagsInfo allocFlags{};
    allocFlags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    allocFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.pNext = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? &allocFlags : nullptr;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memType;
    if (vkAllocateMemory(m_device, &alloc, nullptr, &out.memory) != VK_SUCCESS) {
        destroyBuffer(out);
        return false;
    }
    if (vkBindBufferMemory(m_device, out.buffer, out.memory, 0) != VK_SUCCESS) {
        destroyBuffer(out);
        return false;
    }
    out.size = size;
    if (mapPersistent) {
        if (vkMapMemory(m_device, out.memory, 0, size, 0, &out.mapped) != VK_SUCCESS) {
            destroyBuffer(out);
            return false;
        }
    }
    return true;
}

bool VkContext::createExportableBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                       VkBufferHandle& out, void** outWin32Handle) const
{
    destroyBuffer(out);
    if (outWin32Handle) *outWin32Handle = nullptr;
#ifndef Q_OS_WIN
    Q_UNUSED(size); Q_UNUSED(usage);
    return false;
#else
    if (!m_ready || !m_supportsExternalMemoryWin32 || !m_pfnGetMemoryWin32Handle || size == 0 || !outWin32Handle)
        return false;

    VkExternalMemoryBufferCreateInfo extBufInfo{};
    extBufInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    extBufInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.pNext = &extBufInfo;
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(m_device, &info, nullptr, &out.buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(m_device, out.buffer, &req);
    const uint32_t memType = findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) { destroyBuffer(out); return false; }

    VkMemoryDedicatedAllocateInfo dedInfo{};
    dedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedInfo.buffer = out.buffer;

    VkExportMemoryAllocateInfo exportInfo{};
    exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    exportInfo.pNext = &dedInfo;
    exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

    VkMemoryAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocInfo.pNext = &exportInfo;
    allocInfo.allocationSize = req.size;
    allocInfo.memoryTypeIndex = memType;
    if (vkAllocateMemory(m_device, &allocInfo, nullptr, &out.memory) != VK_SUCCESS) {
        destroyBuffer(out);
        return false;
    }
    if (vkBindBufferMemory(m_device, out.buffer, out.memory, 0) != VK_SUCCESS) {
        destroyBuffer(out);
        return false;
    }

    VkMemoryGetWin32HandleInfoKHR handleInfo{};
    handleInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    handleInfo.memory = out.memory;
    handleInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    HANDLE h = nullptr;
    auto fnGetHandle = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(m_pfnGetMemoryWin32Handle);
    if (fnGetHandle(m_device, &handleInfo, &h) != VK_SUCCESS || !h) {
        destroyBuffer(out);
        return false;
    }
    out.size = req.size;
    *outWin32Handle = static_cast<void*>(h);
    return true;
#endif
}

void VkContext::destroyBuffer(VkBufferHandle& buf) const
{
    if (!m_device) {
        buf = {};
        return;
    }
    if (buf.mapped && buf.memory != VK_NULL_HANDLE) {
        vkUnmapMemory(m_device, buf.memory);
        buf.mapped = nullptr;
    }
    if (buf.buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(m_device, buf.buffer, nullptr);
        buf.buffer = VK_NULL_HANDLE;
    }
    if (buf.memory != VK_NULL_HANDLE) {
        vkFreeMemory(m_device, buf.memory, nullptr);
        buf.memory = VK_NULL_HANDLE;
    }
    buf.size = 0;
}

bool VkContext::createImage(uint32_t width, uint32_t height, uint32_t mipLevels, uint32_t arrayLayers,
                            VkSampleCountFlagBits samples, VkFormat format, VkImageUsageFlags usage,
                            VkImageCreateFlags flags, VkImageAspectFlags aspect, VkImageViewType viewType,
                            VkImageHandle& out) const
{
    destroyImage(out);
    if (!m_ready || width == 0 || height == 0) return false;

    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.flags = flags;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = std::max(1u, mipLevels);
    info.arrayLayers = std::max(1u, arrayLayers);
    info.samples = samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (vkCreateImage(m_device, &info, nullptr, &out.image) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(m_device, out.image, &req);
    const uint32_t memType = findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (memType == UINT32_MAX) {
        destroyImage(out);
        return false;
    }

    VkMemoryAllocateFlagsInfo allocFlags{};
    allocFlags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    allocFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.pNext = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? &allocFlags : nullptr;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memType;
    if (vkAllocateMemory(m_device, &alloc, nullptr, &out.memory) != VK_SUCCESS) {
        destroyImage(out);
        return false;
    }
    if (vkBindImageMemory(m_device, out.image, out.memory, 0) != VK_SUCCESS) {
        destroyImage(out);
        return false;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = out.image;
    viewInfo.viewType = viewType;
    viewInfo.format = format;
    viewInfo.subresourceRange.aspectMask = aspect;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = info.mipLevels;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = info.arrayLayers;

    if (vkCreateImageView(m_device, &viewInfo, nullptr, &out.view) != VK_SUCCESS) {
        destroyImage(out);
        return false;
    }

    out.format = format;
    out.width = width;
    out.height = height;
    out.mipLevels = info.mipLevels;
    out.arrayLayers = info.arrayLayers;
    out.samples = samples;
    return true;
}

void VkContext::destroyImage(VkImageHandle& img) const
{
    if (!m_device) {
        img = {};
        return;
    }
    if (img.view != VK_NULL_HANDLE) {
        vkDestroyImageView(m_device, img.view, nullptr);
        img.view = VK_NULL_HANDLE;
    }
    if (img.image != VK_NULL_HANDLE) {
        vkDestroyImage(m_device, img.image, nullptr);
        img.image = VK_NULL_HANDLE;
    }
    if (img.memory != VK_NULL_HANDLE) {
        vkFreeMemory(m_device, img.memory, nullptr);
        img.memory = VK_NULL_HANDLE;
    }
    img.format = VK_FORMAT_UNDEFINED;
    img.width = img.height = 0;
    img.mipLevels = img.arrayLayers = 1;
}

bool VkContext::executeImmediate(const std::function<void(VkCommandBuffer)>& record) const
{
    if (!m_ready) return false;
    std::lock_guard<std::mutex> lock(m_queueMutex);

    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = m_commandPool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(m_device, &alloc, &cmd) != VK_SUCCESS) return false;

    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    record(cmd);
    vkEndCommandBuffer(cmd);

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    if (vkCreateFence(m_device, &fenceInfo, nullptr, &fence) != VK_SUCCESS) {
        vkFreeCommandBuffers(m_device, m_commandPool, 1, &cmd);
        return false;
    }

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    const VkResult subRes = vkQueueSubmit(m_graphicsQueue, 1, &submit, fence);
    if (subRes == VK_SUCCESS)
        vkWaitForFences(m_device, 1, &fence, VK_TRUE, UINT64_MAX);

    vkDestroyFence(m_device, fence, nullptr);
    vkFreeCommandBuffers(m_device, m_commandPool, 1, &cmd);
    return subRes == VK_SUCCESS;
}

void VkContext::transitionImageLayout(VkCommandBuffer cmd, VkImage image,
                                      VkImageLayout oldLayout, VkImageLayout newLayout,
                                      VkImageAspectFlags aspect,
                                      uint32_t baseMip, uint32_t mipCount,
                                      uint32_t baseLayer, uint32_t layerCount)
{
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = aspect;
    barrier.subresourceRange.baseMipLevel = baseMip;
    barrier.subresourceRange.levelCount = mipCount;
    barrier.subresourceRange.baseArrayLayer = baseLayer;
    barrier.subresourceRange.layerCount = layerCount;

    VkPipelineStageFlags srcStage = 0, dstStage = 0;
    layoutStagesAndAccess(oldLayout, srcStage, barrier.srcAccessMask);
    layoutStagesAndAccess(newLayout, dstStage, barrier.dstAccessMask);

    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

bool VkContext::uploadTexture2D(const QImage& source, bool generateMips, bool srgb, VkImageHandle& out) const
{
    if (!m_ready || source.isNull()) return false;
    const QImage rgba = source.convertToFormat(QImage::Format_RGBA8888);
    const uint32_t w = uint32_t(rgba.width());
    const uint32_t h = uint32_t(rgba.height());
    const uint32_t mips = generateMips ? (uint32_t(std::floor(std::log2(std::max(w, h)))) + 1u) : 1u;
    const VkFormat format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;

    const VkDeviceSize byteSize = VkDeviceSize(w) * VkDeviceSize(h) * 4u;
    VkBufferHandle staging;
    if (!createBuffer(byteSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      staging, true))
        return false;
    for (uint32_t y = 0; y < h; ++y)
        std::memcpy(static_cast<uchar*>(staging.mapped) + VkDeviceSize(y) * w * 4u, rgba.constScanLine(int(y)), w * 4u);

    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
        | (mips > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);
    if (!createImage(w, h, mips, 1, VK_SAMPLE_COUNT_1_BIT, format, usage, 0,
                     VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, out)) {
        destroyBuffer(staging);
        return false;
    }

    const bool ok = executeImmediate([&](VkCommandBuffer cmd) {
        transitionImageLayout(cmd, out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage(cmd, staging.buffer, out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        int32_t mipW = int32_t(w), mipH = int32_t(h);
        for (uint32_t i = 1; i < mips; ++i) {
            transitionImageLayout(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 1);
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1};
            blit.srcOffsets[1] = {mipW, mipH, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1};
            blit.dstOffsets[1] = {std::max(1, mipW / 2), std::max(1, mipH / 2), 1};
            vkCmdBlitImage(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            transitionImageLayout(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                  VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 1);
            mipW = std::max(1, mipW / 2);
            mipH = std::max(1, mipH / 2);
        }
        transitionImageLayout(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_IMAGE_ASPECT_COLOR_BIT, mips - 1, 1, 0, 1);
    });
    destroyBuffer(staging);
    return ok;
}

bool VkContext::uploadSolid2D(const QColor& color, VkImageHandle& out) const
{
    QImage img(1, 1, QImage::Format_RGBA8888);
    img.fill(color);
    return uploadTexture2D(img, false, false, out);
}

bool VkContext::uploadCubemap(const QVector<QImage>& faces, bool generateMips, bool hdr, VkImageHandle& out) const
{
    if (!m_ready || faces.size() != 6 || faces.front().isNull()) return false;
    const uint32_t size = uint32_t(faces.front().width());
    const uint32_t mips = generateMips ? (uint32_t(std::floor(std::log2(std::max(1u, size)))) + 1u) : 1u;
    const VkFormat format = hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    const VkDeviceSize pixelBytes = hdr ? 8u : 4u;
    const VkDeviceSize faceBytes = VkDeviceSize(size) * VkDeviceSize(size) * pixelBytes;

    VkBufferHandle staging;
    if (!createBuffer(faceBytes * 6u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      staging, true))
        return false;

    for (int f = 0; f < 6; ++f) {
        uchar* dstBase = static_cast<uchar*>(staging.mapped) + VkDeviceSize(f) * faceBytes;
        if (hdr) {
            const QImage src = faces[f].format() == QImage::Format_RGBA32FPx4
                ? faces[f] : faces[f].convertToFormat(QImage::Format_RGBA32FPx4);
            for (uint32_t y = 0; y < size; ++y) {
                const float* line = reinterpret_cast<const float*>(src.constScanLine(int(y)));
                qfloat16* dst = reinterpret_cast<qfloat16*>(dstBase + VkDeviceSize(y) * size * 8u);
                qFloatToFloat16(dst, line, qsizetype(size * 4u));
            }
        } else {
            const QImage src = faces[f].scaled(int(size), int(size)).convertToFormat(QImage::Format_RGBA8888);
            for (uint32_t y = 0; y < size; ++y)
                std::memcpy(dstBase + VkDeviceSize(y) * size * 4u, src.constScanLine(int(y)), size * 4u);
        }
    }

    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
        | (mips > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);
    if (!createImage(size, size, mips, 6, VK_SAMPLE_COUNT_1_BIT, format, usage,
                     VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_CUBE, out)) {
        destroyBuffer(staging);
        return false;
    }

    const bool ok = executeImmediate([&](VkCommandBuffer cmd) {
        transitionImageLayout(cmd, out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 6);
        std::vector<VkBufferImageCopy> regions(6);
        for (uint32_t f = 0; f < 6; ++f) {
            regions[f].bufferOffset = VkDeviceSize(f) * faceBytes;
            regions[f].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, f, 1};
            regions[f].imageExtent = {size, size, 1};
        }
        vkCmdCopyBufferToImage(cmd, staging.buffer, out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 6, regions.data());

        int32_t mipS = int32_t(size);
        for (uint32_t i = 1; i < mips; ++i) {
            transitionImageLayout(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 6);
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 6};
            blit.srcOffsets[1] = {mipS, mipS, 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 6};
            blit.dstOffsets[1] = {std::max(1, mipS / 2), std::max(1, mipS / 2), 1};
            vkCmdBlitImage(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            transitionImageLayout(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                  VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 6);
            mipS = std::max(1, mipS / 2);
        }
        transitionImageLayout(cmd, out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_IMAGE_ASPECT_COLOR_BIT, mips - 1, 1, 0, 6);
    });
    destroyBuffer(staging);
    return ok;
}

VkSampler VkContext::createSampler(bool linear, bool clampToEdge, float maxLod,
                                   bool anisotropy, VkBorderColor border) const
{
    if (!m_ready) return VK_NULL_HANDLE;
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    const VkSamplerAddressMode addr = clampToEdge ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeU = addr;
    info.addressModeV = addr;
    info.addressModeW = addr;
    info.anisotropyEnable = (anisotropy && m_maxAnisotropy > 1.0f) ? VK_TRUE : VK_FALSE;
    info.maxAnisotropy = std::min(8.0f, m_maxAnisotropy);
    info.maxLod = maxLod;
    info.borderColor = border;
    VkSampler sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(m_device, &info, nullptr, &sampler) != VK_SUCCESS) return VK_NULL_HANDLE;
    return sampler;
}

VkShaderModule VkContext::createShaderModule(const QByteArray& spirv, QString* error) const
{
    if (!m_ready || spirv.isEmpty() || (spirv.size() % 4) != 0) {
        if (error) *error = QStringLiteral("Invalid SPIR-V bytecode.");
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = size_t(spirv.size());
    info.pCode = reinterpret_cast<const uint32_t*>(spirv.constData());
    VkShaderModule mod = VK_NULL_HANDLE;
    const VkResult res = vkCreateShaderModule(m_device, &info, nullptr, &mod);
    if (res != VK_SUCCESS) {
        if (error) *error = QStringLiteral("vkCreateShaderModule failed (%1)").arg(int(res));
        return VK_NULL_HANDLE;
    }
    return mod;
}

VkShaderModule VkContext::loadShaderModule(const QString& resourcePath, QString* error) const
{
    QFile file(resourcePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot open SPIR-V resource: %1").arg(resourcePath);
        return VK_NULL_HANDLE;
    }
    return createShaderModule(file.readAll(), error);
}
