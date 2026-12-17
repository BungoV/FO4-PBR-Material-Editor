#include "bgsmreader.h"
#include "textureimage.h"
#include "texturewriter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <future>

namespace Bgsm {

namespace {

constexpr quint32 BgsmSignature = 0x4D534742u; // 'BGSM'
constexpr quint32 BgemSignature = 0x4D454742u; // 'BGEM'

// Little-endian cursor with a sticky failure flag: any out-of-bounds read
// poisons the parse instead of returning garbage.
struct Cursor {
    const QByteArray& data;
    int offset = 0;
    bool ok = true;

    bool has(int bytes) { ok = ok && offset + bytes <= data.size(); return ok; }
    quint8 u8() { if (!has(1)) return 0; return quint8(data[offset++]); }
    bool boolean() { return u8() != 0; }
    quint32 u32() {
        if (!has(4)) return 0;
        const auto* bytes = reinterpret_cast<const uchar*>(data.constData() + offset);
        offset += 4;
        return quint32(bytes[0]) | quint32(bytes[1]) << 8 | quint32(bytes[2]) << 16 | quint32(bytes[3]) << 24;
    }
    float f32() { const quint32 raw = u32(); float value; memcpy(&value, &raw, 4); return value; }
    QVector3D color() { const float r = f32(), g = f32(), b = f32(); return {r, g, b}; }
    QString string() {
        const quint32 length = u32();
        if (!ok || length > 4096 || !has(int(length))) { ok = false; return {}; }
        QByteArray raw = data.mid(offset, int(length));
        offset += int(length);
        // Length includes a trailing null.
        if (raw.endsWith('\0')) raw.chop(1);
        return QString::fromLatin1(raw);
    }
};

AlphaBlendMode blendModeFor(quint8 a, quint32 b, quint32 c)
{
    if (a == 0 && b == 6 && c == 7) return AlphaBlendMode::Unknown;
    if (a == 0 && b == 0 && c == 0) return AlphaBlendMode::None;
    if (a == 1 && b == 6 && c == 7) return AlphaBlendMode::Standard;
    if (a == 1 && b == 6 && c == 0) return AlphaBlendMode::Additive;
    if (a == 1 && b == 4 && c == 1) return AlphaBlendMode::Multiplicative;
    return AlphaBlendMode::Unknown;
}

// BaseMaterialFile::Deserialize — the shared header.
void readHeader(Cursor& cursor, Material& material)
{
    material.version = cursor.u32();
    const quint32 tileFlags = cursor.u32();
    material.tileU = (tileFlags & 2) != 0;
    material.tileV = (tileFlags & 1) != 0;
    material.uOffset = cursor.f32();
    material.vOffset = cursor.f32();
    material.uScale = cursor.f32();
    material.vScale = cursor.f32();
    material.alpha = cursor.f32();
    const quint8 blend0 = cursor.u8();
    const quint32 blend1 = cursor.u32();
    const quint32 blend2 = cursor.u32();
    material.blendMode = blendModeFor(blend0, blend1, blend2);
    material.alphaTestRef = cursor.u8();
    material.alphaTest = cursor.boolean();
    material.zBufferWrite = cursor.boolean();
    material.zBufferTest = cursor.boolean();
    material.screenSpaceReflections = cursor.boolean();
    material.wetnessControlScreenSpaceReflections = cursor.boolean();
    material.decal = cursor.boolean();
    material.twoSided = cursor.boolean();
    material.decalNoFade = cursor.boolean();
    material.nonOccluder = cursor.boolean();
    material.refraction = cursor.boolean();
    material.refractionFalloff = cursor.boolean();
    material.refractionPower = cursor.f32();
    if (material.version < 10) {
        material.environmentMapping = cursor.boolean();
        material.environmentMappingMaskScale = cursor.f32();
    } else {
        material.depthBias = cursor.boolean();
    }
    material.grayscaleToPaletteColor = cursor.boolean();
    if (material.version >= 6)
        material.maskWrites = cursor.u8();
}

void readBgsm(Cursor& cursor, Material& material)
{
    material.diffuseTexture = cursor.string();
    material.normalTexture = cursor.string();
    material.smoothSpecTexture = cursor.string();
    material.greyscaleTexture = cursor.string();
    if (material.version > 2) {
        material.glowTexture = cursor.string();
        material.wrinklesTexture = cursor.string();
        material.specularTexture = cursor.string();
        material.lightingTexture = cursor.string();
        material.flowTexture = cursor.string();
        if (material.version >= 17)
            material.distanceFieldAlphaTexture = cursor.string();
    } else {
        material.envmapTexture = cursor.string();
        material.glowTexture = cursor.string();
        material.innerLayerTexture = cursor.string();
        material.wrinklesTexture = cursor.string();
        material.displacementTexture = cursor.string();
    }
    material.enableEditorAlphaRef = cursor.boolean();
    if (material.version >= 8) {
        material.translucency = cursor.boolean();
        material.translucencyThickObject = cursor.boolean();
        material.translucencyMixAlbedo = cursor.boolean();
        material.translucencySubsurfaceColor = cursor.color();
        material.translucencyTransmissiveScale = cursor.f32();
        material.translucencyTurbulence = cursor.f32();
    } else {
        material.rimLighting = cursor.boolean();
        material.rimPower = cursor.f32();
        material.backLightPower = cursor.f32();
        material.subsurfaceLighting = cursor.boolean();
        material.subsurfaceLightingRolloff = cursor.f32();
    }
    material.specularEnabled = cursor.boolean();
    material.specularColor = cursor.color();
    material.specularMult = cursor.f32();
    material.smoothness = cursor.f32();
    material.fresnelPower = cursor.f32();
    material.wetnessSpecScale = cursor.f32();
    material.wetnessSpecPowerScale = cursor.f32();
    material.wetnessSpecMinvar = cursor.f32();
    if (material.version < 10)
        material.wetnessEnvMapScale = cursor.f32();
    material.wetnessFresnelPower = cursor.f32();
    material.wetnessMetalness = cursor.f32();
    if (material.version > 2) {
        material.pbr = cursor.boolean();
        if (material.version >= 9) {
            material.customPorosity = cursor.boolean();
            material.porosityValue = cursor.f32();
        }
    }
    material.rootMaterialPath = cursor.string();
    material.anisoLighting = cursor.boolean();
    material.emitEnabled = cursor.boolean();
    if (material.emitEnabled)
        material.emittanceColor = cursor.color();
    material.emittanceMult = cursor.f32();
    material.modelSpaceNormals = cursor.boolean();
    material.externalEmittance = cursor.boolean();
    if (material.version >= 12)
        material.lumEmittance = cursor.f32();
    if (material.version >= 13) {
        material.useAdaptiveEmissive = cursor.boolean();
        material.adaptiveEmissiveExposureOffset = cursor.f32();
        material.adaptiveEmissiveExposureMin = cursor.f32();
        material.adaptiveEmissiveExposureMax = cursor.f32();
    }
    if (material.version < 8)
        material.backLighting = cursor.boolean();
    material.receiveShadows = cursor.boolean();
    material.hideSecret = cursor.boolean();
    material.castShadows = cursor.boolean();
    material.dissolveFade = cursor.boolean();
    material.assumeShadowmask = cursor.boolean();
    material.glowmap = cursor.boolean();
    if (material.version < 7) {
        material.environmentMappingWindow = cursor.boolean();
        material.environmentMappingEye = cursor.boolean();
    }
    material.hair = cursor.boolean();
    material.hairTintColor = cursor.color();
    material.tree = cursor.boolean();
    material.facegen = cursor.boolean();
    material.skinTint = cursor.boolean();
    material.tessellate = cursor.boolean();
    if (material.version < 3) {
        material.displacementTextureBias = cursor.f32();
        material.displacementTextureScale = cursor.f32();
        material.tessellationPnScale = cursor.f32();
        material.tessellationBaseFactor = cursor.f32();
        material.tessellationFadeDistance = cursor.f32();
    }
    material.grayscaleToPaletteScale = cursor.f32();
    if (material.version >= 1)
        material.skewSpecularAlpha = cursor.boolean();
    if (material.version >= 3) {
        material.terrain = cursor.boolean();
        if (material.terrain) {
            if (material.version == 3)
                cursor.u32(); // UnkInt1
            material.terrainThresholdFalloff = cursor.f32();
            material.terrainTilingDistance = cursor.f32();
            material.terrainRotationAngle = cursor.f32();
        }
    }
}

void readBgem(Cursor& cursor, Material& material)
{
    material.baseTexture = cursor.string();
    material.greyscaleTexture = cursor.string();
    material.envmapTexture = cursor.string();
    material.normalTexture = cursor.string();
    material.envmapMaskTexture = cursor.string();
    if (material.version >= 11) {
        material.specularTexture = cursor.string();
        material.lightingTexture = cursor.string();
        material.glowTexture = cursor.string();
    }
    if (material.version >= 21) {
        material.glassRoughnessScratch = cursor.string();
        material.glassDirtOverlay = cursor.string();
        material.glassEnabled = cursor.boolean();
        if (material.glassEnabled) {
            material.glassFresnelColor = cursor.color();
            material.glassBlurScaleBase = cursor.f32();
            if (material.version >= 22)
                material.glassBlurScaleFactor = cursor.f32();
            material.glassRefractionScaleBase = cursor.f32();
        }
    }
    if (material.version >= 10) {
        material.environmentMapping = cursor.boolean();
        material.environmentMappingMaskScale = cursor.f32();
    }
    material.bloodEnabled = cursor.boolean();
    material.effectLightingEnabled = cursor.boolean();
    material.falloffEnabled = cursor.boolean();
    material.falloffColorEnabled = cursor.boolean();
    material.grayscaleToPaletteAlpha = cursor.boolean();
    material.softEnabled = cursor.boolean();
    material.baseColor = cursor.color();
    material.baseColorScale = cursor.f32();
    material.falloffStartAngle = cursor.f32();
    material.falloffStopAngle = cursor.f32();
    material.falloffStartOpacity = cursor.f32();
    material.falloffStopOpacity = cursor.f32();
    material.lightingInfluence = cursor.f32();
    material.envmapMinLOD = cursor.u8();
    material.softDepth = cursor.f32();
    if (material.version >= 11)
        material.emittanceColor = cursor.color();
    if (material.version >= 15) {
        material.adaptiveEmissiveExposureOffset = cursor.f32();
        material.adaptiveEmissiveExposureMin = cursor.f32();
        material.adaptiveEmissiveExposureMax = cursor.f32();
    }
    if (material.version >= 16)
        material.glowmap = cursor.boolean();
    if (material.version >= 20)
        material.effectPbrSpecular = cursor.boolean();
}

// Materials also ship as JSON in the wild (the Material Editor's DataMember
// names; the engine accepts them). Keys are sparse over the binary defaults.
bool readJsonMaterial(const QJsonObject& object, Kind kindHint, bool hasKindHint, Material* material, QString* error)
{
    Material parsed;
    const auto jstr = [&object](const char* key, const QString& fallback = {}) {
        return object.value(QLatin1String(key)).toString(fallback);
    };
    const auto jbool = [&object](const char* key, bool fallback = false) {
        return object.value(QLatin1String(key)).toBool(fallback);
    };
    const auto jfloat = [&object](const char* key, float fallback = 0.0f) {
        return float(object.value(QLatin1String(key)).toDouble(fallback));
    };
    const auto jcolor = [&object](const char* key, const QVector3D& fallback) {
        const QString hex = object.value(QLatin1String(key)).toString();
        if (hex.size() != 7 || !hex.startsWith(QLatin1Char('#'))) return fallback;
        bool ok = false;
        const uint value = hex.mid(1).toUInt(&ok, 16);
        if (!ok) return fallback;
        return QVector3D(((value >> 16) & 0xFF) / 255.0f, ((value >> 8) & 0xFF) / 255.0f, (value & 0xFF) / 255.0f);
    };
    parsed.kind = hasKindHint ? kindHint
        : ((object.contains(QLatin1String("sBaseTexture")) || object.contains(QLatin1String("bBloodEnabled")))
            ? Kind::Bgem : Kind::Bgsm);
    // JSON carries no version; route the FO76 conversion profile off marker keys.
    const bool fallout76 = object.contains(QLatin1String("bPBR")) || object.contains(QLatin1String("bTranslucency"))
        || object.contains(QLatin1String("bCustomPorosity")) || object.contains(QLatin1String("sLightingTexture"))
        || object.contains(QLatin1String("bEffectPbrSpecular")) || object.contains(QLatin1String("bGlassEnabled"));
    parsed.version = fallout76 ? 20 : 2;
    // Shared header.
    parsed.tileU = jbool("bTileU", true);
    parsed.tileV = jbool("bTileV", true);
    parsed.uOffset = jfloat("fUOffset");
    parsed.vOffset = jfloat("fVOffset");
    parsed.uScale = jfloat("fUScale", 1.0f);
    parsed.vScale = jfloat("fVScale", 1.0f);
    parsed.alpha = jfloat("fAlpha", 1.0f);
    const QString blend = jstr("eAlphaBlendMode", QStringLiteral("None"));
    parsed.blendMode = blend.compare(QLatin1String("Standard"), Qt::CaseInsensitive) == 0 ? AlphaBlendMode::Standard
        : blend.compare(QLatin1String("Additive"), Qt::CaseInsensitive) == 0 ? AlphaBlendMode::Additive
        : blend.compare(QLatin1String("Multiplicative"), Qt::CaseInsensitive) == 0 ? AlphaBlendMode::Multiplicative
        : blend.compare(QLatin1String("Unknown"), Qt::CaseInsensitive) == 0 ? AlphaBlendMode::Unknown
        : AlphaBlendMode::None;
    parsed.alphaTestRef = quint8(object.value(QLatin1String("fAlphaTestRef")).toDouble(128));
    parsed.alphaTest = jbool("bAlphaTest");
    parsed.zBufferWrite = jbool("bZBufferWrite", true);
    parsed.zBufferTest = jbool("bZBufferTest", true);
    parsed.screenSpaceReflections = jbool("bScreenSpaceReflections");
    parsed.wetnessControlScreenSpaceReflections = jbool("bWetnessControl_ScreenSpaceReflections");
    parsed.decal = jbool("bDecal");
    parsed.twoSided = jbool("bTwoSided");
    parsed.decalNoFade = jbool("bDecalNoFade");
    parsed.nonOccluder = jbool("bNonOccluder");
    parsed.refraction = jbool("bRefraction");
    parsed.refractionFalloff = jbool("bRefractionFalloff");
    parsed.refractionPower = jfloat("fRefractionPower");
    parsed.environmentMapping = jbool("bEnvironmentMapping");
    parsed.environmentMappingMaskScale = jfloat("fEnvironmentMappingMaskScale", 1.0f);
    parsed.depthBias = jbool("bDepthBias");
    parsed.grayscaleToPaletteColor = jbool("bGrayscaleToPaletteColor");
    if (parsed.kind == Kind::Bgsm) {
        parsed.diffuseTexture = jstr("sDiffuseTexture");
        parsed.normalTexture = jstr("sNormalTexture");
        parsed.smoothSpecTexture = jstr("sSmoothSpecTexture");
        parsed.greyscaleTexture = jstr("sGreyscaleTexture");
        parsed.envmapTexture = jstr("sEnvmapTexture");
        parsed.glowTexture = jstr("sGlowTexture");
        parsed.innerLayerTexture = jstr("sInnerLayerTexture");
        parsed.wrinklesTexture = jstr("sWrinklesTexture");
        parsed.displacementTexture = jstr("sDisplacementTexture");
        parsed.specularTexture = jstr("sSpecularTexture");
        parsed.lightingTexture = jstr("sLightingTexture");
        parsed.flowTexture = jstr("sFlowTexture");
        parsed.distanceFieldAlphaTexture = jstr("sDistanceFieldAlphaTexture");
        parsed.enableEditorAlphaRef = jbool("bEnableEditorAlphaRef");
        parsed.translucency = jbool("bTranslucency");
        parsed.translucencyThickObject = jbool("bTranslucencyThickObject");
        parsed.translucencyMixAlbedo = jbool("bTranslucencyMixAlbedoWithSubsurfaceColor");
        parsed.translucencySubsurfaceColor = jcolor("cTranslucencySubsurfaceColor", parsed.translucencySubsurfaceColor);
        parsed.translucencyTransmissiveScale = jfloat("fTranslucencyTransmissiveScale");
        parsed.translucencyTurbulence = jfloat("fTranslucencyTurbulence");
        parsed.rimLighting = jbool("bRimLighting");
        parsed.rimPower = jfloat("fRimPower", 2.0f);
        parsed.backLightPower = jfloat("fBackLightPower");
        parsed.subsurfaceLighting = jbool("bSubsurfaceLighting");
        parsed.subsurfaceLightingRolloff = jfloat("fSubsurfaceLightingRolloff", 0.3f);
        parsed.specularEnabled = jbool("bSpecularEnabled");
        parsed.specularColor = jcolor("cSpecularColor", parsed.specularColor);
        parsed.specularMult = jfloat("fSpecularMult", 1.0f);
        parsed.smoothness = jfloat("fSmoothness", 1.0f);
        parsed.fresnelPower = jfloat("fFresnelPower", 5.0f);
        parsed.wetnessSpecScale = jfloat("fWetnessControl_SpecScale", -1.0f);
        parsed.wetnessSpecPowerScale = jfloat("fWetnessControl_SpecPowerScale", -1.0f);
        parsed.wetnessSpecMinvar = jfloat("fWetnessControl_SpecMinvar", -1.0f);
        parsed.wetnessEnvMapScale = jfloat("fWetnessControl_EnvMapScale", -1.0f);
        parsed.wetnessFresnelPower = jfloat("fWetnessControl_FresnelPower", -1.0f);
        parsed.wetnessMetalness = jfloat("fWetnessControl_Metalness", -1.0f);
        parsed.pbr = jbool("bPBR");
        parsed.customPorosity = jbool("bCustomPorosity");
        parsed.porosityValue = jfloat("fPorosityValue");
        parsed.rootMaterialPath = jstr("sRootMaterialPath");
        parsed.anisoLighting = jbool("bAnisoLighting");
        parsed.emitEnabled = jbool("bEmitEnabled");
        parsed.emittanceColor = jcolor("cEmittanceColor", parsed.emittanceColor);
        parsed.emittanceMult = jfloat("fEmittanceMult", 1.0f);
        parsed.modelSpaceNormals = jbool("bModelSpaceNormals");
        parsed.externalEmittance = jbool("bExternalEmittance");
        parsed.lumEmittance = jfloat("fLumEmittance");
        parsed.useAdaptiveEmissive = jbool("bUseAdaptativeEmissive");
        parsed.adaptiveEmissiveExposureOffset = jfloat("fAdaptativeEmissive_ExposureOffset");
        parsed.adaptiveEmissiveExposureMin = jfloat("fAdaptativeEmissive_FinalExposureMin");
        parsed.adaptiveEmissiveExposureMax = jfloat("fAdaptativeEmissive_FinalExposureMax");
        parsed.backLighting = jbool("bBackLighting");
        parsed.receiveShadows = jbool("bReceiveShadows");
        parsed.hideSecret = jbool("bHideSecret");
        parsed.castShadows = jbool("bCastShadows");
        parsed.dissolveFade = jbool("bDissolveFade");
        parsed.assumeShadowmask = jbool("bAssumeShadowmask");
        parsed.glowmap = jbool("bGlowmap");
        parsed.environmentMappingWindow = jbool("bEnvironmentMappingWindow");
        parsed.environmentMappingEye = jbool("bEnvironmentMappingEye");
        parsed.hair = jbool("bHair");
        parsed.hairTintColor = jcolor("cHairTintColor", parsed.hairTintColor);
        parsed.tree = jbool("bTree");
        parsed.facegen = jbool("bFacegen");
        parsed.skinTint = jbool("bSkinTint");
        parsed.tessellate = jbool("bTessellate");
        parsed.displacementTextureBias = jfloat("fDisplacementTextureBias", -0.5f);
        parsed.displacementTextureScale = jfloat("fDisplacementTextureScale", 10.0f);
        parsed.tessellationPnScale = jfloat("fTessellationPnScale", 1.0f);
        parsed.tessellationBaseFactor = jfloat("fTessellationBaseFactor", 1.0f);
        parsed.tessellationFadeDistance = jfloat("fTessellationFadeDistance");
        parsed.grayscaleToPaletteScale = jfloat("fGrayscaleToPaletteScale", 1.0f);
        parsed.skewSpecularAlpha = jbool("bSkewSpecularAlpha");
        parsed.terrain = jbool("bTerrain");
        parsed.terrainThresholdFalloff = jfloat("fTerrainThresholdFalloff");
        parsed.terrainTilingDistance = jfloat("fTerrainTilingDistance");
        parsed.terrainRotationAngle = jfloat("fTerrainRotationAngle");
    } else {
        parsed.baseTexture = jstr("sBaseTexture");
        parsed.greyscaleTexture = jstr("sGrayscaleTexture");
        parsed.envmapTexture = jstr("sEnvmapTexture");
        parsed.normalTexture = jstr("sNormalTexture");
        parsed.envmapMaskTexture = jstr("sEnvmapMaskTexture");
        parsed.specularTexture = jstr("sSpecularTexture");
        parsed.lightingTexture = jstr("sLightingTexture");
        parsed.glowTexture = jstr("sGlowTexture");
        parsed.glassRoughnessScratch = jstr("sGlassRoughnessScratch");
        parsed.glassDirtOverlay = jstr("sGlassDirtOverlay");
        parsed.glassEnabled = jbool("bGlassEnabled");
        parsed.glassFresnelColor = jcolor("cGlassFresnelColor", parsed.glassFresnelColor);
        parsed.glassRefractionScaleBase = jfloat("fGlassRefractionScaleBase");
        parsed.glassBlurScaleBase = jfloat("fGlassBlurScaleBase");
        parsed.glassBlurScaleFactor = jfloat("fGlassBlurScaleFactor");
        parsed.bloodEnabled = jbool("bBloodEnabled");
        parsed.effectLightingEnabled = jbool("bEffectLightingEnabled");
        parsed.falloffEnabled = jbool("bFalloffEnabled");
        parsed.falloffColorEnabled = jbool("bFalloffColorEnabled");
        parsed.grayscaleToPaletteAlpha = jbool("bGrayscaleToPaletteAlpha");
        parsed.softEnabled = jbool("bSoftEnabled");
        parsed.baseColor = jcolor("cBaseColor", parsed.baseColor);
        parsed.baseColorScale = jfloat("fBaseColorScale", 1.0f);
        parsed.falloffStartAngle = jfloat("fFalloffStartAngle");
        parsed.falloffStopAngle = jfloat("fFalloffStopAngle");
        parsed.falloffStartOpacity = jfloat("fFalloffStartOpacity");
        parsed.falloffStopOpacity = jfloat("fFalloffStopOpacity");
        parsed.lightingInfluence = jfloat("fLightingInfluence");
        parsed.envmapMinLOD = quint8(object.value(QLatin1String("iEnvmapMinLOD")).toDouble(0));
        parsed.softDepth = jfloat("fSoftDepth");
        parsed.emittanceColor = jcolor("cEmittanceColor", parsed.emittanceColor);
        parsed.glowmap = jbool("bGlowmap");
        parsed.effectPbrSpecular = jbool("bEffectPbrSpecular");
    }
    const QJsonObject srcObj = object.value(QLatin1String("_editorSource")).toObject();
    if (!srcObj.isEmpty()) {
        parsed.opacitySource = srcObj.value(QLatin1String("opacitySource")).toString();
        parsed.smoothnessSource = srcObj.value(QLatin1String("smoothnessSource")).toString();
        parsed.specularMaskSource = srcObj.value(QLatin1String("specularMaskSource")).toString();
        parsed.compiledOutputPath = srcObj.value(QLatin1String("compiledOutputPath")).toString();
        parsed.linkedPbrSourcePath = srcObj.value(QLatin1String("linkedPbrSource")).toString();
    }
    Q_UNUSED(error);
    *material = parsed;
    return true;
}

bool readBinary(const QByteArray& data, Material* material, QString* error)
{
    Cursor cursor{data};
    const quint32 signature = cursor.u32();
    Material parsed;
    if (signature == BgsmSignature) parsed.kind = Kind::Bgsm;
    else if (signature == BgemSignature) parsed.kind = Kind::Bgem;
    else {
        if (error) *error = QStringLiteral("Not a BGSM/BGEM material (invalid signature).");
        return false;
    }
    readHeader(cursor, parsed);
    if (parsed.version > 22) {
        if (error) *error = QStringLiteral("Unsupported material version %1 (known versions are 2-22).").arg(parsed.version);
        return false;
    }
    if (parsed.kind == Kind::Bgsm) readBgsm(cursor, parsed);
    else readBgem(cursor, parsed);
    if (!cursor.ok) {
        if (error) *error = QStringLiteral("Material data is truncated or malformed.");
        return false;
    }
    *material = parsed;
    return true;
}

bool readDetect(const QByteArray& data, Kind kindHint, bool hasKindHint, Material* material, QString* error)
{
    if (!material) return false;
    // JSON-form materials start with '{' after optional whitespace/BOM.
    int first = 0;
    while (first < data.size() && (uchar(data[first]) <= ' ' || uchar(data[first]) == 0xEF
        || uchar(data[first]) == 0xBB || uchar(data[first]) == 0xBF))
        ++first;
    if (first < data.size() && data[first] == '{') {
        QJsonParseError parseError;
        const QJsonDocument json = QJsonDocument::fromJson(data.mid(first), &parseError);
        if (parseError.error != QJsonParseError::NoError || !json.isObject()) {
            if (error) *error = QStringLiteral("Invalid JSON material: %1").arg(parseError.errorString());
            return false;
        }
        return readJsonMaterial(json.object(), kindHint, hasKindHint, material, error);
    }
    return readBinary(data, material, error);
}

} // namespace

bool read(const QByteArray& data, Material* material, QString* error)
{
    return readDetect(data, Kind::Bgsm, false, material, error);
}

bool readFile(const QString& fileName, Material* material, QString* error)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    // The extension decides the kind for JSON materials; binary self-identifies.
    const bool bgem = fileName.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)
        || fileName.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive);
    return readDetect(file.readAll(), bgem ? Kind::Bgem : Kind::Bgsm, true, material, error);
}

