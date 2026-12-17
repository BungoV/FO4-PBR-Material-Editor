#include "textureimage.h"
#include "previewenvironmentsettings.h"
#include "texturearchive.h"
#include "detex.h"
#define TINYEXR_USE_MINIZ 0
#include "tinyexr.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFloat16>
#include <QHash>
#include <QImageReader>
#include <QMutex>
#include <QColorSpace>
#include <QSaveFile>
#include <QSettings>
#include <QSet>
#include <QStandardPaths>
#include <QVector3D>
#include <QVector4D>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <thread>
#include <vector>

namespace TextureImage {
namespace {

quint32 u32(const QByteArray& data, int offset)
{
    if (offset < 0 || offset + 4 > data.size()) return 0;
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(data.constData() + offset));
}

QColor color565(quint16 value)
{
    const int r = ((value >> 11) & 31) * 255 / 31;
    const int g = ((value >> 5) & 63) * 255 / 63;
    const int b = (value & 31) * 255 / 31;
    return QColor(r, g, b, 255);
}

void decodeColorBlock(const uchar* block, QColor colors[16], bool allowTransparent)
{
    const quint16 c0 = qFromLittleEndian<quint16>(block);
    const quint16 c1 = qFromLittleEndian<quint16>(block + 2);
    QColor palette[4]{color565(c0), color565(c1)};
    if (c0 > c1 || !allowTransparent) {
        palette[2] = QColor((2 * palette[0].red() + palette[1].red()) / 3,
                            (2 * palette[0].green() + palette[1].green()) / 3,
                            (2 * palette[0].blue() + palette[1].blue()) / 3, 255);
        palette[3] = QColor((palette[0].red() + 2 * palette[1].red()) / 3,
                            (palette[0].green() + 2 * palette[1].green()) / 3,
                            (palette[0].blue() + 2 * palette[1].blue()) / 3, 255);
    } else {
        palette[2] = QColor((palette[0].red() + palette[1].red()) / 2,
                            (palette[0].green() + palette[1].green()) / 2,
                            (palette[0].blue() + palette[1].blue()) / 2, 255);
        palette[3] = QColor(0, 0, 0, 0);
    }
    const quint32 indices = qFromLittleEndian<quint32>(block + 4);
    for (int i = 0; i < 16; ++i) colors[i] = palette[(indices >> (2 * i)) & 3u];
}

void decodeAlphaBlock(const uchar* block, uchar values[16])
{
    uchar palette[8]{block[0], block[1]};
    if (palette[0] > palette[1]) {
        for (int i = 1; i <= 6; ++i)
            palette[i + 1] = static_cast<uchar>(((7 - i) * palette[0] + i * palette[1]) / 7);
    } else {
        for (int i = 1; i <= 4; ++i)
            palette[i + 1] = static_cast<uchar>(((5 - i) * palette[0] + i * palette[1]) / 5);
        palette[6] = 0;
        palette[7] = 255;
    }
    quint64 bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<quint64>(block[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) values[i] = palette[(bits >> (3 * i)) & 7u];
}

// Signed (SNORM) BC4/BC5 channel block, decoded into unsigned 0-255 space
// ((v/127)*0.5+0.5). FO76 normal maps ship as BC5_SNORM — legacy fourCC
// "BC5S" or DX10 DXGI 84 — and reading them through the unsigned path folds
// negative components into garbage.
void decodeSignedChannelBlock(const uchar* block, uchar values[16])
{
    const auto toUnsigned = [](int signedValue) {
        const float normalized = qMax(signedValue, -127) / 127.0f;
        return static_cast<uchar>(qBound(0, static_cast<int>((normalized * 0.5f + 0.5f) * 255.0f + 0.5f), 255));
    };
    const int e0 = static_cast<qint8>(block[0]);
    const int e1 = static_cast<qint8>(block[1]);
    uchar palette[8]{toUnsigned(e0), toUnsigned(e1)};
    if (e0 > e1) {
        for (int i = 1; i <= 6; ++i)
            palette[i + 1] = toUnsigned(((7 - i) * e0 + i * e1) / 7);
    } else {
        for (int i = 1; i <= 4; ++i)
            palette[i + 1] = toUnsigned(((5 - i) * e0 + i * e1) / 5);
        palette[6] = 0;    // -1.0
        palette[7] = 255;  // +1.0
    }
    quint64 bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<quint64>(block[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) values[i] = palette[(bits >> (3 * i)) & 7u];
}

void writeBlock(QImage& image, int bx, int by, const QColor pixels[16])
{
    for (int y = 0; y < 4; ++y) {
        const int py = by * 4 + y;
        if (py >= image.height()) continue;
        for (int x = 0; x < 4; ++x) {
            const int px = bx * 4 + x;
            if (px < image.width()) image.setPixelColor(px, py, pixels[y * 4 + x]);
        }
    }
}

QImage decodeDds(const QByteArray& data, QString* error)
{
    if (data.size() < 128 || data.first(4) != QByteArrayLiteral("DDS ") || u32(data, 4) != 124) {
        if (error) *error = QStringLiteral("Invalid DDS header.");
        return {};
    }
    const int height = static_cast<int>(u32(data, 12));
    const int width = static_cast<int>(u32(data, 16));
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768) {
        if (error) *error = QStringLiteral("Invalid DDS dimensions.");
        return {};
    }

    QByteArray fourCc = data.mid(84, 4);
    quint32 dxgi = 0;
    int offset = 128;
    if (fourCc == QByteArrayLiteral("DX10")) {
        if (data.size() < 148) return {};
        dxgi = u32(data, 128);
        offset = 148;
        if (dxgi == 71 || dxgi == 72) fourCc = QByteArrayLiteral("DXT1");
        else if (dxgi == 74 || dxgi == 75) fourCc = QByteArrayLiteral("DXT3");
        else if (dxgi == 77 || dxgi == 78) fourCc = QByteArrayLiteral("DXT5");
        else if (dxgi == 80) fourCc = QByteArrayLiteral("ATI1");
        else if (dxgi == 81) fourCc = QByteArrayLiteral("BC4S");
        else if (dxgi == 83) fourCc = QByteArrayLiteral("ATI2");
        else if (dxgi == 84) fourCc = QByteArrayLiteral("BC5S");
        else if (dxgi == 98 || dxgi == 99) fourCc = QByteArrayLiteral("BC7 ");
    }

    const int blocksX = (width + 3) / 4;
    const int blocksY = (height + 3) / 4;
    int blockBytes = 0;
    if (fourCc == QByteArrayLiteral("DXT1") || fourCc == QByteArrayLiteral("ATI1") || fourCc == QByteArrayLiteral("BC4U") || fourCc == QByteArrayLiteral("BC4S")) blockBytes = 8;
    else if (fourCc == QByteArrayLiteral("DXT3") || fourCc == QByteArrayLiteral("DXT5") || fourCc == QByteArrayLiteral("ATI2") || fourCc == QByteArrayLiteral("BC5U") || fourCc == QByteArrayLiteral("BC5S") || fourCc == QByteArrayLiteral("BC7 ")) blockBytes = 16;

    if (blockBytes) {
        if (qint64(offset) + qint64(blocksX) * qint64(blocksY) * qint64(blockBytes) > qint64(data.size())) {
            if (error) *error = QStringLiteral("Truncated DDS image data.");
            return {};
        }
        QImage image(width, height, QImage::Format_RGBA8888);
        if (image.isNull()) {
            if (error) *error = QStringLiteral("Out of memory allocating DDS image.");
            return {};
        }
        image.fill(Qt::transparent);
        uchar* imgBits = image.bits();
        const qsizetype imgStride = image.bytesPerLine();
        const uchar* rawBase = reinterpret_cast<const uchar*>(data.constData() + offset);
        std::atomic<bool> failed{false};
        const auto decodeRows = [&](int yStart, int yEnd) {
            for (int by = yStart; by < yEnd && !failed.load(std::memory_order_relaxed); ++by) {
                for (int bx = 0; bx < blocksX; ++bx) {
                    const uchar* block = rawBase + (qint64(by) * blocksX + bx) * blockBytes;
                    QColor pixels[16];
                    if (fourCc == QByteArrayLiteral("DXT1")) {
                        decodeColorBlock(block, pixels, true);
                    } else if (fourCc == QByteArrayLiteral("DXT3")) {
                        decodeColorBlock(block + 8, pixels, false);
                        for (int i = 0; i < 16; ++i) {
                            const int nibble = (block[i / 2] >> ((i & 1) * 4)) & 15;
                            pixels[i].setAlpha(nibble * 17);
                        }
                    } else if (fourCc == QByteArrayLiteral("DXT5")) {
                        uchar alpha[16]; decodeAlphaBlock(block, alpha);
                        decodeColorBlock(block + 8, pixels, false);
                        for (int i = 0; i < 16; ++i) pixels[i].setAlpha(alpha[i]);
                    } else if (fourCc == QByteArrayLiteral("ATI1") || fourCc == QByteArrayLiteral("BC4U") || fourCc == QByteArrayLiteral("BC4S")) {
                        uchar red[16];
                        if (fourCc == QByteArrayLiteral("BC4S")) decodeSignedChannelBlock(block, red);
                        else decodeAlphaBlock(block, red);
                        for (int i = 0; i < 16; ++i) pixels[i] = QColor(red[i], red[i], red[i], 255);
                    } else if (fourCc == QByteArrayLiteral("ATI2") || fourCc == QByteArrayLiteral("BC5U") || fourCc == QByteArrayLiteral("BC5S")) {
                        uchar red[16], green[16];
                        if (fourCc == QByteArrayLiteral("BC5S")) {
                            decodeSignedChannelBlock(block, red);
                            decodeSignedChannelBlock(block + 8, green);
                        } else {
                            decodeAlphaBlock(block, red);
                            decodeAlphaBlock(block + 8, green);
                        }
                        for (int i = 0; i < 16; ++i) {
                            const double nx = red[i] / 127.5 - 1.0;
                            const double ny = green[i] / 127.5 - 1.0;
                            const int blue = qBound(0, static_cast<int>((std::sqrt(qMax(0.0, 1.0 - nx * nx - ny * ny)) * 0.5 + 0.5) * 255.0), 255);
                            pixels[i] = QColor(red[i], green[i], blue, 255);
                        }
                    } else {
                        uchar rgba[64]{};
                        if (!detexDecompressBlockBPTC(block, DETEX_MODE_MASK_ALL_MODES_BPTC, 0, rgba)) {
                            failed.store(true, std::memory_order_relaxed);
                            return;
                        }
                        for (int i = 0; i < 16; ++i)
                            pixels[i] = QColor(rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2], rgba[i * 4 + 3]);
                    }
                    for (int py = 0; py < 4; ++py) {
                        const int y = by * 4 + py;
                        if (y >= height) break;
                        uchar* row = imgBits + qsizetype(y) * imgStride;
                        for (int px = 0; px < 4; ++px) {
                            const int x = bx * 4 + px;
                            if (x >= width) break;
                            const QColor& c = pixels[py * 4 + px];
                            row[x * 4 + 0] = uchar(c.red());
                            row[x * 4 + 1] = uchar(c.green());
                            row[x * 4 + 2] = uchar(c.blue());
                            row[x * 4 + 3] = uchar(c.alpha());
                        }
                    }
                }
            }
        };
        const int hwThreads = int(std::max(1u, std::thread::hardware_concurrency()));
        const int threadCount = (blocksX * blocksY >= 1024) ? std::min(blocksY, hwThreads) : 1;
        if (threadCount <= 1) {
            decodeRows(0, blocksY);
        } else {
            std::vector<std::thread> workers;
            workers.reserve(size_t(threadCount));
            for (int t = 0; t < threadCount; ++t) {
                const int yStart = (blocksY * t) / threadCount;
                const int yEnd = (blocksY * (t + 1)) / threadCount;
                workers.emplace_back([&, yStart, yEnd] { decodeRows(yStart, yEnd); });
            }
            for (std::thread& worker : workers) worker.join();
        }
        if (failed.load(std::memory_order_relaxed)) {
            if (error) *error = QStringLiteral("Invalid BC7 texture block.");
            return {};
        }
        return image;
    }

    QImage image(width, height, QImage::Format_RGBA8888);
    if (image.isNull()) {
        if (error) *error = QStringLiteral("Out of memory allocating DDS image.");
        return {};
    }
    image.fill(Qt::transparent);

    // DX10 uncompressed: RGBA8 / BGRA8 / BGRX8 (UNORM and sRGB) and R8 (as grey).
    if (dxgi == 28 || dxgi == 29 || dxgi == 87 || dxgi == 88 || dxgi == 91 || dxgi == 61) {
        const int texelBytes = dxgi == 61 ? 1 : 4;
        if (offset + qint64(width) * height * texelBytes > data.size()) {
            if (error) *error = QStringLiteral("Truncated DDS image data.");
            return {};
        }
        const bool bgra = dxgi == 87 || dxgi == 88 || dxgi == 91;
        const bool noAlpha = dxgi == 88;
        for (int y = 0; y < height; ++y) {
            const uchar* source = reinterpret_cast<const uchar*>(data.constData()) + offset + qint64(y) * width * texelBytes;
            uchar* line = image.scanLine(y);
            for (int x = 0; x < width; ++x) {
                uchar* texel = line + x * 4;
                if (texelBytes == 1) {
                    texel[0] = texel[1] = texel[2] = source[x];
                    texel[3] = 255;
                } else {
                    const uchar* in = source + x * 4;
                    texel[0] = bgra ? in[2] : in[0];
                    texel[1] = in[1];
                    texel[2] = bgra ? in[0] : in[2];
                    texel[3] = noAlpha ? 255 : in[3];
                }
            }
        }
        return image;
    }

    const quint32 bits = u32(data, 88);
    const quint32 rMask = u32(data, 92), gMask = u32(data, 96), bMask = u32(data, 100), aMask = u32(data, 104);
    if (bits != 32 || qint64(offset) + qint64(width) * qint64(height) * 4 > data.size()) {
        if (error) *error = QStringLiteral("Unsupported DDS format.");
        return {};
    }
    const auto component = [](quint32 value, quint32 mask, int fallback) {
        if (!mask) return fallback;
        const int shift = qCountTrailingZeroBits(mask);
        const quint32 maximum = mask >> shift;
        return static_cast<int>(((value & mask) >> shift) * 255u / maximum);
    };
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const quint32 pixel = u32(data, offset + (qint64(y) * width + x) * 4);
        image.setPixelColor(x, y, QColor(component(pixel, rMask, 0), component(pixel, gMask, 0), component(pixel, bMask, 0), component(pixel, aMask, 255)));
    }
    return image;
}

} // namespace

