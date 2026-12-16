#include "texturepacker.h"

#include "textureimage.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>

#include <algorithm>
#include <cmath>
#include <future>
#include <vector>

namespace TexturePacker {
namespace {

QString channelLetters(int offset, int count)
{
    static constexpr char kCh[4] = {'r', 'g', 'b', 'a'};
    QString out;
    out.reserve(count);
    for (int i = 0; i < count && (offset + i) < 4; ++i)
        out.append(QLatin1Char(kCh[offset + i]));
    return out;
}

int channelIndexFromChar(QChar c)
{
    switch (c.toLower().toLatin1()) {
    case 'r': return 0;
    case 'g': return 1;
    case 'b': return 2;
    case 'a': return 3;
    default: return 0;
    }
}

int linearChannelPriority(const QString& paramName)
{
    // Roughness first so it gets first claim on Opaque BaseColor.A (and Toksvig R when standalone).
    if (paramName == QLatin1String("specular_roughness")) return 0;
    if (paramName == QLatin1String("base_metalness")) return 1;
    if (paramName == QLatin1String("ambient_occlusion")) return 2;
    if (paramName == QLatin1String("specular_weight")) return 3;
    if (paramName == QLatin1String("porosity")) return 4;
    if (paramName == QLatin1String("geometry_height")) return 5;
    if (paramName == QLatin1String("curvature")) return 6;
    if (paramName == QLatin1String("coat_roughness")) return 7;
    if (paramName == QLatin1String("coat_weight")) return 8;
    if (paramName == QLatin1String("subsurface_weight")) return 9;
    if (paramName == QLatin1String("glints_weight")) return 10;
    if (paramName == QLatin1String("thin_film_weight")) return 11;
    if (paramName == QLatin1String("thin_film_thickness")) return 12;
    if (paramName == QLatin1String("fuzz_weight")) return 13;
    return 100;
}

QString joinRelativePath(const QString& prefix, const QString& fileName)
{
    if (prefix.trimmed().isEmpty())
        return fileName;
    QString clean = prefix.trimmed();
    clean.replace(QLatin1Char('/'), QLatin1Char('\\'));
    while (clean.endsWith(QLatin1Char('\\')))
        clean.chop(1);
    return clean + QLatin1Char('\\') + fileName;
}

QString makeUniqueFileName(const QString& baseName,
                           const QVector<PackedChannelAssignment>& assignments,
                           QHash<QString, int>& usedNames)
{
    QStringList tokens;
    for (const auto& a : assignments)
        tokens.append(a.token);
    QString stem = baseName + QLatin1Char('_') + tokens.join(QLatin1Char('_'));
    const QString key = stem.toLower();
    const int n = usedNames.value(key, 0);
    usedNames.insert(key, n + 1);
    if (n > 0)
        stem += QString::number(n);
    return stem + QStringLiteral(".dds");
}

int readPixelChannel(QRgb px, int ch)
{
    switch (ch) {
    case 0: return qRed(px);
    case 1: return qGreen(px);
    case 2: return qBlue(px);
    case 3: return qAlpha(px);
    default: return 0;
    }
}

void writePixelChannel(QRgb& px, int ch, int value)
{
    const int r = (ch == 0) ? value : qRed(px);
    const int g = (ch == 1) ? value : qGreen(px);
    const int b = (ch == 2) ? value : qBlue(px);
    const int a = (ch == 3) ? value : qAlpha(px);
    px = qRgba(r, g, b, a);
}

QImage loadInputImage(const PackInput& input, const QString& textureRoot, QString* error)
{
    if (!input.imageOverride.isNull())
        return input.imageOverride.convertToFormat(QImage::Format_ARGB32);
    // Support already-resolved BA2 paths ("archive.ba2 :: textures/...") as well as loose/authored paths.
    QString decodeErr;
    QImage img;
    const int ba2Sep = input.sourcePath.indexOf(QStringLiteral(" :: "));
    if (ba2Sep > 0) {
        const QString virtualPath = input.sourcePath.mid(ba2Sep + 4).trimmed();
        img = TextureImage::load(virtualPath, textureRoot, &decodeErr);
    } else {
        const QString resolved = TextureImage::resolvePath(input.sourcePath, textureRoot);
        if (resolved.isEmpty()) {
            if (error) *error = QStringLiteral("Cannot resolve source texture: %1").arg(input.sourcePath);
            return {};
        }
        const int resBa2 = resolved.indexOf(QStringLiteral(" :: "));
        img = (resBa2 > 0)
            ? TextureImage::load(input.sourcePath, textureRoot, &decodeErr)
            : TextureImage::load(resolved, QString(), &decodeErr);
    }
    if (img.isNull()) {
        if (error) *error = QStringLiteral("Failed to decode %1: %2").arg(input.sourcePath, decodeErr);
        return {};
    }
    return img.convertToFormat(QImage::Format_ARGB32);
}

// Source 2-style constant-channel detection: returns true if every pixel in the
// input's selected channels is uniform (max - min <= 1), returning the folded JSON value.
bool detectConstantInput(const PackInput& input, QJsonValue* outValue)
{
    if (input.isNormal || input.channels > 3)
        return false;
    // Never fold non-[0..1] physical parameters as raw byte/255 scalars.
    if (input.channels == 1 && (
            input.paramName == QLatin1String("specular_ior")
            || input.paramName == QLatin1String("coat_ior")
            || input.paramName == QLatin1String("thin_film_ior")
            || input.paramName == QLatin1String("emission_luminance")
            || input.paramName == QLatin1String("transmission_depth")
            || input.paramName == QLatin1String("subsurface_radius")
            || input.paramName == QLatin1String("subsurface_scale")
            || input.paramName == QLatin1String("subsurface_scatter_anisotropy")
            || input.paramName == QLatin1String("transmission_scatter_anisotropy")))
        return false;
    // Skip folding if compile-time pixel adjustments are active.
    const QJsonObject& ts = input.compileSettings;
    if (ts.value(QStringLiteral("invert")).toBool(false)
        || std::abs(ts.value(QStringLiteral("brightnessScale")).toDouble(1.0) - 1.0) > 1e-4
        || std::abs(ts.value(QStringLiteral("brightnessOffset")).toDouble(0.0)) > 1e-4
        || std::abs(ts.value(QStringLiteral("saturation")).toDouble(1.0) - 1.0) > 1e-4
        || std::abs(ts.value(QStringLiteral("hueShift")).toDouble(0.0)) > 1e-4)
        return false;
    QImage img = input.imageOverride;
    if (img.isNull() && !input.sourcePath.isEmpty())
        img = TextureImage::load(input.sourcePath);
    if (img.isNull())
        return false;
    img = img.convertToFormat(QImage::Format_ARGB32);

    const QString swiz = input.sourceSwizzle.isEmpty()
        ? channelLetters(0, input.channels) : input.sourceSwizzle;
    int chIdx[3] = {0, 1, 2};
    for (int c = 0; c < input.channels; ++c)
        chIdx[c] = (c < swiz.size()) ? channelIndexFromChar(swiz.at(c)) : c;

    int minV[3] = {255, 255, 255};
    int maxV[3] = {0, 0, 0};
    for (int y = 0; y < img.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const QRgb px = row[x];
            for (int c = 0; c < input.channels; ++c) {
                const int v = readPixelChannel(px, chIdx[c]);
                if (v < minV[c]) minV[c] = v;
                if (v > maxV[c]) maxV[c] = v;
            }
        }
        // Early exit as soon as any channel shows variation > 1/255.
        for (int c = 0; c < input.channels; ++c) {
            if (maxV[c] - minV[c] > 1)
                return false;
        }
    }

    if (input.channels == 1) {
        const double avg = 0.5 * (minV[0] + maxV[0]) / 255.0;
        if (outValue) *outValue = std::round(avg * 10000.0) / 10000.0;
        return true;
    }
    if (input.channels == 3) {
        const int r = (minV[0] + maxV[0]) / 2;
        const int g = (minV[1] + maxV[1]) / 2;
        const int b = (minV[2] + maxV[2]) / 2;
        if (outValue) {
            *outValue = QStringLiteral("#%1%2%3")
                .arg(r, 2, 16, QLatin1Char('0'))
                .arg(g, 2, 16, QLatin1Char('0'))
                .arg(b, 2, 16, QLatin1Char('0')).toUpper();
        }
        return true;
    }
    return false;
}

QString computeOutputHash(const PackedTextureOutput& out,
                          const QVector<PackInput>& inputs,
                          const PackOptions& options)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(QStringLiteral("%1x%2|fmt=%3|mips=%4|tok=%5|norm=%6")
                  .arg(out.width).arg(out.height)
                  .arg(int(out.format)).arg(options.generateMips ? 1 : 0)
                  .arg(options.toksvigRoughnessMips ? 1 : 0).arg(out.isNormalMap ? 1 : 0).toUtf8());
    for (const auto& a : out.assignments) {
        const PackInput& in = inputs[a.inputIndex];
        QFileInfo fi(in.sourcePath);
        const qint64 mtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0;
        const qint64 size = fi.exists() ? fi.size() : (in.imageOverride.sizeInBytes());
        h.addData(QStringLiteral("|%1:%2:%3:%4:%5:%6")
                      .arg(a.paramName, a.dstSwizzle, in.sourcePath, in.sourceSwizzle)
                      .arg(mtime).arg(size).toUtf8());
        if (!in.compileSettings.isEmpty())
            h.addData(QJsonDocument(in.compileSettings).toJson(QJsonDocument::Compact));
    }
    if (options.toksvigRoughnessMips) {
        bool hasRough = false;
        for (const auto& a : out.assignments)
            if (a.paramName == QLatin1String("specular_roughness")) { hasRough = true; break; }
        if (hasRough) {
            for (const auto& in : inputs) {
                if (in.paramName == QLatin1String("geometry_normal")) {
                    QFileInfo nfi(in.sourcePath);
                    h.addData(QStringLiteral("|tokN:%1:%2:%3")
                                  .arg(in.sourcePath)
                                  .arg(nfi.exists() ? nfi.lastModified().toMSecsSinceEpoch() : 0)
                                  .arg(nfi.exists() ? nfi.size() : in.imageOverride.sizeInBytes()).toUtf8());
                    break;
                }
            }
        }
    }
    return QString::fromLatin1(h.result().toHex().left(16));
}

} // namespace

const QHash<QString, QString>& canonicalParameterTokens()
{
    static const QHash<QString, QString> kTokens{
        // Base
        {QStringLiteral("base_color"), QStringLiteral("bc")},
        {QStringLiteral("base_weight"), QStringLiteral("bw")},
        {QStringLiteral("base_metalness"), QStringLiteral("m")},
        {QStringLiteral("base_diffuse_roughness"), QStringLiteral("dr")},
        // Specular
        {QStringLiteral("specular_roughness"), QStringLiteral("r")},
        {QStringLiteral("specular_weight"), QStringLiteral("sw")},
        {QStringLiteral("specular_color"), QStringLiteral("sc")},
        {QStringLiteral("specular_ior"), QStringLiteral("ior")},
        {QStringLiteral("specular_roughness_anisotropy"), QStringLiteral("an")},
        {QStringLiteral("specular_roughness_anisotropy_rotation"), QStringLiteral("ar")},
        // Geometry
        {QStringLiteral("geometry_normal"), QStringLiteral("n")},
        {QStringLiteral("geometry_tangent"), QStringLiteral("tan")},
        {QStringLiteral("geometry_opacity"), QStringLiteral("op")},
        {QStringLiteral("geometry_height"), QStringLiteral("h")},
        {QStringLiteral("geometry_coat_normal"), QStringLiteral("cn")},
        {QStringLiteral("geometry_coat_tangent"), QStringLiteral("ct")},
        // Surface Data
        {QStringLiteral("ambient_occlusion"), QStringLiteral("ao")},
        {QStringLiteral("curvature"), QStringLiteral("cv")},
        {QStringLiteral("porosity"), QStringLiteral("po")},
        {QStringLiteral("bent_normal"), QStringLiteral("bn")},
        {QStringLiteral("detail_normal"), QStringLiteral("dn")},
        {QStringLiteral("detail_normal_mask"), QStringLiteral("dnm")},
        {QStringLiteral("dynamic_normal"), QStringLiteral("dyn")},
        {QStringLiteral("distortion"), QStringLiteral("dist")},
        {QStringLiteral("fresnel_rim_mask"), QStringLiteral("rim")},
        {QStringLiteral("fresnel_rim_lut"), QStringLiteral("riml")},
        // Coat
        {QStringLiteral("coat_weight"), QStringLiteral("cw")},
        {QStringLiteral("coat_color"), QStringLiteral("cc")},
        {QStringLiteral("coat_roughness"), QStringLiteral("cr")},
        {QStringLiteral("coat_roughness_anisotropy"), QStringLiteral("ca")},
        {QStringLiteral("coat_ior"), QStringLiteral("cior")},
        {QStringLiteral("coat_darkening"), QStringLiteral("cd")},
        // Subsurface
        {QStringLiteral("subsurface_weight"), QStringLiteral("ssw")},
        {QStringLiteral("subsurface_color"), QStringLiteral("ssc")},
        {QStringLiteral("subsurface_radius"), QStringLiteral("ssr")},
        {QStringLiteral("subsurface_scale"), QStringLiteral("sss")},
        {QStringLiteral("subsurface_thickness"), QStringLiteral("sst")},
        {QStringLiteral("subsurface_scatter_anisotropy"), QStringLiteral("ssa")},
        // Transmission
        {QStringLiteral("transmission_weight"), QStringLiteral("tw")},
        {QStringLiteral("transmission_color"), QStringLiteral("tc")},
        {QStringLiteral("transmission_depth"), QStringLiteral("td")},
        {QStringLiteral("transmission_scatter"), QStringLiteral("ts")},
        {QStringLiteral("transmission_scatter_anisotropy"), QStringLiteral("tsa")},
        {QStringLiteral("transmission_dispersion_scale"), QStringLiteral("tds")},
        // Fuzz
        {QStringLiteral("fuzz_weight"), QStringLiteral("fw")},
        {QStringLiteral("fuzz_color"), QStringLiteral("fc")},
        {QStringLiteral("fuzz_roughness"), QStringLiteral("fr")},
        // Thin Film
        {QStringLiteral("thin_film_weight"), QStringLiteral("tfw")},
        {QStringLiteral("thin_film_thickness"), QStringLiteral("tft")},
        {QStringLiteral("thin_film_ior"), QStringLiteral("tfi")},
        // Emission
        {QStringLiteral("emission_color"), QStringLiteral("ec")},
        {QStringLiteral("emission_luminance"), QStringLiteral("el")},
        {QStringLiteral("emission_mask"), QStringLiteral("em")},
        // FO4CS Extensions
        {QStringLiteral("glints_weight"), QStringLiteral("gw")},
        {QStringLiteral("retroreflection_weight"), QStringLiteral("rrw")},
        {QStringLiteral("retroreflection_roughness"), QStringLiteral("rrr")},
        {QStringLiteral("tint_mask"), QStringLiteral("tm")},
        {QStringLiteral("tint_mask_1"), QStringLiteral("tm1")},
        {QStringLiteral("tint_mask_2"), QStringLiteral("tm2")},
        {QStringLiteral("tint_mask_3"), QStringLiteral("tm3")},
        {QStringLiteral("tint_mask_4"), QStringLiteral("tm4")},
        {QStringLiteral("state_mask"), QStringLiteral("sm")},
        {QStringLiteral("surface_state_mask_1"), QStringLiteral("ssm1")},
        {QStringLiteral("surface_state_mask_2"), QStringLiteral("ssm2")},
        {QStringLiteral("surface_state_mask_3"), QStringLiteral("ssm3")},
        {QStringLiteral("surface_state_mask_4"), QStringLiteral("ssm4")},
        {QStringLiteral("foliage_sway"), QStringLiteral("fsw")},
        {QStringLiteral("foliage_branch"), QStringLiteral("fbr")},
        {QStringLiteral("foliage_flutter"), QStringLiteral("ffl")},
        {QStringLiteral("foliage_phase"), QStringLiteral("fph")},
        {QStringLiteral("layer_coverage"), QStringLiteral("lc")},
    };
    return kTokens;
}

