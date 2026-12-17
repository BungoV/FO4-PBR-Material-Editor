#include "optixdenoiser.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <algorithm>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

// Minimal OptiX 7.3 (ABI 55) POD structs matching NVIDIA's official optix_types.h layout
using CUdeviceptr = uint64_t;
using CUstream = void*;
using CUcontext = void*;
using OptixDeviceContext = void*;
using OptixDenoiser = void*;

constexpr int kOptixAbi55 = 55;
constexpr int kOptixDenoiserModelKindHdr = 0x2323;
constexpr int kOptixPixelFormatFloat4 = 0x2204; // OPTIX_PIXEL_FORMAT_FLOAT4 (ABI 55)

struct OptixDenoiserOptions55 {
    uint32_t guideAlbedo;
    uint32_t guideNormal;
};

struct OptixDenoiserSizes55 {
    size_t stateSizeInBytes;
    size_t withOverlapScratchSizeInBytes;
    size_t withoutOverlapScratchSizeInBytes;
    uint32_t overlapWindowSizeInPixels;
};

struct OptixImage2D55 {
    CUdeviceptr data;
    uint32_t width;
    uint32_t height;
    uint32_t rowStrideInBytes;
    uint32_t pixelStrideInBytes;
    int format;
};

struct OptixDenoiserParams55 {
    uint32_t denoiseAlpha;
    CUdeviceptr hdrIntensity;
    float blendFactor;
    CUdeviceptr hdrAverageColor;
};

struct OptixDenoiserGuideLayer55 {
    OptixImage2D55 albedo;
    OptixImage2D55 normal;
    OptixImage2D55 flow;
};

struct OptixDenoiserLayer55 {
    OptixImage2D55 input;
    OptixImage2D55 previousOutput;
    OptixImage2D55 output;
};

using FnCuInit             = int (*)(uint32_t);
using FnCuDeviceGet        = int (*)(int*, int);
using FnCuDeviceGetName    = int (*)(char*, int, int);
using FnCuCtxCreate        = int (*)(CUcontext*, uint32_t, int);
using FnCuCtxDestroy       = int (*)(CUcontext);
using FnCuCtxPushCurrent   = int (*)(CUcontext);
using FnCuCtxPopCurrent    = int (*)(CUcontext*);
using FnCuStreamCreate     = int (*)(CUstream*, uint32_t);
using FnCuStreamDestroy    = int (*)(CUstream);
using FnCuStreamSync       = int (*)(CUstream);
using FnCuMemAlloc         = int (*)(CUdeviceptr*, size_t);
using FnCuMemFree          = int (*)(CUdeviceptr);
using FnCuMemcpyHtoDAsync  = int (*)(CUdeviceptr, const void*, size_t, CUstream);
using FnCuMemcpyDtoHAsync  = int (*)(void*, CUdeviceptr, size_t, CUstream);

// Minimal CUDA External Memory ABI structs (stable since CUDA 10.0)
constexpr int kCuExtMemHandleTypeOpaqueWin32 = 2;
struct CuExternalMemoryHandleDesc {
    int type;
    union {
        int fd;
        struct {
            void* handle;
            const void* name;
        } win32;
        const void* nvSciBufObject;
    } handle;
    unsigned long long size;
    unsigned int flags;
    unsigned int reserved[16];
};
struct CuExternalMemoryBufferDesc {
    unsigned long long offset;
    unsigned long long size;
    unsigned int flags;
    unsigned int reserved[16];
};
using FnCuImportExtMem      = int (*)(void**, const CuExternalMemoryHandleDesc*);
using FnCuExtMemMapBuf      = int (*)(CUdeviceptr*, void*, const CuExternalMemoryBufferDesc*);
using FnCuDestroyExtMem     = int (*)(void*);