bool resolveRootChain(Material* material, const MaterialLookup& lookup, QString* error)
{
    if (!material || !lookup) return false;
    // Case/slash-normalized visited set guards template cycles.
    const auto normalized = [](const QString& path) {
        QString key = path.toLower();
        key.replace(QLatin1Char('/'), QLatin1Char('\\'));
        return key;
    };
    QSet<QString> visited;
    Material* child = material;
    Material root;
    QString rootPath = child->rootMaterialPath;
    while (!rootPath.trimmed().isEmpty()) {
        const QString key = normalized(rootPath);
        if (visited.contains(key)) {
            // Revisiting a template is not a failure, and vanilla Fallout 4
            // depends on that: Template/DefaultTemplate_Wet.bgsm names ITSELF
            // as its root, and roughly 3400 of the 6616 vanilla materials
            // inherit through it. Treating that as an error flagged half the
            // corpus over a template that had already resolved correctly.
            //
            // Stopping here loses nothing either way. Every pass only fills
            // fields the child left EMPTY, so a template already walked has no
            // remaining field it could contribute -- a second lap is a no-op by
            // construction, whether the loop is a deliberate self-reference or
            // a genuine A->B->A authoring mistake. The chain is complete; the
            // only real failure is a root that cannot be resolved at all, and
            // that is still reported below.
            return true;
        }
        visited.insert(key);
        QByteArray data;
        if (!lookup(rootPath, &data)) {
            if (error) *error = QStringLiteral("Root material could not be resolved: %1").arg(rootPath);
            return false;
        }
        if (!read(data, &root, error)) return false;
        if (root.kind != material->kind) {
            if (error) *error = QStringLiteral("Root material kind differs from the child: %1").arg(rootPath);
            return false;
        }
        // Borrow textures the child left empty — the well-defined half of
        // template inheritance (the binary stores scalars completely, so
        // scalar fields always stay the child's).
        const auto borrow = [](QString& childField, const QString& rootField) {
            if (childField.trimmed().isEmpty()) childField = rootField;
        };
        borrow(material->diffuseTexture, root.diffuseTexture);
        borrow(material->normalTexture, root.normalTexture);
        borrow(material->smoothSpecTexture, root.smoothSpecTexture);
        borrow(material->greyscaleTexture, root.greyscaleTexture);
        borrow(material->envmapTexture, root.envmapTexture);
        borrow(material->glowTexture, root.glowTexture);
        borrow(material->innerLayerTexture, root.innerLayerTexture);
        borrow(material->wrinklesTexture, root.wrinklesTexture);
        borrow(material->displacementTexture, root.displacementTexture);
        borrow(material->specularTexture, root.specularTexture);
        borrow(material->lightingTexture, root.lightingTexture);
        borrow(material->flowTexture, root.flowTexture);
        borrow(material->distanceFieldAlphaTexture, root.distanceFieldAlphaTexture);
        borrow(material->baseTexture, root.baseTexture);
        borrow(material->envmapMaskTexture, root.envmapMaskTexture);
        borrow(material->glassRoughnessScratch, root.glassRoughnessScratch);
        borrow(material->glassDirtOverlay, root.glassDirtOverlay);
        rootPath = root.rootMaterialPath;
        child = &root;
    }
    return true;
}