QString parameterToken(const QString& paramName)
{
    const auto& map = canonicalParameterTokens();
    auto it = map.constFind(paramName);
    if (it != map.constEnd())
        return it.value();
    if (paramName.startsWith(QLatin1String("custom_"))) {
        QString clean = paramName.mid(7).toLower();
        clean.remove(QRegularExpression(QStringLiteral("[^a-z0-9_]")));
        if (!clean.isEmpty())
            return QStringLiteral("c_") + clean;
    }
    QString fallback = paramName.toLower();
    fallback.remove(QRegularExpression(QStringLiteral("[^a-z0-9]")));
    return fallback.isEmpty() ? QStringLiteral("ch") : fallback.left(4);
}

QString formatLabel(TextureWriter::DdsFormat format)
{
    switch (format) {
    case TextureWriter::DdsFormat::Bc1: return QStringLiteral("BC1");
    case TextureWriter::DdsFormat::Bc4: return QStringLiteral("BC4");
    case TextureWriter::DdsFormat::Bc5: return QStringLiteral("BC5");
    case TextureWriter::DdsFormat::Bc7: return QStringLiteral("BC7");
    case TextureWriter::DdsFormat::Bc7Srgb: return QStringLiteral("BC7 sRGB");
    case TextureWriter::DdsFormat::R8: return QStringLiteral("R8");
    case TextureWriter::DdsFormat::Rgba8: return QStringLiteral("RGBA8");
    case TextureWriter::DdsFormat::Rgba8Srgb: return QStringLiteral("RGBA8 sRGB");
    case TextureWriter::DdsFormat::Rgba8Dx10: return QStringLiteral("RGBA8");
    case TextureWriter::DdsFormat::Bgrx8: return QStringLiteral("BGRX8");
    }
    return QStringLiteral("BC7");
}

qint64 estimateDdsBytes(int width, int height, TextureWriter::DdsFormat format, bool generateMips)
{
    if (width <= 0 || height <= 0)
        return 0;
    const auto blockBytes = [format](int w, int h) -> qint64 {
        const qint64 bx = (qint64(w) + 3) / 4;
        const qint64 by = (qint64(h) + 3) / 4;
        switch (format) {
        case TextureWriter::DdsFormat::Bc1:
        case TextureWriter::DdsFormat::Bc4:
            return bx * by * 8;
        case TextureWriter::DdsFormat::Bc5:
        case TextureWriter::DdsFormat::Bc7:
        case TextureWriter::DdsFormat::Bc7Srgb:
            return bx * by * 16;
        case TextureWriter::DdsFormat::R8:
            return qint64(w) * qint64(h);
        default:
            return qint64(w) * qint64(h) * 4;
        }
    };
    qint64 total = 148; // DX10 DDS header
    int w = width;
    int h = height;
    while (true) {
        total += blockBytes(w, h);
        if (!generateMips || (w == 1 && h == 1))
            break;
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
    }
    return total;
}

