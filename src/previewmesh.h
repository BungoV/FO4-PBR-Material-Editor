#pragma once

#include <QMatrix4x4>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>

struct PreviewVertex {
    QVector3D position;
    QVector3D normal;
    QVector4D tangent;
    QVector2D uv0;
    QVector2D uv1;
    QVector4D color{1, 1, 1, 1};
};

struct PreviewSubmesh {
    QString name;
    int firstIndex = 0;
    int indexCount = 0;
    // FO4 NIF shape surface (loadStaticNif): the shader's material path
    // (.bgsm/.bgem), its texture set slots, and the NiAlphaProperty test.
    QString materialPath;
    QString diffuseTexture;
    QString normalTexture;
    QString glowTexture;
    QString envmapTexture;
    QString envmapMaskTexture;
    QString smoothSpecTexture;
    QString greyscaleTexture;
    QVector3D origin{0.0f, 0.0f, 0.0f};
    QVector3D emissiveColor{0.0f, 0.0f, 0.0f};
    QVector3D specularColor{1.0f, 1.0f, 1.0f};
    float emissiveMult = 0.0f;
    float alpha = 1.0f;
    float smoothness = 1.0f;
    float specularMult = 1.0f;
    float envMapScale = 1.0f;
    float uOffset = 0.0f;
    float vOffset = 0.0f;
    float uScale = 1.0f;
    float vScale = 1.0f;
    quint32 shaderBlockRef = 0xFFFFFFFFu;
    bool shaderIsEffect = false;
    bool hasEmbeddedMaterial = false;
    bool alphaTest = false;
    bool alphaBlend = false;
    int alphaThreshold = 128;
    bool twoSided = false;
    bool specularEnabled = true;
    bool environmentMapping = false;
    bool emitEnabled = false;
    bool zBufferWrite = true;
    bool zBufferTest = true;
};

struct PreviewMesh {
    QVector<PreviewVertex> vertices;
    QVector<quint32> indices;
    QVector<PreviewSubmesh> submeshes;
    QString sourcePath;
    QStringList diagnostics;
    bool hasUv1 = false;
    bool generatedNormals = false;
    bool generatedTangents = false;
    float radius = 1.0f;

    bool isValid() const { return !vertices.isEmpty() && indices.size() >= 3; }
};

namespace PreviewMeshes {

enum class PlaneOrientation { XY, XZ, YZ };

PreviewMesh plane(PlaneOrientation orientation = PlaneOrientation::XY, bool twoSided = true, float aspectRatio = 1.0f);
PreviewMesh planeGrid(PlaneOrientation orientation = PlaneOrientation::XY, int subdivisions = 64, float aspectRatio = 1.0f);
PreviewMesh cube();
PreviewMesh beveledCube(float bevel = 0.12f, int segments = 8);
PreviewMesh sphere(int segments = 128, int rings = 64);
void normalizeAndCenter(PreviewMesh& mesh);
void generateMissingNormals(PreviewMesh& mesh);
void generateTangents(PreviewMesh& mesh, int uvSet = 0);
PreviewMesh loadStaticFbx(const QString& path, QString* error = nullptr);
struct NifShaderPatch {
    quint32 shaderBlockRef = 0xFFFFFFFFu;
    bool isEffectShader = false;
    QString newMaterialPath;
};

PreviewMesh loadStaticNif(const QString& path, QString* error = nullptr);
QVector<PreviewSubmesh> scanNifEmbeddedMaterials(const QString& nifPath, QString* error = nullptr);
bool patchNifShaderMaterialPaths(const QString& nifPath, const QVector<NifShaderPatch>& patches,
                                 const QString& outNifPath, QString* error = nullptr);
bool patchNifShaderMaterialPath(const QString& nifPath, quint32 shaderBlockRef, bool isEffectShader,
                                const QString& newMaterialPath, const QString& outNifPath, QString* error = nullptr);
PreviewMesh loadStaticObj(const QString& path, QString* error = nullptr);
PreviewMesh loadStaticGltf(const QString& path, QString* error = nullptr);
PreviewMesh loadStaticMesh(const QString& path, QString* error = nullptr);
bool isSupportedMeshExtension(const QString& path);

} // namespace PreviewMeshes
