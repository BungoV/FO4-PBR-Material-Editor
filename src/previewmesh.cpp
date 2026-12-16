#include "previewmesh.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuaternion>
#include <QtEndian>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

#ifdef PBRM_HAS_UFBX
#include "../third_party/ufbx/ufbx.h"
#endif

namespace {

constexpr float Pi = 3.14159265358979323846f;

PreviewVertex vertex(const QVector3D& p, const QVector3D& n, const QVector2D& uv)
{
    return {p, n, QVector4D(1, 0, 0, 1), uv, uv, QVector4D(1, 1, 1, 1)};
}

struct NifReader {
    const QByteArray& data;
    qsizetype offset = 0;
    bool valid = true;

    bool take(qsizetype count) { if (!valid || count < 0 || offset + count > data.size()) { valid=false; return false; } offset+=count; return true; }
    quint8 u8() { if (!take(1)) return 0; return quint8(data[offset-1]); }
    quint16 u16() { if (!take(2)) return 0; return qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(data.constData()+offset-2)); }
    quint32 u32() { if (!take(4)) return 0; return qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(data.constData()+offset-4)); }
    quint64 u64() { if (!take(8)) return 0; return qFromLittleEndian<quint64>(reinterpret_cast<const uchar*>(data.constData()+offset-8)); }
    float f32() { return std::bit_cast<float>(u32()); }
    QString bytes(quint32 count) { if (count > quint32(std::numeric_limits<int>::max()) || !take(count)) return {}; return QString::fromLatin1(data.constData()+offset-count,int(count)); }
    QString sized() { return bytes(u32()); }
    QString shortString() { return bytes(u8()); }
};

float halfFloat(const char* source)
{
    const quint16 h=qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(source));
    const quint32 sign=quint32(h&0x8000u)<<16u,exponent=(h>>10u)&0x1fu,mantissa=h&0x3ffu;
    quint32 result=0;
    if(exponent==0){
        if(mantissa==0)result=sign;
        else { quint32 m=mantissa,e=113;while((m&0x400u)==0){m<<=1u;--e;}result=sign|(e<<23u)|((m&0x3ffu)<<13u); }
    }else if(exponent==31)result=sign|0x7f800000u|(mantissa<<13u);
    else result=sign|((exponent+112u)<<23u)|(mantissa<<13u);
    return std::bit_cast<float>(result);
}

float littleFloat(const char* source)
{
    const quint32 bits=qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(source));
    return std::bit_cast<float>(bits);
}

QVector3D decodeByteVector(const char* source)
{
    return QVector3D((quint8(source[0])/127.5f)-1.0f,(quint8(source[1])/127.5f)-1.0f,(quint8(source[2])/127.5f)-1.0f).normalized();
}

QVector3D gameToPreview(const QVector3D& value) { return QVector3D(value.x(),value.z(),-value.y()); }

void addQuad(PreviewMesh& mesh, const QVector3D& a, const QVector3D& b, const QVector3D& c,
    const QVector3D& d, const QVector3D& normal)
{
    const quint32 first = static_cast<quint32>(mesh.vertices.size());
    mesh.vertices << vertex(a, normal, {0, 1}) << vertex(b, normal, {1, 1})
                  << vertex(c, normal, {1, 0}) << vertex(d, normal, {0, 0});
    mesh.indices << first << first + 1 << first + 2 << first << first + 2 << first + 3;
}

QVector2D uvFor(const PreviewVertex& value, int uvSet)
{
    return uvSet == 1 ? value.uv1 : value.uv0;
}

} // namespace

namespace PreviewMeshes {

PreviewMesh plane(PlaneOrientation orientation, bool twoSided, float aspectRatio)
{
    // OpenGL already renders both windings when culling is disabled, and the
    // preview shader flips back-face normals with gl_FrontFacing. Duplicating
    // this quad at the same coordinates only creates competing depth samples.
    (void)twoSided;
    const float hx = std::clamp(aspectRatio, 0.25f, 4.0f);
    PreviewMesh mesh;
    QVector3D a(-hx, -1, 0), b(hx, -1, 0), c(hx, 1, 0), d(-hx, 1, 0), n(0, 0, 1);
    if (orientation == PlaneOrientation::XZ) {
        a = {-hx, 0, -1}; b = {hx, 0, -1}; c = {hx, 0, 1}; d = {-hx, 0, 1}; n = {0, 1, 0};
    } else if (orientation == PlaneOrientation::YZ) {
        a = {0, -1, hx}; b = {0, -1, -hx}; c = {0, 1, -hx}; d = {0, 1, hx}; n = {1, 0, 0};
    }
    addQuad(mesh, a, b, c, d, n);
    mesh.submeshes.push_back({QStringLiteral("Plane"), 0, int(mesh.indices.size())});
    mesh.radius = std::sqrt(hx * hx + 1.0f);
    generateTangents(mesh);
    return mesh;
}

PreviewMesh planeGrid(PlaneOrientation orientation, int subdivisions, float aspectRatio)
{
    PreviewMesh mesh;
    subdivisions = std::clamp(subdivisions, 2, 256);
    const float hx = std::clamp(aspectRatio, 0.25f, 4.0f);
    const int row = subdivisions + 1;
    mesh.vertices.reserve(row * row);
    mesh.indices.reserve(subdivisions * subdivisions * 6);
    for (int y = 0; y <= subdivisions; ++y) {
        const float v = float(y) / float(subdivisions);
        for (int x = 0; x <= subdivisions; ++x) {
            const float u = float(x) / float(subdivisions);
            QVector3D p((2.0f * u - 1.0f) * hx, 2.0f * v - 1.0f, 0.0f), n(0, 0, 1);
            if (orientation == PlaneOrientation::XZ) {
                p = QVector3D((2.0f * u - 1.0f) * hx, 0.0f, 2.0f * v - 1.0f); n = QVector3D(0, 1, 0);
            } else if (orientation == PlaneOrientation::YZ) {
                p = QVector3D(0.0f, 2.0f * v - 1.0f, (1.0f - 2.0f * u) * hx); n = QVector3D(1, 0, 0);
            }
            mesh.vertices.push_back(vertex(p, n, QVector2D(u, 1.0f - v)));
        }
    }
    for (int y = 0; y < subdivisions; ++y) for (int x = 0; x < subdivisions; ++x) {
        const quint32 a = quint32(y * row + x), b = a + 1, d = quint32((y + 1) * row + x), c = d + 1;
        mesh.indices << a << b << c << a << c << d;
    }
    mesh.submeshes.push_back({QStringLiteral("Displaced Plane"), 0, int(mesh.indices.size())});
    mesh.radius = std::sqrt(hx * hx + 1.0f);
    generateTangents(mesh);
    return mesh;
}

PreviewMesh cube()
{
    PreviewMesh mesh;
    addQuad(mesh, {-1,-1, 1}, { 1,-1, 1}, { 1, 1, 1}, {-1, 1, 1}, { 0, 0, 1});
    addQuad(mesh, { 1,-1,-1}, {-1,-1,-1}, {-1, 1,-1}, { 1, 1,-1}, { 0, 0,-1});
    addQuad(mesh, { 1,-1, 1}, { 1,-1,-1}, { 1, 1,-1}, { 1, 1, 1}, { 1, 0, 0});
    addQuad(mesh, {-1,-1,-1}, {-1,-1, 1}, {-1, 1, 1}, {-1, 1,-1}, {-1, 0, 0});
    addQuad(mesh, {-1, 1, 1}, { 1, 1, 1}, { 1, 1,-1}, {-1, 1,-1}, { 0, 1, 0});
    addQuad(mesh, {-1,-1,-1}, { 1,-1,-1}, { 1,-1, 1}, {-1,-1, 1}, { 0,-1, 0});
    mesh.submeshes.push_back({QStringLiteral("Cube"), 0, int(mesh.indices.size())});
    mesh.radius = std::sqrt(3.0f);
    generateTangents(mesh);
    return mesh;
}

PreviewMesh beveledCube(float bevel, int segments)
{
    const float r = std::clamp(bevel, 0.0f, 1.0f);
    if (r <= 1e-4f) {
        PreviewMesh m = cube();
        if (!m.submeshes.isEmpty()) m.submeshes[0].name = QStringLiteral("Cube");
        return m;
    }
    segments = std::clamp(segments, 2, 16);
    const float inner = 1.0f - r;

    // Build 1D sample coordinates in [-1, 1] with angular density along both bevel fillets.
    QVector<float> coords;
    coords.reserve(2 * segments + 2);
    for (int i = 0; i <= segments; ++i) {
        const float t = float(i) / float(segments); // 0 at outer edge (-1), 1 at fillet start (-inner)
        const float angle = (1.0f - t) * (Pi * 0.25f);
        const float c = -inner - r * std::tan(angle);
        coords.push_back(std::clamp(c, -1.0f, -inner));
    }
    if (inner > 1e-4f) {
        // Mirror for positive half (skip duplicate 0 when inner == 0)
        for (int i = segments; i >= 0; --i) {
            coords.push_back(-coords[i]);
        }
    } else {
        for (int i = segments - 1; i >= 0; --i) {
            coords.push_back(-coords[i]);
        }
    }

    const int n = coords.size();
    PreviewMesh mesh;
    mesh.vertices.reserve(6 * n * n);
    mesh.indices.reserve(6 * (n - 1) * (n - 1) * 6);

    struct FaceBasis { QVector3D u, v, w; };
    const FaceBasis faces[6] = {
        { { 1, 0, 0}, { 0, 1, 0}, { 0, 0, 1} }, // +Z
        { {-1, 0, 0}, { 0, 1, 0}, { 0, 0,-1} }, // -Z
        { { 0, 0,-1}, { 0, 1, 0}, { 1, 0, 0} }, // +X
        { { 0, 0, 1}, { 0, 1, 0}, {-1, 0, 0} }, // -X
        { { 1, 0, 0}, { 0, 0,-1}, { 0, 1, 0} }, // +Y
        { { 1, 0, 0}, { 0, 0, 1}, { 0,-1, 0} }, // -Y
    };

    for (const auto& f : faces) {
        const quint32 base = quint32(mesh.vertices.size());
        for (int iy = 0; iy < n; ++iy) {
            const float sy = coords[iy];
            for (int ix = 0; ix < n; ++ix) {
                const float sx = coords[ix];
                const QVector3D pCube = f.u * sx + f.v * sy + f.w;
                const QVector3D core(
                    std::clamp(pCube.x(), -inner, inner),
                    std::clamp(pCube.y(), -inner, inner),
                    std::clamp(pCube.z(), -inner, inner));
                const QVector3D d = pCube - core;
                QVector3D nrm = f.w;
                QVector3D pos = pCube;
                if (d.lengthSquared() > 1e-10f) {
                    nrm = d.normalized();
                    pos = core + nrm * r;
                }
                const QVector2D uv(sx * 0.5f + 0.5f, 1.0f - (sy * 0.5f + 0.5f));
                mesh.vertices.push_back(vertex(pos, nrm, uv));
            }
        }
        for (int iy = 0; iy < n - 1; ++iy) {
            for (int ix = 0; ix < n - 1; ++ix) {
                const quint32 a = base + quint32(iy * n + ix);
                const quint32 b = a + 1;
                const quint32 d = base + quint32((iy + 1) * n + ix);
                const quint32 c = d + 1;
                mesh.indices << a << b << c << a << c << d;
            }
        }
    }
    mesh.submeshes.push_back({QStringLiteral("Cube"), 0, int(mesh.indices.size())});
    mesh.radius = std::sqrt(3.0f) * inner + r;
    generateTangents(mesh);
    return mesh;
}

PreviewMesh sphere(int segments, int rings)
{
    PreviewMesh mesh;
    segments = std::max(segments, 8); rings = std::max(rings, 4);
    for (int y = 0; y <= rings; ++y) {
        const float v = float(y) / float(rings);
        const float phi = v * Pi;
        for (int x = 0; x <= segments; ++x) {
            const float u = float(x) / float(segments);
            const float theta = u * 2.0f * Pi;
            QVector3D n(std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta));
            PreviewVertex out = vertex(n, n, {u, v});
            out.tangent = QVector4D(-std::sin(theta), 0, std::cos(theta), 1);
            mesh.vertices.push_back(out);
        }
    }
    for (int y = 0; y < rings; ++y) for (int x = 0; x < segments; ++x) {
        const quint32 a = y * (segments + 1) + x;
        const quint32 b = a + segments + 1;
        // Keep the winding consistent with the authored outward vertex normals.
        // The old inward winding was hidden while culling was disabled, but
        // exposed the back hemisphere as a dark "hole" once material-sidedness
        // began controlling GL back-face culling.
        // Alternate the quad diagonal checkerboard-style: one consistent
        // diagonal biases the normal-interpolation error directionally, which
        // glossy shading reveals as pole-centred spokes on the sphere.
        if ((x + y) & 1)
            mesh.indices << a << a + 1 << b << a + 1 << b + 1 << b;
        else
            mesh.indices << a << a + 1 << b + 1 << a << b + 1 << b;
    }
    mesh.submeshes.push_back({QStringLiteral("Sphere"), 0, int(mesh.indices.size())});
    mesh.radius = 1.0f;
    return mesh;
}