QStringList searchRoots(const QString& textureRoot)
{
    QSettings settings;
    QStringList candidates = settings.value(QStringLiteral("TextureSources/modFolders")).toStringList();
    if (!textureRoot.trimmed().isEmpty()) candidates.prepend(textureRoot);
    for (const QString& ws : settings.value(QStringLiteral("Browser/workspaceFolders")).toStringList()) {
        if (!ws.trimmed().isEmpty()) candidates.append(ws);
    }
    const QString legacy = settings.value(QStringLiteral("textureRoot")).toString();
    if (!legacy.trimmed().isEmpty()) candidates.append(legacy);
    const QString game = settings.value(QStringLiteral("TextureSources/fallout4Textures")).toString();
    if (!game.trimmed().isEmpty()) candidates.append(game);
    QStringList roots;
    QSet<QString> seen;
    for (const QString& candidate : candidates) {
        const QString absolute = QDir::cleanPath(QFileInfo(candidate).absoluteFilePath());
        const QString key = absolute.toLower();
        if (!candidate.trimmed().isEmpty() && !seen.contains(key)) {
            roots.append(absolute);
            seen.insert(key);
        }
    }
    return roots;
}

QStringList archivePaths()
{
    QStringList result;
    QSet<QString> seen;
    const QSettings settings;
    for (const QString& archive : settings.value(QStringLiteral("TextureSources/archives")).toStringList()) {
        const QString absolute = QFileInfo(archive).absoluteFilePath();
        const QString key = absolute.toLower();
        if (QFileInfo::exists(absolute) && !seen.contains(key)) {
            result.append(absolute);
            seen.insert(key);
        }
    }
    if (result.isEmpty()) {
        QString gameData = settings.value(QStringLiteral("TextureSources/fallout4Textures")).toString().trimmed();
#ifdef Q_OS_WIN
        if (gameData.isEmpty()) {
            static QMutex regMutex;
            static bool checkedReg = false;
            static QString regDataDir;
            QMutexLocker lock(&regMutex);
            if (!checkedReg) {
                checkedReg = true;
                for (const QString& key : {
                         QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\Bethesda Softworks\\Fallout4"),
                         QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Bethesda Softworks\\Fallout4")}) {
                    const QString p = QSettings(key, QSettings::NativeFormat).value(QStringLiteral("Installed Path")).toString().trimmed();
                    if (!p.isEmpty()) {
                        const QString d = QDir::cleanPath(QDir(p).filePath(QStringLiteral("Data")));
                        if (QDir(d).exists()) { regDataDir = d; break; }
                    }
                }
            }
            gameData = regDataDir;
        }
#endif
        if (!gameData.isEmpty() && QDir(gameData).exists()) {
            QDir gd(gameData);
            if (gd.dirName().compare(QStringLiteral("Textures"), Qt::CaseInsensitive) == 0
                || gd.dirName().compare(QStringLiteral("Materials"), Qt::CaseInsensitive) == 0) {
                gd.cdUp();
            }
            for (const QFileInfo& fi : gd.entryInfoList({QStringLiteral("*Textures*.ba2")}, QDir::Files, QDir::Name)) {
                const QString absolute = QDir::cleanPath(fi.absoluteFilePath());
                const QString key = absolute.toLower();
                if (!seen.contains(key)) {
                    result.append(absolute);
                    seen.insert(key);
                }
            }
        }
    }
    return result;
}

namespace {

QString canonicalTexturePath(QString path)
{
    path = QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed()));
    if (path.startsWith(QStringLiteral("textures/"), Qt::CaseInsensitive)) path.remove(0, 9);
    return path;
}

