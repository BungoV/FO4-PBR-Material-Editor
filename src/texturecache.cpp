#include "texturecache.h"
#include "previewenvironmentsettings.h"

#include "textureimage.h"

#include <QCache>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QRunnable>
#include <QSet>
#include <QStandardPaths>
#include <QThreadPool>

namespace TextureCache {

namespace {

QMutex& cacheMutex()
{
    static QMutex mutex;
    return mutex;
}

// Serializes every TextureImage decode: the worker thread and the UI thread
// both funnel through TextureArchive's unguarded index cache.
QMutex& decodeMutex()
{
    static QMutex mutex;
    return mutex;
}

// Cost unit is kilobytes.
QCache<QString, QImage>& imageCache()
{
    static QCache<QString, QImage> cache(256 * 1024);
    return cache;
}

QCache<QString, QImage>& thumbnailCache()
{
    static QCache<QString, QImage> cache(16 * 1024);
    return cache;
}

QCache<QString, QImage>& previewCache()
{
    static QCache<QString, QImage> cache(32 * 1024);
    return cache;
}

QCache<QString, QImage>& lastAdjustedCache()
{
    static QCache<QString, QImage> cache(64 * 1024);
    return cache;
}

QSet<QString>& inFlightFull()
{
    static QSet<QString> set;
    return set;
}

QSet<QString>& inFlightPreview()
{
    static QSet<QString> set;
    return set;
}

QThreadPool& workerPool()
{
    static QThreadPool pool;
    static bool configured = false;
    if (!configured) {
        // One worker on purpose: decoding funnels through TextureArchive's
        // in-memory index cache, which is not guarded for concurrent use.
        pool.setMaxThreadCount(1);
        configured = true;
    }
    return pool;
}

QString sourceKey(const QString& authoredPath, const QString& textureRoot)
{
    const QString resolved = TextureImage::resolvePath(authoredPath, textureRoot);
    if (!resolved.isEmpty() && QFileInfo::exists(resolved)) {
        const QFileInfo info(resolved);
        return QDir::cleanPath(resolved).toLower() + QLatin1Char('|')
            + QString::number(info.size()) + QLatin1Char('|')
            + QString::number(info.lastModified().toSecsSinceEpoch());
    }
    // Archived (BA2) sources: key on the authored path plus the newest archive
    // timestamp so repacked archives self-invalidate.
    qint64 newestArchive = 0;
    for (const QString& archive : TextureImage::archivePaths())
        newestArchive = qMax(newestArchive, QFileInfo(archive).lastModified().toSecsSinceEpoch());
    return QStringLiteral("ba2|") + authoredPath.trimmed().toLower() + QLatin1Char('|') + QString::number(newestArchive);
}

int imageCost(const QImage& image)
{
    return qMax(1, int(image.sizeInBytes() / 1024));
}

QString thumbnailDirectory()
{
    static const QString directory = []() {
        const QString dir = PreviewEnvironmentSettings::portableCacheDir() + QStringLiteral("/thumbnails");
        QDir().mkpath(dir);
        // Bound the disk footprint: drop the oldest half once past the budget.
        const QFileInfoList entries = QDir(dir).entryInfoList({QStringLiteral("*.png")}, QDir::Files, QDir::Time | QDir::Reversed);
        qint64 total = 0;
        for (const QFileInfo& entry : entries) total += entry.size();
        if (total > 64 * 1024 * 1024)
            for (int i = 0; i < entries.size() / 2; ++i) QFile::remove(entries[i].absoluteFilePath());
        return dir;
    }();
    return directory;
}

const QStringList& swapChannelNames()
{
    static const QStringList names{QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B"), QStringLiteral("A")};
    return names;
}

bool hasVisualTexSettings(const QJsonObject& values)
{
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        if (!it.key().startsWith(QLatin1String("texSettings_"))) continue;
        const QJsonObject ts = it.value().toObject();
        if (ts.value(QStringLiteral("flipGreen")).toBool(false)) return true;
        if (ts.value(QStringLiteral("invert")).toBool(false)) return true;
        if (std::abs(ts.value(QStringLiteral("brightnessScale")).toDouble(1.0) - 1.0) > 1e-4) return true;
        if (std::abs(ts.value(QStringLiteral("brightnessOffset")).toDouble(0.0)) > 1e-4) return true;
        if (std::abs(ts.value(QStringLiteral("saturation")).toDouble(1.0) - 1.0) > 1e-4) return true;
        if (std::abs(ts.value(QStringLiteral("hueShift")).toDouble(0.0)) > 1e-4) return true;
    }
    return false;
}

int channelTargetForParam(const QString& param)
{
    if (param == QLatin1String("specular_roughness") || param == QLatin1String("coat_weight")) return 0;
    if (param == QLatin1String("base_metalness") || param == QLatin1String("coat_roughness")) return 1;
    if (param == QLatin1String("ambient_occlusion") || param == QLatin1String("geometry_height")) return 2;
    if (param == QLatin1String("specular_weight") || param == QLatin1String("porosity")
        || param == QLatin1String("geometry_opacity") || param == QLatin1String("emission_mask")) return 3;
    return -1;
}

void applyVisualTexSettings(QImage& img, const QJsonObject& values, bool singleInputPreview = false)
{
    if (img.isNull() || !hasVisualTexSettings(values)) return;
    if (img.format() != QImage::Format_RGBA8888) img = img.convertToFormat(QImage::Format_RGBA8888);

    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        if (!it.key().startsWith(QLatin1String("texSettings_"))) continue;
        const QString param = it.key().mid(12);
        const QJsonObject ts = it.value().toObject();
        const bool flipGreen = ts.value(QStringLiteral("flipGreen")).toBool(false);
        const bool invert = ts.value(QStringLiteral("invert")).toBool(false);
        const double bScale = ts.value(QStringLiteral("brightnessScale")).toDouble(1.0);
        const double bOffset = ts.value(QStringLiteral("brightnessOffset")).toDouble(0.0);
        const double sat = ts.value(QStringLiteral("saturation")).toDouble(1.0);
        const double hueDeg = ts.value(QStringLiteral("hueShift")).toDouble(0.0);
        if (!flipGreen && !invert && std::abs(bScale - 1.0) <= 1e-4 && std::abs(bOffset) <= 1e-4
            && std::abs(sat - 1.0) <= 1e-4 && std::abs(hueDeg) <= 1e-4)
            continue;
        const bool hasHue = std::abs(hueDeg) > 1e-4;
        const double hueRad = hueDeg * (3.14159265358979323846 / 180.0);
        const double cosH = std::cos(hueRad);
        const double sinH = std::sin(hueRad);
        const double kThird = 1.0 / 3.0;
        const double kSqrt3 = std::sqrt(kThird);

        const int targetCh = singleInputPreview ? -1 : channelTargetForParam(param);
        const int w = img.width();
        const int h = img.height();
        for (int y = 0; y < h; ++y) {
            uchar* row = img.scanLine(y);
            for (int x = 0; x < w; ++x) {
                uchar* px = row + x * 4;
                if (targetCh >= 0 && targetCh < 4) {
                    double v = px[targetCh] / 255.0;
                    if (invert) v = 1.0 - v;
                    v = v * bScale + bOffset;
                    px[targetCh] = uchar(std::clamp(int(std::lround(v * 255.0)), 0, 255));
                } else {
                    double r = px[0] / 255.0;
                    double g = px[1] / 255.0;
                    double b = px[2] / 255.0;
                    if (flipGreen) g = 1.0 - g;
                    if (invert) { r = 1.0 - r; g = 1.0 - g; b = 1.0 - b; }
                    if (std::abs(bScale - 1.0) > 1e-4 || std::abs(bOffset) > 1e-4) {
                        r = r * bScale + bOffset;
                        g = g * bScale + bOffset;
                        b = b * bScale + bOffset;
                    }
                    if (std::abs(sat - 1.0) > 1e-4) {
                        const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                        r = luma + (r - luma) * sat;
                        g = luma + (g - luma) * sat;
                        b = luma + (b - luma) * sat;
                    }
                    if (hasHue) {
                        const double dot = (r + g + b) * kThird;
                        const double nr = r * cosH + (b - g) * kSqrt3 * sinH + dot * (1.0 - cosH);
                        const double ng = g * cosH + (r - b) * kSqrt3 * sinH + dot * (1.0 - cosH);
                        const double nb = b * cosH + (g - r) * kSqrt3 * sinH + dot * (1.0 - cosH);
                        r = nr; g = ng; b = nb;
                    }
                    px[0] = uchar(std::clamp(int(std::lround(r * 255.0)), 0, 255));
                    px[1] = uchar(std::clamp(int(std::lround(g * 255.0)), 0, 255));
                    px[2] = uchar(std::clamp(int(std::lround(b * 255.0)), 0, 255));
                }
            }
        }
    }
}

QString packedSourceKey(const Pbr::TextureSlotState& state, const QString& textureRoot)
{
    const bool swaps = hasChannelSwaps(state.values);
    const bool vis = hasVisualTexSettings(state.values);
    if (!swaps && !vis) return sourceKey(state.path, textureRoot);
    QString key = QStringLiteral("packed|") + sourceKey(state.path, textureRoot);
    if (swaps) {
        for (const QString& channel : swapChannelNames()) {
            const QJsonObject swap = state.values.value(QStringLiteral("swap") + channel).toObject();
            const QString path = swap.value(QStringLiteral("path")).toString().trimmed();
            if (path.isEmpty()) continue;
            key += QLatin1Char('|') + channel + QLatin1Char(':') + sourceKey(path, textureRoot)
                + QLatin1Char(':') + swap.value(QStringLiteral("channel")).toString(QStringLiteral("R"))
                + QLatin1Char(':') + (swap.value(QStringLiteral("invert")).toBool(false) ? QLatin1Char('1') : QLatin1Char('0'));
        }
    }
    if (vis) {
        for (auto it = state.values.constBegin(); it != state.values.constEnd(); ++it) {
            if (!it.key().startsWith(QLatin1String("texSettings_"))) continue;
            const QJsonObject ts = it.value().toObject();
            key += QStringLiteral("|ts:%1:%2:%3:%4:%5:%6:%7")
                .arg(it.key())
                .arg(ts.value(QStringLiteral("flipGreen")).toBool(false) ? 1 : 0)
                .arg(ts.value(QStringLiteral("invert")).toBool(false) ? 1 : 0)
                .arg(ts.value(QStringLiteral("brightnessScale")).toDouble(1.0), 0, 'f', 4)
                .arg(ts.value(QStringLiteral("brightnessOffset")).toDouble(0.0), 0, 'f', 4)
                .arg(ts.value(QStringLiteral("saturation")).toDouble(1.0), 0, 'f', 4)
                .arg(ts.value(QStringLiteral("hueShift")).toDouble(0.0), 0, 'f', 2);
        }
        if (state.values.value(QStringLiteral("_singleInputPreview")).toBool(false))
            key += QStringLiteral("|single");
    }
    return key;
}

QString thumbnailKey(const Pbr::TextureSlotState& state, const QString& textureRoot, const QSize& size)
{
    return packedSourceKey(state, textureRoot) + QLatin1Char('|')
        + QString::number(size.width()) + QLatin1Char('x') + QString::number(size.height());
}

Pbr::TextureSlotState pathOnlyState(const QString& authoredPath)
{
    Pbr::TextureSlotState state;
    state.enabled = true;
    state.path = authoredPath;
    return state;
}

QString thumbnailFilePath(const QString& key)
{
    const QByteArray hash = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex();
    return thumbnailDirectory() + QLatin1Char('/') + QString::fromLatin1(hash) + QStringLiteral(".png");
}

class ThumbnailJob final : public QRunnable {
public:
    ThumbnailJob(Pbr::TextureSlotState state, QString textureRoot, QSize size,
        QObject* receiver, std::function<void(const QImage&)> callback)
        : m_state(std::move(state)), m_textureRoot(std::move(textureRoot)), m_size(size)
        , m_receiver(receiver), m_callback(std::move(callback))
    {
        setAutoDelete(true);
    }