void normalizeAndCenter(PreviewMesh& mesh)
{
    if (mesh.vertices.isEmpty()) return;
    QVector3D minimum(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    QVector3D maximum(-minimum.x(), -minimum.y(), -minimum.z());
    for (const auto& v : mesh.vertices) {
        minimum.setX(std::min(minimum.x(), v.position.x())); minimum.setY(std::min(minimum.y(), v.position.y())); minimum.setZ(std::min(minimum.z(), v.position.z()));
        maximum.setX(std::max(maximum.x(), v.position.x())); maximum.setY(std::max(maximum.y(), v.position.y())); maximum.setZ(std::max(maximum.z(), v.position.z()));
    }
    const QVector3D center = (minimum + maximum) * 0.5f;
    float radius = 0.0f;
    for (const auto& v : mesh.vertices) radius = std::max(radius, (v.position - center).length());
    const float scale = radius > 1.0e-6f ? 1.0f / radius : 1.0f;
    for (auto& v : mesh.vertices) v.position = (v.position - center) * scale;
    for (auto& sm : mesh.submeshes) sm.origin = (sm.origin - center) * scale;
    mesh.radius = 1.0f;
    mesh.diagnostics << QStringLiteral("Centered and normalized to a unit-radius preview mesh.");
}

void generateMissingNormals(PreviewMesh& mesh)
{
    bool missing = false;
    for (const auto& v : mesh.vertices) if (v.normal.lengthSquared() < 1.0e-8f) { missing = true; break; }
    if (!missing) return;
    QVector<QVector3D> accumulated(mesh.vertices.size(), QVector3D());
    for (int i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const quint32 ia = mesh.indices[i], ib = mesh.indices[i + 1], ic = mesh.indices[i + 2];
        if (ia >= quint32(mesh.vertices.size()) || ib >= quint32(mesh.vertices.size()) || ic >= quint32(mesh.vertices.size())) continue;
        const QVector3D n = QVector3D::crossProduct(mesh.vertices[ib].position - mesh.vertices[ia].position,
            mesh.vertices[ic].position - mesh.vertices[ia].position);
        accumulated[int(ia)] += n; accumulated[int(ib)] += n; accumulated[int(ic)] += n;
    }
    for (int i = 0; i < mesh.vertices.size(); ++i) if (mesh.vertices[i].normal.lengthSquared() < 1.0e-8f)
        mesh.vertices[i].normal = accumulated[i].lengthSquared() > 1.0e-8f ? accumulated[i].normalized() : QVector3D(0, 1, 0);
    mesh.generatedNormals = true;
    mesh.diagnostics << QStringLiteral("Missing normals were generated.");
}

void generateTangents(PreviewMesh& mesh, int uvSet)
{
    if (mesh.vertices.isEmpty()) return;
    QVector<QVector3D> tangents(mesh.vertices.size(), QVector3D());
    QVector<QVector3D> bitangents(mesh.vertices.size(), QVector3D());
    for (int i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const int ia = int(mesh.indices[i]), ib = int(mesh.indices[i + 1]), ic = int(mesh.indices[i + 2]);
        if (ia < 0 || ib < 0 || ic < 0 || ia >= mesh.vertices.size() || ib >= mesh.vertices.size() || ic >= mesh.vertices.size()) continue;
        const QVector3D e1 = mesh.vertices[ib].position - mesh.vertices[ia].position;
        const QVector3D e2 = mesh.vertices[ic].position - mesh.vertices[ia].position;
        const QVector2D d1 = uvFor(mesh.vertices[ib], uvSet) - uvFor(mesh.vertices[ia], uvSet);
        const QVector2D d2 = uvFor(mesh.vertices[ic], uvSet) - uvFor(mesh.vertices[ia], uvSet);
        const float determinant = d1.x() * d2.y() - d1.y() * d2.x();
        if (std::abs(determinant) < 1.0e-8f) continue;
        const float r = 1.0f / determinant;
        const QVector3D t = (e1 * d2.y() - e2 * d1.y()) * r;
        const QVector3D b = (e2 * d1.x() - e1 * d2.x()) * r;
        tangents[ia] += t; tangents[ib] += t; tangents[ic] += t;
        bitangents[ia] += b; bitangents[ib] += b; bitangents[ic] += b;
    }
    for (int i = 0; i < mesh.vertices.size(); ++i) {
        const QVector3D n = mesh.vertices[i].normal.normalized();
        QVector3D t = tangents[i] - n * QVector3D::dotProduct(n, tangents[i]);
        if (t.lengthSquared() < 1.0e-8f) t = QVector3D::crossProduct(std::abs(n.y()) < 0.9f ? QVector3D(0,1,0) : QVector3D(1,0,0), n);
        t.normalize();
        const float handedness = QVector3D::dotProduct(QVector3D::crossProduct(n, t), bitangents[i]) < 0.0f ? -1.0f : 1.0f;
        mesh.vertices[i].tangent = QVector4D(t, handedness);
    }
    mesh.generatedTangents = true;
}

PreviewMesh loadStaticFbx(const QString& path, QString* error)
{
    if (error) error->clear();
    PreviewMesh result;
    result.sourcePath = path;
    if (QFileInfo(path).suffix().compare(QStringLiteral("fbx"), Qt::CaseInsensitive) != 0) {
        if (error) *error = QStringLiteral("Choose a static .fbx file.");
        return result;
    }
#ifndef PBRM_HAS_UFBX
    if (error) *error = QStringLiteral("This build does not include the ufbx importer.");
    return result;
#else
    ufbx_load_opts opts = {};
    opts.load_external_files = false;
    opts.ignore_embedded = true;
    ufbx_error loadError;
    const QByteArray nativePath = QFile::encodeName(path);
    ufbx_scene* scene = ufbx_load_file(nativePath.constData(), &opts, &loadError);
    if (!scene) {
        if (error) *error = QString::fromUtf8(loadError.description.data, int(loadError.description.length));
        return result;
    }
    if (scene->anim_stacks.count > 0) result.diagnostics << QStringLiteral("Animation data was ignored; preview import is static only.");
    for (size_t nodeIndex = 0; nodeIndex < scene->nodes.count; ++nodeIndex) {
        const ufbx_node* node = scene->nodes.data[nodeIndex];
        const ufbx_mesh* mesh = node->mesh;
        if (!mesh || mesh->num_faces == 0) continue;
        if (mesh->skin_deformers.count > 0) result.diagnostics << QStringLiteral("%1: skinning was ignored.").arg(QString::fromUtf8(node->name.data, int(node->name.length)));
        PreviewSubmesh submesh;
        submesh.name = QString::fromUtf8(node->name.data, int(node->name.length));
        if (submesh.name.isEmpty()) submesh.name = QStringLiteral("Mesh %1").arg(result.submeshes.size() + 1);
        if (mesh->materials.count > 0 && mesh->materials.data[0]) {
            const ufbx_material* mat = mesh->materials.data[0];
            submesh.materialPath = QString::fromUtf8(mat->name.data, int(mat->name.length));
        }
        {
            const ufbx_vec3 wo = ufbx_transform_position(&node->node_to_world, ufbx_vec3{0.0, 0.0, 0.0});
            submesh.origin = QVector3D(float(wo.x), float(wo.y), float(wo.z));
        }
        submesh.firstIndex = result.indices.size();
        QVector<quint32> triangle(mesh->max_face_triangles * 3);
        for (size_t faceIndex = 0; faceIndex < mesh->faces.count; ++faceIndex) {
            const ufbx_face face = mesh->faces.data[faceIndex];
            const size_t triangleCount = ufbx_triangulate_face(triangle.data(), size_t(triangle.size()), mesh, face);
            for (size_t corner = 0; corner < triangleCount * 3; ++corner) {
                const uint32_t index = triangle[int(corner)];
                const ufbx_vec3 p = ufbx_get_vertex_vec3(&mesh->vertex_position, index);
                const ufbx_vec3 n = mesh->vertex_normal.exists ? ufbx_get_vertex_vec3(&mesh->vertex_normal, index) : ufbx_vec3{};
                const ufbx_vec2 uv0 = mesh->vertex_uv.exists ? ufbx_get_vertex_vec2(&mesh->vertex_uv, index) : ufbx_vec2{};
                const ufbx_vec2 uv1 = mesh->uv_sets.count > 1 ? ufbx_get_vertex_vec2(&mesh->uv_sets.data[1].vertex_uv, index) : uv0;
                const ufbx_vec4 color = mesh->vertex_color.exists ? ufbx_get_vertex_vec4(&mesh->vertex_color, index) : ufbx_vec4{1,1,1,1};
                const ufbx_vec3 wp = ufbx_transform_position(&node->geometry_to_world, p);
                const ufbx_vec3 wn = ufbx_transform_direction(&node->geometry_to_world, n);
                PreviewVertex v;
                v.position = QVector3D(float(wp.x), float(wp.y), float(wp.z));
                v.normal = QVector3D(float(wn.x), float(wn.y), float(wn.z)).normalized();
                v.uv0 = QVector2D(float(uv0.x), 1.0f - float(uv0.y));
                v.uv1 = QVector2D(float(uv1.x), 1.0f - float(uv1.y));
                v.color = QVector4D(float(color.x),float(color.y),float(color.z),float(color.w));
                result.indices.push_back(result.vertices.size());
                result.vertices.push_back(v);
            }
        }
        submesh.indexCount = result.indices.size() - submesh.firstIndex;
        if (submesh.indexCount > 0) result.submeshes.push_back(submesh);
        result.hasUv1 = result.hasUv1 || mesh->uv_sets.count > 1;
    }
    ufbx_free_scene(scene);
    if (!result.isValid()) {
        if (error) *error = QStringLiteral("No static triangle meshes were found in the FBX.");
        return {};
    }
    generateMissingNormals(result);
    generateTangents(result);
    normalizeAndCenter(result);
    result.diagnostics << QStringLiteral("%1 vertices, %2 triangles, %3 submeshes, UV0%4.")
        .arg(result.vertices.size()).arg(result.indices.size() / 3).arg(result.submeshes.size())
        .arg(result.hasUv1 ? QStringLiteral(" + UV1") : QString());
    return result;
#endif
}

PreviewMesh loadStaticNif(const QString& path, QString* error)
{
    if(error)error->clear();
    PreviewMesh result;result.sourcePath=path;
    if(QFileInfo(path).suffix().compare(QStringLiteral("nif"),Qt::CaseInsensitive)!=0){if(error)*error=QStringLiteral("Choose a Fallout 4 .nif file.");return result;}
    QFile file(path);if(!file.open(QIODevice::ReadOnly)){if(error)*error=file.errorString();return result;}
    const QByteArray data=file.readAll();const qsizetype newline=data.indexOf('\n');
    if(newline<0||!data.startsWith("Gamebryo File Format")){if(error)*error=QStringLiteral("Invalid NIF header.");return result;}
    NifReader reader{data,newline+1};
    const quint32 version=reader.u32();const quint8 endian=reader.u8();const quint32 userVersion=reader.u32();const quint32 blockCount=reader.u32();
    const quint32 bsVersion=reader.u32();
    if(endian!=1||version!=0x14020007u||userVersion!=12u||bsVersion<130u){
        if(error)*error=QStringLiteral("Static preview currently supports Fallout 4 little-endian NIFs (20.2.0.7, BS 130+).");
        return result;
    }
    reader.shortString();reader.shortString();reader.shortString();if(bsVersion>=130)reader.shortString();
    const quint16 typeCount=reader.u16();QVector<QString> types;types.reserve(typeCount);
    for(int i=0;i<typeCount;++i)types.push_back(reader.sized());
    QVector<quint16> typeIndices;typeIndices.reserve(int(blockCount));for(quint32 i=0;i<blockCount;++i)typeIndices.push_back(reader.u16());
    QVector<quint32> blockSizes;blockSizes.reserve(int(blockCount));for(quint32 i=0;i<blockCount;++i)blockSizes.push_back(reader.u32());
    const quint32 stringCount=reader.u32();reader.u32();QVector<QString> strings;strings.reserve(int(stringCount));for(quint32 i=0;i<stringCount;++i)strings.push_back(reader.sized());
    const quint32 groupCount=reader.u32();for(quint32 i=0;i<groupCount;++i)reader.u32();
    if(!reader.valid||blockCount>100000u){if(error)*error=QStringLiteral("Invalid or truncated Fallout 4 NIF block table.");return {};}
    QVector<qsizetype> blockOffsets;blockOffsets.reserve(int(blockCount));qsizetype blockOffset=reader.offset;
    for(quint32 i=0;i<blockCount;++i){blockOffsets.push_back(blockOffset);blockOffset+=blockSizes[int(i)];if(blockOffset>data.size()){if(error)*error=QStringLiteral("Truncated Fallout 4 NIF block data.");return {};}}

    constexpr quint64 vfUv=1ull<<1u,vfUv2=1ull<<2u,vfNormal=1ull<<3u,vfTangent=1ull<<4u,vfColor=1ull<<5u,vfSkinned=1ull<<6u,vfFullPrecision=0x400ull;
    const auto attributeOffset=[](quint64 descriptor,int attribute){return int((descriptor>>(4*attribute+2))&0x3cu);};
    // Shape surface: the shader's material path (FO4 stores the .bgsm/.bgem
    // path as the shader's name), its two-sided flag, texture slot 0, and the
    // NiAlphaProperty test (flags bit 9 = test enable, threshold byte).
    const auto blockType=[&](quint32 ref)->QString{
        if(ref>=blockCount)return {};const int typeIndex=typeIndices[int(ref)];
        return typeIndex>=0&&typeIndex<types.size()?types[typeIndex]:QString();};
    const auto cleanString=[](QString value){while(value.endsWith(QChar(0)))value.chop(1);return value;};
    const auto stringAt=[&](quint32 index)->QString{return index<quint32(strings.size())?cleanString(strings[int(index)]):QString();};
    const auto readSurface=[&](quint32 shaderRef,quint32 alphaRef,PreviewSubmesh& submesh){
        const QString shaderType=blockType(shaderRef);
        const bool lighting=shaderType==QStringLiteral("BSLightingShaderProperty");
        const bool effect=shaderType==QStringLiteral("BSEffectShaderProperty");
        if(lighting||effect){
            submesh.shaderBlockRef = shaderRef;
            submesh.shaderIsEffect = effect;
            NifReader shader{data,blockOffsets[int(shaderRef)]};
            if(lighting)shader.u32(); // shader type precedes the name at BS 130+
            const QString material=stringAt(shader.u32());
            const quint32 extraCount=shader.u32();
            if(extraCount<4096u){
                for(quint32 i=0;i<extraCount;++i)shader.u32();
                shader.u32(); // controller
                const quint32 flags1=shader.u32();
                const quint32 flags2=shader.u32();
                const float uOff=shader.f32(), vOff=shader.f32();
                const float uSc=shader.f32(), vSc=shader.f32();
                if(shader.valid){
                    submesh.materialPath=material;
                    submesh.twoSided=(flags2&0x10u)!=0;
                    submesh.zBufferWrite=(flags2&0x1u)!=0;
                    submesh.zBufferTest=(flags1&0x80000000u)!=0;
                    submesh.specularEnabled=(flags1&0x1u)!=0;
                    submesh.environmentMapping=(flags1&0x80u)!=0;
                    submesh.emitEnabled=(flags1&0x400000u)!=0;
                    submesh.uOffset=uOff; submesh.vOffset=vOff;
                    submesh.uScale=(std::abs(uSc)>1e-5f)?uSc:1.0f;
                    submesh.vScale=(std::abs(vSc)>1e-5f)?vSc:1.0f;
                    const QString ml = material.trimmed().toLower();
                    const bool hasExtMat = ml.endsWith(QLatin1String(".bgsm")) || ml.endsWith(QLatin1String(".bgem")) || ml.endsWith(QLatin1String(".pbrm"));
                    submesh.hasEmbeddedMaterial = !hasExtMat;
                }
                if(lighting){
                    const quint32 textureSetRef=shader.u32();
                    if(shader.valid&&blockType(textureSetRef)==QStringLiteral("BSShaderTextureSet")){
                        NifReader set{data,blockOffsets[int(textureSetRef)]};const quint32 count=set.u32();
                        if(count>0&&count<64u){
                            for(quint32 ti=0;ti<count&&set.valid;++ti){
                                const QString t=cleanString(set.sized());
                                if(!set.valid)break;
                                if(ti==0) submesh.diffuseTexture=t;
                                else if(ti==1) submesh.normalTexture=t;
                                else if(ti==2) submesh.glowTexture=t;
                                else if(ti==4) submesh.envmapTexture=t;
                                else if(ti==5) submesh.envmapMaskTexture=t;
                                else if(ti==7) submesh.smoothSpecTexture=t;
                                else if(ti==8) submesh.greyscaleTexture=t;
                            }
                        }
                    }
                    // Inline BSLightingShaderProperty scalars (BS 130+)
                    const float emR=shader.f32(), emG=shader.f32(), emB=shader.f32();
                    const float emMult=shader.f32();
                    shader.u32(); // rootMaterial string index (BS 130+)
                    shader.u32(); // texClampMode
                    const float alphaVal=shader.f32();
                    shader.f32(); // refractionStrength
                    const float glossVal=shader.f32();
                    const float spR=shader.f32(), spG=shader.f32(), spB=shader.f32();
                    const float spStr=shader.f32();
                    if(shader.valid){
                        submesh.emissiveColor=QVector3D(emR,emG,emB);
                        submesh.emissiveMult=emMult;
                        submesh.alpha=std::clamp(alphaVal,0.0f,1.0f);
                        submesh.smoothness=(glossVal>1.001f)?std::clamp(glossVal/100.0f,0.0f,1.0f):std::clamp(glossVal,0.0f,1.0f);
                        submesh.specularColor=QVector3D(spR,spG,spB);
                        submesh.specularMult=std::max(0.0f,spStr);
                    }
                }else{
                    submesh.diffuseTexture=cleanString(shader.sized());
                    shader.u8(); shader.u8(); shader.u8(); shader.u8(); // clamp, lightingInfluence, envMapMinLod, pad
                    for(int i=0;i<4;++i) shader.f32(); // falloff angles/opacities
                    const float bcR=shader.f32(), bcG=shader.f32(), bcB=shader.f32(), bcA=shader.f32();
                    const float bcScale=shader.f32();
                    shader.f32(); // softFalloffDepth
                    const QString greyTex=cleanString(shader.sized());
                    const QString envTex=cleanString(shader.sized());
                    const QString nrmTex=cleanString(shader.sized());
                    const QString envMaskTex=cleanString(shader.sized());
                    if(shader.valid){
                        submesh.emissiveColor=QVector3D(bcR,bcG,bcB);
                        submesh.emissiveMult=bcScale;
                        submesh.alpha=std::clamp(bcA,0.0f,1.0f);
                        submesh.greyscaleTexture=greyTex;
                        submesh.envmapTexture=envTex;
                        submesh.normalTexture=nrmTex;
                        submesh.envmapMaskTexture=envMaskTex;
                    }
                }
            }
        }
        if(blockType(alphaRef)==QStringLiteral("NiAlphaProperty")){
            NifReader alpha{data,blockOffsets[int(alphaRef)]};
            alpha.u32();const quint32 extraCount=alpha.u32();if(extraCount>=4096u)return;
            for(quint32 i=0;i<extraCount;++i)alpha.u32();
            alpha.u32();const quint16 flags=alpha.u16();const quint8 threshold=alpha.u8();
            if(alpha.valid){submesh.alphaBlend=(flags&0x1u)!=0;submesh.alphaTest=(flags&0x200u)!=0;submesh.alphaThreshold=threshold;}
        }
    };
    for(quint32 block=0;block<blockCount;++block){
        const int typeIndex=typeIndices[int(block)];if(typeIndex<0||typeIndex>=types.size())continue;
        const QString type=types[typeIndex];
        if(type!=QStringLiteral("BSTriShape")&&type!=QStringLiteral("BSSubIndexTriShape")&&type!=QStringLiteral("BSMeshLODTriShape"))continue;
        NifReader shape{data,blockOffsets[int(block)]};
        const quint32 nameIndex=shape.u32();const quint32 extraCount=shape.u32();for(quint32 i=0;i<extraCount;++i)shape.u32();shape.u32();shape.u32();
        const QVector3D translation(shape.f32(),shape.f32(),shape.f32());float rotation[9];for(float& value:rotation)value=shape.f32();const float scale=shape.f32();
        shape.u32();for(int i=0;i<4;++i)shape.f32();shape.u32();const quint32 shaderRef=shape.u32();const quint32 alphaRef=shape.u32();
        const quint64 descriptor=shape.u64();const quint32 triangleCount=shape.u32();const quint16 vertexCount=shape.u16();const quint32 dataSize=shape.u32();
        const quint64 flags=descriptor>>44u;const int stride=int(descriptor&0xfull)*4;
        const qsizetype vertexStart=shape.offset,triangleStart=vertexStart+qsizetype(vertexCount)*stride;
        if(!shape.valid||stride<8||vertexCount==0||triangleCount==0||dataSize<quint32(vertexCount)*quint32(stride)
            ||triangleStart+qsizetype(triangleCount)*6>blockOffsets[int(block)]+blockSizes[int(block)])continue;
        PreviewSubmesh submesh;submesh.name=nameIndex<quint32(strings.size())?strings[int(nameIndex)]:QStringLiteral("NIF Shape %1").arg(block);
        if(submesh.name.isEmpty())submesh.name=QStringLiteral("NIF Shape %1").arg(block);
        submesh.origin = gameToPreview(translation);
        readSurface(shaderRef,alphaRef,submesh);
        submesh.firstIndex=result.indices.size();
        const quint32 baseVertex=quint32(result.vertices.size());
        for(int i=0;i<vertexCount;++i){
            const char* source=data.constData()+vertexStart+qsizetype(i)*stride;PreviewVertex vertex;
            QVector3D position;
            if(flags&vfFullPrecision)position=QVector3D(littleFloat(source),littleFloat(source+4),littleFloat(source+8));
            else position=QVector3D(halfFloat(source),halfFloat(source+2),halfFloat(source+4));
            QVector3D transformed(
                rotation[0]*position.x()+rotation[1]*position.y()+rotation[2]*position.z(),
                rotation[3]*position.x()+rotation[4]*position.y()+rotation[5]*position.z(),
                rotation[6]*position.x()+rotation[7]*position.y()+rotation[8]*position.z());
            vertex.position=gameToPreview(translation+transformed*scale);
            if(flags&vfUv){const int o=attributeOffset(descriptor,1);if(o+4<=stride)vertex.uv0=QVector2D(halfFloat(source+o),halfFloat(source+o+2));}
            vertex.uv1=vertex.uv0;
            if(flags&vfUv2){const int o=attributeOffset(descriptor,2);if(o+4<=stride){vertex.uv1=QVector2D(halfFloat(source+o),halfFloat(source+o+2));result.hasUv1=true;}}
            if(flags&vfNormal){const int o=attributeOffset(descriptor,3);if(o+3<=stride)vertex.normal=gameToPreview(decodeByteVector(source+o));}
            if(flags&vfTangent){const int o=attributeOffset(descriptor,4);if(o+3<=stride){const QVector3D tangent=gameToPreview(decodeByteVector(source+o));vertex.tangent=QVector4D(tangent,1);}}
            if(flags&vfColor){const int o=attributeOffset(descriptor,5);if(o+4<=stride)vertex.color=QVector4D(quint8(source[o])/255.0f,quint8(source[o+1])/255.0f,quint8(source[o+2])/255.0f,quint8(source[o+3])/255.0f);}
            result.vertices.push_back(vertex);
        }
        for(quint32 i=0;i<triangleCount*3u;++i){const qsizetype o=triangleStart+qsizetype(i)*2;const quint16 index=qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(data.constData()+o));if(index<vertexCount)result.indices.push_back(baseVertex+index);}
        submesh.indexCount=result.indices.size()-submesh.firstIndex;if(submesh.indexCount>=3)result.submeshes.push_back(submesh);
        if(flags&vfSkinned)result.diagnostics<<QStringLiteral("%1: skinning/controllers ignored; bind-pose geometry shown.").arg(submesh.name);
    }
    if(!result.isValid()){if(error)*error=QStringLiteral("No supported Fallout 4 BSTriShape geometry was found.");return {};}
    generateMissingNormals(result);generateTangents(result);normalizeAndCenter(result);
    result.diagnostics<<QStringLiteral("Fallout 4 NIF static preview: %1 vertices, %2 triangles, %3 submeshes.").arg(result.vertices.size()).arg(result.indices.size()/3).arg(result.submeshes.size());
    return result;
}