QByteArray writeJson(const Material& m)
{
    auto hexColor = [](const QVector3D& c) {
        const int r = std::clamp(int(std::lround(c.x() * 255.0f)), 0, 255);
        const int g = std::clamp(int(std::lround(c.y() * 255.0f)), 0, 255);
        const int b = std::clamp(int(std::lround(c.z() * 255.0f)), 0, 255);
        return QStringLiteral("#%1%2%3")
            .arg(r, 2, 16, QLatin1Char('0'))
            .arg(g, 2, 16, QLatin1Char('0'))
            .arg(b, 2, 16, QLatin1Char('0'))
            .toUpper();
    };
    QJsonObject o;
    o.insert(QStringLiteral("bTileU"), m.tileU);
    o.insert(QStringLiteral("bTileV"), m.tileV);
    o.insert(QStringLiteral("fUOffset"), double(m.uOffset));
    o.insert(QStringLiteral("fVOffset"), double(m.vOffset));
    o.insert(QStringLiteral("fUScale"), double(m.uScale));
    o.insert(QStringLiteral("fVScale"), double(m.vScale));
    o.insert(QStringLiteral("fAlpha"), double(m.alpha));
    const QString blendStr = (m.blendMode == AlphaBlendMode::Standard) ? QStringLiteral("Standard")
        : (m.blendMode == AlphaBlendMode::Additive) ? QStringLiteral("Additive")
        : (m.blendMode == AlphaBlendMode::Multiplicative) ? QStringLiteral("Multiplicative")
        : QStringLiteral("None");
    o.insert(QStringLiteral("eAlphaBlendMode"), blendStr);
    o.insert(QStringLiteral("fAlphaTestRef"), int(m.alphaTestRef));
    o.insert(QStringLiteral("bAlphaTest"), m.alphaTest);
    o.insert(QStringLiteral("bZBufferWrite"), m.zBufferWrite);
    o.insert(QStringLiteral("bZBufferTest"), m.zBufferTest);
    o.insert(QStringLiteral("bScreenSpaceReflections"), m.screenSpaceReflections);
    o.insert(QStringLiteral("bWetnessControl_ScreenSpaceReflections"), m.wetnessControlScreenSpaceReflections);
    o.insert(QStringLiteral("bDecal"), m.decal);
    o.insert(QStringLiteral("bTwoSided"), m.twoSided);
    o.insert(QStringLiteral("bDecalNoFade"), m.decalNoFade);
    o.insert(QStringLiteral("bNonOccluder"), m.nonOccluder);
    o.insert(QStringLiteral("bRefraction"), m.refraction);
    o.insert(QStringLiteral("bRefractionFalloff"), m.refractionFalloff);
    o.insert(QStringLiteral("fRefractionPower"), double(m.refractionPower));
    o.insert(QStringLiteral("bEnvironmentMapping"), m.environmentMapping);
    o.insert(QStringLiteral("fEnvironmentMappingMaskScale"), double(m.environmentMappingMaskScale));
    o.insert(QStringLiteral("bDepthBias"), m.depthBias);
    o.insert(QStringLiteral("bGrayscaleToPaletteColor"), m.grayscaleToPaletteColor);

    if (m.kind == Kind::Bgsm) {
        if (!m.diffuseTexture.isEmpty()) o.insert(QStringLiteral("sDiffuseTexture"), m.diffuseTexture);
        if (!m.normalTexture.isEmpty()) o.insert(QStringLiteral("sNormalTexture"), m.normalTexture);
        if (!m.smoothSpecTexture.isEmpty()) o.insert(QStringLiteral("sSmoothSpecTexture"), m.smoothSpecTexture);
        if (!m.greyscaleTexture.isEmpty()) o.insert(QStringLiteral("sGreyscaleTexture"), m.greyscaleTexture);
        if (!m.envmapTexture.isEmpty()) o.insert(QStringLiteral("sEnvmapTexture"), m.envmapTexture);
        if (!m.glowTexture.isEmpty()) o.insert(QStringLiteral("sGlowTexture"), m.glowTexture);
        if (!m.innerLayerTexture.isEmpty()) o.insert(QStringLiteral("sInnerLayerTexture"), m.innerLayerTexture);
        if (!m.wrinklesTexture.isEmpty()) o.insert(QStringLiteral("sWrinklesTexture"), m.wrinklesTexture);
        if (!m.displacementTexture.isEmpty()) o.insert(QStringLiteral("sDisplacementTexture"), m.displacementTexture);
        o.insert(QStringLiteral("bEnableEditorAlphaRef"), m.enableEditorAlphaRef);
        o.insert(QStringLiteral("bRimLighting"), m.rimLighting);
        o.insert(QStringLiteral("fRimPower"), double(m.rimPower));
        o.insert(QStringLiteral("fBackLightPower"), double(m.backLightPower));
        o.insert(QStringLiteral("bSubsurfaceLighting"), m.subsurfaceLighting);
        o.insert(QStringLiteral("fSubsurfaceLightingRolloff"), double(m.subsurfaceLightingRolloff));
        o.insert(QStringLiteral("bSpecularEnabled"), m.specularEnabled);
        o.insert(QStringLiteral("cSpecularColor"), hexColor(m.specularColor));
        o.insert(QStringLiteral("fSpecularMult"), double(m.specularMult));
        o.insert(QStringLiteral("fSmoothness"), double(m.smoothness));
        o.insert(QStringLiteral("fFresnelPower"), double(m.fresnelPower));
        o.insert(QStringLiteral("fWetnessControl_SpecScale"), double(m.wetnessSpecScale));
        o.insert(QStringLiteral("fWetnessControl_SpecPowerScale"), double(m.wetnessSpecPowerScale));
        o.insert(QStringLiteral("fWetnessControl_SpecMinvar"), double(m.wetnessSpecMinvar));
        o.insert(QStringLiteral("fWetnessControl_EnvMapScale"), double(m.wetnessEnvMapScale));
        o.insert(QStringLiteral("fWetnessControl_FresnelPower"), double(m.wetnessFresnelPower));
        o.insert(QStringLiteral("fWetnessControl_Metalness"), double(m.wetnessMetalness));
        if (!m.rootMaterialPath.isEmpty()) o.insert(QStringLiteral("sRootMaterialPath"), m.rootMaterialPath);
        o.insert(QStringLiteral("bAnisoLighting"), m.anisoLighting);
        o.insert(QStringLiteral("bEmitEnabled"), m.emitEnabled);
        o.insert(QStringLiteral("cEmittanceColor"), hexColor(m.emittanceColor));
        o.insert(QStringLiteral("fEmittanceMult"), double(m.emittanceMult));
        o.insert(QStringLiteral("bModelSpaceNormals"), m.modelSpaceNormals);
        o.insert(QStringLiteral("bExternalEmittance"), m.externalEmittance);
        o.insert(QStringLiteral("bBackLighting"), m.backLighting);
        o.insert(QStringLiteral("bReceiveShadows"), m.receiveShadows);
        o.insert(QStringLiteral("bHideSecret"), m.hideSecret);
        o.insert(QStringLiteral("bCastShadows"), m.castShadows);
        o.insert(QStringLiteral("bDissolveFade"), m.dissolveFade);
        o.insert(QStringLiteral("bAssumeShadowmask"), m.assumeShadowmask);
        o.insert(QStringLiteral("bGlowmap"), m.glowmap);
        o.insert(QStringLiteral("bEnvironmentMappingWindow"), m.environmentMappingWindow);
        o.insert(QStringLiteral("bEnvironmentMappingEye"), m.environmentMappingEye);
        o.insert(QStringLiteral("bHair"), m.hair);
        o.insert(QStringLiteral("cHairTintColor"), hexColor(m.hairTintColor));
        o.insert(QStringLiteral("bTree"), m.tree);
        o.insert(QStringLiteral("bFacegen"), m.facegen);
        o.insert(QStringLiteral("bSkinTint"), m.skinTint);
        o.insert(QStringLiteral("bTessellate"), m.tessellate);
        o.insert(QStringLiteral("fDisplacementTextureBias"), double(m.displacementTextureBias));
        o.insert(QStringLiteral("fDisplacementTextureScale"), double(m.displacementTextureScale));
        o.insert(QStringLiteral("fTessellationPnScale"), double(m.tessellationPnScale));
        o.insert(QStringLiteral("fTessellationBaseFactor"), double(m.tessellationBaseFactor));
        o.insert(QStringLiteral("fTessellationFadeDistance"), double(m.tessellationFadeDistance));
        o.insert(QStringLiteral("fGrayscaleToPaletteScale"), double(m.grayscaleToPaletteScale));
        o.insert(QStringLiteral("bSkewSpecularAlpha"), m.skewSpecularAlpha);
    } else {
        if (!m.baseTexture.isEmpty()) o.insert(QStringLiteral("sBaseTexture"), m.baseTexture);
        if (!m.greyscaleTexture.isEmpty()) o.insert(QStringLiteral("sGrayscaleTexture"), m.greyscaleTexture);
        if (!m.envmapTexture.isEmpty()) o.insert(QStringLiteral("sEnvmapTexture"), m.envmapTexture);
        if (!m.normalTexture.isEmpty()) o.insert(QStringLiteral("sNormalTexture"), m.normalTexture);
        if (!m.envmapMaskTexture.isEmpty()) o.insert(QStringLiteral("sEnvmapMaskTexture"), m.envmapMaskTexture);
        o.insert(QStringLiteral("bBloodEnabled"), m.bloodEnabled);
        o.insert(QStringLiteral("bEffectLightingEnabled"), m.effectLightingEnabled);
        o.insert(QStringLiteral("bFalloffEnabled"), m.falloffEnabled);
        o.insert(QStringLiteral("bFalloffColorEnabled"), m.falloffColorEnabled);
        o.insert(QStringLiteral("bGrayscaleToPaletteAlpha"), m.grayscaleToPaletteAlpha);
        o.insert(QStringLiteral("bSoftEnabled"), m.softEnabled);
        o.insert(QStringLiteral("cBaseColor"), hexColor(m.baseColor));
        o.insert(QStringLiteral("fBaseColorScale"), double(m.baseColorScale));
        o.insert(QStringLiteral("fFalloffStartAngle"), double(m.falloffStartAngle));
        o.insert(QStringLiteral("fFalloffStopAngle"), double(m.falloffStopAngle));
        o.insert(QStringLiteral("fFalloffStartOpacity"), double(m.falloffStartOpacity));
        o.insert(QStringLiteral("fFalloffStopOpacity"), double(m.falloffStopOpacity));
        o.insert(QStringLiteral("fLightingInfluence"), double(m.lightingInfluence));
        o.insert(QStringLiteral("iEnvmapMinLOD"), int(m.envmapMinLOD));
        o.insert(QStringLiteral("fSoftDepth"), double(m.softDepth));
    }
    if (!m.opacitySource.isEmpty() || !m.smoothnessSource.isEmpty()
        || !m.specularMaskSource.isEmpty() || !m.compiledOutputPath.isEmpty()
        || !m.linkedPbrSourcePath.isEmpty()) {
        QJsonObject srcObj;
        if (!m.opacitySource.isEmpty()) srcObj.insert(QStringLiteral("opacitySource"), m.opacitySource);
        if (!m.smoothnessSource.isEmpty()) srcObj.insert(QStringLiteral("smoothnessSource"), m.smoothnessSource);
        if (!m.specularMaskSource.isEmpty()) srcObj.insert(QStringLiteral("specularMaskSource"), m.specularMaskSource);
        if (!m.compiledOutputPath.isEmpty()) srcObj.insert(QStringLiteral("compiledOutputPath"), m.compiledOutputPath);
        if (!m.linkedPbrSourcePath.isEmpty()) srcObj.insert(QStringLiteral("linkedPbrSource"), m.linkedPbrSourcePath);
        o.insert(QStringLiteral("_editorSource"), srcObj);
    }
    return QJsonDocument(o).toJson(QJsonDocument::Indented);
}