    void run() override
    {
        const QString key = thumbnailKey(m_state, m_textureRoot, m_size);
        QImage thumbnail;
        {
            QMutexLocker locker(&cacheMutex());
            if (const QImage* cached = thumbnailCache().object(key)) thumbnail = *cached;
        }
        if (thumbnail.isNull()) {
            const QString diskPath = thumbnailFilePath(key);
            if (QFileInfo::exists(diskPath)) thumbnail.load(diskPath);
        }
        if (thumbnail.isNull()) {
            const QImage full = packedImage(m_state, m_textureRoot);
            if (!full.isNull()) {
                thumbnail = full.scaled(m_size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                thumbnail.save(thumbnailFilePath(key), "PNG");
            }
        }
        if (!thumbnail.isNull()) {
            QMutexLocker locker(&cacheMutex());
            thumbnailCache().insert(key, new QImage(thumbnail), imageCost(thumbnail));
        }
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [receiver = m_receiver, callback = std::move(m_callback), thumbnail] {
                if (receiver && callback) callback(thumbnail);
            }, Qt::QueuedConnection);
        }
    }

private:
    Pbr::TextureSlotState m_state;
    QString m_textureRoot;
    QSize m_size;
    QPointer<QObject> m_receiver;
    std::function<void(const QImage&)> m_callback;
};

} // namespace