QVector<PreviewSubmesh> scanNifEmbeddedMaterials(const QString& nifPath, QString* error)
{
    if (error) error->clear();
    QVector<PreviewSubmesh> out;
    QFile file(nifPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return out;
    }
    const QByteArray data = file.readAll();
    const qsizetype newline = data.indexOf('\n');
    if (newline < 0 || !data.startsWith("Gamebryo File Format")) {
        if (error) *error = QStringLiteral("Invalid NIF header.");
        return out;
    }
    NifReader reader{data, newline + 1};
    const quint32 version = reader.u32();
    const quint8 endian = reader.u8();
    const quint32 userVersion = reader.u32();
    const quint32 blockCount = reader.u32();
    const quint32 bsVersion = reader.u32();
    if (endian != 1 || version != 0x14020007u || userVersion != 12u || bsVersion < 130u) {
        if (error) *error = QStringLiteral("Not a Fallout 4 NIF (20.2.0.7, BS 130+).");
        return out;
    }
    reader.shortString(); reader.shortString(); reader.shortString(); if (bsVersion >= 130) reader.shortString();
    const quint16 typeCount = reader.u16();
    QVector<QString> types; types.reserve(typeCount);
    for (int i = 0; i < typeCount; ++i) types.push_back(reader.sized());
    QVector<quint16> typeIndices; typeIndices.reserve(int(blockCount));
    for (quint32 i = 0; i < blockCount; ++i) typeIndices.push_back(reader.u16());
    QVector<quint32> blockSizes; blockSizes.reserve(int(blockCount));
    for (quint32 i = 0; i < blockCount; ++i) blockSizes.push_back(reader.u32());
    const quint32 stringCount = reader.u32();
    reader.u32();
    QVector<QString> strings; strings.reserve(int(stringCount));
    for (quint32 i = 0; i < stringCount; ++i) strings.push_back(reader.sized());
    const quint32 groupCount = reader.u32();
    for (quint32 i = 0; i < groupCount; ++i) reader.u32();
    if (!reader.valid || blockCount > 100000u) {
        if (error) *error = QStringLiteral("Invalid or truncated NIF header.");
        return out;
    }
    QVector<qsizetype> blockOffsets; blockOffsets.reserve(int(blockCount));
    qsizetype blockOffset = reader.offset;
    for (quint32 i = 0; i < blockCount; ++i) {
        blockOffsets.push_back(blockOffset);
        blockOffset += blockSizes[int(i)];
        if (blockOffset > data.size()) {
            if (error) *error = QStringLiteral("Truncated NIF block data.");
            return out;
        }
    }

    const auto blockType = [&](quint32 ref) -> QString {
        if (ref >= blockCount) return {};
        const int ti = typeIndices[int(ref)];
        return (ti >= 0 && ti < types.size()) ? types[ti] : QString();
    };
    const auto cleanString = [](QString v) { while (v.endsWith(QChar(0))) v.chop(1); return v; };
    const auto stringAt = [&](quint32 idx) -> QString {
        return idx < quint32(strings.size()) ? cleanString(strings[int(idx)]) : QString();
    };

    // Map shaderRef -> (shapeName, alphaRef) from all FO4 TriShape blocks
    QHash<quint32, QPair<QString, quint32>> shaderOwners;
    for (quint32 b = 0; b < blockCount; ++b) {
        const QString type = blockType(b);
        if (type != QLatin1String("BSTriShape") && type != QLatin1String("BSSubIndexTriShape")
            && type != QLatin1String("BSMeshLODTriShape") && type != QLatin1String("BSDynamicTriShape"))
            continue;
        NifReader shape{data, blockOffsets[int(b)]};
        const quint32 nameIdx = shape.u32();
        const quint32 extraCount = shape.u32();
        if (extraCount >= 4096u) continue;
        for (quint32 i = 0; i < extraCount; ++i) shape.u32();
        shape.u32(); shape.u32(); // controller, flags
        for (int i = 0; i < 13; ++i) shape.f32(); // translation(3), rotation(9), scale(1)
        shape.u32(); // collision
        for (int i = 0; i < 4; ++i) shape.f32(); // bounding sphere
        shape.u32(); // skin
        const quint32 shaderRef = shape.u32();
        const quint32 alphaRef = shape.u32();
        if (!shape.valid || shaderRef >= blockCount) continue;
        if (!shaderOwners.contains(shaderRef)) {
            QString sName = stringAt(nameIdx);
            if (sName.isEmpty()) sName = QStringLiteral("Shape_%1").arg(b);
            shaderOwners.insert(shaderRef, {sName, alphaRef});
        }
    }

    for (quint32 shaderRef = 0; shaderRef < blockCount; ++shaderRef) {
        const QString stype = blockType(shaderRef);
        const bool lighting = (stype == QLatin1String("BSLightingShaderProperty"));
        const bool effect = (stype == QLatin1String("BSEffectShaderProperty"));
        if (!lighting && !effect) continue;

        NifReader shader{data, blockOffsets[int(shaderRef)]};
        if (lighting) shader.u32(); // skyrimShaderType
        const QString material = stringAt(shader.u32());
        const QString ml = material.trimmed().toLower();
        if (ml.endsWith(QLatin1String(".bgsm")) || ml.endsWith(QLatin1String(".bgem")) || ml.endsWith(QLatin1String(".pbrm")))
            continue; // Already points to an external material file

        const quint32 extraCount = shader.u32();
        if (!shader.valid || extraCount >= 4096u) continue;
        for (quint32 i = 0; i < extraCount; ++i) shader.u32();
        shader.u32(); // controller
        const quint32 flags1 = shader.u32();
        const quint32 flags2 = shader.u32();
        const float uOff = shader.f32(), vOff = shader.f32();
        const float uSc = shader.f32(), vSc = shader.f32();
        if (!shader.valid) continue;

        PreviewSubmesh sm;
        const auto ownerIt = shaderOwners.constFind(shaderRef);
        sm.name = (ownerIt != shaderOwners.constEnd()) ? ownerIt->first : QStringLiteral("Shader_%1").arg(shaderRef);
        sm.shaderBlockRef = shaderRef;
        sm.shaderIsEffect = effect;
        sm.materialPath = material;
        sm.hasEmbeddedMaterial = true;
        sm.twoSided = (flags2 & 0x10u) != 0;
        sm.zBufferWrite = (flags2 & 0x1u) != 0;
        sm.zBufferTest = (flags1 & 0x80000000u) != 0;
        sm.specularEnabled = (flags1 & 0x1u) != 0;
        sm.environmentMapping = (flags1 & 0x80u) != 0;
        sm.emitEnabled = (flags1 & 0x400000u) != 0;
        sm.uOffset = uOff; sm.vOffset = vOff;
        sm.uScale = (std::abs(uSc) > 1e-5f) ? uSc : 1.0f;
        sm.vScale = (std::abs(vSc) > 1e-5f) ? vSc : 1.0f;

        if (lighting) {
            const quint32 texSetRef = shader.u32();
            if (shader.valid && blockType(texSetRef) == QLatin1String("BSShaderTextureSet")) {
                NifReader set{data, blockOffsets[int(texSetRef)]};
                const quint32 count = set.u32();
                if (count > 0 && count < 64u) {
                    for (quint32 ti = 0; ti < count && set.valid; ++ti) {
                        const QString t = cleanString(set.sized());
                        if (!set.valid) break;
                        if (ti == 0) sm.diffuseTexture = t;
                        else if (ti == 1) sm.normalTexture = t;
                        else if (ti == 2) sm.glowTexture = t;
                        else if (ti == 4) sm.envmapTexture = t;
                        else if (ti == 5) sm.envmapMaskTexture = t;
                        else if (ti == 7) sm.smoothSpecTexture = t;
                        else if (ti == 8) sm.greyscaleTexture = t;
                    }
                }
            }
            const float emR = shader.f32(), emG = shader.f32(), emB = shader.f32();
            const float emMult = shader.f32();
            shader.u32(); // rootMaterial
            shader.u32(); // texClampMode
            const float alphaVal = shader.f32();
            shader.f32(); // refractionStrength
            const float glossVal = shader.f32();
            const float spR = shader.f32(), spG = shader.f32(), spB = shader.f32();
            const float spStr = shader.f32();
            if (shader.valid) {
                sm.emissiveColor = QVector3D(emR, emG, emB);
                sm.emissiveMult = emMult;
                sm.alpha = std::clamp(alphaVal, 0.0f, 1.0f);
                sm.smoothness = (glossVal > 1.001f) ? std::clamp(glossVal / 100.0f, 0.0f, 1.0f) : std::clamp(glossVal, 0.0f, 1.0f);
                sm.specularColor = QVector3D(spR, spG, spB);
                sm.specularMult = std::max(0.0f, spStr);
            }
        } else {
            sm.diffuseTexture = cleanString(shader.sized());
            shader.u8(); shader.u8(); shader.u8(); shader.u8();
            for (int i = 0; i < 4; ++i) shader.f32();
            const float bcR = shader.f32(), bcG = shader.f32(), bcB = shader.f32(), bcA = shader.f32();
            const float bcScale = shader.f32();
            shader.f32();
            const QString greyTex = cleanString(shader.sized());
            const QString envTex = cleanString(shader.sized());
            const QString nrmTex = cleanString(shader.sized());
            const QString envMaskTex = cleanString(shader.sized());
            if (shader.valid) {
                sm.emissiveColor = QVector3D(bcR, bcG, bcB);
                sm.emissiveMult = bcScale;
                sm.alpha = std::clamp(bcA, 0.0f, 1.0f);
                sm.greyscaleTexture = greyTex;
                sm.envmapTexture = envTex;
                sm.normalTexture = nrmTex;
                sm.envmapMaskTexture = envMaskTex;
            }
        }

        const quint32 alphaRef = (ownerIt != shaderOwners.constEnd()) ? ownerIt->second : 0xFFFFFFFFu;
        if (blockType(alphaRef) == QLatin1String("NiAlphaProperty")) {
            NifReader alpha{data, blockOffsets[int(alphaRef)]};
            alpha.u32();
            const quint32 aExtra = alpha.u32();
            if (aExtra < 4096u) {
                for (quint32 i = 0; i < aExtra; ++i) alpha.u32();
                alpha.u32();
                const quint16 flags = alpha.u16();
                const quint8 threshold = alpha.u8();
                if (alpha.valid) {
                    sm.alphaBlend = (flags & 0x1u) != 0;
                    sm.alphaTest = (flags & 0x200u) != 0;
                    sm.alphaThreshold = threshold;
                }
            }
        }

        // Skip completely empty placeholder shaders with no textures at all
        const bool hasAnyTex = !sm.diffuseTexture.isEmpty() || !sm.normalTexture.isEmpty()
            || !sm.smoothSpecTexture.isEmpty() || !sm.glowTexture.isEmpty()
            || !sm.envmapTexture.isEmpty() || !sm.greyscaleTexture.isEmpty();
        if (!hasAnyTex && !effect) continue;

        out.push_back(sm);
    }
    return out;
}