QByteArray writeBinary(const Material& m)
{
    QByteArray out;
    out.reserve(512);
    auto u8 = [&](quint8 v) { out.append(char(v)); };
    auto boolean = [&](bool v) { u8(v ? 1u : 0u); };
    auto u32 = [&](quint32 v) {
        char b[4] = {char(v & 0xFFu), char((v >> 8) & 0xFFu), char((v >> 16) & 0xFFu), char((v >> 24) & 0xFFu)};
        out.append(b, 4);
    };
    auto f32 = [&](float v) {
        quint32 raw = 0;
        std::memcpy(&raw, &v, 4);
        u32(raw);
    };
    auto color = [&](const QVector3D& c) { f32(c.x()); f32(c.y()); f32(c.z()); };
    auto str = [&](const QString& s) {
        const QByteArray latin = s.toLatin1();
        if (latin.isEmpty()) {
            u32(0u);
        } else {
            u32(quint32(latin.size() + 1));
            out.append(latin);
            out.append('\0');
        }
    };

    // Fallout 4 v2 binary header
    u32(m.kind == Kind::Bgsm ? BgsmSignature : BgemSignature);
    u32(2u);
    u32((m.tileU ? 2u : 0u) | (m.tileV ? 1u : 0u));
    f32(m.uOffset);
    f32(m.vOffset);
    f32(m.uScale);
    f32(m.vScale);
    f32(m.alpha);
    switch (m.blendMode) {
    case AlphaBlendMode::None:           u8(0); u32(0); u32(0); break;
    case AlphaBlendMode::Standard:       u8(1); u32(6); u32(7); break;
    case AlphaBlendMode::Additive:       u8(1); u32(6); u32(0); break;
    case AlphaBlendMode::Multiplicative: u8(1); u32(4); u32(1); break;
    case AlphaBlendMode::Unknown:        u8(0); u32(6); u32(7); break;
    }
    u8(m.alphaTestRef);
    boolean(m.alphaTest);
    boolean(m.zBufferWrite);
    boolean(m.zBufferTest);
    boolean(m.screenSpaceReflections);
    boolean(m.wetnessControlScreenSpaceReflections);
    boolean(m.decal);
    boolean(m.twoSided);
    boolean(m.decalNoFade);
    boolean(m.nonOccluder);
    boolean(m.refraction);
    boolean(m.refractionFalloff);
    f32(m.refractionPower);
    boolean(m.environmentMapping);
    f32(m.environmentMappingMaskScale);
    boolean(m.grayscaleToPaletteColor);

    if (m.kind == Kind::Bgsm) {
        str(m.diffuseTexture);
        str(m.normalTexture);
        str(m.smoothSpecTexture);
        str(m.greyscaleTexture);
        str(m.envmapTexture);
        str(m.glowTexture);
        str(m.innerLayerTexture);
        str(m.wrinklesTexture);
        str(m.displacementTexture);
        boolean(m.enableEditorAlphaRef);
        boolean(m.rimLighting);
        f32(m.rimPower);
        f32(m.backLightPower);
        boolean(m.subsurfaceLighting);
        f32(m.subsurfaceLightingRolloff);
        boolean(m.specularEnabled);
        color(m.specularColor);
        f32(m.specularMult);
        f32(m.smoothness);
        f32(m.fresnelPower);
        f32(m.wetnessSpecScale);
        f32(m.wetnessSpecPowerScale);
        f32(m.wetnessSpecMinvar);
        f32(m.wetnessEnvMapScale);
        f32(m.wetnessFresnelPower);
        f32(m.wetnessMetalness);
        str(m.rootMaterialPath);
        boolean(m.anisoLighting);
        boolean(m.emitEnabled);
        if (m.emitEnabled)
            color(m.emittanceColor);
        f32(m.emittanceMult);
        boolean(m.modelSpaceNormals);
        boolean(m.externalEmittance);
        boolean(m.backLighting);
        boolean(m.receiveShadows);
        boolean(m.hideSecret);
        boolean(m.castShadows);
        boolean(m.dissolveFade);
        boolean(m.assumeShadowmask);
        boolean(m.glowmap);
        boolean(m.environmentMappingWindow);
        boolean(m.environmentMappingEye);
        boolean(m.hair);
        color(m.hairTintColor);
        boolean(m.tree);
        boolean(m.facegen);
        boolean(m.skinTint);
        boolean(m.tessellate);
        f32(m.displacementTextureBias);
        f32(m.displacementTextureScale);
        f32(m.tessellationPnScale);
        f32(m.tessellationBaseFactor);
        f32(m.tessellationFadeDistance);
        f32(m.grayscaleToPaletteScale);
        boolean(m.skewSpecularAlpha);
    } else {
        str(m.baseTexture);
        str(m.greyscaleTexture);
        str(m.envmapTexture);
        str(m.normalTexture);
        str(m.envmapMaskTexture);
        boolean(m.bloodEnabled);
        boolean(m.effectLightingEnabled);
        boolean(m.falloffEnabled);
        boolean(m.falloffColorEnabled);
        boolean(m.grayscaleToPaletteAlpha);
        boolean(m.softEnabled);
        color(m.baseColor);
        f32(m.baseColorScale);
        f32(m.falloffStartAngle);
        f32(m.falloffStopAngle);
        f32(m.falloffStartOpacity);
        f32(m.falloffStopOpacity);
        f32(m.lightingInfluence);
        u8(m.envmapMinLOD);
        f32(m.softDepth);
    }
    return out;
}