using FnOptixQueryTable    = int (*)(int, uint32_t, void*, const void**, void*, size_t);
using FnOptixDevCtxCreate  = int (*)(CUcontext, const void*, OptixDeviceContext*);
using FnOptixDevCtxDestroy = int (*)(OptixDeviceContext);
using FnOptixDenCreate     = int (*)(OptixDeviceContext, int, const OptixDenoiserOptions55*, OptixDenoiser*);
using FnOptixDenDestroy    = int (*)(OptixDenoiser);
using FnOptixDenComputeMem = int (*)(OptixDenoiser, uint32_t, uint32_t, OptixDenoiserSizes55*);
using FnOptixDenSetup      = int (*)(OptixDenoiser, CUstream, uint32_t, uint32_t, CUdeviceptr, size_t, CUdeviceptr, size_t);
using FnOptixDenInvoke     = int (*)(OptixDenoiser, CUstream, const OptixDenoiserParams55*, CUdeviceptr, size_t,
                                     const OptixDenoiserGuideLayer55*, const OptixDenoiserLayer55*, uint32_t,
                                     uint32_t, uint32_t, CUdeviceptr, size_t);
using FnOptixDenIntensity  = int (*)(OptixDenoiser, CUstream, const OptixImage2D55*, CUdeviceptr, CUdeviceptr, size_t);

#ifdef Q_OS_WIN
HMODULE loadNvOptixLibrary()
{
    if (HMODULE h = LoadLibraryW(L"nvoptix.dll")) return h;
    // Standard Windows DCH driver location: C:\Windows\System32\DriverStore\FileRepository\nv_dispi.inf_amd64_*\nvoptix.dll
    const QString repo(QStringLiteral("C:/Windows/System32/DriverStore/FileRepository"));
    QDir repoDir(repo);
    if (!repoDir.exists()) return nullptr;
    const QStringList dirs = repoDir.entryList({QStringLiteral("nv_disp*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
    for (const QString& d : dirs) {
        const QString cand = repoDir.filePath(d + QStringLiteral("/nvoptix.dll"));
        if (QFileInfo::exists(cand)) {
            if (HMODULE h = LoadLibraryW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(cand).utf16())))
                return h;
        }
    }
    return nullptr;
}
#endif

} // namespace

OptixDenoiserEngine::OptixDenoiserEngine() = default;

OptixDenoiserEngine::~OptixDenoiserEngine()
{
    shutdown();
}