// BA2 archives sitting in the texture root (a game Data folder) join the
// resolution chain automatically — `--texture-root <Data>` works against a
// vanilla install with nothing extracted. Cached per root, mtime-checked.
QStringList rootArchives(const QString& textureRoot)
{
    const QString root = QFileInfo(textureRoot.trimmed()).absoluteFilePath();
    if (root.isEmpty() || !QFileInfo(root).isDir()) return {};
    struct CacheEntry { QDateTime modified; QStringList archives; };
    static QMutex cacheMutex;
    static QHash<QString, CacheEntry> cache;
    const QDateTime modified = QFileInfo(root).lastModified();
    {
        QMutexLocker lock(&cacheMutex);
        const auto found = cache.constFind(root.toLower());
        if (found != cache.constEnd() && found->modified == modified) return found->archives;
    }
    QStringList archives;
    const QDir dir(root);
    for (const QFileInfo& info : dir.entryInfoList({QStringLiteral("*.ba2")}, QDir::Files, QDir::Name))
        archives.append(info.absoluteFilePath());
    {
        QMutexLocker lock(&cacheMutex);
        cache.insert(root.toLower(), {modified, archives});
    }
    return archives;
}

QStringList resolutionArchives(const QString& textureRoot)
{
    QStringList result = archivePaths();
    for (const QString& archive : rootArchives(textureRoot))
        if (!result.contains(archive, Qt::CaseInsensitive)) result.append(archive);
    return result;
}

QString loosePath(const QString& authoredPath, const QString& textureRoot)
{
    const QString native = canonicalTexturePath(authoredPath);
    if (native.isEmpty()) return {};
    const QFileInfo direct(QDir::fromNativeSeparators(authoredPath.trimmed()));
    if (direct.isAbsolute() && direct.exists()) return direct.absoluteFilePath();
    for (const QString& textureSource : searchRoots(textureRoot)) {
        const QDir root(textureSource);
        const QString candidate = root.filePath(native);
        if (QFileInfo::exists(candidate)) return QFileInfo(candidate).absoluteFilePath();
        const QString underTextures = root.filePath(QStringLiteral("Textures/") + native);
        if (QFileInfo::exists(underTextures)) return QFileInfo(underTextures).absoluteFilePath();
    }
    return {};
}

QByteArray textureBytes(const QString& authoredPath, const QString& textureRoot, QString* resolved, QString* error)
{
    const QString loose = loosePath(authoredPath, textureRoot);
    if (!loose.isEmpty()) {
        QFile file(loose);
        if (!file.open(QIODevice::ReadOnly)) {
            if (error) *error = file.errorString();
            return {};
        }
        if (resolved) *resolved = loose;
        return file.readAll();
    }
    const QString virtualPath = canonicalTexturePath(authoredPath);
    for (const QString& archive : resolutionArchives(textureRoot)) {
        if (!TextureArchive::contains(archive, virtualPath)) continue;
        QByteArray bytes = TextureArchive::extract(archive, virtualPath, error);
        if (!bytes.isEmpty() && resolved) *resolved = archive + QStringLiteral(" :: ") + virtualPath;
        return bytes;
    }
    if (error) *error = QStringLiteral("Texture could not be found in configured loose folders or BA2 archives.");
    return {};
}

QVector3D cubemapDirection(int face, float u, float v)
{
    switch (face) {
    case 0: return QVector3D(1, -v, -u).normalized();
    case 1: return QVector3D(-1, -v, u).normalized();
    case 2: return QVector3D(u, 1, v).normalized();
    case 3: return QVector3D(u, -1, -v).normalized();
    case 4: return QVector3D(u, -v, 1).normalized();
    default: return QVector3D(-u, -v, -1).normalized();
    }
}

QVector<QImage> decodeExrEnvironment(const QByteArray& data, QString* error)
{
    float* source = nullptr;
    int width = 0, height = 0;
    const char* exrError = nullptr;
    const int result = LoadEXRFromMemory(&source, &width, &height,
        reinterpret_cast<const unsigned char*>(data.constData()), size_t(data.size()), &exrError);
    if (result != TINYEXR_SUCCESS || !source) {
        if (error) *error = exrError ? QString::fromUtf8(exrError) : QStringLiteral("Invalid OpenEXR image.");
        if (exrError) FreeEXRErrorMessage(exrError);
        std::free(source);
        return {};
    }
    if (exrError) FreeEXRErrorMessage(exrError);
    if (width < 2 || height < 2 || width < int(height * 1.8f) || width > int(height * 2.2f)) {
        if (error) *error = QStringLiteral("EXR preview environments must use a 2:1 latitude-longitude layout.");
        std::free(source);
        return {};
    }

    const auto sample = [source, width, height](float u, float v) {
        u -= std::floor(u);
        v = std::clamp(v, 0.0f, 1.0f);
        const float px = u * float(width) - .5f, py = v * float(height) - .5f;
        const int x0 = int(std::floor(px)), y0 = std::clamp(int(std::floor(py)), 0, height - 1);
        const int x1 = x0 + 1, y1 = std::min(y0 + 1, height - 1);
        const float tx = px - std::floor(px), ty = py - std::floor(py);
        const auto texel = [source, width, height](int x, int y) {
            x = (x % width + width) % width; y = std::clamp(y, 0, height - 1);
            const float* value = source + (y * width + x) * 4;
            return QVector4D(value[0], value[1], value[2], value[3]);
        };
        const QVector4D top=texel(x0,y0)*(1.0f-tx)+texel(x1,y0)*tx;
        const QVector4D bottom=texel(x0,y1)*(1.0f-tx)+texel(x1,y1)*tx;
        return top*(1.0f-ty)+bottom*ty;
    };

    const int faceSize = std::clamp(height, 16, 1024);
    QVector<QImage> faces(6);
    constexpr float pi = 3.14159265358979323846f;
    // Resample all 6 cubemap faces in parallel: each face reads only from
    // immutable `source` and writes into its own QImage.
    std::array<std::thread, 6> workers;
    for (int face = 0; face < 6; ++face) {
        workers[size_t(face)] = std::thread([face, faceSize, &faces, &sample]() {
            QImage image(faceSize, faceSize, QImage::Format_RGBA32FPx4);
            for (int y = 0; y < faceSize; ++y) {
                float* row = reinterpret_cast<float*>(image.scanLine(y));
                for (int x = 0; x < faceSize; ++x) {
                    const QVector3D cubeDirection = cubemapDirection(face,
                        2.0f * (float(x) + .5f) / float(faceSize) - 1.0f,
                        2.0f * (float(y) + .5f) / float(faceSize) - 1.0f);
                    // Preview shaders remap Y-up world directions to the Fallout/DDS
                    // cubemap convention as (x, z, -y). Bake the inverse transform
                    // into equirectangular environments so EXRs remain world-Y-up.
                    const QVector3D environmentDirection(cubeDirection.x(), -cubeDirection.z(), cubeDirection.y());
                    const float longitude = std::atan2(environmentDirection.z(), environmentDirection.x());
                    const float latitude = std::asin(std::clamp(environmentDirection.y(), -1.0f, 1.0f));
                    const QVector4D value = sample(longitude / (2.0f * pi) + .5f, .5f - latitude / pi);
                    auto sanitizeHdr = [](float v) {
                        return std::isfinite(v) ? std::clamp(v, 0.0f, 10000.0f) : 0.0f;
                    };
                    row[x * 4] = sanitizeHdr(value.x());
                    row[x * 4 + 1] = sanitizeHdr(value.y());
                    row[x * 4 + 2] = sanitizeHdr(value.z());
                    row[x * 4 + 3] = std::isfinite(value.w()) ? std::clamp(value.w(), 0.0f, 1.0f) : 1.0f;
                }
            }
            faces[face] = std::move(image);
        });
    }
    for (std::thread& worker : workers) worker.join();
    std::free(source);
    return faces;
}

