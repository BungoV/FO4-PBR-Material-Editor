#pragma once

#include <QString>
#include <cstdint>

// Runtime-loaded NVIDIA OptiX RTX AI Denoiser (ABI 55, zero compile-time CUDA/OptiX SDK dependency).
// Automatically detects nvcuda.dll + nvoptix.dll on NVIDIA RTX GPUs and returns false cleanly on
// non-NVIDIA or unsupported systems so the caller can fall back to the Vulkan A-Trous denoiser.
class OptixDenoiserEngine {
public:
    OptixDenoiserEngine();
    ~OptixDenoiserEngine();

    OptixDenoiserEngine(const OptixDenoiserEngine&) = delete;
    OptixDenoiserEngine& operator=(const OptixDenoiserEngine&) = delete;

    // Attempts to initialize CUDA + OptiX HDR denoiser (guideAlbedo + guideNormal).
    // Safe to call on any GPU/OS; returns false silently if unavailable.
    bool initialize(QString* error = nullptr);
    void shutdown();

    bool isReady() const { return m_ready; }
    QString deviceName() const { return m_deviceName; }

    // Denoises linear HDR RGBA32F beauty in-place using RGBA32F albedo and RGBA32F world normal.
    // blendFactor: 0.0 = 100% denoised, 1.0 = 100% raw beauty.
    bool denoise(uint32_t width, uint32_t height,
                 const float* beautyRgba32f,
                 const float* albedoRgba32f,
                 const float* normalRgba32f,
                 float* outRgba32f,
                 float blendFactor = 0.0f);

    // Zero-copy VRAM path: imports a Vulkan VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT buffer
    // containing 4 contiguous RGBA32F planes (Beauty, Albedo, Normal, Output) directly in GPU VRAM.
    bool denoiseSharedBuffer(uint32_t width, uint32_t height,
                             void* win32MemHandle, size_t totalBytes,
                             float blendFactor = 0.0f);
    void releaseExternalMemory();

private:
    bool ensureBuffers(uint32_t width, uint32_t height, bool allocateStagingPlanes);
    void releaseBuffers();

    bool m_ready = false;
    bool m_attempted = false;
    QString m_deviceName;

    void* m_cudaLib = nullptr;
    void* m_optixLib = nullptr;
    void* m_cuCtx = nullptr;
    void* m_cuStream = nullptr;
    void* m_optixCtx = nullptr;
    void* m_denoiser = nullptr;

    void* m_optixTable[43] = {};

    // CUDA Driver API function pointers
    void* m_cuInit = nullptr;
    void* m_cuDeviceGet = nullptr;
    void* m_cuDeviceGetName = nullptr;
    void* m_cuCtxCreate = nullptr;
    void* m_cuCtxDestroy = nullptr;
    void* m_cuCtxPushCurrent = nullptr;
    void* m_cuCtxPopCurrent = nullptr;
    void* m_cuStreamCreate = nullptr;
    void* m_cuStreamDestroy = nullptr;
    void* m_cuStreamSynchronize = nullptr;
    void* m_cuMemAlloc = nullptr;
    void* m_cuMemFree = nullptr;
    void* m_cuMemcpyHtoDAsync = nullptr;
    void* m_cuMemcpyDtoHAsync = nullptr;
    void* m_cuImportExternalMemory = nullptr;
    void* m_cuExternalMemoryGetMappedBuffer = nullptr;
    void* m_cuDestroyExternalMemory = nullptr;

    void* m_extMem = nullptr;
    void* m_importedHandle = nullptr;
    uint64_t m_extMemPtr = 0;
    size_t m_extMemSize = 0;

    uint32_t m_width = 0;
    uint32_t m_height = 0;
    uint64_t m_dState = 0;
    uint64_t m_dScratch = 0;
    uint64_t m_dIntensity = 0;
    uint64_t m_dBeauty = 0;
    uint64_t m_dAlbedo = 0;
    uint64_t m_dNormal = 0;
    uint64_t m_dOutput = 0;
    size_t m_stateSize = 0;
    size_t m_scratchSize = 0;
};
