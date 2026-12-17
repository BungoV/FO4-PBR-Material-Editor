#include "bgsmreader.h"
#include "geometryao.h"
#include "materialdocument.h"
#include "disclosureicon.h"
#include "texturearchive.h"
#include "texturecache.h"
#include "textureimage.h"
#include "texturepacker.h"
#include "texturewriter.h"
#include "vkcontext.h"
#include "vkpreviewrenderer.h"
#include "texturebrowserdialog.h"
#include "textureslotwidget.h"
#include "openpbrinputcard.h"
#include "previewmesh.h"
#include "colorpicker.h"
#include "mainwindow.h"
#include "materialpreviewwidget.h"
#define TINYEXR_USE_MINIZ 0
#include "tinyexr.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDataStream>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QGroupBox>
#include <QTemporaryDir>
#include <QTextStream>
#include <QDoubleSpinBox>
#include <QToolButton>
#include <QTreeWidget>
#include <QTabWidget>
#include <QUndoStack>
#include <QtEndian>
#include <QtCore/qfloat16.h>

#include <algorithm>
#include <cmath>
#include <zlib.h>

namespace {

int failures = 0;

bool check(bool condition, const QString& message)
{
    QTextStream out(condition ? stdout : stderr);
    out << (condition ? "PASS: " : "FAIL: ") << message << Qt::endl;
    if (!condition) ++failures;
    return condition;
}

QString fixturePath(const QString& name)
{
    const QStringList candidates = {
        QDir::current().filePath(QStringLiteral("fixtures/") + name),
        QDir::current().filePath(QStringLiteral("tests/fixtures/") + name),
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../tests/fixtures/") + name)
    };
    for (const QString& candidate : candidates)
        if (QFileInfo::exists(candidate)) return QDir::cleanPath(candidate);
    return {};
}

QJsonObject readFixture(const QString& name)
{
    QFile file(fixturePath(name));
    if (!file.open(QIODevice::ReadOnly)) return {};
    QJsonParseError error;
    const QJsonDocument json = QJsonDocument::fromJson(file.readAll(), &error);
    return error.error == QJsonParseError::NoError && json.isObject() ? json.object() : QJsonObject();
}

QByteArray envelopeFor(const QJsonObject& object)
{
    const QByteArray payload = QJsonDocument(object).toJson(QJsonDocument::Compact);
    QByteArray envelope;
    QDataStream stream(&envelope, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream << Pbr::MaterialDocument::Magic << Pbr::MaterialDocument::Version << static_cast<quint32>(payload.size());
    envelope.append(payload);
    return envelope;
}

QByteArray payloadFromEnvelope(const QByteArray& envelope)
{
    QByteArray copy = envelope;
    QDataStream stream(&copy, QIODevice::ReadOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    quint32 magic = 0;
    quint32 version = 0;
    quint32 size = 0;
    stream >> magic >> version >> size;
    if (magic != Pbr::MaterialDocument::Magic || version != Pbr::MaterialDocument::Version
        || size != static_cast<quint32>(copy.size() - 12)) return {};
    return copy.mid(12, size);
}

} // namespace

int main(int argc, char* argv[])
{
    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("FO4CommunityShadersTests"));
    QCoreApplication::setApplicationName(QStringLiteral("PBRMaterialEditorTests"));

    {
        QTemporaryDir textures;
        const QString folder = textures.filePath(QStringLiteral("Textures/Actors/PowerArmor"));
        QDir().mkpath(folder);
        QFile texture(QDir(folder).filePath(QStringLiteral("X01_Torso_BC.dds")));
        if (texture.open(QIODevice::WriteOnly)) {
            texture.write("DDS ");
            texture.close();
        }

        TextureBrowserDialog browser(textures.path());
        auto* tree = browser.findChild<QTreeWidget*>(QStringLiteral("TextureBrowserTree"));
        QTreeWidgetItem* actors = nullptr;
        if (tree) {
            for (int i = 0; i < tree->topLevelItemCount(); ++i)
                if (tree->topLevelItem(i)->text(0) == QStringLiteral("Actors")) actors = tree->topLevelItem(i);
        }
        const auto childNamed = [](QTreeWidgetItem* parent, const QString& name) {
            if (!parent) return static_cast<QTreeWidgetItem*>(nullptr);
            for (int i = 0; i < parent->childCount(); ++i)
                if (parent->child(i)->text(0) == name) return parent->child(i);
            return static_cast<QTreeWidgetItem*>(nullptr);
        };
        QTreeWidgetItem* powerArmor = childNamed(actors, QStringLiteral("PowerArmor"));
        QTreeWidgetItem* leaf = childNamed(powerArmor, QStringLiteral("X01_Torso_BC.dds"));
        check(tree && tree->rootIsDecorated() && actors && powerArmor && leaf,
            QStringLiteral("texture browser builds collapsible authored folder nodes"));
        check(leaf && leaf->text(0) == QStringLiteral("X01_Torso_BC.dds")
                && leaf->text(2) == QStringLiteral("Loose"),
            QStringLiteral("texture browser keeps source metadata on texture leaves"));

        const QString setFolder = textures.filePath(QStringLiteral("Textures/Sets"));
        QDir().mkpath(setFolder);
        QFile setTexture(QDir(setFolder).filePath(QStringLiteral("demo_base.dds")));
        if (setTexture.open(QIODevice::WriteOnly)) {
            setTexture.write("DDS ");
            setTexture.close();
        }

        TextureSlotSpec spec;
        spec.key = QStringLiteral("primaryBaseColor");
        spec.name = QStringLiteral("Base Color");
        spec.abbreviation = QStringLiteral("BC");
        spec.format = QStringLiteral("sRGB RGBA");
        spec.color = QColor(QStringLiteral("#5577AA"));
        Pbr::TextureSlotState state;
        state.enabled = true;
        state.expanded = true;
        TextureSlotWidget slot(QStringLiteral("UV0"), spec, state, textures.path());
        auto* path = slot.findChild<QLineEdit*>(QStringLiteral("TexturePath"));
        auto* findSet = slot.findChild<QPushButton*>(QStringLiteral("FindTextureSetButton"));
        int requests = 0;
        QObject::connect(&slot, &TextureSlotWidget::companionTexturesRequested,
            [&requests](const QString&, const QString&, const QString&) { ++requests; });
        if (path) {
            path->setText(QStringLiteral("Sets\\demo_base.dds"));
            QMetaObject::invokeMethod(path, "editingFinished", Qt::DirectConnection);
        }
        check(requests == 0 && findSet && findSet->isEnabled(),
            QStringLiteral("selecting a loose texture no longer prompts or auto-requests companions"));
        if (findSet) findSet->click();
        check(requests == 1,
            QStringLiteral("Find Set explicitly requests companion assignment"));
    }

    const QStringList names = Pbr::shaderModeNames();
    check(names.size() == 10, QStringLiteral("all ten shader families are registered"));
    check(names == QStringList({QStringLiteral("Standard"),
              QStringLiteral("Hair"), QStringLiteral("Eye"), QStringLiteral("Landscape"),
              QStringLiteral("Glass"), QStringLiteral("Water"), QStringLiteral("Unlit Effect"),
              QStringLiteral("Simple Lit Effect"), QStringLiteral("Physically Lit Effect"), QStringLiteral("Advanced")}),
        QStringLiteral("shader families use concise names and keep Advanced last"));
    QSet<QString> uniqueNames;
    for (const QString& name : names) uniqueNames.insert(name);
    check(uniqueNames.size() == names.size(), QStringLiteral("shader names are unique"));
    for (const QString& name : names)
        check(Pbr::shaderModeName(Pbr::shaderModeFromName(name)) == name, QStringLiteral("shader round-trip: %1").arg(name));
    check(Pbr::shaderModeName(Pbr::ShaderMode::AllFeatures) == QStringLiteral("Advanced"),
        QStringLiteral("authoring superset serializes as Advanced"));



    {
        // SPECULAR COLOR + SPECULAR IOR (per-input OpenPBR cards on UV0).
        MainWindow specularWindow;
        const OpenPbrInputCard* specularColorCard = nullptr;
        const OpenPbrInputCard* specularIorCard = nullptr;
        const OpenPbrInputCard* roughnessCard = nullptr;
        const OpenPbrInputCard* metalnessCard = nullptr;
        for (const OpenPbrInputCard* candidate : specularWindow.findChildren<OpenPbrInputCard*>()) {
            if (candidate->spec().paramName == QStringLiteral("specular_color")) specularColorCard = candidate;
            else if (candidate->spec().paramName == QStringLiteral("specular_ior")) specularIorCard = candidate;
            else if (candidate->spec().paramName == QStringLiteral("specular_roughness")) roughnessCard = candidate;
            else if (candidate->spec().paramName == QStringLiteral("base_metalness")) metalnessCard = candidate;
        }
        check(specularColorCard != nullptr && specularIorCard != nullptr,
            QStringLiteral("the primary layer offers separate specular color and specular IOR input cards"));
        check(roughnessCard != nullptr && metalnessCard != nullptr,
            QStringLiteral("the primary layer separates roughness and metalness into individual input cards"));

        QTemporaryDir specularDirectory;
        const QString specularTexture = QStringLiteral("plate_specular_color.png");
        QImage specularImage(2, 2, QImage::Format_RGBA8888);
        specularImage.fill(QColor(64, 96, 40, 255));
        check(specularImage.save(specularDirectory.filePath(specularTexture)),
            QStringLiteral("specular color fixture can be created"));

        Pbr::MaterialDocument plainMaterial;
        check(!plainMaterial.toJson().value(QStringLiteral("resources")).toObject()
                .value(QStringLiteral("UV0")).toObject()
                .contains(QStringLiteral("primarySpecularColor")),
            QStringLiteral("a material that never paints a specular color carries no such socket"));

        Pbr::TextureSlotState paintedSpecular;
        paintedSpecular.enabled = true;
        paintedSpecular.path = specularTexture;
        Pbr::MaterialDocument authoredSpecular;
        authoredSpecular.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySpecularColor"), paintedSpecular);
        QString specularError;
        const QString specularFile = specularDirectory.filePath(QStringLiteral("speccolor.pbrm"));
        check(authoredSpecular.save(specularFile, &specularError),
            QStringLiteral("a specular color material saves: %1").arg(specularError));
        Pbr::MaterialDocument reloadedSpecular;
        check(reloadedSpecular.load(specularFile, &specularError)
                && reloadedSpecular.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySpecularColor")).enabled
                && reloadedSpecular.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySpecularColor")).path == specularTexture,
            QStringLiteral("the specular color socket round-trips through the envelope"));

        // The preview's F0 lerp reads this map as a special layer, so the layer
        // being bound is the wiring the shading term depends on. Both
        // directions are asserted: a preview that never binds fails the second
        // check, one that always binds fails the first.
        PbrPreviewGL specularPreview;
        specularPreview.setMaterial(plainMaterial, specularDirectory.path());
        check(!specularPreview.specularColorLayerBound(),
            QStringLiteral("without the map the preview keeps the scalar F0 path"));
        specularPreview.setMaterial(authoredSpecular, specularDirectory.path());
        check(specularPreview.specularColorLayerBound(),
            QStringLiteral("with the map the preview resolves it into the F0 term"));
    }

    {
        PbrPreviewGL preview;
        preview.setLighting(8.0f,Qt::white,30.0f,25.0f,1.0f,0.0f,0.0f);
        check(qAbs(preview.effectiveKeyIntensity()-8.0f)<.001f,
            QStringLiteral("manual preview lighting retains its analytic key light"));
        preview.setDerivedEnvironmentShadow(true,.8f);
        check(preview.effectiveKeyIntensity()==0.0f,
            QStringLiteral("EXR-derived shadow mode cannot double-count an analytic key light"));
    }

    QTemporaryDir directory;
    check(directory.isValid(), QStringLiteral("temporary directory is available"));
    const QString channelTexture = directory.filePath(QStringLiteral("rgba-channels.png"));
    QImage channelImage(2, 2, QImage::Format_RGBA8888);
    channelImage.fill(QColor(128, 64, 32, 255));
    check(channelImage.save(channelTexture), QStringLiteral("RGBA channel fixture can be created"));

    TextureSlotSpec channelSpec;
    channelSpec.key = QStringLiteral("primaryRmaos");
    channelSpec.name = QStringLiteral("RMAOS");
    channelSpec.defaultEnabled = true;
    channelSpec.defaultExpanded = true;
    FieldSpec sourceField;
    sourceField.key = QStringLiteral("specular_roughness_override");
    sourceField.label = QStringLiteral("R • Roughness");
    sourceField.type = FieldType::Toggle;
    sourceField.defaultValue = true;
    FieldSpec fallbackField;
    fallbackField.key = QStringLiteral("specular_roughness");
    fallbackField.label = QStringLiteral("Roughness fallback");
    fallbackField.type = FieldType::Number;
    fallbackField.defaultValue = 0.5;
    fallbackField.minimum = 0.0;
    fallbackField.maximum = 1.0;
    channelSpec.fields = {sourceField, fallbackField};
    Pbr::TextureSlotState channelState;
    channelState.enabled = true;
    channelState.expanded = true;
    channelState.path = channelTexture;
    TextureSlotWidget channelWidget(QStringLiteral("UV0"), channelSpec, channelState);
    check(channelWidget.hasChannelSources(), QStringLiteral("texture inputs detect channels with constant fallbacks"));
    const auto fallbackEditors = channelWidget.findChildren<QDoubleSpinBox*>();
    if (check(fallbackEditors.size() == 1, QStringLiteral("texture input exposes one constant fallback editor"))) {
        check(!fallbackEditors.first()->isEnabled(),
            QStringLiteral("constant override is disabled while its texture channel is available"));
        channelWidget.setAllChannelSources(true);
        check(fallbackEditors.first()->isEnabled(), QStringLiteral("fallback value is enabled for a constant override"));
        check(channelWidget.state().values.value(QStringLiteral("specular_roughness_override")).toBool(false),
            QStringLiteral("per-texture master control persists the positive override state"));
        channelWidget.setAllChannelSources(false);
        check(!fallbackEditors.first()->isEnabled()
                && !channelWidget.state().values.value(QStringLiteral("specular_roughness_override")).toBool(true),
            QStringLiteral("available texture channels can disable their constant overrides"));
    }
    auto* channelPath = channelWidget.findChild<QLineEdit*>();
    if (check(channelPath != nullptr, QStringLiteral("texture input exposes a path line edit"))) {
        channelWidget.setAllChannelSources(true);
        channelPath->setText(channelTexture);
        QMetaObject::invokeMethod(channelPath, "editingFinished", Qt::DirectConnection);
        check(channelWidget.state().values.value(QStringLiteral("specular_roughness_override")).toBool(false),
            QStringLiteral("deliberate overrides survive replacement by another complete texture"));
        channelWidget.setAllChannelSources(false);
        channelPath->clear();
        QMetaObject::invokeMethod(channelPath, "editingFinished", Qt::DirectConnection);
        check(channelWidget.state().values.value(QStringLiteral("specular_roughness_override")).toBool(false),
            QStringLiteral("clearing a texture forces its constant override on"));
        channelPath->setText(channelTexture);
        QMetaObject::invokeMethod(channelPath, "editingFinished", Qt::DirectConnection);
        check(!channelWidget.state().values.value(QStringLiteral("specular_roughness_override")).toBool(true),
            QStringLiteral("loading a complete texture clears an automatically forced override"));
    }

    check(channelWidget.findChild<QLabel*>(QStringLiteral("StateBadge")) == nullptr,
        QStringLiteral("texture cards no longer show a status dot"));
    auto* disclosure = channelWidget.findChild<QToolButton*>(QStringLiteral("DisclosureButton"));
    const auto iconImage = [](const QIcon& icon) { return icon.pixmap(14, 14).toImage(); };
    const QColor disclosureColor(223, 226, 230);
    const QImage expandedImage = disclosure ? iconImage(disclosure->icon()) : QImage();
    if (disclosure) disclosure->click();
    check(disclosure && disclosure->text().isEmpty() && !channelWidget.state().expanded
            && expandedImage == iconImage(disclosureArrowIcon(true, 14, disclosureColor))
            && iconImage(disclosure->icon()) == iconImage(disclosureArrowIcon(false, 14, disclosureColor)),
        QStringLiteral("folded texture cards use the painted right-facing disclosure icon"));

    TextureSlotSpec dependentSpec;
    dependentSpec.key = QStringLiteral("primaryNormal");
    dependentSpec.name = QStringLiteral("Normal + Height");
    dependentSpec.defaultEnabled = true;
    dependentSpec.defaultExpanded = true;
    FieldSpec overrideNormal = sourceField;
    overrideNormal.key = QStringLiteral("geometry_normal_override");
    overrideNormal.label = QStringLiteral("RG • Tangent normal");
    FieldSpec normalValue;
    normalValue.key = QStringLiteral("geometry_normal");
    normalValue.label = QStringLiteral("Normal override");
    normalValue.type = FieldType::Color;
    normalValue.defaultValue = QStringLiteral("#8080FF");
    FieldSpec overrideHeight = sourceField;
    overrideHeight.key = QStringLiteral("geometry_height_override");
    overrideHeight.label = QStringLiteral("B • Height");
    FieldSpec heightValue = fallbackField;
    heightValue.key = QStringLiteral("geometry_height");
    heightValue.label = QStringLiteral("Height override");
    FieldSpec heightEnabled;
    heightEnabled.key = QStringLiteral("geometry_height_in_blue");
    heightEnabled.label = QStringLiteral("B contains height");
    heightEnabled.type = FieldType::Toggle;
    heightEnabled.defaultValue = false;
    dependentSpec.fields = {overrideNormal, normalValue, overrideHeight, heightValue, heightEnabled};
    TextureSlotWidget dependentWidget(QStringLiteral("UV0"), dependentSpec, Pbr::TextureSlotState{});
    check(dependentWidget.state().values.value(QStringLiteral("geometry_normal_override")).toBool(false)
            && !dependentWidget.state().values.value(QStringLiteral("geometry_height_override")).toBool(true),
        QStringLiteral("normal constants are available while disabled height channels stay off"));


    ColorEdit colorEdit(QColor(QStringLiteral("#FFEEDD")), false);
    bool colorSignal = false;
    QObject::connect(&colorEdit, &ColorEdit::colorChanged, [&](const QColor&) { colorSignal = true; });
    auto* colorHex = colorEdit.findChild<QLineEdit*>();
    check(colorHex != nullptr, QStringLiteral("inline color editor exposes a real selectable hex field"));
    colorHex->setText(QStringLiteral("#123456"));
    QMetaObject::invokeMethod(colorHex, "editingFinished", Qt::DirectConnection);
    check(colorEdit.color() == QColor(QStringLiteral("#123456")) && colorSignal,
        QStringLiteral("typed or pasted hex values update the material color and propagate"));

    Pbr::MaterialDocument document;
    document.setShaderMode(Pbr::ShaderMode::AllFeatures);
    document.setSecondaryUvEnabled(true);
    document.setTertiaryUvEnabled(true);
    Pbr::TextureSlotState tertiaryBase;
    tertiaryBase.enabled = true;
    tertiaryBase.path = QStringLiteral("textures\\armor\\prototype_overlay.dds");
    tertiaryBase.values.insert(QStringLiteral("base_layer_blend"), QStringLiteral("Masked Replace"));
    document.setTextureSlot(QStringLiteral("UV2"), QStringLiteral("tertiaryBaseColor"), tertiaryBase);
    document.setSetting(QStringLiteral("UV2"), QStringLiteral("source"), QStringLiteral("Mesh UV0"));
    document.setSetting(QStringLiteral("UV2/Composition"), QStringLiteral("edgeSoftness"), 0.25);
    Pbr::TextureSlotState stateResponse;
    stateResponse.enabled = true;
    stateResponse.path = QStringLiteral("textures\\armor\\prototype_state.dds");
    stateResponse.values.insert(QStringLiteral("porosity"), 0.8);
    document.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySurfaceStateResponse"), stateResponse);
    document.setSetting(QStringLiteral("SurfaceStates/Wetness"), QStringLiteral("wetRoughness"), 0.06);
    Pbr::TextureSlotState normal;
    normal.enabled = true;
    normal.expanded = false;
    normal.path = QStringLiteral("textures\\armor\\prototype_n.dds");
    normal.values.insert(QStringLiteral("geometry_normal_strength"), 0.75);
    normal.values.insert(QStringLiteral("geometry_height_in_blue"), true);
    document.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"), normal);
    Pbr::TextureSlotState landscapeArray;
    landscapeArray.enabled = true;
    landscapeArray.path = QStringLiteral("textures\\landscape\\terrain_base_array.dds");
    document.setTextureSlot(QStringLiteral("Landscape"), QStringLiteral("baseColorArray"), landscapeArray);
    Pbr::TextureSlotState legacyCubemap;
    legacyCubemap.enabled = true;
    legacyCubemap.path = QStringLiteral("Shared/Cubemaps/mipblur_DefaultOutside1.dds");
    document.setTextureSlot(QStringLiteral("Environment"), QStringLiteral("fallbackCubemap"), legacyCubemap);
    document.setSetting(QStringLiteral("Geometry/Source"), QStringLiteral("source"), QStringLiteral("Secondary Separate Height"));
    document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("enabled"), true);
    document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("mode"), QStringLiteral("Self-Shadowed POM"));
    document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("quality"), QStringLiteral("Ultra"));
    document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("depth"), 0.0625);
    document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("shadowSteps"), 32);
    document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("silhouetteClipping"), true);
    document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("depthOutput"), true);
    document.setSetting(QStringLiteral("UV0"), QStringLiteral("source"), QStringLiteral("World Planar"));
    document.setSetting(QStringLiteral("UV0"), QStringLiteral("projectionAxis"), QStringLiteral("Triplanar"));
    document.setSetting(QStringLiteral("UV0/Animation"), QStringLiteral("scrollU"), 0.125);
    document.setSetting(QStringLiteral("UV1/Oscillation"), QStringLiteral("waveform"), QStringLiteral("Breathing"));
    document.setSetting(QStringLiteral("UV1/Oscillation"), QStringLiteral("frequency"), 0.4);
    document.setSetting(QStringLiteral("UV1/Oscillation"), QStringLiteral("scaleAmplitude"), 0.08);
    document.setSetting(QStringLiteral("UV1/Composition"), QStringLiteral("constantCoverage"), 0.75);
    document.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Alpha Test"));
    document.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold"), 0.375);
    {
        Pbr::TextureSlotState subsurfaceSlot = document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"));
        subsurfaceSlot.values.insert(QStringLiteral("subsurface_custom_radius_r"), 1.25);
        document.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"), subsurfaceSlot);
    }
    document.setSetting(QStringLiteral("Shading/BottleLiquid"), QStringLiteral("enabled"), true);
    document.setSetting(QStringLiteral("Shading/BottleLiquid"), QStringLiteral("fillLevel"), 0.55);
    document.setSetting(QStringLiteral("DynamicNormals/Primary"), QStringLiteral("constantValue"), 0.625);
    check(!document.toJson().value(QStringLiteral("resources")).toObject()
        .value(QStringLiteral("Environment")).toObject().contains(QStringLiteral("fallbackCubemap")),
        QStringLiteral("editor preview cubemap is never serialized into PBRM"));

    const QString fileName = directory.filePath(QStringLiteral("roundtrip.pbrm"));
    QString error;
    check(document.save(fileName, &error), QStringLiteral("PBRM V4 saves: %1").arg(error));

    Pbr::MaterialDocument loaded;
    check(loaded.load(fileName, &error), QStringLiteral("PBRM V4 loads: %1").arg(error));
    check(loaded.shaderMode() == Pbr::ShaderMode::AllFeatures, QStringLiteral("shader mode survives save/load"));
    check(loaded.secondaryUvEnabled(), QStringLiteral("Secondary UV state survives save/load"));
    check(loaded.tertiaryUvEnabled(), QStringLiteral("Tertiary UV state survives save/load"));
    check(loaded.textureSlot(QStringLiteral("UV2"), QStringLiteral("tertiaryBaseColor")).path == tertiaryBase.path
            && loaded.setting(QStringLiteral("UV2/Composition"), QStringLiteral("edgeSoftness")).toDouble() == 0.25,
        QStringLiteral("Tertiary UV textures and composition settings survive save/load"));
    Pbr::MaterialDocument sparseTertiary;
    check(!sparseTertiary.toJson().contains(QStringLiteral("tertiaryUv"))
            && !sparseTertiary.toJson().contains(QStringLiteral("tertiaryUvEnabled")),
        QStringLiteral("tertiary members are absent from documents that never author them"));
    check(qFuzzyCompare(loaded.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySurfaceStateResponse")).values.value(QStringLiteral("porosity")).toDouble(), 0.8)
            && loaded.setting(QStringLiteral("SurfaceStates/Wetness"), QStringLiteral("wetRoughness")).toDouble() == 0.06,
        QStringLiteral("legacy response input with an assigned map and state-look settings are preserved inert"));
    const auto loadedNormal = loaded.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"));
    check(loadedNormal.enabled && !loadedNormal.expanded, QStringLiteral("texture enable/collapse state survives save/load"));
    check(loadedNormal.path == normal.path, QStringLiteral("texture path survives save/load"));
    check(qFuzzyCompare(loadedNormal.values.value(QStringLiteral("geometry_normal_strength")).toDouble(), 0.75), QStringLiteral("texture numeric values survive save/load"));
    check(loaded.textureSlot(QStringLiteral("Landscape"), QStringLiteral("baseColorArray")).path == landscapeArray.path,
        QStringLiteral("specialized non-UV resources survive save/load"));
    check(loaded.setting(QStringLiteral("Geometry/Parallax"), QStringLiteral("depth")).toDouble() == 0.0625, QStringLiteral("material settings survive save/load"));
    check(loaded.setting(QStringLiteral("Geometry/Source"), QStringLiteral("source")).toString() == QStringLiteral("Secondary Separate Height"),
        QStringLiteral("parallax height source survives save/load"));
    check(loaded.setting(QStringLiteral("Geometry/Parallax"), QStringLiteral("mode")).toString() == QStringLiteral("Self-Shadowed POM"),
        QStringLiteral("parallax algorithm survives save/load"));
    check(loaded.setting(QStringLiteral("Geometry/Parallax"), QStringLiteral("quality")).toString() == QStringLiteral("Ultra")
        && loaded.setting(QStringLiteral("Geometry/Parallax"), QStringLiteral("shadowSteps")).toInt() == 32,
        QStringLiteral("parallax quality controls survive save/load"));
    check(loaded.setting(QStringLiteral("Geometry/Parallax"), QStringLiteral("silhouetteClipping")).toBool()
        && loaded.setting(QStringLiteral("Geometry/Parallax"), QStringLiteral("depthOutput")).toBool(),
        QStringLiteral("parallax integration flags survive save/load"));
    check(loaded.setting(QStringLiteral("UV0"), QStringLiteral("projectionAxis")).toString() == QStringLiteral("Triplanar")
        && loaded.setting(QStringLiteral("UV0/Animation"), QStringLiteral("scrollU")).toDouble() == 0.125,
        QStringLiteral("planar projection and UV animation settings survive save/load"));
    check(loaded.setting(QStringLiteral("UV1/Composition"), QStringLiteral("constantCoverage")).toDouble() == 0.75,
        QStringLiteral("secondary constant coverage survives save/load"));
    check(loaded.setting(QStringLiteral("UV1/Oscillation"), QStringLiteral("waveform")).toString() == QStringLiteral("Breathing")
        && loaded.setting(QStringLiteral("UV1/Oscillation"), QStringLiteral("frequency")).toDouble() == 0.4
        && loaded.setting(QStringLiteral("UV1/Oscillation"), QStringLiteral("scaleAmplitude")).toDouble() == 0.08,
        QStringLiteral("per-layer oscillation settings survive save/load"));
    check(loaded.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode")).toString() == QStringLiteral("Alpha Test")
        && loaded.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold")).toDouble() == 0.375,
        QStringLiteral("transparency preview settings survive save/load"));
    check(loaded.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface")).values.value(QStringLiteral("subsurface_custom_radius_r")).toDouble() == 1.25
        && loaded.setting(QStringLiteral("DynamicNormals/Primary"), QStringLiteral("constantValue")).toDouble() == 0.625,
        QStringLiteral("custom profile and constant-driver values survive save/load"));
    check(loaded.setting(QStringLiteral("Shading/BottleLiquid"), QStringLiteral("enabled")).toBool()
        && loaded.setting(QStringLiteral("Shading/BottleLiquid"), QStringLiteral("fillLevel")).toDouble() == 0.55,
        QStringLiteral("bottle liquid settings survive save/load"));

    {
        // Generic surface state slots: empty documents resolve to the five
        // factory presets, legacy constants fold in, authored slots override.
        Pbr::MaterialDocument statesDocument;
        const auto presets = Pbr::resolveSurfaceStates(statesDocument);
        check(presets.size() == 5 && presets[0].name == QStringLiteral("Wetness") && presets[0].tagLiquid
            && presets[1].tagParticulate && presets[2].tagFrozen && presets[3].tagThermal && presets[4].tagViscous,
            QStringLiteral("an unauthored document resolves to the five factory preset states"));
        check(presets[1].aoBias == 0.35 && presets[0].heightBias == 0.3 && presets[0].metalSeal == 0.8
            && presets[2].emissiveDry == 0.7 && presets[1].roughnessBias == 0.25,
            QStringLiteral("map-guided accumulation biases resolve from the factory presets"));
        statesDocument.setSetting(QStringLiteral("SurfaceStates/Wetness"), QStringLiteral("wetRoughness"), 0.12);
        const auto legacy = Pbr::resolveSurfaceStates(statesDocument);
        check(legacy.size() == 5 && legacy[0].roughnessTarget == 0.12 && !legacy[0].ripples,
            QStringLiteral("legacy named-group constants fold into the resolved presets with enhancements zeroed"));
        statesDocument.setSetting(QStringLiteral("SurfaceStates/State5"), QStringLiteral("enabled"), true);
        statesDocument.setSetting(QStringLiteral("SurfaceStates/State5"), QStringLiteral("name"), QStringLiteral("Oil"));
        statesDocument.setSetting(QStringLiteral("SurfaceStates/State5"), QStringLiteral("tagLiquid"), true);
        statesDocument.setSetting(QStringLiteral("SurfaceStates/State5"), QStringLiteral("tagViscous"), true);
        statesDocument.setSetting(QStringLiteral("SurfaceStates/State5"), QStringLiteral("gainRate"), 2.5);
        statesDocument.setSetting(QStringLiteral("SurfaceStates/State5"), QStringLiteral("dryRate"), 0.1);
        statesDocument.setSetting(QStringLiteral("SurfaceStates/State1"), QStringLiteral("enabled"), false);
        const auto merged = Pbr::resolveSurfaceStates(statesDocument);
        bool oilFound = false, dustFound = false;
        double oilGainRate = 0, oilDryRate = 0;
        for (const auto& state : merged) {
            if (state.name == QStringLiteral("Oil")) { oilFound = true; oilGainRate = state.gainRate; oilDryRate = state.dryRate; }
            if (state.slot == 1) dustFound = true;
        }
        check(oilFound && !dustFound && merged.size() == 5,
            QStringLiteral("authored slots merge with the presets: custom Oil appears, disabled Dust disappears"));
        check(oilGainRate == 2.5 && oilDryRate == 0.1,
            QStringLiteral("per-state gain and dry rates resolve from authored slots"));
        const QString statesFile = directory.filePath(QStringLiteral("states.pbrm"));
        check(statesDocument.save(statesFile, &error), QStringLiteral("state-slot document saves: %1").arg(error));
        Pbr::MaterialDocument statesLoaded;
        check(statesLoaded.load(statesFile, &error)
            && statesLoaded.setting(QStringLiteral("SurfaceStates/State5"), QStringLiteral("name")).toString() == QStringLiteral("Oil"),
            QStringLiteral("generic state slot keys survive save/load"));
        // Tag physics: thermal dries liquid and melts frozen into liquid;
        // liquid washes particulate; viscous resists.
        const auto physicsStates = Pbr::surfaceStatePresets();
        QVector<float> amounts{1.0f, 1.0f, 1.0f, 1.0f, 1.0f}; // wet, dust, frost, heat, blood
        const auto effective = Pbr::surfaceStateInteractions(physicsStates, amounts);
        check(effective[0] < 1.0f && effective[2] == 0.0f && effective[3] == 1.0f,
            QStringLiteral("full heat dries wetness and eliminates frost while thermal itself persists"));
        const auto washed = Pbr::surfaceStateInteractions(physicsStates, {1.0f, 1.0f, 0.0f, 0.0f, 0.0f});
        check(washed[1] < 0.25f && washed[0] == 1.0f,
            QStringLiteral("full wetness washes most dust away"));
        const auto melted = Pbr::surfaceStateInteractions(physicsStates, {0.0f, 0.0f, 1.0f, 0.5f, 0.0f});
        check(melted[0] > 0.0f && melted[2] < 1.0f,
            QStringLiteral("heat melting frost yields liquid in the wetness slot"));
    }

    {
        // Runtime definitions asset: presets -> JSON -> parse round trip plus
        // file save/load and schema rejection.
        const auto definitionPresets = Pbr::surfaceStatePresets();
        check(definitionPresets[0].respectsShelter && definitionPresets[1].respectsShelter && definitionPresets[2].respectsShelter
            && !definitionPresets[3].respectsShelter && !definitionPresets[4].respectsShelter,
            QStringLiteral("weather-driven presets respect shelter; heat and blood do not"));
        const QJsonObject definitionsJson = Pbr::surfaceStateDefinitionsToJson(definitionPresets);
        check(definitionsJson.value(QStringLiteral("schema")).toString() == QStringLiteral("FO4.PBRM.SurfaceStateDefinitions")
            && definitionsJson.value(QStringLiteral("states")).toArray().size() == definitionPresets.size(),
            QStringLiteral("definitions JSON carries the schema id and every state"));
        check(!definitionsJson.value(QStringLiteral("states")).toArray().first().toObject().contains(QStringLiteral("maskChannel")),
            QStringLiteral("definitions never serialize the material-side mask binding"));
        QString definitionsError;
        const auto parsedDefinitions = Pbr::surfaceStateDefinitionsFromJson(definitionsJson, &definitionsError);
        check(parsedDefinitions.size() == definitionPresets.size() && parsedDefinitions[0].name == definitionPresets[0].name
            && qFuzzyCompare(parsedDefinitions[0].roughnessTarget + 1.0, definitionPresets[0].roughnessTarget + 1.0)
            && parsedDefinitions[4].tagViscous && parsedDefinitions[0].respectsShelter,
            QStringLiteral("definitions JSON round-trips the full profile: %1").arg(definitionsError));
        const QString definitionsFile = directory.filePath(QStringLiteral("SurfaceStates.json"));
        check(Pbr::saveSurfaceStateDefinitions(definitionsFile, definitionPresets, &definitionsError),
            QStringLiteral("definitions save to disk: %1").arg(definitionsError));
        QVector<Pbr::SurfaceStateSpec> reloadedDefinitions;
        check(Pbr::loadSurfaceStateDefinitions(definitionsFile, &reloadedDefinitions, &definitionsError)
            && reloadedDefinitions.size() == definitionPresets.size(),
            QStringLiteral("definitions load from disk: %1").arg(definitionsError));
        QString rejection;
        check(Pbr::surfaceStateDefinitionsFromJson(QJsonObject{{QStringLiteral("schema"), QStringLiteral("Nope")}}, &rejection).isEmpty()
            && !rejection.isEmpty(),
            QStringLiteral("unknown definitions schemas are rejected"));
    }


    {
        // Signed BC4/BC5 (SNORM) DDS decode: FO76 normal maps ship as
        // BC5_SNORM; the unsigned path would fold negative components into
        // garbage. One 4x4 block per channel, extremes pinned.
        QByteArray snorm;
        snorm.append("DDS ");
        auto appendU32 = [&snorm](quint32 value) {
            for (int i = 0; i < 4; ++i) snorm.append(char((value >> (8 * i)) & 0xFF));
        };
        appendU32(124);
        appendU32(0x1007); // caps/height/width/pixelformat flags
        appendU32(4); appendU32(4); // height, width
        while (snorm.size() < 76) snorm.append('\0');
        appendU32(32); appendU32(4); // pixel format size, FOURCC flag
        snorm.append("DX10");
        while (snorm.size() < 128) snorm.append('\0');
        appendU32(84); // DXGI_FORMAT_BC5_SNORM
        appendU32(3); appendU32(0); appendU32(1); appendU32(0); // dimension/misc/arraySize/misc2
        // Red block: e0=+127, e1=-127 (e0>e1 ramp), all indices 0 -> +1.0.
        snorm.append(char(127)); snorm.append(char(-127));
        for (int i = 0; i < 6; ++i) snorm.append('\0');
        // Green block: e0=-127, e1=+127 (e0<=e1 specials), all indices 7 -> +1.0.
        snorm.append(char(-127)); snorm.append(char(127));
        for (int i = 0; i < 6; ++i) snorm.append(char(0xFF));
        QTemporaryDir snormDir;
        QDir(snormDir.path()).mkpath(QStringLiteral("textures"));
        QFile snormFile(QDir(snormDir.path()).filePath(QStringLiteral("textures/signed_n.dds")));
        snormFile.open(QIODevice::WriteOnly);
        snormFile.write(snorm);
        snormFile.close();
        QString snormError;
        const QImage signedImage = TextureImage::load(QStringLiteral("signed_n.dds"), snormDir.path() + QStringLiteral("/textures"), &snormError);
        check(!signedImage.isNull(), QStringLiteral("BC5_SNORM DDS decodes: %1").arg(snormError));
        if (!signedImage.isNull()) {
            const QColor texel = signedImage.pixelColor(0, 0);
            check(texel.red() == 255 && texel.green() == 255,
                QStringLiteral("SNORM +1.0 endpoints decode to full channels (%1 %2)").arg(texel.red()).arg(texel.green()));
        }
    }



    {
        // Shared legacy-data helpers: the groups-only strip (the validation
        // quick-fix scope) preserves response slots and retired keys; the
        // full strip removes everything.
        Pbr::MaterialDocument legacyDoc;
        legacyDoc.setSetting(QStringLiteral("SurfaceStates/State0"), QStringLiteral("name"), QStringLiteral("Wetness"));
        Pbr::TextureSlotState responseSlot;
        responseSlot.enabled = true;
        responseSlot.path = QStringLiteral("foo_response.dds");
        legacyDoc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySurfaceStateResponse"), responseSlot);
        Pbr::TextureSlotState legacyNormal;
        legacyNormal.enabled = true;
        legacyNormal.values.insert(QStringLiteral("layerMaskInAlpha"), true);
        legacyDoc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"), legacyNormal);
        check(Pbr::hasLegacySurfaceStateGroups(legacyDoc), QStringLiteral("legacy group detection sees authored slots"));
        Pbr::MaterialDocument groupsOnly = legacyDoc;
        check(Pbr::stripLegacySurfaceStateGroups(groupsOnly) == 1
            && !Pbr::hasLegacySurfaceStateGroups(groupsOnly)
            && groupsOnly.textureSet(QStringLiteral("UV0")).contains(QStringLiteral("primarySurfaceStateResponse"))
            && groupsOnly.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal")).values.contains(QStringLiteral("layerMaskInAlpha")),
            QStringLiteral("groups-only strip keeps the response slot and retired keys"));
        Pbr::MaterialDocument fullStrip = legacyDoc;
        check(Pbr::stripLegacySurfaceData(fullStrip) == 3
            && !fullStrip.textureSet(QStringLiteral("UV0")).contains(QStringLiteral("primarySurfaceStateResponse"))
            && !fullStrip.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal")).values.contains(QStringLiteral("layerMaskInAlpha")),
            QStringLiteral("full strip removes groups, response slots, and retired keys"));
        const QString extractTarget = directory.filePath(QStringLiteral("helper-extract.json"));
        QString helperError;
        check(Pbr::extractLegacyStates(legacyDoc, extractTarget, &helperError) && QFileInfo::exists(extractTarget),
            QStringLiteral("extract helper writes the definitions sidecar: %1").arg(helperError));
    }

    {
        // Packer mip discipline: plain mean-preserving averages for packed
        // data channels, and Toksvig variance folding into the roughness mips.
        QImage packed(8, 8, QImage::Format_RGBA8888);
        QImage toksvigNormals(8, 8, QImage::Format_RGBA8888);
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) {
                // R roughness 0.2 everywhere; A splits 64/192 so the mip mean
                // must stay 128 (the curvature mean-preservation rule).
                packed.setPixelColor(x, y, QColor(51, 128, 255, x < 4 ? 64 : 192));
                // Left half flat; right half alternates +X/-X normals so the
                // averaged vector collapses and Toksvig must raise roughness.
                const bool tilt = x >= 4 && ((x + y) & 1);
                toksvigNormals.setPixelColor(x, y, tilt ? QColor(255, 128, 128) : (x >= 4 ? QColor(0, 128, 128) : QColor(128, 128, 255)));
            }
        const QString ddsFile = directory.filePath(QStringLiteral("toksvig.dds"));
        QString ddsError;
        check(TextureWriter::saveDds(packed, ddsFile, TextureWriter::DdsFormat::Rgba8, true, &ddsError, toksvigNormals),
            QStringLiteral("uncompressed DDS with Toksvig mips saves: %1").arg(ddsError));
        QFile ddsIn(ddsFile);
        check(ddsIn.open(QIODevice::ReadOnly), QStringLiteral("packed DDS reopens"));
        const QByteArray dds = ddsIn.readAll();
        // Legacy 128-byte header, then mip0 (8x8x4); mip1 (4x4x4) follows.
        const int mip1 = 128 + 8 * 8 * 4;
        check(dds.size() >= mip1 + 4 * 4 * 4, QStringLiteral("DDS carries the generated mip chain"));
        double alphaSum = 0, flatRough = 0, noisyRough = 0;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                const uchar* texel = reinterpret_cast<const uchar*>(dds.constData()) + mip1 + (y * 4 + x) * 4;
                alphaSum += texel[3];
                if (x < 2) flatRough += texel[0]; else noisyRough += texel[0];
            }
        check(std::abs(alphaSum / 16.0 - 128.0) <= 2.0,
            QStringLiteral("packed alpha (curvature) mips stay mean-preserving"));
        check(flatRough / 8.0 <= 52.0 && noisyRough / 8.0 >= 90.0,
            QStringLiteral("Toksvig raises roughness only where normal variance was averaged away"));
    }

    {
        // Normal mips average decoded vectors rather than encoded bytes. Two
        // +X and two +Y normals have a normalized mean of (.707, .707, 0),
        // which encodes near (218, 218), not the byte average (192, 192).
        QImage normals(2, 2, QImage::Format_RGBA8888);
        normals.setPixelColor(0, 0, QColor(255, 128, 0, 64));
        normals.setPixelColor(1, 0, QColor(128, 255, 255, 192));
        normals.setPixelColor(0, 1, QColor(255, 128, 0, 64));
        normals.setPixelColor(1, 1, QColor(128, 255, 255, 192));
        const QString normalDdsFile = directory.filePath(QStringLiteral("vector-filtered-normal.dds"));
        QString normalDdsError;
        check(TextureWriter::saveDds(normals, normalDdsFile, TextureWriter::DdsFormat::Rgba8,
            true, &normalDdsError, QImage(), true),
            QStringLiteral("vector-filtered normal DDS saves: %1").arg(normalDdsError));
        QFile normalDdsIn(normalDdsFile);
        check(normalDdsIn.open(QIODevice::ReadOnly), QStringLiteral("vector-filtered normal DDS reopens"));
        const QByteArray normalDds = normalDdsIn.readAll();
        const int normalMip1 = 128 + 2 * 2 * 4;
        const uchar* baseTexel = reinterpret_cast<const uchar*>(normalDds.constData()) + 128;
        const uchar* filteredTexel = reinterpret_cast<const uchar*>(normalDds.constData()) + normalMip1;
        check(normalDds.size() >= normalMip1 + 4 && baseTexel[0] == 255 && baseTexel[1] == 128,
            QStringLiteral("vector filtering leaves normal mip 0 unchanged"));
        check(filteredTexel[0] >= 216 && filteredTexel[0] <= 220
            && filteredTexel[1] >= 216 && filteredTexel[1] <= 220,
            QStringLiteral("normal mip direction is vector-averaged and renormalized"));
        check(std::abs(int(filteredTexel[2]) - 128) <= 1 && std::abs(int(filteredTexel[3]) - 128) <= 1,
            QStringLiteral("normal mip auxiliary channels remain mean-preserving"));
    }

    const QStringList goldenNames = {
        QStringLiteral("minimal-standard-surface.json"),
        QStringLiteral("secondary-uv.json"),
        QStringLiteral("landscape.json"),
        QStringLiteral("effect-particle.json"),
        QStringLiteral("advanced-authored.json"),
        QStringLiteral("tertiary-uv.json")
    };
    for (const QString& goldenName : goldenNames) {
        const QJsonObject expected = readFixture(goldenName);
        check(!expected.isEmpty(), QStringLiteral("golden fixture is available: %1").arg(goldenName));
        const QString fixtureFile = directory.filePath(goldenName + QStringLiteral(".pbrm"));
        QFile rawFixture(fixtureFile);
        const QByteArray expectedEnvelope = envelopeFor(expected);
        check(rawFixture.open(QIODevice::WriteOnly) && rawFixture.write(expectedEnvelope) == expectedEnvelope.size(),
            QStringLiteral("golden PBRM envelope can be created: %1").arg(goldenName));
        rawFixture.close();

        Pbr::MaterialDocument golden;
        check(golden.load(fixtureFile, &error), QStringLiteral("golden PBRM parses: %1 (%2)").arg(goldenName, error));
        check(golden.toJson() == expected, QStringLiteral("golden PBRM maps to the exact typed JSON contract: %1").arg(goldenName));

        const QString savedFixture = directory.filePath(QStringLiteral("saved-") + goldenName + QStringLiteral(".pbrm"));
        check(golden.save(savedFixture, &error), QStringLiteral("golden PBRM saves after parsing: %1 (%2)").arg(goldenName, error));
        QFile saved(savedFixture);
        check(saved.open(QIODevice::ReadOnly), QStringLiteral("saved golden envelope can be read: %1").arg(goldenName));
        const QByteArray savedPayload = payloadFromEnvelope(saved.readAll());
        // The payload is Indented for human readability (formatting is free —
        // both the editor and the FO4CS runtime parser skip whitespace), so
        // exactness is judged on the parsed document, not the bytes.
        const QJsonObject savedObject = QJsonDocument::fromJson(savedPayload).object();
        check(savedObject == expected,
            QStringLiteral("golden PBRM round-trip payload is exact: %1").arg(goldenName));
        check(savedObject.value(QStringLiteral("requirements")).toObject()
                  .value(QStringLiteral("standard.openPbrNames")).toInt() == 1,
            QStringLiteral("v7 names: saved file carries standard.openPbrNames 1: %1").arg(goldenName));
    }
    {
        // v7 key names: (a) new-name file loads and round-trips byte-equal, (b) the same file
        // without standard.openPbrNames is rejected, (c) an old-name key in a v7 file is ignored.
        const auto subsurfaceDoc = [](const QJsonObject& values, bool withReq = true) {
            QJsonObject root{
                {QStringLiteral("schema"), QStringLiteral("FO4.PBRM.Material")},
                {QStringLiteral("schemaVersion"), 6},
                {QStringLiteral("shader"), QStringLiteral("Standard")},
                {QStringLiteral("secondaryUvEnabled"), false},
                {QStringLiteral("primaryUv"), QJsonObject{{QStringLiteral("primarySubsurface"), QJsonObject{
                    {QStringLiteral("enabled"), true}, {QStringLiteral("expanded"), true},
                    {QStringLiteral("path"), QString()}, {QStringLiteral("values"), values}}}}},
                {QStringLiteral("secondaryUv"), QJsonObject()},
                {QStringLiteral("resources"), QJsonObject()},
                {QStringLiteral("settings"), QJsonObject()}};
            if (withReq)
                root.insert(QStringLiteral("requirements"), QJsonObject{{QStringLiteral("standard.openPbrNames"), 1}, {QStringLiteral("standard.subsurface"), 2}});
            return root;
        };
        const QJsonObject v7Doc = subsurfaceDoc(QJsonObject{{QStringLiteral("subsurface_weight"), 0.5},
            {QStringLiteral("subsurface_color"), QStringLiteral("#80FF40")}});
        Pbr::MaterialDocument nativeDoc;
        check(nativeDoc.fromJson(v7Doc, &error),
            QStringLiteral("v7 names: new-name subsurface loads: %1").arg(error));
        check(QJsonDocument(nativeDoc.toJson()).toJson(QJsonDocument::Compact)
                == QJsonDocument(v7Doc).toJson(QJsonDocument::Compact),
            QStringLiteral("v7 names: new-name file round-trips byte-equal"));

        const QJsonObject missingReqDoc = subsurfaceDoc(QJsonObject{{QStringLiteral("subsurface_weight"), 0.5},
            {QStringLiteral("subsurface_color"), QStringLiteral("#80FF40")}}, false);
        Pbr::MaterialDocument noReqDoc;
        QString noReqError;
        check(!noReqDoc.fromJson(missingReqDoc, &noReqError)
                && noReqError == QStringLiteral("Saved before PBRM v7 (old key names); not supported."),
            QStringLiteral("v7 names: file with slots lacking standard.openPbrNames fails with expected error (got '%1')").arg(noReqError));

        Pbr::MaterialDocument oldKeyInV7;
        check(oldKeyInV7.fromJson(subsurfaceDoc(QJsonObject{{QStringLiteral("weight"), 0.2},
                  {QStringLiteral("mode"), QStringLiteral("Thin Transmission")},
                  {QStringLiteral("subsurface_weight"), 0.7}}), &error),
            QStringLiteral("v7 names: a v7 file carrying an old-name key loads: %1").arg(error));
        const QJsonObject oldKeyValues = oldKeyInV7.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface")).values;
        check(oldKeyValues.value(QStringLiteral("subsurface_weight")).toDouble() == 0.7 && !oldKeyInV7.thinWalled(),
            QStringLiteral("v7 names: an old-name key in a v7 file is ignored"));

        // porosity keeps its name (identity row): it must survive load and save untouched.
        QJsonObject porous = subsurfaceDoc(QJsonObject{{QStringLiteral("subsurface_weight"), 0.5}});
        QJsonObject porousUv = porous.value(QStringLiteral("primaryUv")).toObject();
        porousUv.insert(QStringLiteral("primaryRmaos"), QJsonObject{{QStringLiteral("enabled"), true},
            {QStringLiteral("expanded"), true}, {QStringLiteral("path"), QString()},
            {QStringLiteral("values"), QJsonObject{{QStringLiteral("porosity"), 0.3}, {QStringLiteral("porosity_override"), true}}}});
        porous.insert(QStringLiteral("primaryUv"), porousUv);
        Pbr::MaterialDocument porousDoc;
        const QJsonObject porousSaved = porousDoc.fromJson(porous, &error)
            ? porousDoc.toJson().value(QStringLiteral("primaryUv")).toObject().value(QStringLiteral("primaryRmaos"))
                  .toObject().value(QStringLiteral("values")).toObject()
            : QJsonObject();
        check(porousSaved.value(QStringLiteral("porosity")).toDouble() == 0.3
                && porousSaved.value(QStringLiteral("porosity_override")).toBool(),
            QStringLiteral("v7 names: porosity survives a save and porosity_override is preserved"));
    }

    QJsonObject copiedUv = loaded.textureSet(QStringLiteral("UV0"));
    loaded.setTextureSet(QStringLiteral("UV1"), copiedUv);
    check(loaded.textureSlot(QStringLiteral("UV1"), QStringLiteral("primaryNormal")).path == normal.path,
        QStringLiteral("complete UV texture sets can be copied"));
    loaded.clearTextureSet(QStringLiteral("UV1"));
    check(loaded.textureSet(QStringLiteral("UV1")).isEmpty(), QStringLiteral("complete UV texture sets can be reset"));
    loaded.removeTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"));
    check(loaded.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal")).path.isNull(),
        QStringLiteral("texture input reset removes its authored override"));
    loaded.setSettingGroup(QStringLiteral("Test/Group"), QJsonObject{{QStringLiteral("value"), 7}});
    check(loaded.settingGroup(QStringLiteral("Test/Group")).value(QStringLiteral("value")).toInt() == 7,
        QStringLiteral("whole setting groups can be assigned"));
    loaded.clearSettingGroup(QStringLiteral("Test/Group"));
    check(loaded.settingGroup(QStringLiteral("Test/Group")).isEmpty(), QStringLiteral("setting groups reset to implicit defaults"));

    {
        const QString swapBase = directory.filePath(QStringLiteral("swap_base.png"));
        const QString swapSource = directory.filePath(QStringLiteral("swap_source.png"));
        QImage baseImage(8, 8, QImage::Format_RGBA8888);
        baseImage.fill(QColor(200, 40, 90, 255));
        QImage sourceImage(8, 8, QImage::Format_RGBA8888);
        sourceImage.fill(QColor(30, 210, 120, 255));
        check(baseImage.save(swapBase) && sourceImage.save(swapSource),
            QStringLiteral("channel-swap fixture textures can be created"));

        Pbr::TextureSlotState swapState;
        swapState.enabled = true;
        swapState.path = swapBase;
        swapState.values.insert(QStringLiteral("swapG"), QJsonObject{
            {QStringLiteral("path"), swapSource}, {QStringLiteral("channel"), QStringLiteral("R")},
            {QStringLiteral("invert"), true}});
        check(TextureCache::hasChannelSwaps(swapState.values), QStringLiteral("channel swaps are detected in slot values"));
        const QImage packed = TextureCache::packedImage(swapState, QString());
        const QColor packedColor = packed.isNull() ? QColor() : packed.pixelColor(4, 4);
        check(packedColor == QColor(200, 225, 90, 255),
            QStringLiteral("packed image keeps main channels and swaps the redirected one inverted (got %1,%2,%3)")
                .arg(packedColor.red()).arg(packedColor.green()).arg(packedColor.blue()));

        QString writeError;
        const QString bakedBc7 = directory.filePath(QStringLiteral("swap_baked_bc7.dds"));
        check(TextureWriter::saveDds(packed, bakedBc7, TextureWriter::DdsFormat::Bc7, true, &writeError),
            QStringLiteral("packed image bakes to a BC7 DDS with mips (%1)").arg(writeError));
        QString reloadError;
        const QImage bc7Reloaded = TextureImage::load(bakedBc7, QString(), &reloadError);
        const QColor bc7Color = bc7Reloaded.isNull() ? QColor() : bc7Reloaded.pixelColor(4, 4);
        check(!bc7Reloaded.isNull() && bc7Reloaded.size() == packed.size()
                && qAbs(bc7Color.red() - 200) <= 8 && qAbs(bc7Color.green() - 225) <= 8 && qAbs(bc7Color.blue() - 90) <= 8,
            QStringLiteral("baked BC7 decodes back within compression tolerance (%1)").arg(reloadError));

        const QString bakedRaw = directory.filePath(QStringLiteral("swap_baked_raw.dds"));
        check(TextureWriter::saveDds(packed, bakedRaw, TextureWriter::DdsFormat::Rgba8, false, &writeError),
            QStringLiteral("packed image bakes to an uncompressed DDS (%1)").arg(writeError));
        const QImage rawReloaded = TextureImage::load(bakedRaw, QString(), &reloadError);
        check(!rawReloaded.isNull() && rawReloaded.pixelColor(4, 4) == packedColor,
            QStringLiteral("uncompressed DDS bake is bit-exact (%1)").arg(reloadError));

        const QString bakedBc5 = directory.filePath(QStringLiteral("swap_baked_bc5.dds"));
        check(TextureWriter::saveDds(packed, bakedBc5, TextureWriter::DdsFormat::Bc5, true, &writeError),
            QStringLiteral("packed image bakes to a BC5 DDS (%1)").arg(writeError));
        const QImage bc5Reloaded = TextureImage::load(bakedBc5, QString(), &reloadError);
        const QColor bc5Color = bc5Reloaded.isNull() ? QColor() : bc5Reloaded.pixelColor(4, 4);
        check(!bc5Reloaded.isNull() && qAbs(bc5Color.red() - 200) <= 4 && qAbs(bc5Color.green() - 225) <= 4,
            QStringLiteral("baked BC5 keeps its two channels within tolerance (%1)").arg(reloadError));
    }

    QFile corrupt(directory.filePath(QStringLiteral("corrupt.pbrm")));
    check(corrupt.open(QIODevice::WriteOnly), QStringLiteral("corrupt fixture can be created"));
    corrupt.write("NOPE\x04\0\0\0\0\0\0\0", 12);
    corrupt.close();
    Pbr::MaterialDocument rejected;
    check(!rejected.load(corrupt.fileName(), &error), QStringLiteral("invalid signature is rejected"));

    QJsonObject invalidJson = document.toJson();
    invalidJson.insert(QStringLiteral("schemaVersion"), 3);
    check(!rejected.fromJson(invalidJson, &error), QStringLiteral("mismatched JSON schema version is rejected"));
    invalidJson = document.toJson();
    invalidJson.insert(QStringLiteral("shader"), QStringLiteral("Unknown Surface"));
    check(!rejected.fromJson(invalidJson, &error), QStringLiteral("unknown shader family is rejected"));
    invalidJson = document.toJson();
    invalidJson.insert(QStringLiteral("primaryUv"), QJsonArray());
    check(!rejected.fromJson(invalidJson, &error), QStringLiteral("non-object material collections are rejected"));

	QJsonObject additiveJson = document.toJson();
	const QJsonObject requirements{{QStringLiteral("standard.clearcoat"), 1}, {QStringLiteral("standard.openPbrNames"), 1}};
	const QJsonObject futureMetadata{{QStringLiteral("tool"), QStringLiteral("Future Editor")},
	    {QStringLiteral("revision"), 7}};
	additiveJson.insert(QStringLiteral("requirements"), requirements);
	additiveJson.insert(QStringLiteral("futureMetadata"), futureMetadata);
	Pbr::MaterialDocument additiveDocument;
	check(additiveDocument.fromJson(additiveJson, &error),
	    QStringLiteral("known shaders accept additive v4 root fields"));
	const QJsonObject additiveRoundTrip = additiveDocument.toJson();
	check(additiveRoundTrip.value(QStringLiteral("requirements")).toObject() == requirements,
	    QStringLiteral("runtime capability requirements survive editor round-trip"));
	check(additiveRoundTrip.value(QStringLiteral("futureMetadata")).toObject() == futureMetadata,
	    QStringLiteral("unknown additive root metadata survives editor round-trip"));
	QJsonObject invalidRequirements = document.toJson();
	invalidRequirements.insert(QStringLiteral("requirements"),
	    QJsonObject{{QStringLiteral("standard.clearcoat"), 0.5}});
	check(!rejected.fromJson(invalidRequirements, &error),
	    QStringLiteral("non-integer capability requirements are rejected"));

    {
        // Unified OpenPBR subsurface layout (always writes standard.subsurface = 2 when enabled).
        Pbr::MaterialDocument doc;
        doc.setShaderMode(Pbr::ShaderMode::StandardSurface);
        Pbr::TextureSlotState sss;
        sss.enabled = true;
        sss.values = QJsonObject{{QStringLiteral("subsurface_color"), QStringLiteral("#F2A38F")},
            {QStringLiteral("subsurface_weight"), 0.8}, {QStringLiteral("subsurface_thickness_scale"), 1.0},
            {QStringLiteral("subsurface_profile"), QStringLiteral("Skin")}};
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"), sss);
        Pbr::TextureSlotState params;
        params.enabled = true;
        params.values = QJsonObject{{QStringLiteral("subsurface_thickness"), 0.6}};
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurfaceParams"), params);
        const QJsonObject saved = doc.toJson();
        check(saved.value(QStringLiteral("requirements")).toObject().value(QStringLiteral("standard.subsurface")).toInt() == 2,
            QStringLiteral("enabled subsurface writes requirements standard.subsurface 2"));
        const QJsonObject savedSss = saved.value(QStringLiteral("primaryUv")).toObject().value(QStringLiteral("primarySubsurface")).toObject();
        check(!QJsonDocument(savedSss).toJson().contains("layout"), QStringLiteral("no legacy layout key is saved"));
        Pbr::MaterialDocument reloaded;
        check(reloaded.fromJson(saved, &error) && reloaded.toJson() == saved,
            QStringLiteral("OpenPBR subsurface round-trips cleanly"));

        // Legacy file with subsurface_thickness on primarySubsurface migrates onto primarySubsurfaceParams on load.
        QJsonObject legacy = saved;
        QJsonObject legacyUv0 = legacy.value(QStringLiteral("primaryUv")).toObject();
        legacyUv0.remove(QStringLiteral("primarySubsurfaceParams"));
        QJsonObject legacySss = legacyUv0.value(QStringLiteral("primarySubsurface")).toObject();
        QJsonObject legacyVals = legacySss.value(QStringLiteral("values")).toObject();
        legacyVals.insert(QStringLiteral("subsurface_thickness"), 0.45);
        legacySss.insert(QStringLiteral("values"), legacyVals);
        legacyUv0.insert(QStringLiteral("primarySubsurface"), legacySss);
        legacy.insert(QStringLiteral("primaryUv"), legacyUv0);
        Pbr::MaterialDocument migrated;
        check(migrated.fromJson(legacy, &error), QStringLiteral("legacy subsurface file loads"));
        check(!migrated.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface")).values.contains(QStringLiteral("subsurface_thickness")),
            QStringLiteral("legacy subsurface_thickness is removed from primarySubsurface"));
        const Pbr::TextureSlotState migratedParams = migrated.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurfaceParams"));
        check(migratedParams.enabled && std::abs(migratedParams.values.value(QStringLiteral("subsurface_thickness")).toDouble() - 0.45) < 1e-9,
            QStringLiteral("legacy subsurface_thickness moves to primarySubsurfaceParams"));

        // Disabling primarySubsurface drops standard.subsurface while keeping other requirements.
        QJsonObject mixed = saved;
        QJsonObject mixedRequirements = mixed.value(QStringLiteral("requirements")).toObject();
        mixedRequirements.insert(QStringLiteral("standard.clearcoat"), 1);
        mixed.insert(QStringLiteral("requirements"), mixedRequirements);
        Pbr::MaterialDocument disabledDoc;
        check(disabledDoc.fromJson(mixed, &error), QStringLiteral("mixed requirements load"));
        Pbr::TextureSlotState offSss = disabledDoc.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"));
        offSss.enabled = false;
        disabledDoc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"), offSss);
        check(disabledDoc.toJson().value(QStringLiteral("requirements")).toObject()
                == QJsonObject{{QStringLiteral("standard.clearcoat"), 1}, {QStringLiteral("standard.openPbrNames"), 1}},
            QStringLiteral("disabled subsurface removes only standard.subsurface requirement"));
    }

    {
        // OpenPBR root thinWalled + One Surface migration.
        const auto srgbToLin = [](double c) {
            return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
        };
        const auto linToSrgbByte = [](double l) {
            const double c = std::clamp(l, 0.0, 1.0);
            const double e = c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
            return int(std::lround(e * 255.0));
        };
        const auto makeDocJson = [](const QString& shader, const QJsonObject& sssValues, const QJsonObject& settings = {},
                                    const QJsonObject& extraPrimary = {}, const QJsonObject& requirements = {}) {
            QJsonObject uv0{{QStringLiteral("primarySubsurface"), QJsonObject{
                {QStringLiteral("enabled"), true}, {QStringLiteral("expanded"), true},
                {QStringLiteral("path"), QString()}, {QStringLiteral("values"), sssValues}}}};
            for (auto it = extraPrimary.begin(); it != extraPrimary.end(); ++it) uv0.insert(it.key(), it.value());
            QJsonObject reqs = requirements;
            reqs.insert(QStringLiteral("standard.openPbrNames"), 1);
            reqs.insert(QStringLiteral("standard.subsurface"), 2);
            QJsonObject root{
                {QStringLiteral("schema"), QStringLiteral("FO4.PBRM.Material")},
                {QStringLiteral("schemaVersion"), 6},
                {QStringLiteral("shader"), shader},
                {QStringLiteral("secondaryUvEnabled"), false},
                {QStringLiteral("requirements"), reqs},
                {QStringLiteral("primaryUv"), uv0},
                {QStringLiteral("secondaryUv"), QJsonObject()},
                {QStringLiteral("resources"), QJsonObject()},
                {QStringLiteral("settings"), settings}};
            return root;
        };

        // 1. Root geometry_thin_walled sparse write, requirement synthesis, and validation.
        Pbr::MaterialDocument sparseThin;
        check(!sparseThin.thinWalled() && !sparseThin.toJson().contains(QStringLiteral("geometry_thin_walled"))
                && !sparseThin.toJson().value(QStringLiteral("requirements")).toObject().contains(QStringLiteral("standard.thinWalled")),
            QStringLiteral("geometry_thin_walled defaults false and is omitted sparsely"));
        sparseThin.setThinWalled(true);
        const QJsonObject thinJson = sparseThin.toJson();
        check(thinJson.value(QStringLiteral("geometry_thin_walled")).toBool(false)
                && thinJson.value(QStringLiteral("requirements")).toObject().value(QStringLiteral("standard.thinWalled")).toInt() == 1,
            QStringLiteral("thinWalled true writes root geometry_thin_walled and requirements standard.thinWalled 1"));
        QJsonObject thinWithOtherReq = thinJson;
        QJsonObject reqs = thinWithOtherReq.value(QStringLiteral("requirements")).toObject();
        reqs.insert(QStringLiteral("standard.clearcoat"), 1);
        thinWithOtherReq.insert(QStringLiteral("requirements"), reqs);
        Pbr::MaterialDocument thinOff;
        check(thinOff.fromJson(thinWithOtherReq, &error) && thinOff.thinWalled(),
            QStringLiteral("root geometry_thin_walled reloads with other requirements"));
        thinOff.setThinWalled(false);
        const QJsonObject thinOffJson = thinOff.toJson();
        check(!thinOffJson.contains(QStringLiteral("geometry_thin_walled"))
                && thinOffJson.value(QStringLiteral("requirements")).toObject()
                    == QJsonObject{{QStringLiteral("standard.clearcoat"), 1}, {QStringLiteral("standard.openPbrNames"), 1}},
            QStringLiteral("thinWalled false removes root geometry_thin_walled and only standard.thinWalled requirement"));
        QJsonObject badThin = thinJson;
        badThin.insert(QStringLiteral("geometry_thin_walled"), QStringLiteral("yes"));
        check(!rejected.fromJson(badThin, &error), QStringLiteral("non-boolean root geometry_thin_walled is rejected"));

        // 2. Bulk files (Diffusion Profile and Combined) round-trip byte-identical.
        const QJsonObject diffusionJson = makeDocJson(QStringLiteral("Standard"), QJsonObject{
            {QStringLiteral("subsurface_mode"), QStringLiteral("Diffusion Profile")},
            {QStringLiteral("subsurface_profile"), QStringLiteral("Skin")},
            {QStringLiteral("subsurface_weight"), 0.75},
            {QStringLiteral("transmission_weight"), 0.0}});
        Pbr::MaterialDocument diffusionDoc;
        check(diffusionDoc.fromJson(diffusionJson, &error) && !diffusionDoc.thinWalled()
                && QJsonDocument(diffusionDoc.toJson()).toJson(QJsonDocument::Compact)
                    == QJsonDocument(diffusionJson).toJson(QJsonDocument::Compact),
            QStringLiteral("Diffusion Profile file round-trips byte-identical"));

        const QJsonObject combinedJson = makeDocJson(QStringLiteral("Standard"), QJsonObject{
            {QStringLiteral("subsurface_mode"), QStringLiteral("Combined")},
            {QStringLiteral("subsurface_profile"), QStringLiteral("Wax")},
            {QStringLiteral("subsurface_weight"), 0.6},
            {QStringLiteral("transmission_weight"), 0.8},
            {QStringLiteral("transmission_color"), QStringLiteral("#FFE0C0")}});
        Pbr::MaterialDocument combinedDoc;
        check(combinedDoc.fromJson(combinedJson, &error) && !combinedDoc.thinWalled()
                && QJsonDocument(combinedDoc.toJson()).toJson(QJsonDocument::Compact)
                    == QJsonDocument(combinedJson).toJson(QJsonDocument::Compact),
            QStringLiteral("Combined file round-trips byte-identical"));

        // 3. Retired "Vegetation" shader is no longer recognized (rejected like any unknown shader name).
        {
            const QJsonObject vegJson = makeDocJson(QStringLiteral("Vegetation"), QJsonObject{
                {QStringLiteral("transmission_weight"), 0.6},
                {QStringLiteral("subsurface_thickness_scale"), 0.5}});
            Pbr::MaterialDocument vegDoc;
            QString vegError;
            check(!vegDoc.fromJson(vegJson, &vegError)
                    && vegError == QStringLiteral("The PBRM shader family is not recognized.")
                    && !vegDoc.thinWalled(),
                QStringLiteral("retired Vegetation shader is rejected as unknown instead of loading as Standard thin-walled"));
        }

        // 4. Legacy Thin Transmission: transmission_color linear fold + over-unity clamp + v2 params thickness.
        const QJsonObject thinTintJson = makeDocJson(QStringLiteral("Standard"), QJsonObject{
            {QStringLiteral("subsurface_mode"), QStringLiteral("Thin Transmission")},
            {QStringLiteral("transmission_weight"), 2.5},
            {QStringLiteral("subsurface_thickness_scale"), 0.5},
            {QStringLiteral("subsurface_color"), QStringLiteral("#CC8040")},
            {QStringLiteral("transmission_color"), QStringLiteral("#80FF80")}},
            {},
            QJsonObject{{QStringLiteral("primarySubsurfaceParams"), QJsonObject{
                {QStringLiteral("enabled"), true}, {QStringLiteral("expanded"), true},
                {QStringLiteral("path"), QString()},
                {QStringLiteral("values"), QJsonObject{{QStringLiteral("subsurface_thickness"), 0.4}}}}}},
            QJsonObject{{QStringLiteral("standard.subsurface"), 2}});
        Pbr::MaterialDocument thinTintDoc;
        check(thinTintDoc.fromJson(thinTintJson, &error), QStringLiteral("legacy v2 Thin Transmission loads: %1").arg(error));
        const QJsonObject thinTintSaved = thinTintDoc.toJson();
        const QJsonObject thinTintSss = thinTintSaved.value(QStringLiteral("primaryUv")).toObject()
            .value(QStringLiteral("primarySubsurface")).toObject().value(QStringLiteral("values")).toObject();
        // 2.5 * 0.5 * 0.4 = 0.5
        check(thinTintDoc.thinWalled()
                && std::abs(thinTintSss.value(QStringLiteral("subsurface_weight")).toDouble() - 0.5) < 1e-9
                && thinTintSss.value(QStringLiteral("subsurface_color_override")).toBool(false)
                && !thinTintSss.contains(QStringLiteral("subsurface_mode")) && !thinTintSss.contains(QStringLiteral("transmission_weight"))
                && !thinTintSss.contains(QStringLiteral("transmission_color")),
            QStringLiteral("legacy v2 Thin Transmission reads params thickness, computes weight, sets subsurface_color_override, drops old keys"));
        const QString foldedHex = thinTintSss.value(QStringLiteral("subsurface_color")).toString();
        const int expectedRgb[3] = {
            linToSrgbByte(srgbToLin(0xCC / 255.0) * srgbToLin(0x80 / 255.0)),
            linToSrgbByte(srgbToLin(0x80 / 255.0) * srgbToLin(0xFF / 255.0)),
            linToSrgbByte(srgbToLin(0x40 / 255.0) * srgbToLin(0x80 / 255.0))
        };
        bool foldOk = foldedHex.size() == 7;
        for (int i = 0; foldOk && i < 3; ++i)
            foldOk = std::abs(foldedHex.mid(1 + 2 * i, 2).toInt(nullptr, 16) - expectedRgb[i]) <= 1;
        check(foldOk, QStringLiteral("transmission_color folds into subsurface_color in linear space (got %1)").arg(foldedHex));
        Pbr::MaterialDocument thinTintAgain;
        check(thinTintAgain.fromJson(thinTintSaved, &error)
                && QJsonDocument(thinTintAgain.toJson()).toJson(QJsonDocument::Compact)
                    == QJsonDocument(thinTintSaved).toJson(QJsonDocument::Compact),
            QStringLiteral("Thin Transmission migration is idempotent"));

        // 6. Leaves template: green #A9C779 (no Skin profile bake), weight 0.45, geometry_thin_walled true, Alpha Test.
        {
            MainWindow leavesWindow;
            QAction* leavesTemplate = nullptr;
            for (QAction* action : leavesWindow.findChildren<QAction*>())
                if (action->text() == QStringLiteral("Vegetation")) { leavesTemplate = action; break; }
            check(leavesTemplate != nullptr, QStringLiteral("Vegetation (leaves) template action is registered"));
            if (leavesTemplate) leavesTemplate->trigger();
            const Pbr::MaterialDocument& leavesDoc = leavesWindow.document();
            const Pbr::TextureSlotState leavesSss = leavesDoc.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"));
            const QJsonObject leavesSaved = leavesDoc.toJson();
            check(leavesDoc.shaderMode() == Pbr::ShaderMode::StandardSurface
                    && leavesDoc.thinWalled()
                    && leavesDoc.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode")).toString() == QLatin1String("Alpha Test")
                    && leavesSss.enabled
                    && leavesSss.values.value(QStringLiteral("subsurface_color")).toString() == QLatin1String("#A9C779")
                    && std::abs(leavesSss.values.value(QStringLiteral("subsurface_weight")).toDouble() - 0.45) < 1e-9
                    && leavesSaved.value(QStringLiteral("geometry_thin_walled")).toBool(false)
                    && leavesSaved.value(QStringLiteral("requirements")).toObject().value(QStringLiteral("standard.thinWalled")).toInt() == 1,
                QStringLiteral("Leaves template stays green #A9C779 (no Skin bake), weight 0.45, geometry_thin_walled true, Alpha Test"));
        }

        // 7. Legacy Thin Transmission fold: bound scatter map (subsurface_color_override false) and subsurface_use_base_color true are untouched.
        {
            QJsonObject mappedJson = makeDocJson(QStringLiteral("Standard"), QJsonObject{
                {QStringLiteral("subsurface_mode"), QStringLiteral("Thin Transmission")},
                {QStringLiteral("transmission_weight"), 0.8},
                {QStringLiteral("subsurface_color_override"), false},
                {QStringLiteral("subsurface_color"), QStringLiteral("#CC8040")},
                {QStringLiteral("transmission_color"), QStringLiteral("#80FF80")}});
            QJsonObject uv0 = mappedJson.value(QStringLiteral("primaryUv")).toObject();
            QJsonObject slotObj = uv0.value(QStringLiteral("primarySubsurface")).toObject();
            slotObj.insert(QStringLiteral("path"), QStringLiteral("Textures\\Test\\Leaf_SSS.dds"));
            uv0.insert(QStringLiteral("primarySubsurface"), slotObj);
            mappedJson.insert(QStringLiteral("primaryUv"), uv0);
            Pbr::MaterialDocument mappedDoc;
            check(mappedDoc.fromJson(mappedJson, &error), QStringLiteral("legacy Thin Transmission with scatter map loads: %1").arg(error));
            const QJsonObject mappedSss = mappedDoc.toJson().value(QStringLiteral("primaryUv")).toObject()
                .value(QStringLiteral("primarySubsurface")).toObject().value(QStringLiteral("values")).toObject();
            check(mappedDoc.thinWalled()
                    && std::abs(mappedSss.value(QStringLiteral("subsurface_weight")).toDouble() - 0.8) < 1e-9
                    && mappedSss.contains(QStringLiteral("subsurface_color_override"))
                    && !mappedSss.value(QStringLiteral("subsurface_color_override")).toBool(true)
                    && mappedSss.value(QStringLiteral("subsurface_color")).toString() == QLatin1String("#CC8040")
                    && !mappedSss.contains(QStringLiteral("subsurface_mode")) && !mappedSss.contains(QStringLiteral("transmission_weight"))
                    && !mappedSss.contains(QStringLiteral("transmission_color")),
                QStringLiteral("legacy Thin Transmission keeps bound scatter map (subsurface_color_override false, subsurface_color untouched)"));

            const QJsonObject baseColJson = makeDocJson(QStringLiteral("Standard"), QJsonObject{
                {QStringLiteral("subsurface_mode"), QStringLiteral("Thin Transmission")},
                {QStringLiteral("transmission_weight"), 0.7},
                {QStringLiteral("subsurface_use_base_color"), true},
                {QStringLiteral("subsurface_color"), QStringLiteral("#CC8040")},
                {QStringLiteral("transmission_color"), QStringLiteral("#80FF80")}});
            Pbr::MaterialDocument baseColDoc;
            check(baseColDoc.fromJson(baseColJson, &error), QStringLiteral("legacy Thin Transmission with subsurface_use_base_color loads: %1").arg(error));
            const QJsonObject baseColSss = baseColDoc.toJson().value(QStringLiteral("primaryUv")).toObject()
                .value(QStringLiteral("primarySubsurface")).toObject().value(QStringLiteral("values")).toObject();
            check(baseColDoc.thinWalled()
                    && std::abs(baseColSss.value(QStringLiteral("subsurface_weight")).toDouble() - 0.7) < 1e-9
                    && baseColSss.value(QStringLiteral("subsurface_use_base_color")).toBool(false)
                    && baseColSss.value(QStringLiteral("subsurface_color")).toString() == QLatin1String("#CC8040")
                    && !baseColSss.contains(QStringLiteral("subsurface_color_override"))
                    && !baseColSss.contains(QStringLiteral("subsurface_mode")) && !baseColSss.contains(QStringLiteral("transmission_weight"))
                    && !baseColSss.contains(QStringLiteral("transmission_color")),
                QStringLiteral("legacy Thin Transmission with subsurface_use_base_color true leaves subsurface_color and subsurface_color_override untouched"));
        }

        // 8. Any route to thinWalled (setThinWalled(true) + save on a Diffusion Profile file) strips subsurface_mode/transmission_weight/transmission_color, keeping every other leaf unchanged.
        {
            const QJsonObject diffWithLegacy = makeDocJson(QStringLiteral("Standard"), QJsonObject{
                {QStringLiteral("subsurface_mode"), QStringLiteral("Diffusion Profile")},
                {QStringLiteral("subsurface_profile"), QStringLiteral("Skin")},
                {QStringLiteral("subsurface_weight"), 0.75},
                {QStringLiteral("transmission_weight"), 0.25},
                {QStringLiteral("transmission_color"), QStringLiteral("#FFE0C0")},
                {QStringLiteral("subsurface_color"), QStringLiteral("#AABBCC")},
                {QStringLiteral("subsurface_use_base_color"), true},
                {QStringLiteral("subsurface_base_color_saturation"), 2.0},
                {QStringLiteral("subsurface_base_color_brightness"), 1.0}});
            Pbr::MaterialDocument promoted;
            check(promoted.fromJson(diffWithLegacy, &error) && !promoted.thinWalled(),
                QStringLiteral("Diffusion Profile with subsurface_mode/transmission_weight loads non-thin"));
            promoted.setThinWalled(true);
            const QString promotedFile = directory.filePath(QStringLiteral("promoted-thin.pbrm"));
            check(promoted.save(promotedFile, &error), QStringLiteral("promoted thinWalled document saves: %1").arg(error));
            QFile promotedIn(promotedFile);
            check(promotedIn.open(QIODevice::ReadOnly), QStringLiteral("promoted thinWalled file reopens"));
            const QJsonObject promotedSaved = QJsonDocument::fromJson(payloadFromEnvelope(promotedIn.readAll())).object();
            promotedIn.close();
            QJsonObject expectedPromoted = diffWithLegacy;
            expectedPromoted.insert(QStringLiteral("geometry_thin_walled"), true);
            expectedPromoted.insert(QStringLiteral("requirements"), QJsonObject{{QStringLiteral("standard.openPbrNames"), 1}, {QStringLiteral("standard.subsurface"), 2}, {QStringLiteral("standard.thinWalled"), 1}});
            QJsonObject expectedUv0 = expectedPromoted.value(QStringLiteral("primaryUv")).toObject();
            QJsonObject expectedSlot = expectedUv0.value(QStringLiteral("primarySubsurface")).toObject();
            QJsonObject expectedVals = expectedSlot.value(QStringLiteral("values")).toObject();
            expectedVals.remove(QStringLiteral("subsurface_mode"));
            expectedVals.remove(QStringLiteral("transmission_weight"));
            expectedVals.remove(QStringLiteral("transmission_color"));
            expectedSlot.insert(QStringLiteral("values"), expectedVals);
            expectedUv0.insert(QStringLiteral("primarySubsurface"), expectedSlot);
            expectedPromoted.insert(QStringLiteral("primaryUv"), expectedUv0);
            check(promotedSaved == expectedPromoted,
                QStringLiteral("setThinWalled(true)+save writes geometry_thin_walled + standard.thinWalled 1, strips subsurface_mode/transmission_weight/transmission_color, keeps every other leaf unchanged"));
        }

        // 9. setThinWalled(false) clears openPbr.geometry_thin_walled from unknown root while preserving sibling openPbr keys.
        {
            QJsonObject openPbrThin = makeDocJson(QStringLiteral("Standard"), QJsonObject{{QStringLiteral("subsurface_weight"), 0.5}});
            openPbrThin.insert(QStringLiteral("openPbr"), QJsonObject{
                {QStringLiteral("geometry_thin_walled"), true},
                {QStringLiteral("otherKey"), 42}});
            Pbr::MaterialDocument openPbrDoc;
            check(openPbrDoc.fromJson(openPbrThin, &error) && openPbrDoc.thinWalled(),
                QStringLiteral("openPbr.geometry_thin_walled loads as thinWalled true"));
            openPbrDoc.setThinWalled(false);
            const QJsonObject openPbrOff = openPbrDoc.toJson();
            check(!openPbrOff.contains(QStringLiteral("geometry_thin_walled"))
                    && !openPbrOff.value(QStringLiteral("requirements")).toObject().contains(QStringLiteral("standard.thinWalled"))
                    && !openPbrOff.value(QStringLiteral("openPbr")).toObject().contains(QStringLiteral("geometry_thin_walled"))
                    && openPbrOff.value(QStringLiteral("openPbr")).toObject().value(QStringLiteral("otherKey")).toInt() == 42,
                QStringLiteral("setThinWalled(false) clears openPbr.geometry_thin_walled and preserves sibling openPbr keys"));
            Pbr::MaterialDocument openPbrReloaded;
            check(openPbrReloaded.fromJson(openPbrOff, &error) && !openPbrReloaded.thinWalled(),
                QStringLiteral("reloading after setThinWalled(false) stays non-thin"));

            QJsonObject openPbrOnly = makeDocJson(QStringLiteral("Standard"), QJsonObject{{QStringLiteral("subsurface_weight"), 0.5}});
            openPbrOnly.insert(QStringLiteral("openPbr"), QJsonObject{{QStringLiteral("geometry_thin_walled"), true}});
            Pbr::MaterialDocument openPbrOnlyDoc;
            check(openPbrOnlyDoc.fromJson(openPbrOnly, &error) && openPbrOnlyDoc.thinWalled(),
                QStringLiteral("openPbr-only geometry_thin_walled loads as thinWalled true"));
            openPbrOnlyDoc.setThinWalled(false);
            check(!openPbrOnlyDoc.toJson().contains(QStringLiteral("openPbr")),
                QStringLiteral("setThinWalled(false) removes empty openPbr object when geometry_thin_walled was its only key"));
        }
    }

    QFile trailing(directory.filePath(QStringLiteral("trailing.pbrm")));
    const QByteArray trailingBytes = envelopeFor(document.toJson()) + QByteArrayLiteral("extra");
    check(trailing.open(QIODevice::WriteOnly) && trailing.write(trailingBytes) == trailingBytes.size(),
        QStringLiteral("trailing-byte fixture can be created"));
    trailing.close();
    check(!rejected.load(trailing.fileName(), &error), QStringLiteral("bytes after the declared payload are rejected"));

    QByteArray dds(128 + 4, '\0');
    dds.replace(0, 4, "DDS ");
    const auto put32 = [&dds](int offset, quint32 value) { qToLittleEndian(value, reinterpret_cast<uchar*>(dds.data() + offset)); };
    put32(4, 124); put32(12, 1); put32(16, 1); put32(76, 32); put32(88, 32);
    put32(92, 0x00ff0000); put32(96, 0x0000ff00); put32(100, 0x000000ff); put32(104, 0xff000000);
    put32(128, 0xff3366cc);
    const QString ddsPath = directory.filePath(QStringLiteral("preview.dds"));
    QFile ddsFile(ddsPath);
    check(ddsFile.open(QIODevice::WriteOnly) && ddsFile.write(dds) == dds.size(), QStringLiteral("DDS preview fixture can be created"));
    ddsFile.close();
    const QImage preview = TextureImage::load(ddsPath, {}, &error);
    check(preview.size() == QSize(1, 1), QStringLiteral("uncompressed DDS thumbnail loads"));
    check(!preview.isNull() && preview.pixelColor(0, 0) == QColor(0x33, 0x66, 0xcc, 0xff), QStringLiteral("DDS thumbnail preserves RGBA channels"));
    const TextureImage::Diagnostics diagnostics = TextureImage::inspect(ddsPath);
    check(diagnostics.valid && diagnostics.width == 1 && diagnostics.height == 1,
        QStringLiteral("texture diagnostics report DDS dimensions"));
    check(diagnostics.channels == QStringList({QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B"), QStringLiteral("A")}),
        QStringLiteral("texture diagnostics report available channels"));
    QByteArray cubemapDds(128 + 6 * (4 * 4 * 4 + 2 * 2 * 4), '\0');
    cubemapDds.replace(0, 4, "DDS ");
    const auto cubePut32 = [&cubemapDds](int offset, quint32 value) {
        qToLittleEndian(value, reinterpret_cast<uchar*>(cubemapDds.data() + offset));
    };
    cubePut32(4, 124); cubePut32(12, 4); cubePut32(16, 4); cubePut32(28, 2);
    cubePut32(76, 32); cubePut32(88, 32);
    cubePut32(92, 0x00ff0000); cubePut32(96, 0x0000ff00);
    cubePut32(100, 0x000000ff); cubePut32(104, 0xff000000);
    constexpr int cubeFaceStride = 4 * 4 * 4 + 2 * 2 * 4;
    for (int face = 0; face < 6; ++face) {
        const quint32 base = 0xff000000u | (quint32(20 + face * 25) << 16)
            | (quint32(40 + face * 15) << 8) | quint32(60 + face * 10);
        for (int pixel = 0; pixel < 16; ++pixel)
            cubePut32(128 + face * cubeFaceStride + pixel * 4, base);
        // Poison authored mip 1. The preview loader must never expose it; the
        // renderer generates a replacement chain from the decoded base faces.
        for (int pixel = 0; pixel < 4; ++pixel)
            cubePut32(128 + face * cubeFaceStride + 64 + pixel * 4, 0xffff00ffu);
    }
    const QString cubemapDdsPath = directory.filePath(QStringLiteral("preview-cubemap-with-bad-mips.dds"));
    QFile cubemapDdsFile(cubemapDdsPath);
    check(cubemapDdsFile.open(QIODevice::WriteOnly)
            && cubemapDdsFile.write(cubemapDds) == cubemapDds.size(),
        QStringLiteral("DDS cubemap bad-mip fixture can be created"));
    cubemapDdsFile.close();
    const QVector<QImage> cubemapFaces = TextureImage::loadCubemapFaces(cubemapDdsPath, {}, &error);
    bool cubemapBasesOnly = cubemapFaces.size() == 6;
    for (int face = 0; face < cubemapFaces.size() && cubemapBasesOnly; ++face) {
        const QColor expected(20 + face * 25, 40 + face * 15, 60 + face * 10, 255);
        cubemapBasesOnly = cubemapFaces[face].size() == QSize(4, 4)
            && cubemapFaces[face].pixelColor(0, 0) == expected;
    }
    check(cubemapBasesOnly,
        QStringLiteral("Fallout DDS cubemap authored mips are discarded in favor of base faces"));
    const QString realCubemapPath = qEnvironmentVariable("PBRM_TEST_CUBEMAP");
    if (!realCubemapPath.isEmpty()) {
        const QVector<QImage> realFaces = TextureImage::loadCubemapFaces(realCubemapPath, {}, &error);
        check(realFaces.size() == 6, QStringLiteral("real Fallout DDS cubemap decodes to six faces: %1").arg(error));
        const QString dumpPath = qEnvironmentVariable("PBRM_TEST_CUBEMAP_DUMP");
        if (!dumpPath.isEmpty()) {
            QDir().mkpath(dumpPath);
            for (int face = 0; face < realFaces.size(); ++face)
                realFaces[face].save(QDir(dumpPath).filePath(QStringLiteral("face-%1.png").arg(face)));
        }
    }
    QVector<float> exrPixels(8 * 4 * 4);
    for (int pixel = 0; pixel < 8 * 4; ++pixel) {
        exrPixels[pixel * 4] = 3.5f; exrPixels[pixel * 4 + 1] = .75f;
        exrPixels[pixel * 4 + 2] = .25f; exrPixels[pixel * 4 + 3] = 1.0f;
    }
    const QString exrPath = directory.filePath(QStringLiteral("preview-environment.exr"));
    const QByteArray exrNativePath = QFile::encodeName(exrPath);
    const char* exrWriteError = nullptr;
    const int exrResult = SaveEXR(exrPixels.constData(), 8, 4, 4, 1, exrNativePath.constData(), &exrWriteError);
    check(exrResult == TINYEXR_SUCCESS, QStringLiteral("HDR OpenEXR environment fixture can be created"));
    if (exrWriteError) FreeEXRErrorMessage(exrWriteError);
    const QVector<QImage> exrFaces = TextureImage::loadCubemapFaces(exrPath, {}, &error);
    check(exrFaces.size() == 6 && exrFaces.front().format() == QImage::Format_RGBA32FPx4,
        QStringLiteral("2:1 OpenEXR environment converts to six floating-point cubemap faces: %1").arg(error));
    const float* exrFacePixel = exrFaces.isEmpty() ? nullptr : reinterpret_cast<const float*>(exrFaces.front().constScanLine(0));
    check(exrFacePixel && exrFacePixel[0] > 3.4f,
        QStringLiteral("OpenEXR cubemap conversion preserves HDR values above one"));
    QVector<float> orientedExrPixels(16 * 8 * 4);
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 16; ++x) {
        const int pixel = (y * 16 + x) * 4;
        orientedExrPixels[pixel] = y < 4 ? 4.0f : .05f;
        orientedExrPixels[pixel + 1] = .05f;
        orientedExrPixels[pixel + 2] = y < 4 ? .05f : 4.0f;
        orientedExrPixels[pixel + 3] = 1.0f;
    }
    const QString orientedExrPath = directory.filePath(QStringLiteral("oriented-environment.exr"));
    const QByteArray orientedExrNativePath = QFile::encodeName(orientedExrPath);
    const char* orientedExrError = nullptr;
    const int orientedExrResult = SaveEXR(orientedExrPixels.constData(), 16, 8, 4, 1,
        orientedExrNativePath.constData(), &orientedExrError);
    check(orientedExrResult == TINYEXR_SUCCESS, QStringLiteral("oriented OpenEXR fixture can be created"));
    if (orientedExrError) FreeEXRErrorMessage(orientedExrError);
    const QVector<QImage> orientedFaces = TextureImage::loadCubemapFaces(orientedExrPath, {}, &error);
    const auto centerFloatPixel = [&orientedFaces](int face) -> const float* {
        if (orientedFaces.size() != 6) return nullptr;
        const QImage& image = orientedFaces[face];
        return reinterpret_cast<const float*>(image.constScanLine(image.height() / 2)) + (image.width() / 2) * 4;
    };
    const float* worldUp = centerFloatPixel(5);
    const float* worldDown = centerFloatPixel(4);
    check(worldUp && worldDown && worldUp[0] > 3.0f && worldUp[2] < .2f
            && worldDown[2] > 3.0f && worldDown[0] < .2f,
        QStringLiteral("OpenEXR latitude-longitude poles follow the preview world axes"));
    const PbrPreviewGL::EnvironmentLight derivedExrLight = PbrPreviewGL::deriveEnvironmentLight(orientedFaces);
    check(derivedExrLight.valid && derivedExrLight.pitch > 70.0f,
        QStringLiteral("dominant OpenEXR radiance derives the expected world-space light direction"));
    check(derivedExrLight.color.redF() > derivedExrLight.color.blueF() && derivedExrLight.intensity > 0.0f,
        QStringLiteral("dominant OpenEXR radiance derives key-light color and intensity"));
    QVector<QImage> directionalFaces;
    for (int face = 0; face < 6; ++face) {
        QImage image(16, 16, QImage::Format_RGBA32FPx4);
        for (int y = 0; y < image.height(); ++y) {
            float* row = reinterpret_cast<float*>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x) { row[x * 4] = .1f; row[x * 4 + 1] = .1f; row[x * 4 + 2] = .1f; row[x * 4 + 3] = 1.0f; }
        }
        directionalFaces.append(std::move(image));
    }
    for (int y = 5; y <= 10; ++y) {
        float* row = reinterpret_cast<float*>(directionalFaces[0].scanLine(y));
        for (int x = 5; x <= 10; ++x) { row[x * 4] = 10.0f; row[x * 4 + 1] = 5.0f; row[x * 4 + 2] = 2.0f; }
    }
    const PbrPreviewGL::EnvironmentLight unrotatedLight = PbrPreviewGL::deriveEnvironmentLight(directionalFaces);
    const PbrPreviewGL::EnvironmentLight rotatedLight = PbrPreviewGL::deriveEnvironmentLight(directionalFaces, 45.0f);
    check(unrotatedLight.valid && rotatedLight.valid && qAbs(std::remainder(unrotatedLight.yaw - rotatedLight.yaw, 360.0f) - 45.0f) < 1.0f,
        QStringLiteral("environment rotation keeps the EXR-derived key light and shadow direction aligned"));
    QByteArray arrayDds(148 + 16, '\0');
    arrayDds.replace(0, 4, "DDS ");
    const auto arrayPut32 = [&arrayDds](int offset, quint32 value) { qToLittleEndian(value, reinterpret_cast<uchar*>(arrayDds.data() + offset)); };
    const auto arrayPut16 = [&arrayDds](int offset, quint16 value) { qToLittleEndian(value, reinterpret_cast<uchar*>(arrayDds.data() + offset)); };
    arrayPut32(4,124);arrayPut32(12,4);arrayPut32(16,4);arrayPut32(28,1);arrayPut32(76,32);arrayDds.replace(84,4,"DX10");
    arrayPut32(128,71);arrayPut32(132,3);arrayPut32(140,2);arrayPut16(148,0xf800);arrayPut16(150,0);arrayPut16(156,0x001f);arrayPut16(158,0);
    const QString arrayPath=directory.filePath(QStringLiteral("preview-array.dds"));QFile arrayFile(arrayPath);
    check(arrayFile.open(QIODevice::WriteOnly)&&arrayFile.write(arrayDds)==arrayDds.size(),QStringLiteral("DDS array fixture can be created"));arrayFile.close();
    int arraySlices=0;const QImage arraySlice=TextureImage::loadArraySlice(arrayPath,1,{},&arraySlices,&error);
    check(arraySlices==2&&arraySlice.size()==QSize(4,4),QStringLiteral("DDS texture-array metadata and selected slice load"));
    check(!arraySlice.isNull()&&arraySlice.pixelColor(0,0).blue()>240,QStringLiteral("landscape preview selects the requested DDS array slice"));
    const QString sampleBc7 = qEnvironmentVariable("PBRM_TEST_BC7");
    if (!sampleBc7.isEmpty()) {
        const TextureImage::Diagnostics bc7Info = TextureImage::inspect(sampleBc7);
        check(bc7Info.valid && bc7Info.format == QStringLiteral("BC7"), QStringLiteral("real BC7 texture is identified"));
        check(!TextureImage::load(sampleBc7, {}, &error).isNull(), QStringLiteral("real BC7 texture decodes for viewport shading: %1").arg(error));
    }

    QSettings sourceSettings;
    const QVariant oldMods = sourceSettings.value(QStringLiteral("TextureSources/modFolders"));
    const QVariant oldGame = sourceSettings.value(QStringLiteral("TextureSources/fallout4Textures"));
    const QVariant oldArchives = sourceSettings.value(QStringLiteral("TextureSources/archives"));
    const QString modTextures = directory.filePath(QStringLiteral("ExampleMod/Textures"));
    QDir().mkpath(directory.filePath(QStringLiteral("ExampleMod/Textures/PBR/Test")));
    const QString looseTexture = directory.filePath(QStringLiteral("ExampleMod/Textures/PBR/Test/preview.dds"));
    QFile::copy(ddsPath, looseTexture);
    sourceSettings.setValue(QStringLiteral("TextureSources/modFolders"), QStringList{modTextures});
    sourceSettings.remove(QStringLiteral("TextureSources/fallout4Textures"));
    sourceSettings.remove(QStringLiteral("TextureSources/archives"));
    sourceSettings.sync();
    const QString portable = TextureImage::authoredPathForFile(looseTexture);
    check(QFileInfo::exists(looseTexture), QStringLiteral("loose texture fixture exists"));
    check(TextureImage::searchRoots().contains(QFileInfo(modTextures).absoluteFilePath()),
        QStringLiteral("configured mod folder is visible to the resolver: %1").arg(TextureImage::searchRoots().join(QStringLiteral("; "))));
    check(QDir::fromNativeSeparators(portable) == QStringLiteral("PBR/Test/preview.dds"),
        QStringLiteral("browsed textures are authored relative to their Textures source"));
    check(TextureImage::load(portable).size() == QSize(1, 1),
        QStringLiteral("portable texture paths resolve through configured mod folders"));

    const QByteArray archiveName = QByteArrayLiteral("textures/test/archive.dds");
    QByteArray rawBc1(8, '\0');
    rawBc1[0] = char(0xff); rawBc1[1] = char(0xff);
    QByteArray packedBc1(static_cast<qsizetype>(compressBound(rawBc1.size())), Qt::Uninitialized);
    uLongf packedBc1Size = packedBc1.size();
    const int compressionResult = compress2(reinterpret_cast<Bytef*>(packedBc1.data()), &packedBc1Size,
        reinterpret_cast<const Bytef*>(rawBc1.constData()), rawBc1.size(), Z_BEST_SPEED);
    packedBc1.resize(static_cast<qsizetype>(packedBc1Size));
    check(compressionResult == Z_OK, QStringLiteral("BA2 compressed texture chunk can be created"));
    const quint64 archiveDataOffset = 24 + 24 + 24 + 2 + archiveName.size();
    QByteArray ba2(static_cast<qsizetype>(archiveDataOffset + packedBc1.size()), '\0');
    ba2.replace(0, 4, "BTDX"); ba2.replace(8, 4, "DX10");
    const auto ba2Put16 = [&ba2](int offset, quint16 value) { qToLittleEndian(value, reinterpret_cast<uchar*>(ba2.data() + offset)); };
    const auto ba2Put32 = [&ba2](int offset, quint32 value) { qToLittleEndian(value, reinterpret_cast<uchar*>(ba2.data() + offset)); };
    const auto ba2Put64 = [&ba2](int offset, quint64 value) { qToLittleEndian(value, reinterpret_cast<uchar*>(ba2.data() + offset)); };
    ba2Put32(4, 1); ba2Put32(12, 1); ba2Put64(16, 72);
    ba2[24 + 13] = 1; ba2Put16(24 + 14, 24); ba2Put16(24 + 16, 4); ba2Put16(24 + 18, 4);
    ba2[24 + 20] = 1; ba2[24 + 21] = 71;
    ba2Put64(48, archiveDataOffset); ba2Put32(48 + 8, packedBc1.size()); ba2Put32(48 + 12, 8); ba2Put16(48 + 16, 0); ba2Put16(48 + 18, 0);
    ba2Put16(72, archiveName.size()); ba2.replace(74, archiveName.size(), archiveName);
    ba2.replace(static_cast<qsizetype>(archiveDataOffset), packedBc1.size(), packedBc1);
    const QString ba2Path = directory.filePath(QStringLiteral("test-textures.ba2"));
    QFile ba2File(ba2Path);
    check(ba2File.open(QIODevice::WriteOnly) && ba2File.write(ba2) == ba2.size(),
        QStringLiteral("BA2 texture fixture can be created"));
    ba2File.close();
    sourceSettings.setValue(QStringLiteral("TextureSources/archives"), QStringList{ba2Path});
    sourceSettings.sync();
    check(TextureImage::archivePaths().contains(QFileInfo(ba2Path).absoluteFilePath()),
        QStringLiteral("configured BA2 is visible to the resolver: %1").arg(TextureImage::archivePaths().join(QStringLiteral("; "))));
    check(TextureImage::resolvePath(QStringLiteral("test/archive.dds")).contains(QStringLiteral("test-textures.ba2")),
        QStringLiteral("relative texture paths resolve inside configured BA2 archives"));
    check(TextureImage::load(QStringLiteral("test/archive.dds")).size() == QSize(4, 4),
        QStringLiteral("BA2 DX10 texture chunks are reconstructed and decoded for preview"));
    const QVector<TextureImage::Resource> browserResources = TextureImage::enumerate();
    check(std::any_of(browserResources.cbegin(), browserResources.cend(), [](const TextureImage::Resource& resource) {
        return resource.archived && QDir::fromNativeSeparators(resource.path) == QStringLiteral("test/archive.dds");
    }), QStringLiteral("texture browser enumerates configured BA2 textures"));
    if (oldMods.isValid()) sourceSettings.setValue(QStringLiteral("TextureSources/modFolders"), oldMods); else sourceSettings.remove(QStringLiteral("TextureSources/modFolders"));
    if (oldGame.isValid()) sourceSettings.setValue(QStringLiteral("TextureSources/fallout4Textures"), oldGame); else sourceSettings.remove(QStringLiteral("TextureSources/fallout4Textures"));
    if (oldArchives.isValid()) sourceSettings.setValue(QStringLiteral("TextureSources/archives"), oldArchives); else sourceSettings.remove(QStringLiteral("TextureSources/archives"));

    const PreviewMesh plane = PreviewMeshes::plane(PreviewMeshes::PlaneOrientation::XY, true);
    check(plane.isValid() && plane.indices.size() == 6 && plane.vertices.size() == 4,
        QStringLiteral("two-sided preview plane uses one non-overlapping quad"));
    check(plane.submeshes.size() == 1, QStringLiteral("preview plane exposes one selectable submesh"));
    const PreviewMesh displacedPlane = PreviewMeshes::planeGrid(PreviewMeshes::PlaneOrientation::XY, 16);
    check(displacedPlane.vertices.size() == 289 && displacedPlane.indices.size() == 1536,
        QStringLiteral("displacement preview plane provides deterministic tessellation"));
    check(displacedPlane.submeshes.size() == 1 && displacedPlane.submeshes.front().name == QStringLiteral("Displaced Plane"),
        QStringLiteral("tessellated displacement plane remains one selectable surface"));
    const PreviewMesh cube = PreviewMeshes::cube();
    check(cube.vertices.size() == 24 && cube.indices.size() == 36, QStringLiteral("preview cube has per-face normals and UV seams"));
    const PreviewMesh sphere = PreviewMeshes::sphere(16, 8);
    check(sphere.isValid() && sphere.vertices.size() == 153 && sphere.indices.size() == 768,
        QStringLiteral("preview sphere tessellation is deterministic"));
    bool sphereNormalsValid = true;
    for (const PreviewVertex& vertex : sphere.vertices)
        sphereNormalsValid = sphereNormalsValid && qAbs(vertex.normal.length() - 1.0f) < 0.001f;
    check(sphereNormalsValid, QStringLiteral("preview sphere normals are unit length"));
    bool sphereWindingOutward = true;
    for (int triangle = 0; triangle + 2 < sphere.indices.size(); triangle += 3) {
        const PreviewVertex& a = sphere.vertices[int(sphere.indices[triangle])];
        const PreviewVertex& b = sphere.vertices[int(sphere.indices[triangle + 1])];
        const PreviewVertex& c = sphere.vertices[int(sphere.indices[triangle + 2])];
        const QVector3D face = QVector3D::crossProduct(b.position - a.position, c.position - a.position);
        if (face.lengthSquared() > 1.0e-10f && QVector3D::dotProduct(face, a.normal + b.normal + c.normal) <= 0.0f) sphereWindingOutward = false;
    }
    check(sphereWindingOutward, QStringLiteral("preview sphere winding faces outward for back-face culling"));
    PreviewMesh offset = cube;
    for (PreviewVertex& vertex : offset.vertices) vertex.position += QVector3D(100, -30, 7);
    PreviewMeshes::normalizeAndCenter(offset);
    float normalizedRadius = 0.0f;
    for (const PreviewVertex& vertex : offset.vertices) normalizedRadius = qMax(normalizedRadius, vertex.position.length());
    check(qAbs(normalizedRadius - 1.0f) < 0.001f, QStringLiteral("custom preview meshes are centered and normalized"));
    QString fbxError;
    check(!PreviewMeshes::loadStaticFbx(QStringLiteral("not-a-mesh.obj"), &fbxError).isValid() && fbxError.contains(QStringLiteral(".fbx")),
        QStringLiteral("custom preview importer rejects non-FBX files"));
    const QString sampleFbx = qEnvironmentVariable("PBRM_TEST_FBX");
    if (!sampleFbx.isEmpty()) {
        const PreviewMesh imported = PreviewMeshes::loadStaticFbx(sampleFbx, &fbxError);
        check(imported.isValid(), QStringLiteral("valid static FBX imports: %1").arg(fbxError));
        check(imported.radius > 0.99f && imported.radius < 1.01f, QStringLiteral("imported FBX is normalized to unit radius"));
        check(!imported.submeshes.isEmpty() && imported.indices.size() % 3 == 0,
            QStringLiteral("imported FBX exposes indexed static submeshes"));
    }
    QString nifError;
    check(!PreviewMeshes::loadStaticNif(QStringLiteral("not-a-mesh.obj"), &nifError).isValid() && nifError.contains(QStringLiteral(".nif")),
        QStringLiteral("custom preview importer rejects non-NIF files"));
    const QString sampleNif = qEnvironmentVariable("PBRM_TEST_NIF");
    if (!sampleNif.isEmpty()) {
        const PreviewMesh imported = PreviewMeshes::loadStaticNif(sampleNif, &nifError);
        check(imported.isValid(), QStringLiteral("valid static Fallout 4 NIF imports: %1").arg(nifError));
        check(imported.radius > 0.99f && imported.radius < 1.01f, QStringLiteral("imported NIF is normalized to unit radius"));
        check(!imported.submeshes.isEmpty() && imported.indices.size() % 3 == 0,
            QStringLiteral("imported NIF exposes indexed static submeshes"));
    }




    // ---------------------------------------------------------------------
    // LANE OPENPBR1 (2026-09-03) -- the OpenPBR Surface v1.1.1 alignment's
    // editor half. bungo's ruling: "Okay, so we match what's in the
    // whitepaper".
    //
    // These are SOURCE PINS on the preview ubershader rather than rendered
    // comparisons, and that is a deliberate limit: this suite builds no GL
    // context, so it cannot execute the shader. What it CAN hold is that the
    // two lines the alignment named are present, in the form the rule
    // requires, and that the identity case is written as an identity.
    // ---------------------------------------------------------------------
    {
        const auto repoFile = [](const QString& relative) -> QString {
            QDir dir = QDir::current();
            for (int up = 0; up < 6; ++up) {
                const QString candidate = dir.filePath(relative);
                if (QFileInfo::exists(candidate)) return QDir::cleanPath(candidate);
                if (!dir.cdUp()) break;
            }
            return {};
        };
        const auto readRepoFile = [&](const QString& relative) -> QString {
            const QString path = repoFile(relative);
            if (path.isEmpty()) return {};
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) return {};
            QString text = QString::fromUtf8(file.readAll());
            text.remove(QLatin1Char('\r'));
            return text;
        };

        const QString preview =
            readRepoFile(QStringLiteral("src/materialpreviewwidget.cpp"));
        const QString vkMeshShader =
            readRepoFile(QStringLiteral("shaders/vk/pbr_mesh.hlsl"));
        const QString vkPtShader =
            readRepoFile(QStringLiteral("shaders/vk/pathtrace_rq.hlsl"));
        check(preview.size() > 10000 && vkMeshShader.size() > 3000 && vkPtShader.size() > 3000,
            QStringLiteral("OPENPBR1: preview and Vulkan HLSL shader sources were found and read"));

        // ---- PBRM v6 Specular & F82 Metal Fresnel in Vulkan HLSL ----
        check(vkMeshShader.contains(QStringLiteral("float3 dielectricF0 = specTint * iorF0 * specWeight;")),
            QStringLiteral("PBRM v6: Vulkan dielectric F0 = weight * F0(ior) * tint"));
        check(vkMeshShader.contains(QStringLiteral("float iorF0 = (ior > 0.0) ? pow((ior - 1.0) / (ior + 1.0), 2.0) : 1.0;")),
            QStringLiteral("PBRM v6: Vulkan F0(ior) = ((ior-1)/(ior+1))^2"));
        check(!vkMeshShader.contains(QStringLiteral(", 0.16)")) && !vkMeshShader.contains(QStringLiteral("min(dielectricF0, 0.16)")),
            QStringLiteral("PBRM v6: the 0.16 conductor guard is gone from Vulkan preview"));
        check(vkMeshShader.contains(QStringLiteral("fresnelF82(vDotH, baseColor, specTint)")),
            QStringLiteral("PBRM v6: Vulkan metal specular uses OpenPBR F82 Fresnel"));

        // ---- A5: emission is BELOW the coat in Vulkan HLSL ----
        check(vkMeshShader.contains(QStringLiteral("float3 coatEmissionTransmittance = float3(1.0, 1.0, 1.0);")),
            QStringLiteral("OPENPBR1 A5: Vulkan coat transmittance is accumulated for emission"));
        check(vkMeshShader.contains(QStringLiteral("coatEmissionTransmittance *= coatTrans;")),
            QStringLiteral("OPENPBR1 A5: Vulkan coat contributes its transmittance"));
        check(vkMeshShader.contains(QStringLiteral("color += emissive * coatEmissionTransmittance;")),
            QStringLiteral("OPENPBR1 A5: Vulkan emission add is tinted by coat"));
        check(preview.contains(QStringLiteral("|| tintAnimated")),
            QStringLiteral("TINT: an animated tint keeps the preview clock running"));
        {
            const QString slotSource = readRepoFile(QStringLiteral("src/mainwindow_slots.cpp"));
            check(slotSource.contains(QStringLiteral("choiceField(\"tint_animation\", \"Tint animation\", \"None\", {\"None\", \"Hue Cycle\", \"Color Cycle\"}")),
                QStringLiteral("TINT: animation choice names match the runtime"));
            check(slotSource.contains(QStringLiteral("numberField(\"tint_animation_period\", \"Animation period (s)\", 10.0, 0.1, 600.0")),
                QStringLiteral("TINT: animation period default and range match the runtime"));
            bool all = true;
            for (const char* key : {"tint_animate_r", "tint_animate_g", "tint_animate_b", "tint_animate_a",
                     "tint_color_r2", "tint_color_g2", "tint_color_b2", "tint_color_a2"})
                all = all && slotSource.contains(QStringLiteral("Field(\"%1\"").arg(QLatin1String(key)));
            check(all, QStringLiteral("TINT: per-channel animate toggles and second colours exist"));
            check(slotSource.contains(QStringLiteral("toggleField(\"emission_alpha_tint_mask\", \"A • Emissive tint mask\", false,")),
                QStringLiteral("EMITINT: the Emissive slot has emission_alpha_tint_mask, default off"));
            check(preview.contains(QStringLiteral("m_emissiveAlphaTint"))
                    && preview.contains(QStringLiteral("m_overrideEmissiveColor")),
                QStringLiteral("EMITINT: preview fills the mask with the emission colour"));
            check(vkMeshShader.contains(QStringLiteral("(srgbToLinear(uEmissiveColorLum.rgb) * emSample.a)"))
                    && vkPtShader.contains(QStringLiteral("(srgbToLinear(uEmissiveColorLum.rgb) * emSample.a)")),
                QStringLiteral("EMITINT: Vulkan raster and RTX path tracer fill the mask with emission colour"));
        }

        // ---- A6: the thin-film unit, and the mapping table ----
        const QString formatDoc = readRepoFile(QStringLiteral("docs/PBRM-v6.md"));
        check(formatDoc.size() > 5000,
            QStringLiteral("OPENPBR1: the PBRM v6 format doc was found and read"));
        check(formatDoc.contains(QStringLiteral("thin-film thickness\nin MICROMETRES"))
                  || formatDoc.contains(QStringLiteral("MICROMETRES")),
            QStringLiteral("OPENPBR1 A6: thin-film thickness is documented as micrometres"));
        check(formatDoc.contains(QStringLiteral("## OpenPBR Surface v1.1.1 mapping")),
            QStringLiteral("OPENPBR1 A6: the doc carries an OpenPBR mapping section"));
        // The table must cover the slots the alignment mapped, with a verdict
        // apiece. Spot-checked on the rows a mistaken importer would trip on.
        for (const char* row : { "base_metalness", "specular_ior", "specular_color",
                 "subsurface_radius", "fuzz_weight", "coat_color",
                 "thin_film_thickness", "emission_luminance", "geometry_opacity" }) {
            check(formatDoc.contains(QString::fromLatin1(row)),
                QStringLiteral("OPENPBR1 A6: the mapping table carries %1").arg(QString::fromLatin1(row)));
        }
        check(formatDoc.contains(QStringLiteral("`F0 = ((η−1)/(η+1))²`")),
            QStringLiteral("OPENPBR1 A6: the IOR->F0 conversion an importer needs is written down"));
        check(formatDoc.contains(QStringLiteral("standard.thinWalled"))
                && formatDoc.contains(QStringLiteral("eq. 84–85")),
            QStringLiteral("THINWALL: docs/PBRM-v6.md documents geometry_thin_walled, standard.thinWalled, and eq. 84-85"));
        const QString cliSource = readRepoFile(QStringLiteral("src/clicommands.cpp"));
        check(cliSource.contains(QStringLiteral("--thin-walled"))
                && cliSource.contains(QStringLiteral("--weight"))
                && cliSource.contains(QStringLiteral("--thin-walled true cannot be combined with --mode or --transmission"))
                && cliSource.contains(QStringLiteral("const bool effectiveThinWalled = hasThinWalled ? thinWalled : document.thinWalled();"))
                && cliSource.contains(QStringLiteral("cannot set --mode or --transmission on a thin-walled material")),
            QStringLiteral("THINWALL: CLI set-subsurface supports --thin-walled/--weight and refuses --mode/--transmission on files that are or become thinWalled"));
        check(vkMeshShader.contains(QStringLiteral("frontSss"))
                && vkMeshShader.contains(QStringLiteral("backSss"))
                && vkMeshShader.contains(QStringLiteral("samplePrefiltered(-N, uEnvParams.y)")),
            QStringLiteral("THINWALL: Vulkan preview implements OpenPBR thin-walled split, front diffuse weight, and back IBL"));
    }

    // Vulkan 1.2 offscreen PBR renderer smoke test (device + SPIR-V + compute LUT/IBL + MSAA sphere render).
    {
        QString vkErr;
        VkPreviewRenderer vkRenderer;
        const bool vkOk = vkRenderer.initialize(&vkErr);
        check(vkOk, QStringLiteral("VULKAN: VkPreviewRenderer initializes cleanly (%1)").arg(vkOk ? VkContext::shared().deviceName() : vkErr));
        if (vkOk) {
            vkRenderer.setMesh(PreviewMeshes::sphere());
            VkPreviewRenderer::RenderParams p{};
            p.width = 256;
            p.height = 256;
            p.msaaSamples = 4;
            p.backgroundMode = 3;
            p.drawGrid = true;
            p.model.setToIdentity();
            QMatrix4x4 view, proj;
            view.lookAt(QVector3D(0.0f, 0.35f, 3.0f), QVector3D(0.0f, 0.0f, 0.0f), QVector3D(0.0f, 1.0f, 0.0f));
            proj.perspective(38.0f, 1.0f, 0.05f, 100.0f);
            p.viewProj = proj * view;
            p.invViewProj = p.viewProj.inverted();
            QMatrix4x4 lightView, lightProj;
            lightView.lookAt(QVector3D(3.0f, 4.0f, 3.0f), QVector3D(0, 0, 0), QVector3D(0, 1, 0));
            lightProj.ortho(-3.0f, 3.0f, -3.0f, 3.0f, 0.1f, 20.0f);
            p.lightViewProj = lightProj * lightView;
            p.uniforms.uCameraPos[0] = 0.0f; p.uniforms.uCameraPos[1] = 0.35f; p.uniforms.uCameraPos[2] = 3.0f; p.uniforms.uCameraPos[3] = 0.0f;
            p.uniforms.uKeyDirIntensity[0] = 0.577f; p.uniforms.uKeyDirIntensity[1] = 0.577f; p.uniforms.uKeyDirIntensity[2] = 0.577f; p.uniforms.uKeyDirIntensity[3] = 4.0f;
            p.uniforms.uKeyColor[0] = 1.0f; p.uniforms.uKeyColor[1] = 0.98f; p.uniforms.uKeyColor[2] = 0.95f; p.uniforms.uKeyColor[3] = 1.0f;
            p.uniforms.uEnvParams[2] = 0.75f; p.uniforms.uEnvParams[3] = 1.0f;
            p.uniforms.uBaseColorWeight[0] = 0.8f; p.uniforms.uBaseColorWeight[1] = 0.35f; p.uniforms.uBaseColorWeight[2] = 0.25f; p.uniforms.uBaseColorWeight[3] = 1.0f;
            p.uniforms.uBaseTintOpacity[0] = 1.0f; p.uniforms.uBaseTintOpacity[1] = 1.0f; p.uniforms.uBaseTintOpacity[2] = 1.0f; p.uniforms.uBaseTintOpacity[3] = 1.0f;
            p.uniforms.uRmaosFallback[0] = 0.3f; p.uniforms.uRmaosFallback[1] = 0.0f; p.uniforms.uRmaosFallback[2] = 1.0f; p.uniforms.uRmaosFallback[3] = 1.0f;
            p.uniforms.uSpecColorIor[0] = 1.0f; p.uniforms.uSpecColorIor[1] = 1.0f; p.uniforms.uSpecColorIor[2] = 1.0f; p.uniforms.uSpecColorIor[3] = 1.5f;
            p.uniforms.uCoatColorAbs[0] = 1.0f; p.uniforms.uCoatColorAbs[1] = 1.0f; p.uniforms.uCoatColorAbs[2] = 1.0f; p.uniforms.uCoatColorAbs[3] = 1.0f;
            p.uniforms.uFuzzColorRough[0] = 1.0f; p.uniforms.uFuzzColorRough[1] = 1.0f; p.uniforms.uFuzzColorRough[2] = 1.0f; p.uniforms.uFuzzColorRough[3] = 0.5f;
            p.uniforms.uFilmFuzzWeights[2] = 0.5f; p.uniforms.uFilmFuzzWeights[3] = 1.4f;
            p.uniforms.uSubsurfaceParams[3] = 1.0f;
            const QImage frame = vkRenderer.renderFrame(p);
            int minLuma = 255, maxLuma = 0;
            for (int y = 0; y < frame.height(); y += 4) {
                for (int x = 0; x < frame.width(); x += 4) {
                    const QColor c = frame.pixelColor(x, y);
                    const int l = (c.red() + c.green() + c.blue()) / 3;
                    minLuma = std::min(minLuma, l);
                    maxLuma = std::max(maxLuma, l);
                }
            }
            check(!frame.isNull() && frame.width() == 256 && frame.height() == 256 && (maxLuma - minLuma) > 40,
                QStringLiteral("VULKAN: offscreen OpenPBR sphere renders with lit shading variance (range %1..%2 on %3, rayQuery=%4)")
                    .arg(minLuma).arg(maxLuma).arg(VkContext::shared().deviceName())
                    .arg(VkContext::shared().supportsRayQuery() ? QStringLiteral("yes") : QStringLiteral("no")));

            // Vulkan compute bloom pass
            p.bloomEnabled = true;
            p.bloomStrength = 0.5f;
            const QImage bloomFrame = vkRenderer.renderFrame(p);
            check(!bloomFrame.isNull() && bloomFrame.width() == 256 && bloomFrame.height() == 256,
                QStringLiteral("VULKAN: compute separable bloom post-FX pass renders cleanly"));

            // Hardware Vulkan Ray Query Path Tracer (BLAS + TLAS + 8 spp progressive accumulation)
            if (vkRenderer.supportsRayQuery()) {
                QImage ptFrame;
                for (int s = 0; s < 8; ++s) ptFrame = vkRenderer.renderPathTracedFrame(p, s, 4);
                int ptMin = 255, ptMax = 0;
                for (int y = 0; y < ptFrame.height(); y += 4) {
                    for (int x = 0; x < ptFrame.width(); x += 4) {
                        const QColor c = ptFrame.pixelColor(x, y);
                        const int l = (c.red() + c.green() + c.blue()) / 3;
                        ptMin = std::min(ptMin, l);
                        ptMax = std::max(ptMax, l);
                    }
                }
                check(!ptFrame.isNull() && ptFrame.width() == 256 && ptFrame.height() == 256 && (ptMax - ptMin) > 40,
                    QStringLiteral("VULKAN RTX: hardware Ray Query path tracer (8 spp) renders shaded sphere (range %1..%2)")
                        .arg(ptMin).arg(ptMax));
            }
        }
    }

    {
        // PBRM v7 OpenPBR TexturePacker: canonical short-form tokens, bin-packing, Opaque BaseColor.A reuse,
        // resolution bucketing, DDS output, and compiled v7 JSON.
        const auto& tokens = TexturePacker::canonicalParameterTokens();
        QSet<QString> uniqueTokens;
        for (auto it = tokens.cbegin(); it != tokens.cend(); ++it)
            uniqueTokens.insert(it.value());
        check(uniqueTokens.size() == tokens.size() && tokens.size() >= 48,
            QStringLiteral("PBRM v7: all %1 OpenPBR + FO4CS parameter short-form tokens are unique (collision-free)").arg(tokens.size()));
        check(TexturePacker::parameterToken(QStringLiteral("base_color")) == QLatin1String("bc")
                && TexturePacker::parameterToken(QStringLiteral("specular_roughness")) == QLatin1String("r")
                && TexturePacker::parameterToken(QStringLiteral("base_metalness")) == QLatin1String("m")
                && TexturePacker::parameterToken(QStringLiteral("ambient_occlusion")) == QLatin1String("ao")
                && TexturePacker::parameterToken(QStringLiteral("geometry_normal")) == QLatin1String("n")
                && TexturePacker::parameterToken(QStringLiteral("glints_weight")) == QLatin1String("gw")
                && TexturePacker::parameterToken(QStringLiteral("thin_film_weight")) == QLatin1String("tfw"),
            QStringLiteral("PBRM v7: key OpenPBR parameter tokens match docs/PBRM-v7-OpenPBR.md"));

        // Case 1: Opaque BaseColor + lone Roughness -> single BC7 sRGB VaultSuit_bc_r.dds!
        // Use non-uniform gradient pixels so constant-channel folding keeps them as textures.
        QImage bcImg(16, 16, QImage::Format_RGBA8888);
        QImage roughImg(16, 16, QImage::Format_RGBA8888);
        QImage normImg(16, 16, QImage::Format_RGBA8888);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                bcImg.setPixel(x, y, qRgba(40 + x * 8, 80 + y * 6, 180, 255));
                roughImg.setPixel(x, y, qRgba(60 + x * 10, 40 + y * 10, 128, 80 + x * 8));
                normImg.setPixel(x, y, qRgba(128, 128, 255, 255));
            }
        }
        QImage flatBlack(16, 16, QImage::Format_RGBA8888);
        flatBlack.fill(qRgba(0, 0, 0, 255));

        TexturePacker::PackOptions opts;
        opts.baseName = QStringLiteral("VaultSuit");
        opts.outputTextureDir = directory.filePath(QStringLiteral("v7_pack_case1"));
        opts.relativeTexturePrefix = QStringLiteral("clothes\\vaultsuit");
        opts.opaqueBaseColor = true;
        opts.packIntoOpaqueBaseColorAlpha = true;
        opts.foldConstantChannels = true;

        QVector<TexturePacker::PackInput> case1{
            {QStringLiteral("base_color"), 3, true, false, 16, 16, {}, QStringLiteral("rgb"), bcImg},
            {QStringLiteral("specular_roughness"), 1, false, false, 16, 16, {}, QStringLiteral("r"), roughImg},
            {QStringLiteral("base_metalness"), 1, false, false, 16, 16, {}, QStringLiteral("r"), flatBlack},
            {QStringLiteral("geometry_normal"), 2, false, true, 16, 16, {}, QStringLiteral("rg"), normImg},
        };
        const TexturePacker::PackPlan plan1 = TexturePacker::planPack(case1, opts);
        check(plan1.foldedConstants.contains(QStringLiteral("base_metalness"))
                && std::abs(plan1.foldedConstants.value(QStringLiteral("base_metalness")).toDouble() - 0.0) < 1e-6,
            QStringLiteral("PBRM v7: uniform flat-black metalness map auto-folds to scalar 0.0 (zero DDS channels wasted)"));
        check(plan1.outputs.size() == 2
                && plan1.outputs[0].fileName == QLatin1String("VaultSuit_bc_r.dds")
                && plan1.outputs[0].format == TextureWriter::DdsFormat::Bc7Srgb
                && plan1.outputs[1].fileName == QLatin1String("VaultSuit_n.dds")
                && plan1.outputs[1].format == TextureWriter::DdsFormat::Bc5,
            QStringLiteral("PBRM v7: Opaque BaseColor + Roughness packs into VaultSuit_bc_r.dds (BC7 sRGB) + VaultSuit_n.dds (BC5)"));
        check(plan1.bindings.value(QStringLiteral("base_color")).texIndex == 0
                && plan1.bindings.value(QStringLiteral("base_color")).swizzle == QLatin1String("rgb")
                && plan1.bindings.value(QStringLiteral("specular_roughness")).texIndex == 0
                && plan1.bindings.value(QStringLiteral("specular_roughness")).swizzle == QLatin1String("a")
                && plan1.bindings.value(QStringLiteral("geometry_normal")).texIndex == 1
                && plan1.bindings.value(QStringLiteral("geometry_normal")).swizzle == QLatin1String("rg"),
            QStringLiteral("PBRM v7: swizzle bindings map base_color->0.rgb, specular_roughness->0.a, geometry_normal->1.rg"));

        QString packErr;
        int skippedFirst = -1;
        check(TexturePacker::executePack(plan1, case1, opts, {}, nullptr, &skippedFirst, &packErr) && skippedFirst == 0,
            QStringLiteral("PBRM v7: parallel executePack writes DDS files cleanly (skipped=%1): %2").arg(skippedFirst).arg(packErr));
        check(QFileInfo::exists(opts.outputTextureDir + QStringLiteral("/VaultSuit_bc_r.dds"))
                && QFileInfo::exists(opts.outputTextureDir + QStringLiteral("/VaultSuit_n.dds")),
            QStringLiteral("PBRM v7: compiled DDS files exist on disk"));

        // Incremental rebuild + stale cleanup test
        TexturePacker::PackOptions optsIncr = opts;
        for (const auto& out : plan1.outputs)
            optsIncr.previousOutputHashes.insert(out.fileName, out.contentHash);
        const QString staleDds = opts.outputTextureDir + QStringLiteral("/VaultSuit_r_m_ao.dds");
        { QFile f(staleDds); if (f.open(QIODevice::WriteOnly)) f.write("stale"); }
        const TexturePacker::PackPlan plan1Incr = TexturePacker::planPack(case1, optsIncr);
        int skippedSecond = 0;
        QStringList removedStale;
        check(TexturePacker::executePack(plan1Incr, case1, optsIncr,
                {QStringLiteral("VaultSuit_bc_r.dds"), QStringLiteral("VaultSuit_n.dds"), QStringLiteral("VaultSuit_r_m_ao.dds")},
                &removedStale, &skippedSecond, &packErr)
                && skippedSecond == 2 && removedStale.contains(QStringLiteral("VaultSuit_r_m_ao.dds"))
                && !QFileInfo::exists(staleDds),
            QStringLiteral("PBRM v7: incremental compile skips 2/2 unchanged DDS files and removes stale VaultSuit_r_m_ao.dds"));

        // Case 2: Sparse cross-slot merging + resolution bucketing (2-ch 16x16 -> BC5, 1-ch 8x8 -> BC4)
        QImage smallMask(8, 8, QImage::Format_RGBA8888);
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                smallMask.setPixel(x, y, qRgba(50 + x * 20, 200, 200, 255));
        QVector<TexturePacker::PackInput> case2{
            {QStringLiteral("glints_weight"), 1, false, false, 16, 16, {}, QStringLiteral("g"), roughImg},
            {QStringLiteral("thin_film_weight"), 1, false, false, 16, 16, {}, QStringLiteral("a"), roughImg},
            {QStringLiteral("porosity"), 1, false, false, 8, 8, {}, QStringLiteral("r"), smallMask},
        };
        const TexturePacker::PackPlan plan2 = TexturePacker::planPack(case2, opts);
        check(plan2.outputs.size() == 2
                && plan2.outputs[0].fileName == QLatin1String("VaultSuit_gw_tfw.dds")
                && plan2.outputs[0].format == TextureWriter::DdsFormat::Bc5
                && plan2.outputs[1].fileName == QLatin1String("VaultSuit_po.dds")
                && plan2.outputs[1].format == TextureWriter::DdsFormat::Bc4,
            QStringLiteral("PBRM v7: 2 sparse 16x16 masks -> BC5 (_gw_tfw.dds); 1 separate 8x8 mask -> BC4 (_po.dds), never upscaled"));

        // Case 3: Compiled v7 .pbrm save + MaterialDocument::load() round-trip + .pbrmsrc save/load
        Pbr::MaterialDocument v7Src;
        Pbr::TextureSlotState rmaos;
        rmaos.enabled = true;
        rmaos.values = QJsonObject{{QStringLiteral("specular_weight"), 0.85}};
        v7Src.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryRmaos"), rmaos);
        const QString v7Path = directory.filePath(QStringLiteral("VaultSuit_v7.pbrm"));
        check(TexturePacker::saveCompiledV7(v7Path, v7Src, plan1, &packErr),
            QStringLiteral("PBRM v7: saveCompiledV7 writes envelope + JSON: %1").arg(packErr));
        const QJsonObject v7Json = TexturePacker::buildCompiledV7Json(v7Src, plan1);
        check(v7Json.value(QStringLiteral("schemaVersion")).toInt() == 7
                && v7Json.value(QStringLiteral("requirements")).toObject().value(QStringLiteral("standard.openPbrInputs")).toInt() == 1
                && v7Json.value(QStringLiteral("textures")).toArray().size() == 2
                && v7Json.value(QStringLiteral("inputs")).toObject().value(QStringLiteral("specular_roughness")).toObject().value(QStringLiteral("swizzle")).toString() == QLatin1String("a")
                && std::abs(v7Json.value(QStringLiteral("inputs")).toObject().value(QStringLiteral("base_metalness")).toDouble() - 0.0) < 1e-9
                && std::abs(v7Json.value(QStringLiteral("inputs")).toObject().value(QStringLiteral("specular_weight")).toDouble() - 0.85) < 1e-9,
            QStringLiteral("PBRM v7: compiled JSON carries textures[], swizzled bindings, auto-folded constants, and scalar constants"));
        Pbr::MaterialDocument loadedV7;
        check(loadedV7.load(v7Path, &packErr)
                && loadedV7.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryRmaos")).values.value(QStringLiteral("swapR")).toObject().value(QStringLiteral("channel")).toString() == QLatin1String("A"),
            QStringLiteral("PBRM v7: MaterialDocument::load opens compiled v7 .pbrm with live swizzled roughness in swapR=A: %1").arg(packErr));
        const QString srcPath = directory.filePath(QStringLiteral("VaultSuit.pbrmsrc"));
        TexturePacker::SourceCompileTarget target;
        target.baseName = QStringLiteral("VaultSuit");
        target.outputPbrmPath = v7Path;
        check(TexturePacker::saveSourceFile(srcPath, v7Src, target, &packErr),
            QStringLiteral("PBRM v7: .pbrmsrc saves cleanly: %1").arg(packErr));
        Pbr::MaterialDocument loadedSrc;
        check(loadedSrc.load(srcPath, &packErr),
            QStringLiteral("PBRM v7: MaterialDocument::load opens .pbrmsrc cleanly: %1").arg(packErr));

        // Case 4: Grayscale Base Color auto-packs into 1 channel (BC5 with roughness) + swizzle "rrr" + srgb:true
        QImage monoBc(16, 16, QImage::Format_RGBA8888);
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                const int v = 40 + x * 10;
                monoBc.setPixelColor(x, y, QColor(v, v, v, 255));
            }
        const QVector<TexturePacker::PackInput> case4{
            {QStringLiteral("base_color"), 3, true, false, 16, 16, {}, QStringLiteral("rgb"), monoBc},
            {QStringLiteral("specular_roughness"), 1, false, false, 16, 16, {}, QStringLiteral("r"), roughImg},
        };
        const TexturePacker::PackPlan plan4 = TexturePacker::planPack(case4, opts);
        const QJsonObject v7Mono = TexturePacker::buildCompiledV7Json(v7Src, plan4);
        const QJsonObject monoBind = v7Mono.value(QStringLiteral("inputs")).toObject().value(QStringLiteral("base_color")).toObject();
        check(plan4.outputs.size() == 1
                && plan4.outputs[0].format == TextureWriter::DdsFormat::Bc5
                && plan4.outputs[0].fileName == QLatin1String("VaultSuit_bc_r.dds")
                && monoBind.value(QStringLiteral("swizzle")).toString() == QLatin1String("rrr")
                && monoBind.value(QStringLiteral("srgb")).toBool(false),
            QStringLiteral("PBRM v7: grayscale Base Color + Roughness auto-packs into 1 BC5 (_bc_r.dds) with swizzle=rrr, srgb=true"));

        // Case 5: Split Tint Masks 1..2 pack into BC5 (_tm1_tm2.dds); 1 Tint Mask packs into BC4 (_tm1.dds)
        const QVector<TexturePacker::PackInput> case5a{
            {QStringLiteral("tint_mask_1"), 1, false, false, 16, 16, {}, QStringLiteral("r"), roughImg},
        };
        const TexturePacker::PackPlan plan5a = TexturePacker::planPack(case5a, opts);
        check(plan5a.outputs.size() == 1 && plan5a.outputs[0].format == TextureWriter::DdsFormat::Bc4
                && plan5a.outputs[0].fileName == QLatin1String("VaultSuit_tm1.dds"),
            QStringLiteral("PBRM v7: single Tint Mask 1 packs into BC4 (_tm1.dds)"));
        const QVector<TexturePacker::PackInput> case5b{
            {QStringLiteral("tint_mask_1"), 1, false, false, 16, 16, {}, QStringLiteral("r"), roughImg},
            {QStringLiteral("tint_mask_2"), 1, false, false, 16, 16, {}, QStringLiteral("r"), roughImg},
        };
        const TexturePacker::PackPlan plan5b = TexturePacker::planPack(case5b, opts);
        check(plan5b.outputs.size() == 1 && plan5b.outputs[0].format == TextureWriter::DdsFormat::Bc5
                && plan5b.outputs[0].fileName == QLatin1String("VaultSuit_tm1_tm2.dds"),
            QStringLiteral("PBRM v7: 2 Tint Masks pack into BC5 (_tm1_tm2.dds)"));

        // Case 6: 2D OpenEXR & Photoshop PSD decoding + inspect
        {
            // Minimal valid 2x2 uncompressed 8-bit RGB PSD
            QByteArray psd;
            psd.append("8BPS", 4);
            const auto put16 = [&](quint16 v) { psd.append(char(v >> 8)); psd.append(char(v & 0xFF)); };
            const auto put32 = [&](quint32 v) { put16(quint16(v >> 16)); put16(quint16(v & 0xFFFF)); };
            put16(1); put32(0); put16(0); // version 1 + 6 reserved bytes
            put16(3); put32(2); put32(2); put16(8); put16(3); // 3ch, 2x2, 8-bit, RGB
            put32(0); put32(0); put32(0); // empty Color Mode / Image Resources / Layer&Mask
            put16(0); // Raw compression
            psd.append(QByteArray(4, char(200))); // R plane
            psd.append(QByteArray(4, char(100))); // G plane
            psd.append(QByteArray(4, char(50)));  // B plane
            const QString psdPath = directory.filePath(QStringLiteral("test_rgb.psd"));
            QFile pf(psdPath);
            if (pf.open(QIODevice::WriteOnly)) { pf.write(psd); pf.close(); }
            const QImage psdImg = TextureImage::load(psdPath);
            const TextureImage::Diagnostics psdInfo = TextureImage::inspect(psdPath);
            check(!psdImg.isNull() && psdImg.width() == 2 && psdImg.height() == 2
                    && psdImg.pixelColor(0, 0) == QColor(200, 100, 50, 255)
                    && psdInfo.valid && psdInfo.format == QLatin1String("PSD"),
                QStringLiteral("TextureImage: decodes & inspects Photoshop .psd files cleanly"));

            // Minimal valid 2x2 OpenEXR via tinyexr
            const QString exrPath = directory.filePath(QStringLiteral("test_2d.exr"));
            float exrPixels[2 * 2 * 4];
            for (int i = 0; i < 4; ++i) {
                exrPixels[i * 4 + 0] = 0.5f; exrPixels[i * 4 + 1] = 0.25f;
                exrPixels[i * 4 + 2] = 1.0f; exrPixels[i * 4 + 3] = 1.0f;
            }
            const char* exrErr = nullptr;
            const int savedExr = SaveEXR(exrPixels, 2, 2, 4, 0, exrPath.toUtf8().constData(), &exrErr);
            if (exrErr) FreeEXRErrorMessage(exrErr);
            const QImage exrImg = (savedExr == TINYEXR_SUCCESS) ? TextureImage::load(exrPath) : QImage();
            const TextureImage::Diagnostics exrInfo = (savedExr == TINYEXR_SUCCESS) ? TextureImage::inspect(exrPath) : TextureImage::Diagnostics{};
            check(!exrImg.isNull() && exrImg.width() == 2 && exrImg.height() == 2
                    && std::abs(exrImg.pixelColor(0, 0).red() - 128) <= 1
                    && exrInfo.valid && exrInfo.format == QLatin1String("EXR"),
                QStringLiteral("TextureImage: decodes & inspects 2D OpenEXR .exr files cleanly"));
        }
    }

    // Round-trip audit: Compile v7 -> loadCompiledV7Json -> decompileToSource -> loadSourceFile -> recompile
    {
        QTemporaryDir rtDir;
        if (rtDir.isValid()) {
            const QString srcTexDir = rtDir.filePath(QStringLiteral("src_tex"));
            const QString compDir = rtDir.filePath(QStringLiteral("comp"));
            const QString decompDir = rtDir.filePath(QStringLiteral("decomp"));
            const QString recompDir = rtDir.filePath(QStringLiteral("recomp"));
            QDir().mkpath(srcTexDir);
            QDir().mkpath(compDir);
            QDir().mkpath(decompDir);
            QDir().mkpath(recompDir);

            auto makeGradPng = [&](const QString& name, bool color, int seed) -> QString {
                QImage img(16, 16, QImage::Format_RGBA8888);
                for (int y = 0; y < 16; ++y) {
                    uchar* row = img.scanLine(y);
                    for (int x = 0; x < 16; ++x) {
                        const uchar v = uchar((x * 13 + y * 17 + seed * 37) % 256);
                        if (color) {
                            row[x * 4 + 0] = v;
                            row[x * 4 + 1] = uchar((v + 71) % 256);
                            row[x * 4 + 2] = uchar((v + 153) % 256);
                        } else {
                            row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = v;
                        }
                        row[x * 4 + 3] = 255;
                    }
                }
                const QString p = QDir(srcTexDir).filePath(name);
                img.save(p, "PNG");
                return p;
            };

            Pbr::MaterialDocument orig;
            orig.setShaderMode(Pbr::ShaderMode::StandardSurface);
            orig.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Alpha Test"));
            auto setSlot = [&](const QString& slotKey, const QString& path, const QJsonObject& vals) {
                Pbr::TextureSlotState s = orig.textureSlot(QStringLiteral("UV0"), slotKey);
                s.enabled = true;
                s.path = path;
                for (auto it = vals.constBegin(); it != vals.constEnd(); ++it)
                    s.values.insert(it.key(), it.value());
                orig.setTextureSlot(QStringLiteral("UV0"), slotKey, s);
            };
            const QString bcP = makeGradPng(QStringLiteral("bc.png"), true, 1);
            const QString opP = makeGradPng(QStringLiteral("op.png"), false, 2);
            const QString nP = makeGradPng(QStringLiteral("n.png"), true, 3);
            const QString curvP = makeGradPng(QStringLiteral("curv.png"), false, 4);
            const QString rP = makeGradPng(QStringLiteral("r.png"), false, 5);
            const QString emcP = makeGradPng(QStringLiteral("emc.png"), true, 6);
            const QString emmP = makeGradPng(QStringLiteral("emm.png"), false, 7);
            const QString cwP = makeGradPng(QStringLiteral("cw.png"), false, 8);
            const QString sscP = makeGradPng(QStringLiteral("ssc.png"), true, 9);
            const QString sswP = makeGradPng(QStringLiteral("ssw.png"), false, 10);
            const QString tm1P = makeGradPng(QStringLiteral("tm1.png"), false, 11);
            const QString rimP = makeGradPng(QStringLiteral("rim.png"), false, 12);

            setSlot(QStringLiteral("primaryBaseColor"), bcP, {
                {QStringLiteral("base_color_override"), false},
                {QStringLiteral("geometry_opacity_override"), false},
                {QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), opP}, {QStringLiteral("channel"), QStringLiteral("R")}}},
            });
            setSlot(QStringLiteral("primaryNormal"), nP, {
                {QStringLiteral("geometry_normal_override"), false},
                {QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("Curvature")},
                {QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), curvP}, {QStringLiteral("channel"), QStringLiteral("R")}}},
            });
            setSlot(QStringLiteral("primaryRmaos"), QString(), {
                {QStringLiteral("specular_roughness_override"), false},
                {QStringLiteral("base_metalness_enabled"), false},
                {QStringLiteral("ambient_occlusion_enabled"), false},
                {QStringLiteral("swapR"), QJsonObject{{QStringLiteral("path"), rP}, {QStringLiteral("channel"), QStringLiteral("R")}}},
            });
            setSlot(QStringLiteral("primaryEmissive"), emcP, {
                {QStringLiteral("emission_color_override"), false},
                {QStringLiteral("emission_mask_override"), false},
                {QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), emmP}, {QStringLiteral("channel"), QStringLiteral("R")}}},
            });
            setSlot(QStringLiteral("primaryCoat"), QString(), {
                {QStringLiteral("coat_weight_override"), false},
                {QStringLiteral("geometry_coat_normal_enabled"), false},
                {QStringLiteral("coat_roughness_enabled"), false},
                {QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), cwP}, {QStringLiteral("channel"), QStringLiteral("R")}}},
            });
            setSlot(QStringLiteral("primarySubsurface"), sscP, {
                {QStringLiteral("subsurface_color_override"), false},
                {QStringLiteral("subsurface_weight_override"), false},
                {QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), sswP}, {QStringLiteral("channel"), QStringLiteral("R")}}},
            });
            setSlot(QStringLiteral("primaryTintMask"), QString(), {
                {QStringLiteral("swapR"), QJsonObject{{QStringLiteral("path"), tm1P}, {QStringLiteral("channel"), QStringLiteral("R")}}},
            });
            setSlot(QStringLiteral("primaryFresnelRim"), QString(), {
                {QStringLiteral("fresnel_rim_mask_override"), false},
                {QStringLiteral("swapR"), QJsonObject{{QStringLiteral("path"), rimP}, {QStringLiteral("channel"), QStringLiteral("R")}}},
            });

            const auto ins1 = TexturePacker::extractInputsFromDocument(orig, srcTexDir);
            TexturePacker::PackOptions opts1;
            opts1.baseName = QStringLiteral("RTMat");
            opts1.outputTextureDir = compDir;
            opts1.relativeTexturePrefix = QStringLiteral("RT/");
            opts1.opaqueBaseColor = false;
            const auto plan1 = TexturePacker::planPack(ins1, opts1);
            QString err;
            const QString pbrm1Path = QDir(compDir).filePath(QStringLiteral("RTMat.pbrm"));
            check(TexturePacker::executePack(plan1, ins1, opts1, &err),
                  QStringLiteral("ROUNDTRIP: initial executePack succeeds: ") + err);
            check(TexturePacker::saveCompiledV7(pbrm1Path, orig, plan1, &err),
                  QStringLiteral("ROUNDTRIP: initial saveCompiledV7 succeeds: ") + err);

            Pbr::MaterialDocument loadedV7;
            check(loadedV7.load(pbrm1Path, &err),
                  QStringLiteral("ROUNDTRIP: load compiled v7 .pbrm succeeds: ") + err);

            // Decompile using compDir as texture root (since relativeTexturePrefix = "RT/", mirror RT/ under compDir/RT or resolve directly)
            const QString rtTexRoot = rtDir.filePath(QStringLiteral("tex_root"));
            QDir().mkpath(QDir(rtTexRoot).filePath(QStringLiteral("RT")));
            for (const auto& out : plan1.outputs)
                QFile::copy(QDir(compDir).filePath(out.fileName), QDir(rtTexRoot).filePath(QStringLiteral("RT/") + out.fileName));

            QString decompSrcPath;
            int extractedCount = 0;
            check(TexturePacker::decompileToSource(loadedV7, rtTexRoot, decompDir, QStringLiteral("RTMat"),
                                                   &decompSrcPath, &extractedCount, &err),
                  QStringLiteral("ROUNDTRIP: decompileToSource succeeds: ") + err);
            check(extractedCount >= 12,
                  QStringLiteral("ROUNDTRIP: decompileToSource extracted all 12 inputs (got %1)").arg(extractedCount));

            Pbr::MaterialDocument reloadedSrc;
            TexturePacker::SourceCompileTarget dummyTarget;
            check(TexturePacker::loadSourceFile(decompSrcPath, &reloadedSrc, &dummyTarget, &err),
                  QStringLiteral("ROUNDTRIP: loadSourceFile on decompiled .pbrmsrc succeeds: ") + err);
            const auto ins2 = TexturePacker::extractInputsFromDocument(reloadedSrc, decompDir);
            QSet<QString> params1, params2;
            for (const auto& i : ins1) params1.insert(i.paramName);
            for (const auto& i : ins2) params2.insert(i.paramName);
            check(params1 == params2,
                  QStringLiteral("ROUNDTRIP: recompiled input set matches original (%1 vs %2)")
                      .arg(params2.size()).arg(params1.size()));

            // Verify native TGA decoder (uncompressed 32-bit BGRA + RLE 24-bit BGR + 8-bit gray)
            auto writeTga = [&](const QString& fname, const QByteArray& bytes) {
                QFile tf(QDir(srcTexDir).filePath(fname));
                if (tf.open(QIODevice::WriteOnly))
                    tf.write(bytes);
                return tf.fileName();
            };
            // Uncompressed 2x2 32-bit BGRA top-origin
            QByteArray tga32(18 + 4 * 4, '\0');
            tga32[2] = 2; tga32[12] = 2; tga32[14] = 2; tga32[16] = 32; tga32[17] = 0x20;
            // Pixel 0: B=10, G=20, R=200, A=255
            tga32[18] = 10; tga32[19] = 20; tga32[20] = char(200); tga32[21] = char(255);
            const QImage imgTga32 = TextureImage::load(writeTga(QStringLiteral("test32.tga"), tga32), srcTexDir, &err);
            check(!imgTga32.isNull() && imgTga32.width() == 2 && imgTga32.height() == 2
                      && qRed(imgTga32.pixel(0, 0)) == 200 && qBlue(imgTga32.pixel(0, 0)) == 10,
                  QStringLiteral("TGA: native decoder decodes uncompressed 32-bit BGRA accurately: ") + err);
            // Uncompressed 2x2 8-bit grayscale
            QByteArray tga8(18 + 4, '\0');
            tga8[2] = 3; tga8[12] = 2; tga8[14] = 2; tga8[16] = 8; tga8[17] = 0x20;
            tga8[18] = char(180);
            const QImage imgTga8 = TextureImage::load(writeTga(QStringLiteral("test8.tga"), tga8), srcTexDir, &err);
            check(!imgTga8.isNull() && qRed(imgTga8.pixel(0, 0)) == 180,
                  QStringLiteral("TGA: native decoder decodes 8-bit grayscale TGA accurately: ") + err);
        }
    }

    // ---- BGSM / BGEM v2 binary + .bgsmsrc / .bgemsrc JSON round-trip ----
    {
        Bgsm::Material origBgsm;
        origBgsm.kind = Bgsm::Kind::Bgsm;
        origBgsm.version = 2;
        origBgsm.uScale = 2.5f;
        origBgsm.vScale = 1.25f;
        origBgsm.alpha = 0.85f;
        origBgsm.blendMode = Bgsm::AlphaBlendMode::Standard;
        origBgsm.alphaTest = true;
        origBgsm.alphaTestRef = 96;
        origBgsm.twoSided = true;
        origBgsm.diffuseTexture = QStringLiteral("Actors/Test/Test_d.dds");
        origBgsm.normalTexture = QStringLiteral("Actors/Test/Test_n.dds");
        origBgsm.smoothSpecTexture = QStringLiteral("Actors/Test/Test_s.dds");
        origBgsm.envmapTexture = QStringLiteral("Shared/Cubemaps/Chrome_e.dds");
        origBgsm.glowTexture = QStringLiteral("Actors/Test/Test_g.dds");
        origBgsm.specularEnabled = true;
        origBgsm.specularColor = QVector3D(0.9f, 0.7f, 0.5f);
        origBgsm.specularMult = 1.75f;
        origBgsm.smoothness = 0.65f;
        origBgsm.fresnelPower = 4.5f;
        origBgsm.emitEnabled = true;
        origBgsm.emittanceColor = QVector3D(0.2f, 0.8f, 1.0f);
        origBgsm.emittanceMult = 2.25f;
        origBgsm.opacitySource = QStringLiteral("src/test_opacity.png");
        origBgsm.smoothnessSource = QStringLiteral("src/test_smoothness.png");
        origBgsm.specularMaskSource = QStringLiteral("src/test_specular_mask.png");

        const QByteArray binBytes = Bgsm::writeBinary(origBgsm);
        Bgsm::Material readBin;
        QString bgsmErr;
        check(Bgsm::read(binBytes, &readBin, &bgsmErr),
              QStringLiteral("BGSM: binary writeBinary -> read round-trip succeeds: ") + bgsmErr);
        check(readBin.kind == Bgsm::Kind::Bgsm && readBin.version == 2
                  && qAbs(readBin.uScale - 2.5f) < 1e-4f && qAbs(readBin.alpha - 0.85f) < 1e-4f
                  && readBin.blendMode == Bgsm::AlphaBlendMode::Standard
                  && readBin.alphaTest && readBin.alphaTestRef == 96 && readBin.twoSided
                  && readBin.diffuseTexture == origBgsm.diffuseTexture
                  && readBin.smoothSpecTexture == origBgsm.smoothSpecTexture
                  && readBin.specularEnabled && qAbs(readBin.smoothness - 0.65f) < 1e-4f
                  && readBin.emitEnabled && qAbs(readBin.emittanceMult - 2.25f) < 1e-4f,
              QStringLiteral("BGSM: binary round-trip preserves all core fields and textures"));

        const QByteArray jsonBytes = Bgsm::writeJson(origBgsm);
        Bgsm::Material readJson;
        check(Bgsm::read(jsonBytes, &readJson, &bgsmErr),
              QStringLiteral("BGSM: JSON writeJson -> read round-trip succeeds: ") + bgsmErr);
        check(readJson.opacitySource == origBgsm.opacitySource
                  && readJson.smoothnessSource == origBgsm.smoothnessSource
                  && readJson.specularMaskSource == origBgsm.specularMaskSource,
              QStringLiteral("BGSM: JSON round-trip preserves unpacked _editorSource channels"));

        Bgsm::Material origBgem;
        origBgem.kind = Bgsm::Kind::Bgem;
        origBgem.version = 2;
        origBgem.baseTexture = QStringLiteral("Effects/Test/Plasma_d.dds");
        origBgem.normalTexture = QStringLiteral("Effects/Test/Plasma_n.dds");
        origBgem.baseColor = QVector3D(0.4f, 0.9f, 0.3f);
        origBgem.baseColorScale = 3.0f;
        origBgem.falloffEnabled = true;
        origBgem.falloffStartAngle = 0.2f;
        origBgem.falloffStopAngle = 0.9f;
        origBgem.softEnabled = true;
        origBgem.softDepth = 42.0f;
        const QByteArray bgemBin = Bgsm::writeBinary(origBgem);
        Bgsm::Material readBgem;
        check(Bgsm::read(bgemBin, &readBgem, &bgsmErr),
              QStringLiteral("BGEM: binary writeBinary -> read round-trip succeeds: ") + bgsmErr);
        check(readBgem.kind == Bgsm::Kind::Bgem && readBgem.baseTexture == origBgem.baseTexture
                  && qAbs(readBgem.baseColorScale - 3.0f) < 1e-4f
                  && readBgem.falloffEnabled && readBgem.softEnabled && qAbs(readBgem.softDepth - 42.0f) < 1e-4f,
              QStringLiteral("BGEM: binary round-trip preserves effect fields and textures"));
    }

    QTextStream(stdout) << "Failures: " << failures << Qt::endl;
    return failures == 0 ? 0 : 1;
}
