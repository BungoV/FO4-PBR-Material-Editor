#pragma once

#include "materialdocument.h"
#include "texturewriter.h"

#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QString>
#include <QVector>

// Source 2-style maximum-utilization channel bin-packer and PBRM v7 compiler.
//
// See docs/PBRM-v7-OpenPBR.md for the full .pbrmsrc -> .pbrm v7 specification
// and the collision-free OpenPBR parameter short-form abbreviation table.
namespace TexturePacker {

struct PackInput {
    QString paramName;      // Canonical OpenPBR / FO4CS parameter name (e.g. "specular_roughness")
    int channels = 1;       // 1 (scalar), 2 (RG normal/tangent/flow), 3 (RGB color), 4 (RGBA)
    bool isSrgb = false;    // True for sRGB color inputs (base_color, emission_color, subsurface_color)
    bool isNormal = false;  // True for RG tangent-space normal maps (renormalized mips)
    int width = 0;
    int height = 0;
    QString sourcePath;     // Loose or packed source texture path
    QString sourceSwizzle;  // Physical channels to read from sourcePath ("r", "g", "b", "a", "rg", "rgb", "rgba")
    QImage imageOverride;   // Optional in-memory source image (used by tests & live compositing)
    QJsonObject compileSettings; // Optional per-input gear settings (noMips, mipFilter, maxResolution, flipGreen, adjustments)
    bool linked = false;    // True when linked to an existing compiled .dds (pass-through, never re-packed)
    QString linkedRelativePath; // Portable relative path inside Textures/ for linked .dds
};

enum class NormalPackMode {
    SmartAuto = 0,   // Pack into N.A/B (BC7) only when it cuts texture count & preserves glossy/binary-mask quality
    AlwaysPack = 1,  // Always pack up to 2 stray linear maps into N.A/B (BC7) for minimum VRAM
    PureBc5 = 2      // Always keep geometry_normal pure BC5 RG for maximum normal precision
};

struct PackOptions {
    QString baseName = QStringLiteral("Material");
    QString outputTextureDir;        // Absolute output directory for compiled .dds files
    QString relativeTexturePrefix;   // Portable prefix for .pbrm "textures[]" (e.g. "clothes\\vaultsuit")
    bool opaqueBaseColor = true;     // True when geometry_opacity is not texture-driven
    bool packIntoOpaqueBaseColorAlpha = true; // Reuse linear BaseColor.A on Opaque BC7 maps
    bool packIntoNormalBA = false;   // Legacy bool mirror (false maps to PureBc5)
    NormalPackMode normalPackMode = NormalPackMode::PureBc5;
    bool allowCrossSlotPacking = true; // Bin-pack sparse linear channels across slots by resolution
    bool foldConstantChannels = true;  // Source 2-style: fold uniform-pixel channels to scalar constants
    bool toksvigRoughnessMips = true;
    bool generateMips = true;
    int grayscaleChromaThreshold = 4; // 0=off, 1=strict lossless, 4-6=ignores BC1/BC7/JPG chroma noise
    QHash<QString, QString> previousOutputHashes; // fileName -> hash for incremental skip-unchanged DDS
};

struct PackedChannelAssignment {
    int inputIndex = -1;
    QString paramName;
    QString token;          // Canonical short form (e.g. "bc", "r", "m", "ao", "n")
    int dstChannelOffset = 0; // 0=R, 1=G, 2=B, 3=A
    int dstChannelCount = 1;
    QString dstSwizzle;     // e.g. "rgb", "rg", "r", "g", "b", "a", or "rrr" for grayscale sRGB
    bool srgbBinding = false; // True when a 1-channel monochrome sRGB input needs shader sRGB->linear
};

struct PackedTextureOutput {
    QString fileName;       // e.g. "VaultSuit_bc_r.dds"
    QString relativePath;   // e.g. "clothes\\vaultsuit\\VaultSuit_bc_r.dds"
    int width = 0;
    int height = 0;
    TextureWriter::DdsFormat format = TextureWriter::DdsFormat::Bc7;
    bool isNormalMap = false;
    bool hasRoughnessInR = false;
    int roughnessChannel = -1;
    qint64 estimatedBytes = 0;
    QString contentHash;    // Deterministic hash of source inputs + format for incremental rebuilds
    bool upToDate = false;  // True when existing DDS matches contentHash and can be skipped
    bool linked = false;    // True when referencing an external shared .dds (pass-through)
    QVector<PackedChannelAssignment> assignments;
};

struct TextureBinding {
    int texIndex = -1;
    QString swizzle;        // "rgb", "rg", "r", "g", "b", "a", "rgba", "rrr"
    bool srgb = false;      // Explicit sRGB decode flag when monochrome color is packed in linear BC4/BC5
};

struct PackPlan {
    QVector<PackedTextureOutput> outputs;
    QHash<QString, TextureBinding> bindings; // paramName -> {texIndex, swizzle}
    QJsonObject foldedConstants;             // Uniform channels auto-folded to scalar/color constants
    qint64 beforeBytes = 0;
    qint64 afterBytes = 0;
};

// Canonical collision-free short token for an OpenPBR / FO4CS parameter name.
// Falls back to a sanitized short token for unknown custom parameters.
QString parameterToken(const QString& paramName);

// Complete canonical OpenPBR + FO4CS parameter -> short token map.
const QHash<QString, QString>& canonicalParameterTokens();

// Human-readable DDS format label ("BC4", "BC5", "BC7", "BC7 sRGB", "BC1").
QString formatLabel(TextureWriter::DdsFormat format);

// Estimate compressed DDS footprint (bytes, including full mip chain if generateMips).
qint64 estimateDdsBytes(int width, int height, TextureWriter::DdsFormat format, bool generateMips = true);

// Build a deterministic maximum-utilization bin-packing plan from active inputs.
PackPlan planPack(const QVector<PackInput>& inputs, const PackOptions& options);

// Cross-material content-hash dedup: scan compiled .pbrm files in the same mod folder and
// reuse any existing .dds whose contentHash matches a planned output (0 encode, 0 duplicate VRAM/disk).
int deduplicateAgainstModFolder(PackPlan& plan,
                                const QString& outputPbrmPath,
                                const QString& outputTextureDir);

// Execute a PackPlan: composite channels and write every output DDS via TextureWriter.
bool executePack(const PackPlan& plan,
                 const QVector<PackInput>& inputs,
                 const PackOptions& options,
                 QString* error = nullptr);

// Extract active texture-backed OpenPBR inputs from a MaterialDocument (v6 or v7/source).
QVector<PackInput> extractInputsFromDocument(const Pbr::MaterialDocument& doc,
                                             const QString& textureRoot,
                                             qint64* outBeforeBytes = nullptr);

// Build a compiled schemaVersion 7 .pbrm JSON object from a document + PackPlan.
QJsonObject buildCompiledV7Json(const Pbr::MaterialDocument& doc, const PackPlan& plan);

// Write a compiled schemaVersion 7 .pbrm file (with the 12-byte PBRM binary envelope).
bool saveCompiledV7(const QString& outputPbrmPath,
                    const Pbr::MaterialDocument& doc,
                    const PackPlan& plan,
                    QString* error = nullptr);

// Load a compiled schemaVersion 7 .pbrm JSON into a MaterialDocument (mapping
// textures[] + inputs{} + swizzles onto live preview/editor slots).
bool loadCompiledV7Json(const QJsonObject& v7Json,
                        Pbr::MaterialDocument* outDoc,
                        QString* error = nullptr);

struct SourceCompileTarget {
    QString modFolder;                       // Saved MO2 / deploy mod root folder
    QString outputPbrmPath;
    QString outputTextureDir;
    QString relativeTexturePrefix;
    QString baseName;
    bool packIntoOpaqueBaseColorAlpha = true;
    bool packIntoNormalBA = false;
    NormalPackMode normalPackMode = NormalPackMode::PureBc5;
    bool allowCrossSlotPacking = true;
    bool foldConstantChannels = true;
    bool toksvigRoughnessMips = true;
    int grayscaleChromaThreshold = 4;
    QStringList lastCompiledFiles;           // Tracked for stale-DDS cleanup on recompile
    QHash<QString, QString> lastOutputHashes; // fileName -> contentHash for incremental skip
};

// Execute a PackPlan (parallel DDS encode, skips up-to-date outputs, cleans stale outputs).
bool executePack(const PackPlan& plan,
                 const QVector<PackInput>& inputs,
                 const PackOptions& options,
                 const QStringList& previousCompiledFiles,
                 QStringList* outRemovedStaleFiles = nullptr,
                 int* outSkippedCount = nullptr,
                 QString* error = nullptr);

// Save / load .pbrmsrc authoring source files (FO4.PBRM.Source).
bool saveSourceFile(const QString& sourcePath,
                    const Pbr::MaterialDocument& doc,
                    const SourceCompileTarget& target,
                    QString* error = nullptr);
bool loadSourceFile(const QString& sourcePath,
                    Pbr::MaterialDocument* outDoc,
                    SourceCompileTarget* outTarget = nullptr,
                    QString* error = nullptr);

// Decompile a compiled (.pbrm v6/v7) material into unpacked lossless .png maps
// + a ready-to-edit .pbrmsrc authoring file in outputDir.
bool decompileToSource(const Pbr::MaterialDocument& doc,
                       const QString& textureRoot,
                       const QString& outputDir,
                       const QString& baseName,
                       QString* outSourcePath = nullptr,
                       int* outExtractedCount = nullptr,
                       QString* error = nullptr);

} // namespace TexturePacker