bool OptixDenoiserEngine::initialize(QString* error)
{
    if (m_ready) return true;
    if (m_attempted) return false;
    m_attempted = true;

#ifndef Q_OS_WIN
    if (error) *error = QStringLiteral("OptiX runtime loader is Windows-only.");
    return false;
#else
    HMODULE cudaMod = LoadLibraryW(L"nvcuda.dll");
    if (!cudaMod) {
        if (error) *error = QStringLiteral("nvcuda.dll not found.");
        return false;
    }
    HMODULE optixMod = loadNvOptixLibrary();
    if (!optixMod) {
        FreeLibrary(cudaMod);
        if (error) *error = QStringLiteral("nvoptix.dll not found.");
        return false;
    }
    m_cudaLib = cudaMod;
    m_optixLib = optixMod;

    m_cuInit            = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuInit"));
    m_cuDeviceGet       = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuDeviceGet"));
    m_cuDeviceGetName   = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuDeviceGetName"));
    m_cuCtxCreate       = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuCtxCreate_v2"));
    m_cuCtxDestroy      = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuCtxDestroy_v2"));
    m_cuCtxPushCurrent  = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuCtxPushCurrent_v2"));
    m_cuCtxPopCurrent   = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuCtxPopCurrent_v2"));
    m_cuStreamCreate    = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuStreamCreate"));
    m_cuStreamDestroy   = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuStreamDestroy_v2"));
    m_cuStreamSynchronize = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuStreamSynchronize"));
    m_cuMemAlloc        = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuMemAlloc_v2"));
    m_cuMemFree         = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuMemFree_v2"));
    m_cuMemcpyHtoDAsync = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuMemcpyHtoDAsync_v2"));
    m_cuMemcpyDtoHAsync = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuMemcpyDtoHAsync_v2"));
    m_cuImportExternalMemory = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuImportExternalMemory"));
    m_cuExternalMemoryGetMappedBuffer = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuExternalMemoryGetMappedBuffer"));
    m_cuDestroyExternalMemory = reinterpret_cast<void*>(GetProcAddress(cudaMod, "cuDestroyExternalMemory"));
    auto qft = reinterpret_cast<FnOptixQueryTable>(GetProcAddress(optixMod, "optixQueryFunctionTable"));

    if (!m_cuInit || !m_cuDeviceGet || !m_cuCtxCreate || !m_cuCtxDestroy || !m_cuCtxPushCurrent || !m_cuCtxPopCurrent
        || !m_cuStreamCreate || !m_cuStreamDestroy || !m_cuStreamSynchronize || !m_cuMemAlloc || !m_cuMemFree
        || !m_cuMemcpyHtoDAsync || !m_cuMemcpyDtoHAsync || !qft) {
        if (error) *error = QStringLiteral("Required CUDA/OptiX entry points missing.");
        shutdown();
        return false;
    }

    if (reinterpret_cast<FnCuInit>(m_cuInit)(0) != 0) {
        if (error) *error = QStringLiteral("cuInit failed.");
        shutdown();
        return false;
    }
    int dev = 0;
    if (reinterpret_cast<FnCuDeviceGet>(m_cuDeviceGet)(&dev, 0) != 0) {
        if (error) *error = QStringLiteral("cuDeviceGet failed.");
        shutdown();
        return false;
    }
    if (m_cuDeviceGetName) {
        char nameBuf[256]{};
        if (reinterpret_cast<FnCuDeviceGetName>(m_cuDeviceGetName)(nameBuf, sizeof(nameBuf), dev) == 0)
            m_deviceName = QString::fromUtf8(nameBuf);
    }
    if (reinterpret_cast<FnCuCtxCreate>(m_cuCtxCreate)(&m_cuCtx, 0, dev) != 0 || !m_cuCtx) {
        if (error) *error = QStringLiteral("cuCtxCreate_v2 failed.");
        shutdown();
        return false;
    }
    auto popAndShutdown = [&]() {
        CUcontext popped = nullptr;
        reinterpret_cast<FnCuCtxPopCurrent>(m_cuCtxPopCurrent)(&popped);
        shutdown();
    };
    if (reinterpret_cast<FnCuStreamCreate>(m_cuStreamCreate)(&m_cuStream, 0) != 0) {
        if (error) *error = QStringLiteral("cuStreamCreate failed.");
        popAndShutdown();
        return false;
    }

    if (qft(kOptixAbi55, 0, nullptr, nullptr, m_optixTable, sizeof(m_optixTable)) != 0) {
        if (error) *error = QStringLiteral("optixQueryFunctionTable(ABI 55) failed.");
        popAndShutdown();
        return false;
    }

    auto devCtxCreate = reinterpret_cast<FnOptixDevCtxCreate>(m_optixTable[2]);
    auto denCreate    = reinterpret_cast<FnOptixDenCreate>(m_optixTable[35]);
    if (!devCtxCreate || !denCreate || !m_optixTable[39] || !m_optixTable[40]) {
        if (error) *error = QStringLiteral("OptiX function table missing required denoiser entry points.");
        popAndShutdown();
        return false;
    }
    if (devCtxCreate(m_cuCtx, nullptr, &m_optixCtx) != 0 || !m_optixCtx) {
        if (error) *error = QStringLiteral("optixDeviceContextCreate failed.");
        popAndShutdown();
        return false;
    }
    OptixDenoiserOptions55 opts{1u, 1u};
    if (denCreate(m_optixCtx, kOptixDenoiserModelKindHdr, &opts, &m_denoiser) != 0 || !m_denoiser) {
        if (error) *error = QStringLiteral("optixDenoiserCreate(HDR) failed.");
        popAndShutdown();
        return false;
    }

    CUcontext popped = nullptr;
    reinterpret_cast<FnCuCtxPopCurrent>(m_cuCtxPopCurrent)(&popped);
    m_ready = true;
    return true;
#endif
}

void OptixDenoiserEngine::releaseBuffers()
{
    if (!m_cuMemFree) return;
    auto memFree = reinterpret_cast<FnCuMemFree>(m_cuMemFree);
    if (m_dState)     { memFree(m_dState);     m_dState = 0; }
    if (m_dScratch)   { memFree(m_dScratch);   m_dScratch = 0; }
    if (m_dIntensity) { memFree(m_dIntensity); m_dIntensity = 0; }
    if (m_dBeauty)    { memFree(m_dBeauty);    m_dBeauty = 0; }
    if (m_dAlbedo)    { memFree(m_dAlbedo);    m_dAlbedo = 0; }
    if (m_dNormal)    { memFree(m_dNormal);    m_dNormal = 0; }
    if (m_dOutput)    { memFree(m_dOutput);    m_dOutput = 0; }
    m_width = 0;
    m_height = 0;
    m_stateSize = 0;
    m_scratchSize = 0;
}