namespace {

bool isLooseImagePath(const QString& path)
{
    if (path.isEmpty()) return false;
    return !path.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive);
}

QImage loadSourceImg(const QString& path, const QString& srcDir, const QString& textureRoot)
{
    if (path.trimmed().isEmpty()) return {};
    QString resolved = path.trimmed();
    if (!QFileInfo(resolved).isAbsolute() && !srcDir.isEmpty()) {
        const QString cand = QDir(srcDir).filePath(resolved);
        if (QFileInfo::exists(cand)) resolved = cand;
    }
    QString err;
    QImage img = TextureImage::load(resolved, textureRoot, &err);
    return img.isNull() ? QImage() : img.convertToFormat(QImage::Format_RGBA8888);
}

QString deriveTextureSubdir(const QString& outputBgsmPath, QString* outModRoot)
{
    const QString norm = QDir::fromNativeSeparators(QFileInfo(outputBgsmPath).absolutePath());
    const int idx = norm.lastIndexOf(QStringLiteral("/materials"), -1, Qt::CaseInsensitive);
    if (idx >= 0) {
        if (outModRoot) *outModRoot = norm.left(idx);
        QString rel = norm.mid(idx + QStringLiteral("/materials").size());
        if (rel.startsWith(QLatin1Char('/'))) rel.remove(0, 1);
        return rel;
    }
    if (outModRoot) *outModRoot = norm;
    return QString();
}

} // namespace