QImage image(const QString& authoredPath, const QString& textureRoot, int arraySlice)
{
    if (authoredPath.trimmed().isEmpty()) return {};
    const QString key = sourceKey(authoredPath, textureRoot)
        + (arraySlice >= 0 ? QStringLiteral("|slice") + QString::number(arraySlice) : QString());
    {
        QMutexLocker locker(&cacheMutex());
        if (const QImage* cached = imageCache().object(key)) return *cached;
    }
    QImage decoded;
    {
        QMutexLocker decodeLocker(&decodeMutex());
        {
            // Another thread may have decoded it while we waited.
            QMutexLocker locker(&cacheMutex());
            if (const QImage* cached = imageCache().object(key)) return *cached;
        }
        decoded = arraySlice >= 0
            ? TextureImage::loadArraySlice(authoredPath, arraySlice, textureRoot)
            : TextureImage::load(authoredPath, textureRoot);
    }
    if (!decoded.isNull()) {
        QMutexLocker locker(&cacheMutex());
        imageCache().insert(key, new QImage(decoded), imageCost(decoded));
    }
    return decoded;
}

bool hasChannelSwaps(const QJsonObject& values)
{
    for (const QString& channel : swapChannelNames()) {
        const QJsonObject swap = values.value(QStringLiteral("swap") + channel).toObject();
        if (!swap.value(QStringLiteral("path")).toString().trimmed().isEmpty()) return true;
    }
    return false;
}

