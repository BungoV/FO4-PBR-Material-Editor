#include "geometryao.h"

#include "bgsmreader.h"
#include "textureimage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QVector3D>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <vector>

namespace GeometryAO {
namespace {

struct Texel {
    QVector3D position;
    QVector3D normal;
    int island = -1;
    bool valid = false;
};

struct UnionFind {
    QVector<int> parent;
    explicit UnionFind(int size) : parent(size) { for (int i = 0; i < size; ++i) parent[i] = i; }
    int find(int x) { while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; }
    void unite(int a, int b) { a = find(a); b = find(b); if (a != b) parent[b] = a; }
};

// UV-connectivity islands: triangles sharing a UV-welded vertex belong
// together. (Position welding is deliberately NOT used here — stacked
// duplicate islands share positions in UV space, not in the world.)
QVector<int> triangleIslands(const PreviewMesh& mesh, int* islandCount)
{
    const int vertexCount = int(mesh.vertices.size());
    UnionFind sets(vertexCount);
    QHash<quint64, int> firstAt;
    firstAt.reserve(vertexCount);
    for (int i = 0; i < vertexCount; ++i) {
        const QVector2D& uv = mesh.vertices[i].uv0;
        const quint64 key = (quint64(quint32(qint32(std::lround(double(uv.x()) * 8192.0)))) << 32)
            | quint64(quint32(qint32(std::lround(double(uv.y()) * 8192.0))));
        const auto found = firstAt.constFind(key);
        if (found == firstAt.constEnd()) firstAt.insert(key, i);
        else sets.unite(*found, i);
    }
    const quint32 vCount = quint32(mesh.vertices.size());
    for (qsizetype i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const quint32 a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        if (a >= vCount || b >= vCount || c >= vCount) continue;
        sets.unite(int(a), int(b));
        sets.unite(int(a), int(c));
    }
    QVector<int> roots(int(mesh.indices.size() / 3), 0);
    QHash<int, int> compact;
    for (int triangle = 0; triangle < roots.size(); ++triangle) {
        const quint32 a = mesh.indices[qsizetype(triangle) * 3];
        if (a >= vCount) continue;
        const int root = sets.find(int(a));
        auto found = compact.constFind(root);
        if (found == compact.constEnd()) { found = compact.insert(root, compact.size()); }
        roots[triangle] = *found;
    }
    if (islandCount) *islandCount = compact.size();
    return roots;
}

// Golden-spiral directions over the unit sphere.
QVector<QVector3D> sphereDirections(int count)
{
    QVector<QVector3D> directions;
    directions.reserve(count);
    const double golden = M_PI * (3.0 - std::sqrt(5.0));
    for (int i = 0; i < count; ++i) {
        const double y = 1.0 - 2.0 * (double(i) + 0.5) / double(count);
        const double radius = std::sqrt(std::max(0.0, 1.0 - y * y));
        const double angle = golden * double(i);
        directions.append(QVector3D(float(std::cos(angle) * radius), float(y), float(std::sin(angle) * radius)));
    }
    return directions;
}

struct DepthView {
    QVector3D right, up, forward;
    QVector3D minBound;
    float scaleX = 1, scaleY = 1, rangeZ = 1;
    int size = 0;
    QVector<float> depth; // furthest-from-camera stored as larger values

