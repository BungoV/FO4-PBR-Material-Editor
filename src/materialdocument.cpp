#include "materialdocument.h"

#include <QDataStream>
#include <QFile>
#include <QVector>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSettings>
#include <algorithm>
#include <cmath>
#include <limits>

namespace Pbr {

namespace {

struct ShaderInfo {
    ShaderMode mode;
    const char* name;
    const char* description;
};

constexpr ShaderInfo ShaderInfos[] = {
    {ShaderMode::StandardSurface, "Standard", "General metal/rough physically based shading for props, characters, architecture, and ordinary world geometry."},
    {ShaderMode::HairSurface, "Hair", "Hair-card shading with strand direction, dual specular lobes, scattering, transmission, and backlighting."},
    {ShaderMode::EyeSurface, "Eye", "Layered cornea and iris shading with iris depth, limbal masking, refraction, and a wet outer reflection lobe."},
    {ShaderMode::LandscapeSurface, "Landscape", "Array-backed LAND and LTEX/TXST terrain layers with weight or height blending."},
    {ShaderMode::GlassSurface, "Glass", "Physical transmission with IOR, thickness, absorption, rough refraction, and surface imperfections."},
    {ShaderMode::WaterSurface, "Water", "Depth-aware reflection, refraction, absorption, scattering, animated flow normals, foam, and shoreline behavior."},
    {ShaderMode::UnlitEffect, "Unlit Effect", "Translucent or additive effects that ignore scene lighting."},
    {ShaderMode::SimpleLitEffect, "Simple Lit Effect", "Effects with inexpensive diffuse and specular lighting."},
    {ShaderMode::PhysicallyLitEffect, "Physically Lit Effect", "Animated or translucent effects using the full metal/rough PBR response."},
    {ShaderMode::AllFeatures, "Advanced", "Complete authoring and validation superset. Expensive by design; use a narrower shader for final assets."}
};

const ShaderInfo& infoFor(ShaderMode mode)
{
    for (const auto& info : ShaderInfos)
        if (info.mode == mode)
            return info;
    return ShaderInfos[0];
}

// OPENPBR DEFAULTS. Slot values are sparse (a key is written only once edited), so a field's default IS its
// meaning in every file that omits it. Three defaults moved to OpenPBR v1.1's: coat IOR 1.5 -> 1.6, thin-film IOR
// 1.5 -> 1.4, fuzz roughness 0.6 -> 0.5. On load, a coat or surface-effects slot that omits one gets the OLD value
// written in (legacy = true), so an existing file keeps its look; on save, a slot that still omits one (a slot made
// in this session) gets the NEW value (legacy = false). Every saved coat/effects slot therefore names all three, and
// the runtime's own fallbacks (1.5 / 1.5 / 0.6) never decide a file this editor wrote. Other slots are untouched.
void pinOpenPbrDefaults(QJsonObject* set, bool legacy)
{
    if (!set) return;
    struct Pin { const char* slotSuffix; const char* key; double oldValue; double newValue; };
    static const Pin pins[] = {
        {"Clearcoat", "coat_ior", 1.5, 1.6},
        {"SurfaceEffects", "thin_film_ior", 1.5, 1.4},
        {"SurfaceEffects", "fuzz_roughness", 0.6, 0.5},
    };
    for (auto it = set->begin(); it != set->end(); ++it) {
        if (!it.value().isObject()) continue;
        QJsonObject slot = it.value().toObject();
        QJsonObject values = slot.value(QStringLiteral("values")).toObject();
        bool changed = false;
        for (const Pin& pin : pins) {
            if (!it.key().endsWith(QLatin1String(pin.slotSuffix))) continue;
            const QString key = QString::fromLatin1(pin.key);
            if (values.contains(key)) continue;
            values.insert(key, legacy ? pin.oldValue : pin.newValue);
            changed = true;
        }
        if (!changed) continue;
        slot.insert(QStringLiteral("values"), values);
        it.value() = slot;
    }
}

void pinOpenPbrDefaultsInDocument(QJsonObject* uv0, QJsonObject* uv1, QJsonObject* uv2, QJsonObject* resources,
                                  bool legacy)
{
    pinOpenPbrDefaults(uv0, legacy);
    pinOpenPbrDefaults(uv1, legacy);
    pinOpenPbrDefaults(uv2, legacy);
    if (resources && resources->contains(QStringLiteral("Landscape"))) {
        QJsonObject landscape = resources->value(QStringLiteral("Landscape")).toObject();
        pinOpenPbrDefaults(&landscape, legacy);
        resources->insert(QStringLiteral("Landscape"), landscape);
    }
}

// Subsurface layout v2 (docs/PBRM-v6.md "Subsurface layout v2"). The layout lives in the editor-only
// slot value `layout`; the file carries the root requirement standard.subsurface instead.
const char* const kSubsurfaceLayoutKey = "layout";
const char* const kSubsurfaceLayoutV2 = "Layout v2";
const char* const kSubsurfaceLayoutV1 = "Layout v1";
const char* const kSubsurfaceRequirementKey = "standard.subsurface";
const char* const kThinWalledKey = "thinWalled";
const char* const kThinWalledRequirementKey = "standard.thinWalled";
const char* const kKeyNamesRequirementKey = "standard.openPbrNames";

bool hasAnySlot(const QJsonObject& container)
{
    for (auto it = container.constBegin(); it != container.constEnd(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject member = it.value().toObject();
        if (member.contains(QStringLiteral("enabled"))
            || member.contains(QStringLiteral("values"))
            || member.contains(QStringLiteral("path")))
            return true;
        if (hasAnySlot(member))
            return true;
    }
    return false;
}

double srgbChannelToLinear(double c)
{
    // The Fusion Shaders runtime's SrgbToLinear (PBRM.cpp ReadColor with linearize).
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

bool parseHexColor(const QString& text, double rgb[3])
{
    if (text.size() != 7 || text.at(0) != QLatin1Char('#')) return false;
    for (int i = 0; i < 3; ++i) {
        bool ok = false;
        const int value = text.mid(1 + 2 * i, 2).toInt(&ok, 16);
        if (!ok) return false;
        rgb[i] = value / 255.0;
    }
    return true;
}

// The #RRGGBB whose runtime-linearised value is nearest to `linear`, per channel.
QString hexForLinear(const double linear[3])
{
    QString out = QStringLiteral("#");
    for (int i = 0; i < 3; ++i) {
        int best = 0;
        double bestError = std::numeric_limits<double>::max();
        for (int code = 0; code <= 255; ++code) {
            const double error = std::abs(srgbChannelToLinear(code / 255.0) - linear[i]);
            if (error < bestError) { bestError = error; best = code; }
        }
        out += QStringLiteral("%1").arg(best, 2, 16, QLatin1Char('0')).toUpper();
    }
    return out;
}

// v1 profile colours, linear, exactly as the runtime multiplies them into the scatter tint.
bool subsurfaceProfileLinear(const QJsonObject& values, double rgb[3])
{
    const QString profile = values.value(QStringLiteral("subsurface_profile")).toString(QStringLiteral("Skin"));
    const auto set = [&](double r, double g, double b) { rgb[0] = r; rgb[1] = g; rgb[2] = b; return true; };
    if (profile.compare(QStringLiteral("Wax"), Qt::CaseInsensitive) == 0) return set(1.0, 0.72, 0.40);
    if (profile.compare(QStringLiteral("Flesh"), Qt::CaseInsensitive) == 0) return set(1.0, 0.30, 0.22);
    if (profile.compare(QStringLiteral("Plant"), Qt::CaseInsensitive) == 0) return set(0.42, 0.80, 0.28);
    if (profile.compare(QStringLiteral("Custom"), Qt::CaseInsensitive) == 0) {
        double encoded[3];
        if (!parseHexColor(values.value(QStringLiteral("subsurface_custom_scatter_color")).toString(QStringLiteral("#FFB39D")), encoded)
            && !parseHexColor(QStringLiteral("#FFB39D"), encoded))
            return false;
        return set(srgbChannelToLinear(encoded[0]), srgbChannelToLinear(encoded[1]), srgbChannelToLinear(encoded[2]));
    }
    return set(1.0, 0.55, 0.42);
}

} // namespace

QString shaderModeName(ShaderMode mode)
{
    return QString::fromUtf8(infoFor(mode).name);
}

QString shaderModeDescription(ShaderMode mode)
{
    return QString::fromUtf8(infoFor(mode).description);
}

QStringList shaderModeNames()
{
    QStringList names;
    for (const auto& info : ShaderInfos)
        names.append(QString::fromUtf8(info.name));
    return names;
}

ShaderMode shaderModeFromName(const QString& name)
{
    for (const auto& info : ShaderInfos)
        if (name.compare(QString::fromUtf8(info.name), Qt::CaseInsensitive) == 0)
            return info.mode;
    return ShaderMode::StandardSurface;
}

QJsonObject TextureSlotState::toJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("enabled"), enabled);
    object.insert(QStringLiteral("expanded"), expanded);
    object.insert(QStringLiteral("path"), path);
    object.insert(QStringLiteral("values"), values);
    return object;
}

TextureSlotState TextureSlotState::fromJson(const QJsonObject& object)
{
    TextureSlotState state;
    state.enabled = object.value(QStringLiteral("enabled")).toBool(false);
    state.expanded = object.value(QStringLiteral("expanded")).toBool(true);
    state.path = object.value(QStringLiteral("path")).toString();
    state.values = object.value(QStringLiteral("values")).toObject();
    return state;
}

MaterialDocument::MaterialDocument()
{
    reset();
}

void MaterialDocument::reset()
{
    m_shaderMode = ShaderMode::StandardSurface;
    m_secondaryUvEnabled = false;
    m_tertiaryUvEnabled = false;
    m_thinWalled = false;
    m_uv0 = QJsonObject();
    m_uv1 = QJsonObject();
    m_uv2 = QJsonObject();
    m_resources = QJsonObject();
    m_settings = QJsonObject();
	m_unknownRoot = QJsonObject();
    m_fileName.clear();
    m_modified = false;
}

bool MaterialDocument::load(const QString& fileName, QString* error)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return false;
    }

    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    quint32 magic = 0;
    quint32 version = 0;
    quint32 payloadSize = 0;
    stream >> magic >> version >> payloadSize;
    if (stream.status() != QDataStream::Ok) {
        if (error) *error = QStringLiteral("PBRM header is truncated.");
        return false;
    }
    if (magic != Magic) {
        if (error) *error = QStringLiteral("Not a PBRM material (invalid signature).");
        return false;
    }
    if (version != Version) {
        if (error) *error = QStringLiteral("Unsupported PBRM version %1; this editor reads version %2.").arg(version).arg(Version);
        return false;
    }
    constexpr quint32 MaximumPayloadSize = 64u * 1024u * 1024u;
    const qint64 remainingBytes = file.bytesAvailable();
    if (payloadSize > MaximumPayloadSize || remainingBytes != static_cast<qint64>(payloadSize)) {
        if (error) *error = QStringLiteral("PBRM payload length is invalid.");
        return false;
    }

    const QByteArray payload = file.read(payloadSize);
    QJsonParseError parseError;
    const QJsonDocument json = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !json.isObject()) {
        if (error) *error = QStringLiteral("Invalid PBRM payload: %1").arg(parseError.errorString());
        return false;
    }
    if (!fromJson(json.object(), error))
        return false;
    m_fileName = fileName;
    m_modified = false;
    return true;
}