QImage packedImage(const Pbr::TextureSlotState& state, const QString& textureRoot, int arraySlice)
{
    const bool hasSwaps = hasChannelSwaps(state.values);
    const bool hasVis = hasVisualTexSettings(state.values);
    if (arraySlice >= 0 || (!hasSwaps && !hasVis))
        return image(state.path, textureRoot, arraySlice);

    const QString key = packedSourceKey(state, textureRoot);
    {
        QMutexLocker locker(&cacheMutex());
        if (const QImage* cached = imageCache().object(key)) return *cached;
    }

    QImage base = state.path.trimmed().isEmpty() ? QImage() : image(state.path, textureRoot);
    struct SwapSource { int targetChannel; QImage source; int sourceChannel; bool invert; };
    QVector<SwapSource> swaps;
    QSize dimensions = base.isNull() ? QSize() : base.size();
    for (int target = 0; target < swapChannelNames().size(); ++target) {
        const QJsonObject swap = state.values.value(QStringLiteral("swap") + swapChannelNames()[target]).toObject();
        const QString path = swap.value(QStringLiteral("path")).toString().trimmed();
        if (path.isEmpty()) continue;
        QImage source = image(path, textureRoot);
        if (source.isNull()) continue;
        const QString channelName = swap.value(QStringLiteral("channel")).toString(QStringLiteral("R"));
        const int sourceChannel = channelName == QStringLiteral("G") ? 1
            : channelName == QStringLiteral("B") ? 2
            : channelName == QStringLiteral("A") ? 3
            : channelName == QStringLiteral("Luminance") ? 4 : 0;
        swaps.append({target, std::move(source), sourceChannel, swap.value(QStringLiteral("invert")).toBool(false)});
        if (dimensions.isEmpty()) dimensions = swaps.last().source.size();
    }
    if (dimensions.isEmpty()) return base;

    QImage composite = base.isNull() ? QImage(dimensions, QImage::Format_RGBA8888)
        : base.convertToFormat(QImage::Format_RGBA8888);
    if (base.isNull()) composite.fill(QColor(0, 0, 0, 255));
    for (const SwapSource& swap : swaps) {
        QImage source = swap.source.convertToFormat(QImage::Format_RGBA8888);
        if (source.size() != composite.size())
            source = source.scaled(composite.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        for (int y = 0; y < composite.height(); ++y) {
            uchar* destination = composite.scanLine(y);
            const uchar* from = source.constScanLine(y);
            for (int x = 0; x < composite.width(); ++x) {
                int value;
                if (swap.sourceChannel == 4)
                    value = (from[x * 4] * 299 + from[x * 4 + 1] * 587 + from[x * 4 + 2] * 114) / 1000;
                else
                    value = from[x * 4 + swap.sourceChannel];
                if (swap.invert) value = 255 - value;
                destination[x * 4 + swap.targetChannel] = uchar(value);
            }
        }
    }
    if (hasVis)
        applyVisualTexSettings(composite, state.values, state.values.value(QStringLiteral("_singleInputPreview")).toBool(false));
    QMutexLocker locker(&cacheMutex());
    imageCache().insert(key, new QImage(composite), imageCost(composite));
    if (hasVis && !state.values.value(QStringLiteral("_singleInputPreview")).toBool(false))
        lastAdjustedCache().insert(sourceKey(state.path, textureRoot), new QImage(composite), imageCost(composite));
    return composite;
}

namespace {

QString effectivePackedKey(const Pbr::TextureSlotState& state, const QString& textureRoot, int arraySlice)
{
    if (arraySlice >= 0 || (!hasChannelSwaps(state.values) && !hasVisualTexSettings(state.values)))
        return sourceKey(state.path, textureRoot)
            + (arraySlice >= 0 ? QStringLiteral("|slice") + QString::number(arraySlice) : QString());
    return packedSourceKey(state, textureRoot);
}

class PreviewMipJob final : public QRunnable {
public:
    PreviewMipJob(QString key, QString path, QString textureRoot, QObject* receiver, std::function<void()> onReady)
        : m_key(std::move(key)), m_path(std::move(path)), m_textureRoot(std::move(textureRoot))
        , m_receiver(receiver), m_onReady(std::move(onReady))
    {
        setAutoDelete(true);
    }

    void run() override
    {
        bool alreadyFull = false;
        {
            QMutexLocker locker(&cacheMutex());
            alreadyFull = imageCache().contains(m_key);
        }
        QImage mip;
        if (!alreadyFull)
            mip = TextureImage::loadPreviewMip(m_path, m_textureRoot, 512);
        {
            QMutexLocker locker(&cacheMutex());
            inFlightPreview().remove(m_key);
            if (!mip.isNull() && !imageCache().contains(m_key))
                previewCache().insert(m_key, new QImage(mip), imageCost(mip));
        }
        if (!mip.isNull() && m_onReady) {
            if (QCoreApplication* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [receiver = m_receiver, cb = std::move(m_onReady)] {
                    if (receiver) cb();
                }, Qt::QueuedConnection);
            }
        }
    }

private:
    QString m_key;
    QString m_path;
    QString m_textureRoot;
    QPointer<QObject> m_receiver;
    std::function<void()> m_onReady;
};

class FullPackedJob final : public QRunnable {
public:
    FullPackedJob(QString key, Pbr::TextureSlotState state, QString textureRoot, int arraySlice,
        QObject* receiver, std::function<void()> onReady)
        : m_key(std::move(key)), m_state(std::move(state)), m_textureRoot(std::move(textureRoot))
        , m_arraySlice(arraySlice), m_receiver(receiver), m_onReady(std::move(onReady))
    {
        setAutoDelete(true);
    }

    void run() override
    {
        const QImage full = packedImage(m_state, m_textureRoot, m_arraySlice);
        {
            QMutexLocker locker(&cacheMutex());
            inFlightFull().remove(m_key);
            if (!full.isNull())
                previewCache().remove(m_key);
        }
        if (!full.isNull() && m_onReady) {
            if (QCoreApplication* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [receiver = m_receiver, cb = std::move(m_onReady)] {
                    if (receiver) cb();
                }, Qt::QueuedConnection);
            }
        }
    }

private:
    QString m_key;
    Pbr::TextureSlotState m_state;
    QString m_textureRoot;
    int m_arraySlice = -1;
    QPointer<QObject> m_receiver;
    std::function<void()> m_onReady;
};

} // namespace