bool compileToBinary(const Material& sourceMaterial,
                     const QString& sourceFilePath,
                     const QString& outputBgsmPath,
                     const QString& textureRoot,
                     int* compiledDdsCount,
                     QString* error)
{
    if (outputBgsmPath.trimmed().isEmpty()) {
        if (error) *error = QStringLiteral("Output .bgsm/.bgem path is empty.");
        return false;
    }
    Material compiled = sourceMaterial;
    compiled.version = 2;
    const QString srcDir = sourceFilePath.isEmpty() ? QString() : QFileInfo(sourceFilePath).absolutePath();
    const QString baseName = QFileInfo(outputBgsmPath).completeBaseName();
    QString modRoot;
    const QString relSubdir = deriveTextureSubdir(outputBgsmPath, &modRoot);
    const QString texDirAbs = relSubdir.isEmpty()
        ? QDir(modRoot).filePath(QStringLiteral("Textures"))
        : QDir(modRoot).filePath(QStringLiteral("Textures/") + relSubdir);
    const QString relPrefix = relSubdir.isEmpty() ? QString() : (relSubdir + QLatin1Char('/'));

    int ddsWritten = 0;
    auto writeDdsOut = [&](const QImage& img, const QString& suffix, TextureWriter::DdsFormat fmt, bool normalMips, QString* outRelPath) -> bool {
        if (img.isNull()) return true;
        QDir().mkpath(texDirAbs);
        const QString fileName = baseName + suffix + QStringLiteral(".dds");
        const QString absOut = QDir(texDirAbs).filePath(fileName);
        QString wErr;
        if (!TextureWriter::saveDds(img, absOut, fmt, true, &wErr, QImage(), normalMips)) {
            if (error) *error = QStringLiteral("Failed to write %1: %2").arg(fileName, wErr);
            return false;
        }
        if (outRelPath) *outRelPath = relPrefix + fileName;
        ++ddsWritten;
        return true;
    };

    // Prepare & channel-pack all loose source images concurrently across CPU cores,
    // then encode DDS maps (TextureWriter::saveDds already multithreads BC7/BC5/BC4 internally).
    QString& diffField = (compiled.kind == Kind::Bgsm) ? compiled.diffuseTexture : compiled.baseTexture;
    const QString diffSrcPath = diffField;
    const QString opSrcPath = compiled.opacitySource;
    const QString nrmSrcPath = compiled.normalTexture;
    const QString smoothSpecPath = compiled.smoothSpecTexture;
    const QString smoothSrcPath = compiled.smoothnessSource;
    const QString specSrcPath = compiled.specularMaskSource;
    const QString glowSrcPath = compiled.glowTexture;
    const QString greySrcPath = compiled.greyscaleTexture;
    const bool needDiff = isLooseImagePath(diffSrcPath) || !opSrcPath.isEmpty();
    const bool needNrm = isLooseImagePath(nrmSrcPath);
    const bool needSmoothSpec = (compiled.kind == Kind::Bgsm)
        && (isLooseImagePath(smoothSpecPath) || !smoothSrcPath.isEmpty() || !specSrcPath.isEmpty());
    const bool needGlow = isLooseImagePath(glowSrcPath);
    const bool needGrey = isLooseImagePath(greySrcPath);

    auto futDiff = std::async(std::launch::async, [=]() -> QImage {
        if (!needDiff) return {};
        auto fD = std::async(std::launch::async, [=]() { return loadSourceImg(diffSrcPath, srcDir, textureRoot); });
        QImage opImg = loadSourceImg(opSrcPath, srcDir, textureRoot);
        QImage diffImg = fD.get();
        if (diffImg.isNull() && opImg.isNull()) return {};
        const int w = !diffImg.isNull() ? diffImg.width() : opImg.width();
        const int h = !diffImg.isNull() ? diffImg.height() : opImg.height();
        if (diffImg.isNull()) {
            diffImg = QImage(w, h, QImage::Format_RGBA8888);
            diffImg.fill(Qt::white);
        }
        if (!opImg.isNull()) {
            if (opImg.size() != QSize(w, h))
                opImg = opImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            for (int y = 0; y < h; ++y) {
                uchar* dst = diffImg.scanLine(y);
                const uchar* s = opImg.constScanLine(y);
                for (int x = 0; x < w; ++x) dst[x * 4 + 3] = s[x * 4 + 0];
            }
        }
        return diffImg;
    });

    auto futNrm = std::async(std::launch::async, [=]() -> QImage {
        return needNrm ? loadSourceImg(nrmSrcPath, srcDir, textureRoot) : QImage();
    });

    auto futSmoothSpec = std::async(std::launch::async, [=]() -> QImage {
        if (!needSmoothSpec) return {};
        auto fP = std::async(std::launch::async, [=]() { return loadSourceImg(smoothSpecPath, srcDir, textureRoot); });
        auto fSm = std::async(std::launch::async, [=]() { return loadSourceImg(smoothSrcPath, srcDir, textureRoot); });
        QImage spImg = loadSourceImg(specSrcPath, srcDir, textureRoot);
        QImage packed = fP.get();
        QImage smImg = fSm.get();
        if (packed.isNull() && smImg.isNull() && spImg.isNull()) return {};
        const int w = !smImg.isNull() ? smImg.width() : (!spImg.isNull() ? spImg.width() : packed.width());
        const int h = !smImg.isNull() ? smImg.height() : (!spImg.isNull() ? spImg.height() : packed.height());
        QImage outS(w, h, QImage::Format_RGBA8888);
        if (!packed.isNull() && packed.size() != QSize(w, h))
            packed = packed.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        if (!smImg.isNull() && smImg.size() != QSize(w, h))
            smImg = smImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        if (!spImg.isNull() && spImg.size() != QSize(w, h))
            spImg = spImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        for (int y = 0; y < h; ++y) {
            uchar* dst = outS.scanLine(y);
            const uchar* pRow = packed.isNull() ? nullptr : packed.constScanLine(y);
            const uchar* smRow = smImg.isNull() ? nullptr : smImg.constScanLine(y);
            const uchar* spRow = spImg.isNull() ? nullptr : spImg.constScanLine(y);
            for (int x = 0; x < w; ++x) {
                dst[x * 4 + 0] = smRow ? smRow[x * 4 + 0] : (pRow ? pRow[x * 4 + 0] : 255);
                dst[x * 4 + 1] = spRow ? spRow[x * 4 + 0] : (pRow ? pRow[x * 4 + 1] : 255);
                dst[x * 4 + 2] = 0;
                dst[x * 4 + 3] = 255;
            }
        }
        return outS;
    });

    auto futGlow = std::async(std::launch::async, [=]() -> QImage {
        return needGlow ? loadSourceImg(glowSrcPath, srcDir, textureRoot) : QImage();
    });

    auto futGrey = std::async(std::launch::async, [=]() -> QImage {
        return needGrey ? loadSourceImg(greySrcPath, srcDir, textureRoot) : QImage();
    });

    const QImage diffImg = futDiff.get();
    const QImage nrmImg = futNrm.get();
    const QImage smoothSpecImg = futSmoothSpec.get();
    const QImage glowImg = futGlow.get();
    const QImage greyImg = futGrey.get();

    if (needDiff && diffImg.isNull()) {
        if (error) *error = QStringLiteral("Failed to load diffuse/opacity source texture: %1").arg(diffSrcPath.isEmpty() ? opSrcPath : diffSrcPath);
        return false;
    }
    if (needNrm && nrmImg.isNull()) {
        if (error) *error = QStringLiteral("Failed to load normal source texture: %1").arg(nrmSrcPath);
        return false;
    }
    if (needSmoothSpec && smoothSpecImg.isNull()) {
        if (error) *error = QStringLiteral("Failed to load smoothness/specular source texture.");
        return false;
    }
    if (needGlow && glowImg.isNull()) {
        if (error) *error = QStringLiteral("Failed to load glow source texture: %1").arg(glowSrcPath);
        return false;
    }
    if (needGrey && greyImg.isNull()) {
        if (error) *error = QStringLiteral("Failed to load greyscale source texture: %1").arg(greySrcPath);
        return false;
    }

    if (!diffImg.isNull() && !writeDdsOut(diffImg, QStringLiteral("_d"), TextureWriter::DdsFormat::Bc7Srgb, false, &diffField))
        return false;
    if (!nrmImg.isNull() && !writeDdsOut(nrmImg, QStringLiteral("_n"), TextureWriter::DdsFormat::Bc5, true, &compiled.normalTexture))
        return false;
    if (!smoothSpecImg.isNull() && !writeDdsOut(smoothSpecImg, QStringLiteral("_s"), TextureWriter::DdsFormat::Bc5, false, &compiled.smoothSpecTexture))
        return false;
    if (!glowImg.isNull() && !writeDdsOut(glowImg, QStringLiteral("_g"), TextureWriter::DdsFormat::Bc7Srgb, false, &compiled.glowTexture))
        return false;
    if (!greyImg.isNull() && !writeDdsOut(greyImg, QStringLiteral("_gs"), TextureWriter::DdsFormat::Bc4, false, &compiled.greyscaleTexture))
        return false;

    QDir().mkpath(QFileInfo(outputBgsmPath).absolutePath());
    QFile outFile(outputBgsmPath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QStringLiteral("Could not open %1 for writing.").arg(outputBgsmPath);
        return false;
    }
    const QByteArray bin = writeBinary(compiled);
    if (outFile.write(bin) != bin.size()) {
        if (error) *error = QStringLiteral("Failed writing binary data to %1.").arg(outputBgsmPath);
        return false;
    }
    if (compiledDdsCount) *compiledDdsCount = ddsWritten;
    return true;
}