bool MaterialDocument::save(const QString& fileName, QString* error) const
{
    // Indented so the payload is human-readable in a text editor. The FO4CS
    // runtime's JSON parser skips inter-token whitespace (PBRM.cpp
    // SkipWhitespace), so formatting is free; only the header's payload
    // length must match, and it is computed from the actual bytes below.
    const QByteArray payload = QJsonDocument(toJson()).toJson(QJsonDocument::Indented);
    constexpr qsizetype MaximumPayloadSize = 64u * 1024u * 1024u;
    if (payload.size() > MaximumPayloadSize
        || payload.size() > static_cast<qsizetype>(std::numeric_limits<quint32>::max())) {
        if (error) *error = QStringLiteral("PBRM payload exceeds the 64 MiB limit.");
        return false;
    }
    QSaveFile file(fileName);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream << Magic << Version << static_cast<quint32>(payload.size());
    if (file.write(payload) != payload.size()) {
        if (error) *error = file.errorString();
        return false;
    }
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

ShaderMode MaterialDocument::shaderMode() const { return m_shaderMode; }
void MaterialDocument::setShaderMode(ShaderMode mode) { m_shaderMode = mode; m_modified = true; }
bool MaterialDocument::secondaryUvEnabled() const { return m_secondaryUvEnabled; }
void MaterialDocument::setSecondaryUvEnabled(bool enabled) { m_secondaryUvEnabled = enabled; m_modified = true; }
bool MaterialDocument::tertiaryUvEnabled() const { return m_tertiaryUvEnabled; }
void MaterialDocument::setTertiaryUvEnabled(bool enabled) { m_tertiaryUvEnabled = enabled; m_modified = true; }
bool MaterialDocument::thinWalled() const { return m_thinWalled; }
void MaterialDocument::setThinWalled(bool enabled)
{
    m_thinWalled = enabled;
    if (!enabled && m_unknownRoot.contains(QStringLiteral("openPbr"))) {
        QJsonObject openPbr = m_unknownRoot.value(QStringLiteral("openPbr")).toObject();
        if (openPbr.contains(QStringLiteral("geometry_thin_walled"))) {
            openPbr.remove(QStringLiteral("geometry_thin_walled"));
            if (openPbr.isEmpty()) m_unknownRoot.remove(QStringLiteral("openPbr"));
            else m_unknownRoot.insert(QStringLiteral("openPbr"), openPbr);
        }
    }
    if (m_uv0.contains(QStringLiteral("primarySubsurface"))) {
        QJsonObject slot = m_uv0.value(QStringLiteral("primarySubsurface")).toObject();
        QJsonObject values = slot.value(QStringLiteral("values")).toObject();
        if (enabled) values.insert(QLatin1String(kThinWalledKey), true);
        else values.remove(QLatin1String(kThinWalledKey));
        slot.insert(QStringLiteral("values"), values);
        m_uv0.insert(QStringLiteral("primarySubsurface"), slot);
    }
    m_modified = true;
}

TextureSlotState MaterialDocument::textureSlot(const QString& uvSet, const QString& key) const
{
    const QJsonObject set = textureSet(uvSet);
    if (!set.contains(key)) return {};
    return TextureSlotState::fromJson(set.value(key).toObject());
}

void MaterialDocument::setTextureSlot(const QString& uvSet, const QString& key, const TextureSlotState& state)
{
    if (uvSet.compare(QStringLiteral("UV0"), Qt::CaseInsensitive) == 0) {
        if (key == QLatin1String("primarySubsurface")
            && state.values.contains(QLatin1String(kThinWalledKey))
            && state.values.value(QLatin1String(kThinWalledKey)).isBool()) {
            m_thinWalled = state.values.value(QLatin1String(kThinWalledKey)).toBool();
            if (!m_thinWalled && m_unknownRoot.contains(QStringLiteral("openPbr"))) {
                QJsonObject openPbr = m_unknownRoot.value(QStringLiteral("openPbr")).toObject();
                if (openPbr.contains(QStringLiteral("geometry_thin_walled"))) {
                    openPbr.remove(QStringLiteral("geometry_thin_walled"));
                    if (openPbr.isEmpty()) m_unknownRoot.remove(QStringLiteral("openPbr"));
                    else m_unknownRoot.insert(QStringLiteral("openPbr"), openPbr);
                }
            }
        }
        m_uv0.insert(key, state.toJson());
    } else if (uvSet.compare(QStringLiteral("UV1"), Qt::CaseInsensitive) == 0) {
        m_uv1.insert(key, state.toJson());
    } else if (uvSet.compare(QStringLiteral("UV2"), Qt::CaseInsensitive) == 0) {
        m_uv2.insert(key, state.toJson());
    } else {
        QJsonObject set = m_resources.value(uvSet).toObject();
        set.insert(key, state.toJson());
        m_resources.insert(uvSet, set);
    }
    m_modified = true;
}

void MaterialDocument::removeTextureSlot(const QString& uvSet, const QString& key)
{
    if (uvSet.compare(QStringLiteral("UV0"), Qt::CaseInsensitive) == 0) {
        m_uv0.remove(key);
    } else if (uvSet.compare(QStringLiteral("UV1"), Qt::CaseInsensitive) == 0) {
        m_uv1.remove(key);
    } else if (uvSet.compare(QStringLiteral("UV2"), Qt::CaseInsensitive) == 0) {
        m_uv2.remove(key);
    } else {
        QJsonObject set = m_resources.value(uvSet).toObject();
        set.remove(key);
        if (set.isEmpty()) m_resources.remove(uvSet);
        else m_resources.insert(uvSet, set);
    }
    m_modified = true;
}

QJsonObject MaterialDocument::textureSet(const QString& setName) const
{
    if (setName.compare(QStringLiteral("UV0"), Qt::CaseInsensitive) == 0) return m_uv0;
    if (setName.compare(QStringLiteral("UV1"), Qt::CaseInsensitive) == 0) return m_uv1;
    if (setName.compare(QStringLiteral("UV2"), Qt::CaseInsensitive) == 0) return m_uv2;
    return m_resources.value(setName).toObject();
}

void MaterialDocument::setTextureSet(const QString& setName, const QJsonObject& set)
{
    if (setName.compare(QStringLiteral("UV0"), Qt::CaseInsensitive) == 0) m_uv0 = set;
    else if (setName.compare(QStringLiteral("UV1"), Qt::CaseInsensitive) == 0) m_uv1 = set;
    else if (setName.compare(QStringLiteral("UV2"), Qt::CaseInsensitive) == 0) m_uv2 = set;
    else m_resources.insert(setName, set);
    m_modified = true;
}

void MaterialDocument::clearTextureSet(const QString& setName)
{
    setTextureSet(setName, QJsonObject());
}

QJsonValue MaterialDocument::setting(const QString& section, const QString& key, const QJsonValue& fallback) const
{
    const QJsonObject group = m_settings.value(section).toObject();
    return group.contains(key) ? group.value(key) : fallback;
}

void MaterialDocument::setSetting(const QString& section, const QString& key, const QJsonValue& value)
{
    QJsonObject group = m_settings.value(section).toObject();
    group.insert(key, value);
    m_settings.insert(section, group);
    m_modified = true;
}

QJsonObject MaterialDocument::settingGroup(const QString& section) const
{
    return m_settings.value(section).toObject();
}

void MaterialDocument::setSettingGroup(const QString& section, const QJsonObject& group)
{
    m_settings.insert(section, group);
    m_modified = true;
}

void MaterialDocument::clearSettingGroup(const QString& section)
{
    m_settings.remove(section);
    m_modified = true;
}

QString MaterialDocument::fileName() const { return m_fileName; }
void MaterialDocument::setFileName(const QString& fileName) { m_fileName = fileName; }
bool MaterialDocument::modified() const { return m_modified; }
void MaterialDocument::setModified(bool modified) { m_modified = modified; }

QJsonObject MaterialDocument::toJson() const
{
    QJsonObject object = m_unknownRoot;
    object.insert(QStringLiteral("schema"), QStringLiteral("FO4.PBRM.Material"));
    object.insert(QStringLiteral("schemaVersion"), static_cast<int>(Version));
    object.insert(QStringLiteral("shader"), shaderModeName(m_shaderMode));
    object.insert(QStringLiteral("secondaryUvEnabled"), m_secondaryUvEnabled);
    QJsonObject uv0 = m_uv0, uv1 = m_uv1, uv2 = m_uv2;
    QJsonObject resources = m_resources;
    pinOpenPbrDefaultsInDocument(&uv0, &uv1, &uv2, &resources, false);
    // Subsurface layout: the editor-only `layout` value becomes the root requirement, so a runtime
    // that cannot read layout v2 refuses the file instead of reading its channels as v1.
    bool subsurfaceV2 = false;
    if (uv0.contains(QStringLiteral("primarySubsurface"))) {
        QJsonObject slot = uv0.value(QStringLiteral("primarySubsurface")).toObject();
        QJsonObject values = slot.value(QStringLiteral("values")).toObject();
        subsurfaceV2 = values.value(QLatin1String(kSubsurfaceLayoutKey)).toString() == QLatin1String(kSubsurfaceLayoutV2);
        bool stripped = false;
        if (values.contains(QLatin1String(kSubsurfaceLayoutKey))) {
            values.remove(QLatin1String(kSubsurfaceLayoutKey));
            stripped = true;
        }
        if (values.contains(QLatin1String(kThinWalledKey))) {
            values.remove(QLatin1String(kThinWalledKey));
            stripped = true;
        }
        if (m_thinWalled) {
            for (const char* legacyKey : {"subsurface_mode", "transmission", "transmissionTint"}) {
                const QString k = QLatin1String(legacyKey);
                if (values.contains(k)) {
                    values.remove(k);
                    stripped = true;
                }
            }
        }
        if (stripped) {
            slot.insert(QStringLiteral("values"), values);
            uv0.insert(QStringLiteral("primarySubsurface"), slot);
        }
    }
    QJsonObject requirements = object.value(QStringLiteral("requirements")).toObject();
    if (subsurfaceV2)
        requirements.insert(QLatin1String(kSubsurfaceRequirementKey), SubsurfaceLayoutRequirement);
    else if (requirements.value(QLatin1String(kSubsurfaceRequirementKey)).toInt() == SubsurfaceLayoutRequirement)
        requirements.remove(QLatin1String(kSubsurfaceRequirementKey));
    if (m_thinWalled)
        requirements.insert(QLatin1String(kThinWalledRequirementKey), ThinWalledRequirement);
    else if (requirements.value(QLatin1String(kThinWalledRequirementKey)).toInt() == ThinWalledRequirement)
        requirements.remove(QLatin1String(kThinWalledRequirementKey));
    // OpenPBR key names (v7): stored natively; a reader that predates them refuses the file
    // through this requirement instead of reading every renamed value as its default.
    requirements.insert(QLatin1String(kKeyNamesRequirementKey), KeyNamesRequirement);
    object.insert(QStringLiteral("requirements"), requirements);
    object.insert(QStringLiteral("primaryUv"), uv0);
    object.insert(QStringLiteral("secondaryUv"), uv1);
    // Additive v4 members, written sparsely so pre-tertiary materials keep a
    // byte-identical payload.
    if (m_tertiaryUvEnabled) object.insert(QStringLiteral("tertiaryUvEnabled"), true);
    else object.remove(QStringLiteral("tertiaryUvEnabled"));
    if (!uv2.isEmpty()) object.insert(QStringLiteral("tertiaryUv"), uv2);
    else object.remove(QStringLiteral("tertiaryUv"));
    if (m_thinWalled) object.insert(QLatin1String(kThinWalledKey), true);
    else object.remove(QLatin1String(kThinWalledKey));
    QJsonObject environment = resources.value(QStringLiteral("Environment")).toObject();
    environment.remove(QStringLiteral("fallbackCubemap"));
    if (environment.isEmpty()) resources.remove(QStringLiteral("Environment"));
    else resources.insert(QStringLiteral("Environment"), environment);
    object.insert(QStringLiteral("resources"), resources);
    object.insert(QStringLiteral("settings"), m_settings);
    return object;
}

bool MaterialDocument::fromJson(const QJsonObject& object, QString* error)
{
    if (object.value(QStringLiteral("schema")).toString() != QStringLiteral("FO4.PBRM.Material")) {
        if (error) *error = QStringLiteral("The PBRM payload schema is not recognized.");
        return false;
    }
    const int schemaVersion = object.value(QStringLiteral("schemaVersion")).toInt(-1);
    if (schemaVersion != static_cast<int>(Version)) {
        if (error) *error = QStringLiteral("The PBRM JSON schema version is not supported.");
        return false;
    }

    const QString shaderName = object.value(QStringLiteral("shader")).toString();
    bool knownShader = false;
    for (const QString& candidate : shaderModeNames()) {
        if (shaderName.compare(candidate, Qt::CaseInsensitive) == 0) {
            knownShader = true;
            break;
        }
    }
    if (!knownShader) {
        if (error) *error = QStringLiteral("The PBRM shader family is not recognized.");
        return false;
    }

    const QStringList objectFields = {
        QStringLiteral("primaryUv"),
        QStringLiteral("secondaryUv"),
        QStringLiteral("tertiaryUv"),
        QStringLiteral("resources"),
        QStringLiteral("settings"),
		QStringLiteral("requirements")
    };
    for (const QString& field : objectFields) {
        if (object.contains(field) && !object.value(field).isObject()) {
            if (error) *error = QStringLiteral("The PBRM '%1' field must be an object.").arg(field);
            return false;
        }
    }
    for (const QString& boolField : {QStringLiteral("secondaryUvEnabled"), QStringLiteral("tertiaryUvEnabled"), QStringLiteral("thinWalled")}) {
        if (object.contains(boolField) && !object.value(boolField).isBool()) {
            if (error) *error = QStringLiteral("The PBRM '%1' field must be a boolean.").arg(boolField);
            return false;
        }
    }
	const QJsonObject requirements = object.value(QStringLiteral("requirements")).toObject();
	for (auto it = requirements.begin(); it != requirements.end(); ++it) {
		const double version = it.value().toDouble(-1.0);
		if (!it.value().isDouble() || version < 1.0 ||
		    version > static_cast<double>(std::numeric_limits<quint32>::max()) ||
		    std::floor(version) != version) {
			if (error) *error = QStringLiteral("The PBRM requirement '%1' must be a positive integer version.").arg(it.key());
			return false;
		}
	}
    if (!requirements.contains(QLatin1String(kKeyNamesRequirementKey))) {
        for (const char* container : {"primaryUv", "secondaryUv", "tertiaryUv", "resources"}) {
            if (hasAnySlot(object.value(QLatin1String(container)).toObject())) {
                if (error) *error = QStringLiteral("Saved before PBRM v7 (old key names); not supported.");
                return false;
            }
        }
    }

    m_shaderMode = shaderModeFromName(shaderName);
    m_secondaryUvEnabled = object.value(QStringLiteral("secondaryUvEnabled")).toBool(false);
    m_tertiaryUvEnabled = object.value(QStringLiteral("tertiaryUvEnabled")).toBool(false);
    m_thinWalled = object.value(QLatin1String(kThinWalledKey)).toBool(false)
        || object.value(QStringLiteral("openPbr")).toObject().value(QStringLiteral("geometry_thin_walled")).toBool(false);
    const bool hadRootThinWalled = m_thinWalled;
    m_uv0 = object.value(QStringLiteral("primaryUv")).toObject();
    m_uv1 = object.value(QStringLiteral("secondaryUv")).toObject();
    m_uv2 = object.value(QStringLiteral("tertiaryUv")).toObject();
    m_resources = object.value(QStringLiteral("resources")).toObject();
    QJsonObject environment = m_resources.value(QStringLiteral("Environment")).toObject();
    environment.remove(QStringLiteral("fallbackCubemap"));
    if (environment.isEmpty()) m_resources.remove(QStringLiteral("Environment"));
    else m_resources.insert(QStringLiteral("Environment"), environment);
    m_settings = object.value(QStringLiteral("settings")).toObject();
    pinOpenPbrDefaultsInDocument(&m_uv0, &m_uv1, &m_uv2, &m_resources, true);
	m_unknownRoot = object;
	for (const QString& known : {
	         QStringLiteral("schema"), QStringLiteral("schemaVersion"), QStringLiteral("shader"),
	         QStringLiteral("secondaryUvEnabled"), QStringLiteral("primaryUv"), QStringLiteral("secondaryUv"),
	         QStringLiteral("tertiaryUvEnabled"), QStringLiteral("tertiaryUv"), QStringLiteral("thinWalled"),
	         QStringLiteral("resources"), QStringLiteral("settings")}) {
		m_unknownRoot.remove(known);
	}
    // Subsurface layout v2 comes back from the root requirement (absent = v1, the default).
    if (m_uv0.contains(QStringLiteral("primarySubsurface"))
        && object.value(QStringLiteral("requirements")).toObject()
               .value(QLatin1String(kSubsurfaceRequirementKey)).toInt(0) >= SubsurfaceLayoutRequirement) {
        QJsonObject slot = m_uv0.value(QStringLiteral("primarySubsurface")).toObject();
        QJsonObject values = slot.value(QStringLiteral("values")).toObject();
        values.insert(QLatin1String(kSubsurfaceLayoutKey), QLatin1String(kSubsurfaceLayoutV2));
        slot.insert(QStringLiteral("values"), values);
        m_uv0.insert(QStringLiteral("primarySubsurface"), slot);
    }
    // OpenPBR thin-walled migration for explicit "Thin Transmission" mode:
    // -> thinWalled true, weight = clamp(transmission * thickness * thicknessValue, 0, 1),
    // transmissionTint folded into scatterTint (linear multiply), old keys removed.
    // Every other file (Diffusion Profile, Combined, absent mode, disabled) is untouched.
    if (!hadRootThinWalled && m_uv0.contains(QStringLiteral("primarySubsurface"))) {
        QJsonObject slot = m_uv0.value(QStringLiteral("primarySubsurface")).toObject();
        if (slot.value(QStringLiteral("enabled")).toBool(false)) {
            QJsonObject values = slot.value(QStringLiteral("values")).toObject();
            const bool explicitThin = values.value(QStringLiteral("subsurface_mode")).toString() == QLatin1String("Thin Transmission");
            if (explicitThin) {
                m_thinWalled = true;
                const double transmission = values.value(QStringLiteral("transmission")).toDouble(0.0);
                const double scale = values.value(QStringLiteral("subsurface_thickness_scale")).toDouble(1.0);
                const bool isV2 = values.value(QLatin1String(kSubsurfaceLayoutKey)).toString() == QLatin1String(kSubsurfaceLayoutV2);
                double thicknessValue = 1.0;
                if (isV2) {
                    const QJsonObject paramsSlot = m_uv0.value(QStringLiteral("primarySubsurfaceParams")).toObject();
                    if (paramsSlot.value(QStringLiteral("enabled")).toBool(false))
                        thicknessValue = paramsSlot.value(QStringLiteral("values")).toObject().value(QStringLiteral("subsurface_thickness")).toDouble(1.0);
                } else {
                    thicknessValue = values.value(QStringLiteral("subsurface_thickness")).toDouble(1.0);
                }
                values.insert(QStringLiteral("subsurface_weight"), std::clamp(transmission * scale * thicknessValue, 0.0, 1.0));
                const bool useBaseColor = values.value(QStringLiteral("subsurface_use_base_color")).toBool(false);
                const bool hasScatterMap = !slot.value(QStringLiteral("path")).toString().trimmed().isEmpty();
                const bool samplesScatterMap = hasScatterMap && !values.value(QStringLiteral("subsurface_color_override")).toBool(true);
                if (!useBaseColor && !samplesScatterMap && values.contains(QStringLiteral("transmissionTint"))) {
                    double tintSrgb[3] = {1.0, 1.0, 1.0};
                    if (parseHexColor(values.value(QStringLiteral("transmissionTint")).toString(), tintSrgb)
                        && (tintSrgb[0] < 1.0 || tintSrgb[1] < 1.0 || tintSrgb[2] < 1.0)) {
                        double scatterSrgb[3] = {1.0, 1.0, 1.0};
                        if (!parseHexColor(values.value(QStringLiteral("subsurface_color")).toString(QStringLiteral("#FFFFFF")), scatterSrgb))
                            scatterSrgb[0] = scatterSrgb[1] = scatterSrgb[2] = 1.0;
                        double folded[3];
                        for (int i = 0; i < 3; ++i)
                            folded[i] = std::clamp(srgbChannelToLinear(scatterSrgb[i]) * srgbChannelToLinear(tintSrgb[i]), 0.0, 1.0);
                        values.insert(QStringLiteral("subsurface_color"), hexForLinear(folded));
                        values.insert(QStringLiteral("subsurface_color_override"), true);
                    }
                }
                values.remove(QStringLiteral("subsurface_mode"));
                values.remove(QStringLiteral("transmission"));
                values.remove(QStringLiteral("transmissionTint"));
                slot.insert(QStringLiteral("values"), values);
                m_uv0.insert(QStringLiteral("primarySubsurface"), slot);
            }
        }
    }
    if (m_thinWalled && m_uv0.contains(QStringLiteral("primarySubsurface"))) {
        QJsonObject slot = m_uv0.value(QStringLiteral("primarySubsurface")).toObject();
        QJsonObject values = slot.value(QStringLiteral("values")).toObject();
        values.insert(QLatin1String(kThinWalledKey), true);
        slot.insert(QStringLiteral("values"), values);
        m_uv0.insert(QStringLiteral("primarySubsurface"), slot);
    }
    m_modified = false;
    return true;
}

int MaterialDocument::subsurfaceLayout() const
{
    return textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"))
                   .values.value(QLatin1String(kSubsurfaceLayoutKey)).toString() == QLatin1String(kSubsurfaceLayoutV2)
        ? 2 : 1;
}

bool MaterialDocument::upgradeSubsurfaceLayoutV2(QString* reason)
{
    if (!m_uv0.contains(QStringLiteral("primarySubsurface"))) {
        if (reason) *reason = QStringLiteral("no primarySubsurface input");
        return false;
    }
    if (subsurfaceLayout() == 2) return true;
    TextureSlotState slot = textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"));
    const bool mapped = slot.enabled && !slot.path.trimmed().isEmpty();
    const bool samplesRgb = mapped && !slot.values.value(QStringLiteral("subsurface_color_override")).toBool(true);
    const bool samplesA = mapped && !slot.values.value(QStringLiteral("subsurface_thickness_override")).toBool(true);
    if (samplesRgb || samplesA) {
        if (reason)
            *reason = QStringLiteral("primarySubsurface samples its map (%1); the layout v2 texture repack "
                                     "(RGB to sRGB, A to primarySubsurfaceParams G) is not written yet")
                          .arg(samplesRgb && samplesA ? QStringLiteral("RGB and A") : (samplesRgb ? QStringLiteral("RGB") : QStringLiteral("A")));
        return false;
    }
    // The v1 runtime multiplies the linear scatter tint by the profile colour; v2 does not, so bake it.
    double encoded[3] = {1.0, 1.0, 1.0};
    if (!parseHexColor(slot.values.value(QStringLiteral("subsurface_color")).toString(QStringLiteral("#FFFFFF")), encoded))
        encoded[0] = encoded[1] = encoded[2] = 1.0; // the runtime's fallback for a malformed colour
    double profile[3];
    subsurfaceProfileLinear(slot.values, profile);
    double baked[3];
    for (int i = 0; i < 3; ++i) baked[i] = srgbChannelToLinear(encoded[i]) * profile[i];
    slot.values.insert(QStringLiteral("subsurface_color"), hexForLinear(baked));
    // v2 reads the constant thickness from primarySubsurfaceParams (a missing params input means 1).
    const double thickness = std::clamp(slot.values.value(QStringLiteral("subsurface_thickness")).toDouble(1.0), 0.0, 1.0);
    slot.values.remove(QStringLiteral("subsurface_thickness"));
    slot.values.remove(QStringLiteral("subsurface_thickness_override"));
    // subsurface_weight_override stays at its default (checked): the constant weight, exactly as v1.
    slot.values.insert(QLatin1String(kSubsurfaceLayoutKey), QLatin1String(kSubsurfaceLayoutV2));
    setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"), slot);
    TextureSlotState params = textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurfaceParams"));
    params.enabled = true;
    params.values.insert(QStringLiteral("subsurface_thickness"), thickness);
    setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurfaceParams"), params);
    m_modified = true;
    return true;
}

QVector<SurfaceStateSpec> surfaceStatePresets()
{
    // The five original named states, expressed through the generic profile.
    // Constants mirror the legacy SurfaceStates/* defaults; the directional /
    // ripple enhancements are enabled where they make physical sense.
    SurfaceStateSpec wetness;
    wetness.slot = 0; wetness.name = QStringLiteral("Wetness");
    wetness.tagLiquid = true;
    // Darken mode multiplies toward the raw color: 1-0.65 legacy darkening.
    wetness.color = QStringLiteral("#595959"); wetness.blendMode = 0;
    wetness.porosityInfluence = 1;
    wetness.roughnessTarget = .08; wetness.roughnessWeight = 1;
    wetness.filmF0 = .02;
    wetness.cavityBias = .2;
    wetness.directionality = .2; wetness.streaking = .35; wetness.ripples = true;
    wetness.edgeShedding = .3;
    wetness.gainRate = 1.5; wetness.dryRate = .3; wetness.retention = .3;
    wetness.aoBias = .15; wetness.heightBias = .3; wetness.roughnessBias = .1;
    wetness.metalSeal = .8; wetness.emissiveDry = .4;
    wetness.respectsShelter = true;

    SurfaceStateSpec dust;
    dust.slot = 1; dust.name = QStringLiteral("Dust");
    dust.tagParticulate = true;
    dust.color = QStringLiteral("#B8A88A"); dust.blendMode = 1;
    dust.desaturation = .5;
    dust.roughnessTarget = .4; dust.roughnessWeight = 1; dust.roughnessMode = 1;
    dust.cavityBias = .3;
    dust.directionality = .5;
    dust.edgeShedding = .35;
    dust.gainRate = .7; dust.dryRate = .2;
    dust.aoBias = .35; dust.heightBias = .1; dust.roughnessBias = .25; dust.emissiveDry = .3;
    dust.respectsShelter = true;

    SurfaceStateSpec frost;
    frost.slot = 2; frost.name = QStringLiteral("Frost");
    frost.tagFrozen = true;
    frost.color = QStringLiteral("#DDE8F0"); frost.blendMode = 2;
    frost.roughnessTarget = .55; frost.roughnessWeight = 1;
    frost.f0Target = .023; frost.f0Weight = 1;
    frost.killMetallic = true;
    frost.sparkle = .35;
    frost.cavityBias = .25;
    frost.directionality = .35;
    frost.edgeShedding = .25;
    frost.gainRate = .8; frost.dryRate = .5;
    frost.aoBias = .2; frost.heightBias = .15; frost.roughnessBias = .15; frost.emissiveDry = .7;
    frost.respectsShelter = true;

    SurfaceStateSpec heat;
    heat.slot = 3; heat.name = QStringLiteral("Heat");
    heat.tagThermal = true;
    heat.color = QStringLiteral("#B3B3B3"); heat.blendMode = 0;  // char darkening .7
    heat.roughnessTarget = .85; heat.roughnessWeight = .7;
    heat.glowIntensity = 4;
    heat.gainRate = 1.2; heat.dryRate = .6;

    SurfaceStateSpec blood;
    blood.slot = 4; blood.name = QStringLiteral("Blood");
    blood.tagLiquid = true; blood.tagViscous = true;
    blood.color = QStringLiteral("#5A0E0C"); blood.blendMode = 2;
    blood.porosityInfluence = 1;
    blood.roughnessTarget = .45; blood.roughnessWeight = 1;
    blood.filmF0 = .01;
    blood.resistance = .3;
    blood.streaking = .5;
    blood.edgeShedding = .15;
    blood.gainRate = 2; blood.dryRate = .15; blood.retention = .2;
    blood.aoBias = .1; blood.heightBias = .2; blood.metalSeal = .5;

    return {wetness, dust, frost, heat, blood};
}

namespace {

int stateChannelIndex(const QString& value)
{
    return value == QStringLiteral("R") ? 0 : value == QStringLiteral("G") ? 1
        : value == QStringLiteral("B") ? 2 : value == QStringLiteral("A") ? 3 : -1;
}

QString stateChannelName(int channel)
{
    return channel == 0 ? QStringLiteral("R") : channel == 1 ? QStringLiteral("G")
        : channel == 2 ? QStringLiteral("B") : channel == 3 ? QStringLiteral("A") : QStringLiteral("None");
}

// Applies sparse JSON keys over the spec's current values. Shared between the
// legacy per-material group reader and the definitions-asset reader.
void applyStateJson(SurfaceStateSpec& state, const QJsonObject& group)
{
    state.enabled = group.value(QStringLiteral("enabled")).toBool(state.enabled);
    state.name = group.value(QStringLiteral("name")).toString(state.name);
    state.tagLiquid = group.value(QStringLiteral("tagLiquid")).toBool(state.tagLiquid);
    state.tagParticulate = group.value(QStringLiteral("tagParticulate")).toBool(state.tagParticulate);
    state.tagFrozen = group.value(QStringLiteral("tagFrozen")).toBool(state.tagFrozen);
    state.tagThermal = group.value(QStringLiteral("tagThermal")).toBool(state.tagThermal);
    state.tagViscous = group.value(QStringLiteral("tagViscous")).toBool(state.tagViscous);
    state.resistance = group.value(QStringLiteral("resistance")).toDouble(state.resistance);
    state.gainRate = group.value(QStringLiteral("gainRate")).toDouble(state.gainRate);
    state.dryRate = group.value(QStringLiteral("dryRate")).toDouble(state.dryRate);
    state.retention = group.value(QStringLiteral("retention")).toDouble(state.retention);
    state.color = group.value(QStringLiteral("color")).toString(state.color);
    const QString defaultBlend = state.blendMode == 0 ? QStringLiteral("Darken") : (state.blendMode == 2 ? QStringLiteral("Coat") : QStringLiteral("Tint"));
    const QString blend = group.value(QStringLiteral("blendMode")).toString(defaultBlend);
    state.blendMode = blend == QStringLiteral("Darken") ? 0 : (blend == QStringLiteral("Coat") ? 2 : 1);
    state.desaturation = group.value(QStringLiteral("desaturation")).toDouble(state.desaturation);
    state.porosityInfluence = group.value(QStringLiteral("porosityInfluence")).toDouble(state.porosityInfluence);
    state.roughnessTarget = group.value(QStringLiteral("roughnessTarget")).toDouble(state.roughnessTarget);
    state.roughnessWeight = group.value(QStringLiteral("roughnessWeight")).toDouble(state.roughnessWeight);
    const QString defaultRoughMode = state.roughnessMode == 1 ? QStringLiteral("Additive Raise") : QStringLiteral("Toward Target");
    state.roughnessMode = group.value(QStringLiteral("roughnessMode")).toString(defaultRoughMode) == QStringLiteral("Additive Raise") ? 1 : 0;
    state.f0Target = group.value(QStringLiteral("f0Target")).toDouble(state.f0Target);
    state.f0Weight = group.value(QStringLiteral("f0Weight")).toDouble(state.f0Weight);
    state.filmF0 = group.value(QStringLiteral("filmF0")).toDouble(state.filmF0);
    state.killMetallic = group.value(QStringLiteral("killMetallic")).toBool(state.killMetallic);
    state.sparkle = group.value(QStringLiteral("sparkle")).toDouble(state.sparkle);
    state.glowIntensity = group.value(QStringLiteral("glowIntensity")).toDouble(state.glowIntensity);
    state.cavityBias = group.value(QStringLiteral("cavityBias")).toDouble(state.cavityBias);
    state.aoBias = group.value(QStringLiteral("aoBias")).toDouble(state.aoBias);
    state.heightBias = group.value(QStringLiteral("heightBias")).toDouble(state.heightBias);
    state.roughnessBias = group.value(QStringLiteral("roughnessBias")).toDouble(state.roughnessBias);
    state.metalSeal = group.value(QStringLiteral("metalSeal")).toDouble(state.metalSeal);
    state.emissiveDry = group.value(QStringLiteral("emissiveDry")).toDouble(state.emissiveDry);
    state.threshold = group.value(QStringLiteral("threshold")).toDouble(state.threshold);
    state.softness = group.value(QStringLiteral("softness")).toDouble(state.softness);
    state.directionality = group.value(QStringLiteral("directionality")).toDouble(state.directionality);
    state.streaking = group.value(QStringLiteral("streaking")).toDouble(state.streaking);
    state.edgeShedding = group.value(QStringLiteral("edgeShedding")).toDouble(state.edgeShedding);
    state.ripples = group.value(QStringLiteral("ripples")).toBool(state.ripples);
    state.respectsShelter = group.value(QStringLiteral("respectsShelter")).toBool(state.respectsShelter);
    state.maskChannel = stateChannelIndex(group.value(QStringLiteral("maskChannel")).toString(stateChannelName(state.maskChannel)));
    state.shelterChannel = stateChannelIndex(group.value(QStringLiteral("shelterChannel")).toString(stateChannelName(state.shelterChannel)));
}

// Serializes the definition-facing profile (never the legacy per-material
// mask/shelter fields — those are material bindings in v5).
QJsonObject stateToDefinitionJson(const SurfaceStateSpec& state)
{
    QJsonObject object;
    object.insert(QStringLiteral("enabled"), state.enabled);
    object.insert(QStringLiteral("name"), state.name);
    object.insert(QStringLiteral("tagLiquid"), state.tagLiquid);
    object.insert(QStringLiteral("tagParticulate"), state.tagParticulate);
    object.insert(QStringLiteral("tagFrozen"), state.tagFrozen);
    object.insert(QStringLiteral("tagThermal"), state.tagThermal);
    object.insert(QStringLiteral("tagViscous"), state.tagViscous);
    object.insert(QStringLiteral("resistance"), state.resistance);
    object.insert(QStringLiteral("gainRate"), state.gainRate);
    object.insert(QStringLiteral("dryRate"), state.dryRate);
    object.insert(QStringLiteral("retention"), state.retention);
    object.insert(QStringLiteral("color"), state.color);
    object.insert(QStringLiteral("blendMode"), state.blendMode == 0 ? QStringLiteral("Darken") : (state.blendMode == 2 ? QStringLiteral("Coat") : QStringLiteral("Tint")));
    object.insert(QStringLiteral("desaturation"), state.desaturation);
    object.insert(QStringLiteral("porosityInfluence"), state.porosityInfluence);
    object.insert(QStringLiteral("roughnessTarget"), state.roughnessTarget);
    object.insert(QStringLiteral("roughnessWeight"), state.roughnessWeight);
    object.insert(QStringLiteral("roughnessMode"), state.roughnessMode == 1 ? QStringLiteral("Additive Raise") : QStringLiteral("Toward Target"));
    object.insert(QStringLiteral("f0Target"), state.f0Target);
    object.insert(QStringLiteral("f0Weight"), state.f0Weight);
    object.insert(QStringLiteral("filmF0"), state.filmF0);
    object.insert(QStringLiteral("killMetallic"), state.killMetallic);
    object.insert(QStringLiteral("sparkle"), state.sparkle);
    object.insert(QStringLiteral("glowIntensity"), state.glowIntensity);
    object.insert(QStringLiteral("cavityBias"), state.cavityBias);
    object.insert(QStringLiteral("aoBias"), state.aoBias);
    object.insert(QStringLiteral("heightBias"), state.heightBias);
    object.insert(QStringLiteral("roughnessBias"), state.roughnessBias);
    object.insert(QStringLiteral("metalSeal"), state.metalSeal);
    object.insert(QStringLiteral("emissiveDry"), state.emissiveDry);
    object.insert(QStringLiteral("threshold"), state.threshold);
    object.insert(QStringLiteral("softness"), state.softness);
    object.insert(QStringLiteral("directionality"), state.directionality);
    object.insert(QStringLiteral("streaking"), state.streaking);
    object.insert(QStringLiteral("edgeShedding"), state.edgeShedding);
    object.insert(QStringLiteral("ripples"), state.ripples);
    object.insert(QStringLiteral("respectsShelter"), state.respectsShelter);
    return object;
}

} // namespace

QVector<SurfaceStateSpec> resolveSurfaceStates(const MaterialDocument& document)
{
    // Slots 0-4 default to the factory presets (overridden by any legacy
    // named-group constants, so pre-redesign documents keep their exact look);
    // slots 5-7 default to disabled blanks. Authored SurfaceStates/StateN keys
    // are sparse overrides of those per-slot defaults, so a document that
    // tweaks one key stays consistent with everything the editor displays.
    QVector<SurfaceStateSpec> presets = surfaceStatePresets();
    const QJsonObject wet = document.settingGroup(QStringLiteral("SurfaceStates/Wetness"));
    const QJsonObject dust = document.settingGroup(QStringLiteral("SurfaceStates/Dust"));
    const QJsonObject frost = document.settingGroup(QStringLiteral("SurfaceStates/Frost"));
    const QJsonObject heat = document.settingGroup(QStringLiteral("SurfaceStates/Heat"));
    const QJsonObject blood = document.settingGroup(QStringLiteral("SurfaceStates/Blood"));
    const bool legacy = !wet.isEmpty() || !dust.isEmpty() || !frost.isEmpty() || !heat.isEmpty() || !blood.isEmpty();
    const auto grayHex = [](double value) {
        const int c = std::clamp(int(std::lround(value * 255.0)), 0, 255);
        return QStringLiteral("#%1%1%1").arg(c, 2, 16, QLatin1Char('0')).toUpper();
    };
    if (!wet.isEmpty()) {
        presets[0].color = grayHex(1.0 - wet.value(QStringLiteral("darkening")).toDouble(.65));
        presets[0].roughnessTarget = wet.value(QStringLiteral("wetRoughness")).toDouble(.08);
        presets[0].filmF0 = wet.value(QStringLiteral("filmF0")).toDouble(.02);
    }
    if (!dust.isEmpty()) {
        presets[1].color = dust.value(QStringLiteral("color")).toString(presets[1].color);
        presets[1].roughnessTarget = dust.value(QStringLiteral("roughnessRaise")).toDouble(.4);
        presets[1].desaturation = dust.value(QStringLiteral("desaturation")).toDouble(.5);
    }
    if (!frost.isEmpty()) {
        presets[2].color = frost.value(QStringLiteral("color")).toString(presets[2].color);
        presets[2].roughnessTarget = frost.value(QStringLiteral("frostRoughness")).toDouble(.55);
        presets[2].sparkle = frost.value(QStringLiteral("sparkle")).toDouble(.35);
    }
    if (!heat.isEmpty()) {
        presets[3].glowIntensity = heat.value(QStringLiteral("glowIntensity")).toDouble(4);
        presets[3].color = grayHex(heat.value(QStringLiteral("charDarkening")).toDouble(.7));
        presets[3].roughnessTarget = heat.value(QStringLiteral("charRoughness")).toDouble(.85);
    }
    if (!blood.isEmpty()) {
        presets[4].color = blood.value(QStringLiteral("color")).toString(presets[4].color);
        presets[4].roughnessTarget = .6 - .45 * blood.value(QStringLiteral("wetSheen")).toDouble(.35);
    }
    if (legacy) {
        // Visual parity with the pre-redesign shader: the enhancements did not
        // exist when these documents were authored.
        for (SurfaceStateSpec& state : presets) {
            state.directionality = 0; state.streaking = 0; state.ripples = false;
            state.edgeShedding = 0; state.retention = 0; state.aoBias = 0;
            state.heightBias = 0; state.roughnessBias = 0; state.metalSeal = 0; state.emissiveDry = 0;
        }
    }

    QVector<SurfaceStateSpec> states;
    for (int slot = 0; slot < MaxSurfaceStates; ++slot) {
        SurfaceStateSpec state;
        if (slot < presets.size()) state = presets[slot];
        else { state.enabled = false; state.name = QStringLiteral("State %1").arg(slot + 1); }
        state.slot = slot;
        const QJsonObject group = document.settingGroup(QStringLiteral("SurfaceStates/State%1").arg(slot));
        if (!group.isEmpty()) applyStateJson(state, group);
        if (state.enabled) states.append(state);
    }
    return states;
}

QVector<float> surfaceStateInteractions(const QVector<SurfaceStateSpec>& states, const QVector<float>& amounts)
{
    const auto clamp01 = [](float value) { return std::clamp(value, 0.0f, 1.0f); };
    const int count = std::min(int(states.size()), int(amounts.size()));
    QVector<float> effective(states.size(), 0.0f);
    float thermal = 0;
    for (int i = 0; i < count; ++i)
        if (states[i].tagThermal) thermal = std::max(thermal, clamp01(amounts[i]));
    // Thermal dries liquids and melts frozen; melting yields liquid.
    float meltYield = 0;
    for (int i = 0; i < count; ++i) {
        float amount = clamp01(amounts[i]);
        const auto& state = states[i];
        const float susceptibility = float(1.0 - state.resistance) * (state.tagViscous ? .4f : 1.0f);
        if (state.tagFrozen && !state.tagThermal) {
            meltYield = std::max(meltYield, amount * thermal * susceptibility * .5f);
            amount *= 1.0f - thermal * susceptibility;
        }
        if (state.tagLiquid && !state.tagThermal)
            amount *= 1.0f - thermal * susceptibility;
        effective[i] = amount;
    }
    // Melted frost feeds the first non-viscous liquid state.
    for (int i = 0; i < count; ++i)
        if (states[i].tagLiquid && !states[i].tagViscous) { effective[i] = clamp01(effective[i] + meltYield); break; }
    float thinLiquid = 0;
    for (int i = 0; i < count; ++i)
        if (states[i].tagLiquid && !states[i].tagViscous) thinLiquid = std::max(thinLiquid, effective[i]);
    // Thin liquids wash particulates and dilute viscous liquids.
    for (int i = 0; i < count; ++i) {
        const auto& state = states[i];
        const float susceptibility = float(1.0 - state.resistance);
        if (state.tagParticulate)
            effective[i] *= 1.0f - thinLiquid * .8f * susceptibility * (state.tagViscous ? .5f : 1.0f);
        else if (state.tagLiquid && state.tagViscous)
            effective[i] *= 1.0f - thinLiquid * .4f * susceptibility;
        effective[i] = clamp01(effective[i]);
    }
    return effective;
}

QJsonObject surfaceStateDefinitionsToJson(const QVector<SurfaceStateSpec>& states)
{
    QJsonObject object;
    object.insert(QStringLiteral("schema"), QStringLiteral("FO4.PBRM.SurfaceStateDefinitions"));
    object.insert(QStringLiteral("schemaVersion"), 1);
    QJsonArray array;
    for (const auto& state : states) array.append(stateToDefinitionJson(state));
    object.insert(QStringLiteral("states"), array);
    return object;
}

QVector<SurfaceStateSpec> surfaceStateDefinitionsFromJson(const QJsonObject& object, QString* error)
{
    if (object.value(QStringLiteral("schema")).toString() != QStringLiteral("FO4.PBRM.SurfaceStateDefinitions")) {
        if (error) *error = QStringLiteral("Not a FO4.PBRM.SurfaceStateDefinitions document.");
        return {};
    }
    if (object.value(QStringLiteral("schemaVersion")).toInt(-1) != 1) {
        if (error) *error = QStringLiteral("Unsupported surface state definitions schema version.");
        return {};
    }
    if (!object.value(QStringLiteral("states")).isArray()) {
        if (error) *error = QStringLiteral("The definitions 'states' field must be an array.");
        return {};
    }
    QVector<SurfaceStateSpec> states;
    const QJsonArray array = object.value(QStringLiteral("states")).toArray();
    for (const QJsonValue& value : array) {
        SurfaceStateSpec state;
        state.slot = states.size();
        state.name = QStringLiteral("State %1").arg(states.size() + 1);
        applyStateJson(state, value.toObject());
        states.append(state);
    }
    return states;
}

bool saveSurfaceStateDefinitions(const QString& fileName, const QVector<SurfaceStateSpec>& states, QString* error)
{
    QSaveFile file(fileName);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    // Indented: this asset is meant to be hand-edited and diffed by modders.
    const QByteArray payload = QJsonDocument(surfaceStateDefinitionsToJson(states)).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size() || !file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

bool loadSurfaceStateDefinitions(const QString& fileName, QVector<SurfaceStateSpec>* states, QString* error)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument json = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !json.isObject()) {
        if (error) *error = QStringLiteral("Invalid definitions JSON: %1").arg(parseError.errorString());
        return false;
    }
    QString parseFailure;
    const QVector<SurfaceStateSpec> parsed = surfaceStateDefinitionsFromJson(json.object(), &parseFailure);
    if (parsed.isEmpty() && !parseFailure.isEmpty()) {
        if (error) *error = parseFailure;
        return false;
    }
    if (states) *states = parsed;
    return true;
}