struct ExrCubemapCacheHeader {
    char magic[4];
    quint32 version;
    quint32 faceSize;
    quint32 reserved;
};

QString exrCubemapCacheFile(const QFileInfo& info)
{
    const QString cacheRoot = PreviewEnvironmentSettings::portableCacheDir();
    if (cacheRoot.isEmpty()) return {};
    const QString keyInput = info.canonicalFilePath() + QLatin1Char('|')
        + QString::number(info.size()) + QLatin1Char('|')
        + QString::number(info.lastModified().toMSecsSinceEpoch());
    const QByteArray hash = QCryptographicHash::hash(keyInput.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QDir(cacheRoot).filePath(QStringLiteral("env_cubemaps/") + QString::fromLatin1(hash.left(24)) + QStringLiteral(".ecub"));
}

QVector<QImage> loadCachedExrCubemap(const QString& cachePath)
{
    if (cachePath.isEmpty()) return {};
    QFile file(cachePath);
    if (!file.open(QIODevice::ReadOnly)) return {};
    ExrCubemapCacheHeader header{};
    if (file.read(reinterpret_cast<char*>(&header), sizeof(header)) != sizeof(header)) return {};
    if (std::memcmp(header.magic, "ECUB", 4) != 0 || header.version != 2
        || header.faceSize < 16 || header.faceSize > 1024) return {};
    const int faceSize = int(header.faceSize);
    const qint64 faceFloats = qint64(faceSize) * qint64(faceSize) * 4;
    const qint64 faceBytes = faceFloats * qint64(sizeof(qfloat16));
    if (file.size() != qint64(sizeof(header)) + faceBytes * 6) return {};
    const QByteArray raw = file.readAll();
    if (raw.size() != faceBytes * 6) return {};
    QVector<QImage> faces(6);
    std::array<std::thread, 6> workers;
    for (int face = 0; face < 6; ++face) {
        workers[size_t(face)] = std::thread([face, faceSize, faceFloats, &raw, &faces]() {
            QImage image(faceSize, faceSize, QImage::Format_RGBA32FPx4);
            const auto* src = reinterpret_cast<const qfloat16*>(raw.constData() + qint64(face) * faceFloats * qint64(sizeof(qfloat16)));
            for (int y = 0; y < faceSize; ++y) {
                float* dst = reinterpret_cast<float*>(image.scanLine(y));
                qFloatFromFloat16(dst, src + qint64(y) * faceSize * 4, faceSize * 4);
            }
            faces[face] = std::move(image);
        });
    }
    for (std::thread& worker : workers) worker.join();
    return faces;
}

void saveCachedExrCubemap(const QString& cachePath, const QVector<QImage>& faces)
{
    if (cachePath.isEmpty() || faces.size() != 6) return;
    const int faceSize = faces.front().width();
    if (faceSize < 16 || faceSize > 1024) return;
    QDir().mkpath(QFileInfo(cachePath).absolutePath());
    const qint64 faceFloats = qint64(faceSize) * qint64(faceSize) * 4;
    QByteArray raw(int(faceFloats * 6 * qint64(sizeof(qfloat16))), Qt::Uninitialized);
    std::array<std::thread, 6> workers;
    for (int face = 0; face < 6; ++face) {
        workers[size_t(face)] = std::thread([face, faceSize, faceFloats, &faces, &raw]() {
            auto* dst = reinterpret_cast<qfloat16*>(raw.data() + qint64(face) * faceFloats * qint64(sizeof(qfloat16)));
            const QImage& image = faces[face];
            for (int y = 0; y < faceSize; ++y) {
                const float* src = reinterpret_cast<const float*>(image.constScanLine(y));
                qFloatToFloat16(dst + qint64(y) * faceSize * 4, src, faceSize * 4);
            }
        });
    }
    for (std::thread& worker : workers) worker.join();
    QSaveFile out(cachePath);
    if (!out.open(QIODevice::WriteOnly)) return;
    ExrCubemapCacheHeader header{{'E', 'C', 'U', 'B'}, 2u, quint32(faceSize), 0u};
    if (out.write(reinterpret_cast<const char*>(&header), sizeof(header)) != sizeof(header)) return;
    if (out.write(raw) != raw.size()) return;
    out.commit();
}

} // namespace

QString resolvePath(const QString& authoredPath, const QString& textureRoot)
{
    const QString loose = loosePath(authoredPath, textureRoot);
    if (!loose.isEmpty()) return loose;
    const QString virtualPath = canonicalTexturePath(authoredPath);
    for (const QString& archive : resolutionArchives(textureRoot))
        if (TextureArchive::contains(archive, virtualPath)) return archive + QStringLiteral(" :: ") + virtualPath;
    return {};
}

QString authoredPathForFile(const QString& absolutePath, const QString& textureRoot)
{
    const QString absolute = QFileInfo(absolutePath).absoluteFilePath();
    QString best;
    for (const QString& source : searchRoots(textureRoot)) {
        const QStringList roots{source, QDir(source).filePath(QStringLiteral("Textures"))};
        for (const QString& rootPath : roots) {
            const QString relative = QDir::cleanPath(QDir(rootPath).relativeFilePath(absolute));
            if (relative != QStringLiteral("..") && !relative.startsWith(QStringLiteral("../"))
                && (best.isEmpty() || relative.size() < best.size())) best = relative;
        }
    }
    if (best.isEmpty()) {
        const QString normalized = QDir::fromNativeSeparators(absolute);
        const int marker = normalized.lastIndexOf(QStringLiteral("/Textures/"), -1, Qt::CaseInsensitive);
        if (marker >= 0) best = normalized.mid(marker + 10);
    }
    return QDir::toNativeSeparators(best.isEmpty() ? absolute : canonicalTexturePath(best));
}

