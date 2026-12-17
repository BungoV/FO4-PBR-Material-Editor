#include "mcpserver.h"

#include "clicommands.h"
#include "materialdocument.h"
#include "previewmesh.h"
#include "textureimage.h"
#include "texturepacker.h"
#include "vkcontext.h"
#include "vkpreviewrenderer.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMatrix4x4>
#include <QProcess>
#include <QTextStream>
#include <QVector3D>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>

namespace PbrmMcp {
namespace {

QJsonObject textContent(const QString& text)
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("text")},
        {QStringLiteral("text"), text}
    };
}

QJsonObject toolOk(const QJsonObject& payload)
{
    return QJsonObject{
        {QStringLiteral("content"), QJsonArray{textContent(QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Indented)))}},
        {QStringLiteral("isError"), false}
    };
}

QJsonObject toolError(const QString& message)
{
    return QJsonObject{
        {QStringLiteral("content"), QJsonArray{textContent(message)}},
        {QStringLiteral("isError"), true}
    };
}

QJsonObject makeTool(const QString& name, const QString& description, const QJsonObject& properties, const QStringList& required = {})
{
    QJsonArray req;
    for (const QString& r : required) req.append(r);
    return QJsonObject{
        {QStringLiteral("name"), name},
        {QStringLiteral("description"), description},
        {QStringLiteral("inputSchema"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"), properties},
            {QStringLiteral("required"), req}
        }}
    };
}

QJsonObject prop(const QString& type, const QString& description)
{
    return QJsonObject{{QStringLiteral("type"), type}, {QStringLiteral("description"), description}};
}