bool hasLegacySurfaceStateGroups(const MaterialDocument& document)
{
    for (const QString& legacyName : {QStringLiteral("Wetness"), QStringLiteral("Dust"), QStringLiteral("Frost"), QStringLiteral("Heat"), QStringLiteral("Blood")})
        if (!document.settingGroup(QStringLiteral("SurfaceStates/") + legacyName).isEmpty()) return true;
    for (int slot = 0; slot < MaxSurfaceStates; ++slot)
        if (!document.settingGroup(QStringLiteral("SurfaceStates/State%1").arg(slot)).isEmpty()) return true;
    return false;
}

int stripLegacySurfaceStateGroups(MaterialDocument& document)
{
    int removed = 0;
    for (const QString& legacyName : {QStringLiteral("Wetness"), QStringLiteral("Dust"), QStringLiteral("Frost"), QStringLiteral("Heat"), QStringLiteral("Blood")}) {
        if (document.settingGroup(QStringLiteral("SurfaceStates/") + legacyName).isEmpty()) continue;
        document.clearSettingGroup(QStringLiteral("SurfaceStates/") + legacyName);
        ++removed;
    }
    for (int slot = 0; slot < MaxSurfaceStates; ++slot) {
        if (document.settingGroup(QStringLiteral("SurfaceStates/State%1").arg(slot)).isEmpty()) continue;
        document.clearSettingGroup(QStringLiteral("SurfaceStates/State%1").arg(slot));
        ++removed;
    }
    return removed;
}