bool patchNifShaderMaterialPaths(const QString& nifPath, const QVector<NifShaderPatch>& patches,
                                 const QString& outNifPath, QString* error)
{
    if (error) error->clear();
    if (patches.isEmpty()) {
        if (error) *error = QStringLiteral("No shader patches specified.");
        return false;
    }
    QFile inFile(nifPath);
    if (!inFile.open(QIODevice::ReadOnly)) {
        if (error) *error = inFile.errorString();
        return false;
    }
    const QByteArray data = inFile.readAll();
    inFile.close();
    const qsizetype newline = data.indexOf('\n');
    if (newline < 0 || !data.startsWith("Gamebryo File Format")) {
        if (error) *error = QStringLiteral("Invalid NIF header.");
        return false;
    }
    NifReader reader{data, newline + 1};
    const quint32 version = reader.u32();
    const quint8 endian = reader.u8();
    const quint32 userVersion = reader.u32();
    const quint32 blockCount = reader.u32();
    const quint32 bsVersion = reader.u32();
    if (endian != 1 || version != 0x14020007u || userVersion != 12u || bsVersion < 130u) {
        if (error) *error = QStringLiteral("Only Fallout 4 little-endian NIFs (20.2.0.7, BS 130+) are supported.");
        return false;
    }
    reader.shortString(); reader.shortString(); reader.shortString(); if (bsVersion >= 130) reader.shortString();
    const quint16 typeCount = reader.u16();
    QVector<QString> types; types.reserve(typeCount);
    for (int i = 0; i < typeCount; ++i) types.push_back(reader.sized());
    QVector<quint16> typeIndices; typeIndices.reserve(int(blockCount));
    for (quint32 i = 0; i < blockCount; ++i) typeIndices.push_back(reader.u16());
    QVector<quint32> blockSizes; blockSizes.reserve(int(blockCount));
    for (quint32 i = 0; i < blockCount; ++i) blockSizes.push_back(reader.u32());

    const qsizetype strTableOffset = reader.offset;
    const quint32 stringCount = reader.u32();
    quint32 maxStringLen = reader.u32();
    QHash<QString, quint32> existingStrings;
    for (quint32 i = 0; i < stringCount; ++i) {
        QString s = reader.sized();
        while (s.endsWith(QChar(0))) s.chop(1);
        existingStrings.insert(s.toLower(), i);
    }
    const qsizetype afterStringsOffset = reader.offset;
    const quint32 groupCount = reader.u32();
    for (quint32 i = 0; i < groupCount; ++i) reader.u32();
    if (!reader.valid) {
        if (error) *error = QStringLiteral("Invalid or truncated NIF header.");
        return false;
    }

    QVector<qsizetype> blockOffsets; blockOffsets.reserve(int(blockCount));
    qsizetype bo = reader.offset;
    for (quint32 i = 0; i < blockCount; ++i) {
        blockOffsets.push_back(bo);
        bo += blockSizes[int(i)];
    }

    QVector<QByteArray> appendedStrings;
    QVector<QPair<qsizetype, quint32>> nameFieldWrites;
    nameFieldWrites.reserve(patches.size());

    for (const NifShaderPatch& p : patches) {
        if (p.shaderBlockRef >= blockCount) {
            if (error) *error = QStringLiteral("Shader block reference %1 out of range.").arg(p.shaderBlockRef);
            return false;
        }
        const int ti = typeIndices[int(p.shaderBlockRef)];
        const QString btype = (ti >= 0 && ti < types.size()) ? types[ti] : QString();
        const bool isLighting = (btype == QLatin1String("BSLightingShaderProperty"));
        const bool isEffect = (btype == QLatin1String("BSEffectShaderProperty"));
        if (!isLighting && !isEffect) {
            if (error) *error = QStringLiteral("Block %1 is %2, not a shader property.").arg(p.shaderBlockRef).arg(btype);
            return false;
        }
        const qsizetype nameFieldOffset = blockOffsets[int(p.shaderBlockRef)] + (isEffect ? 0 : 4);
        if (nameFieldOffset + 4 > data.size()) {
            if (error) *error = QStringLiteral("Shader block offset out of bounds.");
            return false;
        }
        const QString key = p.newMaterialPath.toLower();
        quint32 strIdx = 0;
        const auto it = existingStrings.constFind(key);
        if (it != existingStrings.constEnd()) {
            strIdx = it.value();
        } else {
            const QByteArray bytes = p.newMaterialPath.toUtf8();
            strIdx = stringCount + quint32(appendedStrings.size());
            appendedStrings.push_back(bytes);
            existingStrings.insert(key, strIdx);
            maxStringLen = std::max(maxStringLen, quint32(bytes.size()));
        }
        nameFieldWrites.push_back({nameFieldOffset, strIdx});
    }

    auto appendU32 = [](QByteArray& dst, quint32 v) {
        char buf[4];
        qToLittleEndian(v, reinterpret_cast<uchar*>(buf));
        dst.append(buf, 4);
    };

    qsizetype extraBytes = 0;
    for (const QByteArray& s : appendedStrings) extraBytes += 4 + s.size();

    QByteArray patched;
    patched.reserve(data.size() + extraBytes);
    patched.append(data.constData(), strTableOffset);
    appendU32(patched, stringCount + quint32(appendedStrings.size()));
    appendU32(patched, maxStringLen);
    patched.append(data.constData() + strTableOffset + 8, afterStringsOffset - (strTableOffset + 8));
    for (const QByteArray& s : appendedStrings) {
        appendU32(patched, quint32(s.size()));
        patched.append(s);
    }
    const qsizetype tailStartInPatched = patched.size();
    patched.append(data.constData() + afterStringsOffset, data.size() - afterStringsOffset);

    for (const auto& w : nameFieldWrites) {
        const qsizetype patchedOffset = tailStartInPatched + (w.first - afterStringsOffset);
        qToLittleEndian(w.second, reinterpret_cast<uchar*>(patched.data() + patchedOffset));
    }

    QDir().mkpath(QFileInfo(outNifPath).absolutePath());
    const QString tmpPath = outNifPath + QStringLiteral(".pbrmtmp");
    QFile outFile(tmpPath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) *error = outFile.errorString();
        return false;
    }
    if (outFile.write(patched) != patched.size()) {
        if (error) *error = outFile.errorString();
        outFile.close();
        QFile::remove(tmpPath);
        return false;
    }
    outFile.close();
    if (QFile::exists(outNifPath)) QFile::remove(outNifPath);
    if (!QFile::rename(tmpPath, outNifPath)) {
        if (error) *error = QStringLiteral("Failed to write %1").arg(outNifPath);
        QFile::remove(tmpPath);
        return false;
    }
    return true;
}