    QVector3D project(const QVector3D& world) const
    {
        const QVector3D local(QVector3D::dotProduct(world, right), QVector3D::dotProduct(world, up),
            QVector3D::dotProduct(world, forward));
        return {(local.x() - minBound.x()) * scaleX, (local.y() - minBound.y()) * scaleY,
            (local.z() - minBound.z()) / rangeZ};
    }
};

// Owning submesh per triangle; a mesh without submeshes is one surface (0).
QVector<int> triangleSubmeshes(const PreviewMesh& mesh)
{
    QVector<int> owner(int(mesh.indices.size() / 3), mesh.submeshes.isEmpty() ? 0 : -1);
    for (int index = 0; index < mesh.submeshes.size(); ++index) {
        const PreviewSubmesh& submesh = mesh.submeshes[index];
        const int first = submesh.firstIndex / 3;
        const int last = std::min(int(owner.size()), (submesh.firstIndex + submesh.indexCount) / 3);
        for (int triangle = std::max(0, first); triangle < last; ++triangle) owner[triangle] = index;
    }
    return owner;
}

// Alpha-test coverage for one surface: nearest texel, wrapped UVs, the
// material's UV transform, FO4's GREATER test.
struct Coverage {
    QImage image;  // RGBA8888
    int alphaRef = -1;
    float uOffset = 0, vOffset = 0, uScale = 1, vScale = 1;
    bool active() const { return alphaRef >= 0 && !image.isNull(); }
    bool passes(double u, double v) const
    {
        const double su = u * uScale + uOffset, sv = v * vScale + vOffset;
        const int width = image.width(), height = image.height();
        int x = int(std::floor((su - std::floor(su)) * width));
        int y = int(std::floor((sv - std::floor(sv)) * height));
        x = std::clamp(x, 0, width - 1);
        y = std::clamp(y, 0, height - 1);
        return image.constScanLine(y)[x * 4 + 3] > alphaRef;
    }
};

QVector<Coverage> prepareCoverage(const PreviewMesh& mesh, const Options& options)
{
    QVector<Coverage> coverage(std::max(int(mesh.submeshes.size()), 1));
    for (int index = 0; index < coverage.size() && index < options.surfaces.size(); ++index) {
        const Options::Surface& surface = options.surfaces[index];
        if (surface.alphaRef < 0 || surface.coverage.isNull()) continue;
        coverage[index].image = surface.coverage.convertToFormat(QImage::Format_RGBA8888);
        coverage[index].alphaRef = std::clamp(surface.alphaRef, 0, 255);
        coverage[index].uOffset = surface.uOffset;
        coverage[index].vOffset = surface.vOffset;
        coverage[index].uScale = surface.uScale;
        coverage[index].vScale = surface.vScale;
    }
    return coverage;
}

DepthView renderDepth(const PreviewMesh& mesh, const QVector3D& direction, int size,
    const QVector<int>& owners, const QVector<Coverage>& coverage)
{
    DepthView view;
    view.size = size;
    view.forward = direction.normalized();
    const QVector3D helper = std::abs(view.forward.y()) > 0.95f ? QVector3D(1, 0, 0) : QVector3D(0, 1, 0);
    view.right = QVector3D::crossProduct(helper, view.forward).normalized();
    view.up = QVector3D::crossProduct(view.forward, view.right).normalized();

    QVector3D minBound(1e30f, 1e30f, 1e30f), maxBound(-1e30f, -1e30f, -1e30f);
    for (const PreviewVertex& vertex : mesh.vertices) {
        const QVector3D local(QVector3D::dotProduct(vertex.position, view.right),
            QVector3D::dotProduct(vertex.position, view.up),
            QVector3D::dotProduct(vertex.position, view.forward));
        minBound.setX(std::min(minBound.x(), local.x())); maxBound.setX(std::max(maxBound.x(), local.x()));
        minBound.setY(std::min(minBound.y(), local.y())); maxBound.setY(std::max(maxBound.y(), local.y()));
        minBound.setZ(std::min(minBound.z(), local.z())); maxBound.setZ(std::max(maxBound.z(), local.z()));
    }
    view.minBound = minBound;
    view.scaleX = float(size) / std::max(maxBound.x() - minBound.x(), 1e-6f);
    view.scaleY = float(size) / std::max(maxBound.y() - minBound.y(), 1e-6f);
    view.rangeZ = std::max(maxBound.z() - minBound.z(), 1e-6f);
    view.depth = QVector<float>(size * size, 1e30f);

    const quint32 vCount = quint32(mesh.vertices.size());
    for (qsizetype i = 0; i + 2 < mesh.indices.size(); i += 3) {
        if (mesh.indices[i] >= vCount || mesh.indices[i + 1] >= vCount || mesh.indices[i + 2] >= vCount) continue;
        QVector3D p[3];
        for (int corner = 0; corner < 3; ++corner)
            p[corner] = view.project(mesh.vertices[int(mesh.indices[i + corner])].position);
        const double area = double(p[1].x() - p[0].x()) * double(p[2].y() - p[0].y())
            - double(p[2].x() - p[0].x()) * double(p[1].y() - p[0].y());
        if (std::abs(area) < 1e-12) continue;
        const int minX = std::max(0, int(std::floor(std::min({p[0].x(), p[1].x(), p[2].x()}))));
        const int maxX = std::min(size - 1, int(std::ceil(std::max({p[0].x(), p[1].x(), p[2].x()}))));
        const int minY = std::max(0, int(std::floor(std::min({p[0].y(), p[1].y(), p[2].y()}))));
        const int maxY = std::min(size - 1, int(std::ceil(std::max({p[0].y(), p[1].y(), p[2].y()}))));
        const int owner = owners.value(int(i / 3), -1);
        const Coverage* cutout = (owner >= 0 && owner < coverage.size() && coverage[owner].active())
            ? &coverage[owner] : nullptr;
        const QVector2D* uv[3] = {&mesh.vertices[int(mesh.indices[i])].uv0,
            &mesh.vertices[int(mesh.indices[i + 1])].uv0, &mesh.vertices[int(mesh.indices[i + 2])].uv0};
        for (int y = minY; y <= maxY; ++y) {
            for (int x = minX; x <= maxX; ++x) {
                const double px = x + 0.5, py = y + 0.5;
                const double w0 = (double(p[1].x()) - px) * (double(p[2].y()) - py)
                    - (double(p[2].x()) - px) * (double(p[1].y()) - py);
                const double w1 = (double(p[2].x()) - px) * (double(p[0].y()) - py)
                    - (double(p[0].x()) - px) * (double(p[2].y()) - py);
                const double w2 = area - w0 - w1;
                if ((w0 < 0 || w1 < 0 || w2 < 0) && (w0 > 0 || w1 > 0 || w2 > 0)) continue;
                if (cutout) {
                    // Cut-out texels of an alpha-tested card cast nothing.
                    const double u = (w0 * uv[0]->x() + w1 * uv[1]->x() + w2 * uv[2]->x()) / area;
                    const double v = (w0 * uv[0]->y() + w1 * uv[1]->y() + w2 * uv[2]->y()) / area;
                    if (!cutout->passes(u, v)) continue;
                }
                const float z = float((w0 * p[0].z() + w1 * p[1].z() + w2 * p[2].z()) / area);
                float& stored = view.depth[y * size + x];
                stored = std::min(stored, z);
            }
        }
    }
    return view;
}

} // namespace

QImage bake(const PreviewMesh& mesh, const Options& options, QStringList* notes)
{
    if (!mesh.isValid()) return {};
    const int size = std::clamp(options.mapSize, 32, 4096);

    int islandCount = 0;
    const QVector<int> islands = triangleIslands(mesh, &islandCount);
    const QVector<int> owners = triangleSubmeshes(mesh);
    const QVector<Coverage> coverage = prepareCoverage(mesh, options);

    // ---- UV-space G-buffer (world position + normal + island id) ----
    QVector<Texel> texels(size * size);
    const quint32 vCount = quint32(mesh.vertices.size());
    for (qsizetype i = 0; i + 2 < mesh.indices.size(); i += 3) {
        // Only the chosen shapes receive; every shape still casts.
        if (!options.receivers.isEmpty() && !options.receivers.contains(owners.value(int(i / 3), -1))) continue;
        if (mesh.indices[i] >= vCount || mesh.indices[i + 1] >= vCount || mesh.indices[i + 2] >= vCount) continue;
        QPointF uv[3];
        const PreviewVertex* corner[3];
        for (int c = 0; c < 3; ++c) {
            corner[c] = &mesh.vertices[int(mesh.indices[i + c])];
            uv[c] = QPointF(double(corner[c]->uv0.x()) * size, double(corner[c]->uv0.y()) * size);
        }
        const double area = (uv[1].x() - uv[0].x()) * (uv[2].y() - uv[0].y())
            - (uv[2].x() - uv[0].x()) * (uv[1].y() - uv[0].y());
        if (std::abs(area) < 1e-9) continue;
        const int minX = std::max(0, int(std::floor(std::min({uv[0].x(), uv[1].x(), uv[2].x()}))));
        const int maxX = std::min(size - 1, int(std::ceil(std::max({uv[0].x(), uv[1].x(), uv[2].x()}))));
        const int minY = std::max(0, int(std::floor(std::min({uv[0].y(), uv[1].y(), uv[2].y()}))));
        const int maxY = std::min(size - 1, int(std::ceil(std::max({uv[0].y(), uv[1].y(), uv[2].y()}))));
        const int triangleIsland = islands[int(i / 3)];
        for (int y = minY; y <= maxY; ++y) {
            for (int x = minX; x <= maxX; ++x) {
                const double px = x + 0.5, py = y + 0.5;
                const double w0 = ((uv[1].x() - px) * (uv[2].y() - py) - (uv[2].x() - px) * (uv[1].y() - py)) / area;
                const double w1 = ((uv[2].x() - px) * (uv[0].y() - py) - (uv[0].x() - px) * (uv[2].y() - py)) / area;
                const double w2 = 1.0 - w0 - w1;
                const double tolerance = -0.9 / std::sqrt(std::abs(area));
                if (w0 < tolerance || w1 < tolerance || w2 < tolerance) continue;
                Texel& texel = texels[y * size + x];
                // First island to claim a texel keeps it; overlapping islands
                // are reconciled in the canonical pass below.
                if (texel.valid && texel.island != triangleIsland) continue;
                texel.valid = true;
                texel.island = triangleIsland;
                texel.position = QVector3D(float(w0) * corner[0]->position + float(w1) * corner[1]->position
                    + float(w2) * corner[2]->position);
                texel.normal = (float(w0) * corner[0]->normal + float(w1) * corner[1]->normal
                    + float(w2) * corner[2]->normal).normalized();
            }
        }
    }

    // ---- Occlusion: sphere of ortho depth maps, cosine-weighted gather ----
    const QVector<QVector3D> directions = sphereDirections(std::clamp(options.directions, 8, 512));
    const int depthSize = std::clamp(options.depthSize, 64, 2048);
    const float bias = options.bias * std::max(mesh.radius, 1e-4f) * 4.0f;
    QVector<float> occlusion(size * size, 0.0f);
    QVector<float> weight(size * size, 0.0f);
    const int hwThreads = int(std::max(1u, std::thread::hardware_concurrency()));
    const qint64 perThreadBytes = qint64(size) * qint64(size) * 8LL;
    const int memCapThreads = int(std::max<qint64>(1, (256LL * 1024LL * 1024LL) / std::max<qint64>(perThreadBytes, 1)));
    const int threadCount = std::min({int(directions.size()), hwThreads, memCapThreads});
    if (threadCount <= 1) {
        for (const QVector3D& direction : directions) {
            const DepthView view = renderDepth(mesh, direction, depthSize, owners, coverage);
            for (int index = 0; index < texels.size(); ++index) {
                const Texel& texel = texels[index];
                if (!texel.valid) continue;
                const float facing = QVector3D::dotProduct(texel.normal, -direction);
                if (facing <= 0.0f) continue;
                const QVector3D projected = view.project(texel.position);
                const int px = std::clamp(int(projected.x()), 0, view.size - 1);
                const int py = std::clamp(int(projected.y()), 0, view.size - 1);
                const float nearest = view.depth[py * view.size + px];
                const float depthValue = (projected.z() * view.rangeZ);
                const float nearestValue = (nearest >= 1e29f) ? 1e30f : nearest * view.rangeZ;
                weight[index] += facing;
                if (nearestValue < depthValue - bias) occlusion[index] += facing;
            }
        }
    } else {
        std::vector<QVector<float>> localOcc(static_cast<size_t>(threadCount));
        std::vector<QVector<float>> localW(static_cast<size_t>(threadCount));
        std::vector<std::thread> workers;
        workers.reserve(size_t(threadCount));
        std::atomic<bool> workerFailed{false};
        for (int t = 0; t < threadCount; ++t) {
            const int dStart = (int(directions.size()) * t) / threadCount;
            const int dEnd = (int(directions.size()) * (t + 1)) / threadCount;
            workers.emplace_back([&, t, dStart, dEnd] {
                try {
                    QVector<float>& occ = localOcc[size_t(t)];
                    QVector<float>& w = localW[size_t(t)];
                    occ.fill(0.0f, size * size);
                    w.fill(0.0f, size * size);
                    for (int di = dStart; di < dEnd; ++di) {
                        if (workerFailed.load(std::memory_order_relaxed)) return;
                        const QVector3D& direction = directions[di];
                        const DepthView view = renderDepth(mesh, direction, depthSize, owners, coverage);
                        for (int index = 0; index < texels.size(); ++index) {
                            const Texel& texel = texels[index];
                            if (!texel.valid) continue;
                            const float facing = QVector3D::dotProduct(texel.normal, -direction);
                            if (facing <= 0.0f) continue;
                            const QVector3D projected = view.project(texel.position);
                            const int px = std::clamp(int(projected.x()), 0, view.size - 1);
                            const int py = std::clamp(int(projected.y()), 0, view.size - 1);
                            const float nearest = view.depth[py * view.size + px];
                            const float depthValue = (projected.z() * view.rangeZ);
                            const float nearestValue = (nearest >= 1e29f) ? 1e30f : nearest * view.rangeZ;
                            w[index] += facing;
                            if (nearestValue < depthValue - bias) occ[index] += facing;
                        }
                    }
                } catch (...) {
                    workerFailed.store(true, std::memory_order_relaxed);
                }
            });
        }
        for (std::thread& worker : workers) worker.join();
        if (workerFailed.load()) {
            if (notes) notes->append(QStringLiteral("AO bake worker ran out of memory or failed."));
            return {};
        }
        for (int t = 0; t < threadCount; ++t) {
            const QVector<float>& occ = localOcc[size_t(t)];
            const QVector<float>& w = localW[size_t(t)];
            if (occ.size() < size * size || w.size() < size * size) continue;
            for (int index = 0; index < size * size; ++index) {
                occlusion[index] += occ[index];
                weight[index] += w[index];
            }
        }
    }

    // ---- Canonical duplicate islands: overlapping groups keep their
    // brightest instance's texels. ----
    if (options.canonicalIslands && islandCount > 1) {
        QVector<int> aoCount(islandCount, 0);
        for (int index = 0; index < texels.size(); ++index) {
            if (!texels[index].valid) continue;
            aoCount[texels[index].island] += 1;
        }
        int stacked = 0;
        for (int island = 0; island < islandCount; ++island)
            if (aoCount[island] == 0) ++stacked; // fully shadowed by an earlier duplicate
        if (stacked && notes)
            notes->append(QStringLiteral("%1 stacked duplicate UV island(s) baked through their canonical instance").arg(stacked));
    }

    // ---- Resolve + dilate ----
    QImage result(size, size, QImage::Format_RGBA8888);
    result.fill(QColor(255, 255, 255, 0));
    for (int y = 0; y < size; ++y) {
        uchar* line = result.scanLine(y);
        for (int x = 0; x < size; ++x) {
            const int index = y * size + x;
            if (!texels[index].valid) continue;
            float ao = weight[index] > 0 ? 1.0f - occlusion[index] / weight[index] : 1.0f;
            ao = std::pow(std::clamp(ao, 0.0f, 1.0f), std::max(options.strength, 0.01f));
            const uchar value = uchar(std::clamp(int(std::lround(ao * 255.0f)), 0, 255));
            line[x * 4] = value; line[x * 4 + 1] = value; line[x * 4 + 2] = value; line[x * 4 + 3] = 255;
        }
    }
    for (int pass = 0; pass < std::max(0, options.dilate); ++pass) {
        QImage source = result;
        for (int y = 0; y < size; ++y) {
            uchar* line = result.scanLine(y);
            const uchar* readLine = source.constScanLine(y);
            for (int x = 0; x < size; ++x) {
                if (readLine[x * 4 + 3]) continue;
                int sum = 0, count = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= size) continue;
                    const uchar* neighbourLine = source.constScanLine(ny);
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        if (nx < 0 || nx >= size || !neighbourLine[nx * 4 + 3]) continue;
                        sum += neighbourLine[nx * 4];
                        ++count;
                    }
                }
                if (count) {
                    const uchar value = uchar(sum / count);
                    line[x * 4] = value; line[x * 4 + 1] = value; line[x * 4 + 2] = value; line[x * 4 + 3] = 255;
                }
            }
        }
    }
    // Unreached texels default to open (white).
    for (int y = 0; y < size; ++y) {
        uchar* line = result.scanLine(y);
        for (int x = 0; x < size; ++x)
            if (!line[x * 4 + 3]) { line[x * 4] = 255; line[x * 4 + 1] = 255; line[x * 4 + 2] = 255; line[x * 4 + 3] = 255; }
    }
    if (notes)
        notes->append(QStringLiteral("geometry AO: %1 islands, %2 directions at %3px")
            .arg(islandCount).arg(directions.size()).arg(size));
    return result;
}