bool decompileFromBinary(const Material& binaryMaterial,
                         const QString& binaryFilePath,
                         const QString& outputSrcPath,
                         const QString& textureRoot,
                         int* extractedCount,
                         QString* error)
{
    if (outputSrcPath.trimmed().isEmpty()) {
        if (error) *error = QStringLiteral("Output .bgsmsrc/.bgemsrc path is empty.");
        return false;
    }
    Material src = binaryMaterial;
    src.version = 2;
    src.compiledOutputPath = binaryFilePath;

    const QString outDir = QFileInfo(outputSrcPath).absolutePath();
    const QString baseName = QFileInfo(outputSrcPath).completeBaseName();
    QString modRoot;
    const QString relSubdir = deriveTextureSubdir(outputSrcPath, &modRoot);
    const QString texDirAbs = relSubdir.isEmpty()
        ? QDir(modRoot).filePath(QStringLiteral("Textures"))
        : QDir(modRoot).filePath(QStringLiteral("Textures/") + relSubdir);
    QDir().mkpath(outDir);
    QDir().mkpath(texDirAbs);

    std::atomic<int> extracted{0};
    std::atomic<int> writeFailures{0};
    auto savePng = [&](const QImage& img, const QString& suffix) -> QString {
        if (img.isNull()) return {};
        const QString fileName = baseName + suffix + QStringLiteral(".png");
        const QString absOut = QDir(texDirAbs).filePath(fileName);
        // quality = 90 maps to fast lossless zlib level 1 in Qt's PNG writer (4-6x faster on 4K maps, still 100% lossless)
        if (img.save(absOut, "PNG", 90)) {
            extracted.fetch_add(1, std::memory_order_relaxed);
            return absOut;
        }
        writeFailures.fetch_add(1, std::memory_order_relaxed);
        return {};
    };
    auto extractChannel = [](const QImage& rgba, int ch) -> QImage {
        QImage g(rgba.width(), rgba.height(), QImage::Format_Grayscale8);
        for (int y = 0; y < rgba.height(); ++y) {
            const uchar* s = rgba.constScanLine(y);
            uchar* d = g.scanLine(y);
            for (int x = 0; x < rgba.width(); ++x) d[x] = s[x * 4 + ch];
        }
        return g;
    };

    // Fan out all 5 texture groups (DDS decode + channel split + lossless PNG encode) in parallel across CPU cores
    QString& diffField = (src.kind == Kind::Bgsm) ? src.diffuseTexture : src.baseTexture;
    const QString diffIn = diffField;
    const QString nrmIn = src.normalTexture;
    const QString smoothSpecIn = (src.kind == Kind::Bgsm) ? src.smoothSpecTexture : QString();
    const QString glowIn = src.glowTexture;
    const QString greyIn = src.greyscaleTexture;

    auto futDiff = std::async(std::launch::async, [&]() -> std::pair<QString, QString> {
        if (diffIn.isEmpty()) return {};
        QImage img = loadSourceImg(diffIn, QString(), textureRoot);
        if (img.isNull()) return {};
        bool hasAlpha = false;
        for (int y = 0; y < img.height() && !hasAlpha; ++y) {
            const uchar* r = img.constScanLine(y);
            for (int x = 0; x < img.width(); ++x) {
                if (r[x * 4 + 3] < 254) { hasAlpha = true; break; }
            }
        }
        std::future<QString> futOp;
        if (hasAlpha) {
            QImage opImg = extractChannel(img, 3);
            futOp = std::async(std::launch::async, [&, opImg = std::move(opImg)]() {
                return savePng(opImg, QStringLiteral("_opacity"));
            });
        }
        QString dPath = savePng(img.convertToFormat(QImage::Format_RGB888), QStringLiteral("_diffuse"));
        QString opPath = hasAlpha ? futOp.get() : QString();
        return {dPath, opPath};
    });

    auto futNrm = std::async(std::launch::async, [&]() -> QString {
        if (nrmIn.isEmpty()) return {};
        QImage img = loadSourceImg(nrmIn, QString(), textureRoot);
        return img.isNull() ? QString() : savePng(img.convertToFormat(QImage::Format_RGB888), QStringLiteral("_normal"));
    });

    auto futSmoothSpec = std::async(std::launch::async, [&]() -> std::pair<QString, QString> {
        if (smoothSpecIn.isEmpty()) return {};
        QImage img = loadSourceImg(smoothSpecIn, QString(), textureRoot);
        if (img.isNull()) return {};
        QImage smImg = extractChannel(img, 0);
        QImage spImg = extractChannel(img, 1);
        auto futSp = std::async(std::launch::async, [&, spImg = std::move(spImg)]() {
            return savePng(spImg, QStringLiteral("_specular"));
        });
        QString smPath = savePng(smImg, QStringLiteral("_gloss"));
        QString spPath = futSp.get();
        return {smPath, spPath};
    });

    auto futGlow = std::async(std::launch::async, [&]() -> QString {
        if (glowIn.isEmpty()) return {};
        QImage img = loadSourceImg(glowIn, QString(), textureRoot);
        return img.isNull() ? QString() : savePng(img.convertToFormat(QImage::Format_RGB888), QStringLiteral("_glow"));
    });

    auto futGrey = std::async(std::launch::async, [&]() -> QString {
        if (greyIn.isEmpty()) return {};
        QImage img = loadSourceImg(greyIn, QString(), textureRoot);
        return img.isNull() ? QString() : savePng(extractChannel(img, 0), QStringLiteral("_greyscale"));
    });

    const auto [dPath, opPath] = futDiff.get();
    if (!dPath.isEmpty()) diffField = dPath;
    if (!opPath.isEmpty()) src.opacitySource = opPath;
    const QString nPath = futNrm.get();
    if (!nPath.isEmpty()) src.normalTexture = nPath;
    const auto [smPath, spPath] = futSmoothSpec.get();
    if (!smPath.isEmpty()) src.smoothnessSource = smPath;
    if (!spPath.isEmpty()) src.specularMaskSource = spPath;
    const QString gPath = futGlow.get();
    if (!gPath.isEmpty()) src.glowTexture = gPath;
    const QString gsPath = futGrey.get();
    if (!gsPath.isEmpty()) src.greyscaleTexture = gsPath;

    if (writeFailures.load(std::memory_order_relaxed) > 0) {
        if (error) *error = QStringLiteral("Failed to save %1 extracted PNG texture(s) to %2.").arg(writeFailures.load(std::memory_order_relaxed)).arg(texDirAbs);
        return false;
    }

    QFile outFile(outputSrcPath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = QStringLiteral("Could not open %1 for writing.").arg(outputSrcPath);
        return false;
    }
    const QByteArray json = writeJson(src);
    if (outFile.write(json) != json.size()) {
        if (error) *error = QStringLiteral("Failed writing JSON to %1.").arg(outputSrcPath);
        return false;
    }
    if (extractedCount) *extractedCount = extracted.load(std::memory_order_relaxed);
    return true;
}

} // namespace Bgsm