QJsonArray toolList()
{
    QJsonArray list;
    list.append(makeTool(QStringLiteral("pbrm_read_material"),
        QStringLiteral("Read a .pbrm material file and return its full OpenPBR JSON document."),
        QJsonObject{{QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Absolute path to the .pbrm file."))}},
        {QStringLiteral("path")}));

    list.append(makeTool(QStringLiteral("pbrm_create_material"),
        QStringLiteral("Create a new OpenPBR v7 .pbrm material file."),
        QJsonObject{
            {QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Output .pbrm path."))},
            {QStringLiteral("shader"), prop(QStringLiteral("string"), QStringLiteral("Shader family (Standard, Glass, Hair, Eye, Water, Landscape, Unlit Effect, Simple Lit Effect, Physically Lit Effect, Advanced). Default: Standard."))},
            {QStringLiteral("geometry_thin_walled"), prop(QStringLiteral("boolean"), QStringLiteral("OpenPBR geometry_thin_walled flag (default false)."))}
        },
        {QStringLiteral("path")}));

    list.append(makeTool(QStringLiteral("pbrm_set_slot_value"),
        QStringLiteral("Update enabled/path/OpenPBR values on a texture slot of a .pbrm material and save it."),
        QJsonObject{
            {QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Absolute path to the .pbrm file."))},
            {QStringLiteral("uvSet"), prop(QStringLiteral("string"), QStringLiteral("UV set: UV0 (default), UV1, UV2, or Landscape."))},
            {QStringLiteral("slot"), prop(QStringLiteral("string"), QStringLiteral("Slot key, e.g. primaryBaseColor, primaryRmaos, primaryNormal, primaryClearcoat, primarySurfaceEffects, primarySubsurface, primaryEmissive."))},
            {QStringLiteral("enabled"), prop(QStringLiteral("boolean"), QStringLiteral("Optional: enable or disable the slot."))},
            {QStringLiteral("texturePath"), prop(QStringLiteral("string"), QStringLiteral("Optional: set texture path on the slot."))},
            {QStringLiteral("values"), prop(QStringLiteral("object"), QStringLiteral("Optional: map of OpenPBR key -> value to merge into slot.values (null removes a key)."))}
        },
        {QStringLiteral("path"), QStringLiteral("slot")}));

    list.append(makeTool(QStringLiteral("pbrm_set_setting"),
        QStringLiteral("Set a material setting under settings/<group>/<key> and save."),
        QJsonObject{
            {QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Absolute path to the .pbrm file."))},
            {QStringLiteral("group"), prop(QStringLiteral("string"), QStringLiteral("Settings group, e.g. Transparency/Composition or Shading/Core."))},
            {QStringLiteral("key"), prop(QStringLiteral("string"), QStringLiteral("Setting key name."))},
            {QStringLiteral("value"), QJsonObject{{QStringLiteral("description"), QStringLiteral("JSON value (string, number, or boolean).")}}}
        },
        {QStringLiteral("path"), QStringLiteral("group"), QStringLiteral("key"), QStringLiteral("value")}));

    list.append(makeTool(QStringLiteral("pbrm_set_thin_walled"),
        QStringLiteral("Set root geometry_thin_walled on a .pbrm material and save."),
        QJsonObject{
            {QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Absolute path to the .pbrm file."))},
            {QStringLiteral("geometry_thin_walled"), prop(QStringLiteral("boolean"), QStringLiteral("Whether the surface is thin-walled."))}
        },
        {QStringLiteral("path"), QStringLiteral("geometry_thin_walled")}));

    list.append(makeTool(QStringLiteral("pbrm_validate"),
        QStringLiteral("Validate a .pbrm file or folder and return structured diagnostics."),
        QJsonObject{
            {QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Path to a .pbrm file or directory."))},
            {QStringLiteral("textureRoot"), prop(QStringLiteral("string"), QStringLiteral("Optional texture root directory."))}
        },
        {QStringLiteral("path")}));

    list.append(makeTool(QStringLiteral("pbrm_render_preview"),
        QStringLiteral("Render a .pbrm material headlessly on the Vulkan 1.2 GPU (raster or hardware RTX Ray Query path tracing) to a PNG image."),
        QJsonObject{
            {QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Absolute path to the .pbrm file."))},
            {QStringLiteral("outPng"), prop(QStringLiteral("string"), QStringLiteral("Output PNG file path."))},
            {QStringLiteral("size"), prop(QStringLiteral("integer"), QStringLiteral("Image width and height in pixels (default 512)."))},
            {QStringLiteral("shape"), prop(QStringLiteral("string"), QStringLiteral("Preview shape: sphere (default), cube, or plane."))},
            {QStringLiteral("textureRoot"), prop(QStringLiteral("string"), QStringLiteral("Optional texture root folder."))},
            {QStringLiteral("pathTraced"), prop(QStringLiteral("boolean"), QStringLiteral("Use hardware Vulkan Ray Query path tracing (default false)."))},
            {QStringLiteral("samples"), prop(QStringLiteral("integer"), QStringLiteral("Samples per pixel when pathTraced is true (default 32, max 256)."))}
        },
        {QStringLiteral("path"), QStringLiteral("outPng")}));

    list.append(makeTool(QStringLiteral("pbrm_run_cli"),
        QStringLiteral("Run any pbrm.exe CLI verb (validate, inspect, pack, compile, decompile, decompile-mod, bake-ao, repair-paths, copy-slot, disable-slot, set-subsurface, export-json, material-info, etc.)."),
        QJsonObject{
            {QStringLiteral("verb"), prop(QStringLiteral("string"), QStringLiteral("CLI verb name."))},
            {QStringLiteral("args"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("array")},
                {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                {QStringLiteral("description"), QStringLiteral("Arguments passed after the verb.")}
            }}
        },
        {QStringLiteral("verb")}));

    list.append(makeTool(QStringLiteral("pbrm_launch_editor"),
        QStringLiteral("Launch the PBRM Editor GUI application on the user's desktop, optionally opening a specific .pbrm or .pbrmsrc file."),
        QJsonObject{
            {QStringLiteral("path"), prop(QStringLiteral("string"), QStringLiteral("Optional: absolute path to a .pbrm or .pbrmsrc file to open on launch."))}
        },
        {}));

    list.append(makeTool(QStringLiteral("pbrm_editor_state"),
        QStringLiteral("Query the live running PBRM Editor GUI state (open tabs, active file, modified flag, read-only state, current page, workspace folder, preview readiness)."),
        QJsonObject{},
        {}));

    list.append(makeTool(QStringLiteral("pbrm_editor_action"),
        QStringLiteral("Execute a live action in the running PBRM Editor GUI. Supported cmd values: open_file, new_tab, switch_tab, close_tab, save, set_workspace, switch_page, compile, compile_as, decompile, set_slot_value, set_setting, set_preview, inspect_texture, return_to_3d, open_dialog, close_editor."),
        QJsonObject{
            {QStringLiteral("cmd"), prop(QStringLiteral("string"), QStringLiteral("Live command name."))},
            {QStringLiteral("args"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}, {QStringLiteral("description"), QStringLiteral("Optional JSON object of arguments for the command.")}}}
        },
        {QStringLiteral("cmd")}));

    list.append(makeTool(QStringLiteral("pbrm_editor_screenshot"),
        QStringLiteral("Capture a live PNG screenshot of the running PBRM Editor GUI window (or just the 3D Vulkan preview viewport)."),
        QJsonObject{
            {QStringLiteral("outPng"), prop(QStringLiteral("string"), QStringLiteral("Output PNG file path."))},
            {QStringLiteral("viewportOnly"), prop(QStringLiteral("boolean"), QStringLiteral("If true, capture only the 3D preview viewport instead of the full window (default false)."))}
        },
        {QStringLiteral("outPng")}));

    return list;
}

QJsonObject renderMaterialToPng(const QString& pbrmPath, const QString& outPng, int size,
                                const QString& shapeName, const QString& textureRoot,
                                bool pathTraced, int samples)
{
    Pbr::MaterialDocument doc;
    QString error;
    if (!doc.load(pbrmPath, &error))
        return toolError(QStringLiteral("Failed to load material: %1").arg(error));

    static std::unique_ptr<VkPreviewRenderer> s_renderer;
    if (!s_renderer) {
        s_renderer = std::make_unique<VkPreviewRenderer>();
        if (!s_renderer->initialize(&error)) {
            s_renderer.reset();
            return toolError(QStringLiteral("Vulkan initialization failed: %1").arg(error));
        }
    }

    const QString shape = shapeName.trimmed().toLower();
    if (shape == QLatin1String("cube")) s_renderer->setMesh(PreviewMeshes::cube());
    else if (shape == QLatin1String("plane")) s_renderer->setMesh(PreviewMeshes::plane());
    else s_renderer->setMesh(PreviewMeshes::sphere());

    const auto slot = [&](const QString& suffix) {
        return doc.textureSlot(QStringLiteral("UV0"), QStringLiteral("primary") + suffix);
    };
    const auto loadSlotImg = [&](const Pbr::TextureSlotState& s) -> QImage {
        if (!s.enabled || s.path.trimmed().isEmpty()) return {};
        return TextureImage::load(s.path, textureRoot, nullptr);
    };

    const auto baseSlot = slot(QStringLiteral("BaseColor"));
    const auto normalSlot = slot(QStringLiteral("Normal"));
    const auto rmaosSlot = slot(QStringLiteral("Rmaos"));
    const auto emissiveSlot = slot(QStringLiteral("Emissive"));
    const auto specSlot = slot(QStringLiteral("SpecularColor"));
    const auto coatSlot = slot(QStringLiteral("Clearcoat"));
    const auto fxSlot = slot(QStringLiteral("SurfaceEffects"));
    const auto sssSlot = slot(QStringLiteral("Subsurface"));
    const auto sssParamsSlot = slot(QStringLiteral("SubsurfaceParams"));

    const QImage baseImg = loadSlotImg(baseSlot);
    const QImage normalImg = loadSlotImg(normalSlot);
    const QImage rmaosImg = loadSlotImg(rmaosSlot);
    const QImage emissiveImg = loadSlotImg(emissiveSlot);

    const QColor baseCol(baseSlot.values.value(QStringLiteral("base_color")).toString(QStringLiteral("#FFFFFF")));
    const QColor baseTint(baseSlot.values.value(QStringLiteral("base_color_tint")).toString(QStringLiteral("#FFFFFF")));
    const QColor normalCol(normalSlot.values.value(QStringLiteral("geometry_normal")).toString(QStringLiteral("#8080FF")));
    const QColor emissiveCol(emissiveSlot.values.value(QStringLiteral("emission_color")).toString(QStringLiteral("#FFFFFF")));
    const QColor specCol(specSlot.values.value(QStringLiteral("specular_color")).toString(QStringLiteral("#FFFFFF")));

    const float rough = float(rmaosSlot.values.value(QStringLiteral("specular_roughness")).toDouble(0.5));
    const float metal = float(rmaosSlot.values.value(QStringLiteral("base_metalness")).toDouble(0.0));
    const float ao = float(rmaosSlot.values.value(QStringLiteral("ambient_occlusion")).toDouble(1.0));
    const float specW = float(rmaosSlot.values.value(QStringLiteral("specular_weight")).toDouble(1.0));

    s_renderer->setTextures(
        baseImg, baseCol,
        normalImg, normalCol,
        rmaosImg, QColor::fromRgbF(rough, metal, ao, specW),
        emissiveImg, emissiveCol,
        QImage(), specCol);

    VkPreviewRenderer::RenderParams p{};
    p.width = std::clamp(size, 64, 2048);
    p.height = p.width;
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
    const QVector3D lightDir = QVector3D(0.577f, 0.577f, 0.577f).normalized();
    lightView.lookAt(lightDir * 6.0f, QVector3D(0, 0, 0), QVector3D(0, 1, 0));
    lightProj.ortho(-5.2f, 5.2f, -5.2f, 5.2f, 0.1f, 12.0f);
    p.lightViewProj = lightProj * lightView;

    p.uniforms.uCameraPos[0] = 0.0f; p.uniforms.uCameraPos[1] = 0.35f; p.uniforms.uCameraPos[2] = 3.0f; p.uniforms.uCameraPos[3] = 0.0f;
    p.uniforms.uKeyDirIntensity[0] = lightDir.x(); p.uniforms.uKeyDirIntensity[1] = lightDir.y(); p.uniforms.uKeyDirIntensity[2] = lightDir.z(); p.uniforms.uKeyDirIntensity[3] = 4.0f;
    p.uniforms.uKeyColor[0] = 1.0f; p.uniforms.uKeyColor[1] = 0.98f; p.uniforms.uKeyColor[2] = 0.95f; p.uniforms.uKeyColor[3] = 1.0f;
    p.uniforms.uEnvParams[2] = 0.75f; p.uniforms.uEnvParams[3] = 1.0f;

    p.uniforms.uBaseColorWeight[0] = float(baseCol.redF());
    p.uniforms.uBaseColorWeight[1] = float(baseCol.greenF());
    p.uniforms.uBaseColorWeight[2] = float(baseCol.blueF());
    p.uniforms.uBaseColorWeight[3] = float(baseSlot.values.value(QStringLiteral("base_weight")).toDouble(1.0));
    p.uniforms.uBaseTintOpacity[0] = float(baseTint.redF());
    p.uniforms.uBaseTintOpacity[1] = float(baseTint.greenF());
    p.uniforms.uBaseTintOpacity[2] = float(baseTint.blueF());
    p.uniforms.uBaseTintOpacity[3] = float(baseSlot.values.value(QStringLiteral("geometry_opacity")).toDouble(1.0));

    p.uniforms.uRmaosFallback[0] = rough;
    p.uniforms.uRmaosFallback[1] = metal;
    p.uniforms.uRmaosFallback[2] = ao;
    p.uniforms.uRmaosFallback[3] = specW;

    p.uniforms.uSpecColorIor[0] = float(specCol.redF());
    p.uniforms.uSpecColorIor[1] = float(specCol.greenF());
    p.uniforms.uSpecColorIor[2] = float(specCol.blueF());
    p.uniforms.uSpecColorIor[3] = float(specSlot.values.value(QStringLiteral("specular_ior")).toDouble(1.5));

    p.uniforms.uEmissiveColorLum[0] = float(emissiveCol.redF());
    p.uniforms.uEmissiveColorLum[1] = float(emissiveCol.greenF());
    p.uniforms.uEmissiveColorLum[2] = float(emissiveCol.blueF());
    p.uniforms.uEmissiveColorLum[3] = emissiveSlot.enabled ? float(emissiveSlot.values.value(QStringLiteral("emission_luminance")).toDouble(0.0) / 100.0) : 0.0f;

    const QColor coatCol(coatSlot.values.value(QStringLiteral("coat_color")).toString(QStringLiteral("#FFFFFF")));
    p.uniforms.uCoatParams[0] = coatSlot.enabled ? float(coatSlot.values.value(QStringLiteral("coat_weight")).toDouble(1.0)) : 0.0f;
    p.uniforms.uCoatParams[1] = float(coatSlot.values.value(QStringLiteral("coat_roughness")).toDouble(0.0));
    p.uniforms.uCoatParams[2] = float(coatSlot.values.value(QStringLiteral("coat_ior")).toDouble(1.6));
    p.uniforms.uCoatParams[3] = float(coatSlot.values.value(QStringLiteral("coat_darkening")).toDouble(1.0));
    p.uniforms.uCoatColorAbs[0] = float(coatCol.redF());
    p.uniforms.uCoatColorAbs[1] = float(coatCol.greenF());
    p.uniforms.uCoatColorAbs[2] = float(coatCol.blueF());
    p.uniforms.uCoatColorAbs[3] = float(coatSlot.values.value(QStringLiteral("coat_absorption")).toDouble(1.0));

    const QColor fuzzCol(fxSlot.values.value(QStringLiteral("fuzz_color")).toString(QStringLiteral("#FFFFFF")));
    p.uniforms.uFuzzColorRough[0] = float(fuzzCol.redF());
    p.uniforms.uFuzzColorRough[1] = float(fuzzCol.greenF());
    p.uniforms.uFuzzColorRough[2] = float(fuzzCol.blueF());
    p.uniforms.uFuzzColorRough[3] = float(fxSlot.values.value(QStringLiteral("fuzz_roughness")).toDouble(0.5));
    p.uniforms.uFilmFuzzWeights[0] = fxSlot.enabled ? float(fxSlot.values.value(QStringLiteral("fuzz_weight")).toDouble(0.0)) : 0.0f;
    p.uniforms.uFilmFuzzWeights[1] = fxSlot.enabled ? float(fxSlot.values.value(QStringLiteral("thin_film_weight")).toDouble(0.0)) : 0.0f;
    p.uniforms.uFilmFuzzWeights[2] = float(fxSlot.values.value(QStringLiteral("thin_film_thickness")).toDouble(0.5));
    p.uniforms.uFilmFuzzWeights[3] = float(fxSlot.values.value(QStringLiteral("thin_film_ior")).toDouble(1.4));

    const QColor sssCol(sssSlot.values.value(QStringLiteral("subsurface_color")).toString(QStringLiteral("#FFFFFF")));
    p.uniforms.uSubsurfaceColorW[0] = float(sssCol.redF());
    p.uniforms.uSubsurfaceColorW[1] = float(sssCol.greenF());
    p.uniforms.uSubsurfaceColorW[2] = float(sssCol.blueF());
    p.uniforms.uSubsurfaceColorW[3] = sssSlot.enabled ? float(sssSlot.values.value(QStringLiteral("subsurface_weight")).toDouble(1.0)) : 0.0f;
    p.uniforms.uSubsurfaceParams[0] = (doc.thinWalled() && sssSlot.enabled) ? 1.0f : 0.0f;
    p.uniforms.uSubsurfaceParams[1] = sssParamsSlot.enabled ? float(sssParamsSlot.values.value(QStringLiteral("subsurface_scatter_anisotropy")).toDouble(0.0)) : 0.0f;
    p.uniforms.uSubsurfaceParams[2] = float(baseSlot.values.value(QStringLiteral("base_diffuse_roughness")).toDouble(0.0));
    p.uniforms.uSubsurfaceParams[3] = float(normalSlot.values.value(QStringLiteral("geometry_normal_strength")).toDouble(1.0));

    p.uniforms.uFlags0[0] = (!baseImg.isNull() && !baseSlot.values.value(QStringLiteral("base_color_override")).toBool(false)) ? 1.0f : 0.0f;
    p.uniforms.uFlags0[1] = (!normalImg.isNull() && !normalSlot.values.value(QStringLiteral("geometry_normal_override")).toBool(false)) ? 1.0f : 0.0f;
    p.uniforms.uFlags0[2] = !rmaosImg.isNull() ? 1.0f : 0.0f;
    p.uniforms.uFlags0[3] = !emissiveImg.isNull() ? 1.0f : 0.0f;

    QImage frame;
    const bool useRt = pathTraced && s_renderer->supportsRayQuery();
    if (useRt) {
        const int spp = std::clamp(samples, 1, 256);
        for (int s = 0; s < spp; ++s) {
            frame = s_renderer->renderPathTracedFrame(p, s, 4);
            if (frame.isNull()) break;
        }
    } else {
        frame = s_renderer->renderFrame(p);
    }
    if (frame.isNull())
        return toolError(QStringLiteral("Vulkan render returned empty image."));
    QDir().mkpath(QFileInfo(outPng).absolutePath());
    if (!frame.save(outPng))
        return toolError(QStringLiteral("Failed to write preview PNG: %1").arg(outPng));

    return toolOk(QJsonObject{
        {QStringLiteral("outPng"), outPng},
        {QStringLiteral("width"), frame.width()},
        {QStringLiteral("height"), frame.height()},
        {QStringLiteral("gpu"), VkContext::shared().deviceName()},
        {QStringLiteral("rayQuerySupported"), VkContext::shared().supportsRayQuery()},
        {QStringLiteral("mode"), useRt ? QStringLiteral("vulkan-ray-query") : QStringLiteral("vulkan-raster")}
    });
}

QJsonObject dispatchTool(const QString& name, const QJsonObject& args)
{
    if (name == QLatin1String("pbrm_read_material")) {
        const QString path = args.value(QStringLiteral("path")).toString();
        Pbr::MaterialDocument doc;
        QString error;
        if (!doc.load(path, &error)) return toolError(error);
        return toolOk(doc.toJson());
    }
    if (name == QLatin1String("pbrm_create_material")) {
        const QString path = args.value(QStringLiteral("path")).toString();
        Pbr::MaterialDocument doc;
        const QString shader = args.value(QStringLiteral("shader")).toString(QStringLiteral("Standard"));
        doc.setShaderMode(Pbr::shaderModeFromName(shader));
        if (args.contains(QStringLiteral("geometry_thin_walled")))
            doc.setThinWalled(args.value(QStringLiteral("geometry_thin_walled")).toBool(false));
        QDir().mkpath(QFileInfo(path).absolutePath());
        QString error;
        if (path.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) {
            TexturePacker::SourceCompileTarget srcTarget;
            if (!TexturePacker::saveSourceFile(path, doc, srcTarget, &error)) return toolError(error);
        } else {
            if (!doc.save(path, &error)) return toolError(error);
        }
        return toolOk(QJsonObject{{QStringLiteral("saved"), path}, {QStringLiteral("document"), doc.toJson()}});
    }
    auto isCompiledV7Envelope = [](const QString& path) -> bool {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return false;
        const QByteArray hdr = f.read(8);
        if (hdr.size() < 8 || hdr.left(4) != "PBRM") return false;
        quint32 ver = 0;
        std::memcpy(&ver, hdr.constData() + 4, 4);
        return ver >= 7u;
    };
    auto loadAnyMaterial = [](const QString& path, Pbr::MaterialDocument* doc, TexturePacker::SourceCompileTarget* srcTarget, bool* isSrc, QString* error) -> bool {
        *isSrc = path.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
        return *isSrc
            ? TexturePacker::loadSourceFile(path, doc, srcTarget, error)
            : doc->load(path, error);
    };
    auto saveAnyMaterial = [isCompiledV7Envelope](const QString& path, const Pbr::MaterialDocument& doc, const TexturePacker::SourceCompileTarget& srcTarget, bool isSrc, QString* error) -> bool {
        if (isSrc)
            return TexturePacker::saveSourceFile(path, doc, srcTarget, error);
        if (isCompiledV7Envelope(path)) {
            if (error) *error = QStringLiteral("Refusing to overwrite compiled v7 .pbrm in place; edit the .pbrmsrc source and recompile instead.");
            return false;
        }
        return doc.save(path, error);
    };
    if (name == QLatin1String("pbrm_set_slot_value")) {
        const QString path = args.value(QStringLiteral("path")).toString();
        const QString uvSet = args.value(QStringLiteral("uvSet")).toString(QStringLiteral("UV0"));
        const QString slot = args.value(QStringLiteral("slot")).toString();
        if (path.isEmpty() || uvSet.isEmpty() || slot.isEmpty())
            return toolError(QStringLiteral("Missing required argument(s): path, uvSet, and slot must be non-empty."));
        Pbr::MaterialDocument doc;
        TexturePacker::SourceCompileTarget srcTarget;
        bool isSrc = false;
        QString error;
        if (!loadAnyMaterial(path, &doc, &srcTarget, &isSrc, &error)) return toolError(error);
        Pbr::TextureSlotState state = doc.textureSlot(uvSet, slot);
        if (args.contains(QStringLiteral("enabled"))) state.enabled = args.value(QStringLiteral("enabled")).toBool();
        if (args.contains(QStringLiteral("texturePath"))) state.path = args.value(QStringLiteral("texturePath")).toString();
        if (args.contains(QStringLiteral("values")) && args.value(QStringLiteral("values")).isObject()) {
            const QJsonObject vals = args.value(QStringLiteral("values")).toObject();
            for (auto it = vals.constBegin(); it != vals.constEnd(); ++it) {
                if (it.value().isNull()) state.values.remove(it.key());
                else state.values.insert(it.key(), it.value());
            }
        }
        doc.setTextureSlot(uvSet, slot, state);
        if (!saveAnyMaterial(path, doc, srcTarget, isSrc, &error)) return toolError(error);
        return toolOk(QJsonObject{{QStringLiteral("saved"), path}, {QStringLiteral("slot"), state.toJson()}});
    }
    if (name == QLatin1String("pbrm_set_setting")) {
        const QString path = args.value(QStringLiteral("path")).toString();
        const QString group = args.value(QStringLiteral("group")).toString();
        const QString key = args.value(QStringLiteral("key")).toString();
        if (path.isEmpty() || group.isEmpty() || key.isEmpty() || !args.contains(QStringLiteral("value")))
            return toolError(QStringLiteral("Missing required argument(s): path, group, key, and value are required."));
        Pbr::MaterialDocument doc;
        TexturePacker::SourceCompileTarget srcTarget;
        bool isSrc = false;
        QString error;
        if (!loadAnyMaterial(path, &doc, &srcTarget, &isSrc, &error)) return toolError(error);
        doc.setSetting(group, key, args.value(QStringLiteral("value")));
        if (!saveAnyMaterial(path, doc, srcTarget, isSrc, &error)) return toolError(error);
        return toolOk(QJsonObject{{QStringLiteral("saved"), path}, {QStringLiteral("group"), group}, {QStringLiteral("key"), key}, {QStringLiteral("value"), args.value(QStringLiteral("value"))}});
    }
    if (name == QLatin1String("pbrm_set_thin_walled")) {
        const QString path = args.value(QStringLiteral("path")).toString();
        if (path.isEmpty() || !args.contains(QStringLiteral("geometry_thin_walled")))
            return toolError(QStringLiteral("Missing required argument(s): path and geometry_thin_walled are required."));
        Pbr::MaterialDocument doc;
        TexturePacker::SourceCompileTarget srcTarget;
        bool isSrc = false;
        QString error;
        if (!loadAnyMaterial(path, &doc, &srcTarget, &isSrc, &error)) return toolError(error);
        doc.setThinWalled(args.value(QStringLiteral("geometry_thin_walled")).toBool(false));
        if (!saveAnyMaterial(path, doc, srcTarget, isSrc, &error)) return toolError(error);
        return toolOk(QJsonObject{{QStringLiteral("saved"), path}, {QStringLiteral("geometry_thin_walled"), doc.thinWalled()}});
    }
    if (name == QLatin1String("pbrm_validate")) {
        const QString path = args.value(QStringLiteral("path")).toString();
        if (path.isEmpty())
            return toolError(QStringLiteral("Missing required argument: path."));
        QStringList cliArgs;
        cliArgs << QStringLiteral("validate") << QStringLiteral("--json");
        const QString texRoot = args.value(QStringLiteral("textureRoot")).toString();
        if (!texRoot.isEmpty()) cliArgs << QStringLiteral("--texture-root") << texRoot;
        cliArgs << path;
        QProcess proc;
        proc.start(QCoreApplication::applicationFilePath(), cliArgs);
        if (!proc.waitForFinished(60000)) {
            proc.kill();
            proc.waitForFinished(5000);
            return toolError(QStringLiteral("pbrm validate timed out after 60s."));
        }
        const QByteArray out = proc.readAllStandardOutput();
        const QByteArray err = proc.readAllStandardError();
        if (proc.exitStatus() != QProcess::NormalExit) {
            return toolError(QStringLiteral("pbrm validate crashed: %1").arg(QString::fromUtf8(err)));
        }
        const QJsonDocument parsed = QJsonDocument::fromJson(out);
        if (parsed.isObject()) return toolOk(parsed.object());
        if (proc.exitCode() != 0) {
            return toolError(QStringLiteral("pbrm validate failed (exit %1): %2").arg(proc.exitCode()).arg(QString::fromUtf8(err.isEmpty() ? out : err)));
        }
        return toolOk(QJsonObject{{QStringLiteral("exitCode"), proc.exitCode()}, {QStringLiteral("stdout"), QString::fromUtf8(out)}, {QStringLiteral("stderr"), QString::fromUtf8(err)}});
    }
    if (name == QLatin1String("pbrm_render_preview")) {
        return renderMaterialToPng(
            args.value(QStringLiteral("path")).toString(),
            args.value(QStringLiteral("outPng")).toString(),
            args.value(QStringLiteral("size")).toInt(512),
            args.value(QStringLiteral("shape")).toString(QStringLiteral("sphere")),
            args.value(QStringLiteral("textureRoot")).toString(),
            args.value(QStringLiteral("pathTraced")).toBool(false),
            args.value(QStringLiteral("samples")).toInt(32));
    }
    if (name == QLatin1String("pbrm_run_cli")) {
        const QString verb = args.value(QStringLiteral("verb")).toString();
        if (verb.isEmpty() || verb == QLatin1String("mcp"))
            return toolError(QStringLiteral("Invalid verb."));
        QStringList cliArgs{verb};
        for (const QJsonValue& v : args.value(QStringLiteral("args")).toArray())
            cliArgs << v.toString();
        QProcess proc;
        proc.start(QCoreApplication::applicationFilePath(), cliArgs);
        proc.waitForFinished(120000);
        return toolOk(QJsonObject{
            {QStringLiteral("exitCode"), proc.exitCode()},
            {QStringLiteral("stdout"), QString::fromUtf8(proc.readAllStandardOutput())},
            {QStringLiteral("stderr"), QString::fromUtf8(proc.readAllStandardError())}
        });
    }
    if (name == QLatin1String("pbrm_launch_editor")) {
        const QString appDir = QCoreApplication::applicationDirPath();
        const QString editorExe = QDir(appDir).filePath(QStringLiteral("PBRM Editor.exe"));
        if (!QFileInfo::exists(editorExe))
            return toolError(QStringLiteral("PBRM Editor.exe not found next to pbrm.exe: %1").arg(editorExe));
        QStringList launchArgs;
        const QString filePath = args.value(QStringLiteral("path")).toString().trimmed();
        if (!filePath.isEmpty())
            launchArgs << filePath;
        qint64 pid = 0;
        if (!QProcess::startDetached(editorExe, launchArgs, appDir, &pid))
            return toolError(QStringLiteral("Failed to launch %1").arg(editorExe));
        return toolOk(QJsonObject{
            {QStringLiteral("launched"), true},
            {QStringLiteral("exe"), QDir::toNativeSeparators(editorExe)},
            {QStringLiteral("pid"), pid}
        });
    }
    auto sendLiveIpc = [](const QString& cmd, const QJsonObject& ipcArgs) -> QJsonObject {
        QLocalSocket sock;
        sock.connectToServer(QStringLiteral("PBRM_Editor_Live_IPC"));
        if (!sock.waitForConnected(2000))
            return toolError(QStringLiteral("PBRM Editor GUI is not running (could not connect to live IPC pipe PBRM_Editor_Live_IPC). Call pbrm_launch_editor first."));
        QByteArray payload = QJsonDocument(QJsonObject{
            {QStringLiteral("cmd"), cmd},
            {QStringLiteral("args"), ipcArgs}
        }).toJson(QJsonDocument::Compact);
        payload.append('\n');
        sock.write(payload);
        if (!sock.waitForBytesWritten(3000))
            return toolError(QStringLiteral("Timed out sending command to PBRM Editor GUI."));
        QByteArray resp;
        while (!resp.contains('\n')) {
            if (!sock.waitForReadyRead(15000))
                return toolError(QStringLiteral("Timed out waiting for response from PBRM Editor GUI."));
            resp.append(sock.readAll());
        }
        const int nl = resp.indexOf('\n');
        const QJsonDocument doc = QJsonDocument::fromJson(resp.left(nl));
        if (!doc.isObject())
            return toolError(QStringLiteral("Invalid JSON response from PBRM Editor GUI."));
        const QJsonObject obj = doc.object();
        if (!obj.value(QStringLiteral("ok")).toBool(false))
            return toolError(obj.value(QStringLiteral("error")).toString(QStringLiteral("Live IPC command failed.")));
        return toolOk(obj);
    };
    if (name == QLatin1String("pbrm_editor_state"))
        return sendLiveIpc(QStringLiteral("state"), QJsonObject{});
    if (name == QLatin1String("pbrm_editor_action")) {
        const QString cmd = args.value(QStringLiteral("cmd")).toString().trimmed();
        if (cmd.isEmpty())
            return toolError(QStringLiteral("Missing 'cmd'."));
        return sendLiveIpc(cmd, args.value(QStringLiteral("args")).toObject());
    }
    if (name == QLatin1String("pbrm_editor_screenshot")) {
        const QString outPng = args.value(QStringLiteral("outPng")).toString().trimmed();
        if (outPng.isEmpty())
            return toolError(QStringLiteral("Missing 'outPng'."));
        return sendLiveIpc(QStringLiteral("screenshot"), QJsonObject{
            {QStringLiteral("outPng"), outPng},
            {QStringLiteral("viewportOnly"), args.value(QStringLiteral("viewportOnly")).toBool(false)}
        });
    }
    return toolError(QStringLiteral("Unknown tool: %1").arg(name));
}

void writeResponse(const QJsonObject& obj)
{
    const QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    std::cout.write(line.constData(), std::streamsize(line.size()));
    std::cout.put('\n');
    std::cout.flush();
}

} // namespace

int runServer()
{
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        QJsonParseError parseErr{};
        const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(line), &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QJsonValue::Null},
                {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), -32700}, {QStringLiteral("message"), QStringLiteral("Parse error")}}}
            });
            continue;
        }
        const QJsonObject req = doc.object();
        const QString method = req.value(QStringLiteral("method")).toString();
        const bool hasId = req.contains(QStringLiteral("id"));
        const QJsonValue id = req.value(QStringLiteral("id"));

        if (method == QLatin1String("notifications/initialized") || !hasId)
            continue;

        if (method == QLatin1String("initialize")) {
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), id},
                {QStringLiteral("result"), QJsonObject{
                    {QStringLiteral("protocolVersion"), QStringLiteral("2024-11-05")},
                    {QStringLiteral("capabilities"), QJsonObject{{QStringLiteral("tools"), QJsonObject{}}}},
                    {QStringLiteral("serverInfo"), QJsonObject{
                        {QStringLiteral("name"), QStringLiteral("pbrm-editor")},
                        {QStringLiteral("version"), QStringLiteral("0.6.2")}
                    }}
                }}
            });
            continue;
        }

        if (method == QLatin1String("ping")) {
            writeResponse(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id}, {QStringLiteral("result"), QJsonObject{}}});
            continue;
        }

        if (method == QLatin1String("tools/list")) {
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), id},
                {QStringLiteral("result"), QJsonObject{{QStringLiteral("tools"), toolList()}}}
            });
            continue;
        }

        if (method == QLatin1String("tools/call")) {
            const QJsonObject params = req.value(QStringLiteral("params")).toObject();
            const QString toolName = params.value(QStringLiteral("name")).toString();
            const QJsonObject toolArgs = params.value(QStringLiteral("arguments")).toObject();
            writeResponse(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), id},
                {QStringLiteral("result"), dispatchTool(toolName, toolArgs)}
            });
            continue;
        }

        writeResponse(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), id},
            {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), -32601}, {QStringLiteral("message"), QStringLiteral("Method not found: %1").arg(method)}}}
        });
    }
    return 0;
}

} // namespace PbrmMcp