bool patchNifShaderMaterialPath(const QString& nifPath, quint32 shaderBlockRef, bool isEffectShader,
                                const QString& newMaterialPath, const QString& outNifPath, QString* error)
{
    return patchNifShaderMaterialPaths(nifPath, {{shaderBlockRef, isEffectShader, newMaterialPath}}, outNifPath, error);
}

PreviewMesh loadStaticObj(const QString& path, QString* error)
{
    if (error) error->clear();
    PreviewMesh result;
    result.sourcePath = path;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (error) *error = file.errorString();
        return result;
    }

    QVector<QVector3D> positions;
    QVector<QVector3D> normals;
    QVector<QVector2D> uvs;
    QString currentGroup = QFileInfo(path).completeBaseName();
    QString currentMaterial;

    auto startSubmesh = [&](const QString& name, const QString& mat) {
        if (!result.submeshes.isEmpty()) {
            auto& prev = result.submeshes.last();
            prev.indexCount = result.indices.size() - prev.firstIndex;
            if (prev.indexCount <= 0) result.submeshes.removeLast();
        }
        PreviewSubmesh sm;
        sm.name = name.isEmpty() ? QStringLiteral("Mesh %1").arg(result.submeshes.size() + 1) : name;
        sm.materialPath = mat;
        sm.firstIndex = result.indices.size();
        result.submeshes.push_back(sm);
    };
    startSubmesh(currentGroup, currentMaterial);

    auto resolveIndex = [](int idx, int count) -> int {
        if (idx > 0) return idx - 1;
        if (idx < 0) return count + idx;
        return -1;
    };

    while (!file.atEnd()) {
        const QByteArray raw = file.readLine().trimmed();
        if (raw.isEmpty() || raw.startsWith('#')) continue;
        const QList<QByteArray> parts = raw.split(' ');
        QList<QByteArray> tok;
        tok.reserve(parts.size());
        for (const QByteArray& p : parts) {
            if (!p.isEmpty()) tok.append(p);
        }
        if (tok.isEmpty()) continue;
        const QByteArray& cmd = tok[0];
        if (cmd == "v" && tok.size() >= 4) {
            positions.push_back(QVector3D(tok[1].toFloat(), tok[2].toFloat(), tok[3].toFloat()));
        } else if (cmd == "vn" && tok.size() >= 4) {
            normals.push_back(QVector3D(tok[1].toFloat(), tok[2].toFloat(), tok[3].toFloat()).normalized());
        } else if (cmd == "vt" && tok.size() >= 3) {
            uvs.push_back(QVector2D(tok[1].toFloat(), 1.0f - tok[2].toFloat()));
        } else if ((cmd == "g" || cmd == "o") && tok.size() >= 2) {
            currentGroup = QString::fromUtf8(raw.mid(cmd.size()).trimmed());
            startSubmesh(currentGroup, currentMaterial);
        } else if (cmd == "usemtl" && tok.size() >= 2) {
            currentMaterial = QString::fromUtf8(raw.mid(6).trimmed());
            if (!result.submeshes.isEmpty() && result.indices.size() == result.submeshes.last().firstIndex) {
                result.submeshes.last().materialPath = currentMaterial;
            } else {
                const QString name = currentGroup.isEmpty() ? currentMaterial : (currentGroup + QStringLiteral(" (") + currentMaterial + QLatin1Char(')'));
                startSubmesh(name, currentMaterial);
            }
        } else if (cmd == "f" && tok.size() >= 4) {
            QVector<quint32> poly;
            poly.reserve(tok.size() - 1);
            for (int i = 1; i < tok.size(); ++i) {
                const QList<QByteArray> c = tok[i].split('/');
                const int vi = resolveIndex(c[0].toInt(), positions.size());
                if (vi < 0 || vi >= positions.size()) continue;
                const int ti = (c.size() >= 2 && !c[1].isEmpty()) ? resolveIndex(c[1].toInt(), uvs.size()) : -1;
                const int ni = (c.size() >= 3 && !c[2].isEmpty()) ? resolveIndex(c[2].toInt(), normals.size()) : -1;
                PreviewVertex v;
                v.position = positions[vi];
                if (ni >= 0 && ni < normals.size()) v.normal = normals[ni];
                if (ti >= 0 && ti < uvs.size()) { v.uv0 = uvs[ti]; v.uv1 = uvs[ti]; }
                poly.push_back(quint32(result.vertices.size()));
                result.vertices.push_back(v);
            }
            for (int i = 1; i + 1 < poly.size(); ++i) {
                result.indices.push_back(poly[0]);
                result.indices.push_back(poly[i]);
                result.indices.push_back(poly[i + 1]);
            }
        }
    }
    if (!result.submeshes.isEmpty()) {
        auto& last = result.submeshes.last();
        last.indexCount = result.indices.size() - last.firstIndex;
        if (last.indexCount <= 0) result.submeshes.removeLast();
    }
    if (!result.isValid()) {
        if (error) *error = QStringLiteral("No triangle geometry found in OBJ file.");
        return {};
    }
    generateMissingNormals(result);
    generateTangents(result);
    normalizeAndCenter(result);
    result.diagnostics << QStringLiteral("OBJ static preview: %1 vertices, %2 triangles, %3 submeshes.")
        .arg(result.vertices.size()).arg(result.indices.size() / 3).arg(result.submeshes.size());
    return result;
}