QImage cachedPackedImage(const Pbr::TextureSlotState& state, const QString& textureRoot,
    int arraySlice, bool* isFullRes)
{
    if (isFullRes) *isFullRes = false;
    if (!state.enabled || (state.path.trimmed().isEmpty() && !hasChannelSwaps(state.values)))
        return {};
    const QString key = effectivePackedKey(state, textureRoot, arraySlice);
    QMutexLocker locker(&cacheMutex());
    if (const QImage* cached = imageCache().object(key)) {
        if (isFullRes) *isFullRes = true;
        return *cached;
    }
    if (const QImage* preview = previewCache().object(key))
        return *preview;
    if (arraySlice < 0 && hasVisualTexSettings(state.values)) {
        const QString baseKey = sourceKey(state.path, textureRoot);
        if (const QImage* prev = lastAdjustedCache().object(baseKey))
            return *prev;
        if (const QImage* orig = imageCache().object(baseKey))
            return *orig;
    }
    return {};
}

void requestPackedImage(const Pbr::TextureSlotState& state, const QString& textureRoot, int arraySlice,
    QObject* receiver, std::function<void()> onReady)
{
    if (!receiver || !state.enabled || (state.path.trimmed().isEmpty() && !hasChannelSwaps(state.values)))
        return;
    const QString key = effectivePackedKey(state, textureRoot, arraySlice);
    bool queuePreview = false;
    bool queueFull = false;
    {
        QMutexLocker locker(&cacheMutex());
        if (imageCache().contains(key)) return;
        if (arraySlice < 0 && !hasChannelSwaps(state.values) && !hasVisualTexSettings(state.values)
            && state.path.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive)
            && !previewCache().contains(key) && !inFlightPreview().contains(key)) {
            inFlightPreview().insert(key);
            queuePreview = true;
        }
        if (!inFlightFull().contains(key)) {
            inFlightFull().insert(key);
            queueFull = true;
        }
    }
    if (queuePreview)
        workerPool().start(new PreviewMipJob(key, state.path, textureRoot, receiver, onReady), 10);
    if (queueFull)
        workerPool().start(new FullPackedJob(key, state, textureRoot, arraySlice, receiver, std::move(onReady)), 5);
}