PackPlan planPack(const QVector<PackInput>& inputs, const PackOptions& options)
{
    PackPlan plan;
    if (inputs.isEmpty())
        return plan;

    const QString baseName = options.baseName.trimmed().isEmpty()
        ? QStringLiteral("Material") : options.baseName.trimmed();

    QVector<bool> assigned(inputs.size(), false);
    QHash<QString, int> usedFileNames;

    // Reserve linked (pass-through) inputs first so they are never folded or bin-packed.
    QVector<int> linkedIndices;
    for (int i = 0; i < inputs.size(); ++i) {
        if (inputs[i].linked && !inputs[i].linkedRelativePath.trimmed().isEmpty()) {
            assigned[i] = true;
            linkedIndices.append(i);
        }
    }

    // 0. Source 2-style constant-channel auto-folding + grayscale sRGB detection.
    QVector<bool> grayscaleSrgb(inputs.size(), false);
    for (int i = 0; i < inputs.size(); ++i) {
        if (assigned[i]) continue;
        if (options.foldConstantChannels) {
            QJsonValue folded;
            if (detectConstantInput(inputs[i], &folded)) {
                plan.foldedConstants.insert(inputs[i].paramName, folded);
                assigned[i] = true;
                continue;
            }
        }
        // Monochrome sRGB color packs as 1 channel (BC4 or shared BC5/BC7 channel)
        // with swizzle "rrr"/"ggg" + srgb:true. Tolerance handles BC1/BC7/JPG chroma noise.
        if (options.grayscaleChromaThreshold > 0 && inputs[i].isSrgb && inputs[i].channels == 3) {
            const QImage srcImg = !inputs[i].imageOverride.isNull()
                ? inputs[i].imageOverride
                : (!inputs[i].sourcePath.isEmpty() ? TextureImage::load(inputs[i].sourcePath) : QImage());
            if (!srcImg.isNull()) {
                const QImage rgba = srcImg.convertToFormat(QImage::Format_ARGB32);
                const int thresh = options.grayscaleChromaThreshold;
                const qint64 totalPx = qint64(rgba.width()) * rgba.height();
                const qint64 maxOutliers = std::max<qint64>(0, totalPx / 200); // allow up to 0.5% noisy pixels
                qint64 outliers = 0;
                qint64 chromaSum = 0;
                for (int y = 0; y < rgba.height() && outliers <= maxOutliers; ++y) {
                    const QRgb* row = reinterpret_cast<const QRgb*>(rgba.constScanLine(y));
                    for (int x = 0; x < rgba.width(); ++x) {
                        const int r = qRed(row[x]), g = qGreen(row[x]), b = qBlue(row[x]);
                        const int dev = std::max({std::abs(r - g), std::abs(r - b), std::abs(g - b)});
                        chromaSum += dev;
                        if (dev > thresh) {
                            if (++outliers > maxOutliers) break;
                        }
                    }
                }
                const double meanChroma = totalPx > 0 ? double(chromaSum) / double(totalPx) : 0.0;
                if (outliers <= maxOutliers && meanChroma <= double(thresh) * 0.55)
                    grayscaleSrgb[i] = true;
            }
        }
    }

    auto registerOutput = [&](PackedTextureOutput out) {
        out.fileName = makeUniqueFileName(baseName, out.assignments, usedFileNames);
        out.relativePath = joinRelativePath(options.relativeTexturePrefix, out.fileName);
        bool forceUncompressed = false;
        bool outputMips = options.generateMips;
        for (const auto& a : out.assignments) {
            const QJsonObject& ts = inputs[a.inputIndex].compileSettings;
            if (ts.value(QStringLiteral("uncompressed")).toBool(false)) forceUncompressed = true;
            if (ts.value(QStringLiteral("noMips")).toBool(false)) outputMips = false;
        }
        if (forceUncompressed) {
            out.format = (out.format == TextureWriter::DdsFormat::Bc5 || out.format == TextureWriter::DdsFormat::Bc1)
                ? TextureWriter::DdsFormat::Rgba8Dx10
                : TextureWriter::uncompressedTwin(out.format);
        }
        out.estimatedBytes = estimateDdsBytes(out.width, out.height, out.format, outputMips);
        const int texIdx = plan.outputs.size();
        for (const auto& a : out.assignments) {
            plan.bindings.insert(a.paramName, TextureBinding{texIdx, a.dstSwizzle, a.srgbBinding});
            if (a.paramName == QLatin1String("specular_roughness")) {
                out.roughnessChannel = a.dstChannelOffset;
                out.hasRoughnessInR = (a.dstChannelOffset == 0);
            }
        }
        out.contentHash = computeOutputHash(out, inputs, options);
        if (!options.outputTextureDir.isEmpty() && !options.previousOutputHashes.isEmpty()) {
            const QString prevHash = options.previousOutputHashes.value(out.fileName);
            const QString fullPath = QDir(options.outputTextureDir).filePath(out.fileName);
            out.upToDate = (!prevHash.isEmpty() && prevHash == out.contentHash && QFileInfo::exists(fullPath));
        }
        plan.afterBytes += out.estimatedBytes;
        plan.outputs.append(std::move(out));
    };

    auto findMatchingScalar = [&](int w, int h, const QString& preferredParam = QString()) -> int {
        int bestIdx = -1;
        int bestPrio = 999999;
        for (int i = 0; i < inputs.size(); ++i) {
            if (assigned[i]) continue;
            const auto& in = inputs[i];
            if (in.channels != 1 || in.isSrgb || in.isNormal) continue;
            if (in.width != w || in.height != h) continue;
            if (!preferredParam.isEmpty() && in.paramName == preferredParam)
                return i;
            if (!preferredParam.isEmpty())
                continue;
            const int prio = linearChannelPriority(in.paramName);
            if (prio < bestPrio) {
                bestPrio = prio;
                bestIdx = i;
            }
        }
        return bestIdx;
    };

    // 1. sRGB color inputs (base_color, emission_color, subsurface_color, etc.)
    for (int i = 0; i < inputs.size(); ++i) {
        if (assigned[i] || !inputs[i].isSrgb || grayscaleSrgb[i])
            continue;
        const auto& in = inputs[i];
        PackedTextureOutput out;
        out.width = in.width;
        out.height = in.height;
        out.format = TextureWriter::DdsFormat::Bc7Srgb;
        out.assignments.append({i, in.paramName, parameterToken(in.paramName), 0, std::min(in.channels, 4),
                                channelLetters(0, std::min(in.channels, 4))});
        assigned[i] = true;

        // If 3-channel sRGB (RGB), check if Alpha can absorb a matching-resolution linear scalar.
        if (in.channels == 3) {
            int alphaIdx = -1;
            if (in.paramName == QLatin1String("base_color")) {
                // First preference: geometry_opacity if present.
                alphaIdx = findMatchingScalar(in.width, in.height, QStringLiteral("geometry_opacity"));
                // Otherwise, if Opaque and option enabled, absorb highest-priority lone linear channel (e.g. roughness).
                if (alphaIdx < 0 && options.opaqueBaseColor && options.packIntoOpaqueBaseColorAlpha) {
                    alphaIdx = findMatchingScalar(in.width, in.height);
                }
            } else if (in.paramName == QLatin1String("emission_color")) {
                alphaIdx = findMatchingScalar(in.width, in.height, QStringLiteral("emission_mask"));
            } else if (in.paramName == QLatin1String("subsurface_color")) {
                alphaIdx = findMatchingScalar(in.width, in.height, QStringLiteral("subsurface_weight"));
            }
            if (alphaIdx >= 0) {
                const auto& aIn = inputs[alphaIdx];
                out.assignments.append({alphaIdx, aIn.paramName, parameterToken(aIn.paramName), 3, 1, QStringLiteral("a")});
                assigned[alphaIdx] = true;
            }
        }
        registerOutput(std::move(out));
    }

    // 2. Normal maps (always RG with tangent-space renormalization mips; BC5 by default).
    for (int i = 0; i < inputs.size(); ++i) {
        if (assigned[i] || !inputs[i].isNormal)
            continue;
        const auto& in = inputs[i];
        PackedTextureOutput out;
        out.width = in.width;
        out.height = in.height;
        out.isNormalMap = true;
        out.format = TextureWriter::DdsFormat::Bc5;
        out.assignments.append({i, in.paramName, parameterToken(in.paramName), 0, 2, QStringLiteral("rg")});
        assigned[i] = true;

        const NormalPackMode effectiveNormalMode = (!options.packIntoNormalBA)
            ? NormalPackMode::PureBc5 : options.normalPackMode;
        if (effectiveNormalMode != NormalPackMode::PureBc5 && in.paramName == QLatin1String("geometry_normal")) {
            // Only Compact (AlwaysPack) packs geometry_height directly into Normal.B (shared BC7 RGB).
            // In Auto (SmartAuto), geometry_height / emission_mask / thin_film_thickness stay out of shared BC7 RGB.
            int bIdx = (effectiveNormalMode == NormalPackMode::AlwaysPack)
                ? findMatchingScalar(in.width, in.height, QStringLiteral("geometry_height")) : -1;
            int aIdx = (effectiveNormalMode == NormalPackMode::AlwaysPack)
                ? findMatchingScalar(in.width, in.height, QStringLiteral("curvature")) : -1;

            if (options.allowCrossSlotPacking) {
                static const char* kFallbackOrder[] = {
                    "ambient_occlusion",
                    "subsurface_weight",
                    "specular_roughness",
                    "base_metalness",
                    "specular_weight",
                    "porosity",
                    "emission_mask",
                    "coat_weight",
                    "coat_roughness",
                    "fuzz_weight",
                    "thin_film_weight",
                    "thin_film_thickness",
                    "glints_weight",
                };
                auto isNormalBForbiddenInAuto = [](const QString& pname) -> bool {
                    return pname == QLatin1String("geometry_height")
                        || pname == QLatin1String("emission_mask")
                        || pname == QLatin1String("thin_film_thickness");
                };
                QVector<int> remScalars;
                for (const char* pname : kFallbackOrder) {
                    const QString pstr = QLatin1String(pname);
                    if (effectiveNormalMode == NormalPackMode::SmartAuto && isNormalBForbiddenInAuto(pstr))
                        continue;
                    const int idx = findMatchingScalar(in.width, in.height, pstr);
                    if (idx >= 0 && idx != bIdx && idx != aIdx && !remScalars.contains(idx))
                        remScalars.append(idx);
                }
                for (int j = 0; j < inputs.size(); ++j) {
                    if (assigned[j] || j == bIdx || j == aIdx || remScalars.contains(j)) continue;
                    if (effectiveNormalMode == NormalPackMode::SmartAuto && isNormalBForbiddenInAuto(inputs[j].paramName))
                        continue;
                    if (inputs[j].channels == 1 && !inputs[j].isSrgb && !inputs[j].isNormal
                        && inputs[j].width == in.width && inputs[j].height == in.height)
                        remScalars.append(j);
                }

                if (effectiveNormalMode == NormalPackMode::AlwaysPack) {
                    for (int idx : remScalars) {
                        if (aIdx < 0) aIdx = idx;
                        else if (bIdx < 0) bIdx = idx;
                        else break;
                    }
                } else {
                    // SmartAuto:
                    // 1. Only absorb stray cross-slot scalars when remScalars.size() <= freeSlots
                    //    (so absorbing them actually eliminates an entire texture: e.g. 3 -> 2).
                    //    When 3-4 scalars remain, they pack cleanly into their own BC7 while N stays BC5.
                    // 2. On glossy/mirror surfaces (mean roughness < 0.25), keep N pure BC5 so sharp
                    //    specular highlights don't show BC7 normal quantization.
                    // 3. On high-frequency / fine-detail normal maps (e.g. clothing fabric weave,
                    //    stitching, ribbed armor where mean 4x4-block RG std >= 0.032), keep N pure BC5
                    //    so BC7 4-channel compression doesn't smear micro-detail (calibrated on 14 FO4 sets).
                    // 4. Put hard binary masks (e.g. metalness) into independent channel A, never B.
                    const int freeSlots = (aIdx < 0 ? 1 : 0) + (bIdx < 0 ? 1 : 0);
                    if (!remScalars.isEmpty() && remScalars.size() <= freeSlots) {
                        auto sampleScalarStats = [&](int idx, double* outMean, bool* outHardBinary) {
                            *outMean = 0.5;
                            *outHardBinary = false;
                            if (idx < 0 || idx >= inputs.size()) return;
                            const PackInput& si = inputs[idx];
                            QImage img = si.imageOverride.isNull()
                                ? TextureImage::load(si.sourcePath, QString())
                                : si.imageOverride;
                            if (img.isNull()) return;
                            if (img.format() != QImage::Format_ARGB32)
                                img = img.convertToFormat(QImage::Format_ARGB32);
                            const int ch = channelIndexFromChar(si.sourceSwizzle.isEmpty() ? QLatin1Char('r') : si.sourceSwizzle.at(0));
                            const int stepY = std::max(1, img.height() / 64);
                            const int stepX = std::max(1, img.width() / 64);
                            double sum = 0.0;
                            int total = 0, dark = 0, bright = 0;
                            for (int y = 0; y < img.height(); y += stepY) {
                                const auto* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
                                for (int x = 0; x < img.width(); x += stepX) {
                                    const int v = readPixelChannel(row[x], ch);
                                    sum += v / 255.0;
                                    if (v <= 15) ++dark;
                                    else if (v >= 240) ++bright;
                                    ++total;
                                }
                            }
                            if (total > 0) {
                                *outMean = sum / double(total);
                                const double fracDark = double(dark) / double(total);
                                const double fracBright = double(bright) / double(total);
                                *outHardBinary = ((fracDark + fracBright) >= 0.85 && fracDark >= 0.01 && fracBright >= 0.01);
                            }
                        };

                        auto sampleNormalBlockDetail = [&](int normalIdx) -> double {
                            if (normalIdx < 0 || normalIdx >= inputs.size()) return 0.0;
                            const PackInput& ni = inputs[normalIdx];
                            QImage img = ni.imageOverride.isNull()
                                ? TextureImage::load(ni.sourcePath, QString())
                                : ni.imageOverride;
                            if (img.isNull() || img.width() < 4 || img.height() < 4) return 0.0;
                            if (img.format() != QImage::Format_ARGB32)
                                img = img.convertToFormat(QImage::Format_ARGB32);
                            const int blocksX = img.width() / 4;
                            const int blocksY = img.height() / 4;
                            const int stepBX = std::max(1, blocksX / 64);
                            const int stepBY = std::max(1, blocksY / 64);
                            double stdSum = 0.0;
                            int sampled = 0;
                            for (int by = 0; by < blocksY; by += stepBY) {
                                const QRgb* rows[4] = {
                                    reinterpret_cast<const QRgb*>(img.constScanLine(by * 4 + 0)),
                                    reinterpret_cast<const QRgb*>(img.constScanLine(by * 4 + 1)),
                                    reinterpret_cast<const QRgb*>(img.constScanLine(by * 4 + 2)),
                                    reinterpret_cast<const QRgb*>(img.constScanLine(by * 4 + 3)),
                                };
                                for (int bx = 0; bx < blocksX; bx += stepBX) {
                                    double sumR = 0.0, sumR2 = 0.0, sumG = 0.0, sumG2 = 0.0;
                                    for (int py = 0; py < 4; ++py) {
                                        for (int px = 0; px < 4; ++px) {
                                            const QRgb c = rows[py][bx * 4 + px];
                                            const double r = qRed(c) / 255.0;
                                            const double g = qGreen(c) / 255.0;
                                            sumR += r; sumR2 += r * r;
                                            sumG += g; sumG2 += g * g;
                                        }
                                    }
                                    const double varR = std::max(0.0, sumR2 / 16.0 - (sumR / 16.0) * (sumR / 16.0));
                                    const double varG = std::max(0.0, sumG2 / 16.0 - (sumG / 16.0) * (sumG / 16.0));
                                    stdSum += std::sqrt(varR + varG);
                                    ++sampled;
                                }
                            }
                            return sampled > 0 ? (stdSum / double(sampled)) : 0.0;
                        };

                        bool glossySurface = false;
                        for (int j = 0; j < inputs.size(); ++j) {
                            if (inputs[j].paramName == QLatin1String("specular_roughness")) {
                                double rMean = 0.5; bool rBin = false;
                                sampleScalarStats(j, &rMean, &rBin);
                                if (rMean < 0.25) glossySurface = true;
                                break;
                            }
                        }

                        const double normalBlockDetail = sampleNormalBlockDetail(i);
                        const bool highDetailNormal = (normalBlockDetail >= 0.032);

                        if (glossySurface || highDetailNormal) {
                            // Protect fine-detail or glossy normal as pure BC5 (do not even pack curvature into A).
                            aIdx = -1;
                            bIdx = -1;
                        } else {
                            if (remScalars.size() == 1) {
                                const int idx = remScalars[0];
                                if (aIdx < 0) aIdx = idx;
                                else if (bIdx < 0) {
                                    double m = 0.5; bool bin = false;
                                    sampleScalarStats(idx, &m, &bin);
                                    if (!bin) bIdx = idx;
                                }
                            } else if (remScalars.size() == 2 && aIdx < 0 && bIdx < 0) {
                                double m0 = 0.5, m1 = 0.5;
                                bool bin0 = false, bin1 = false;
                                sampleScalarStats(remScalars[0], &m0, &bin0);
                                sampleScalarStats(remScalars[1], &m1, &bin1);
                                if (!(bin0 && bin1)) {
                                    // Put binary/sharper map in independent A, smoother map in B.
                                    if (bin0 && !bin1) {
                                        aIdx = remScalars[0];
                                        bIdx = remScalars[1];
                                    } else {
                                        bIdx = remScalars[0];
                                        aIdx = remScalars[1];
                                    }
                                }
                            }
                        }
                    }
                }
            }

            if (bIdx >= 0) {
                const auto& bIn = inputs[bIdx];
                out.assignments.append({bIdx, bIn.paramName, parameterToken(bIn.paramName), 2, 1, QStringLiteral("b")});
                if (bIn.paramName == QLatin1String("specular_roughness")) {
                    out.hasRoughnessInR = true;
                    out.roughnessChannel = 2;
                }
                assigned[bIdx] = true;
                out.format = TextureWriter::DdsFormat::Bc7;
            }
            if (aIdx >= 0) {
                const auto& aIn = inputs[aIdx];
                out.assignments.append({aIdx, aIn.paramName, parameterToken(aIn.paramName), 3, 1, QStringLiteral("a")});
                if (aIn.paramName == QLatin1String("specular_roughness")) {
                    out.hasRoughnessInR = true;
                    out.roughnessChannel = 3;
                }
                assigned[aIdx] = true;
                out.format = TextureWriter::DdsFormat::Bc7;
            }
        }
        registerOutput(std::move(out));
    }

    // 3. Remaining linear inputs — bucketed by (width, height), sorted by channel count desc then priority.
    struct ResKey {
        int w = 0;
        int h = 0;
        bool operator==(const ResKey& o) const { return w == o.w && h == o.h; }
    };
    QVector<ResKey> buckets;
    QVector<QVector<int>> bucketInputs;
    for (int i = 0; i < inputs.size(); ++i) {
        if (assigned[i]) continue;
        ResKey key{inputs[i].width, inputs[i].height};
        int bIdx = -1;
        for (int b = 0; b < buckets.size(); ++b) {
            if (buckets[b] == key) { bIdx = b; break; }
        }
        if (bIdx < 0) {
            bIdx = buckets.size();
            buckets.append(key);
            bucketInputs.append(QVector<int>{});
        }
        bucketInputs[bIdx].append(i);
    }

    for (int b = 0; b < buckets.size(); ++b) {
        auto& list = bucketInputs[b];
        std::sort(list.begin(), list.end(), [&](int a, int bIdx) {
            const int chA = grayscaleSrgb[a] ? 1 : inputs[a].channels;
            const int chB = grayscaleSrgb[bIdx] ? 1 : inputs[bIdx].channels;
            if (chA != chB)
                return chA > chB;
            if (grayscaleSrgb[a] != grayscaleSrgb[bIdx])
                return grayscaleSrgb[a];
            return linearChannelPriority(inputs[a].paramName) < linearChannelPriority(inputs[bIdx].paramName);
        });

        struct Bin {
            int used = 0;
            int maxChannels = 4; // 2 = BC5/BC4 bleed-free bin; 4 = BC7 bin
            QVector<PackedChannelAssignment> assignments;
        };
        QVector<Bin> bins;

        const NormalPackMode effectiveProfile = (!options.packIntoNormalBA)
            ? NormalPackMode::PureBc5 : options.normalPackMode;
        const bool isolateBleedSensitive = (effectiveProfile != NormalPackMode::AlwaysPack);
        auto isBleedSensitive = [](const QString& pname) -> bool {
            return pname == QLatin1String("geometry_height")
                || pname == QLatin1String("emission_mask")
                || pname == QLatin1String("thin_film_thickness")
                || pname == QLatin1String("base_metalness");
        };

        // Partition 1-channel bleed-sensitive scalars out of shared BC7 RGB when Quality or Auto is active:
        // - In BC4/BC5 (<= 2 channels), every channel has its own independent block (zero cross-channel bleed).
        // - In a 4-channel BC7 bin, slot 3 (A) has an independent alpha plane, so 1 sensitive scalar can ride in A
        //   when 3 smooth scalars already fill RGB. Otherwise sensitive scalars pack into bleed-free BC5/BC4 bins.
        QVector<int> normalOrder;
        QVector<int> sensitiveScalars;
        for (int idx : list) {
            const bool isMono = grayscaleSrgb[idx];
            const int ch = isMono ? 1 : std::clamp(inputs[idx].channels, 1, 4);
            if (isolateBleedSensitive && !isMono && ch == 1 && isBleedSensitive(inputs[idx].paramName))
                sensitiveScalars.append(idx);
            else
                normalOrder.append(idx);
        }

        auto appendToBin = [&](Bin& bin, int idx) {
            const auto& in = inputs[idx];
            const bool isMono = grayscaleSrgb[idx];
            const int ch = isMono ? 1 : std::clamp(in.channels, 1, 4);
            const QString rawSwiz = channelLetters(bin.used, ch);
            const QString swiz = isMono ? QString(3, rawSwiz.at(0)) : rawSwiz;
            bin.assignments.append({idx, in.paramName, parameterToken(in.paramName),
                                    bin.used, ch, swiz, isMono});
            bin.used += ch;
            assigned[idx] = true;
        };

        for (int idx : normalOrder) {
            const bool isMono = grayscaleSrgb[idx];
            const int ch = isMono ? 1 : std::clamp(inputs[idx].channels, 1, 4);
            int targetBin = -1;
            if (options.allowCrossSlotPacking) {
                for (int bi = 0; bi < bins.size(); ++bi) {
                    if (bins[bi].used + ch <= bins[bi].maxChannels) {
                        targetBin = bi;
                        break;
                    }
                }
            }
            if (targetBin < 0) {
                targetBin = bins.size();
                bins.append(Bin{});
            }
            appendToBin(bins[targetBin], idx);
        }

        for (int idx : sensitiveScalars) {
            int targetBin = -1;
            if (options.allowCrossSlotPacking) {
                // 1. Prefer an existing 3-channel bin so this sensitive scalar takes BC7's independent Alpha (slot 3).
                for (int bi = 0; bi < bins.size(); ++bi) {
                    if (bins[bi].used == 3 && bins[bi].maxChannels == 4) {
                        targetBin = bi;
                        break;
                    }
                }
                // 2. Otherwise pair into a bleed-free 2-channel BC5 bin (never upgrading a 2-ch bin to 3-ch BC7 RGB).
                if (targetBin < 0) {
                    for (int bi = 0; bi < bins.size(); ++bi) {
                        if (bins[bi].used == 1) {
                            targetBin = bi;
                            bins[bi].maxChannels = 2; // Lock as BC5 so no 3rd channel forces BC7 RGB sharing
                            break;
                        }
                    }
                }
            }
            if (targetBin < 0) {
                targetBin = bins.size();
                Bin bNew;
                bNew.maxChannels = 2; // Bleed-free BC4 / BC5 bin
                bins.append(bNew);
            }
            appendToBin(bins[targetBin], idx);
        }

        // In Compact (AlwaysPack) mode, if a 4-channel BC7 bin has a sensitive scalar in R/G/B, swap it into A (slot 3).
        if (!isolateBleedSensitive) {
            for (auto& bin : bins) {
                if (bin.used == 4 && bin.assignments.size() == 4) {
                    int sensPos = -1;
                    for (int k = 0; k < 3; ++k) {
                        if (isBleedSensitive(bin.assignments[k].paramName) && !bin.assignments[k].srgbBinding) {
                            sensPos = k;
                            break;
                        }
                    }
                    if (sensPos >= 0 && !isBleedSensitive(bin.assignments[3].paramName)) {
                        std::swap(bin.assignments[sensPos], bin.assignments[3]);
                        for (int k = 0; k < 4; ++k) {
                            bin.assignments[k].dstChannelOffset = k;
                            const QString rawSwiz = channelLetters(k, 1);
                            bin.assignments[k].dstSwizzle = bin.assignments[k].srgbBinding
                                ? QString(3, rawSwiz.at(0)) : rawSwiz;
                        }
                    }
                }
            }
        }

        for (auto& bin : bins) {
            PackedTextureOutput out;
            out.width = buckets[b].w;
            out.height = buckets[b].h;
            if (bin.used == 1)
                out.format = TextureWriter::DdsFormat::Bc4;
            else if (bin.used == 2)
                out.format = TextureWriter::DdsFormat::Bc5;
            else
                out.format = TextureWriter::DdsFormat::Bc7;
            out.assignments = std::move(bin.assignments);
            registerOutput(std::move(out));
        }
    }

    // Append linked pass-through DDS references (deduplicated by relativePath, 0 new VRAM/encoding).
    QHash<QString, int> linkedPathToTexIdx;
    for (int idx : linkedIndices) {
        const auto& in = inputs[idx];
        const QString rel = QDir::fromNativeSeparators(in.linkedRelativePath.trimmed());
        const QString key = rel.toLower();
        int texIdx = linkedPathToTexIdx.value(key, -1);
        if (texIdx < 0) {
            PackedTextureOutput out;
            out.fileName = QFileInfo(rel).fileName();
            out.relativePath = rel;
            out.width = in.width;
            out.height = in.height;
            out.linked = true;
            out.upToDate = true;
            out.estimatedBytes = 0;
            texIdx = plan.outputs.size();
            plan.outputs.append(std::move(out));
            linkedPathToTexIdx.insert(key, texIdx);
        }
        const QString swz = in.sourceSwizzle.trimmed().isEmpty()
            ? channelLetters(0, std::clamp(in.channels, 1, 4))
            : in.sourceSwizzle.trimmed().toLower();
        const bool srgbBind = (in.channels == 1 && in.isSrgb);
        plan.outputs[texIdx].assignments.append({idx, in.paramName, parameterToken(in.paramName),
                                                 0, std::clamp(in.channels, 1, 4), swz, srgbBind});
        plan.bindings.insert(in.paramName, {texIdx, swz, srgbBind});
    }

    return plan;
}

bool executePack(const PackPlan& plan,
                 const QVector<PackInput>& inputs,
                 const PackOptions& options,
                 QString* error)
{
    return executePack(plan, inputs, options, {}, nullptr, nullptr, error);
}