QVector<Resource> enumerate(const QString& textureRoot, QStringList* errors)
{
    QVector<Resource> result;
    QSet<QString> claimed;
    const QStringList filters{QStringLiteral("*.dds"), QStringLiteral("*.tga"), QStringLiteral("*.png"),
        QStringLiteral("*.tif"), QStringLiteral("*.tiff"), QStringLiteral("*.exr"), QStringLiteral("*.psd"),
        QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.webp"), QStringLiteral("*.bmp")};
    for (const QString& source : searchRoots(textureRoot)) {
        QString scanRoot = source;
        if (QFileInfo(QDir(source).filePath(QStringLiteral("Textures"))).isDir()) scanRoot = QDir(source).filePath(QStringLiteral("Textures"));
        if (!QFileInfo(scanRoot).isDir()) continue;
        QDirIterator it(scanRoot, filters, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString absolute = it.next();
            const QString path = canonicalTexturePath(QDir(scanRoot).relativeFilePath(absolute));
            const QString key = path.toLower();
            if (claimed.contains(key)) continue;
            claimed.insert(key);
            result.append({QDir::toNativeSeparators(path), QFileInfo(source).fileName(), absolute, false});
        }
    }
    for (const QString& archive : archivePaths()) {
        QString error;
        const QStringList paths = TextureArchive::texturePaths(archive, &error);
        if (!error.isEmpty() && errors) errors->append(QStringLiteral("%1: %2").arg(QFileInfo(archive).fileName(), error));
        for (const QString& path : paths) {
            const QString key = canonicalTexturePath(path).toLower();
            if (claimed.contains(key)) continue;
            claimed.insert(key);
            result.append({QDir::toNativeSeparators(canonicalTexturePath(path)), QFileInfo(archive).fileName(), {}, true});
        }
    }
    std::sort(result.begin(), result.end(), [](const Resource& a, const Resource& b) {
        return a.path.compare(b.path, Qt::CaseInsensitive) < 0;
    });
    return result;
}

static quint16 be16(const QByteArray& d, qsizetype off)
{
    return (quint16(uchar(d[off])) << 8) | quint16(uchar(d[off + 1]));
}

static quint32 be32(const QByteArray& d, qsizetype off)
{
    return (quint32(uchar(d[off])) << 24) | (quint32(uchar(d[off + 1])) << 16)
         | (quint32(uchar(d[off + 2])) << 8) | quint32(uchar(d[off + 3]));
}

static quint64 be64(const QByteArray& d, qsizetype off)
{
    return (quint64(be32(d, off)) << 32) | quint64(be32(d, off + 4));
}

static QImage decodeExr2d(const QByteArray& data, QString* error)
{
    float* source = nullptr;
    int width = 0, height = 0;
    const char* exrErr = nullptr;
    const int rc = LoadEXRFromMemory(&source, &width, &height,
        reinterpret_cast<const unsigned char*>(data.constData()), size_t(data.size()), &exrErr);
    if (rc != TINYEXR_SUCCESS || !source || width <= 0 || height <= 0) {
        if (error) *error = exrErr ? QString::fromUtf8(exrErr) : QStringLiteral("Invalid OpenEXR image.");
        if (exrErr) FreeEXRErrorMessage(exrErr);
        std::free(source);
        return {};
    }
    if (exrErr) FreeEXRErrorMessage(exrErr);
    QImage out(width, height, QImage::Format_RGBA8888);
    for (int y = 0; y < height; ++y) {
        uchar* dst = out.scanLine(y);
        const float* src = source + qsizetype(y) * width * 4;
        for (int x = 0; x < width; ++x) {
            for (int c = 0; c < 4; ++c) {
                const float v = std::clamp(src[x * 4 + c], 0.0f, 1.0f);
                dst[x * 4 + c] = uchar(v * 255.0f + 0.5f);
            }
        }
    }
    std::free(source);
    return out;
}

static QImage decodePsd(const QByteArray& data, QString* error)
{
    if (data.size() < 26 || data.first(4) != QByteArrayLiteral("8BPS")) {
        if (error) *error = QStringLiteral("Invalid PSD signature.");
        return {};
    }
    const quint16 version = be16(data, 4);
    if (version != 1 && version != 2) {
        if (error) *error = QStringLiteral("Unsupported PSD version.");
        return {};
    }
    const quint16 channels = be16(data, 12);
    const quint32 height = be32(data, 14);
    const quint32 width = be32(data, 18);
    const quint16 depth = be16(data, 22);
    const quint16 colorMode = be16(data, 24); // 1=Grayscale, 3=RGB
    if (width == 0 || height == 0 || width > 16384 || height > 16384 || channels == 0) {
        if (error) *error = QStringLiteral("Unsupported PSD dimensions.");
        return {};
    }
    if (depth != 8 && depth != 16) {
        if (error) *error = QStringLiteral("Only 8-bit and 16-bit PSD files are supported.");
        return {};
    }
    if (colorMode != 1 && colorMode != 3) {
        if (error) *error = QStringLiteral("Only RGB and Grayscale PSD files are supported.");
        return {};
    }

    qsizetype pos = 26;
    // Skip Color Mode Data + Image Resources + Layer & Mask Info
    for (int sec = 0; sec < 3; ++sec) {
        const bool isBig = (version == 2 && sec == 2);
        if (pos + (isBig ? 8 : 4) > data.size()) {
            if (error) *error = QStringLiteral("Truncated PSD header.");
            return {};
        }
        const quint64 rawLen = isBig ? be64(data, pos) : quint64(be32(data, pos));
        const qsizetype hdrLen = isBig ? 8 : 4;
        if (rawLen > quint64(data.size() - pos - hdrLen)) {
            if (error) *error = QStringLiteral("Truncated PSD section.");
            return {};
        }
        pos += hdrLen + qsizetype(rawLen);
    }
    if (pos + 2 > data.size()) {
        if (error) *error = QStringLiteral("PSD has no merged composite image (save with Maximize Compatibility).");
        return {};
    }
    const quint16 compression = be16(data, pos);
    pos += 2;
    if (compression != 0 && compression != 1) {
        if (error) *error = QStringLiteral("Unsupported PSD compression (%1).").arg(compression);
        return {};
    }

    const int bytesPerSample = depth / 8;
    const qsizetype rowBytes = qsizetype(width) * bytesPerSample;
    const int wantedCh = (colorMode == 3) ? std::min<int>(channels, 4) : std::min<int>(channels, 2);
    QVector<QByteArray> planes(wantedCh);

    if (compression == 0) {
        const qsizetype planeBytes = rowBytes * qsizetype(height);
        if (pos + planeBytes * wantedCh > data.size()) {
            if (error) *error = QStringLiteral("Truncated raw PSD pixel data.");
            return {};
        }
        for (int c = 0; c < wantedCh; ++c) {
            planes[c] = data.mid(pos + planeBytes * c, planeBytes);
        }
    } else {
        // PackBits RLE: row byte-count table first (2 bytes/row for PSD, 4 bytes/row for PSB)
        const qsizetype totalRows = qsizetype(channels) * qsizetype(height);
        const qsizetype entryBytes = (version == 2) ? 4 : 2;
        if (pos + totalRows * entryBytes > data.size()) {
            if (error) *error = QStringLiteral("Truncated PSD RLE table.");
            return {};
        }
        QVector<qsizetype> rowLens(totalRows);
        for (qsizetype i = 0; i < totalRows; ++i) {
            rowLens[i] = (version == 2) ? qsizetype(be32(data, pos + i * 4)) : qsizetype(be16(data, pos + i * 2));
        }
        pos += totalRows * entryBytes;

        for (int c = 0; c < wantedCh; ++c) {
            QByteArray plane(rowBytes * qsizetype(height), Qt::Uninitialized);
            for (quint32 y = 0; y < height; ++y) {
                const qsizetype packedLen = rowLens[qsizetype(c) * height + y];
                if (pos + packedLen > data.size()) {
                    if (error) *error = QStringLiteral("Truncated PSD RLE scanline.");
                    return {};
                }
                const uchar* src = reinterpret_cast<const uchar*>(data.constData() + pos);
                const uchar* srcEnd = src + packedLen;
                uchar* dst = reinterpret_cast<uchar*>(plane.data() + qsizetype(y) * rowBytes);
                uchar* dstEnd = dst + rowBytes;
                while (src < srcEnd && dst < dstEnd) {
                    const signed char n = static_cast<signed char>(*src++);
                    if (n >= 0) {
                        const int count = int(n) + 1;
                        const int take = std::min<int>(count, int(std::min<ptrdiff_t>(srcEnd - src, dstEnd - dst)));
                        std::memcpy(dst, src, size_t(take));
                        src += take;
                        dst += take;
                    } else if (n != -128) {
                        if (src >= srcEnd) break;
                        const uchar val = *src++;
                        const int count = int(-n) + 1;
                        const int take = std::min<int>(count, int(dstEnd - dst));
                        std::memset(dst, val, size_t(take));
                        dst += take;
                    }
                }
                pos += packedLen;
            }
            planes[c] = std::move(plane);
        }
    }

    QImage out(int(width), int(height), QImage::Format_RGBA8888);
    const auto sample8 = [&](int planeIdx, qsizetype pixelIdx) -> uchar {
        const uchar* p = reinterpret_cast<const uchar*>(planes[planeIdx].constData());
        return p[pixelIdx * bytesPerSample]; // MSB for 16-bit big-endian, direct byte for 8-bit
    };
    for (quint32 y = 0; y < height; ++y) {
        uchar* dst = out.scanLine(int(y));
        const qsizetype rowOff = qsizetype(y) * width;
        for (quint32 x = 0; x < width; ++x) {
            const qsizetype px = rowOff + x;
            if (colorMode == 3) {
                dst[x * 4 + 0] = sample8(0, px);
                dst[x * 4 + 1] = (wantedCh > 1) ? sample8(1, px) : dst[x * 4 + 0];
                dst[x * 4 + 2] = (wantedCh > 2) ? sample8(2, px) : dst[x * 4 + 0];
                dst[x * 4 + 3] = (wantedCh > 3) ? sample8(3, px) : 255;
            } else {
                const uchar g = sample8(0, px);
                dst[x * 4 + 0] = g;
                dst[x * 4 + 1] = g;
                dst[x * 4 + 2] = g;
                dst[x * 4 + 3] = (wantedCh > 1) ? sample8(1, px) : 255;
            }
        }
    }
    return out;
}

QImage decodeTga(const QByteArray& data, QString* error)
{
    if (data.size() < 18) {
        if (error) *error = QStringLiteral("TGA file is truncated.");
        return {};
    }
    const uchar* p = reinterpret_cast<const uchar*>(data.constData());
    const int idLen = p[0];
    const int colorMapType = p[1];
    const int imageType = p[2];
    const int colorMapLen = int(p[5]) | (int(p[6]) << 8);
    const int colorMapBits = p[7];
    const int width = int(p[12]) | (int(p[13]) << 8);
    const int height = int(p[14]) | (int(p[15]) << 8);
    const int bpp = p[16];
    const int desc = p[17];
    const bool topOrigin = (desc & 0x20) != 0;
    const bool rightOrigin = (desc & 0x10) != 0;

    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        if (error) *error = QStringLiteral("Invalid TGA dimensions.");
        return {};
    }
    const bool rle = (imageType == 10 || imageType == 11);
    const bool gray = (imageType == 3 || imageType == 11);
    const bool trueColor = (imageType == 2 || imageType == 10);
    if ((!gray && !trueColor) || colorMapType != 0) {
        if (error) *error = QStringLiteral("Unsupported TGA image type %1.").arg(imageType);
        return {};
    }
    const int bytesPerPx = (bpp + 7) / 8;
    if ((gray && bytesPerPx != 1 && bytesPerPx != 2) || (trueColor && bytesPerPx != 3 && bytesPerPx != 4)) {
        if (error) *error = QStringLiteral("Unsupported TGA bit depth %1.").arg(bpp);
        return {};
    }

    qsizetype pos = 18 + idLen + (colorMapType ? qsizetype(colorMapLen) * ((colorMapBits + 7) / 8) : 0);
    if (pos >= data.size()) {
        if (error) *error = QStringLiteral("TGA header exceeds file size.");
        return {};
    }

    QImage out(width, height, QImage::Format_RGBA8888);
    const qsizetype totalPx = qsizetype(width) * qsizetype(height);
    auto writePx = [&](qsizetype idx, const uchar* src) {
        const int y0 = int(idx / width);
        const int x0 = int(idx % width);
        const int y = topOrigin ? y0 : (height - 1 - y0);
        const int x = rightOrigin ? (width - 1 - x0) : x0;
        uchar* dst = out.scanLine(y) + x * 4;
        if (gray) {
            dst[0] = src[0];
            dst[1] = src[0];
            dst[2] = src[0];
            dst[3] = (bytesPerPx == 2) ? src[1] : 255;
        } else {
            dst[0] = src[2]; // R (TGA is BGR/BGRA)
            dst[1] = src[1]; // G
            dst[2] = src[0]; // B
            dst[3] = (bytesPerPx == 4) ? src[3] : 255;
        }
    };

    if (!rle) {
        if (pos + totalPx * bytesPerPx > data.size()) {
            if (error) *error = QStringLiteral("TGA pixel data is truncated.");
            return {};
        }
        for (qsizetype i = 0; i < totalPx; ++i)
            writePx(i, p + pos + i * bytesPerPx);
    } else {
        qsizetype i = 0;
        while (i < totalPx && pos < data.size()) {
            const uchar hdr = p[pos++];
            const int count = (hdr & 0x7F) + 1;
            if (hdr & 0x80) {
                if (pos + bytesPerPx > data.size()) break;
                const uchar* px = p + pos;
                pos += bytesPerPx;
                for (int k = 0; k < count && i < totalPx; ++k, ++i)
                    writePx(i, px);
            } else {
                for (int k = 0; k < count && i < totalPx && pos + bytesPerPx <= data.size(); ++k, ++i) {
                    writePx(i, p + pos);
                    pos += bytesPerPx;
                }
            }
        }
    }
    return out;
}