void OptixDenoiserEngine::releaseExternalMemory()
{
    if (m_extMem && m_cuDestroyExternalMemory) {
        if (m_cuCtx && m_cuCtxPushCurrent) {
            reinterpret_cast<FnCuCtxPushCurrent>(m_cuCtxPushCurrent)(m_cuCtx);
            if (m_extMemPtr && m_cuMemFree) {
                reinterpret_cast<FnCuMemFree>(m_cuMemFree)(m_extMemPtr);
                m_extMemPtr = 0;
            }
            reinterpret_cast<FnCuDestroyExtMem>(m_cuDestroyExternalMemory)(m_extMem);
            m_extMem = nullptr;
            CUcontext popped = nullptr;
            if (m_cuCtxPopCurrent) reinterpret_cast<FnCuCtxPopCurrent>(m_cuCtxPopCurrent)(&popped);
        }
    }
    m_importedHandle = nullptr;
    m_extMemPtr = 0;
    m_extMemSize = 0;
}

void OptixDenoiserEngine::shutdown()
{
    m_ready = false;
    releaseExternalMemory();
    if (m_cuCtx && m_cuCtxPushCurrent) {
        reinterpret_cast<FnCuCtxPushCurrent>(m_cuCtxPushCurrent)(m_cuCtx);
        releaseBuffers();
        if (m_denoiser && m_optixTable[36]) {
            reinterpret_cast<FnOptixDenDestroy>(m_optixTable[36])(m_denoiser);
            m_denoiser = nullptr;
        }
        if (m_optixCtx && m_optixTable[3]) {
            reinterpret_cast<FnOptixDevCtxDestroy>(m_optixTable[3])(m_optixCtx);
            m_optixCtx = nullptr;
        }
        if (m_cuStream && m_cuStreamDestroy) {
            reinterpret_cast<FnCuStreamDestroy>(m_cuStreamDestroy)(m_cuStream);
            m_cuStream = nullptr;
        }
        CUcontext popped = nullptr;
        if (m_cuCtxPopCurrent) reinterpret_cast<FnCuCtxPopCurrent>(m_cuCtxPopCurrent)(&popped);
        if (m_cuCtxDestroy) {
            reinterpret_cast<FnCuCtxDestroy>(m_cuCtxDestroy)(m_cuCtx);
            m_cuCtx = nullptr;
        }
    }
#ifdef Q_OS_WIN
    if (m_optixLib) { FreeLibrary(static_cast<HMODULE>(m_optixLib)); m_optixLib = nullptr; }
    if (m_cudaLib)  { FreeLibrary(static_cast<HMODULE>(m_cudaLib));  m_cudaLib = nullptr; }
#endif
}

bool OptixDenoiserEngine::ensureBuffers(uint32_t width, uint32_t height, bool allocateStagingPlanes)
{
    const bool haveBase = (m_width == width && m_height == height && m_dState && m_dScratch && m_dIntensity);
    const bool havePlanes = (!allocateStagingPlanes || (m_dBeauty && m_dAlbedo && m_dNormal && m_dOutput));
    if (haveBase && havePlanes)
        return true;

    releaseBuffers();

    auto denCompute = reinterpret_cast<FnOptixDenComputeMem>(m_optixTable[37]);
    auto denSetup   = reinterpret_cast<FnOptixDenSetup>(m_optixTable[38]);
    auto memAlloc   = reinterpret_cast<FnCuMemAlloc>(m_cuMemAlloc);
    if (!denCompute || !denSetup || !memAlloc) return false;

    OptixDenoiserSizes55 sizes{};
    if (denCompute(m_denoiser, width, height, &sizes) != 0) return false;

    const size_t imgBytes = size_t(width) * size_t(height) * 4u * sizeof(float);
    m_stateSize = sizes.stateSizeInBytes;
    m_scratchSize = std::max(sizes.withoutOverlapScratchSizeInBytes, size_t(4096));

    if (memAlloc(&m_dState, m_stateSize) != 0
        || memAlloc(&m_dScratch, m_scratchSize) != 0
        || memAlloc(&m_dIntensity, sizeof(float)) != 0) {
        releaseBuffers();
        return false;
    }
    if (allocateStagingPlanes) {
        if (memAlloc(&m_dBeauty, imgBytes) != 0
            || memAlloc(&m_dAlbedo, imgBytes) != 0
            || memAlloc(&m_dNormal, imgBytes) != 0
            || memAlloc(&m_dOutput, imgBytes) != 0) {
            releaseBuffers();
            return false;
        }
    }

    if (denSetup(m_denoiser, m_cuStream, width, height, m_dState, m_stateSize, m_dScratch, m_scratchSize) != 0) {
        releaseBuffers();
        return false;
    }

    m_width = width;
    m_height = height;
    return true;
}