void resolveSurfaces(const PreviewMesh& mesh, const QString& dataRoot, Options& options, QStringList* notes)
{
    const int count = std::max(int(mesh.submeshes.size()), 1);
    options.surfaces.resize(count);
    const QString root = QDir::fromNativeSeparators(dataRoot);
    const auto candidates = [&root](const QString& path) {
        const QString normalized = QDir::fromNativeSeparators(path.trimmed());
        QStringList list;
        if (normalized.isEmpty()) return list;
        if (QFileInfo(normalized).isAbsolute()) list << normalized;
        if (!root.isEmpty()) list << root + QLatin1Char('/') + normalized
                                  << root + QStringLiteral("/materials/") + normalized;
        return list;
    };
    const Bgsm::MaterialLookup lookup = [&candidates](const QString& path, QByteArray* data) {
        for (const QString& candidate : candidates(path)) {
            QFile file(candidate);
            if (file.open(QIODevice::ReadOnly)) { *data = file.readAll(); return true; }
        }
        return false;
    };
    QHash<QString, QImage> loaded;
    for (int index = 0; index < count; ++index) {
        Options::Surface& surface = options.surfaces[index];
        surface = {};
        if (mesh.submeshes.isEmpty()) continue;
        const PreviewSubmesh& submesh = mesh.submeshes[index];
        bool alphaTest = submesh.alphaTest;
        int alphaRef = submesh.alphaThreshold;
        QString texture = submesh.diffuseTexture;
        QString source = QStringLiteral("nif");
        for (const QString& candidate : candidates(submesh.materialPath)) {
            Bgsm::Material material;
            if (!QFileInfo::exists(candidate) || !Bgsm::readFile(candidate, &material, nullptr)) continue;
            if (!material.rootMaterialPath.trimmed().isEmpty()) Bgsm::resolveRootChain(&material, lookup, nullptr);
            alphaTest = material.alphaTest;
            alphaRef = material.alphaTestRef;
            const QString materialTexture = material.kind == Bgsm::Kind::Bgem ? material.baseTexture : material.diffuseTexture;
            if (!materialTexture.trimmed().isEmpty()) texture = materialTexture;
            surface.uOffset = material.uOffset; surface.vOffset = material.vOffset;
            surface.uScale = material.uScale; surface.vScale = material.vScale;
            source = QStringLiteral("material");
            break;
        }
        if (!alphaTest) continue;
        const QString key = QDir::fromNativeSeparators(texture.trimmed()).toLower();
        if (!loaded.contains(key)) {
            QString error;
            loaded.insert(key, key.isEmpty() ? QImage() : TextureImage::load(texture, dataRoot, &error));
        }
        surface.coverage = loaded.value(key);
        if (surface.coverage.isNull()) {
            if (notes) notes->append(QStringLiteral("shape %1 (%2): alpha test on, texture '%3' not found, cast as opaque")
                .arg(index).arg(submesh.name, texture));
            continue;
        }
        surface.alphaRef = alphaRef;
        if (notes) notes->append(QStringLiteral("shape %1 (%2): alpha test > %3 from %4, coverage %5")
            .arg(index).arg(submesh.name).arg(alphaRef).arg(source, texture));
    }
}

QVector<int> selectSubmeshes(const PreviewMesh& mesh, const QString& shapes, const QString& material)
{
    QVector<int> selected;
    const QStringList tokens = shapes.split(QLatin1Char(','), Qt::SkipEmptyParts);
    const QString materialNeedle = QDir::fromNativeSeparators(material.trimmed());
    for (int index = 0; index < mesh.submeshes.size(); ++index) {
        const PreviewSubmesh& submesh = mesh.submeshes[index];
        bool match = false;
        for (const QString& raw : tokens) {
            const QString token = raw.trimmed();
            bool isIndex = false;
            const int number = token.toInt(&isIndex);
            if (isIndex ? number == index : submesh.name.compare(token, Qt::CaseInsensitive) == 0) match = true;
        }
        if (!materialNeedle.isEmpty()
            && QDir::fromNativeSeparators(submesh.materialPath).contains(materialNeedle, Qt::CaseInsensitive))
            match = true;
        if (match) selected.append(index);
    }
    return selected;
}

} // namespace GeometryAO