QImage load(const QString& authoredPath, const QString& textureRoot, QString* error)
{
    if (error) error->clear();
    QString resolved;
    const QByteArray data = textureBytes(authoredPath, textureRoot, &resolved, error);
    if (data.isEmpty()) return {};
    if (authoredPath.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive)) return decodeDds(data, error);
    if (authoredPath.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)) return decodeExr2d(data, error);
    if (authoredPath.endsWith(QStringLiteral(".psd"), Qt::CaseInsensitive)
        || authoredPath.endsWith(QStringLiteral(".psb"), Qt::CaseInsensitive))
        return decodePsd(data, error);
    if (authoredPath.endsWith(QStringLiteral(".tga"), Qt::CaseInsensitive)) return decodeTga(data, error);
    QImage image = QImage::fromData(data);
    if (image.isNull() && error) *error = QStringLiteral("Unsupported or invalid texture image.");
    return image;
}

QImage loadPreviewMip(const QString& authoredPath, const QString& textureRoot, int maxExtent)
{
    if (maxExtent <= 0 || !authoredPath.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive))
        return {};
    const QString resolved = loosePath(authoredPath, textureRoot);
    if (resolved.isEmpty()) return {};
    QFile file(resolved);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QByteArray hdr = file.read(148);
    if (hdr.size() < 128 || hdr.first(4) != QByteArrayLiteral("DDS ") || u32(hdr, 4) != 124)
        return {};
    const int height = int(u32(hdr, 12));
    const int width = int(u32(hdr, 16));
    const int mipLevels = qMax(1, int(u32(hdr, 28)));
    if (width <= 0 || height <= 0 || qMax(width, height) <= maxExtent || mipLevels <= 1)
        return {};

    QByteArray fourCc = hdr.mid(84, 4);
    quint32 dxgi = 0;
    int headerBytes = 128;
    if (fourCc == QByteArrayLiteral("DX10")) {
        if (hdr.size() < 148) return {};
        dxgi = u32(hdr, 128);
        headerBytes = 148;
        if (dxgi == 71 || dxgi == 72) fourCc = QByteArrayLiteral("DXT1");
        else if (dxgi == 74 || dxgi == 75) fourCc = QByteArrayLiteral("DXT3");
        else if (dxgi == 77 || dxgi == 78) fourCc = QByteArrayLiteral("DXT5");
        else if (dxgi == 80) fourCc = QByteArrayLiteral("ATI1");
        else if (dxgi == 81) fourCc = QByteArrayLiteral("BC4S");
        else if (dxgi == 83) fourCc = QByteArrayLiteral("ATI2");
        else if (dxgi == 84) fourCc = QByteArrayLiteral("BC5S");
        else if (dxgi == 98 || dxgi == 99) fourCc = QByteArrayLiteral("BC7 ");
    }

    int blockBytes = 0;
    if (fourCc == QByteArrayLiteral("DXT1") || fourCc == QByteArrayLiteral("ATI1")
        || fourCc == QByteArrayLiteral("BC4U") || fourCc == QByteArrayLiteral("BC4S"))
        blockBytes = 8;
    else if (fourCc == QByteArrayLiteral("DXT3") || fourCc == QByteArrayLiteral("DXT5")
        || fourCc == QByteArrayLiteral("ATI2") || fourCc == QByteArrayLiteral("BC5U")
        || fourCc == QByteArrayLiteral("BC5S") || fourCc == QByteArrayLiteral("BC7 "))
        blockBytes = 16;

    int texelBytes = 0;
    if (blockBytes == 0) {
        if (dxgi == 28 || dxgi == 29 || dxgi == 87 || dxgi == 88 || dxgi == 91) texelBytes = 4;
        else if (dxgi == 61) texelBytes = 1;
        else return {};
    }

    const auto levelSize = [blockBytes, texelBytes](int w, int h) -> qint64 {
        return blockBytes
            ? qint64(qMax(1, (w + 3) / 4)) * qMax(1, (h + 3) / 4) * blockBytes
            : qint64(w) * h * texelBytes;
    };

    int targetMip = 0;
    int mipW = width;
    int mipH = height;
    qint64 mipOffset = 0;
    while (targetMip + 1 < mipLevels && qMax(mipW, mipH) > maxExtent) {
        mipOffset += levelSize(mipW, mipH);
        mipW = qMax(1, mipW >> 1);
        mipH = qMax(1, mipH >> 1);
        ++targetMip;
    }
    if (targetMip == 0) return {};

    const qint64 mipBytes = levelSize(mipW, mipH);
    if (headerBytes + mipOffset + mipBytes > file.size()) return {};
    if (!file.seek(headerBytes + mipOffset)) return {};
    const QByteArray payload = file.read(mipBytes);
    if (payload.size() != mipBytes) return {};

    QByteArray synth = hdr.left(headerBytes);
    auto writeU32 = [&synth](int off, quint32 v) {
        qToLittleEndian<quint32>(v, reinterpret_cast<uchar*>(synth.data() + off));
    };
    writeU32(12, quint32(mipH));
    writeU32(16, quint32(mipW));
    writeU32(28, 1u);
    synth.append(payload);
    return decodeDds(synth, nullptr);
}

