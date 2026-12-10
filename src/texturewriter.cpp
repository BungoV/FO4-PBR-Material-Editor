#include "texturewriter.h"

#define RGBCX_IMPLEMENTATION
#include "rgbcx.h"
#include "bc7enc.h"

#include <QDataStream>
#include <QSaveFile>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace TextureWriter {

namespace {

// Plain per-channel 2x2 box average. Qt's smooth scaling premultiplies alpha,
// which would weight RGB by whatever data channel rides A (curvature, masks)
// and contrast-shift the chain; packed data needs independent, mean-preserving
// channels.
QImage halveImage(const QImage& source)
{
    const int width = qMax(1, source.width() / 2);
    const int height = qMax(1, source.height() / 2);
    QImage result(width, height, QImage::Format_RGBA8888);
    for (int y = 0; y < height; ++y) {
        const uchar* row0 = source.constScanLine(qMin(y * 2, source.height() - 1));
        const uchar* row1 = source.constScanLine(qMin(y * 2 + 1, source.height() - 1));
        uchar* out = result.scanLine(y);
        for (int x = 0; x < width; ++x) {
            const int x0 = qMin(x * 2, source.width() - 1) * 4;
            const int x1 = qMin(x * 2 + 1, source.width() - 1) * 4;
            for (int c = 0; c < 4; ++c)
                out[x * 4 + c] = uchar((int(row0[x0 + c]) + int(row0[x1 + c]) + int(row1[x0 + c]) + int(row1[x1 + c]) + 2) / 4);
        }
    }
    return result;
}

// Normal maps cannot use the packed-data box filter above: averaging encoded
// RG values shortens or biases the represented direction. Decode each 2x2
// footprint to unit tangent-space vectors, average in vector space, then
// renormalize and encode RG again. B/A remain independent mean-preserving data
// channels for BC7 normal layouts that also carry height or curvature.
QImage halveNormalImage(const QImage& source)
{
    const int width = qMax(1, source.width() / 2);
    const int height = qMax(1, source.height() / 2);
    QImage result(width, height, QImage::Format_RGBA8888);
    for (int y = 0; y < height; ++y) {
        const uchar* rows[2] = {
            source.constScanLine(qMin(y * 2, source.height() - 1)),
            source.constScanLine(qMin(y * 2 + 1, source.height() - 1))
        };
        uchar* out = result.scanLine(y);
        for (int x = 0; x < width; ++x) {
            const int xs[2] = {
                qMin(x * 2, source.width() - 1) * 4,
                qMin(x * 2 + 1, source.width() - 1) * 4
            };
            float averageX = 0.0f, averageY = 0.0f, averageZ = 0.0f;
            int dataB = 0, dataA = 0;
            for (int row = 0; row < 2; ++row) {
                for (int column = 0; column < 2; ++column) {
                    const uchar* texel = rows[row] + xs[column];
                    float nx = texel[0] / 255.0f * 2.0f - 1.0f;
                    float ny = texel[1] / 255.0f * 2.0f - 1.0f;
                    float nz = std::sqrt(qMax(0.0f, 1.0f - nx * nx - ny * ny));
                    const float inputLength = std::sqrt(nx * nx + ny * ny + nz * nz);
                    if (inputLength > 1.0e-6f) {
                        nx /= inputLength;
                        ny /= inputLength;
                        nz /= inputLength;
                    }
                    averageX += nx;
                    averageY += ny;
                    averageZ += nz;
                    dataB += texel[2];
                    dataA += texel[3];
                }
            }
            const float averageLength = std::sqrt(
                averageX * averageX + averageY * averageY + averageZ * averageZ);
            if (averageLength > 1.0e-6f) {
                averageX /= averageLength;
                averageY /= averageLength;
            } else {
                averageX = averageY = 0.0f;
            }
            out[x * 4] = uchar(std::lround(qBound(0.0f, averageX * 0.5f + 0.5f, 1.0f) * 255.0f));
            out[x * 4 + 1] = uchar(std::lround(qBound(0.0f, averageY * 0.5f + 0.5f, 1.0f) * 255.0f));
            out[x * 4 + 2] = uchar((dataB + 2) / 4);
            out[x * 4 + 3] = uchar((dataA + 2) / 4);
        }
    }
    return result;
}

double besselI0(double x)
{
    double sum = 1.0, term = 1.0;
    const double halfX = x * 0.5;
    for (int k = 1; k <= 12; ++k) {
        term *= (halfX * halfX) / double(k * k);
        sum += term;
        if (term < 1e-12) break;
    }
    return sum;
}

double sinc(double x)
{
    if (std::abs(x) < 1e-8) return 1.0;
    const double px = 3.14159265358979323846 * x;
    return std::sin(px) / px;
}

double evalMipKernel(double dist, double radius, const QString& filterName, double strength)
{
    const double ad = std::abs(dist);
    if (ad >= radius) return 0.0;
    if (filterName == QLatin1String("Lanczos")) {
        return sinc(ad) * sinc(ad / radius);
    }
    if (filterName == QLatin1String("Blur")) {
        const double sigma = 0.85 + strength * 0.9;
        return std::exp(-0.5 * (ad * ad) / (sigma * sigma));
    }
    // "Nice" (Kaiser windowed-sinc, alpha = 4.0) — also used as base for Sharpen*
    const double t = ad / radius;
    const double alpha = 4.0;
    const double kaiser = besselI0(alpha * std::sqrt(std::max(0.0, 1.0 - t * t))) / besselI0(alpha);
    return sinc(ad) * kaiser;
}

int wrapOrClamp(int coord, int size, bool clamp)
{
    if (size <= 1) return 0;
    if (clamp) return std::clamp(coord, 0, size - 1);
    int r = coord % size;
    return r < 0 ? (r + size) : r;
}

QImage downsampleFiltered(const QImage& source, const DdsWriteOptions& opts)
{
    const QString& f = opts.mipFilter;
    if (f.isEmpty() || f == QLatin1String("Box")) {
        return opts.normalMapMips ? halveNormalImage(source) : halveImage(source);
    }

    const int srcW = source.width();
    const int srcH = source.height();
    const int dstW = qMax(1, srcW / 2);
    const int dstH = qMax(1, srcH / 2);
    const double radius = (f == QLatin1String("Blur")) ? 2.5 : 3.0;
    const double strength = std::clamp(double(opts.mipFilterStrength), 0.0, 1.0);

    // Separable horizontal pass: srcW x srcH -> dstW x srcH (float RGBA)
    std::vector<float> tmp(size_t(dstW) * size_t(srcH) * 4, 0.0f);
    const double scaleX = double(srcW) / double(dstW);
    for (int dx = 0; dx < dstW; ++dx) {
        const double center = (dx + 0.5) * scaleX - 0.5;
        const int left = int(std::floor(center - radius * scaleX));
        const int right = int(std::ceil(center + radius * scaleX));
        std::vector<std::pair<int, double>> taps;
        double wSum = 0.0;
        for (int sx = left; sx <= right; ++sx) {
            const double w = evalMipKernel((sx - center) / scaleX, radius, f, strength);
            if (std::abs(w) > 1e-6) {
                taps.emplace_back(wrapOrClamp(sx, srcW, opts.clampU), w);
                wSum += w;
            }
        }
        const double invW = (std::abs(wSum) > 1e-8) ? (1.0 / wSum) : 1.0;
        for (int y = 0; y < srcH; ++y) {
            const uchar* row = source.constScanLine(y);
            float* dst = tmp.data() + (size_t(y) * size_t(dstW) + size_t(dx)) * 4;
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            for (const auto& [sx, w] : taps) {
                const uchar* px = row + sx * 4;
                acc[0] += px[0] * w;
                acc[1] += px[1] * w;
                acc[2] += px[2] * w;
                acc[3] += px[3] * w;
            }
            for (int c = 0; c < 4; ++c) dst[c] = float(acc[c] * invW);
        }
    }

    // Separable vertical pass: dstW x srcH -> dstW x dstH
    QImage result(dstW, dstH, QImage::Format_RGBA8888);
    const double scaleY = double(srcH) / double(dstH);
    for (int dy = 0; dy < dstH; ++dy) {
        const double center = (dy + 0.5) * scaleY - 0.5;
        const int top = int(std::floor(center - radius * scaleY));
        const int bottom = int(std::ceil(center + radius * scaleY));
        std::vector<std::pair<int, double>> taps;
        double wSum = 0.0;
        for (int sy = top; sy <= bottom; ++sy) {
            const double w = evalMipKernel((sy - center) / scaleY, radius, f, strength);
            if (std::abs(w) > 1e-6) {
                taps.emplace_back(wrapOrClamp(sy, srcH, opts.clampV), w);
                wSum += w;
            }
        }
        const double invW = (std::abs(wSum) > 1e-8) ? (1.0 / wSum) : 1.0;
        uchar* outRow = result.scanLine(dy);
        for (int dx = 0; dx < dstW; ++dx) {
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            for (const auto& [sy, w] : taps) {
                const float* px = tmp.data() + (size_t(sy) * size_t(dstW) + size_t(dx)) * 4;
                acc[0] += px[0] * w;
                acc[1] += px[1] * w;
                acc[2] += px[2] * w;
                acc[3] += px[3] * w;
            }
            if (opts.normalMapMips) {
                float nx = float(acc[0] * invW / 255.0 * 2.0 - 1.0);
                float ny = float(acc[1] * invW / 255.0 * 2.0 - 1.0);
                float nz = std::sqrt(std::max(0.0f, 1.0f - nx * nx - ny * ny));
                const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (len > 1e-6f) { nx /= len; ny /= len; }
                outRow[dx * 4]     = uchar(std::lround(std::clamp(nx * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
                outRow[dx * 4 + 1] = uchar(std::lround(std::clamp(ny * 0.5f + 0.5f, 0.0f, 1.0f) * 255.0f));
                outRow[dx * 4 + 2] = uchar(std::clamp(int(std::lround(acc[2] * invW)), 0, 255));
                outRow[dx * 4 + 3] = uchar(std::clamp(int(std::lround(acc[3] * invW)), 0, 255));
            } else {
                for (int c = 0; c < 4; ++c)
                    outRow[dx * 4 + c] = uchar(std::clamp(int(std::lround(acc[c] * invW)), 0, 255));
            }
        }
    }

    // Optional post-downsample unsharp mask for Sharpen Soft / Medium / Strong
    double sharpAmt = 0.0;
    if (f == QLatin1String("Sharpen Soft")) sharpAmt = 0.25 * (0.5 + strength);
    else if (f == QLatin1String("Sharpen Medium")) sharpAmt = 0.50 * (0.5 + strength);
    else if (f == QLatin1String("Sharpen Strong")) sharpAmt = 0.85 * (0.5 + strength);
    if (sharpAmt > 0.0 && dstW >= 3 && dstH >= 3 && !opts.normalMapMips) {
        const QImage copy = result.copy();
        for (int y = 0; y < dstH; ++y) {
            const uchar* rUp = copy.constScanLine(wrapOrClamp(y - 1, dstH, opts.clampV));
            const uchar* rMid = copy.constScanLine(y);
            const uchar* rDn = copy.constScanLine(wrapOrClamp(y + 1, dstH, opts.clampV));
            uchar* out = result.scanLine(y);
            for (int x = 0; x < dstW; ++x) {
                const int xl = wrapOrClamp(x - 1, dstW, opts.clampU) * 4;
                const int xm = x * 4;
                const int xr = wrapOrClamp(x + 1, dstW, opts.clampU) * 4;
                for (int c = 0; c < 3; ++c) {
                    const double blur = (rUp[xm + c] + rDn[xm + c] + rMid[xl + c] + rMid[xr + c]) * 0.25;
                    const double v = rMid[xm + c] + sharpAmt * (rMid[xm + c] - blur);
                    out[xm + c] = uchar(std::clamp(int(std::lround(v)), 0, 255));
                }
            }
        }
    }
    return result;
}

// Folds normal-map variance into the roughness (R) mip chain. Each normal mip
// is the plain average of decoded unit vectors; the shortening of that average
// measures how much normal detail the level lost, and that lost detail becomes
// roughness: alpha'^2 = alpha^2 + (1 - |avg N|), r = sqrt(alpha). Offline and
// physically motivated — the runtime then needs only its screen-space
// specular AA.
// Channel-independent bilinear resize without premultiplied-alpha RGB destruction.
QImage resizeRgbaIndependent(const QImage& src, int dstW, int dstH)
{
    const QImage rgba = (src.format() == QImage::Format_RGBA8888) ? src : src.convertToFormat(QImage::Format_RGBA8888);
    if (rgba.width() == dstW && rgba.height() == dstH)
        return rgba;
    QImage out(dstW, dstH, QImage::Format_RGBA8888);
    const float sx = float(rgba.width()) / float(qMax(1, dstW));
    const float sy = float(rgba.height()) / float(qMax(1, dstH));
    for (int y = 0; y < dstH; ++y) {
        const float fy = (y + 0.5f) * sy - 0.5f;
        const int y0 = qBound(0, int(std::floor(fy)), rgba.height() - 1);
        const int y1 = qBound(0, y0 + 1, rgba.height() - 1);
        const float wy = qBound(0.0f, fy - float(y0), 1.0f);
        const uchar* r0 = rgba.constScanLine(y0);
        const uchar* r1 = rgba.constScanLine(y1);
        uchar* dst = out.scanLine(y);
        for (int x = 0; x < dstW; ++x) {
            const float fx = (x + 0.5f) * sx - 0.5f;
            const int x0 = qBound(0, int(std::floor(fx)), rgba.width() - 1);
            const int x1 = qBound(0, x0 + 1, rgba.width() - 1);
            const float wx = qBound(0.0f, fx - float(x0), 1.0f);
            for (int c = 0; c < 4; ++c) {
                const float top = r0[x0 * 4 + c] * (1.0f - wx) + r0[x1 * 4 + c] * wx;
                const float bot = r1[x0 * 4 + c] * (1.0f - wx) + r1[x1 * 4 + c] * wx;
                dst[x * 4 + c] = uchar(std::clamp(int(std::lround(top * (1.0f - wy) + bot * wy)), 0, 255));
            }
        }
    }
    return out;
}

void applyToksvigToMips(QVector<QImage>& mips, const QImage& normalMap, int roughnessChannel = 0)
{
    if (mips.size() < 2 || normalMap.isNull()) return;
    const int ch = qBound(0, roughnessChannel, 3);
    const QImage baseNormal = resizeRgbaIndependent(normalMap, mips.first().width(), mips.first().height());
    // Decode to float vectors once; Z is reconstructed from XY so a packed
    // blue channel (height) cannot poison the variance estimate.
    int width = baseNormal.width(), height = baseNormal.height();
    QVector<float> vectors(width * height * 3);
    for (int y = 0; y < height; ++y) {
        const uchar* line = baseNormal.constScanLine(y);
        for (int x = 0; x < width; ++x) {
            const float nx = line[x * 4] / 255.0f * 2.0f - 1.0f;
            const float ny = line[x * 4 + 1] / 255.0f * 2.0f - 1.0f;
            const float nz = std::sqrt(qMax(0.0f, 1.0f - nx * nx - ny * ny));
            vectors[(y * width + x) * 3] = nx;
            vectors[(y * width + x) * 3 + 1] = ny;
            vectors[(y * width + x) * 3 + 2] = nz;
        }
    }
    for (int level = 1; level < mips.size(); ++level) {
        // Halve the float vector field with a plain average (mean-preserving).
        const int nextWidth = qMax(1, width / 2), nextHeight = qMax(1, height / 2);
        QVector<float> next(nextWidth * nextHeight * 3);
        for (int y = 0; y < nextHeight; ++y) {
            const int y0 = qMin(y * 2, height - 1), y1 = qMin(y * 2 + 1, height - 1);
            for (int x = 0; x < nextWidth; ++x) {
                const int x0 = qMin(x * 2, width - 1), x1 = qMin(x * 2 + 1, width - 1);
                for (int c = 0; c < 3; ++c)
                    next[(y * nextWidth + x) * 3 + c] = (vectors[(y0 * width + x0) * 3 + c] + vectors[(y0 * width + x1) * 3 + c]
                        + vectors[(y1 * width + x0) * 3 + c] + vectors[(y1 * width + x1) * 3 + c]) * .25f;
            }
        }
        vectors = next; width = nextWidth; height = nextHeight;
        QImage& mip = mips[level];
        for (int y = 0; y < mip.height(); ++y) {
            uchar* line = mip.scanLine(y);
            const int vy = qMin(y, height - 1);
            for (int x = 0; x < mip.width(); ++x) {
                const int vx = qMin(x, width - 1);
                const float* v = vectors.constData() + (vy * width + vx) * 3;
                const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                const float variance = qMax(0.0f, 1.0f - length);
                if (variance <= 0.0f) continue;
                const float rough = line[x * 4 + ch] / 255.0f;
                const float alpha = rough * rough;
                const float combined = std::sqrt(std::sqrt(qMin(1.0f, alpha * alpha + variance)));
                line[x * 4 + ch] = uchar(std::lround(qBound(0.0f, combined, 1.0f) * 255.0f));
            }
        }
    }
}

bool isBlockCompressed(DdsFormat format)
{
    return format != DdsFormat::Rgba8 && format != DdsFormat::Rgba8Srgb
        && format != DdsFormat::R8 && format != DdsFormat::Rgba8Dx10 && format != DdsFormat::Bgrx8;
}

// Plain Rgba8 keeps the legacy masked header; every other format names its
// DXGI format in a DX10 header (the legacy header cannot say sRGB or R8).
bool usesDx10Header(DdsFormat format)
{
    return format != DdsFormat::Rgba8;
}

int bytesPerPixel(DdsFormat format)
{
    return format == DdsFormat::R8 ? 1 : 4;
}

quint32 dxgiFormat(DdsFormat format)
{
    switch (format) {
    case DdsFormat::Bc1: return 71;       // DXGI_FORMAT_BC1_UNORM
    case DdsFormat::Bc4: return 80;       // DXGI_FORMAT_BC4_UNORM
    case DdsFormat::Bc5: return 83;       // DXGI_FORMAT_BC5_UNORM
    case DdsFormat::Bc7: return 98;       // DXGI_FORMAT_BC7_UNORM
    case DdsFormat::Bc7Srgb: return 99;   // DXGI_FORMAT_BC7_UNORM_SRGB
    case DdsFormat::Rgba8: return 28;     // DXGI_FORMAT_R8G8B8A8_UNORM
    case DdsFormat::Rgba8Srgb: return 29; // DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
    case DdsFormat::R8: return 61;        // DXGI_FORMAT_R8_UNORM
    case DdsFormat::Rgba8Dx10: return 28; // DXGI_FORMAT_R8G8B8A8_UNORM
    case DdsFormat::Bgrx8: return 88;     // DXGI_FORMAT_B8G8R8X8_UNORM
    }
    return 28;
}

int bytesPerBlock(DdsFormat format)
{
    switch (format) {
    case DdsFormat::Bc1:
    case DdsFormat::Bc4: return 8;
    default: return 16;
    }
}

void encodersInitialized()
{
    static std::once_flag flag;
    std::call_once(flag, [] {
        rgbcx::init();
        bc7enc_compress_block_init();
    });
}

QByteArray encodeMipLevel(const QImage& mip, DdsFormat format, const QString& encodingQuality = QStringLiteral("Normal"))
{
    const QImage source = mip.convertToFormat(QImage::Format_RGBA8888);
    if (format == DdsFormat::R8) {
        QByteArray data(source.width() * source.height(), Qt::Uninitialized);
        for (int y = 0; y < source.height(); ++y) {
            const uchar* line = source.constScanLine(y);
            char* out = data.data() + y * source.width();
            for (int x = 0; x < source.width(); ++x) out[x] = char(line[x * 4]);
        }
        return data;
    }
    if (format == DdsFormat::Bgrx8) {
        QByteArray data(source.width() * source.height() * 4, Qt::Uninitialized);
        for (int y = 0; y < source.height(); ++y) {
            const uchar* line = source.constScanLine(y);
            uchar* out = reinterpret_cast<uchar*>(data.data()) + y * source.width() * 4;
            for (int x = 0; x < source.width(); ++x) {
                out[x * 4] = line[x * 4 + 2];
                out[x * 4 + 1] = line[x * 4 + 1];
                out[x * 4 + 2] = line[x * 4];
                out[x * 4 + 3] = 255;
            }
        }
        return data;
    }
    if (!isBlockCompressed(format)) {
        QByteArray data;
        data.reserve(source.width() * source.height() * 4);
        for (int y = 0; y < source.height(); ++y)
            data.append(reinterpret_cast<const char*>(source.constScanLine(y)), source.width() * 4);
        return data;
    }

    bc7enc_compress_block_params bc7Params;
    bc7enc_compress_block_params_init(&bc7Params);
    if (format == DdsFormat::Bc7)
        bc7enc_compress_block_params_init_linear_weights(&bc7Params);
    if (encodingQuality == QLatin1String("Fast")) {
        bc7Params.m_uber_level = 0;
        bc7Params.m_max_partitions_mode = 16;
    } else if (encodingQuality == QLatin1String("High")) {
        bc7Params.m_uber_level = 4;
    } else {
        bc7Params.m_uber_level = 1;
    }

    const int blocksX = (source.width() + 3) / 4;
    const int blocksY = (source.height() + 3) / 4;
    const int blockStride = bytesPerBlock(format);
    QByteArray data(blocksX * blocksY * blockStride, Qt::Uninitialized);
    char* outBase = data.data();
    const int srcWidth = source.width();
    const int srcHeight = source.height();

    const auto encodeRows = [&](int yStart, int yEnd) {
        quint8 blockPixels[16 * 4];
        for (int by = yStart; by < yEnd; ++by) {
            for (int bx = 0; bx < blocksX; ++bx) {
                // Gather a 4x4 block, clamping at the edges.
                for (int py = 0; py < 4; ++py) {
                    const int y = qMin(by * 4 + py, srcHeight - 1);
                    const uchar* line = source.constScanLine(y);
                    for (int px = 0; px < 4; ++px) {
                        const int x = qMin(bx * 4 + px, srcWidth - 1);
                        std::memcpy(blockPixels + (py * 4 + px) * 4, line + x * 4, 4);
                    }
                }
                char* block = outBase + (by * blocksX + bx) * blockStride;
                switch (format) {
                case DdsFormat::Bc1:
                    rgbcx::encode_bc1(rgbcx::MAX_LEVEL, block, blockPixels, false, false);
                    break;
                case DdsFormat::Bc4:
                    rgbcx::encode_bc4(block, blockPixels, 4);
                    break;
                case DdsFormat::Bc5:
                    rgbcx::encode_bc5(block, blockPixels, 0, 1, 4);
                    break;
                case DdsFormat::Bc7:
                case DdsFormat::Bc7Srgb:
                    bc7enc_compress_block(block, blockPixels, &bc7Params);
                    break;
                default:
                    break;
                }
            }
        }
    };

    const int hwThreads = int(std::max(1u, std::thread::hardware_concurrency()));
    const int threadCount = (blocksX * blocksY >= 256) ? std::min(blocksY, hwThreads) : 1;
    if (threadCount <= 1) {
        encodeRows(0, blocksY);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(size_t(threadCount));
        for (int t = 0; t < threadCount; ++t) {
            const int yStart = (blocksY * t) / threadCount;
            const int yEnd = (blocksY * (t + 1)) / threadCount;
            workers.emplace_back([&, yStart, yEnd] { encodeRows(yStart, yEnd); });
        }
        for (std::thread& worker : workers) worker.join();
    }
    return data;
}

} // namespace

DdsFormat uncompressedTwin(DdsFormat format)
{
    switch (format) {
    case DdsFormat::Bc7Srgb: return DdsFormat::Rgba8Srgb;
    case DdsFormat::Bc7: return DdsFormat::Rgba8Dx10;
    case DdsFormat::Bc4: return DdsFormat::R8;
    default: return format;
    }
}

bool saveDds(const QImage& image, const QString& filePath, DdsFormat format,
    bool generateMips, QString* error, const QImage& toksvigNormal,
    bool normalMapMips)
{
    DdsWriteOptions opts;
    opts.generateMips = generateMips;
    opts.toksvigNormal = toksvigNormal;
    opts.normalMapMips = normalMapMips;
    return saveDds(image, filePath, format, opts, error);
}

bool saveDds(const QImage& image, const QString& filePath, DdsFormat format,
    const DdsWriteOptions& options, QString* error)
{
    if (image.isNull()) {
        if (error) *error = QStringLiteral("There is no composed image to export.");
        return false;
    }
    encodersInitialized();

    QVector<QImage> mips;
    const bool isSrgbFmt = (format == DdsFormat::Bc7Srgb || format == DdsFormat::Rgba8Srgb);
    mips.append(image.convertToFormat(QImage::Format_RGBA8888));
    if (options.generateMips) {
        if (isSrgbFmt) {
            auto srgbToLin8 = [](uchar v) -> uchar {
                const float s = float(v) / 255.0f;
                const float l = (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
                return uchar(std::clamp(int(std::lround(l * 255.0f)), 0, 255));
            };
            auto linToSrgb8 = [](uchar v) -> uchar {
                const float l = float(v) / 255.0f;
                const float s = (l <= 0.0031308f) ? (l * 12.92f) : (1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f);
                return uchar(std::clamp(int(std::lround(s * 255.0f)), 0, 255));
            };
            QImage linCur = mips.first().copy();
            for (int y = 0; y < linCur.height(); ++y) {
                uchar* row = linCur.scanLine(y);
                for (int x = 0; x < linCur.width(); ++x) {
                    row[x * 4 + 0] = srgbToLin8(row[x * 4 + 0]);
                    row[x * 4 + 1] = srgbToLin8(row[x * 4 + 1]);
                    row[x * 4 + 2] = srgbToLin8(row[x * 4 + 2]);
                }
            }
            while (linCur.width() > 1 || linCur.height() > 1) {
                linCur = downsampleFiltered(linCur, options);
                QImage srgbMip = linCur.copy();
                for (int y = 0; y < srgbMip.height(); ++y) {
                    uchar* row = srgbMip.scanLine(y);
                    for (int x = 0; x < srgbMip.width(); ++x) {
                        row[x * 4 + 0] = linToSrgb8(row[x * 4 + 0]);
                        row[x * 4 + 1] = linToSrgb8(row[x * 4 + 1]);
                        row[x * 4 + 2] = linToSrgb8(row[x * 4 + 2]);
                    }
                }
                mips.append(std::move(srgbMip));
            }
            applyToksvigToMips(mips, options.toksvigNormal, options.toksvigRoughnessChannel);
        } else {
            while (mips.last().width() > 1 || mips.last().height() > 1)
                mips.append(downsampleFiltered(mips.last(), options));
            applyToksvigToMips(mips, options.toksvigNormal, options.toksvigRoughnessChannel);
        }
    }

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);

    const quint32 width = quint32(image.width()), height = quint32(image.height());
    const bool compressed = isBlockCompressed(format);
    const bool dx10 = usesDx10Header(format);
    const quint32 pitchOrLinear = compressed
        ? quint32(((width + 3) / 4) * ((height + 3) / 4) * bytesPerBlock(format))
        : width * quint32(bytesPerPixel(format));
    // DDSD_CAPS|HEIGHT|WIDTH|PIXELFORMAT|MIPMAPCOUNT + pitch kind. Plain Rgba8
    // keeps the legacy masked pixel format for the broadest reader
    // compatibility; every other format (sRGB RGBA8, R8, block formats) needs
    // the DX10 extension header to name its DXGI format.
    quint32 flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | (compressed ? 0x80000 : 0x8);
    stream << quint32(0x20534444);                       // 'DDS '
    stream << quint32(124) << flags << height << width << pitchOrLinear;
    stream << quint32(0) << quint32(mips.size());        // depth, mipMapCount
    for (int i = 0; i < 11; ++i) stream << quint32(0);   // reserved
    if (dx10) {
        stream << quint32(32) << quint32(0x4);           // ddspf size, DDPF_FOURCC
        stream << quint32(0x30315844);                   // 'DX10'
        for (int i = 0; i < 5; ++i) stream << quint32(0);
    } else {
        stream << quint32(32) << quint32(0x40 | 0x1);    // DDPF_RGB|DDPF_ALPHAPIXELS
        stream << quint32(0) << quint32(32);             // no fourCC, 32bpp
        stream << quint32(0x000000FF) << quint32(0x0000FF00) << quint32(0x00FF0000) << quint32(0xFF000000);
    }
    stream << quint32(0x1000 | 0x400000 | 0x8);          // caps: TEXTURE|MIPMAP|COMPLEX
    stream << quint32(0) << quint32(0) << quint32(0) << quint32(0);
    if (dx10)
        stream << dxgiFormat(format) << quint32(3) << quint32(0) << quint32(1) << quint32(0); // DX10 block

    for (const QImage& mip : mips) {
        const QByteArray data = encodeMipLevel(mip, format, options.encodingQuality);
        if (file.write(data) != data.size()) {
            if (error) *error = file.errorString();
            return false;
        }
    }
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

} // namespace TextureWriter