PreviewMesh loadStaticGltf(const QString& path, QString* error)
{
    if (error) error->clear();
    PreviewMesh result;
    result.sourcePath = path;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return result;
    }
    const QByteArray raw = file.readAll();
    QJsonObject root;
    QByteArray glbBin;
    if (raw.size() >= 20 && raw.left(4) == "glTF") {
        qsizetype pos = 12;
        while (pos + 8 <= raw.size()) {
            const quint32 chunkLen = qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(raw.constData() + pos));
            const quint32 chunkType = qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(raw.constData() + pos + 4));
            pos += 8;
            if (pos + qsizetype(chunkLen) > raw.size()) break;
            if (chunkType == 0x4E4F534Au) { // JSON
                root = QJsonDocument::fromJson(raw.mid(pos, int(chunkLen))).object();
            } else if (chunkType == 0x004E4942u) { // BIN
                glbBin = raw.mid(pos, int(chunkLen));
            }
            pos += qsizetype(chunkLen);
        }
    } else {
        root = QJsonDocument::fromJson(raw).object();
    }
    if (root.isEmpty()) {
        if (error) *error = QStringLiteral("Invalid glTF / GLB JSON header.");
        return {};
    }

    const QDir baseDir = QFileInfo(path).absoluteDir();
    const QJsonArray buffersJson = root.value(QStringLiteral("buffers")).toArray();
    QVector<QByteArray> buffers;
    buffers.reserve(buffersJson.size());
    for (int i = 0; i < buffersJson.size(); ++i) {
        const QString uri = buffersJson[i].toObject().value(QStringLiteral("uri")).toString();
        if (uri.isEmpty()) {
            buffers.push_back(i == 0 ? glbBin : QByteArray());
        } else if (uri.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
            const int comma = uri.indexOf(QLatin1Char(','));
            buffers.push_back(comma > 0 ? QByteArray::fromBase64(uri.mid(comma + 1).toLatin1()) : QByteArray());
        } else {
            QFile bf(baseDir.filePath(uri));
            buffers.push_back(bf.open(QIODevice::ReadOnly) ? bf.readAll() : QByteArray());
        }
    }

    const QJsonArray bufferViews = root.value(QStringLiteral("bufferViews")).toArray();
    const QJsonArray accessors = root.value(QStringLiteral("accessors")).toArray();
    const QJsonArray materials = root.value(QStringLiteral("materials")).toArray();
    const QJsonArray meshes = root.value(QStringLiteral("meshes")).toArray();
    const QJsonArray nodes = root.value(QStringLiteral("nodes")).toArray();

    auto readAccessorData = [&](int accIdx, int& count, int& compType, int& numComps, int& stride) -> const char* {
        count = compType = numComps = stride = 0;
        if (accIdx < 0 || accIdx >= accessors.size()) return nullptr;
        const QJsonObject acc = accessors[accIdx].toObject();
        const int bvIdx = acc.value(QStringLiteral("bufferView")).toInt(-1);
        if (bvIdx < 0 || bvIdx >= bufferViews.size()) return nullptr;
        const QJsonObject bv = bufferViews[bvIdx].toObject();
        const int bufIdx = bv.value(QStringLiteral("buffer")).toInt(-1);
        if (bufIdx < 0 || bufIdx >= buffers.size()) return nullptr;
        const QString typeStr = acc.value(QStringLiteral("type")).toString();
        numComps = (typeStr == QLatin1String("SCALAR")) ? 1 : (typeStr == QLatin1String("VEC2")) ? 2
            : (typeStr == QLatin1String("VEC3")) ? 3 : (typeStr == QLatin1String("VEC4")) ? 4 : 0;
        if (numComps == 0) return nullptr;
        compType = acc.value(QStringLiteral("componentType")).toInt(0);
        const int compSize = (compType == 5126 || compType == 5125) ? 4 : (compType == 5123 || compType == 5122) ? 2 : 1;
        count = acc.value(QStringLiteral("count")).toInt(0);
        stride = bv.value(QStringLiteral("byteStride")).toInt(0);
        if (stride <= 0) stride = numComps * compSize;
        const qsizetype off = qsizetype(bv.value(QStringLiteral("byteOffset")).toDouble(0))
            + qsizetype(acc.value(QStringLiteral("byteOffset")).toDouble(0));
        if (count <= 0 || off < 0 || off + qsizetype(count - 1) * stride + numComps * compSize > buffers[bufIdx].size())
            return nullptr;
        return buffers[bufIdx].constData() + off;
    };

    auto readFloatN = [](const char* base, int idx, int stride, int compType, int n, float* out) {
        const char* p = base + qsizetype(idx) * stride;
        for (int c = 0; c < n; ++c) {
            if (compType == 5126) out[c] = littleFloat(p + c * 4);
            else if (compType == 5123) out[c] = float(qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(p + c * 2))) / 65535.0f;
            else if (compType == 5121) out[c] = float(quint8(p[c])) / 255.0f;
            else out[c] = 0.0f;
        }
    };

    // Build node world transforms (supports TRS and matrix)
    QVector<QMatrix4x4> localMat(nodes.size());
    QVector<int> parentIdx(nodes.size(), -1);
    for (int i = 0; i < nodes.size(); ++i) {
        const QJsonObject n = nodes[i].toObject();
        QMatrix4x4 m;
        if (n.contains(QStringLiteral("matrix"))) {
            const QJsonArray ma = n.value(QStringLiteral("matrix")).toArray();
            if (ma.size() == 16) {
                float vals[16];
                for (int k = 0; k < 16; ++k) vals[k] = float(ma[k].toDouble());
                m = QMatrix4x4(vals).transposed();
            }
        } else {
            if (n.contains(QStringLiteral("translation"))) {
                const QJsonArray t = n.value(QStringLiteral("translation")).toArray();
                if (t.size() == 3) m.translate(float(t[0].toDouble()), float(t[1].toDouble()), float(t[2].toDouble()));
            }
            if (n.contains(QStringLiteral("rotation"))) {
                const QJsonArray r = n.value(QStringLiteral("rotation")).toArray();
                if (r.size() == 4) m.rotate(QQuaternion(float(r[3].toDouble()), float(r[0].toDouble()), float(r[1].toDouble()), float(r[2].toDouble())));
            }
            if (n.contains(QStringLiteral("scale"))) {
                const QJsonArray s = n.value(QStringLiteral("scale")).toArray();
                if (s.size() == 3) m.scale(float(s[0].toDouble()), float(s[1].toDouble()), float(s[2].toDouble()));
            }
        }
        localMat[i] = m;
        for (const QJsonValue& ch : n.value(QStringLiteral("children")).toArray()) {
            const int ci = ch.toInt(-1);
            if (ci >= 0 && ci < nodes.size()) parentIdx[ci] = i;
        }
    }
    auto worldMatrix = [&](int nodeIdx) {
        QMatrix4x4 w;
        QVector<int> chain;
        int cur = nodeIdx;
        while (cur >= 0 && cur < nodes.size() && chain.size() < 64) {
            chain.push_back(cur);
            cur = parentIdx[cur];
        }
        for (int i = chain.size() - 1; i >= 0; --i) w = w * localMat[chain[i]];
        return w;
    };

    auto appendMesh = [&](int meshIdx, const QString& nodeName, const QMatrix4x4& xform) {
        if (meshIdx < 0 || meshIdx >= meshes.size()) return;
        const QJsonObject meshObj = meshes[meshIdx].toObject();
        const QString meshName = !nodeName.isEmpty() ? nodeName : meshObj.value(QStringLiteral("name")).toString();
        const QJsonArray prims = meshObj.value(QStringLiteral("primitives")).toArray();
        const QMatrix3x3 normMat = xform.normalMatrix();
        for (int pi = 0; pi < prims.size(); ++pi) {
            const QJsonObject prim = prims[pi].toObject();
            if (prim.value(QStringLiteral("mode")).toInt(4) != 4) continue; // TRIANGLES
            const QJsonObject attrs = prim.value(QStringLiteral("attributes")).toObject();
            int posCount = 0, posType = 0, posComps = 0, posStride = 0;
            const char* posData = readAccessorData(attrs.value(QStringLiteral("POSITION")).toInt(-1), posCount, posType, posComps, posStride);
            if (!posData || posComps < 3) continue;
            int nCount = 0, nType = 0, nComps = 0, nStride = 0;
            const char* nData = readAccessorData(attrs.value(QStringLiteral("NORMAL")).toInt(-1), nCount, nType, nComps, nStride);
            int uv0Count = 0, uv0Type = 0, uv0Comps = 0, uv0Stride = 0;
            const char* uv0Data = readAccessorData(attrs.value(QStringLiteral("TEXCOORD_0")).toInt(-1), uv0Count, uv0Type, uv0Comps, uv0Stride);
            int uv1Count = 0, uv1Type = 0, uv1Comps = 0, uv1Stride = 0;
            const char* uv1Data = readAccessorData(attrs.value(QStringLiteral("TEXCOORD_1")).toInt(-1), uv1Count, uv1Type, uv1Comps, uv1Stride);

            PreviewSubmesh sm;
            sm.name = meshName.isEmpty() ? QStringLiteral("Mesh %1").arg(result.submeshes.size() + 1) : meshName;
            if (prims.size() > 1) sm.name += QStringLiteral(":%1").arg(pi);
            const int matIdx = prim.value(QStringLiteral("material")).toInt(-1);
            if (matIdx >= 0 && matIdx < materials.size())
                sm.materialPath = materials[matIdx].toObject().value(QStringLiteral("name")).toString();
            sm.origin = xform.map(QVector3D(0.0f, 0.0f, 0.0f));
            sm.firstIndex = result.indices.size();

            const quint32 baseVert = quint32(result.vertices.size());
            result.vertices.reserve(result.vertices.size() + posCount);
            for (int v = 0; v < posCount; ++v) {
                float p3[3]{}; readFloatN(posData, v, posStride, posType, 3, p3);
                PreviewVertex pv;
                pv.position = xform.map(QVector3D(p3[0], p3[1], p3[2]));
                if (nData && v < nCount && nComps >= 3) {
                    float n3[3]{}; readFloatN(nData, v, nStride, nType, 3, n3);
                    const QVector3D wn(
                        normMat(0, 0) * n3[0] + normMat(0, 1) * n3[1] + normMat(0, 2) * n3[2],
                        normMat(1, 0) * n3[0] + normMat(1, 1) * n3[1] + normMat(1, 2) * n3[2],
                        normMat(2, 0) * n3[0] + normMat(2, 1) * n3[1] + normMat(2, 2) * n3[2]);
                    pv.normal = wn.normalized();
                }
                if (uv0Data && v < uv0Count && uv0Comps >= 2) {
                    float t2[2]{}; readFloatN(uv0Data, v, uv0Stride, uv0Type, 2, t2);
                    pv.uv0 = QVector2D(t2[0], t2[1]);
                    pv.uv1 = pv.uv0;
                }
                if (uv1Data && v < uv1Count && uv1Comps >= 2) {
                    float t2[2]{}; readFloatN(uv1Data, v, uv1Stride, uv1Type, 2, t2);
                    pv.uv1 = QVector2D(t2[0], t2[1]);
                    result.hasUv1 = true;
                }
                result.vertices.push_back(pv);
            }

            if (prim.contains(QStringLiteral("indices"))) {
                int iCount = 0, iType = 0, iComps = 0, iStride = 0;
                const char* iData = readAccessorData(prim.value(QStringLiteral("indices")).toInt(-1), iCount, iType, iComps, iStride);
                if (iData) {
                    result.indices.reserve(result.indices.size() + iCount);
                    for (int k = 0; k < iCount; ++k) {
                        const char* p = iData + qsizetype(k) * iStride;
                        quint32 idx = 0;
                        if (iType == 5125) idx = qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(p));
                        else if (iType == 5123) idx = qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(p));
                        else if (iType == 5121) idx = quint8(p[0]);
                        if (int(idx) < posCount) result.indices.push_back(baseVert + idx);
                    }
                }
            } else {
                for (int k = 0; k < posCount; ++k) result.indices.push_back(baseVert + quint32(k));
            }
            sm.indexCount = result.indices.size() - sm.firstIndex;
            if (sm.indexCount >= 3) result.submeshes.push_back(sm);
        }
    };

    bool anyNodeMesh = false;
    for (int i = 0; i < nodes.size(); ++i) {
        const QJsonObject n = nodes[i].toObject();
        if (n.contains(QStringLiteral("mesh"))) {
            anyNodeMesh = true;
            appendMesh(n.value(QStringLiteral("mesh")).toInt(-1), n.value(QStringLiteral("name")).toString(), worldMatrix(i));
        }
    }
    if (!anyNodeMesh) {
        for (int i = 0; i < meshes.size(); ++i) appendMesh(i, QString(), QMatrix4x4());
    }
    if (!result.isValid()) {
        if (error) *error = QStringLiteral("No triangle geometry found in glTF / GLB file.");
        return {};
    }
    generateMissingNormals(result);
    generateTangents(result);
    normalizeAndCenter(result);
    result.diagnostics << QStringLiteral("glTF static preview: %1 vertices, %2 triangles, %3 submeshes.")
        .arg(result.vertices.size()).arg(result.indices.size() / 3).arg(result.submeshes.size());
    return result;
}

bool isSupportedMeshExtension(const QString& path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    return ext == QLatin1String("nif") || ext == QLatin1String("fbx")
        || ext == QLatin1String("obj") || ext == QLatin1String("gltf") || ext == QLatin1String("glb");
}

PreviewMesh loadStaticMesh(const QString& path, QString* error)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext == QLatin1String("nif")) return loadStaticNif(path, error);
    if (ext == QLatin1String("fbx")) return loadStaticFbx(path, error);
    if (ext == QLatin1String("obj")) return loadStaticObj(path, error);
    if (ext == QLatin1String("gltf") || ext == QLatin1String("glb")) return loadStaticGltf(path, error);
    if (error) *error = QStringLiteral("Unsupported mesh format: .%1 (supported: .nif, .fbx, .obj, .gltf, .glb)").arg(ext);
    return {};
}

} // namespace PreviewMeshes