QImage cachedThumbnail(const QString& authoredPath, const QString& textureRoot, const QSize& size)
{
    return cachedThumbnail(pathOnlyState(authoredPath), textureRoot, size);
}

QImage cachedThumbnail(const Pbr::TextureSlotState& state, const QString& textureRoot, const QSize& size)
{
    if (state.path.trimmed().isEmpty() && !hasChannelSwaps(state.values)) return {};
    const QString key = thumbnailKey(state, textureRoot, size);
    {
        QMutexLocker locker(&cacheMutex());
        if (const QImage* cached = thumbnailCache().object(key)) return *cached;
    }
    const QString diskPath = thumbnailFilePath(key);
    if (!QFileInfo::exists(diskPath)) return {};
    QImage thumbnail;
    if (!thumbnail.load(diskPath) || thumbnail.isNull()) return {};
    QMutexLocker locker(&cacheMutex());
    thumbnailCache().insert(key, new QImage(thumbnail), imageCost(thumbnail));
    return thumbnail;
}

void requestThumbnail(const QString& authoredPath, const QString& textureRoot, const QSize& size,
    QObject* receiver, std::function<void(const QImage&)> callback)
{
    requestThumbnail(pathOnlyState(authoredPath), textureRoot, size, receiver, std::move(callback));
}

void requestThumbnail(const Pbr::TextureSlotState& state, const QString& textureRoot, const QSize& size,
    QObject* receiver, std::function<void(const QImage&)> callback)
{
    if ((state.path.trimmed().isEmpty() && !hasChannelSwaps(state.values)) || !receiver) return;
    workerPool().start(new ThumbnailJob(state, textureRoot, size, receiver, std::move(callback)));
}

} // namespace TextureCache