bool OptixDenoiserEngine::denoiseSharedBuffer(uint32_t width, uint32_t height,
                                              void* win32MemHandle, size_t totalBytes,
                                              float blendFactor)
{
    if (!m_ready || !win32MemHandle || width < 4 || height < 4
        || !m_cuImportExternalMemory || !m_cuExternalMemoryGetMappedBuffer || !m_cuDestroyExternalMemory)
        return false;

    const size_t planeBytes = size_t(width) * size_t(height) * 4u * sizeof(float);
    if (totalBytes < planeBytes * 4u) return false;

    auto pushCtx = reinterpret_cast<FnCuCtxPushCurrent>(m_cuCtxPushCurrent);
    auto popCtx  = reinterpret_cast<FnCuCtxPopCurrent>(m_cuCtxPopCurrent);
    if (pushCtx(m_cuCtx) != 0) return false;

    bool ok = false;
    if (ensureBuffers(width, height, false)) {
        if (m_importedHandle != win32MemHandle || m_extMemSize != totalBytes || !m_extMemPtr) {
            if (m_extMemPtr && m_cuMemFree) {
                reinterpret_cast<FnCuMemFree>(m_cuMemFree)(m_extMemPtr);
                m_extMemPtr = 0;
            }
            if (m_extMem) {
                reinterpret_cast<FnCuDestroyExtMem>(m_cuDestroyExternalMemory)(m_extMem);
                m_extMem = nullptr;
            }
            CuExternalMemoryHandleDesc hDesc{};
            hDesc.type = kCuExtMemHandleTypeOpaqueWin32;
            hDesc.handle.win32.handle = win32MemHandle;
            hDesc.size = totalBytes;
            hDesc.flags = 1; // CUDA_EXTERNAL_MEMORY_DEDICATED
            if (reinterpret_cast<FnCuImportExtMem>(m_cuImportExternalMemory)(&m_extMem, &hDesc) == 0 && m_extMem) {
                CuExternalMemoryBufferDesc bDesc{};
                bDesc.offset = 0;
                bDesc.size = totalBytes;
                if (reinterpret_cast<FnCuExtMemMapBuf>(m_cuExternalMemoryGetMappedBuffer)(&m_extMemPtr, m_extMem, &bDesc) == 0 && m_extMemPtr) {
                    m_importedHandle = win32MemHandle;
                    m_extMemSize = totalBytes;
                }
            }
        }
        if (m_extMemPtr) {
            const uint32_t rowStride = width * 4u * uint32_t(sizeof(float));
            const uint32_t pixStride = 4u * uint32_t(sizeof(float));
            OptixImage2D55 beautyImg{m_extMemPtr,                  width, height, rowStride, pixStride, kOptixPixelFormatFloat4};
            OptixImage2D55 albedoImg{m_extMemPtr + planeBytes,     width, height, rowStride, pixStride, kOptixPixelFormatFloat4};
            OptixImage2D55 normalImg{m_extMemPtr + planeBytes * 2, width, height, rowStride, pixStride, kOptixPixelFormatFloat4};
            OptixImage2D55 outputImg{m_extMemPtr + planeBytes * 3, width, height, rowStride, pixStride, kOptixPixelFormatFloat4};

            OptixDenoiserGuideLayer55 guide{};
            guide.albedo = albedoImg;
            guide.normal = normalImg;
            OptixDenoiserLayer55 layer{};
            layer.input = beautyImg;
            layer.output = outputImg;
            OptixDenoiserParams55 params{};
            params.denoiseAlpha = 0u;
            params.hdrIntensity = m_dIntensity;
            params.blendFactor = std::clamp(blendFactor, 0.0f, 1.0f);

            auto denIntensity = reinterpret_cast<FnOptixDenIntensity>(m_optixTable[40]);
            auto denInvoke = reinterpret_cast<FnOptixDenInvoke>(m_optixTable[39]);
            auto sync = reinterpret_cast<FnCuStreamSync>(m_cuStreamSynchronize);
            if (denIntensity && denInvoke && sync
                && denIntensity(m_denoiser, m_cuStream, &beautyImg, m_dIntensity, m_dScratch, m_scratchSize) == 0
                && denInvoke(m_denoiser, m_cuStream, &params, m_dState, m_stateSize, &guide, &layer, 1u, 0u, 0u, m_dScratch, m_scratchSize) == 0
                && sync(m_cuStream) == 0) {
                ok = true;
            }
        }
    }

    CUcontext popped = nullptr;
    popCtx(&popped);
    return ok;
}