bool executePack(const PackPlan& plan,
                 const QVector<PackInput>& inputs,
                 const PackOptions& options,
                 const QStringList& previousCompiledFiles,
                 QStringList* outRemovedStaleFiles,
                 int* outSkippedCount,
                 QString* error)
{
    if (options.outputTextureDir.trimmed().isEmpty()) {
        if (error) *error = QStringLiteral("Output texture directory is empty.");
        return false;
    }
    QDir outDir(options.outputTextureDir);
    if (!outDir.exists() && !outDir.mkpath(QStringLiteral("."))) {
        if (error) *error = QStringLiteral("Failed to create output directory: %1").arg(options.outputTextureDir);
        return false;
    }

    int skipped = 0;
    bool anyToEncode = false;
    for (const auto& out : plan.outputs) {
        if (out.upToDate) ++skipped;
        else anyToEncode = true;
    }
    if (outSkippedCount) *outSkippedCount = skipped;

    if (anyToEncode) {
        // Load unique source images once.
        QHash<int, QImage> loaded;
        QImage normalForToksvig;
        for (int i = 0; i < inputs.size(); ++i) {
            if (inputs[i].linked) continue;
            // Only load inputs actually referenced by a non-upToDate output (or Toksvig normal).
            bool needed = (inputs[i].isNormal && inputs[i].paramName == QLatin1String("geometry_normal") && options.toksvigRoughnessMips);
            for (const auto& out : plan.outputs) {
                if (out.upToDate) continue;
                for (const auto& a : out.assignments)
                    if (a.inputIndex == i) { needed = true; break; }
                if (needed) break;
            }
            if (!needed) continue;
            QString loadErr;
            QImage img = loadInputImage(inputs[i], QString(), &loadErr);
            if (img.isNull()) {
                if (error) *error = loadErr;
                return false;
            }
            if (inputs[i].isNormal && inputs[i].paramName == QLatin1String("geometry_normal"))
                normalForToksvig = img;
            loaded.insert(i, std::move(img));
        }

        // Encode independent DDS outputs in parallel across CPU cores.
        std::vector<std::future<QString>> tasks;
        for (const auto& out : plan.outputs) {
            if (out.upToDate)
                continue;
            QImage composite(out.width, out.height, QImage::Format_ARGB32);
            composite.fill(out.isNormalMap ? qRgba(128, 128, 255, 255) : qRgba(0, 0, 0, 255));

            for (const auto& a : out.assignments) {
                const PackInput& in = inputs[a.inputIndex];
                QImage src = loaded.value(a.inputIndex);
                if (src.width() != out.width || src.height() != out.height) {
                    const QImage srcArgb = (src.format() == QImage::Format_ARGB32) ? src : src.convertToFormat(QImage::Format_ARGB32);
                    QImage scaled(out.width, out.height, QImage::Format_ARGB32);
                    const float sx = float(srcArgb.width()) / float(std::max(1, out.width));
                    const float sy = float(srcArgb.height()) / float(std::max(1, out.height));
                    for (int y = 0; y < out.height; ++y) {
                        const float fy = (y + 0.5f) * sy - 0.5f;
                        const int y0 = std::clamp(int(std::floor(fy)), 0, srcArgb.height() - 1);
                        const int y1 = std::clamp(y0 + 1, 0, srcArgb.height() - 1);
                        const float wy = std::clamp(fy - float(y0), 0.0f, 1.0f);
                        const auto* r0 = reinterpret_cast<const QRgb*>(srcArgb.constScanLine(y0));
                        const auto* r1 = reinterpret_cast<const QRgb*>(srcArgb.constScanLine(y1));
                        auto* dst = reinterpret_cast<QRgb*>(scaled.scanLine(y));
                        for (int x = 0; x < out.width; ++x) {
                            const float fx = (x + 0.5f) * sx - 0.5f;
                            const int x0 = std::clamp(int(std::floor(fx)), 0, srcArgb.width() - 1);
                            const int x1 = std::clamp(x0 + 1, 0, srcArgb.width() - 1);
                            const float wx = std::clamp(fx - float(x0), 0.0f, 1.0f);
                            auto lerpCh = [&](int c00, int c10, int c01, int c11) -> int {
                                const float top = c00 * (1.0f - wx) + c10 * wx;
                                const float bot = c01 * (1.0f - wx) + c11 * wx;
                                return std::clamp(int(std::lround(top * (1.0f - wy) + bot * wy)), 0, 255);
                            };
                            dst[x] = qRgba(
                                lerpCh(qRed(r0[x0]), qRed(r0[x1]), qRed(r1[x0]), qRed(r1[x1])),
                                lerpCh(qGreen(r0[x0]), qGreen(r0[x1]), qGreen(r1[x0]), qGreen(r1[x1])),
                                lerpCh(qBlue(r0[x0]), qBlue(r0[x1]), qBlue(r1[x0]), qBlue(r1[x1])),
                                lerpCh(qAlpha(r0[x0]), qAlpha(r0[x1]), qAlpha(r1[x0]), qAlpha(r1[x1])));
                        }
                    }
                    src = std::move(scaled);
                }

                // Apply per-input Texture Settings adjustments (flipGreen, brightnessScale, brightnessOffset, saturation, invert).
                const QJsonObject& ts = in.compileSettings;
                const bool flipGreen = in.isNormal && ts.value(QStringLiteral("flipGreen")).toBool(false);
                const double bScale = ts.value(QStringLiteral("brightnessScale")).toDouble(1.0);
                const double bOffset = ts.value(QStringLiteral("brightnessOffset")).toDouble(0.0);
                const double sat = ts.value(QStringLiteral("saturation")).toDouble(1.0);
                const double hueDeg = ts.value(QStringLiteral("hueShift")).toDouble(0.0);
                const bool invert = ts.value(QStringLiteral("invert")).toBool(false);
                const bool hasHue = in.isSrgb && std::abs(hueDeg) > 1e-4;
                const bool hasAdj = flipGreen || invert || std::abs(bScale - 1.0) > 1e-4
                    || std::abs(bOffset) > 1e-4 || (in.isSrgb && std::abs(sat - 1.0) > 1e-4) || hasHue;
                if (hasAdj) {
                    const double hueRad = hueDeg * (3.14159265358979323846 / 180.0);
                    const double cosH = std::cos(hueRad);
                    const double sinH = std::sin(hueRad);
                    const double kThird = 1.0 / 3.0;
                    const double kSqrt3 = std::sqrt(kThird);
                    if (src.format() != QImage::Format_ARGB32) src = src.convertToFormat(QImage::Format_ARGB32);
                    for (int y = 0; y < src.height(); ++y) {
                        auto* row = reinterpret_cast<QRgb*>(src.scanLine(y));
                        for (int x = 0; x < src.width(); ++x) {
                            double r = qRed(row[x]) / 255.0;
                            double g = qGreen(row[x]) / 255.0;
                            double b = qBlue(row[x]) / 255.0;
                            double aVal = qAlpha(row[x]) / 255.0;
                            if (flipGreen) g = 1.0 - g;
                            if (invert) { r = 1.0 - r; g = 1.0 - g; b = 1.0 - b; aVal = 1.0 - aVal; }
                            if (std::abs(bScale - 1.0) > 1e-4 || std::abs(bOffset) > 1e-4) {
                                r = r * bScale + bOffset;
                                g = g * bScale + bOffset;
                                b = b * bScale + bOffset;
                                aVal = aVal * bScale + bOffset;
                            }
                            if (in.isSrgb && std::abs(sat - 1.0) > 1e-4) {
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
                            row[x] = qRgba(
                                std::clamp(int(std::lround(r * 255.0)), 0, 255),
                                std::clamp(int(std::lround(g * 255.0)), 0, 255),
                                std::clamp(int(std::lround(b * 255.0)), 0, 255),
                                std::clamp(int(std::lround(aVal * 255.0)), 0, 255));
                        }
                    }
                }

                const QString srcSwiz = in.sourceSwizzle.isEmpty()
                    ? channelLetters(0, a.dstChannelCount)
                    : in.sourceSwizzle;

                for (int y = 0; y < out.height; ++y) {
                    const auto* srcRow = reinterpret_cast<const QRgb*>(src.constScanLine(y));
                    auto* dstRow = reinterpret_cast<QRgb*>(composite.scanLine(y));
                    for (int x = 0; x < out.width; ++x) {
                        const QRgb spx = srcRow[x];
                        QRgb dpx = dstRow[x];
                        if (a.srgbBinding && a.dstChannelCount == 1) {
                            // Average out any faint R/G/B compression tint via Rec.709 luminance.
                            const int lum = std::clamp(int(0.2126 * qRed(spx) + 0.7152 * qGreen(spx) + 0.0722 * qBlue(spx) + 0.5), 0, 255);
                            writePixelChannel(dpx, a.dstChannelOffset, lum);
                        } else {
                            for (int c = 0; c < a.dstChannelCount; ++c) {
                                const int srcCh = (c < srcSwiz.size()) ? channelIndexFromChar(srcSwiz.at(c)) : 0;
                                const int val = readPixelChannel(spx, srcCh);
                                writePixelChannel(dpx, a.dstChannelOffset + c, val);
                            }
                        }
                        dstRow[x] = dpx;
                    }
                }
            }

            const QString fullPath = outDir.filePath(out.fileName);
            int roughCh = -1;
            for (const auto& a : out.assignments) {
                if (a.paramName == QLatin1String("specular_roughness")) {
                    roughCh = a.dstChannelOffset;
                    break;
                }
            }
            const QImage toksvig = (options.toksvigRoughnessMips && roughCh >= 0 && !normalForToksvig.isNull())
                ? normalForToksvig : QImage();
            const TextureWriter::DdsFormat fmt = out.format;
            const bool isSrgbOut = (fmt == TextureWriter::DdsFormat::Bc7Srgb || fmt == TextureWriter::DdsFormat::Rgba8Srgb);
            TextureWriter::DdsWriteOptions writeOpts;
            writeOpts.generateMips = options.generateMips;
            writeOpts.mipFilter = isSrgbOut ? QStringLiteral("Nice") : QStringLiteral("Box");
            writeOpts.normalMapMips = out.isNormalMap;
            writeOpts.toksvigRoughnessChannel = (roughCh >= 0) ? roughCh : 0;
            writeOpts.toksvigNormal = toksvig;
            for (const auto& a : out.assignments) {
                const QJsonObject& ts = inputs[a.inputIndex].compileSettings;
                if (ts.value(QStringLiteral("noMips")).toBool(false)) writeOpts.generateMips = false;
                if (ts.contains(QStringLiteral("mipFilter"))) writeOpts.mipFilter = ts.value(QStringLiteral("mipFilter")).toString(writeOpts.mipFilter);
                if (ts.contains(QStringLiteral("mipFilterStrength"))) writeOpts.mipFilterStrength = float(ts.value(QStringLiteral("mipFilterStrength")).toDouble(0.5));
                if (ts.value(QStringLiteral("clampU")).toBool(false)) writeOpts.clampU = true;
                if (ts.value(QStringLiteral("clampV")).toBool(false)) writeOpts.clampV = true;
                if (ts.contains(QStringLiteral("encodingQuality"))) writeOpts.encodingQuality = ts.value(QStringLiteral("encodingQuality")).toString(QStringLiteral("Normal"));
            }
            tasks.push_back(std::async(std::launch::async, [composite = std::move(composite), fullPath, fmt, writeOpts]() -> QString {
                QString saveErr;
                if (!TextureWriter::saveDds(composite, fullPath, fmt, writeOpts, &saveErr))
                    return QStringLiteral("Failed to write %1: %2").arg(fullPath, saveErr);
                return QString();
            }));
        }

        for (auto& fut : tasks) {
            const QString taskErr = fut.get();
            if (!taskErr.isEmpty()) {
                if (error) *error = taskErr;
                return false;
            }
        }
    }

    // Source 2-style stale-output cleanup: remove any previously compiled DDS no longer in plan.
    if (!previousCompiledFiles.isEmpty()) {
        QSet<QString> currentNames;
        for (const auto& out : plan.outputs)
            currentNames.insert(out.fileName.toLower());
        for (const QString& prev : previousCompiledFiles) {
            if (prev.trimmed().isEmpty()) continue;
            if (!currentNames.contains(prev.toLower())) {
                const QString stalePath = outDir.filePath(prev);
                if (QFileInfo::exists(stalePath) && QFile::remove(stalePath)) {
                    if (outRemovedStaleFiles) outRemovedStaleFiles->append(prev);
                }
            }
        }
    }

    return true;
}

QVector<PackInput> extractInputsFromDocument(const Pbr::MaterialDocument& doc,
                                             const QString& textureRoot,
                                             qint64* outBeforeBytes)
{
    QVector<PackInput> result;
    QSet<QString> countedFiles;
    qint64 beforeBytes = 0;

    auto inspectSlot = [&](const QString& key, int& w, int& h, QString& resolvedPath) -> Pbr::TextureSlotState {
        w = 0;
        h = 0;
        resolvedPath.clear();
        Pbr::TextureSlotState slot = doc.textureSlot(QStringLiteral("UV0"), key);
        if (!slot.enabled)
            return {};
        if (!slot.path.trimmed().isEmpty()) {
            resolvedPath = TextureImage::resolvePath(slot.path, textureRoot);
            if (!resolvedPath.isEmpty()) {
                const TextureImage::Diagnostics info = TextureImage::inspect(slot.path, textureRoot);
                if (info.valid) {
                    w = info.width;
                    h = info.height;
                    if (!countedFiles.contains(resolvedPath)) {
                        countedFiles.insert(resolvedPath);
                        beforeBytes += info.fileSize;
                    }
                }
            }
        }
        return slot;
    };

    // Helper: resolve a single channel (checking swapR/G/B/A first so .pbrmsrc loose PNGs work seamlessly!).
    auto appendChannelInput = [&](const Pbr::TextureSlotState& slot,
                                  const QString& slotResolved, int slotW, int slotH,
                                  const QString& swapKey, const QString& paramName,
                                  const QString& defaultSwiz, int chCount, bool isSrgb, bool isNormal) {
        const QJsonObject ts = slot.values.value(QStringLiteral("texSettings_") + paramName).toObject();
        const int maxRes = ts.value(QStringLiteral("maxResolution")).toInt(0);
        auto clampDims = [maxRes](int& w, int& h) {
            if (maxRes > 0 && (w > maxRes || h > maxRes)) {
                const double scale = double(maxRes) / double(std::max(w, h));
                w = std::max(1, int(std::lround(w * scale)));
                h = std::max(1, int(std::lround(h * scale)));
            }
        };
        const QString ek = paramName + QStringLiteral("_enabled");
        if (slot.values.contains(ek) && !slot.values.value(ek).toBool(true))
            return;
        const QJsonObject link = slot.values.value(QStringLiteral("link_") + paramName).toObject();
        QString linkRel = link.value(QStringLiteral("relativePath")).toString().trimmed();
        QString linkPath = link.value(QStringLiteral("path")).toString().trimmed();
        QString linkSwz = link.value(QStringLiteral("swizzle")).toString(defaultSwiz).toLower();
        bool linkSrgb = link.value(QStringLiteral("srgb")).toBool(isSrgb);
        const QString sourcePbrmRaw = link.value(QStringLiteral("sourcePbrm")).toString().trimmed();
        QString sourcePbrmRel = QDir::fromNativeSeparators(link.value(QStringLiteral("sourcePbrmRelative")).toString().trimmed());
        if (sourcePbrmRel.isEmpty() && !sourcePbrmRaw.isEmpty()) {
            const QString normRaw = QDir::fromNativeSeparators(sourcePbrmRaw);
            const int mIdx = normRaw.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
            if (mIdx > 0) sourcePbrmRel = normRaw.mid(mIdx + 11);
        }
        // Resolve sourcePbrm portably: exact path first, then closest Materials/<sourcePbrmRelative>
        // walking up from textureRoot, across direct mod subfolders (workspace), and configured mod folders.
        QString sourcePbrm = sourcePbrmRaw;
        if ((sourcePbrm.isEmpty() || !QFileInfo::exists(sourcePbrm)) && !sourcePbrmRel.isEmpty()) {
            QStringList modRoots;
            auto pushRoot = [&](const QString& d) {
                const QString c = QDir::cleanPath(d);
                if (!c.isEmpty() && !modRoots.contains(c, Qt::CaseInsensitive))
                    modRoots.append(c);
            };
            if (!textureRoot.isEmpty()) {
                QDir cur(textureRoot);
                for (int up = 0; up < 4; ++up) {
                    pushRoot(cur.absolutePath());
                    if (!cur.cdUp()) break;
                }
                // Also check direct mod subfolders if textureRoot is a multi-mod Workspace root.
                const QDir ws(textureRoot);
                for (const QFileInfo& sub : ws.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
                    pushRoot(sub.absoluteFilePath());
            }
            {
                QSettings settings;
                auto pushSourceRoot = [&](const QString& rawDir) {
                    const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(rawDir.trimmed()));
                    if (clean.isEmpty() || !QDir(clean).exists()) return;
                    QDir d(clean);
                    if (d.dirName().compare(QStringLiteral("Textures"), Qt::CaseInsensitive) == 0)
                        d.cdUp();
                    pushRoot(d.absolutePath());
                    for (const QFileInfo& sub : d.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
                        pushRoot(sub.absoluteFilePath());
                };
                for (const QString& wsDir : settings.value(QStringLiteral("Browser/workspaceFolders")).toStringList())
                    pushSourceRoot(wsDir);
                for (const QString& modDir : settings.value(QStringLiteral("TextureSources/modFolders")).toStringList())
                    pushSourceRoot(modDir);
                pushSourceRoot(settings.value(QStringLiteral("TextureSources/fallout4Textures")).toString());
            }
            for (const QString& mr : modRoots) {
                const QString cand = QDir::cleanPath(QDir(mr).filePath(QStringLiteral("Materials/") + sourcePbrmRel));
                if (QFileInfo::exists(cand)) { sourcePbrm = cand; break; }
            }
        }
        // Live-resolve material-level link from sourcePbrm at compile time so repacking the base
        // material (Quality / Auto / Compact or changed channels) never leaves stale DDS/swizzle refs.
        if (!sourcePbrm.isEmpty()) {
            QFile pf(sourcePbrm);
            if (pf.open(QIODevice::ReadOnly)) {
                const QByteArray raw = pf.readAll();
                if (raw.size() >= 12 && raw.left(4) == "PBRM") {
                    quint32 ver = 0, sz = 0;
                    std::memcpy(&ver, raw.constData() + 4, 4);
                    std::memcpy(&sz, raw.constData() + 8, 4);
                    if (ver == 7 && qint64(12) + qint64(sz) <= raw.size()) {
                        const QJsonObject root = QJsonDocument::fromJson(raw.mid(12, int(sz))).object();
                        const QJsonArray textures = root.value(QStringLiteral("textures")).toArray();
                        const QJsonObject pInputs = root.value(QStringLiteral("inputs")).toObject();
                        const QJsonValue entry = pInputs.value(paramName);
                        if (entry.isObject()) {
                            const QJsonObject bind = entry.toObject();
                            const int texIdx = bind.value(QStringLiteral("tex")).toInt(-1);
                            if (texIdx >= 0 && texIdx < textures.size()) {
                                linkRel = QDir::fromNativeSeparators(textures.at(texIdx).toString().trimmed());
                                linkSwz = bind.value(QStringLiteral("swizzle")).toString(defaultSwiz).toLower();
                                linkSrgb = bind.value(QStringLiteral("srgb")).toBool(isSrgb);
                                const QString normPbrm = QDir::fromNativeSeparators(sourcePbrm);
                                const int mIdx = normPbrm.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
                                if (mIdx > 0)
                                    linkPath = QDir::cleanPath(normPbrm.left(mIdx) + QStringLiteral("/Textures/") + linkRel);
                                else
                                    linkPath = QDir::cleanPath(QFileInfo(sourcePbrm).absoluteDir().filePath(linkRel));
                            }
                        }
                    }
                }
            }
        }
        if (!link.isEmpty() && !linkRel.isEmpty()) {
            int lw = 0, lh = 0;
            if (!linkPath.isEmpty()) {
                const auto info = TextureImage::inspect(linkPath, textureRoot);
                if (info.valid) { lw = info.width; lh = info.height; }
            }
            PackInput pi;
            pi.paramName = paramName;
            pi.channels = chCount;
            pi.isSrgb = linkSrgb;
            pi.isNormal = isNormal;
            pi.width = lw;
            pi.height = lh;
            pi.sourcePath = linkPath;
            pi.sourceSwizzle = linkSwz;
            pi.linked = true;
            pi.linkedRelativePath = QDir::fromNativeSeparators(linkRel);
            result.append(std::move(pi));
            return;
        }
        const QJsonObject swap = slot.values.value(swapKey).toObject();
        const QString swapPath = swap.value(QStringLiteral("path")).toString().trimmed();
        if (!swapPath.isEmpty()) {
            const QString res = TextureImage::resolvePath(swapPath, textureRoot);
            if (!res.isEmpty()) {
                const TextureImage::Diagnostics info = TextureImage::inspect(swapPath, textureRoot);
                if (info.valid) {
                    if (!countedFiles.contains(res)) {
                        countedFiles.insert(res);
                        beforeBytes += info.fileSize;
                    }
                    const QString swiz = (chCount == 1)
                        ? swap.value(QStringLiteral("channel")).toString(QStringLiteral("R")).toLower()
                        : defaultSwiz;
                    int tw = info.width, th = info.height;
                    clampDims(tw, th);
                    result.append({paramName, chCount, isSrgb, isNormal, tw, th, res, swiz, {}, ts, false, {}});
                    return;
                }
            }
        }
        if (!slotResolved.isEmpty() && slotW > 0 && slotH > 0) {
            int tw = slotW, th = slotH;
            clampDims(tw, th);
            result.append({paramName, chCount, isSrgb, isNormal, tw, th, slotResolved, defaultSwiz, {}, ts, false, {}});
        }
    };

    auto isSampled = [](const Pbr::TextureSlotState& slot, const QString& overrideKey, bool defaultOverride) {
        if (overrideKey.endsWith(QLatin1String("_override"))) {
            const QString paramKey = overrideKey.left(overrideKey.size() - 9);
            const QString ek = paramKey + QStringLiteral("_enabled");
            if (slot.values.contains(ek) && !slot.values.value(ek).toBool(true))
                return false;
        }
        return !slot.values.value(overrideKey).toBool(defaultOverride);
    };

    // Base Color / Opacity
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryBaseColor"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("base_color_override"), false))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("base_color"), QStringLiteral("rgb"), 3, true, false);
            const QString compMode = doc.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString();
            if (compMode != QLatin1String("Opaque") && isSampled(slot, QStringLiteral("geometry_opacity_override"), false))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("geometry_opacity"), QStringLiteral("a"), 1, false, false);
        }
    }
    // Base Extras (base_weight, base_diffuse_roughness)
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryBaseExtras"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("base_weight_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("base_weight"), QStringLiteral("r"), 1, false, false);
            if (isSampled(slot, QStringLiteral("base_diffuse_roughness_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("base_diffuse_roughness"), QStringLiteral("g"), 1, false, false);
        }
    }
    // Normal + Height + Curvature
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryNormal"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("geometry_normal_override"), false))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("geometry_normal"), QStringLiteral("rg"), 2, false, true);
            if (slot.values.value(QStringLiteral("geometry_height_in_blue")).toBool(false)
                && isSampled(slot, QStringLiteral("geometry_height_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("geometry_height"), QStringLiteral("b"), 1, false, false);
            if (slot.values.value(QStringLiteral("geometry_normal_alpha_carries")).toString() == QLatin1String("Curvature"))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("curvature"), QStringLiteral("a"), 1, false, false);
        }
    }
    // RMAOS
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryRmaos"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("specular_roughness_override"), false))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("specular_roughness"), QStringLiteral("r"), 1, false, false);
            if (isSampled(slot, QStringLiteral("base_metalness_override"), false))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("base_metalness"), QStringLiteral("g"), 1, false, false);
            if (isSampled(slot, QStringLiteral("ambient_occlusion_override"), false))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("ambient_occlusion"), QStringLiteral("b"), 1, false, false);
            const QString alphaCarries = slot.values.value(QStringLiteral("rmaos_alpha_carries")).toString(QStringLiteral("Specular Weight"));
            if (alphaCarries == QLatin1String("Porosity")) {
                if (isSampled(slot, QStringLiteral("porosity_override"), false))
                    appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("porosity"), QStringLiteral("a"), 1, false, false);
            } else {
                if (isSampled(slot, QStringLiteral("specular_weight_override"), true))
                    appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("specular_weight"), QStringLiteral("a"), 1, false, false);
            }
        }
    }
    // Specular Color & IOR
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primarySpecularColor"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("specular_color_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("specular_color"), QStringLiteral("rgb"), 3, true, false);
            if (isSampled(slot, QStringLiteral("specular_ior_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("specular_ior"), QStringLiteral("a"), 1, false, false);
        }
    }
    // Emission
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryEmissive"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("emission_color_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("emission_color"), QStringLiteral("rgb"), 3, true, false);
            if (isSampled(slot, QStringLiteral("emission_mask_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("emission_mask"), QStringLiteral("a"), 1, false, false);
        }
        const auto emParams = inspectSlot(QStringLiteral("primaryEmissiveParams"), w, h, resolved);
        if (emParams.enabled && isSampled(emParams, QStringLiteral("emission_luminance_override"), true))
            appendChannelInput(emParams, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("emission_luminance"), QStringLiteral("r"), 1, false, false);
    }
    // Surface Effects (Fuzz / Glints / Thin Film)
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primarySurfaceEffects"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("fuzz_weight_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("fuzz_weight"), QStringLiteral("r"), 1, false, false);
            if (isSampled(slot, QStringLiteral("glints_weight_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("glints_weight"), QStringLiteral("g"), 1, false, false);
            if (isSampled(slot, QStringLiteral("thin_film_thickness_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("thin_film_thickness"), QStringLiteral("b"), 1, false, false);
            if (isSampled(slot, QStringLiteral("thin_film_weight_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("thin_film_weight"), QStringLiteral("a"), 1, false, false);
        }
        const auto fuzzCol = inspectSlot(QStringLiteral("primaryFuzzColor"), w, h, resolved);
        if (fuzzCol.enabled) {
            if (isSampled(fuzzCol, QStringLiteral("fuzz_color_override"), true))
                appendChannelInput(fuzzCol, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("fuzz_color"), QStringLiteral("rgb"), 3, true, false);
            if (isSampled(fuzzCol, QStringLiteral("fuzz_roughness_override"), true))
                appendChannelInput(fuzzCol, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("fuzz_roughness"), QStringLiteral("a"), 1, false, false);
        }
        const auto tfParams = inspectSlot(QStringLiteral("primaryThinFilmParams"), w, h, resolved);
        if (tfParams.enabled && isSampled(tfParams, QStringLiteral("thin_film_ior_override"), true))
            appendChannelInput(tfParams, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("thin_film_ior"), QStringLiteral("r"), 1, false, false);
    }
    // Coat (also supports legacy v6 primaryClearcoat fallback)
    {
        int w = 0, h = 0; QString resolved;
        auto slot = inspectSlot(QStringLiteral("primaryCoat"), w, h, resolved);
        if (!slot.enabled)
            slot = inspectSlot(QStringLiteral("primaryClearcoat"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("geometry_coat_normal_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("geometry_coat_normal"), QStringLiteral("rg"), 2, false, true);
            if (isSampled(slot, QStringLiteral("coat_roughness_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("coat_roughness"), QStringLiteral("b"), 1, false, false);
            if (isSampled(slot, QStringLiteral("coat_weight_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("coat_weight"), QStringLiteral("a"), 1, false, false);
        }
        const auto coatCol = inspectSlot(QStringLiteral("primaryCoatColor"), w, h, resolved);
        if (coatCol.enabled && isSampled(coatCol, QStringLiteral("coat_color_override"), true))
            appendChannelInput(coatCol, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("coat_color"), QStringLiteral("rgb"), 3, true, false);
        const auto coatParams = inspectSlot(QStringLiteral("primaryCoatParams"), w, h, resolved);
        if (coatParams.enabled) {
            if (isSampled(coatParams, QStringLiteral("coat_ior_override"), true))
                appendChannelInput(coatParams, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("coat_ior"), QStringLiteral("r"), 1, false, false);
            if (isSampled(coatParams, QStringLiteral("coat_darkening_override"), true))
                appendChannelInput(coatParams, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("coat_darkening"), QStringLiteral("g"), 1, false, false);
            if (isSampled(coatParams, QStringLiteral("coat_roughness_anisotropy_override"), true))
                appendChannelInput(coatParams, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("coat_roughness_anisotropy"), QStringLiteral("b"), 1, false, false);
        }
    }
    // Transmission
    {
        int w = 0, h = 0; QString resolved;
        const auto tx = inspectSlot(QStringLiteral("primaryTransmission"), w, h, resolved);
        if (tx.enabled) {
            if (isSampled(tx, QStringLiteral("transmission_color_override"), true))
                appendChannelInput(tx, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("transmission_color"), QStringLiteral("rgb"), 3, true, false);
            if (isSampled(tx, QStringLiteral("transmission_weight_override"), true))
                appendChannelInput(tx, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("transmission_weight"), QStringLiteral("a"), 1, false, false);
        }
        const auto txParams = inspectSlot(QStringLiteral("primaryTransmissionParams"), w, h, resolved);
        if (txParams.enabled) {
            if (isSampled(txParams, QStringLiteral("transmission_depth_override"), true))
                appendChannelInput(txParams, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("transmission_depth"), QStringLiteral("r"), 1, false, false);
            if (isSampled(txParams, QStringLiteral("transmission_scatter_anisotropy_override"), true))
                appendChannelInput(txParams, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("transmission_scatter_anisotropy"), QStringLiteral("g"), 1, false, false);
        }
        const auto txScat = inspectSlot(QStringLiteral("primaryTransmissionScatter"), w, h, resolved);
        if (txScat.enabled && isSampled(txScat, QStringLiteral("transmission_scatter_override"), true))
            appendChannelInput(txScat, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("transmission_scatter"), QStringLiteral("rgb"), 3, true, false);
    }
    // Subsurface
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primarySubsurface"), w, h, resolved);
        if (slot.enabled) {
            if (!slot.values.value(QStringLiteral("subsurface_use_base_color")).toBool(false)
                && isSampled(slot, QStringLiteral("subsurface_color_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("subsurface_color"), QStringLiteral("rgb"), 3, true, false);
            if (isSampled(slot, QStringLiteral("subsurface_weight_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("subsurface_weight"), QStringLiteral("a"), 1, false, false);
        }
    }
    // Subsurface Params
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primarySubsurfaceParams"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("subsurface_radius_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("subsurface_radius"), QStringLiteral("r"), 1, false, false);
            if (isSampled(slot, QStringLiteral("subsurface_thickness_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("subsurface_thickness"), QStringLiteral("g"), 1, false, false);
            if (isSampled(slot, QStringLiteral("subsurface_scatter_anisotropy_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("subsurface_scatter_anisotropy"), QStringLiteral("b"), 1, false, false);
            if (isSampled(slot, QStringLiteral("subsurface_scale_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("subsurface_scale"), QStringLiteral("a"), 1, false, false);
        }
    }
    // Retroreflection
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryRetroreflection"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("retroreflection_weight_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("retroreflection_weight"), QStringLiteral("r"), 1, false, false);
            if (isSampled(slot, QStringLiteral("retroreflection_roughness_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("retroreflection_roughness"), QStringLiteral("g"), 1, false, false);
        }
    }
    // Distortion (RG = refraction / heat-haze offset field -> BC5 linear)
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryDistortion"), w, h, resolved);
        if (slot.enabled)
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("distortion"), QStringLiteral("rg"), 2, false, true);
    }
    // Fresnel Rim (R = 2D linear mask -> BC4; optional custom 1D LUT -> RGBA sRGB)
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryFresnelRim"), w, h, resolved);
        if (slot.enabled) {
            if (isSampled(slot, QStringLiteral("fresnel_rim_mask_override"), true))
                appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("fresnel_rim_mask"), QStringLiteral("r"), 1, false, false);
            const QString lutAuthored = slot.values.value(QStringLiteral("fresnel_rim_lut")).toString().trimmed();
            if (!lutAuthored.isEmpty()) {
                const auto d = TextureImage::inspect(lutAuthored, textureRoot);
                if (d.valid && !d.resolvedPath.isEmpty())
                    result.append({QStringLiteral("fresnel_rim_lut"), 4, true, false, d.width, d.height, d.resolvedPath, QStringLiteral("rgba"), {}, {}, false, {}});
            }
        }
    }
    // Tint Masks 1..4 (individual scalar masks -> optimal BC4 / BC5 / BC7 packing)
    {
        int w = 0, h = 0; QString resolved;
        const auto slot = inspectSlot(QStringLiteral("primaryTintMask"), w, h, resolved);
        if (slot.enabled) {
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("tint_mask_1"), QStringLiteral("r"), 1, false, false);
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("tint_mask_2"), QStringLiteral("g"), 1, false, false);
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("tint_mask_3"), QStringLiteral("b"), 1, false, false);
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("tint_mask_4"), QStringLiteral("a"), 1, false, false);
        }
    }
    // Surface State Masks 1..4 (also supports legacy v6 primaryStateMasks fallback)
    {
        int w = 0, h = 0; QString resolved;
        auto slot = inspectSlot(QStringLiteral("primarySurfaceStateMasks"), w, h, resolved);
        if (!slot.enabled)
            slot = inspectSlot(QStringLiteral("primaryStateMasks"), w, h, resolved);
        if (slot.enabled) {
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("surface_state_mask_1"), QStringLiteral("r"), 1, false, false);
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("surface_state_mask_2"), QStringLiteral("g"), 1, false, false);
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("surface_state_mask_3"), QStringLiteral("b"), 1, false, false);
            appendChannelInput(slot, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("surface_state_mask_4"), QStringLiteral("a"), 1, false, false);
        }
    }
    // Anisotropy / Tangent / Bent Normal / Detail Normal
    {
        int w = 0, h = 0; QString resolved;
        const auto aniso = inspectSlot(QStringLiteral("primaryAnisotropy"), w, h, resolved);
        if (aniso.enabled) {
            if (isSampled(aniso, QStringLiteral("specular_roughness_anisotropy_override"), true))
                appendChannelInput(aniso, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("specular_roughness_anisotropy"), QStringLiteral("r"), 1, false, false);
            if (isSampled(aniso, QStringLiteral("geometry_tangent_override"), true))
                appendChannelInput(aniso, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("geometry_tangent"), QStringLiteral("g"), 1, false, false);
        }
        const auto bent = inspectSlot(QStringLiteral("primaryBentNormal"), w, h, resolved);
        if (bent.enabled)
            appendChannelInput(bent, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("bent_normal"), QStringLiteral("rg"), 2, false, true);
        const auto detail = inspectSlot(QStringLiteral("primaryDetailNormal"), w, h, resolved);
        if (detail.enabled) {
            appendChannelInput(detail, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("detail_normal"), QStringLiteral("rg"), 2, false, true);
            if (isSampled(detail, QStringLiteral("detail_normal_mask_override"), true))
                appendChannelInput(detail, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("detail_normal_mask"), QStringLiteral("a"), 1, false, false);
        }
        const auto dyn = inspectSlot(QStringLiteral("primaryDynamicNormal"), w, h, resolved);
        if (dyn.enabled)
            appendChannelInput(dyn, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("dynamic_normal"), QStringLiteral("rg"), 2, false, true);
    }
    // Foliage Wind Animation masks (Sway / Branch / Flutter / Phase)
    {
        int w = 0, h = 0; QString resolved;
        const auto fa = inspectSlot(QStringLiteral("primaryFoliageAnim"), w, h, resolved);
        if (fa.enabled) {
            if (isSampled(fa, QStringLiteral("foliage_sway_override"), true))
                appendChannelInput(fa, resolved, w, h, QStringLiteral("swapR"), QStringLiteral("foliage_sway"), QStringLiteral("r"), 1, false, false);
            if (isSampled(fa, QStringLiteral("foliage_branch_override"), true))
                appendChannelInput(fa, resolved, w, h, QStringLiteral("swapG"), QStringLiteral("foliage_branch"), QStringLiteral("g"), 1, false, false);
            if (isSampled(fa, QStringLiteral("foliage_flutter_override"), true))
                appendChannelInput(fa, resolved, w, h, QStringLiteral("swapB"), QStringLiteral("foliage_flutter"), QStringLiteral("b"), 1, false, false);
            if (isSampled(fa, QStringLiteral("foliage_phase_override"), true))
                appendChannelInput(fa, resolved, w, h, QStringLiteral("swapA"), QStringLiteral("foliage_phase"), QStringLiteral("a"), 1, false, false);
        }
    }
    // User-defined Custom Texture inputs (primaryCustom_<name>)
    {
        const QJsonObject uv0 = doc.textureSet(QStringLiteral("UV0"));
        const QString customPrefix = QStringLiteral("primaryCustom_");
        for (auto it = uv0.constBegin(); it != uv0.constEnd(); ++it) {
            if (!it.key().startsWith(customPrefix)) continue;
            int w = 0, h = 0; QString resolved;
            const auto slot = inspectSlot(it.key(), w, h, resolved);
            if (!slot.enabled || resolved.isEmpty()) continue;
            const QString rawName = slot.values.value(QStringLiteral("custom_name")).toString(it.key().mid(customPrefix.size()));
            const QString typeStr = slot.values.value(QStringLiteral("custom_type")).toString();
            int ch = 1; bool srgb = false; bool isNormal = false; QString swz = QStringLiteral("r");
            if (typeStr.contains(QLatin1String("4ch sRGB"))) { ch = 4; srgb = true; swz = QStringLiteral("rgba"); }
            else if (typeStr.contains(QLatin1String("3ch sRGB"))) { ch = 3; srgb = true; swz = QStringLiteral("rgb"); }
            else if (typeStr.contains(QLatin1String("Normal")) || typeStr.contains(QLatin1String("2ch"))) { ch = 2; isNormal = typeStr.contains(QLatin1String("Normal")); swz = QStringLiteral("rg"); }
            else if (typeStr.contains(QLatin1String("4ch"))) { ch = 4; swz = QStringLiteral("rgba"); }
            else if (typeStr.contains(QLatin1String("3ch"))) { ch = 3; swz = QStringLiteral("rgb"); }
            result.append({QStringLiteral("custom_") + rawName, ch, srgb, isNormal, w, h, resolved, swz, {}, {}, false, {}});
        }
    }

    if (outBeforeBytes)
        *outBeforeBytes = beforeBytes;
    return result;
}

QJsonObject buildCompiledV7Json(const Pbr::MaterialDocument& doc, const PackPlan& plan)
{
    QJsonObject root;
    root.insert(QStringLiteral("schema"), QStringLiteral("FO4.PBRM.Material"));
    root.insert(QStringLiteral("schemaVersion"), 7);
    root.insert(QStringLiteral("shader"), Pbr::shaderModeName(doc.shaderMode()));

    QJsonObject requirements;
    requirements.insert(QStringLiteral("standard.openPbrInputs"), 1);
    if (doc.thinWalled()) {
        root.insert(QStringLiteral("geometry_thin_walled"), true);
        requirements.insert(QStringLiteral("standard.thinWalled"), 1);
    }
    root.insert(QStringLiteral("requirements"), requirements);

    QJsonArray textures;
    QJsonArray textureHashes;
    for (const auto& out : plan.outputs) {
        textures.append(QDir::fromNativeSeparators(out.relativePath));
        textureHashes.append(out.contentHash);
    }
    root.insert(QStringLiteral("textures"), textures);
    root.insert(QStringLiteral("textureHashes"), textureHashes);

    QJsonObject inputs;
    // 1. Write all texture-bound inputs with exact { "tex": idx, "swizzle": "..." }
    for (auto it = plan.bindings.cbegin(); it != plan.bindings.cend(); ++it) {
        QJsonObject bindObj{
            {QStringLiteral("tex"), it.value().texIndex},
            {QStringLiteral("swizzle"), it.value().swizzle}
        };
        if (it.value().srgb)
            bindObj.insert(QStringLiteral("srgb"), true);
        inputs.insert(it.key(), bindObj);
    }
    // 2. Write auto-folded constant channels (Source 2-style uniform-channel folding)
    for (auto it = plan.foldedConstants.constBegin(); it != plan.foldedConstants.constEnd(); ++it) {
        if (!inputs.contains(it.key()))
            inputs.insert(it.key(), it.value());
    }

    // 2. Write non-overridden scalar/color OpenPBR parameters from enabled UV0 slots
    const QJsonObject uv0 = doc.textureSet(QStringLiteral("UV0"));
    for (auto slotIt = uv0.constBegin(); slotIt != uv0.constEnd(); ++slotIt) {
        const QJsonObject slotObj = slotIt.value().toObject();
        if (!slotObj.value(QStringLiteral("enabled")).toBool(false))
            continue;
        const QJsonObject vals = slotObj.value(QStringLiteral("values")).toObject();
        for (auto vIt = vals.constBegin(); vIt != vals.constEnd(); ++vIt) {
            const QString k = vIt.key();
            if (k.endsWith(QStringLiteral("_override")) || k.endsWith(QStringLiteral("_enabled"))
                || k == QLatin1String("swapR") || k == QLatin1String("swapG")
                || k == QLatin1String("swapB") || k == QLatin1String("swapA")
                || k.startsWith(QStringLiteral("texSettings_"))
                || k.startsWith(QStringLiteral("link_"))
                || k == QLatin1String("geometry_height_in_blue")
                || k == QLatin1String("rmaos_alpha_carries")
                || k == QLatin1String("geometry_normal_alpha_carries")
                || k == QLatin1String("geometry_thin_walled")
                || k == QLatin1String("layout")
                || k == QLatin1String("custom_name") || k == QLatin1String("custom_type")
                || k == QLatin1String("_singleInputPreview"))
                continue;
            // Don't let legacy pinned thin_film_ior on primarySurfaceEffects shadow primaryThinFilmParams.
            if (k == QLatin1String("thin_film_ior") && slotIt.key() == QLatin1String("primarySurfaceEffects")
                && uv0.value(QStringLiteral("primaryThinFilmParams")).toObject().value(QStringLiteral("enabled")).toBool(false))
                continue;
            const QString ek = k + QStringLiteral("_enabled");
            if (vals.contains(ek) && !vals.value(ek).toBool(true))
                continue;
            if (inputs.contains(k))
                continue; // Texture-bound wins
            inputs.insert(k, vIt.value());
        }
    }
    root.insert(QStringLiteral("inputs"), inputs);

    const QJsonObject v6 = doc.toJson();
    if (v6.contains(QStringLiteral("settings")))
        root.insert(QStringLiteral("settings"), v6.value(QStringLiteral("settings")));
    if (v6.value(QStringLiteral("secondaryUvEnabled")).toBool(false)) {
        root.insert(QStringLiteral("secondaryUvEnabled"), true);
        if (v6.value(QStringLiteral("secondaryUv")).isObject())
            root.insert(QStringLiteral("secondaryUv"), v6.value(QStringLiteral("secondaryUv")));
    }
    if (v6.value(QStringLiteral("tertiaryUvEnabled")).toBool(false)) {
        root.insert(QStringLiteral("tertiaryUvEnabled"), true);
        if (v6.value(QStringLiteral("tertiaryUv")).isObject())
            root.insert(QStringLiteral("tertiaryUv"), v6.value(QStringLiteral("tertiaryUv")));
    }
    if (v6.value(QStringLiteral("resources")).isObject() && !v6.value(QStringLiteral("resources")).toObject().isEmpty())
        root.insert(QStringLiteral("resources"), v6.value(QStringLiteral("resources")));

    // Deterministic contentHash over canonical material payload + packed texture hashes (for O(1) cache & stale-link detection).
    QCryptographicHash ch(QCryptographicHash::Sha256);
    ch.addData(QJsonDocument(root).toJson(QJsonDocument::Compact));
    for (const auto& out : plan.outputs) {
        ch.addData(out.relativePath.toUtf8());
        ch.addData(out.contentHash.toUtf8());
    }
    root.insert(QStringLiteral("contentHash"), QString::fromLatin1(ch.result().toHex().left(16)));
    return root;
}

int deduplicateAgainstModFolder(PackPlan& plan,
                                const QString& outputPbrmPath,
                                const QString& outputTextureDir)
{
    if (plan.outputs.isEmpty() || outputPbrmPath.trimmed().isEmpty())
        return 0;

    const QString normOutPbrm = QDir::cleanPath(QDir::fromNativeSeparators(outputPbrmPath));
    const int mIdx = normOutPbrm.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
    const QString materialsDir = (mIdx > 0)
        ? normOutPbrm.left(mIdx + 10)
        : QFileInfo(normOutPbrm).absolutePath();
    const QString texturesRoot = (mIdx > 0)
        ? (normOutPbrm.left(mIdx) + QStringLiteral("/Textures"))
        : QDir::cleanPath(QDir::fromNativeSeparators(outputTextureDir));
    if (!QDir(materialsDir).exists() || texturesRoot.isEmpty())
        return 0;

    // Build contentHash -> relativePath index from sibling compiled v7 .pbrm files whose DDS still exists.
    QHash<QString, QString> existingByHash;
    QDirIterator it(materialsDir, {QStringLiteral("*.pbrm")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString pbrmFile = it.next();
        if (QDir::cleanPath(QDir::fromNativeSeparators(pbrmFile)).compare(normOutPbrm, Qt::CaseInsensitive) == 0)
            continue;
        QFile f(pbrmFile);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray raw = f.readAll();
        if (raw.size() < 12 || raw.left(4) != "PBRM") continue;
        quint32 ver = 0, sz = 0;
        std::memcpy(&ver, raw.constData() + 4, 4);
        std::memcpy(&sz, raw.constData() + 8, 4);
        if (ver != 7 || qint64(12) + qint64(sz) > raw.size()) continue;

        const QJsonObject root = QJsonDocument::fromJson(raw.mid(12, int(sz))).object();
        const QJsonArray textures = root.value(QStringLiteral("textures")).toArray();
        const QJsonArray hashes = root.value(QStringLiteral("textureHashes")).toArray();
        const int count = std::min(textures.size(), hashes.size());
        for (int i = 0; i < count; ++i) {
            const QString h = hashes.at(i).toString().trimmed();
            const QString rel = QDir::fromNativeSeparators(textures.at(i).toString().trimmed());
            if (h.isEmpty() || rel.isEmpty() || existingByHash.contains(h))
                continue;
            const QString absDds = QDir::cleanPath(QDir(texturesRoot).filePath(rel));
            if (QFileInfo::exists(absDds))
                existingByHash.insert(h, rel);
        }
    }
    if (existingByHash.isEmpty())
        return 0;

    int reused = 0;
    for (auto& out : plan.outputs) {
        if (out.linked || out.contentHash.isEmpty())
            continue;
        const auto hit = existingByHash.constFind(out.contentHash);
        if (hit == existingByHash.constEnd())
            continue;
        // Skip self-reuse (same target file path)
        if (QDir::fromNativeSeparators(out.relativePath).compare(hit.value(), Qt::CaseInsensitive) == 0)
            continue;
        out.relativePath = hit.value();
        out.fileName = QFileInfo(hit.value()).fileName();
        out.linked = true;
        out.upToDate = true;
        plan.afterBytes = std::max<qint64>(0, plan.afterBytes - out.estimatedBytes);
        out.estimatedBytes = 0;
        ++reused;
    }
    return reused;
}

bool saveCompiledV7(const QString& outputPbrmPath,
                    const Pbr::MaterialDocument& doc,
                    const PackPlan& plan,
                    QString* error)
{
    const QJsonObject json = buildCompiledV7Json(doc, plan);
    const QByteArray payload = QJsonDocument(json).toJson(QJsonDocument::Indented);

    QFileInfo fi(outputPbrmPath);
    if (!fi.dir().exists() && !fi.dir().mkpath(QStringLiteral("."))) {
        if (error) *error = QStringLiteral("Failed to create output directory for %1").arg(outputPbrmPath);
        return false;
    }
    QSaveFile file(outputPbrmPath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot open %1 for writing: %2").arg(outputPbrmPath, file.errorString());
        return false;
    }
    // Standard 12-byte PBRM binary envelope: 'PBRM' + version(7) + payloadSize
    QByteArray header(12, '\0');
    header[0] = 'P'; header[1] = 'B'; header[2] = 'R'; header[3] = 'M';
    const quint32 version = 7;
    const quint32 size = quint32(payload.size());
    memcpy(header.data() + 4, &version, 4);
    memcpy(header.data() + 8, &size, 4);
    if (file.write(header) != header.size() || file.write(payload) != payload.size() || !file.commit()) {
        if (error) *error = QStringLiteral("Failed to write %1: %2").arg(outputPbrmPath, file.errorString());
        return false;
    }
    return true;
}

bool loadCompiledV7Json(const QJsonObject& v7Json,
                        Pbr::MaterialDocument* outDoc,
                        QString* error)
{
    if (!outDoc)
        return false;
    if (v7Json.value(QStringLiteral("schema")).toString() != QLatin1String("FO4.PBRM.Material")
        || v7Json.value(QStringLiteral("schemaVersion")).toInt(-1) != 7) {
        if (error) *error = QStringLiteral("Not a PBRM v7 payload.");
        return false;
    }

    Pbr::MaterialDocument doc;
    doc.setShaderMode(Pbr::shaderModeFromName(v7Json.value(QStringLiteral("shader")).toString(QStringLiteral("Standard"))));
    if (v7Json.value(QStringLiteral("geometry_thin_walled")).toBool(false))
        doc.setThinWalled(true);

    const QJsonArray textures = v7Json.value(QStringLiteral("textures")).toArray();
    const QJsonObject inputs = v7Json.value(QStringLiteral("inputs")).toObject();

    struct ParamSlotMap {
        const char* param;
        const char* slotKey;
        const char* overrideKey;
        const char* swapKey; // "swapR", "swapG", "swapB", "swapA", or nullptr for whole-slot RGB/RG
    };
    static const ParamSlotMap kMap[] = {
        {"base_color", "primaryBaseColor", "base_color_override", nullptr},
        {"geometry_opacity", "primaryBaseColor", "geometry_opacity_override", "swapA"},
        {"base_weight", "primaryBaseExtras", "base_weight_override", "swapR"},
        {"base_diffuse_roughness", "primaryBaseExtras", "base_diffuse_roughness_override", "swapG"},
        {"geometry_normal", "primaryNormal", "geometry_normal_override", nullptr},
        {"geometry_height", "primaryNormal", "geometry_height_override", "swapB"},
        {"curvature", "primaryNormal", nullptr, "swapA"},
        {"specular_roughness", "primaryRmaos", "specular_roughness_override", "swapR"},
        {"base_metalness", "primaryRmaos", "base_metalness_override", "swapG"},
        {"ambient_occlusion", "primaryRmaos", "ambient_occlusion_override", "swapB"},
        {"specular_weight", "primaryRmaos", "specular_weight_override", "swapA"},
        {"porosity", "primaryRmaos", "porosity_override", "swapA"},
        {"specular_color", "primarySpecularColor", "specular_color_override", nullptr},
        {"specular_ior", "primarySpecularColor", "specular_ior_override", "swapA"},
        {"emission_color", "primaryEmissive", "emission_color_override", nullptr},
        {"emission_mask", "primaryEmissive", "emission_mask_override", "swapA"},
        {"emission_luminance", "primaryEmissiveParams", "emission_luminance_override", "swapR"},
        {"fuzz_weight", "primarySurfaceEffects", "fuzz_weight_override", "swapR"},
        {"fuzz_color", "primaryFuzzColor", "fuzz_color_override", nullptr},
        {"fuzz_roughness", "primaryFuzzColor", "fuzz_roughness_override", "swapA"},
        {"glints_weight", "primarySurfaceEffects", "glints_weight_override", "swapG"},
        {"thin_film_thickness", "primarySurfaceEffects", "thin_film_thickness_override", "swapB"},
        {"thin_film_weight", "primarySurfaceEffects", "thin_film_weight_override", "swapA"},
        {"thin_film_ior", "primaryThinFilmParams", "thin_film_ior_override", "swapR"},
        {"geometry_coat_normal", "primaryCoat", "geometry_coat_normal_override", nullptr},
        {"coat_roughness", "primaryCoat", "coat_roughness_override", "swapB"},
        {"coat_weight", "primaryCoat", "coat_weight_override", "swapA"},
        {"coat_color", "primaryCoatColor", "coat_color_override", nullptr},
        {"coat_ior", "primaryCoatParams", "coat_ior_override", "swapR"},
        {"coat_darkening", "primaryCoatParams", "coat_darkening_override", "swapG"},
        {"coat_roughness_anisotropy", "primaryCoatParams", "coat_roughness_anisotropy_override", "swapB"},
        {"transmission_color", "primaryTransmission", "transmission_color_override", nullptr},
        {"transmission_weight", "primaryTransmission", "transmission_weight_override", "swapA"},
        {"transmission_depth", "primaryTransmissionParams", "transmission_depth_override", "swapR"},
        {"transmission_scatter_anisotropy", "primaryTransmissionParams", "transmission_scatter_anisotropy_override", "swapG"},
        {"transmission_scatter", "primaryTransmissionScatter", "transmission_scatter_override", nullptr},
        {"subsurface_color", "primarySubsurface", "subsurface_color_override", nullptr},
        {"subsurface_weight", "primarySubsurface", "subsurface_weight_override", "swapA"},
        {"subsurface_radius", "primarySubsurfaceParams", "subsurface_radius_override", "swapR"},
        {"subsurface_thickness", "primarySubsurfaceParams", "subsurface_thickness_override", "swapG"},
        {"subsurface_scatter_anisotropy", "primarySubsurfaceParams", "subsurface_scatter_anisotropy_override", "swapB"},
        {"subsurface_scale", "primarySubsurfaceParams", "subsurface_scale_override", "swapA"},
        {"retroreflection_weight", "primaryRetroreflection", "retroreflection_weight_override", "swapR"},
        {"retroreflection_roughness", "primaryRetroreflection", "retroreflection_roughness_override", "swapG"},
        {"specular_roughness_anisotropy", "primaryAnisotropy", "specular_roughness_anisotropy_override", "swapR"},
        {"geometry_tangent", "primaryAnisotropy", "geometry_tangent_override", "swapG"},
        {"bent_normal", "primaryBentNormal", nullptr, nullptr},
        {"detail_normal", "primaryDetailNormal", nullptr, nullptr},
        {"detail_normal_mask", "primaryDetailNormal", "detail_normal_mask_override", "swapA"},
        {"dynamic_normal", "primaryDynamicNormal", nullptr, nullptr},
        {"distortion", "primaryDistortion", nullptr, nullptr},
        {"fresnel_rim_mask", "primaryFresnelRim", "fresnel_rim_mask_override", "swapR"},
        {"tint_mask_1", "primaryTintMask", nullptr, "swapR"},
        {"tint_mask_2", "primaryTintMask", nullptr, "swapG"},
        {"tint_mask_3", "primaryTintMask", nullptr, "swapB"},
        {"tint_mask_4", "primaryTintMask", nullptr, "swapA"},
        {"surface_state_mask_1", "primarySurfaceStateMasks", nullptr, "swapR"},
        {"surface_state_mask_2", "primarySurfaceStateMasks", nullptr, "swapG"},
        {"surface_state_mask_3", "primarySurfaceStateMasks", nullptr, "swapB"},
        {"surface_state_mask_4", "primarySurfaceStateMasks", nullptr, "swapA"},
        {"foliage_sway", "primaryFoliageAnim", "foliage_sway_override", "swapR"},
        {"foliage_branch", "primaryFoliageAnim", "foliage_branch_override", "swapG"},
        {"foliage_flutter", "primaryFoliageAnim", "foliage_flutter_override", "swapB"},
        {"foliage_phase", "primaryFoliageAnim", "foliage_phase_override", "swapA"},
    };

    // Restore any custom_<name> inputs back into primaryCustom_<name> slots.
    for (auto it = inputs.constBegin(); it != inputs.constEnd(); ++it) {
        const QString pKey = it.key();
        if (!pKey.startsWith(QLatin1String("custom_"))) continue;
        const QString rawName = pKey.mid(7);
        const QString slotKey = QStringLiteral("primaryCustom_") + rawName;
        Pbr::TextureSlotState slot = doc.textureSlot(QStringLiteral("UV0"), slotKey);
        slot.enabled = true;
        slot.values.insert(QStringLiteral("custom_name"), rawName);
        if (it.value().isObject()) {
            const QJsonObject bind = it.value().toObject();
            const int texIdx = bind.value(QStringLiteral("tex")).toInt(-1);
            const QString swz = bind.value(QStringLiteral("swizzle")).toString(QStringLiteral("r")).toLower();
            const bool srgb = bind.value(QStringLiteral("srgb")).toBool(false);
            if (texIdx >= 0 && texIdx < textures.size()) {
                const QString texPath = textures.at(texIdx).toString();
                slot.path = texPath;
                if (swz.size() == 1 && swz != QLatin1String("r")) {
                    slot.values.insert(QStringLiteral("swapR"), QJsonObject{
                        {QStringLiteral("path"), texPath},
                        {QStringLiteral("channel"), swz.toUpper()}
                    });
                }
            }
            const QString typeStr = (swz.size() == 4 && srgb) ? QStringLiteral("Color + Alpha (4ch sRGB — BC7 sRGB)")
                : (swz.size() == 3 && srgb) ? QStringLiteral("Color (3ch sRGB — BC7 sRGB)")
                : (swz.size() == 2) ? QStringLiteral("Normal / Vector (2ch Linear RG — BC5)")
                : (swz.size() == 4) ? QStringLiteral("Data (4ch Linear RGBA — BC7)")
                : (swz.size() == 3) ? QStringLiteral("Data (3ch Linear RGB — BC7)")
                : QStringLiteral("Scalar / Mask (1ch Linear — BC4)");
            slot.values.insert(QStringLiteral("custom_type"), typeStr);
        }
        doc.setTextureSlot(QStringLiteral("UV0"), slotKey, slot);
    }

    for (const auto& entry : kMap) {
        const QString pKey = QLatin1String(entry.param);
        if (!inputs.contains(pKey))
            continue;
        const QString slotKey = QLatin1String(entry.slotKey);
        Pbr::TextureSlotState slot = doc.textureSlot(QStringLiteral("UV0"), slotKey);
        slot.enabled = true;
        const QJsonValue val = inputs.value(pKey);
        if (val.isObject()) {
            const QJsonObject bind = val.toObject();
            const int texIdx = bind.value(QStringLiteral("tex")).toInt(-1);
            const QString swiz = bind.value(QStringLiteral("swizzle")).toString(QStringLiteral("r")).toUpper();
            if (texIdx >= 0 && texIdx < textures.size()) {
                const QString texPath = textures.at(texIdx).toString();
                if (entry.overrideKey)
                    slot.values.insert(QLatin1String(entry.overrideKey), false);
                slot.values.insert(pKey + QStringLiteral("_enabled"), true);
                if (entry.swapKey) {
                    slot.values.insert(QLatin1String(entry.swapKey), QJsonObject{
                        {QStringLiteral("path"), texPath},
                        {QStringLiteral("channel"), swiz.left(1)}
                    });
                } else {
                    slot.path = texPath;
                    // Grayscale-folded sRGB color packed into 1 channel (e.g. "RRR" / "GGG" / "BBB" / "AAA")
                    if (swiz.size() == 3 && swiz.at(0) == swiz.at(1) && swiz.at(1) == swiz.at(2)) {
                        const QJsonObject swObj{{QStringLiteral("path"), texPath}, {QStringLiteral("channel"), swiz.left(1)}};
                        slot.values.insert(QStringLiteral("swapR"), swObj);
                        slot.values.insert(QStringLiteral("swapG"), swObj);
                        slot.values.insert(QStringLiteral("swapB"), swObj);
                    }
                }
                if (pKey == QLatin1String("geometry_height"))
                    slot.values.insert(QStringLiteral("geometry_height_in_blue"), true);
                if (pKey == QLatin1String("curvature"))
                    slot.values.insert(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("Curvature"));
                if (pKey == QLatin1String("porosity"))
                    slot.values.insert(QStringLiteral("rmaos_alpha_carries"), QStringLiteral("Porosity"));
            }
        } else {
            slot.values.insert(pKey, val);
            if (entry.overrideKey)
                slot.values.insert(QLatin1String(entry.overrideKey), true);
            slot.values.insert(pKey + QStringLiteral("_enabled"), true);
        }
        doc.setTextureSlot(QStringLiteral("UV0"), slotKey, slot);
    }

    // Restore auxiliary scalar/color/flag inputs owned by specific slots
    auto restoreAux = [&](const QString& slotKey, const QStringList& keys) {
        bool touched = false;
        Pbr::TextureSlotState slot = doc.textureSlot(QStringLiteral("UV0"), slotKey);
        for (const QString& k : keys) {
            if (inputs.contains(k)) {
                slot.values.insert(k, inputs.value(k));
                touched = true;
            }
        }
        if (touched) {
            slot.enabled = true;
            doc.setTextureSlot(QStringLiteral("UV0"), slotKey, slot);
        }
    };
    restoreAux(QStringLiteral("primaryBaseColor"), {
        QStringLiteral("base_color_tint"),
        QStringLiteral("base_color_tint_weight"),
        QStringLiteral("base_color_tint_amount"),
    });
    restoreAux(QStringLiteral("primaryNormal"), {
        QStringLiteral("geometry_normal_alpha_carries"),
        QStringLiteral("geometry_height_in_blue"),
        QStringLiteral("normal_strength"),
        QStringLiteral("geometry_normal_strength"),
    });
    restoreAux(QStringLiteral("primarySubsurface"), {
        QStringLiteral("subsurface_use_base_color"),
        QStringLiteral("subsurface_base_color_brightness"),
        QStringLiteral("subsurface_base_color_saturation"),
    });
    restoreAux(QStringLiteral("primaryTintMask"), {
        QStringLiteral("tint_color_r"),
        QStringLiteral("tint_color_g"),
        QStringLiteral("tint_color_b"),
        QStringLiteral("tint_color_a"),
        QStringLiteral("tint_overlap"),
        QStringLiteral("tint_animate_r"),
        QStringLiteral("tint_animate_g"),
        QStringLiteral("tint_animate_b"),
        QStringLiteral("tint_animate_a"),
        QStringLiteral("tint_animation"),
        QStringLiteral("tint_animation_period"),
    });

    // Restore fresnel_rim_lut if present in compiled v7 inputs
    if (inputs.contains(QStringLiteral("fresnel_rim_lut"))) {
        const QJsonValue lutVal = inputs.value(QStringLiteral("fresnel_rim_lut"));
        if (lutVal.isObject()) {
            const int texIdx = lutVal.toObject().value(QStringLiteral("tex")).toInt(-1);
            if (texIdx >= 0 && texIdx < textures.size()) {
                Pbr::TextureSlotState slot = doc.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryFresnelRim"));
                slot.enabled = true;
                slot.values.insert(QStringLiteral("fresnel_rim_lut"), textures.at(texIdx).toString());
                doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryFresnelRim"), slot);
            }
        }
    }

    if (v7Json.value(QStringLiteral("settings")).isObject()) {
        const QJsonObject settings = v7Json.value(QStringLiteral("settings")).toObject();
        for (auto it = settings.constBegin(); it != settings.constEnd(); ++it) {
            if (it.value().isObject())
                doc.setSettingGroup(it.key(), it.value().toObject());
        }
    }
    if (v7Json.value(QStringLiteral("secondaryUvEnabled")).toBool(false)) {
        doc.setSecondaryUvEnabled(true);
        const QJsonObject uv1 = v7Json.value(QStringLiteral("secondaryUv")).toObject();
        for (auto it = uv1.constBegin(); it != uv1.constEnd(); ++it) {
            if (it.value().isObject())
                doc.setTextureSlot(QStringLiteral("UV1"), it.key(), Pbr::TextureSlotState::fromJson(it.value().toObject()));
        }
    }
    if (v7Json.value(QStringLiteral("tertiaryUvEnabled")).toBool(false)) {
        doc.setTertiaryUvEnabled(true);
        const QJsonObject uv2 = v7Json.value(QStringLiteral("tertiaryUv")).toObject();
        for (auto it = uv2.constBegin(); it != uv2.constEnd(); ++it) {
            if (it.value().isObject())
                doc.setTextureSlot(QStringLiteral("UV2"), it.key(), Pbr::TextureSlotState::fromJson(it.value().toObject()));
        }
    }
    if (v7Json.value(QStringLiteral("resources")).isObject()) {
        const QJsonObject res = v7Json.value(QStringLiteral("resources")).toObject();
        for (auto gIt = res.constBegin(); gIt != res.constEnd(); ++gIt) {
            const QJsonObject grp = gIt.value().toObject();
            for (auto sIt = grp.constBegin(); sIt != grp.constEnd(); ++sIt) {
                if (sIt.value().isObject())
                    doc.setTextureSlot(gIt.key(), sIt.key(), Pbr::TextureSlotState::fromJson(sIt.value().toObject()));
            }
        }
    }

    *outDoc = std::move(doc);
    return true;
}

bool saveSourceFile(const QString& sourcePath,
                    const Pbr::MaterialDocument& doc,
                    const SourceCompileTarget& target,
                    QString* error)
{
    QJsonObject root;
    root.insert(QStringLiteral("schema"), QStringLiteral("FO4.PBRM.Source"));
    root.insert(QStringLiteral("schemaVersion"), 1);
    root.insert(QStringLiteral("document"), doc.toJson());

    QJsonObject compile;
    compile.insert(QStringLiteral("modFolder"), target.modFolder);
    compile.insert(QStringLiteral("outputPbrmPath"), target.outputPbrmPath);
    compile.insert(QStringLiteral("outputTextureDir"), target.outputTextureDir);
    compile.insert(QStringLiteral("relativeTexturePrefix"), target.relativeTexturePrefix);
    compile.insert(QStringLiteral("baseName"), target.baseName);
    compile.insert(QStringLiteral("packIntoOpaqueBaseColorAlpha"), target.packIntoOpaqueBaseColorAlpha);
    compile.insert(QStringLiteral("packIntoNormalBA"), target.normalPackMode != NormalPackMode::PureBc5);
    compile.insert(QStringLiteral("normalPackMode"), int(target.normalPackMode));
    compile.insert(QStringLiteral("allowCrossSlotPacking"), target.allowCrossSlotPacking);
    compile.insert(QStringLiteral("foldConstantChannels"), target.foldConstantChannels);
    compile.insert(QStringLiteral("toksvigRoughnessMips"), target.toksvigRoughnessMips);
    compile.insert(QStringLiteral("grayscaleChromaThreshold"), target.grayscaleChromaThreshold);
    QJsonArray lastFiles;
    for (const QString& f : target.lastCompiledFiles) lastFiles.append(f);
    compile.insert(QStringLiteral("lastCompiledFiles"), lastFiles);
    QJsonObject lastHashes;
    for (auto it = target.lastOutputHashes.cbegin(); it != target.lastOutputHashes.cend(); ++it)
        lastHashes.insert(it.key(), it.value());
    compile.insert(QStringLiteral("lastOutputHashes"), lastHashes);
    root.insert(QStringLiteral("compileTarget"), compile);

    QFileInfo fi(sourcePath);
    if (!fi.dir().exists() && !fi.dir().mkpath(QStringLiteral("."))) {
        if (error) *error = QStringLiteral("Failed to create directory for %1").arg(sourcePath);
        return false;
    }
    QSaveFile file(sourcePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot open %1: %2").arg(sourcePath, file.errorString());
        return false;
    }
    const QByteArray outBytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(outBytes) != outBytes.size() || !file.commit()) {
        if (error) *error = QStringLiteral("Failed to write %1: %2").arg(sourcePath, file.errorString());
        return false;
    }
    return true;
}

bool loadSourceFile(const QString& sourcePath,
                    Pbr::MaterialDocument* outDoc,
                    SourceCompileTarget* outTarget,
                    QString* error)
{
    QFile file(sourcePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot open %1: %2").arg(sourcePath, file.errorString());
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument jdoc = QJsonDocument::fromJson(file.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !jdoc.isObject()) {
        if (error) *error = QStringLiteral("Invalid .pbrmsrc JSON: %1").arg(pe.errorString());
        return false;
    }
    const QJsonObject root = jdoc.object();
    if (root.value(QStringLiteral("schema")).toString() != QLatin1String("FO4.PBRM.Source")) {
        if (error) *error = QStringLiteral("Unrecognized .pbrmsrc schema.");
        return false;
    }
    if (outDoc) {
        if (!outDoc->fromJson(root.value(QStringLiteral("document")).toObject(), error))
            return false;
    }
    if (outTarget) {
        const QJsonObject c = root.value(QStringLiteral("compileTarget")).toObject();
        outTarget->modFolder = c.value(QStringLiteral("modFolder")).toString();
        outTarget->outputPbrmPath = c.value(QStringLiteral("outputPbrmPath")).toString();
        outTarget->outputTextureDir = c.value(QStringLiteral("outputTextureDir")).toString();
        outTarget->relativeTexturePrefix = c.value(QStringLiteral("relativeTexturePrefix")).toString();
        outTarget->baseName = c.value(QStringLiteral("baseName")).toString();
        outTarget->packIntoOpaqueBaseColorAlpha = c.value(QStringLiteral("packIntoOpaqueBaseColorAlpha")).toBool(true);
        if (c.contains(QStringLiteral("normalPackMode"))) {
            const int m = std::clamp(c.value(QStringLiteral("normalPackMode")).toInt(int(NormalPackMode::PureBc5)), 0, 2);
            outTarget->normalPackMode = static_cast<NormalPackMode>(m);
            outTarget->packIntoNormalBA = (outTarget->normalPackMode != NormalPackMode::PureBc5);
        } else {
            // Default to PureBc5 for maximum normal precision (users can opt into SmartAuto or AlwaysPack).
            outTarget->normalPackMode = NormalPackMode::PureBc5;
            outTarget->packIntoNormalBA = false;
        }
        outTarget->allowCrossSlotPacking = c.value(QStringLiteral("allowCrossSlotPacking")).toBool(true);
        outTarget->foldConstantChannels = c.value(QStringLiteral("foldConstantChannels")).toBool(true);
        outTarget->toksvigRoughnessMips = c.value(QStringLiteral("toksvigRoughnessMips")).toBool(true);
        outTarget->grayscaleChromaThreshold = std::clamp(c.value(QStringLiteral("grayscaleChromaThreshold")).toInt(4), 0, 16);
        outTarget->lastCompiledFiles.clear();
        for (const QJsonValue& v : c.value(QStringLiteral("lastCompiledFiles")).toArray())
            outTarget->lastCompiledFiles.append(v.toString());
        outTarget->lastOutputHashes.clear();
        const QJsonObject hashes = c.value(QStringLiteral("lastOutputHashes")).toObject();
        for (auto it = hashes.constBegin(); it != hashes.constEnd(); ++it)
            outTarget->lastOutputHashes.insert(it.key(), it.value().toString());
    }
    return true;
}

bool decompileToSource(const Pbr::MaterialDocument& doc,
                       const QString& textureRoot,
                       const QString& outputDir,
                       const QString& baseName,
                       QString* outSourcePath,
                       int* outExtractedCount,
                       QString* error)
{
    QDir dir(outputDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (error) *error = QStringLiteral("Failed to create decompile directory: %1").arg(outputDir);
        return false;
    }

    const QVector<PackInput> inputs = extractInputsFromDocument(doc, textureRoot);
    Pbr::MaterialDocument unpackedDoc = doc;
    int extracted = 0;

    for (const PackInput& in : inputs) {
        QString loadErr;
        QImage src = loadInputImage(in, textureRoot, &loadErr);
        if (src.isNull()) {
            if (error) *error = loadErr;
            return false;
        }
        const QString outFile = dir.filePath(QStringLiteral("%1_%2.png").arg(baseName, in.paramName));
        QImage outImg(src.width(), src.height(), QImage::Format_ARGB32);
        const QString swiz = in.sourceSwizzle.isEmpty() ? channelLetters(0, in.channels) : in.sourceSwizzle;

        for (int y = 0; y < src.height(); ++y) {
            const auto* sRow = reinterpret_cast<const QRgb*>(src.constScanLine(y));
            auto* dRow = reinterpret_cast<QRgb*>(outImg.scanLine(y));
            for (int x = 0; x < src.width(); ++x) {
                const QRgb px = sRow[x];
                if (in.channels == 1) {
                    const int v = readPixelChannel(px, channelIndexFromChar(swiz.at(0)));
                    dRow[x] = qRgba(v, v, v, 255);
                } else if (in.channels == 2) {
                    const int r = readPixelChannel(px, channelIndexFromChar(swiz.at(0)));
                    const int g = readPixelChannel(px, channelIndexFromChar(swiz.size() > 1 ? swiz.at(1) : QLatin1Char('g')));
                    dRow[x] = qRgba(r, g, 255, 255);
                } else if (in.channels == 4) {
                    const int r = readPixelChannel(px, channelIndexFromChar(swiz.at(0)));
                    const int g = readPixelChannel(px, channelIndexFromChar(swiz.size() > 1 ? swiz.at(1) : QLatin1Char('g')));
                    const int b = readPixelChannel(px, channelIndexFromChar(swiz.size() > 2 ? swiz.at(2) : QLatin1Char('b')));
                    const int a = readPixelChannel(px, channelIndexFromChar(swiz.size() > 3 ? swiz.at(3) : QLatin1Char('a')));
                    dRow[x] = qRgba(r, g, b, a);
                } else {
                    const int r = readPixelChannel(px, channelIndexFromChar(swiz.at(0)));
                    const int g = readPixelChannel(px, channelIndexFromChar(swiz.size() > 1 ? swiz.at(1) : QLatin1Char('g')));
                    const int b = readPixelChannel(px, channelIndexFromChar(swiz.size() > 2 ? swiz.at(2) : QLatin1Char('b')));
                    dRow[x] = qRgba(r, g, b, 255);
                }
            }
        }
        if (!outImg.save(outFile, "PNG")) {
            if (error) *error = QStringLiteral("Failed to write unpacked PNG: %1").arg(outFile);
            return false;
        }
        ++extracted;

        // Wire the unpacked PNG back into the authoring document via swap* / path so preview works live.
        auto wireSwap = [&](const QString& slotKey, const QString& swapKey) {
            Pbr::TextureSlotState st = unpackedDoc.textureSlot(QStringLiteral("UV0"), slotKey);
            st.enabled = true;
            st.values.remove(QStringLiteral("link_") + in.paramName);
            if (swapKey.isEmpty()) {
                st.path = outFile;
                st.values.remove(QStringLiteral("swapR"));
                st.values.remove(QStringLiteral("swapG"));
                st.values.remove(QStringLiteral("swapB"));
            } else {
                st.values.insert(swapKey, QJsonObject{{QStringLiteral("path"), outFile}, {QStringLiteral("channel"), QStringLiteral("R")}});
            }
            if (in.paramName == QLatin1String("curvature"))
                st.values.insert(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("Curvature"));
            unpackedDoc.setTextureSlot(QStringLiteral("UV0"), slotKey, st);
        };
        struct DecompMap { const char* param; const char* slot; const char* swap; };
        static const DecompMap kDecomp[] = {
            {"base_color", "primaryBaseColor", ""},
            {"geometry_opacity", "primaryBaseColor", "swapA"},
            {"base_weight", "primaryBaseExtras", "swapR"},
            {"base_diffuse_roughness", "primaryBaseExtras", "swapG"},
            {"geometry_normal", "primaryNormal", ""},
            {"geometry_height", "primaryNormal", "swapB"},
            {"curvature", "primaryNormal", "swapA"},
            {"specular_roughness", "primaryRmaos", "swapR"},
            {"base_metalness", "primaryRmaos", "swapG"},
            {"ambient_occlusion", "primaryRmaos", "swapB"},
            {"specular_weight", "primaryRmaos", "swapA"},
            {"porosity", "primaryRmaos", "swapA"},
            {"specular_color", "primarySpecularColor", ""},
            {"specular_ior", "primarySpecularColor", "swapA"},
            {"emission_color", "primaryEmissive", ""},
            {"emission_mask", "primaryEmissive", "swapA"},
            {"emission_luminance", "primaryEmissiveParams", "swapR"},
            {"fuzz_weight", "primarySurfaceEffects", "swapR"},
            {"fuzz_color", "primaryFuzzColor", ""},
            {"fuzz_roughness", "primaryFuzzColor", "swapA"},
            {"glints_weight", "primarySurfaceEffects", "swapG"},
            {"thin_film_thickness", "primarySurfaceEffects", "swapB"},
            {"thin_film_weight", "primarySurfaceEffects", "swapA"},
            {"thin_film_ior", "primaryThinFilmParams", "swapR"},
            {"geometry_coat_normal", "primaryCoat", ""},
            {"coat_roughness", "primaryCoat", "swapB"},
            {"coat_weight", "primaryCoat", "swapA"},
            {"coat_color", "primaryCoatColor", ""},
            {"coat_ior", "primaryCoatParams", "swapR"},
            {"coat_darkening", "primaryCoatParams", "swapG"},
            {"coat_roughness_anisotropy", "primaryCoatParams", "swapB"},
            {"transmission_color", "primaryTransmission", ""},
            {"transmission_weight", "primaryTransmission", "swapA"},
            {"transmission_depth", "primaryTransmissionParams", "swapR"},
            {"transmission_scatter_anisotropy", "primaryTransmissionParams", "swapG"},
            {"transmission_scatter", "primaryTransmissionScatter", ""},
            {"subsurface_color", "primarySubsurface", ""},
            {"subsurface_weight", "primarySubsurface", "swapA"},
            {"subsurface_radius", "primarySubsurfaceParams", "swapR"},
            {"subsurface_thickness", "primarySubsurfaceParams", "swapG"},
            {"subsurface_scatter_anisotropy", "primarySubsurfaceParams", "swapB"},
            {"subsurface_scale", "primarySubsurfaceParams", "swapA"},
            {"retroreflection_weight", "primaryRetroreflection", "swapR"},
            {"retroreflection_roughness", "primaryRetroreflection", "swapG"},
            {"specular_roughness_anisotropy", "primaryAnisotropy", "swapR"},
            {"geometry_tangent", "primaryAnisotropy", "swapG"},
            {"bent_normal", "primaryBentNormal", ""},
            {"detail_normal", "primaryDetailNormal", ""},
            {"detail_normal_mask", "primaryDetailNormal", "swapA"},
            {"dynamic_normal", "primaryDynamicNormal", ""},
            {"distortion", "primaryDistortion", ""},
            {"fresnel_rim_mask", "primaryFresnelRim", "swapR"},
            {"tint_mask_1", "primaryTintMask", "swapR"},
            {"tint_mask_2", "primaryTintMask", "swapG"},
            {"tint_mask_3", "primaryTintMask", "swapB"},
            {"tint_mask_4", "primaryTintMask", "swapA"},
            {"surface_state_mask_1", "primarySurfaceStateMasks", "swapR"},
            {"surface_state_mask_2", "primarySurfaceStateMasks", "swapG"},
            {"surface_state_mask_3", "primarySurfaceStateMasks", "swapB"},
            {"surface_state_mask_4", "primarySurfaceStateMasks", "swapA"},
            {"foliage_sway", "primaryFoliageAnim", "swapR"},
            {"foliage_branch", "primaryFoliageAnim", "swapG"},
            {"foliage_flutter", "primaryFoliageAnim", "swapB"},
            {"foliage_phase", "primaryFoliageAnim", "swapA"},
        };
        bool wired = false;
        for (const auto& dm : kDecomp) {
            if (in.paramName == QLatin1String(dm.param)) {
                wireSwap(QString::fromLatin1(dm.slot), QString::fromLatin1(dm.swap));
                wired = true;
                break;
            }
        }
        if (!wired && in.paramName.startsWith(QLatin1String("custom_"))) {
            wireSwap(QStringLiteral("primaryCustom_") + in.paramName.mid(7), {});
        }
    }

    SourceCompileTarget target;
    target.baseName = baseName;
    target.outputPbrmPath = doc.fileName();
    if (!doc.fileName().isEmpty()) {
        // Default outputTextureDir next to the mod's Textures folder if recognizable.
        const QFileInfo matFi(doc.fileName());
        target.outputTextureDir = matFi.absolutePath();
    }
    const QString srcPath = dir.filePath(baseName + QStringLiteral(".pbrmsrc"));
    if (!saveSourceFile(srcPath, unpackedDoc, target, error))
        return false;
    if (outSourcePath) *outSourcePath = srcPath;
    if (outExtractedCount) *outExtractedCount = extracted;
    return true;
}

} // namespace TexturePacker