int stripLegacySurfaceData(MaterialDocument& document)
{
    int removed = stripLegacySurfaceStateGroups(document);
    for (const QString& setName : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")}) {
        QJsonObject set = document.textureSet(setName);
        QStringList slotKeys;
        for (auto it = set.constBegin(); it != set.constEnd(); ++it) slotKeys << it.key();
        bool setChanged = false;
        for (const QString& slotKey : slotKeys) {
            if (slotKey.endsWith(QStringLiteral("SurfaceStateResponse"))) {
                set.remove(slotKey);
                setChanged = true;
                ++removed;
                continue;
            }
            if (!slotKey.endsWith(QStringLiteral("Normal"))) continue;
            QJsonObject slotObject = set.value(slotKey).toObject();
            QJsonObject values = slotObject.value(QStringLiteral("values")).toObject();
            bool valuesChanged = false;
            for (const QString& retired : {QStringLiteral("layerMaskInAlpha"), QStringLiteral("overrideLayerMask"), QStringLiteral("layerMask")}) {
                if (!values.contains(retired)) continue;
                values.remove(retired);
                valuesChanged = true;
            }
            if (valuesChanged) {
                slotObject.insert(QStringLiteral("values"), values);
                set.insert(slotKey, slotObject);
                setChanged = true;
                ++removed;
            }
        }
        if (setChanged) document.setTextureSet(setName, set);
    }
    return removed;
}

bool extractLegacyStates(const MaterialDocument& document, const QString& fileName, QString* error)
{
    return saveSurfaceStateDefinitions(fileName, resolveSurfaceStates(document), error);
}

QVector<SurfaceStateSpec> activeSurfaceStateDefinitions(QString* sourcePath)
{
    if (sourcePath) sourcePath->clear();
    const QString path = QSettings().value(QStringLiteral("surfaceStates/definitionsPath")).toString();
    if (!path.trimmed().isEmpty()) {
        QVector<SurfaceStateSpec> loaded;
        if (loadSurfaceStateDefinitions(path, &loaded) && !loaded.isEmpty()) {
            QVector<SurfaceStateSpec> enabled;
            for (const auto& state : loaded)
                if (state.enabled && enabled.size() < MaxSurfaceStates) enabled.append(state);
            if (!enabled.isEmpty()) {
                if (sourcePath) *sourcePath = path;
                return enabled;
            }
        }
    }
    return surfaceStatePresets();
}

} // namespace Pbr