bool OptixDenoiserEngine::denoise(uint32_t width, uint32_t height,
                                  const float* beautyRgba32f,
                                  const float* albedoRgba32f,
                                  const float* normalRgba32f,
                                  float* outRgba32f,
                                  float blendFactor)
{
    if (!m_ready || !beautyRgba32f || !albedoRgba32f || !normalRgba32f || !outRgba32f || width < 4 || height < 4)
        return false;

    auto pushCtx = reinterpret_cast<FnCuCtxPushCurrent>(m_cuCtxPushCurrent);
    auto popCtx  = reinterpret_cast<FnCuCtxPopCurrent>(m_cuCtxPopCurrent);
    if (pushCtx(m_cuCtx) != 0) return false;

    bool ok = false;
    if (ensureBuffers(width, height, true)) {
        const size_t imgBytes = size_t(width) * size_t(height) * 4u * sizeof(float);
        auto h2d = reinterpret_cast<FnCuMemcpyHtoDAsync>(m_cuMemcpyHtoDAsync);
        auto d2h = reinterpret_cast<FnCuMemcpyDtoHAsync>(m_cuMemcpyDtoHAsync);
        auto sync = reinterpret_cast<FnCuStreamSync>(m_cuStreamSynchronize);
        auto denIntensity = reinterpret_cast<FnOptixDenIntensity>(m_optixTable[40]);
        auto denInvoke = reinterpret_cast<FnOptixDenInvoke>(m_optixTable[39]);

        const uint32_t rowStride = width * 4u * uint32_t(sizeof(float));
        const uint32_t pixStride = 4u * uint32_t(sizeof(float));

        OptixImage2D55 beautyImg{m_dBeauty, width, height, rowStride, pixStride, kOptixPixelFormatFloat4};
        OptixImage2D55 albedoImg{m_dAlbedo, width, height, rowStride, pixStride, kOptixPixelFormatFloat4};
        OptixImage2D55 normalImg{m_dNormal, width, height, rowStride, pixStride, kOptixPixelFormatFloat4};
        OptixImage2D55 outputImg{m_dOutput, width, height, rowStride, pixStride, kOptixPixelFormatFloat4};

        OptixDenoiserGuideLayer55 guide{};
        guide.albedo = albedoImg;
        guide.normal = normalImg;

        OptixDenoiserLayer55 layer{};
        layer.input = beautyImg;
        layer.output = outputImg;

        OptixDenoiserParams55 params{};
        params.denoiseAlpha = 0u;
        params.hdrIntensity = m_dIntensity;
        params.blendFactor = std::clamp(blendFactor, 0.0f, 1.0f);
        params.hdrAverageColor = 0;

        if (denIntensity && denInvoke && sync
            && h2d(m_dBeauty, beautyRgba32f, imgBytes, m_cuStream) == 0
            && h2d(m_dAlbedo, albedoRgba32f, imgBytes, m_cuStream) == 0
            && h2d(m_dNormal, normalRgba32f, imgBytes, m_cuStream) == 0
            && denIntensity(m_denoiser, m_cuStream, &beautyImg, m_dIntensity, m_dScratch, m_scratchSize) == 0
            && denInvoke(m_denoiser, m_cuStream, &params, m_dState, m_stateSize, &guide, &layer, 1u, 0u, 0u, m_dScratch, m_scratchSize) == 0
            && d2h(outRgba32f, m_dOutput, imgBytes, m_cuStream) == 0
            && sync(m_cuStream) == 0) {
            ok = true;
        }
    }

    CUcontext popped = nullptr;
    popCtx(&popped);
    return ok;
}