QImage loadArraySlice(const QString& authoredPath, int slice, const QString& textureRoot, int* sliceCount, QString* error)
{
    if (sliceCount) *sliceCount = 1;
    if (error) error->clear();
    if (!authoredPath.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive)) return load(authoredPath, textureRoot, error);
    QString resolved;
    const QByteArray data = textureBytes(authoredPath, textureRoot, &resolved, error);
    if (data.isEmpty()) return {};
    if (data.size() < 148 || data.first(4) != QByteArrayLiteral("DDS ") || data.mid(84, 4) != QByteArrayLiteral("DX10"))
        return decodeDds(data, error);

    const int arraySize = qMax(1, int(u32(data, 140)));
    if (sliceCount) *sliceCount = arraySize;
    if (arraySize == 1) return decodeDds(data, error);
    const int width = int(u32(data, 16)), height = int(u32(data, 12)), mipLevels = std::clamp(int(u32(data, 28)), 1, 16);
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768) {
        if (error) *error = QStringLiteral("Invalid DDS array dimensions.");
        return {};
    }
    QByteArray fourCc;
    const quint32 dxgi = u32(data, 128);
    if (dxgi == 71 || dxgi == 72) fourCc = QByteArrayLiteral("DXT1");
    else if (dxgi == 74 || dxgi == 75) fourCc = QByteArrayLiteral("DXT3");
    else if (dxgi == 77 || dxgi == 78) fourCc = QByteArrayLiteral("DXT5");
    else if (dxgi == 80 || dxgi == 81) fourCc = QByteArrayLiteral("ATI1");
    else if (dxgi == 83 || dxgi == 84) fourCc = QByteArrayLiteral("ATI2");
    else if (dxgi == 98 || dxgi == 99) fourCc = QByteArrayLiteral("BC7 ");
    int blockBytes = 0;
    if (fourCc == QByteArrayLiteral("DXT1") || fourCc == QByteArrayLiteral("ATI1")) blockBytes = 8;
    else if (!fourCc.isEmpty()) blockBytes = 16;
    const int texelBytes = dxgi == 61 ? 1 : 4;
    const auto levelBytes = [blockBytes, texelBytes](int w, int h) -> qint64 {
        return blockBytes
            ? qint64(qMax(1, (w + 3) / 4)) * qint64(qMax(1, (h + 3) / 4)) * blockBytes
            : qint64(w) * qint64(h) * texelBytes;
    };
    const qint64 baseBytes = levelBytes(width, height);
    qint64 sliceStride = 0;
    for (int level = 0; level < mipLevels; ++level)
        sliceStride += levelBytes(qMax(1, width >> level), qMax(1, height >> level));
    const int selected = std::clamp(slice, 0, arraySize - 1);
    if (sliceStride <= 0 || 148 + sliceStride * arraySize > data.size()) {
        if (error) *error = QStringLiteral("DDS texture array is truncated or uses an unsupported format.");
        return {};
    }
    QByteArray selectedData = data.left(148);
    selectedData.append(data.mid(148 + selected * sliceStride, baseBytes));
    return decodeDds(selectedData, error);
}

QVector<QImage> loadCubemapFaces(const QString& authoredPath, const QString& textureRoot, QString* error)
{
    if (error) error->clear();
    if (authoredPath.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)) {
        const QString loose = loosePath(authoredPath, textureRoot);
        QString cachePath;
        if (!loose.isEmpty()) {
            const QFileInfo info(loose);
            if (info.exists()) {
                cachePath = exrCubemapCacheFile(info);
                const QVector<QImage> cached = loadCachedExrCubemap(cachePath);
                if (cached.size() == 6) return cached;
            }
        }
        QString resolved;
        const QByteArray data = textureBytes(authoredPath, textureRoot, &resolved, error);
        if (data.isEmpty()) return {};
        const QVector<QImage> faces = decodeExrEnvironment(data, error);
        if (faces.size() == 6 && !cachePath.isEmpty()) saveCachedExrCubemap(cachePath, faces);
        return faces;
    }
    if (!authoredPath.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive)) {
        const QImage image = load(authoredPath, textureRoot, error);
        if (image.isNull()) return {};
        return QVector<QImage>(6, image);
    }
    QString resolved;
    const QByteArray data = textureBytes(authoredPath, textureRoot, &resolved, error);
    if (data.isEmpty()) return {};
    if (data.size() < 128 || data.first(4) != QByteArrayLiteral("DDS ")) {
        if (error) *error = QStringLiteral("Invalid DDS cubemap header.");
        return {};
    }
    const int width = int(u32(data, 16)), height = int(u32(data, 12));
    const int mipLevels = std::clamp(int(u32(data, 28)), 1, 16);
    if (width <= 0 || height <= 0 || width > 32768 || height > 32768) {
        if (error) *error = QStringLiteral("Invalid DDS cubemap dimensions.");
        return {};
    }
    QByteArray fourCc = data.mid(84, 4);
    int headerBytes = 128;
    quint32 dxgi = 0;
    if (fourCc == QByteArrayLiteral("DX10")) {
        if (data.size() < 148) return {};
        dxgi = u32(data, 128); headerBytes = 148;
        if (dxgi == 71 || dxgi == 72) fourCc = QByteArrayLiteral("DXT1");
        else if (dxgi == 74 || dxgi == 75) fourCc = QByteArrayLiteral("DXT3");
        else if (dxgi == 77 || dxgi == 78) fourCc = QByteArrayLiteral("DXT5");
        else if (dxgi == 80 || dxgi == 81) fourCc = QByteArrayLiteral("ATI1");
        else if (dxgi == 83 || dxgi == 84) fourCc = QByteArrayLiteral("ATI2");
        else if (dxgi == 98 || dxgi == 99) fourCc = QByteArrayLiteral("BC7 ");
    }
    int blockBytes = 0;
    if (fourCc == QByteArrayLiteral("DXT1") || fourCc == QByteArrayLiteral("ATI1") || fourCc == QByteArrayLiteral("BC4U") || fourCc == QByteArrayLiteral("BC4S")) blockBytes = 8;
    else if (fourCc == QByteArrayLiteral("DXT3") || fourCc == QByteArrayLiteral("DXT5") || fourCc == QByteArrayLiteral("ATI2") || fourCc == QByteArrayLiteral("BC5U") || fourCc == QByteArrayLiteral("BC5S") || fourCc == QByteArrayLiteral("BC7 ")) blockBytes = 16;
    const int texelBytes = dxgi == 61 ? 1 : 4;
    const auto levelBytes = [blockBytes, texelBytes](int w, int h) -> qint64 {
        return blockBytes
            ? qint64(qMax(1, (w + 3) / 4)) * qint64(qMax(1, (h + 3) / 4)) * blockBytes
            : qint64(w) * qint64(h) * texelBytes;
    };
    const qint64 baseBytes = levelBytes(width, height);
    qint64 faceStride = 0;
    for (int level = 0; level < mipLevels; ++level)
        faceStride += levelBytes(qMax(1, width >> level), qMax(1, height >> level));
    if (faceStride <= 0 || headerBytes + faceStride * 6 > data.size()) {
        if (error) *error = QStringLiteral("DDS does not contain six complete cubemap faces in a supported format.");
        return {};
    }
    QVector<QImage> faces;
    for (int face = 0; face < 6; ++face) {
        QByteArray faceData = data.left(headerBytes);
        faceData.append(data.mid(headerBytes + face * faceStride, baseBytes));
        QImage decoded = decodeDds(faceData, error);
        if (decoded.isNull()) return {};
        faces.append(decoded);
    }
    return faces;
}

QImage isolateChannel(const QImage& source, const QString& channel)
{
    if (source.isNull() || channel == QStringLiteral("RGBA")) return source;
    QImage result = source.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < result.height(); ++y) {
        for (int x = 0; x < result.width(); ++x) {
            const QColor color = result.pixelColor(x, y);
            int value = 0;
            if (channel == QStringLiteral("R")) value = color.red();
            else if (channel == QStringLiteral("G")) value = color.green();
            else if (channel == QStringLiteral("B")) value = color.blue();
            else if (channel == QStringLiteral("A")) value = color.alpha();
            result.setPixelColor(x, y, QColor(value, value, value, 255));
        }
    }
    return result;
}

QString Diagnostics::compressionLabel() const
{
    if (!valid || format.isEmpty()) return {};
    const bool signedData = format.contains(QStringLiteral("SNORM"));
    const QString base = format.section(QLatin1Char(' '), 0, 0);
    // BC4/BC5 store data, never colour: signedness is what matters about them.
    if (base == QLatin1String("BC4") || base == QLatin1String("BC5"))
        return QStringLiteral("%1 Linear %2").arg(base, signedData ? QStringLiteral("Signed") : QStringLiteral("Unsigned"));
    const QString space = colorSpace == QLatin1String("sRGB") ? QStringLiteral("sRGB") : QStringLiteral("Linear");
    if (base == QLatin1String("RGBA32")) return QStringLiteral("RGBA8 %1").arg(space);
    return QStringLiteral("%1 %2").arg(base, space);
}

QString Diagnostics::summary() const
{
    if (!valid) return error;
    const QString size = fileSize >= 1024 * 1024
        ? QStringLiteral("%1 MiB").arg(fileSize / (1024.0 * 1024.0), 0, 'f', 1)
        : QStringLiteral("%1 KiB").arg(fileSize / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1×%2 - %3 - %4 - %5 - %6 mip%7 - %8")
        .arg(width)
        .arg(height)
        .arg(format)
        .arg(colorSpace)
        .arg(channels.join(QString()))
        .arg(mipLevels)
        .arg(mipLevels == 1 ? QString() : QStringLiteral("s"))
        .arg(size);
}

Diagnostics inspect(const QString& authoredPath, const QString& textureRoot)
{
    Diagnostics result;
    result.resolvedPath = resolvePath(authoredPath, textureRoot);
    if (result.resolvedPath.isEmpty()) {
        result.error = QStringLiteral("Texture path is unresolved");
        return result;
    }

    // Fast header-only cache for loose files on disk (avoids reading 20+ MiB DDS/PNG files on the UI thread).
    struct CachedDiag {
        qint64 size = -1;
        qint64 mtimeMs = -1;
        Diagnostics diag;
    };
    static QMutex s_diagMutex;
    static QHash<QString, CachedDiag> s_diagCache;

    const QFileInfo fi(result.resolvedPath);
    const bool isLooseFile = fi.exists() && fi.isFile();
    const qint64 mtimeMs = isLooseFile ? fi.lastModified().toMSecsSinceEpoch() : -1;
    if (isLooseFile) {
        QMutexLocker lock(&s_diagMutex);
        const auto it = s_diagCache.constFind(result.resolvedPath);
        if (it != s_diagCache.constEnd() && it->size == fi.size() && it->mtimeMs == mtimeMs)
            return it->diag;
    }

    auto storeCache = [&](const Diagnostics& d) {
        if (isLooseFile && d.valid) {
            QMutexLocker lock(&s_diagMutex);
            if (s_diagCache.size() > 2048) s_diagCache.clear();
            s_diagCache.insert(result.resolvedPath, CachedDiag{fi.size(), mtimeMs, d});
        }
        return d;
    };

    if (authoredPath.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive)) {
        QByteArray header;
        if (isLooseFile) {
            QFile f(result.resolvedPath);
            if (!f.open(QIODevice::ReadOnly)) { result.error = f.errorString(); return result; }
            result.fileSize = f.size();
            header = f.read(148);
        } else {
            QString resolved, readError;
            const QByteArray bytes = textureBytes(authoredPath, textureRoot, &resolved, &readError);
            if (bytes.isEmpty()) { result.error = readError; return result; }
            result.fileSize = bytes.size();
            header = bytes.left(148);
        }
        if (header.size() < 128 || header.first(4) != QByteArrayLiteral("DDS ")) {
            result.error = QStringLiteral("Invalid DDS header"); return result;
        }
        result.height = static_cast<int>(u32(header, 12));
        result.width = static_cast<int>(u32(header, 16));
        result.mipLevels = qMax(1, static_cast<int>(u32(header, 28)));
        QByteArray fourCc = header.mid(84, 4);
        quint32 dxgi = 0;
        if (fourCc == QByteArrayLiteral("DX10") && header.size() >= 148) dxgi = u32(header, 128);
        if (fourCc == QByteArrayLiteral("DXT1") || dxgi == 71 || dxgi == 72) {
            result.format = QStringLiteral("BC1"); result.channels = {"R","G","B","A"};
        } else if (fourCc == QByteArrayLiteral("DXT3") || dxgi == 74 || dxgi == 75) {
            result.format = QStringLiteral("BC2"); result.channels = {"R","G","B","A"};
        } else if (fourCc == QByteArrayLiteral("DXT5") || dxgi == 77 || dxgi == 78) {
            result.format = QStringLiteral("BC3"); result.channels = {"R","G","B","A"};
        } else if (fourCc == QByteArrayLiteral("BC4S") || dxgi == 81) {
            result.format = QStringLiteral("BC4 SNORM"); result.channels = {"R"};
        } else if (fourCc == QByteArrayLiteral("ATI1") || fourCc == QByteArrayLiteral("BC4U") || dxgi == 80) {
            result.format = QStringLiteral("BC4"); result.channels = {"R"};
        } else if (fourCc == QByteArrayLiteral("BC5S") || dxgi == 84) {
            result.format = QStringLiteral("BC5 SNORM"); result.channels = {"R","G"};
        } else if (fourCc == QByteArrayLiteral("ATI2") || fourCc == QByteArrayLiteral("BC5U") || dxgi == 83) {
            result.format = QStringLiteral("BC5"); result.channels = {"R","G"};
        } else if (dxgi == 98 || dxgi == 99) {
            result.format = QStringLiteral("BC7"); result.channels = {"R","G","B","A"};
        } else if (dxgi == 61) {
            result.format = QStringLiteral("R8"); result.channels = {"R"};
        } else if (dxgi == 88) {
            result.format = QStringLiteral("BGRX8"); result.channels = {"R","G","B"};
        } else if (dxgi == 28 || dxgi == 29 || dxgi == 87 || dxgi == 91) {
            result.format = QStringLiteral("RGBA32"); result.channels = {"R","G","B","A"};
        } else {
            result.format = fourCc.trimmed().isEmpty() ? QStringLiteral("RGBA32") : QString::fromLatin1(fourCc);
            result.channels = {"R","G","B","A"};
        }
        const bool srgb = dxgi == 72 || dxgi == 75 || dxgi == 78 || dxgi == 99 || dxgi == 29 || dxgi == 91;
        result.colorSpace = srgb ? QStringLiteral("sRGB") : QStringLiteral("Linear/unspecified");
        result.valid = result.width > 0 && result.height > 0;
        if (!result.valid) result.error = QStringLiteral("Invalid DDS dimensions");
        return storeCache(result);
    }

    if (authoredPath.endsWith(QStringLiteral(".psd"), Qt::CaseInsensitive)
        || authoredPath.endsWith(QStringLiteral(".psb"), Qt::CaseInsensitive)) {
        QByteArray header;
        if (isLooseFile) {
            QFile f(result.resolvedPath);
            if (!f.open(QIODevice::ReadOnly)) { result.error = f.errorString(); return result; }
            result.fileSize = f.size();
            header = f.read(26);
        } else {
            QString resolved, readError;
            const QByteArray bytes = textureBytes(authoredPath, textureRoot, &resolved, &readError);
            if (bytes.isEmpty()) { result.error = readError; return result; }
            result.fileSize = bytes.size();
            header = bytes.left(26);
        }
        if (header.size() < 26 || header.first(4) != QByteArrayLiteral("8BPS")) {
            result.error = QStringLiteral("Invalid PSD header"); return result;
        }
        const quint16 ch = be16(header, 12);
        result.height = int(be32(header, 14));
        result.width = int(be32(header, 18));
        result.format = QStringLiteral("PSD");
        result.colorSpace = QStringLiteral("Unspecified");
        result.channels = (ch >= 4) ? QStringList{"R","G","B","A"} : (ch == 1 ? QStringList{"R"} : QStringList{"R","G","B"});
        result.valid = result.width > 0 && result.height > 0;
        return storeCache(result);
    }

    // Loose PNG/TGA/TIF/JPG/WEBP/BMP: header-only QImageReader::size() (0.05 ms, zero pixel decode!).
    if (isLooseFile && !authoredPath.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)) {
        QImageReader reader(result.resolvedPath);
        const QSize sz = reader.size();
        if (sz.isValid() && sz.width() > 0 && sz.height() > 0) {
            result.fileSize = fi.size();
            result.width = sz.width();
            result.height = sz.height();
            result.format = fi.suffix().toUpper();
            result.colorSpace = QStringLiteral("Unspecified");
            result.channels = {"R","G","B","A"};
            result.valid = true;
            return storeCache(result);
        }
    }

    QString resolved;
    QString readError;
    const QByteArray bytes = textureBytes(authoredPath, textureRoot, &resolved, &readError);
    if (bytes.isEmpty()) { result.error = readError; return result; }
    result.fileSize = bytes.size();

    if (authoredPath.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)) {
        QString exrErr;
        const QImage img = decodeExr2d(bytes, &exrErr);
        if (img.isNull()) { result.error = exrErr; return result; }
        result.width = img.width();
        result.height = img.height();
        result.format = QStringLiteral("EXR");
        result.colorSpace = QStringLiteral("Linear");
        result.channels = {"R","G","B","A"};
        result.valid = true;
        return storeCache(result);
    }

    if (authoredPath.endsWith(QStringLiteral(".tga"), Qt::CaseInsensitive)) {
        QString tgaErr;
        const QImage img = decodeTga(bytes, &tgaErr);
        if (img.isNull()) { result.error = tgaErr; return result; }
        result.width = img.width();
        result.height = img.height();
        result.format = QStringLiteral("TGA");
        result.colorSpace = QStringLiteral("Unspecified");
        result.channels = {"R","G","B","A"};
        result.valid = true;
        return storeCache(result);
    }

    const QImage image = QImage::fromData(bytes);
    if (image.isNull()) { result.error = QStringLiteral("Unsupported or invalid texture image"); return result; }
    result.width = image.width();
    result.height = image.height();
    result.format = QFileInfo(authoredPath).suffix().toUpper();
    result.colorSpace = image.colorSpace().isValid() ? image.colorSpace().description() : QStringLiteral("Unspecified");
    result.channels = image.hasAlphaChannel() ? QStringList{"R","G","B","A"} : QStringList{"R","G","B"};
    result.valid = true;
    return storeCache(result);
}

} // namespace TextureImage
