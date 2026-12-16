#pragma once

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <future>
#include <map>
#include <queue>
#include <thread>
#include <tuple>
#include <vector>

#include "dragnumericedit.h"
#include "previewmesh.h"

namespace NormalToAo {

struct Params {
    float radius = 16.0f;       // GTAO horizon search radius in texels (Bungo's Tools default)
    float strength = 1.0f;      // live AO strength: ao = clamp(1 - strength * occ, 0, 1)
    float cavity = 0.0f;        // optional fine-scale divergence cavity darkening
    float fade = 0.0f;          // optional outer-edge falloff share [0..1] (0 = sharp Cycles match)
    int slices = 8;             // GTAO slice count (8 slices = 16 half-directions)
    bool directX = true;        // true = DirectX / FO4 (Y-), false = OpenGL (Y+)
    bool tileable = true;       // wrap UVs across edges (map-only mode)
    bool sixteenBit = false;    // save 16-bit Grayscale16 PNG to preserve subtle gradients
    bool meshAware = false;     // decode normal map against mesh normals/tangents & strip smooth-edge compensation
    bool worldRadius = true;    // scale radius per UV island for uniform world-space reach
    bool insideCorners = true;  // add analytical inside-corner wall occlusion from the mesh itself
};

struct BakedField {
    int w = 0;
    int h = 0;
    std::vector<float> occ;  // raw GTAO + inside-corner occlusion [0..1]
    std::vector<float> cav;  // fine-scale normal divergence cavity [0..1]
};

// In-place radix-2 Cooley-Tukey FFT (forward or inverse)
inline void fft1d(std::complex<double>* data, int n, bool inverse)
{
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }
    const double sign = inverse ? 1.0 : -1.0;
    for (int len = 2; len <= n; len <<= 1) {
        const double ang = sign * (6.28318530717958647692 / double(len));
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (int i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            const int half = len >> 1;
            for (int j = 0; j < half; ++j) {
                const std::complex<double> u = data[i + j];
                const std::complex<double> v = data[i + j + half] * w;
                data[i + j] = u + v;
                data[i + j + half] = u - v;
                w *= wlen;
            }
        }
    }
    if (inverse) {
        const double invN = 1.0 / double(n);
        for (int i = 0; i < n; ++i) data[i] *= invN;
    }
}

inline int nextPow2(int n)
{
    int p = 1;
    while (p < n) p <<= 1;
    return p;
}

// Parallel 2D FFT (rows then columns)
inline void fft2d(std::vector<std::complex<double>>& buf, int fw, int fh, bool inverse)
{
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const int workers = (fw * fh >= 16384) ? int(std::min(hw, 16u)) : 1;

    auto doRows = [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            fft1d(buf.data() + size_t(y) * size_t(fw), fw, inverse);
    };
    if (workers <= 1) {
        doRows(0, fh);
    } else {
        std::vector<std::future<void>> futs;
        const int chunk = (fh + workers - 1) / workers;
        for (int t = 0; t < workers; ++t) {
            const int ys = t * chunk, ye = std::min(fh, ys + chunk);
            if (ys < ye) futs.push_back(std::async(std::launch::async, doRows, ys, ye));
        }
        for (auto& f : futs) f.get();
    }

    auto doCols = [&](int x0, int x1) {
        std::vector<std::complex<double>> col(static_cast<size_t>(fh));
        for (int x = x0; x < x1; ++x) {
            for (int y = 0; y < fh; ++y) col[size_t(y)] = buf[size_t(y) * size_t(fw) + size_t(x)];
            fft1d(col.data(), fh, inverse);
            for (int y = 0; y < fh; ++y) buf[size_t(y) * size_t(fw) + size_t(x)] = col[size_t(y)];
        }
    };
    if (workers <= 1) {
        doCols(0, fw);
    } else {
        std::vector<std::future<void>> futs;
        const int chunk = (fw + workers - 1) / workers;
        for (int t = 0; t < workers; ++t) {
            const int xs = t * chunk, xe = std::min(fw, xs + chunk);
            if (xs < xe) futs.push_back(std::async(std::launch::async, doCols, xs, xe));
        }
        for (auto& f : futs) f.get();
    }
}

// Frankot-Chellappa Poisson height integration (exact match to Bungo's Tools _nmao_poisson)
inline std::vector<float> poissonHeight(const std::vector<float>& gx, const std::vector<float>& gy, int w, int h, bool tileable)
{
    const int fw = tileable ? nextPow2(w) : nextPow2(w * 2);
    const int fh = tileable ? nextPow2(h) : nextPow2(h * 2);

    std::vector<std::complex<double>> fgx(size_t(fw) * size_t(fh), {0.0, 0.0});
    std::vector<std::complex<double>> fgy(size_t(fw) * size_t(fh), {0.0, 0.0});

    if (tileable && fw == w && fh == h) {
        for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
            fgx[i] = {double(gx[i]), 0.0};
            fgy[i] = {double(gy[i]), 0.0};
        }
    } else {
        auto mirrorIdx = [](int v, int limit, int& sign) -> int {
            sign = 1;
            if (v < limit) return v;
            const int ref = 2 * limit - 1 - v;
            if (ref >= 0 && ref < limit) { sign = -1; return ref; }
            return limit - 1;
        };
        for (int y = 0; y < fh; ++y) {
            int sy = 1;
            const int srcY = tileable ? (y % h) : mirrorIdx(y, h, sy);
            for (int x = 0; x < fw; ++x) {
                int sx = 1;
                const int srcX = tileable ? (x % w) : mirrorIdx(x, w, sx);
                const size_t si = size_t(srcY) * size_t(w) + size_t(srcX);
                const size_t di = size_t(y) * size_t(fw) + size_t(x);
                fgx[di] = {double(gx[si]) * double(sx), 0.0};
                fgy[di] = {double(gy[si]) * double(sy), 0.0};
            }
        }
    }

    fft2d(fgx, fw, fh, false);
    fft2d(fgy, fw, fh, false);

    constexpr double kTwoPi = 6.28318530717958647692;
    std::vector<double> wx(static_cast<size_t>(fw)), wy(static_cast<size_t>(fh));
    for (int x = 0; x < fw; ++x) wx[size_t(x)] = kTwoPi * double(x <= fw / 2 ? x : x - fw) / double(fw);
    for (int y = 0; y < fh; ++y) wy[size_t(y)] = kTwoPi * double(y <= fh / 2 ? y : y - fh) / double(fh);

    for (int y = 0; y < fh; ++y) {
        const double wyv = wy[size_t(y)];
        const double wy2 = wyv * wyv;
        for (int x = 0; x < fw; ++x) {
            const size_t idx = size_t(y) * size_t(fw) + size_t(x);
            if (x == 0 && y == 0) {
                fgx[idx] = {0.0, 0.0};
                continue;
            }
            const double wxv = wx[size_t(x)];
            const double den = wxv * wxv + wy2;
            const std::complex<double> num = std::complex<double>(0.0, -wxv) * fgx[idx]
                                           + std::complex<double>(0.0, -wyv) * fgy[idx];
            fgx[idx] = num / den;
        }
    }

    fft2d(fgx, fw, fh, true);

    std::vector<float> height(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            height[size_t(y) * size_t(w) + size_t(x)] = float(fgx[size_t(y) * size_t(fw) + size_t(x)].real());
        }
    }
    return height;
}

// Core GTAO horizon visibility pass over slopes + Poisson height field, with optional per-texel island mask and per-texel radius
inline BakedField runGtaoOnSlopes(const std::vector<float>& gx, const std::vector<float>& gy,
                                  int w, int h, const Params& p, float radiusScale,
                                  const std::vector<int>* islandMap = nullptr,
                                  const std::vector<float>* perTexelRadius = nullptr)
{
    BakedField out;
    out.w = w;
    out.h = h;
    out.occ.assign(size_t(w) * size_t(h), 0.0f);
    out.cav.assign(size_t(w) * size_t(h), 0.0f);

    std::vector<float> nxArr(size_t(w) * size_t(h));
    std::vector<float> nyArr(size_t(w) * size_t(h));
    std::vector<float> nzArr(size_t(w) * size_t(h));
    for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
        const float inv = 1.0f / std::sqrt(1.0f + gx[i] * gx[i] + gy[i] * gy[i]);
        nxArr[i] = -gx[i] * inv;
        nyArr[i] = -gy[i] * inv;
        nzArr[i] = inv;
    }

    const bool tile = p.tileable && (islandMap == nullptr);
    const std::vector<float> hgt = poissonHeight(gx, gy, w, h, tile);

    const float baseR = std::max(1.5f, p.radius * radiusScale);
    const float maxR = perTexelRadius ? (baseR * 4.0f) : baseR;
    const int slices = std::clamp(p.slices, 4, 16);
    constexpr float kRatio = 1.15f;
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kHalfPi = 1.57079632679489661923f;

    std::vector<float> dists;
    for (float s = 1.0f; s < maxR; s *= kRatio) dists.push_back(s);
    dists.push_back(maxR);

    struct SliceDir {
        float dx, dy;
        std::vector<std::tuple<int, int, float>> posOffsets;
        std::vector<std::tuple<int, int, float>> negOffsets;
    };
    std::vector<SliceDir> sliceDirs(static_cast<size_t>(slices));
    for (int i = 0; i < slices; ++i) {
        const float phi = kPi * (float(i) + 0.5f) / float(slices);
        const float dx = std::cos(phi);
        const float dy = std::sin(phi);
        sliceDirs[size_t(i)].dx = dx;
        sliceDirs[size_t(i)].dy = dy;
        auto fillSide = [&](float sg, std::vector<std::tuple<int, int, float>>& dst) {
            for (float s : dists) {
                const int ox = int(std::lround(sg * s * dx));
                const int oy = int(std::lround(sg * s * dy));
                if (ox == 0 && oy == 0) continue;
                if (dst.empty() || std::get<0>(dst.back()) != ox || std::get<1>(dst.back()) != oy)
                    dst.emplace_back(ox, oy, std::hypot(float(ox), float(oy)));
            }
        };
        fillSide(1.0f, sliceDirs[size_t(i)].posOffsets);
        fillSide(-1.0f, sliceDirs[size_t(i)].negOffsets);
    }

    auto sampleCoord = [](int v, int limit, bool wrap) -> int {
        if (wrap) {
            int m = v % limit;
            return (m < 0) ? (m + limit) : m;
        }
        return std::clamp(v, 0, limit - 1);
    };

    const float fade = std::clamp(p.fade, 0.0f, 1.0f);
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const int workers = (w * h >= 16384) ? int(std::min(hw, 16u)) : 1;

    auto processRows = [&](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            const int ym1 = sampleCoord(y - 1, h, tile);
            const int yp1 = sampleCoord(y + 1, h, tile);
            for (int x = 0; x < w; ++x) {
                const size_t idx = size_t(y) * size_t(w) + size_t(x);
                const int myIsl = islandMap ? (*islandMap)[idx] : 0;
                if (islandMap && myIsl < 0) continue;
                const float R = perTexelRadius ? std::max(1.5f, (*perTexelRadius)[idx] * radiusScale) : baseR;
                const float h0 = hgt[idx];
                const float nx = nxArr[idx], ny = nyArr[idx], nz = nzArr[idx];
                float acc = 0.0f;

                for (int si = 0; si < slices; ++si) {
                    const SliceDir& sd = sliceDirs[size_t(si)];
                    const float np_ = nx * sd.dx + ny * sd.dy;
                    const float lenp = std::sqrt(np_ * np_ + nz * nz);
                    const float gam = std::atan2(np_, nz);

                    auto traceSide = [&](const std::vector<std::tuple<int, int, float>>& offs) -> float {
                        float best = -kHalfPi;
                        for (const auto& [ox, oy, dist] : offs) {
                            if (dist > R * 1.05f) break;
                            int sx = x + ox, sy = y + oy;
                            if (tile) {
                                sx = sampleCoord(sx, w, true);
                                sy = sampleCoord(sy, h, true);
                            } else if (sx < 0 || sx >= w || sy < 0 || sy >= h) {
                                break;
                            }
                            const size_t sIdx = size_t(sy) * size_t(w) + size_t(sx);
                            if (islandMap && (*islandMap)[sIdx] != myIsl) continue;
                            const float dh = hgt[sIdx] - h0;
                            const float r_ = std::sqrt(dist * dist + dh * dh);
                            float f = 0.0f;
                            if (fade > 1e-4f) f = std::clamp((R - r_) / (fade * R), 0.0f, 1.0f);
                            else f = (r_ <= R) ? 1.0f : 0.0f;
                            if (f > 0.0f) {
                                const float el = -kHalfPi + f * (std::atan2(dh, dist) + kHalfPi);
                                if (el > best) best = el;
                            }
                        }
                        return best;
                    };

                    const float horPos = traceSide(sd.posOffsets);
                    const float horNeg = traceSide(sd.negOffsets);
                    float h2 = kHalfPi - horPos;
                    float h1 = -(kHalfPi - horNeg);
                    h1 = gam + std::max(h1 - gam, -kHalfPi);
                    h2 = gam + std::min(h2 - gam, kHalfPi);
                    const float sg = std::sin(gam), cg = std::cos(gam);
                    const float a = 0.25f * (-std::cos(2.0f * h1 - gam) + cg + 2.0f * h1 * sg)
                                  + 0.25f * (-std::cos(2.0f * h2 - gam) + cg + 2.0f * h2 * sg);
                    acc += lenp * a;
                }

                const float vis = std::clamp(acc / float(slices), 0.0f, 1.0f);
                out.occ[idx] = 1.0f - vis;

                const int xm1 = sampleCoord(x - 1, w, tile);
                const int xp1 = sampleCoord(x + 1, w, tile);
                const float dNx = nxArr[size_t(y) * size_t(w) + size_t(xp1)] - nxArr[size_t(y) * size_t(w) + size_t(xm1)];
                const float dNy = nyArr[size_t(yp1) * size_t(w) + size_t(x)] - nyArr[size_t(ym1) * size_t(w) + size_t(x)];
                out.cav[idx] = std::clamp(-(dNx + dNy) * 0.25f, 0.0f, 1.0f);
            }
        }
    };

    if (workers <= 1) {
        processRows(0, h);
    } else {
        std::vector<std::future<void>> futs;
        const int chunk = (h + workers - 1) / workers;
        for (int t = 0; t < workers; ++t) {
            const int ys = t * chunk, ye = std::min(h, ys + chunk);
            if (ys < ye) futs.push_back(std::async(std::launch::async, processRows, ys, ye));
        }
        for (auto& f : futs) f.get();
    }
    return out;
}

// Map-only path (_nmAO_mapOnly)
inline BakedField bakeOcclusionField(const QImage& normalImg, const Params& p, float radiusScale = 1.0f)
{
    if (normalImg.isNull() || normalImg.width() <= 0 || normalImg.height() <= 0) return {};
    const QImage rgba = (normalImg.format() == QImage::Format_RGBA8888)
        ? normalImg : normalImg.convertToFormat(QImage::Format_RGBA8888);
    const int w = rgba.width(), h = rgba.height();
    std::vector<float> gx(size_t(w) * size_t(h)), gy(size_t(w) * size_t(h));
    const float ySign = p.directX ? 1.0f : -1.0f;
    for (int y = 0; y < h; ++y) {
        const uchar* row = rgba.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const float nx = (row[x * 4 + 0] * (1.0f / 255.0f)) * 2.0f - 1.0f;
            const float ny = ((row[x * 4 + 1] * (1.0f / 255.0f)) * 2.0f - 1.0f) * ySign;
            const float nz = std::max(std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0f)), 0.25f);
            gx[i] = std::clamp(-nx / nz, -4.0f, 4.0f);
            gy[i] = std::clamp(-ny / nz, -4.0f, 4.0f);
        }
    }
    return runGtaoOnSlopes(gx, gy, w, h, p, radiusScale);
}

// Mesh-Normal Aware path (Bungo's Tools algorithm: strips smooth-edge compensation, per-island world-space radius,
// inside-corner wall occlusion, and UV gutter dilation)
inline BakedField bakeMeshAwareField(const QImage& normalImg, const PreviewMesh& mesh, const Params& p, float radiusScale = 1.0f)
{
    if (normalImg.isNull() || !mesh.isValid() || mesh.indices.size() < 3)
        return bakeOcclusionField(normalImg, p, radiusScale);

    const QImage rgba = (normalImg.format() == QImage::Format_RGBA8888)
        ? normalImg : normalImg.convertToFormat(QImage::Format_RGBA8888);
    const int w = rgba.width(), h = rgba.height();
    const size_t nPix = size_t(w) * size_t(h);
    const int nTris = int(mesh.indices.size()) / 3;
    if (nTris <= 0) return bakeOcclusionField(normalImg, p, radiusScale);

    // 1. Build welded position IDs (tolerance 1e-4) + per-triangle geometric normals & UV islands
    struct PosKey {
        int64_t x, y, z;
        bool operator<(const PosKey& o) const {
            return std::tie(x, y, z) < std::tie(o.x, o.y, o.z);
        }
    };
    std::map<PosKey, int> posMap;
    std::vector<int> weldedId(size_t(mesh.vertices.size()));
    for (int i = 0; i < mesh.vertices.size(); ++i) {
        const QVector3D& vp = mesh.vertices[i].position;
        const PosKey pk{int64_t(std::llround(vp.x() * 10000.0)),
                        int64_t(std::llround(vp.y() * 10000.0)),
                        int64_t(std::llround(vp.z() * 10000.0))};
        auto [it, inserted] = posMap.emplace(pk, int(posMap.size()));
        weldedId[size_t(i)] = it->second;
    }

    struct TriInfo {
        int v[3];
        int wv[3];
        QVector3D faceN;
        float worldArea = 0.0f;
        float uvArea = 0.0f;
        int island = -1;
        bool hasHardEdge = false;
    };
    std::vector<TriInfo> tris(static_cast<size_t>(nTris));

    struct EdgeRec {
        int triA = -1, triB = -1;
        int vaA = -1, vbA = -1; // vertex indices in triA
        int vaB = -1, vbB = -1; // vertex indices in triB
        float bendRad = 0.0f;
        bool concave = false;
        bool hard = false;
    };
    std::map<std::pair<int, int>, int> edgeLookup;
    std::vector<EdgeRec> edges;

    // Also build UV-edge adjacency for UV island labeling
    struct UvKey {
        int64_t u, v;
        bool operator<(const UvKey& o) const { return std::tie(u, v) < std::tie(o.u, o.v); }
    };
    std::map<UvKey, int> uvVertMap;
    std::vector<int> uvVertId(size_t(mesh.vertices.size()));
    for (int i = 0; i < mesh.vertices.size(); ++i) {
        const QVector2D& uv = mesh.vertices[i].uv0;
        const UvKey uk{int64_t(std::llround(uv.x() * 10000.0)), int64_t(std::llround(uv.y() * 10000.0))};
        auto [it, ins] = uvVertMap.emplace(uk, int(uvVertMap.size()));
        uvVertId[size_t(i)] = it->second;
    }
    std::map<std::pair<int, int>, std::vector<int>> uvEdgeTris;

    for (int t = 0; t < nTris; ++t) {
        TriInfo& ti = tris[size_t(t)];
        bool validTri = true;
        for (int k = 0; k < 3; ++k) {
            const int idx = int(mesh.indices[t * 3 + k]);
            if (idx < 0 || idx >= int(mesh.vertices.size())) { validTri = false; break; }
            ti.v[k] = idx;
            ti.wv[k] = weldedId[size_t(idx)];
        }
        if (!validTri) continue;
        const QVector3D& p0 = mesh.vertices[ti.v[0]].position;
        const QVector3D& p1 = mesh.vertices[ti.v[1]].position;
        const QVector3D& p2 = mesh.vertices[ti.v[2]].position;
        const QVector3D cr = QVector3D::crossProduct(p1 - p0, p2 - p0);
        const float len = cr.length();
        ti.worldArea = 0.5f * len;
        ti.faceN = (len > 1e-8f) ? (cr / len) : QVector3D(0, 1, 0);

        const QVector2D& u0 = mesh.vertices[ti.v[0]].uv0;
        const QVector2D& u1 = mesh.vertices[ti.v[1]].uv0;
        const QVector2D& u2 = mesh.vertices[ti.v[2]].uv0;
        ti.uvArea = 0.5f * std::abs((u1.x() - u0.x()) * (u2.y() - u0.y()) - (u2.x() - u0.x()) * (u1.y() - u0.y()));

        for (int k = 0; k < 3; ++k) {
            const int a = ti.wv[k], b = ti.wv[(k + 1) % 3];
            const auto ek = std::make_pair(std::min(a, b), std::max(a, b));
            auto it = edgeLookup.find(ek);
            if (it == edgeLookup.end()) {
                const int eid = int(edges.size());
                edgeLookup.emplace(ek, eid);
                EdgeRec er;
                er.triA = t; er.vaA = ti.v[k]; er.vbA = ti.v[(k + 1) % 3];
                edges.push_back(er);
            } else if (edges[size_t(it->second)].triB < 0) {
                EdgeRec& er = edges[size_t(it->second)];
                er.triB = t; er.vaB = ti.v[k]; er.vbB = ti.v[(k + 1) % 3];
            }
            const int ua = uvVertId[size_t(ti.v[k])], ub = uvVertId[size_t(ti.v[(k + 1) % 3])];
            uvEdgeTris[{std::min(ua, ub), std::max(ua, ub)}].push_back(t);
        }
    }

    // Label UV islands by BFS over shared UV edges
    int numIslands = 0;
    std::vector<std::vector<int>> uvAdj(static_cast<size_t>(nTris));
    for (const auto& [ek, tlist] : uvEdgeTris) {
        if (tlist.size() == 2) {
            uvAdj[size_t(tlist[0])].push_back(tlist[1]);
            uvAdj[size_t(tlist[1])].push_back(tlist[0]);
        }
    }
    for (int t = 0; t < nTris; ++t) {
        if (tris[size_t(t)].island >= 0) continue;
        const int isl = numIslands++;
        std::queue<int> q;
        q.push(t);
        tris[size_t(t)].island = isl;
        while (!q.empty()) {
            const int cur = q.front(); q.pop();
            for (int nb : uvAdj[size_t(cur)]) {
                if (tris[size_t(nb)].island < 0) {
                    tris[size_t(nb)].island = isl;
                    q.push(nb);
                }
            }
        }
    }

    // Per-island texel density (texels per world unit)
    std::vector<double> islWorldArea(static_cast<size_t>(numIslands), 0.0);
    std::vector<double> islUvArea(static_cast<size_t>(numIslands), 0.0);
    for (const TriInfo& ti : tris) {
        if (ti.island >= 0) {
            islWorldArea[size_t(ti.island)] += ti.worldArea;
            islUvArea[size_t(ti.island)] += ti.uvArea;
        }
    }
    std::vector<float> islDens(static_cast<size_t>(numIslands), 1.0f);
    double densSum = 0.0;
    int densCount = 0;
    for (int i = 0; i < numIslands; ++i) {
        if (islWorldArea[size_t(i)] > 1e-8 && islUvArea[size_t(i)] > 1e-8) {
            const float d = float(std::sqrt((islUvArea[size_t(i)] * double(w) * double(h)) / islWorldArea[size_t(i)]));
            islDens[size_t(i)] = d;
            densSum += d;
            ++densCount;
        }
    }
    const float meanDens = (densCount > 0) ? float(densSum / double(densCount)) : 1.0f;

    // 2. Rasterize UV0 [0,1] triangles -> per-texel triangle ID, barycentrics, island ID
    std::vector<int> triMap(nPix, -1);
    std::vector<int> islandMap(nPix, -1);
    std::vector<float> baryU(nPix, 0.0f), baryV(nPix, 0.0f);

    for (int t = 0; t < nTris; ++t) {
        const TriInfo& ti = tris[size_t(t)];
        const QVector2D& u0 = mesh.vertices[ti.v[0]].uv0;
        const QVector2D& u1 = mesh.vertices[ti.v[1]].uv0;
        const QVector2D& u2 = mesh.vertices[ti.v[2]].uv0;
        // Skip faces outside [0, 1] UV tile (matches Bungo's Tools: UV 0-1 only)
        if (std::max({u0.x(), u1.x(), u2.x()}) < 0.0f || std::min({u0.x(), u1.x(), u2.x()}) > 1.0f
            || std::max({u0.y(), u1.y(), u2.y()}) < 0.0f || std::min({u0.y(), u1.y(), u2.y()}) > 1.0f)
            continue;

        const float x0 = u0.x() * float(w), y0 = u0.y() * float(h);
        const float x1 = u1.x() * float(w), y1 = u1.y() * float(h);
        const float x2 = u2.x() * float(w), y2 = u2.y() * float(h);
        const float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
        if (std::abs(area) < 1e-5f) continue;
        const float invArea = 1.0f / area;

        const int minX = std::clamp(int(std::floor(std::min({x0, x1, x2}))), 0, w - 1);
        const int maxX = std::clamp(int(std::ceil(std::max({x0, x1, x2}))), 0, w - 1);
        const int minY = std::clamp(int(std::floor(std::min({y0, y1, y2}))), 0, h - 1);
        const int maxY = std::clamp(int(std::ceil(std::max({y0, y1, y2}))), 0, h - 1);

        for (int py = minY; py <= maxY; ++py) {
            const float cy = float(py) + 0.5f;
            for (int px = minX; px <= maxX; ++px) {
                const float cx = float(px) + 0.5f;
                const float w1 = ((cx - x0) * (y2 - y0) - (x2 - x0) * (cy - y0)) * invArea;
                const float w2 = ((x1 - x0) * (cy - y0) - (cx - x0) * (y1 - y0)) * invArea;
                const float w0 = 1.0f - w1 - w2;
                if (w0 >= -1e-4f && w1 >= -1e-4f && w2 >= -1e-4f) {
                    const size_t idx = size_t(py) * size_t(w) + size_t(px);
                    triMap[idx] = t;
                    islandMap[idx] = ti.island;
                    baryU[idx] = w1;
                    baryV[idx] = w2;
                }
            }
        }
    }

    // 3. Classify interior edges: dihedral bend, concavity, and hard-edge compensation check
    const float ySign = p.directX ? 1.0f : -1.0f;
    auto sampleTrueNormal = [&](const QVector2D& uv, const QVector3D& N, const QVector3D& T, const QVector3D& B) -> QVector3D {
        const int px = std::clamp(int(std::floor(uv.x() * float(w))), 0, w - 1);
        const int py = std::clamp(int(std::floor(uv.y() * float(h))), 0, h - 1);
        const uchar* s = rgba.constScanLine(py) + px * 4;
        const float nx = (s[0] * (1.0f / 255.0f)) * 2.0f - 1.0f;
        const float ny = ((s[1] * (1.0f / 255.0f)) * 2.0f - 1.0f) * ySign;
        const float nz = std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0f));
        return (T * nx + B * ny + N * nz).normalized();
    };

    constexpr float kMinBendRad = 0.174532925f; // 10 degrees (Bungo's Tools default)
    constexpr float kShareHard = 0.25f;       // true normal turned < 25% of face bend -> high poly was hard

    for (EdgeRec& er : edges) {
        if (er.triA < 0 || er.triB < 0) continue;
        const TriInfo& ta = tris[size_t(er.triA)];
        const TriInfo& tb = tris[size_t(er.triB)];
        const float dotF = std::clamp(QVector3D::dotProduct(ta.faceN, tb.faceN), -1.0f, 1.0f);
        er.bendRad = std::acos(dotF);
        if (er.bendRad < kMinBendRad) continue;

        // Determine concavity: check whether triB's opposite vertex lies in front of triA's plane
        QVector3D oppB;
        for (int k = 0; k < 3; ++k) {
            if (tb.v[k] != er.vaB && tb.v[k] != er.vbB) { oppB = mesh.vertices[tb.v[k]].position; break; }
        }
        const QVector3D edgeMid = 0.5f * (mesh.vertices[er.vaA].position + mesh.vertices[er.vbA].position);
        er.concave = QVector3D::dotProduct(ta.faceN, oppB - edgeMid) > 1e-5f;

        // Check if vertex normals were smoothed across this edge, and whether the normal map compensates it back to flat
        const QVector3D nMid = (mesh.vertices[er.vaA].normal + mesh.vertices[er.vbA].normal).normalized();
        const QVector3D tMid = (mesh.vertices[er.vaA].tangent.toVector3D() + mesh.vertices[er.vbA].tangent.toVector3D()).normalized();
        const float hand = (mesh.vertices[er.vaA].tangent.w() >= 0.0f) ? 1.0f : -1.0f;
        const QVector3D bMid = QVector3D::crossProduct(nMid, tMid).normalized() * hand;
        const QVector2D uvMid = 0.5f * (mesh.vertices[er.vaA].uv0 + mesh.vertices[er.vbA].uv0);
        const QVector3D nTrue = sampleTrueNormal(uvMid, nMid, tMid, bMid);
        const float devA = std::acos(std::clamp(QVector3D::dotProduct(nTrue, ta.faceN), -1.0f, 1.0f));
        const float devB = std::acos(std::clamp(QVector3D::dotProduct(nTrue, tb.faceN), -1.0f, 1.0f));
        if (std::min(devA, devB) < er.bendRad * kShareHard) {
            er.hard = true;
            tris[size_t(er.triA)].hasHardEdge = true;
            tris[size_t(er.triB)].hasHardEdge = true;
        }
    }

    // 4. Decode N_true and re-encode against the reference frame -> detail-only slopes (gx, gy)
    std::vector<float> gx(nPix, 0.0f), gy(nPix, 0.0f);
    std::vector<float> perTexelR(nPix, p.radius);
    int coveredCount = 0;

    for (int py = 0; py < h; ++py) {
        const uchar* row = rgba.constScanLine(py);
        for (int px = 0; px < w; ++px) {
            const size_t idx = size_t(py) * size_t(w) + size_t(px);
            const int t = triMap[idx];
            if (t < 0) continue;
            ++coveredCount;
            const TriInfo& ti = tris[size_t(t)];
            const float w1 = baryU[idx], w2 = baryV[idx], w0 = 1.0f - w1 - w2;
            const PreviewVertex& v0 = mesh.vertices[ti.v[0]];
            const PreviewVertex& v1 = mesh.vertices[ti.v[1]];
            const PreviewVertex& v2 = mesh.vertices[ti.v[2]];

            const QVector3D Nmesh = (v0.normal * w0 + v1.normal * w1 + v2.normal * w2).normalized();
            QVector3D Tmesh = (v0.tangent.toVector3D() * w0 + v1.tangent.toVector3D() * w1 + v2.tangent.toVector3D() * w2);
            Tmesh = (Tmesh - Nmesh * QVector3D::dotProduct(Tmesh, Nmesh)).normalized();
            const float hand = (v0.tangent.w() >= 0.0f) ? 1.0f : -1.0f;
            const QVector3D Bmesh = QVector3D::crossProduct(Nmesh, Tmesh).normalized() * hand;

            // True object-space surface normal from normal map
            const float nx = (row[px * 4 + 0] * (1.0f / 255.0f)) * 2.0f - 1.0f;
            const float ny = ((row[px * 4 + 1] * (1.0f / 255.0f)) * 2.0f - 1.0f) * ySign;
            const float nz = std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0f));
            const QVector3D Ntrue = (Tmesh * nx + Bmesh * ny + Nmesh * nz).normalized();

            // Reference frame: flat face normal on faces with detected hard-edge compensation; smooth vertex normal on curved surfaces
            const QVector3D Nref = ti.hasHardEdge ? ti.faceN : Nmesh;
            QVector3D Tref = (Tmesh - Nref * QVector3D::dotProduct(Tmesh, Nref));
            if (Tref.lengthSquared() < 1e-6f) Tref = Tmesh;
            else Tref.normalize();
            const QVector3D Bref = QVector3D::crossProduct(Nref, Tref).normalized() * hand;

            const float rx = QVector3D::dotProduct(Ntrue, Tref);
            const float ry = QVector3D::dotProduct(Ntrue, Bref);
            const float rz = std::max(QVector3D::dotProduct(Ntrue, Nref), 0.25f);
            gx[idx] = std::clamp(-rx / rz, -4.0f, 4.0f);
            gy[idx] = std::clamp(-ry / rz, -4.0f, 4.0f);

            if (p.worldRadius && ti.island >= 0 && meanDens > 1e-4f) {
                const float scale = std::clamp(islDens[size_t(ti.island)] / meanDens, 0.25f, 4.0f);
                perTexelR[idx] = p.radius * scale;
            }
        }
    }

    if (coveredCount < 16)
        return bakeOcclusionField(normalImg, p, radiusScale);

    // Mute slopes within 2 texels of UV island borders (eliminates normal-map bake smear at seams)
    std::vector<uint8_t> borderRing(nPix, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * size_t(w) + size_t(x);
            const int isl = islandMap[idx];
            if (isl < 0) continue;
            bool nearEdge = false;
            for (int dy = -2; dy <= 2 && !nearEdge; ++dy) {
                const int ny = y + dy;
                if (ny < 0 || ny >= h) { nearEdge = true; break; }
                for (int dx = -2; dx <= 2; ++dx) {
                    const int nx = x + dx;
                    if (nx < 0 || nx >= w || islandMap[size_t(ny) * size_t(w) + size_t(nx)] != isl) {
                        nearEdge = true; break;
                    }
                }
            }
            if (nearEdge) borderRing[idx] = 1;
        }
    }
    for (size_t i = 0; i < nPix; ++i) {
        if (borderRing[i]) { gx[i] = 0.0f; gy[i] = 0.0f; }
    }

    // 5. Run GTAO horizon visibility on the detail-only slopes per UV island
    BakedField out = runGtaoOnSlopes(gx, gy, w, h, p, radiusScale, &islandMap, p.worldRadius ? &perTexelR : nullptr);

    // 6. Add analytical inside-corner wall occlusion from concave mesh creases (Bungo's Tools step 5)
    if (p.insideCorners) {
        for (const EdgeRec& er : edges) {
            if (!er.concave || er.bendRad < kMinBendRad) continue;
            const float wallShare = std::clamp((er.bendRad / 3.14159265f) * 0.65f, 0.0f, 0.65f);
            auto paintCrease = [&](int triIdx, int va, int vb) {
                const TriInfo& ti = tris[size_t(triIdx)];
                const QVector2D& uA = mesh.vertices[va].uv0;
                const QVector2D& uB = mesh.vertices[vb].uv0;
                const float xA = uA.x() * float(w), yA = uA.y() * float(h);
                const float xB = uB.x() * float(w), yB = uB.y() * float(h);
                const float rPx = std::max(2.0f, ((p.worldRadius && ti.island >= 0 && meanDens > 1e-4f)
                    ? (p.radius * std::clamp(islDens[size_t(ti.island)] / meanDens, 0.25f, 4.0f))
                    : p.radius) * radiusScale);
                const int minX = std::clamp(int(std::floor(std::min(xA, xB) - rPx)), 0, w - 1);
                const int maxX = std::clamp(int(std::ceil(std::max(xA, xB) + rPx)), 0, w - 1);
                const int minY = std::clamp(int(std::floor(std::min(yA, yB) - rPx)), 0, h - 1);
                const int maxY = std::clamp(int(std::ceil(std::max(yA, yB) + rPx)), 0, h - 1);
                const float abX = xB - xA, abY = yB - yA;
                const float abLen2 = std::max(abX * abX + abY * abY, 1e-6f);
                for (int py = minY; py <= maxY; ++py) {
                    for (int px = minX; px <= maxX; ++px) {
                        const size_t idx = size_t(py) * size_t(w) + size_t(px);
                        if (islandMap[idx] != ti.island) continue;
                        const float apX = (float(px) + 0.5f) - xA, apY = (float(py) + 0.5f) - yA;
                        const float tProj = std::clamp((apX * abX + apY * abY) / abLen2, 0.0f, 1.0f);
                        const float dPx = std::hypot(apX - abX * tProj, apY - abY * tProj);
                        if (dPx < rPx) {
                            const float falloff = 1.0f - (dPx / rPx);
                            const float cornerOcc = wallShare * falloff * falloff;
                            out.occ[idx] = std::min(1.0f, out.occ[idx] + cornerOcc * (1.0f - out.occ[idx]));
                        }
                    }
                }
            };
            paintCrease(er.triA, er.vaA, er.vbA);
            paintCrease(er.triB, er.vaB, er.vbB);
        }
    }

    // 7. Dilate UV island borders (8 px gutter padding) so mipmaps never bleed empty UV background
    std::vector<int> curMask = islandMap;
    for (int pass = 0; pass < 8; ++pass) {
        std::vector<int> nextMask = curMask;
        std::vector<float> nextOcc = out.occ;
        std::vector<float> nextCav = out.cav;
        bool anyFilled = false;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t idx = size_t(y) * size_t(w) + size_t(x);
                if (curMask[idx] >= 0) continue;
                float oSum = 0.0f, cSum = 0.0f;
                int cnt = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= h) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        if (nx < 0 || nx >= w) continue;
                        const size_t nIdx = size_t(ny) * size_t(w) + size_t(nx);
                        if (curMask[nIdx] >= 0) {
                            oSum += out.occ[nIdx];
                            cSum += out.cav[nIdx];
                            ++cnt;
                        }
                    }
                }
                if (cnt > 0) {
                    nextMask[idx] = 0;
                    nextOcc[idx] = oSum / float(cnt);
                    nextCav[idx] = cSum / float(cnt);
                    anyFilled = true;
                }
            }
        }
        curMask.swap(nextMask);
        out.occ.swap(nextOcc);
        out.cav.swap(nextCav);
        if (!anyFilled) break;
    }

    return out;
}

inline QImage applyStrengthToImage(const BakedField& f, float strength, float cavity, bool sixteenBit)
{
    if (f.w <= 0 || f.h <= 0) return {};
    if (sixteenBit) {
        QImage out(f.w, f.h, QImage::Format_Grayscale16);
        for (int y = 0; y < f.h; ++y) {
            auto* dst = reinterpret_cast<quint16*>(out.scanLine(y));
            const size_t rowOff = size_t(y) * size_t(f.w);
            for (int x = 0; x < f.w; ++x) {
                const float ao = std::clamp(1.0f - strength * f.occ[rowOff + size_t(x)] - cavity * f.cav[rowOff + size_t(x)], 0.0f, 1.0f);
                dst[x] = quint16(std::clamp(int(std::lround(ao * 65535.0f)), 0, 65535));
            }
        }
        return out;
    }
    QImage out(f.w, f.h, QImage::Format_Grayscale8);
    for (int y = 0; y < f.h; ++y) {
        uchar* dst = out.scanLine(y);
        const size_t rowOff = size_t(y) * size_t(f.w);
        for (int x = 0; x < f.w; ++x) {
            const float ao = std::clamp(1.0f - strength * f.occ[rowOff + size_t(x)] - cavity * f.cav[rowOff + size_t(x)], 0.0f, 1.0f);
            dst[x] = uchar(std::clamp(int(std::lround(ao * 255.0f)), 0, 255));
        }
    }
    return out;
}

// Generate normalized Grayscale8 Height map from a tangent-space Normal map via Frankot-Chellappa Poisson integration
inline QImage generateHeightFromNormal(const QImage& normalImg, bool directX = true, bool tileable = true)
{
    if (normalImg.isNull() || normalImg.width() <= 0 || normalImg.height() <= 0) return {};
    const QImage rgba = (normalImg.format() == QImage::Format_RGBA8888)
        ? normalImg : normalImg.convertToFormat(QImage::Format_RGBA8888);
    const int w = rgba.width(), h = rgba.height();
    std::vector<float> gx(size_t(w) * size_t(h)), gy(size_t(w) * size_t(h));
    const float ySign = directX ? 1.0f : -1.0f;
    for (int y = 0; y < h; ++y) {
        const uchar* row = rgba.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const float nx = (row[x * 4 + 0] * (1.0f / 255.0f)) * 2.0f - 1.0f;
            const float ny = ((row[x * 4 + 1] * (1.0f / 255.0f)) * 2.0f - 1.0f) * ySign;
            const float nz = std::max(std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0f)), 0.25f);
            gx[i] = std::clamp(-nx / nz, -4.0f, 4.0f);
            gy[i] = std::clamp(-ny / nz, -4.0f, 4.0f);
        }
    }
    const std::vector<float> hgt = poissonHeight(gx, gy, w, h, tileable);
    float mn = 1e30f, mx = -1e30f;
    for (float v : hgt) { mn = std::min(mn, v); mx = std::max(mx, v); }
    const float invSpan = 1.0f / std::max(mx - mn, 1e-6f);
    QImage out(w, h, QImage::Format_Grayscale8);
    for (int y = 0; y < h; ++y) {
        uchar* dst = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const float v = std::clamp((hgt[size_t(y) * size_t(w) + size_t(x)] - mn) * invSpan, 0.0f, 1.0f);
            dst[x] = uchar(std::lround(v * 255.0f));
        }
    }
    return out;
}

// Generate signed Curvature map (0.5 neutral, <0.5 crevice, >0.5 convex edge) from a Normal map
inline QImage generateCurvatureFromNormal(const QImage& normalImg, bool directX = true, bool tileable = true, float strength = 1.5f)
{
    if (normalImg.isNull() || normalImg.width() <= 0 || normalImg.height() <= 0) return {};
    const QImage rgba = (normalImg.format() == QImage::Format_RGBA8888)
        ? normalImg : normalImg.convertToFormat(QImage::Format_RGBA8888);
    const int w = rgba.width(), h = rgba.height();
    const float ySign = directX ? 1.0f : -1.0f;
    auto coord = [](int v, int lim, bool wrap) {
        if (wrap) { int m = v % lim; return m < 0 ? m + lim : m; }
        return std::clamp(v, 0, lim - 1);
    };
    QImage out(w, h, QImage::Format_Grayscale8);
    for (int y = 0; y < h; ++y) {
        const uchar* r0 = rgba.constScanLine(coord(y - 1, h, tileable));
        const uchar* r1 = rgba.constScanLine(y);
        const uchar* r2 = rgba.constScanLine(coord(y + 1, h, tileable));
        uchar* dst = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const int xm = coord(x - 1, w, tileable), xp = coord(x + 1, w, tileable);
            const float nxL = (r1[xm * 4 + 0] * (1.0f / 255.0f)) * 2.0f - 1.0f;
            const float nxR = (r1[xp * 4 + 0] * (1.0f / 255.0f)) * 2.0f - 1.0f;
            const float nyU = ((r0[x * 4 + 1] * (1.0f / 255.0f)) * 2.0f - 1.0f) * ySign;
            const float nyD = ((r2[x * 4 + 1] * (1.0f / 255.0f)) * 2.0f - 1.0f) * ySign;
            const float div = 0.5f * ((nxR - nxL) + (nyD - nyU));
            const float c = std::clamp(0.5f + div * 0.35f * strength, 0.0f, 1.0f);
            dst[x] = uchar(std::lround(c * 255.0f));
        }
    }
    return out;
}

// Generate tangent-space Normal map (Scharr 3x3) from a Height or Base Color image
inline QImage generateNormalFromHeight(const QImage& srcImg, float strength = 2.0f, bool directX = true, bool tileable = true)
{
    if (srcImg.isNull() || srcImg.width() <= 0 || srcImg.height() <= 0) return {};
    const QImage gray = (srcImg.format() == QImage::Format_Grayscale8)
        ? srcImg : srcImg.convertToFormat(QImage::Format_Grayscale8);
    const int w = gray.width(), h = gray.height();
    auto coord = [](int v, int lim, bool wrap) {
        if (wrap) { int m = v % lim; return m < 0 ? m + lim : m; }
        return std::clamp(v, 0, lim - 1);
    };
    const float ySign = directX ? 1.0f : -1.0f;
    QImage out(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        const uchar* r0 = gray.constScanLine(coord(y - 1, h, tileable));
        const uchar* r1 = gray.constScanLine(y);
        const uchar* r2 = gray.constScanLine(coord(y + 1, h, tileable));
        uchar* dst = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const int xm = coord(x - 1, w, tileable), xp = coord(x + 1, w, tileable);
            const float tl = r0[xm] / 255.0f, tc = r0[x] / 255.0f, tr = r0[xp] / 255.0f;
            const float ml = r1[xm] / 255.0f,                      mr = r1[xp] / 255.0f;
            const float bl = r2[xm] / 255.0f, bc = r2[x] / 255.0f, br = r2[xp] / 255.0f;
            const float dX = (3.0f * (tr - tl) + 10.0f * (mr - ml) + 3.0f * (br - bl)) * (1.0f / 16.0f);
            const float dY = (3.0f * (bl - tl) + 10.0f * (bc - tc) + 3.0f * (br - tr)) * (1.0f / 16.0f);
            float nx = -dX * strength;
            float ny = -dY * strength * ySign;
            float nz = 1.0f;
            const float inv = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
            nx *= inv; ny *= inv; nz *= inv;
            dst[x * 3 + 0] = uchar(std::clamp(int(std::lround((nx * 0.5f + 0.5f) * 255.0f)), 0, 255));
            dst[x * 3 + 1] = uchar(std::clamp(int(std::lround((ny * 0.5f + 0.5f) * 255.0f)), 0, 255));
            dst[x * 3 + 2] = uchar(std::clamp(int(std::lround((nz * 0.5f + 0.5f) * 255.0f)), 0, 255));
        }
    }
    return out;
}

inline QImage resizeTexture(const QImage& img, double scale, bool isNormal)
{
    if (img.isNull()) return {};
    const int nw = std::clamp(int(std::lround(img.width() * scale)), 16, 8192);
    const int nh = std::clamp(int(std::lround(img.height() * scale)), 16, 8192);
    QImage out = img.scaled(nw, nh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (isNormal) {
        out = out.convertToFormat(QImage::Format_RGB888);
        for (int y = 0; y < nh; ++y) {
            uchar* r = out.scanLine(y);
            for (int x = 0; x < nw; ++x) {
                float nx = (r[x * 3 + 0] / 255.0f) * 2.0f - 1.0f;
                float ny = (r[x * 3 + 1] / 255.0f) * 2.0f - 1.0f;
                float nz = (r[x * 3 + 2] / 255.0f) * 2.0f - 1.0f;
                const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (len > 1e-5f) { nx /= len; ny /= len; nz /= len; }
                r[x * 3 + 0] = uchar(std::clamp(int(std::lround((nx * 0.5f + 0.5f) * 255.0f)), 0, 255));
                r[x * 3 + 1] = uchar(std::clamp(int(std::lround((ny * 0.5f + 0.5f) * 255.0f)), 0, 255));
                r[x * 3 + 2] = uchar(std::clamp(int(std::lround((nz * 0.5f + 0.5f) * 255.0f)), 0, 255));
            }
        }
    }
    return out;
}

inline QImage invertImage(const QImage& img, bool isColor)
{
    if (img.isNull()) return {};
    QImage out = isColor ? img.convertToFormat(QImage::Format_RGB888) : img.convertToFormat(QImage::Format_Grayscale8);
    out.invertPixels(QImage::InvertRgb);
    return out;
}

inline QImage flipGreenChannel(const QImage& img)
{
    if (img.isNull()) return {};
    QImage out = img.convertToFormat(QImage::Format_RGB888);
    for (int y = 0; y < out.height(); ++y) {
        uchar* r = out.scanLine(y);
        for (int x = 0; x < out.width(); ++x)
            r[x * 3 + 1] = uchar(255 - r[x * 3 + 1]);
    }
    return out;
}

inline QImage autoLevelsImage(const QImage& img, bool isColor)
{
    if (img.isNull()) return {};
    QImage out = isColor ? img.convertToFormat(QImage::Format_RGB888) : img.convertToFormat(QImage::Format_Grayscale8);
    const int ch = isColor ? 3 : 1;
    uchar mn = 255, mx = 0;
    for (int y = 0; y < out.height(); ++y) {
        const uchar* r = out.constScanLine(y);
        for (int i = 0; i < out.width() * ch; ++i) {
            if (r[i] < mn) mn = r[i];
            if (r[i] > mx) mx = r[i];
        }
    }
    if (mx <= mn) return out;
    const float scale = 255.0f / float(mx - mn);
    for (int y = 0; y < out.height(); ++y) {
        uchar* r = out.scanLine(y);
        for (int i = 0; i < out.width() * ch; ++i)
            r[i] = uchar(std::clamp(int(std::lround((r[i] - mn) * scale)), 0, 255));
    }
    return out;
}

inline QImage makeTileableImage(const QImage& img, bool isColor)
{
    if (img.isNull()) return {};
    const QImage src = isColor ? img.convertToFormat(QImage::Format_RGB888) : img.convertToFormat(QImage::Format_Grayscale8);
    const int w = src.width(), h = src.height(), ch = isColor ? 3 : 1;
    QImage out(w, h, src.format());
    const int hw = w / 2, hh = h / 2;
    for (int y = 0; y < h; ++y) {
        const int sy = (y + hh) % h;
        const uchar* rA = src.constScanLine(y);
        const uchar* rB = src.constScanLine(sy);
        uchar* dst = out.scanLine(y);
        const float dy = std::abs((float(y) / float(std::max(1, h - 1))) * 2.0f - 1.0f);
        for (int x = 0; x < w; ++x) {
            const int sx = (x + hw) % w;
            const float dx = std::abs((float(x) / float(std::max(1, w - 1))) * 2.0f - 1.0f);
            const float m = std::clamp(1.0f - std::max(dx, dy), 0.0f, 1.0f);
            const float wA = m * m * (3.0f - 2.0f * m);
            for (int c = 0; c < ch; ++c) {
                const float v = rA[x * ch + c] * wA + rB[sx * ch + c] * (1.0f - wA);
                dst[x * ch + c] = uchar(std::clamp(int(std::lround(v)), 0, 255));
            }
        }
    }
    return out;
}

// Reconstruct unit-length Blue (Z) channel for RG0 normal upscalers (4x-Normal-RG0 / -BC7 / -BC1)
inline QImage reconstructNormalBlue(const QImage& img)
{
    if (img.isNull()) return {};
    QImage out = img.convertToFormat(QImage::Format_RGB888);
    for (int y = 0; y < out.height(); ++y) {
        uchar* r = out.scanLine(y);
        for (int x = 0; x < out.width(); ++x) {
            float nx = (r[x * 3 + 0] / 255.0f) * 2.0f - 1.0f;
            float ny = (r[x * 3 + 1] / 255.0f) * 2.0f - 1.0f;
            const float len2 = nx * nx + ny * ny;
            float nz = 0.0f;
            if (len2 >= 1.0f) {
                const float inv = 1.0f / std::sqrt(len2);
                nx *= inv; ny *= inv; nz = 0.0f;
            } else {
                nz = std::sqrt(1.0f - len2);
            }
            r[x * 3 + 0] = uchar(std::clamp(int(std::lround((nx * 0.5f + 0.5f) * 255.0f)), 0, 255));
            r[x * 3 + 1] = uchar(std::clamp(int(std::lround((ny * 0.5f + 0.5f) * 255.0f)), 0, 255));
            r[x * 3 + 2] = uchar(std::clamp(int(std::lround((nz * 0.5f + 0.5f) * 255.0f)), 0, 255));
        }
    }
    return out;
}

struct UpscaleModelMapping {
    QString paramName;
    QString format;     // "Any", "Uncompressed", "BC7 / BC5", "BC1 / DXT1"
    QString modelPath;
};

inline QStringList upscaleSourceFormats()
{
    return {
        QStringLiteral("Any"),
        QStringLiteral("Uncompressed"),
        QStringLiteral("BC7"),
        QStringLiteral("BC5 / ATI2"),
        QStringLiteral("BC4 / ATI1"),
        QStringLiteral("BC3 / DXT5"),
        QStringLiteral("BC1 / DXT1"),
        QStringLiteral("JPEG")
    };
}

inline QString classifySourceFormat(const QString& sourceFormat)
{
    const QString fmt = sourceFormat.trimmed().toUpper();
    if (fmt.startsWith(QLatin1String("BC1")) || fmt.startsWith(QLatin1String("DXT1")))
        return QStringLiteral("BC1 / DXT1");
    if (fmt.startsWith(QLatin1String("BC2")) || fmt.startsWith(QLatin1String("BC3"))
        || fmt.startsWith(QLatin1String("DXT3")) || fmt.startsWith(QLatin1String("DXT5")))
        return QStringLiteral("BC3 / DXT5");
    if (fmt.startsWith(QLatin1String("BC4")) || fmt.startsWith(QLatin1String("ATI1")))
        return QStringLiteral("BC4 / ATI1");
    if (fmt.startsWith(QLatin1String("BC5")) || fmt.startsWith(QLatin1String("ATI2")))
        return QStringLiteral("BC5 / ATI2");
    if (fmt.startsWith(QLatin1String("BC7")) || fmt.startsWith(QLatin1String("BC6")))
        return QStringLiteral("BC7");
    if (fmt == QLatin1String("JPG") || fmt == QLatin1String("JPEG"))
        return QStringLiteral("JPEG");
    return QStringLiteral("Uncompressed");
}

inline QVector<UpscaleModelMapping> loadUpscaleMappings(const QSettings& st)
{
    QVector<UpscaleModelMapping> out;
    if (st.contains(QStringLiteral("Upscaler/mappingsJson"))) {
        const QByteArray raw = st.value(QStringLiteral("Upscaler/mappingsJson")).toString().toUtf8();
        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        if (doc.isArray()) {
            for (const QJsonValue& v : doc.array()) {
                const QJsonObject o = v.toObject();
                const QString p = o.value(QStringLiteral("param")).toString().trimmed();
                if (p.isEmpty()) continue;
                UpscaleModelMapping m;
                m.paramName = p;
                m.format = o.value(QStringLiteral("format")).toString(QStringLiteral("Any")).trimmed();
                if (m.format.isEmpty()) m.format = QStringLiteral("Any");
                if (m.format == QLatin1String("BC7 / BC5")) m.format = QStringLiteral("BC7");
                m.modelPath = o.value(QStringLiteral("model")).toString().trimmed();
                out.append(m);
            }
            return out;
        }
    }
    // Migrate legacy fixed-slot settings if any were previously saved
    auto migrateKey = [&](const QString& key, const QString& param, const QString& fmt) {
        const QString val = st.value(key).toString().trimmed();
        if (!val.isEmpty())
            out.append({param, fmt, val});
    };
    migrateKey(QStringLiteral("Upscaler/albedoModel"), QStringLiteral("base_color"), QStringLiteral("Any"));
    migrateKey(QStringLiteral("Upscaler/normalModelRaw"), QStringLiteral("geometry_normal"), QStringLiteral("Uncompressed"));
    migrateKey(QStringLiteral("Upscaler/normalModelBc7"), QStringLiteral("geometry_normal"), QStringLiteral("BC7"));
    migrateKey(QStringLiteral("Upscaler/normalModelBc1"), QStringLiteral("geometry_normal"), QStringLiteral("BC1 / DXT1"));
    migrateKey(QStringLiteral("Upscaler/scalarModel"), QStringLiteral("specular_roughness"), QStringLiteral("Any"));
    migrateKey(QStringLiteral("Upscaler/opacityModel"), QStringLiteral("geometry_opacity"), QStringLiteral("Any"));
    return out;
}

inline void saveUpscaleMappings(QSettings& st, const QVector<UpscaleModelMapping>& mappings)
{
    QJsonArray arr;
    for (const UpscaleModelMapping& m : mappings) {
        if (m.paramName.trimmed().isEmpty()) continue;
        arr.append(QJsonObject{
            {QStringLiteral("param"), m.paramName.trimmed()},
            {QStringLiteral("format"), m.format.trimmed().isEmpty() ? QStringLiteral("Any") : m.format.trimmed()},
            {QStringLiteral("model"), m.modelPath.trimmed()}
        });
    }
    st.setValue(QStringLiteral("Upscaler/mappingsJson"),
                QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
}

inline QString resolveUpscaleModel(const QSettings& st, const QString& paramName, const QString& sourceFormat)
{
    const QVector<UpscaleModelMapping> mappings = loadUpscaleMappings(st);
    const QString fmtBucket = classifySourceFormat(sourceFormat);
    auto findExact = [&](const QString& fmt) -> QString {
        for (const UpscaleModelMapping& m : mappings) {
            if (m.paramName == paramName && m.format == fmt && !m.modelPath.isEmpty())
                return m.modelPath;
        }
        return {};
    };
    // 1. Exact (paramName, sourceFormat) match
    if (const QString hit = findExact(fmtBucket); !hit.isEmpty()) return hit;
    // 2. Smart compression-family fallbacks (BC5 -> BC7 for 4x-Normal-RG0-BC7; BC3 -> BC1 for shared RGB565 blocks)
    if (fmtBucket == QLatin1String("BC5 / ATI2")) {
        if (const QString hit = findExact(QStringLiteral("BC7")); !hit.isEmpty()) return hit;
    } else if (fmtBucket == QLatin1String("BC3 / DXT5")) {
        if (const QString hit = findExact(QStringLiteral("BC1 / DXT1")); !hit.isEmpty()) return hit;
    }
    // 3. Fallback to (paramName, Any)
    if (const QString hit = findExact(QStringLiteral("Any")); !hit.isEmpty()) return hit;
    // 4. Fallback to any configured model for this exact paramName
    for (const UpscaleModelMapping& m : mappings) {
        if (m.paramName == paramName && !m.modelPath.isEmpty())
            return m.modelPath;
    }
    return {};
}

struct UpscaleInputInfo {
    QString paramName;
    QString title;
    QString badge;
    QColor badgeColor;
};

inline QVector<UpscaleInputInfo> defaultOpenPbrInputInfos()
{
    return {
        {QStringLiteral("base_color"), QStringLiteral("Base Color"), QStringLiteral("BC"), QColor(74, 126, 179)},
        {QStringLiteral("geometry_opacity"), QStringLiteral("Geometry Opacity"), QStringLiteral("OP"), QColor(108, 128, 140)},
        {QStringLiteral("base_metalness"), QStringLiteral("Base Metalness"), QStringLiteral("M"), QColor(115, 130, 148)},
        {QStringLiteral("base_weight"), QStringLiteral("Base Weight"), QStringLiteral("BW"), QColor(78, 118, 162)},
        {QStringLiteral("base_diffuse_roughness"), QStringLiteral("Diffuse Roughness"), QStringLiteral("DR"), QColor(88, 124, 144)},
        {QStringLiteral("specular_roughness"), QStringLiteral("Specular Roughness"), QStringLiteral("R"), QColor(96, 142, 118)},
        {QStringLiteral("specular_weight"), QStringLiteral("Specular Weight"), QStringLiteral("SW"), QColor(102, 132, 152)},
        {QStringLiteral("specular_color"), QStringLiteral("Specular Color"), QStringLiteral("SC"), QColor(120, 136, 168)},
        {QStringLiteral("specular_ior"), QStringLiteral("Specular IOR"), QStringLiteral("SI"), QColor(114, 130, 162)},
        {QStringLiteral("geometry_normal"), QStringLiteral("Geometry Normal"), QStringLiteral("N"), QColor(112, 108, 186)},
        {QStringLiteral("ambient_occlusion"), QStringLiteral("Ambient Occlusion"), QStringLiteral("AO"), QColor(96, 118, 104)},
        {QStringLiteral("geometry_height"), QStringLiteral("Geometry Height"), QStringLiteral("H"), QColor(124, 118, 146)},
        {QStringLiteral("curvature"), QStringLiteral("Curvature"), QStringLiteral("CV"), QColor(120, 116, 132)},
        {QStringLiteral("porosity"), QStringLiteral("Porosity"), QStringLiteral("PO"), QColor(108, 122, 134)},
        {QStringLiteral("coat_weight"), QStringLiteral("Coat Weight"), QStringLiteral("CW"), QColor(92, 138, 168)},
        {QStringLiteral("coat_color"), QStringLiteral("Coat Color"), QStringLiteral("CC"), QColor(96, 142, 174)},
        {QStringLiteral("coat_roughness"), QStringLiteral("Coat Roughness"), QStringLiteral("CR"), QColor(92, 132, 152)},
        {QStringLiteral("coat_roughness_anisotropy"), QStringLiteral("Coat Anisotropy"), QStringLiteral("CA"), QColor(90, 128, 156)},
        {QStringLiteral("coat_ior"), QStringLiteral("Coat IOR"), QStringLiteral("CI"), QColor(88, 126, 158)},
        {QStringLiteral("coat_darkening"), QStringLiteral("Coat Darkening"), QStringLiteral("CD"), QColor(84, 120, 148)},
        {QStringLiteral("geometry_coat_normal"), QStringLiteral("Geometry Coat Normal"), QStringLiteral("CN"), QColor(112, 112, 178)},
        {QStringLiteral("transmission_weight"), QStringLiteral("Transmission Weight"), QStringLiteral("TW"), QColor(86, 152, 172)},
        {QStringLiteral("transmission_color"), QStringLiteral("Transmission Color"), QStringLiteral("TC"), QColor(92, 158, 178)},
        {QStringLiteral("transmission_depth"), QStringLiteral("Transmission Depth"), QStringLiteral("TD"), QColor(82, 144, 166)},
        {QStringLiteral("transmission_scatter"), QStringLiteral("Transmission Scatter"), QStringLiteral("TS"), QColor(84, 140, 162)},
        {QStringLiteral("transmission_scatter_anisotropy"), QStringLiteral("Transmission Scatter Anisotropy"), QStringLiteral("TSA"), QColor(78, 134, 156)},
        {QStringLiteral("emission_color"), QStringLiteral("Emission Color"), QStringLiteral("EC"), QColor(196, 128, 66)},
        {QStringLiteral("emission_luminance"), QStringLiteral("Emission Luminance"), QStringLiteral("EL"), QColor(192, 124, 64)},
        {QStringLiteral("emission_mask"), QStringLiteral("Emission Mask"), QStringLiteral("EM"), QColor(186, 118, 62)},
        {QStringLiteral("subsurface_color"), QStringLiteral("Subsurface Color"), QStringLiteral("SSC"), QColor(188, 96, 92)},
        {QStringLiteral("subsurface_weight"), QStringLiteral("Subsurface Weight"), QStringLiteral("SSW"), QColor(178, 88, 86)},
        {QStringLiteral("subsurface_scale"), QStringLiteral("Subsurface Radius Scale"), QStringLiteral("SSS"), QColor(172, 86, 92)},
        {QStringLiteral("subsurface_radius"), QStringLiteral("Subsurface Radius"), QStringLiteral("SSR"), QColor(168, 86, 98)},
        {QStringLiteral("subsurface_thickness"), QStringLiteral("Subsurface Thickness"), QStringLiteral("SST"), QColor(164, 84, 96)},
        {QStringLiteral("subsurface_scatter_anisotropy"), QStringLiteral("Subsurface Scatter Anisotropy"), QStringLiteral("SSA"), QColor(158, 82, 96)},
        {QStringLiteral("fuzz_weight"), QStringLiteral("Fuzz Weight"), QStringLiteral("FW"), QColor(148, 114, 152)},
        {QStringLiteral("fuzz_color"), QStringLiteral("Fuzz Color"), QStringLiteral("FC"), QColor(154, 120, 158)},
        {QStringLiteral("fuzz_roughness"), QStringLiteral("Fuzz Roughness"), QStringLiteral("FR"), QColor(142, 108, 146)},
        {QStringLiteral("glints_weight"), QStringLiteral("Glints Weight"), QStringLiteral("GW"), QColor(162, 134, 92)},
        {QStringLiteral("thin_film_thickness"), QStringLiteral("Thin Film Thickness"), QStringLiteral("TFT"), QColor(94, 146, 156)},
        {QStringLiteral("thin_film_weight"), QStringLiteral("Thin Film Weight"), QStringLiteral("TFW"), QColor(88, 138, 152)},
        {QStringLiteral("thin_film_ior"), QStringLiteral("Thin Film IOR"), QStringLiteral("TFI"), QColor(84, 132, 148)},
        {QStringLiteral("retroreflection_weight"), QStringLiteral("Retroreflection Weight"), QStringLiteral("RRW"), QColor(156, 146, 94)},
        {QStringLiteral("retroreflection_roughness"), QStringLiteral("Retroreflection Roughness"), QStringLiteral("RRR"), QColor(148, 138, 88)},
        {QStringLiteral("specular_roughness_anisotropy"), QStringLiteral("Specular Anisotropy"), QStringLiteral("AN"), QColor(106, 138, 158)},
        {QStringLiteral("geometry_tangent"), QStringLiteral("Geometry Tangent"), QStringLiteral("GT"), QColor(100, 130, 152)},
        {QStringLiteral("bent_normal"), QStringLiteral("Bent Normal"), QStringLiteral("BN"), QColor(108, 108, 174)},
        {QStringLiteral("detail_normal"), QStringLiteral("Detail Normal"), QStringLiteral("DN"), QColor(118, 114, 182)},
        {QStringLiteral("detail_normal_mask"), QStringLiteral("Detail Normal Mask"), QStringLiteral("DNM"), QColor(112, 108, 176)},
        {QStringLiteral("dynamic_normal"), QStringLiteral("Dynamic Normal"), QStringLiteral("DYN"), QColor(126, 114, 190)},
        {QStringLiteral("distortion"), QStringLiteral("Distortion"), QStringLiteral("DIST"), QColor(94, 142, 166)},
        {QStringLiteral("fresnel_rim_mask"), QStringLiteral("Fresnel Rim"), QStringLiteral("RIM"), QColor(96, 134, 188)},
        {QStringLiteral("foliage_sway"), QStringLiteral("Foliage Sway"), QStringLiteral("FSW"), QColor(98, 152, 92)},
        {QStringLiteral("foliage_branch"), QStringLiteral("Foliage Branch Bend"), QStringLiteral("FBR"), QColor(90, 142, 86)},
        {QStringLiteral("foliage_flutter"), QStringLiteral("Foliage Flutter"), QStringLiteral("FFL"), QColor(108, 162, 98)},
        {QStringLiteral("foliage_phase"), QStringLiteral("Foliage Phase"), QStringLiteral("FPH"), QColor(84, 134, 96)},
        {QStringLiteral("tint_mask_1"), QStringLiteral("Tint Mask 1"), QStringLiteral("TM1"), QColor(168, 92, 92)},
        {QStringLiteral("tint_mask_2"), QStringLiteral("Tint Mask 2"), QStringLiteral("TM2"), QColor(96, 156, 104)},
        {QStringLiteral("tint_mask_3"), QStringLiteral("Tint Mask 3"), QStringLiteral("TM3"), QColor(92, 126, 178)},
        {QStringLiteral("tint_mask_4"), QStringLiteral("Tint Mask 4"), QStringLiteral("TM4"), QColor(152, 116, 168)},
        {QStringLiteral("surface_state_mask_1"), QStringLiteral("Surface State Mask 1"), QStringLiteral("SM1"), QColor(134, 118, 96)},
        {QStringLiteral("surface_state_mask_2"), QStringLiteral("Surface State Mask 2"), QStringLiteral("SM2"), QColor(126, 112, 94)},
        {QStringLiteral("surface_state_mask_3"), QStringLiteral("Surface State Mask 3"), QStringLiteral("SM3"), QColor(118, 108, 92)},
        {QStringLiteral("surface_state_mask_4"), QStringLiteral("Surface State Mask 4"), QStringLiteral("SM4"), QColor(110, 104, 90)},
    };
}

class AiUpscalerWidget final : public QWidget {
public:
    explicit AiUpscalerWidget(const QVector<QPair<QString, QString>>& extraInputs,
                              const QString& ensureParam = {},
                              const QString& ensureFormat = {},
                              QWidget* parent = nullptr)
        : QWidget(parent)
    {
        QSettings s;

        m_inputs = defaultOpenPbrInputInfos();
        auto hasInput = [this](const QString& p) {
            for (const auto& info : m_inputs)
                if (info.paramName == p) return true;
            return false;
        };
        for (const auto& pair : extraInputs) {
            if (!pair.first.isEmpty() && !hasInput(pair.first))
                m_inputs.append({pair.first, pair.second.isEmpty() ? pair.first : pair.second, QStringLiteral("CU"), QColor(118, 124, 138)});
        }

        // Load saved mappings grouped by paramName
        const QVector<UpscaleModelMapping> saved = loadUpscaleMappings(s);
        for (const UpscaleModelMapping& m : saved) {
            if (!hasInput(m.paramName))
                m_inputs.append({m.paramName, m.paramName, QStringLiteral("CU"), QColor(118, 124, 138)});
            m_assigned[m.paramName].append({m.format, m.modelPath});
        }
        if (!ensureParam.isEmpty()) {
            const QString wantFmt = ensureFormat.isEmpty() ? QStringLiteral("Any") : ensureFormat;
            auto& list = m_assigned[ensureParam];
            bool exists = false;
            for (const auto& e : list)
                if (e.format == wantFmt || e.format == QLatin1String("Any")) { exists = true; break; }
            if (!exists) list.append({wantFmt, QString()});
        }

        auto* lay = new QVBoxLayout(this);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(8);

        auto* intro = new QLabel(
            tr("Configure an external ESRGAN / Spandrel / chaiNNer / realesrgan-ncnn-vulkan CLI command and assign trained model weights per OpenPBR input. "
               "Recommended normal models: "
               "<a style=\"color: #7ab8ff;\" href=\"https://openmodeldb.info/models/4x-Normal-RG0\">4x-Normal-RG0</a> (Uncompressed), "
               "<a style=\"color: #7ab8ff;\" href=\"https://openmodeldb.info/models/4x-Normal-RG0-BC7\">4x-Normal-RG0-BC7</a> (BC7/BC5), "
               "<a style=\"color: #7ab8ff;\" href=\"https://openmodeldb.info/models/4x-Normal-RG0-BC1\">4x-Normal-RG0-BC1</a> (BC1/DXT1). "
               "Use placeholders <b>{input}</b>, <b>{output}</b>, and <b>{model}</b>."),
            this);
        intro->setWordWrap(true);
        intro->setOpenExternalLinks(true);
        lay->addWidget(intro);

        auto* cmdRow = new QHBoxLayout();
        cmdRow->setSpacing(6);
        auto* cmdLbl = new QLabel(tr("Command"), this);
        m_cmdEdit = new QLineEdit(s.value(QStringLiteral("Upscaler/command"),
            QStringLiteral("realesrgan-ncnn-vulkan.exe -i \"{input}\" -o \"{output}\" -m \"{model}\"")).toString(), this);
        m_cmdEdit->setPlaceholderText(tr("e.g. python upscale.py --model \"{model}\" --in \"{input}\" --out \"{output}\""));
        cmdRow->addWidget(cmdLbl);
        cmdRow->addWidget(m_cmdEdit, 1);
        lay->addLayout(cmdRow);

        auto* toolRow = new QHBoxLayout();
        toolRow->setSpacing(6);
        m_filterEdit = new QLineEdit(this);
        m_filterEdit->setPlaceholderText(tr("Filter inputs (e.g. normal, base_color, roughness, foliage)…"));
        m_filterEdit->setClearButtonEnabled(true);
        auto* presetBtn = new QPushButton(tr("+ 4x-Normal-RG0 Preset"), this);
        presetBtn->setToolTip(tr("Add Uncompressed, BC7 (also used for BC5/ATI2), and BC1 / DXT1 rows to Geometry Normal."));
        connect(presetBtn, &QPushButton::clicked, this, [this] {
            auto& list = m_assigned[QStringLiteral("geometry_normal")];
            for (const QString& fmt : {QStringLiteral("Uncompressed"), QStringLiteral("BC7"), QStringLiteral("BC1 / DXT1")}) {
                bool found = false;
                for (const auto& e : list) if (e.format == fmt) { found = true; break; }
                if (!found) list.append({fmt, QString()});
            }
            rebuildLists();
        });
        toolRow->addWidget(m_filterEdit, 1);
        toolRow->addWidget(presetBtn);
        lay->addLayout(toolRow);

        m_scroll = new QScrollArea(this);
        m_scroll->setWidgetResizable(true);
        m_scroll->setFrameShape(QFrame::NoFrame);
        m_scrollHost = new QWidget(m_scroll);
        m_scrollLay = new QVBoxLayout(m_scrollHost);
        m_scrollLay->setContentsMargins(0, 2, 6, 4);
        m_scrollLay->setSpacing(6);
        m_scroll->setWidget(m_scrollHost);
        lay->addWidget(m_scroll, 1);

        connect(m_filterEdit, &QLineEdit::textChanged, this, [this] { rebuildLists(); });

        m_reconstructZ = new QCheckBox(tr("Reconstruct && normalize Blue (Z) channel after normal-map upscale (for RG0 models)"), this);
        m_reconstructZ->setChecked(s.value(QStringLiteral("Upscaler/reconstructNormalZ"), true).toBool());
        lay->addWidget(m_reconstructZ);

        rebuildLists();
    }

    void saveToSettings() const
    {
        QSettings st;
        st.setValue(QStringLiteral("Upscaler/command"), m_cmdEdit->text().trimmed());
        QVector<UpscaleModelMapping> out;
        for (const auto& info : m_inputs) {
            const auto it = m_assigned.constFind(info.paramName);
            if (it == m_assigned.constEnd()) continue;
            for (const Entry& e : it.value()) {
                out.append({info.paramName, e.format, e.modelPath.trimmed()});
            }
        }
        saveUpscaleMappings(st, out);
        st.setValue(QStringLiteral("Upscaler/reconstructNormalZ"), m_reconstructZ->isChecked());
    }

private:
    struct Entry {
        QString format;
        QString modelPath;
    };

    static QLabel* makeBadge(const QString& text, const QColor& color, QWidget* parent)
    {
        auto* b = new QLabel(text, parent);
        b->setFixedSize(34, 22);
        b->setAlignment(Qt::AlignCenter);
        b->setStyleSheet(QStringLiteral(
            "QLabel { background: %1; color: #f5f7fa; border-radius: 3px; font-weight: 700; font-size: 10px; }")
            .arg(color.name()));
        return b;
    }

    static QToolButton* makePlusMinusButton(bool isPlus, const QString& tooltip, QWidget* parent)
    {
        auto* btn = new QToolButton(parent);
        btn->setObjectName(QStringLiteral("NewTabButton"));
        btn->setToolTip(tooltip);
        btn->setFixedSize(26, 26);
        QPixmap pm(28, 28);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter pp(&pm);
        pp.setRenderHint(QPainter::Antialiasing, true);
        pp.setPen(QPen(QColor(0xd8, 0xdc, 0xe4), 1.7, Qt::SolidLine, Qt::RoundCap));
        if (isPlus)
            pp.drawLine(QPointF(7.0, 2.5), QPointF(7.0, 11.5));
        pp.drawLine(QPointF(2.5, 7.0), QPointF(11.5, 7.0));
        btn->setIcon(QIcon(pm));
        btn->setIconSize(QSize(14, 14));
        return btn;
    }

    void rebuildLists()
    {
        // Clear existing widgets
        while (QLayoutItem* item = m_scrollLay->takeAt(0)) {
            if (QWidget* w = item->widget()) w->deleteLater();
            delete item;
        }

        const QString query = m_filterEdit ? m_filterEdit->text().trimmed() : QString();
        auto matchesFilter = [&](const UpscaleInputInfo& info) {
            if (query.isEmpty()) return true;
            return info.title.contains(query, Qt::CaseInsensitive)
                || info.paramName.contains(query, Qt::CaseInsensitive)
                || info.badge.contains(query, Qt::CaseInsensitive);
        };

        QVector<UpscaleInputInfo> assignedList;
        QVector<UpscaleInputInfo> unassignedList;
        for (const auto& info : m_inputs) {
            if (!matchesFilter(info)) continue;
            if (m_assigned.contains(info.paramName) && !m_assigned.value(info.paramName).isEmpty())
                assignedList.append(info);
            else
                unassignedList.append(info);
        }

        // ── ASSIGNED INPUTS ──────────────────────────────────────────────────
        auto* assignedHdr = new QLabel(tr("ASSIGNED INPUTS (%1)").arg(assignedList.size()), m_scrollHost);
        assignedHdr->setObjectName(QStringLiteral("GroupTitle"));
        m_scrollLay->addWidget(assignedHdr);

        if (assignedList.isEmpty()) {
            auto* noneLbl = new QLabel(
                query.isEmpty()
                    ? tr("No upscalers assigned yet. Click + on any input below to assign a trained model.")
                    : tr("No assigned inputs match \"%1\".").arg(query),
                m_scrollHost);
            noneLbl->setObjectName(QStringLiteral("Muted"));
            noneLbl->setContentsMargins(4, 2, 4, 6);
            m_scrollLay->addWidget(noneLbl);
        } else {
            for (const auto& info : assignedList) {
                auto* card = new QFrame(m_scrollHost);
                card->setObjectName(QStringLiteral("Card"));
                auto* cardLay = new QVBoxLayout(card);
                cardLay->setContentsMargins(8, 7, 8, 7);
                cardLay->setSpacing(6);

                auto* hdr = new QHBoxLayout();
                hdr->setSpacing(8);
                hdr->addWidget(makeBadge(info.badge, info.badgeColor, card));
                auto* titleLbl = new QLabel(info.title, card);
                titleLbl->setStyleSheet(QStringLiteral("font-weight: 600; color: #e8ecf2;"));
                auto* paramLbl = new QLabel(info.paramName, card);
                paramLbl->setObjectName(QStringLiteral("Muted"));
                hdr->addWidget(titleLbl);
                hdr->addWidget(paramLbl);
                hdr->addStretch(1);

                auto* addVarBtn = makePlusMinusButton(true, tr("Add another source-format model variant for %1").arg(info.title), card);
                connect(addVarBtn, &QToolButton::clicked, this, [this, p = info.paramName] {
                    auto& list = m_assigned[p];
                    QString nextFmt = QStringLiteral("Any");
                    for (const QString& cand : upscaleSourceFormats()) {
                        bool used = false;
                        for (const auto& e : list) if (e.format == cand) { used = true; break; }
                        if (!used) { nextFmt = cand; break; }
                    }
                    list.append({nextFmt, QString()});
                    rebuildLists();
                });
                hdr->addWidget(addVarBtn);
                cardLay->addLayout(hdr);

                const auto& entries = m_assigned[info.paramName];
                for (int idx = 0; idx < entries.size(); ++idx) {
                    auto* rowLay = new QHBoxLayout();
                    rowLay->setContentsMargins(42, 0, 0, 0);
                    rowLay->setSpacing(6);

                    auto* fmtCombo = new QComboBox(card);
                    fmtCombo->setFixedWidth(122);
                    fmtCombo->addItems(upscaleSourceFormats());
                    const int fIdx = fmtCombo->findText(entries[idx].format);
                    fmtCombo->setCurrentIndex(fIdx >= 0 ? fIdx : 0);
                    connect(fmtCombo, &QComboBox::currentTextChanged, this, [this, p = info.paramName, idx](const QString& txt) {
                        if (idx < m_assigned[p].size()) m_assigned[p][idx].format = txt;
                    });

                    auto* modelEdit = new QLineEdit(entries[idx].modelPath, card);
                    modelEdit->setPlaceholderText(tr("Path to trained .pth / .onnx / .safetensors / model file…"));
                    connect(modelEdit, &QLineEdit::textChanged, this, [this, p = info.paramName, idx](const QString& txt) {
                        if (idx < m_assigned[p].size()) m_assigned[p][idx].modelPath = txt;
                    });

                    auto* browseBtn = new QPushButton(tr("Browse…"), card);
                    connect(browseBtn, &QPushButton::clicked, this, [this, modelEdit] {
                        const QString picked = QFileDialog::getOpenFileName(this, tr("Select Upscale Model"), modelEdit->text().trimmed(),
                            tr("Model Files (*.pth *.onnx *.safetensors *.param *.bin);;All Files (*.*)"));
                        if (!picked.isEmpty()) modelEdit->setText(QDir::toNativeSeparators(picked));
                    });

                    auto* rmBtn = makePlusMinusButton(false, tr("Remove this model mapping"), card);
                    connect(rmBtn, &QToolButton::clicked, this, [this, p = info.paramName, idx] {
                        if (idx < m_assigned[p].size()) m_assigned[p].removeAt(idx);
                        if (m_assigned[p].isEmpty()) m_assigned.remove(p);
                        rebuildLists();
                    });

                    rowLay->addWidget(fmtCombo);
                    rowLay->addWidget(modelEdit, 1);
                    rowLay->addWidget(browseBtn);
                    rowLay->addWidget(rmBtn);
                    cardLay->addLayout(rowLay);
                }

                m_scrollLay->addWidget(card);
            }
        }

        // ── UNASSIGNED INPUTS ────────────────────────────────────────────────
        auto* unassignedHdr = new QLabel(tr("UNASSIGNED INPUTS (%1)").arg(unassignedList.size()), m_scrollHost);
        unassignedHdr->setObjectName(QStringLiteral("GroupTitle"));
        unassignedHdr->setContentsMargins(0, 8, 0, 0);
        m_scrollLay->addWidget(unassignedHdr);

        for (const auto& info : unassignedList) {
            auto* rowCard = new QFrame(m_scrollHost);
            rowCard->setObjectName(QStringLiteral("Card"));
            auto* rl = new QHBoxLayout(rowCard);
            rl->setContentsMargins(8, 5, 8, 5);
            rl->setSpacing(8);
            rl->addWidget(makeBadge(info.badge, info.badgeColor, rowCard));
            auto* titleLbl = new QLabel(info.title, rowCard);
            titleLbl->setStyleSheet(QStringLiteral("color: #cfd5df;"));
            auto* paramLbl = new QLabel(info.paramName, rowCard);
            paramLbl->setObjectName(QStringLiteral("Muted"));
            rl->addWidget(titleLbl);
            rl->addWidget(paramLbl);
            rl->addStretch(1);

            auto* addBtn = makePlusMinusButton(true, tr("Assign an AI upscaler model to %1").arg(info.title), rowCard);
            connect(addBtn, &QToolButton::clicked, this, [this, p = info.paramName] {
                const QString defFmt = (p == QLatin1String("geometry_normal") || p == QLatin1String("detail_normal") || p == QLatin1String("geometry_coat_normal"))
                    ? QStringLiteral("Uncompressed")
                    : QStringLiteral("Any");
                m_assigned[p].append({defFmt, QString()});
                rebuildLists();
                if (m_scroll && m_scroll->verticalScrollBar())
                    m_scroll->verticalScrollBar()->setValue(0);
            });
            rl->addWidget(addBtn);
            m_scrollLay->addWidget(rowCard);
        }

        m_scrollLay->addStretch(1);
    }

    QVector<UpscaleInputInfo> m_inputs;
    QMap<QString, QVector<Entry>> m_assigned;
    QLineEdit* m_cmdEdit = nullptr;
    QLineEdit* m_filterEdit = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_scrollHost = nullptr;
    QVBoxLayout* m_scrollLay = nullptr;
    QCheckBox* m_reconstructZ = nullptr;
};

class AiUpscalerConfigDialog final : public QDialog {
public:
    explicit AiUpscalerConfigDialog(const QVector<QPair<QString, QString>>& availableInputs,
                                    const QString& ensureParam = {},
                                    const QString& ensureFormat = {},
                                    QWidget* parent = nullptr)
        : QDialog(parent)
    {
        setWindowTitle(tr("Configure Per-Input AI Upscaler Models"));
        resize(820, 480);
        auto* lay = new QVBoxLayout(this);
        lay->setContentsMargins(10, 10, 10, 10);
        lay->setSpacing(8);
        auto* body = new AiUpscalerWidget(availableInputs, ensureParam, ensureFormat, this);
        lay->addWidget(body, 1);
        auto* btns = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        connect(btns, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(btns, &QDialogButtonBox::accepted, this, [this, body] {
            body->saveToSettings();
            accept();
        });
        lay->addWidget(btns);
    }
};

class NormalToAoDialog final : public QDialog {
public:
    NormalToAoDialog(const QImage& fullNormal, const QString& defaultOutputPath, bool defaultFlipGreen,
                     const PreviewMesh& initialMesh = PreviewMesh(), QWidget* parent = nullptr)
        : QDialog(parent), m_fullNormal(fullNormal), m_mesh(initialMesh)
    {
        setWindowTitle(tr("Generate Ambient Occlusion from Normal Map"));
        resize(800, 560);

        const int maxDim = std::max(fullNormal.width(), fullNormal.height());
        m_previewScale = (maxDim > 512) ? (512.0f / float(maxDim)) : 1.0f;
        m_previewNormal = (maxDim > 512)
            ? fullNormal.scaled(std::max(1, int(std::lround(fullNormal.width() * m_previewScale))),
                                std::max(1, int(std::lround(fullNormal.height() * m_previewScale))),
                                Qt::KeepAspectRatio, Qt::SmoothTransformation)
            : fullNormal;
        m_params.directX = !defaultFlipGreen;

        const bool initialCleanMesh = m_mesh.isValid() && !m_mesh.sourcePath.isEmpty()
            && !m_mesh.sourcePath.endsWith(QStringLiteral(".nif"), Qt::CaseInsensitive);
        m_params.meshAware = initialCleanMesh;

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(10, 10, 10, 10);
        root->setSpacing(8);

        auto* mainRow = new QHBoxLayout();
        mainRow->setSpacing(10);

        auto* previewWrap = new QFrame(this);
        previewWrap->setObjectName(QStringLiteral("Card"));
        auto* prevLay = new QVBoxLayout(previewWrap);
        prevLay->setContentsMargins(6, 6, 6, 6);
        prevLay->setSpacing(4);
        m_previewLabel = new QLabel(previewWrap);
        m_previewLabel->setMinimumSize(360, 360);
        m_previewLabel->setAlignment(Qt::AlignCenter);
        prevLay->addWidget(m_previewLabel, 1);

        auto* prevBar = new QHBoxLayout();
        m_splitCheck = new QCheckBox(tr("Split Normal | AO"), previewWrap);
        prevBar->addWidget(m_splitCheck);
        prevBar->addStretch(1);
        auto* resInfo = new QLabel(tr("Output: %1 x %2").arg(fullNormal.width()).arg(fullNormal.height()), previewWrap);
        resInfo->setObjectName(QStringLiteral("Muted"));
        prevBar->addWidget(resInfo);
        prevLay->addLayout(prevBar);
        mainRow->addWidget(previewWrap, 1);

        auto* ctrlWrap = new QWidget(this);
        ctrlWrap->setFixedWidth(340);
        auto* ctrlLay = new QVBoxLayout(ctrlWrap);
        ctrlLay->setContentsMargins(0, 0, 0, 0);
        ctrlLay->setSpacing(8);

        auto* form = new QFormLayout();
        form->setHorizontalSpacing(8);
        form->setVerticalSpacing(6);

        m_modeCombo = new QComboBox(ctrlWrap);
        m_modeCombo->addItem(tr("Normal Map Only (No Mesh)"), false);
        m_modeCombo->addItem(tr("Mesh-Normal Aware (FBX / glTF)"), true);
        m_modeCombo->setCurrentIndex(m_params.meshAware ? 1 : 0);
        form->addRow(tr("Mode"), m_modeCombo);

        m_meshRowWidget = new QWidget(ctrlWrap);
        auto* meshRow = new QHBoxLayout(m_meshRowWidget);
        meshRow->setContentsMargins(0, 0, 0, 0);
        meshRow->setSpacing(4);
        m_meshPathEdit = new QLineEdit(ctrlWrap);
        m_meshPathEdit->setReadOnly(true);
        m_meshPathEdit->setPlaceholderText(tr("Select cleaned FBX or glTF/GLB mesh…"));
        if (m_mesh.isValid() && !m_mesh.sourcePath.isEmpty())
            m_meshPathEdit->setText(QFileInfo(m_mesh.sourcePath).fileName());
        auto* pickMeshBtn = new QPushButton(tr("Browse…"), m_meshRowWidget);
        meshRow->addWidget(m_meshPathEdit, 1);
        meshRow->addWidget(pickMeshBtn);
        m_meshLabel = new QLabel(tr("Mesh"), ctrlWrap);
        form->addRow(m_meshLabel, m_meshRowWidget);

        auto makeNum = [&](double minV, double maxV, double step, double val, int dec, const QString& suffix = QString()) {
            auto* ed = new DragNumericEdit(ctrlWrap);
            ed->setRange(minV, maxV);
            ed->setSingleStep(step);
            ed->setDecimals(dec);
            ed->setDragSensitivity(step);
            ed->setValue(val);
            if (!suffix.isEmpty()) ed->setSuffix(suffix);
            return ed;
        };

        m_radiusEdit = makeNum(2.0, 128.0, 1.0, m_params.radius, 0, QStringLiteral(" px"));
        m_radiusEdit->setToolTip(tr("GTAO horizon search radius in texels (Bungo's Tools default: 16 px)."));
        m_strengthEdit = makeNum(0.0, 3.0, 0.05, m_params.strength, 2);
        m_strengthEdit->setToolTip(tr("Live AO strength multiplier: ao = clamp(1 - strength * occ, 0, 1)."));
        m_cavityEdit = makeNum(0.0, 2.0, 0.05, m_params.cavity, 2);
        m_cavityEdit->setToolTip(tr("Optional fine-scale normal divergence cavity darkening."));
        m_fadeEdit = makeNum(0.0, 0.5, 0.02, m_params.fade, 2);
        m_fadeEdit->setToolTip(tr("Outer-edge horizon distance fade (0 = sharp Cycles match)."));
        m_slicesEdit = makeNum(4.0, 16.0, 1.0, m_params.slices, 0);
        m_slicesEdit->setToolTip(tr("GTAO horizon slice directions (8 slices = 16 directions)."));

        m_directXCheck = new QCheckBox(tr("DirectX Normal (FO4 Y-)"), ctrlWrap);
        m_directXCheck->setChecked(m_params.directX);
        m_tileableCheck = new QCheckBox(tr("Tileable (Wrap UV)"), ctrlWrap);
        m_tileableCheck->setChecked(m_params.tileable);
        m_worldRadiusCheck = new QCheckBox(tr("World-space radius per island"), ctrlWrap);
        m_worldRadiusCheck->setChecked(m_params.worldRadius);
        m_worldRadiusCheck->setToolTip(tr("Scale search radius by each UV island's texel density for uniform world-space reach."));
        m_insideCornersCheck = new QCheckBox(tr("Inside-corner mesh occlusion"), ctrlWrap);
        m_insideCornersCheck->setChecked(m_params.insideCorners);
        m_insideCornersCheck->setToolTip(tr("Add analytical wall occlusion along concave mesh creases."));
        m_16bitCheck = new QCheckBox(tr("Save 16-bit PNG"), ctrlWrap);
        m_16bitCheck->setChecked(m_params.sixteenBit);

        form->addRow(tr("Radius"), m_radiusEdit);
        form->addRow(tr("Strength"), m_strengthEdit);
        form->addRow(tr("Cavity"), m_cavityEdit);
        form->addRow(tr("Horizon fade"), m_fadeEdit);
        form->addRow(tr("Slices"), m_slicesEdit);
        form->addRow(QString(), m_directXCheck);
        form->addRow(QString(), m_tileableCheck);
        form->addRow(QString(), m_worldRadiusCheck);
        form->addRow(QString(), m_insideCornersCheck);
        form->addRow(QString(), m_16bitCheck);
        ctrlLay->addLayout(form);

        m_warningLabel = new QLabel(ctrlWrap);
        m_warningLabel->setWordWrap(true);
        m_warningLabel->setStyleSheet(QStringLiteral(
            "QLabel { background: #3a2d18; color: #f2c97d; border: 1px solid #8a6428; border-radius: 4px; padding: 6px; }"));
        ctrlLay->addWidget(m_warningLabel);
        ctrlLay->addStretch(1);

        mainRow->addWidget(ctrlWrap);
        root->addLayout(mainRow, 1);

        auto* outRow = new QHBoxLayout();
        outRow->setSpacing(6);
        outRow->addWidget(new QLabel(tr("Save PNG:"), this));
        m_outputEdit = new QLineEdit(QDir::toNativeSeparators(defaultOutputPath), this);
        auto* browseBtn = new QPushButton(tr("Browse…"), this);
        outRow->addWidget(m_outputEdit, 1);
        outRow->addWidget(browseBtn);
        root->addLayout(outRow);

        auto* btns = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
        auto* genBtn = btns->addButton(tr("Generate && Apply"), QDialogButtonBox::AcceptRole);
        genBtn->setDefault(true);
        connect(btns, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(genBtn, &QPushButton::clicked, this, [this] { runFullBake(); });
        connect(browseBtn, &QPushButton::clicked, this, [this] {
            const QString picked = QFileDialog::getSaveFileName(this, tr("Save Generated Ambient Occlusion"),
                m_outputEdit->text().trimmed(), tr("PNG Image (*.png);;All Files (*.*)"));
            if (!picked.isEmpty()) m_outputEdit->setText(QDir::toNativeSeparators(picked));
        });
        connect(pickMeshBtn, &QPushButton::clicked, this, [this] {
            const QString startDir = !m_mesh.sourcePath.isEmpty() ? QFileInfo(m_mesh.sourcePath).absolutePath() : QString();
            const QString picked = QFileDialog::getOpenFileName(this, tr("Select Cleaned Mesh (FBX / glTF)"), startDir,
                tr("Cleaned Meshes (*.fbx *.gltf *.glb *.obj);;All Meshes (*.fbx *.gltf *.glb *.obj *.nif);;All Files (*.*)"));
            if (picked.isEmpty()) return;
            QString err;
            PreviewMesh loaded = PreviewMeshes::loadStaticMesh(picked, &err);
            if (!loaded.isValid()) {
                QMessageBox::warning(this, tr("Mesh Load Failed"), err.isEmpty() ? tr("Could not load mesh.") : err);
                return;
            }
            m_mesh = std::move(loaded);
            m_meshPathEdit->setText(QFileInfo(m_mesh.sourcePath).fileName());
            m_meshPathEdit->setToolTip(QDir::toNativeSeparators(m_mesh.sourcePath));
            updateModeUi();
            m_rebakeTimer->start();
        });
        root->addWidget(btns);

        m_rebakeTimer = new QTimer(this);
        m_rebakeTimer->setSingleShot(true);
        m_rebakeTimer->setInterval(40);
        connect(m_rebakeTimer, &QTimer::timeout, this, [this] { rebakePreviewField(); });

        auto scheduleRebake = [this] { m_rebakeTimer->start(); };
        connect(m_modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
            updateModeUi();
            m_rebakeTimer->start();
        });
        connect(m_radiusEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [scheduleRebake](double) { scheduleRebake(); });
        connect(m_fadeEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [scheduleRebake](double) { scheduleRebake(); });
        connect(m_slicesEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [scheduleRebake](double) { scheduleRebake(); });
        connect(m_directXCheck, &QCheckBox::toggled, this, [scheduleRebake](bool) { scheduleRebake(); });
        connect(m_tileableCheck, &QCheckBox::toggled, this, [scheduleRebake](bool) { scheduleRebake(); });
        connect(m_worldRadiusCheck, &QCheckBox::toggled, this, [scheduleRebake](bool) { scheduleRebake(); });
        connect(m_insideCornersCheck, &QCheckBox::toggled, this, [scheduleRebake](bool) { scheduleRebake(); });

        connect(m_strengthEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) { refreshPreviewImage(); });
        connect(m_cavityEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) { refreshPreviewImage(); });
        connect(m_splitCheck, &QCheckBox::toggled, this, [this](bool) { refreshPreviewImage(); });

        updateModeUi();
        rebakePreviewField();
    }

    QString savedPath() const { return m_savedPath; }

private:
    void updateModeUi()
    {
        const bool meshMode = m_modeCombo->currentData().toBool();
        m_meshLabel->setVisible(meshMode);
        m_meshRowWidget->setVisible(meshMode);
        m_worldRadiusCheck->setVisible(meshMode);
        m_insideCornersCheck->setVisible(meshMode);
        m_tileableCheck->setVisible(!meshMode);

        if (!meshMode) {
            m_warningLabel->setVisible(false);
        } else if (!m_mesh.isValid() || m_mesh.sourcePath.isEmpty()) {
            m_warningLabel->setText(tr("No imported mesh loaded. Click Browse to load a cleaned FBX or glTF/GLB mesh (raw .nif geometry should be cleaned in Blender first)."));
            m_warningLabel->setVisible(true);
        } else if (m_mesh.sourcePath.endsWith(QStringLiteral(".nif"), Qt::CaseInsensitive)) {
            m_warningLabel->setText(tr("Warning: Raw .nif geometry often has split/uncleaned normals and topology. Clean up the mesh in Blender (or another 3D tool) and import as FBX or glTF/GLB for accurate Mesh-Normal Aware AO."));
            m_warningLabel->setVisible(true);
        } else {
            m_warningLabel->setVisible(false);
        }
    }

    void syncParams()
    {
        m_params.meshAware = m_modeCombo->currentData().toBool();
        m_params.radius = float(m_radiusEdit->value());
        m_params.strength = float(m_strengthEdit->value());
        m_params.cavity = float(m_cavityEdit->value());
        m_params.fade = float(m_fadeEdit->value());
        m_params.slices = int(std::lround(m_slicesEdit->value()));
        m_params.directX = m_directXCheck->isChecked();
        m_params.tileable = m_tileableCheck->isChecked();
        m_params.worldRadius = m_worldRadiusCheck->isChecked();
        m_params.insideCorners = m_insideCornersCheck->isChecked();
        m_params.sixteenBit = m_16bitCheck->isChecked();
    }

    void rebakePreviewField()
    {
        syncParams();
        const bool useMesh = m_params.meshAware && m_mesh.isValid() && !m_mesh.sourcePath.isEmpty();
        m_previewField = useMesh
            ? bakeMeshAwareField(m_previewNormal, m_mesh, m_params, m_previewScale)
            : bakeOcclusionField(m_previewNormal, m_params, m_previewScale);
        refreshPreviewImage();
    }

    void refreshPreviewImage()
    {
        syncParams();
        QImage ao = applyStrengthToImage(m_previewField, m_params.strength, m_params.cavity, false);
        if (ao.isNull()) return;
        QImage disp = ao.convertToFormat(QImage::Format_RGBA8888);
        if (m_splitCheck->isChecked()) {
            const QImage nrm = m_previewNormal.convertToFormat(QImage::Format_RGBA8888);
            const int mid = disp.width() / 2;
            QPainter p(&disp);
            p.drawImage(QRect(0, 0, mid, disp.height()), nrm, QRect(0, 0, mid, nrm.height()));
            p.setPen(QColor(255, 255, 255, 190));
            p.drawLine(mid, 0, mid, disp.height());
        }
        const QSize target = m_previewLabel->size().boundedTo(QSize(420, 420));
        m_previewLabel->setPixmap(QPixmap::fromImage(disp).scaled(
            std::max(256, target.width()), std::max(256, target.height()),
            Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }

    void runFullBake()
    {
        syncParams();
        const QString outPath = QDir::cleanPath(QDir::fromNativeSeparators(m_outputEdit->text().trimmed()));
        if (outPath.isEmpty()) {
            QMessageBox::warning(this, tr("Missing Output Path"), tr("Choose a destination .png file path."));
            return;
        }
        const bool useMesh = m_params.meshAware && m_mesh.isValid() && !m_mesh.sourcePath.isEmpty();
        if (useMesh && m_mesh.sourcePath.endsWith(QStringLiteral(".nif"), Qt::CaseInsensitive)) {
            if (QMessageBox::warning(this, tr("Uncleaned .nif Geometry"),
                    tr("The selected mesh is a raw .nif file. For accurate Mesh-Normal Aware AO, clean up the mesh in Blender and import it as FBX or glTF/GLB.\n\nContinue baking with this .nif anyway?"),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
                return;
        }
        QDir().mkpath(QFileInfo(outPath).absolutePath());
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const BakedField fullField = useMesh
            ? bakeMeshAwareField(m_fullNormal, m_mesh, m_params, 1.0f)
            : bakeOcclusionField(m_fullNormal, m_params, 1.0f);
        const QImage fullAo = applyStrengthToImage(fullField, m_params.strength, m_params.cavity, m_params.sixteenBit);
        const bool ok = !fullAo.isNull() && fullAo.save(outPath, "PNG", 90);
        QApplication::restoreOverrideCursor();
        if (!ok) {
            QMessageBox::critical(this, tr("Generate AO Failed"),
                tr("Could not write generated AO map to:\n%1").arg(QDir::toNativeSeparators(outPath)));
            return;
        }
        m_savedPath = outPath;
        accept();
    }

    QImage m_fullNormal;
    QImage m_previewNormal;
    PreviewMesh m_mesh;
    float m_previewScale = 1.0f;
    BakedField m_previewField;
    Params m_params;
    QString m_savedPath;

    QLabel* m_previewLabel = nullptr;
    QCheckBox* m_splitCheck = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QLabel* m_meshLabel = nullptr;
    QWidget* m_meshRowWidget = nullptr;
    QLineEdit* m_meshPathEdit = nullptr;
    DragNumericEdit* m_radiusEdit = nullptr;
    DragNumericEdit* m_strengthEdit = nullptr;
    DragNumericEdit* m_cavityEdit = nullptr;
    DragNumericEdit* m_fadeEdit = nullptr;
    DragNumericEdit* m_slicesEdit = nullptr;
    QCheckBox* m_directXCheck = nullptr;
    QCheckBox* m_tileableCheck = nullptr;
    QCheckBox* m_worldRadiusCheck = nullptr;
    QCheckBox* m_insideCornersCheck = nullptr;
    QCheckBox* m_16bitCheck = nullptr;
    QLabel* m_warningLabel = nullptr;
    QLineEdit* m_outputEdit = nullptr;
    QTimer* m_rebakeTimer = nullptr;
};

// Interactive Smart Metalness Mask Starter (Specular Threshold + Target Color/Hue Match)
class MetalnessStarterDialog final : public QDialog {
public:
    MetalnessStarterDialog(const QImage& fullBaseColor, const QImage& fullSpecMask,
                           const QString& defaultOutputPath, QWidget* parent = nullptr)
        : QDialog(parent), m_fullColor(fullBaseColor), m_fullSpec(fullSpecMask)
    {
        setWindowTitle(tr("Smart Metalness Mask Starter"));
        resize(820, 540);

        const int w = !fullBaseColor.isNull() ? fullBaseColor.width() : fullSpecMask.width();
        const int h = !fullBaseColor.isNull() ? fullBaseColor.height() : fullSpecMask.height();
        const int maxDim = std::max(w, h);
        const float sc = (maxDim > 512) ? (512.0f / float(maxDim)) : 1.0f;
        const int pw = std::max(1, int(std::lround(w * sc)));
        const int ph = std::max(1, int(std::lround(h * sc)));
        if (!fullBaseColor.isNull())
            m_prevColor = fullBaseColor.scaled(pw, ph, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
        if (!fullSpecMask.isNull())
            m_prevSpec = fullSpecMask.scaled(pw, ph, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8);

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(10, 10, 10, 10);
        root->setSpacing(8);

        auto* mainRow = new QHBoxLayout();
        mainRow->setSpacing(10);

        auto* prevWrap = new QFrame(this);
        prevWrap->setObjectName(QStringLiteral("Card"));
        auto* prevLay = new QVBoxLayout(prevWrap);
        prevLay->setContentsMargins(6, 6, 6, 6);
        prevLay->setSpacing(4);
        m_previewLabel = new QLabel(prevWrap);
        m_previewLabel->setMinimumSize(360, 360);
        m_previewLabel->setAlignment(Qt::AlignCenter);
        prevLay->addWidget(m_previewLabel, 1);

        auto* prevBar = new QHBoxLayout();
        m_splitCheck = new QCheckBox(tr("Split Color | Metalness"), prevWrap);
        m_splitCheck->setChecked(true);
        prevBar->addWidget(m_splitCheck);
        prevBar->addStretch(1);
        auto* resInfo = new QLabel(tr("Output: %1 x %2").arg(w).arg(h), prevWrap);
        resInfo->setObjectName(QStringLiteral("Muted"));
        prevBar->addWidget(resInfo);
        prevLay->addLayout(prevBar);
        mainRow->addWidget(prevWrap, 1);

        auto* ctrlWrap = new QWidget(this);
        ctrlWrap->setFixedWidth(340);
        auto* ctrlLay = new QVBoxLayout(ctrlWrap);
        ctrlLay->setContentsMargins(0, 0, 0, 0);
        ctrlLay->setSpacing(8);

        auto* intro = new QLabel(
            tr("Build a starting Base Metalness mask from specular intensity and/or target color/hue range (e.g. gold trim, brass, chrome)."),
            ctrlWrap);
        intro->setObjectName(QStringLiteral("Muted"));
        intro->setWordWrap(true);
        ctrlLay->addWidget(intro);

        auto* form = new QFormLayout();
        form->setSpacing(6);

        m_modeCombo = new QComboBox(ctrlWrap);
        m_modeCombo->addItems({tr("Specular AND Color"), tr("Specular OR Color"), tr("Specular Only"), tr("Color Only")});
        if (m_prevSpec.isNull()) m_modeCombo->setCurrentIndex(3);
        else m_modeCombo->setCurrentIndex(2);
        form->addRow(tr("Mode"), m_modeCombo);

        m_specThresh = new DragNumericEdit(ctrlWrap);
        m_specThresh->setRange(0.0, 1.0);
        m_specThresh->setSingleStep(0.01);
        m_specThresh->setDecimals(3);
        m_specThresh->setValue(0.55);
        m_specThresh->setEnabled(!m_prevSpec.isNull());
        form->addRow(tr("Specular threshold"), m_specThresh);

        auto* colorRow = new QWidget(ctrlWrap);
        auto* colorLay = new QHBoxLayout(colorRow);
        colorLay->setContentsMargins(0, 0, 0, 0);
        colorLay->setSpacing(6);
        m_targetColor = QColor(200, 175, 95);
        m_colorBtn = new QPushButton(tr("Pick Color…"), colorRow);
        m_colorSwatch = new QLabel(colorRow);
        m_colorSwatch->setFixedSize(26, 22);
        updateSwatch();
        colorLay->addWidget(m_colorSwatch);
        colorLay->addWidget(m_colorBtn, 1);
        form->addRow(tr("Target color"), colorRow);

        m_hueTol = new DragNumericEdit(ctrlWrap);
        m_hueTol->setRange(1.0, 180.0);
        m_hueTol->setSingleStep(1.0);
        m_hueTol->setDecimals(0);
        m_hueTol->setSuffix(QStringLiteral("°"));
        m_hueTol->setValue(25.0);
        form->addRow(tr("Hue tolerance"), m_hueTol);

        m_minSat = new DragNumericEdit(ctrlWrap);
        m_minSat->setRange(0.0, 1.0);
        m_minSat->setSingleStep(0.01);
        m_minSat->setDecimals(2);
        m_minSat->setValue(0.15);
        form->addRow(tr("Min saturation"), m_minSat);

        m_minVal = new DragNumericEdit(ctrlWrap);
        m_minVal->setRange(0.0, 1.0);
        m_minVal->setSingleStep(0.01);
        m_minVal->setDecimals(2);
        m_minVal->setValue(0.10);
        form->addRow(tr("Min brightness"), m_minVal);

        m_softness = new DragNumericEdit(ctrlWrap);
        m_softness->setRange(0.0, 0.25);
        m_softness->setSingleStep(0.005);
        m_softness->setDecimals(3);
        m_softness->setValue(0.04);
        form->addRow(tr("Edge softness"), m_softness);

        m_invertCheck = new QCheckBox(tr("Invert mask"), ctrlWrap);
        form->addRow(QString(), m_invertCheck);

        auto* outRow = new QWidget(ctrlWrap);
        auto* outLay = new QHBoxLayout(outRow);
        outLay->setContentsMargins(0, 0, 0, 0);
        outLay->setSpacing(4);
        m_outputEdit = new QLineEdit(QDir::toNativeSeparators(defaultOutputPath), outRow);
        auto* browseBtn = new QPushButton(tr("…"), outRow);
        browseBtn->setFixedWidth(28);
        outLay->addWidget(m_outputEdit, 1);
        outLay->addWidget(browseBtn);
        form->addRow(tr("Save to"), outRow);

        ctrlLay->addLayout(form);
        ctrlLay->addStretch(1);
        mainRow->addWidget(ctrlWrap);
        root->addLayout(mainRow, 1);

        auto* btns = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
        auto* saveBtn = btns->addButton(tr("Save && Assign Metalness"), QDialogButtonBox::AcceptRole);
        root->addWidget(btns);

        auto refresh = [this] { updatePreview(); };
        connect(m_splitCheck, &QCheckBox::toggled, this, refresh);
        connect(m_modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, refresh);
        connect(m_specThresh, qOverload<double>(&QDoubleSpinBox::valueChanged), this, refresh);
        connect(m_hueTol, qOverload<double>(&QDoubleSpinBox::valueChanged), this, refresh);
        connect(m_minSat, qOverload<double>(&QDoubleSpinBox::valueChanged), this, refresh);
        connect(m_minVal, qOverload<double>(&QDoubleSpinBox::valueChanged), this, refresh);
        connect(m_softness, qOverload<double>(&QDoubleSpinBox::valueChanged), this, refresh);
        connect(m_invertCheck, &QCheckBox::toggled, this, refresh);
        connect(m_colorBtn, &QPushButton::clicked, this, [this] {
            const QColor picked = QColorDialog::getColor(m_targetColor, this, tr("Select Target Metal Color"));
            if (picked.isValid()) {
                m_targetColor = picked;
                updateSwatch();
                updatePreview();
            }
        });
        connect(browseBtn, &QPushButton::clicked, this, [this] {
            const QString p = QFileDialog::getSaveFileName(this, tr("Save Metalness Mask"), m_outputEdit->text(), tr("PNG Image (*.png);;All Files (*.*)"));
            if (!p.isEmpty()) m_outputEdit->setText(QDir::toNativeSeparators(p));
        });
        connect(btns, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(saveBtn, &QPushButton::clicked, this, [this] {
            const QString outPath = QDir::cleanPath(QDir::fromNativeSeparators(m_outputEdit->text().trimmed()));
            if (outPath.isEmpty()) return;
            QApplication::setOverrideCursor(Qt::WaitCursor);
            const QImage mask = computeMask(m_fullColor, m_fullSpec);
            const bool ok = !mask.isNull() && mask.save(outPath, "PNG", 90);
            QApplication::restoreOverrideCursor();
            if (!ok) {
                QMessageBox::warning(this, tr("Save Failed"), tr("Could not write metalness mask to:\n%1").arg(QDir::toNativeSeparators(outPath)));
                return;
            }
            m_savedPath = outPath;
            accept();
        });

        updatePreview();
    }

    QString savedPath() const { return m_savedPath; }

private:
    void updateSwatch()
    {
        if (m_colorSwatch)
            m_colorSwatch->setStyleSheet(QStringLiteral("background: %1; border: 1px solid #555; border-radius: 3px;").arg(m_targetColor.name()));
    }

    QImage computeMask(const QImage& colorSrc, const QImage& specSrc) const
    {
        const int w = !colorSrc.isNull() ? colorSrc.width() : specSrc.width();
        const int h = !colorSrc.isNull() ? colorSrc.height() : specSrc.height();
        if (w <= 0 || h <= 0) return {};

        const QImage col = colorSrc.isNull() ? QImage()
            : ((colorSrc.width() == w && colorSrc.height() == h && colorSrc.format() == QImage::Format_RGBA8888)
                ? colorSrc : colorSrc.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888));
        const QImage spc = specSrc.isNull() ? QImage()
            : ((specSrc.width() == w && specSrc.height() == h && specSrc.format() == QImage::Format_Grayscale8)
                ? specSrc : specSrc.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8));

        const int mode = m_modeCombo->currentIndex();
        const float thresh = float(m_specThresh->value());
        const float soft = std::max(float(m_softness->value()), 1e-4f);
        const float hueTol = float(m_hueTol->value());
        const float minSat = float(m_minSat->value());
        const float minVal = float(m_minVal->value());
        const bool inv = m_invertCheck->isChecked();
        const float targetHue = std::max(0.0f, float(m_targetColor.hsvHueF()) * 360.0f);

        auto smoothstep = [](float e0, float e1, float x) {
            const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-5f), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        };

        QImage out(w, h, QImage::Format_Grayscale8);
        for (int y = 0; y < h; ++y) {
            const uchar* cRow = col.isNull() ? nullptr : col.constScanLine(y);
            const uchar* sRow = spc.isNull() ? nullptr : spc.constScanLine(y);
            uchar* dst = out.scanLine(y);
            for (int x = 0; x < w; ++x) {
                float mSpec = 1.0f;
                if (sRow) {
                    const float sv = sRow[x] * (1.0f / 255.0f);
                    mSpec = smoothstep(thresh - soft, thresh + soft, sv);
                }
                float mCol = 1.0f;
                if (cRow) {
                    const float r = cRow[x * 4 + 0] * (1.0f / 255.0f);
                    const float g = cRow[x * 4 + 1] * (1.0f / 255.0f);
                    const float b = cRow[x * 4 + 2] * (1.0f / 255.0f);
                    const float mx = std::max({r, g, b});
                    const float mn = std::min({r, g, b});
                    const float delta = mx - mn;
                    const float sat = (mx > 1e-5f) ? (delta / mx) : 0.0f;
                    float hue = 0.0f;
                    if (delta > 1e-5f) {
                        if (mx == r) hue = 60.0f * std::fmod((g - b) / delta + 6.0f, 6.0f);
                        else if (mx == g) hue = 60.0f * ((b - r) / delta + 2.0f);
                        else hue = 60.0f * ((r - g) / delta + 4.0f);
                    }
                    float dh = std::abs(hue - targetHue);
                    if (dh > 180.0f) dh = 360.0f - dh;
                    const float hMatch = (minSat <= 0.01f && sat < 0.05f) ? 1.0f
                        : (1.0f - smoothstep(hueTol * 0.8f, hueTol + soft * 60.0f, dh));
                    const float sMatch = smoothstep(minSat - soft, minSat + soft, sat);
                    const float vMatch = smoothstep(minVal - soft, minVal + soft, mx);
                    mCol = hMatch * sMatch * vMatch;
                }
                float m = 0.0f;
                if (mode == 0) m = mSpec * mCol;
                else if (mode == 1) m = std::max(mSpec, mCol);
                else if (mode == 2) m = mSpec;
                else m = mCol;
                if (inv) m = 1.0f - m;
                dst[x] = uchar(std::clamp(int(std::lround(m * 255.0f)), 0, 255));
            }
        }
        return out;
    }

    void updatePreview()
    {
        const QImage mask = computeMask(m_prevColor, m_prevSpec);
        if (mask.isNull()) return;
        QImage vis = mask.convertToFormat(QImage::Format_RGB888);
        if (m_splitCheck->isChecked() && !m_prevColor.isNull()) {
            const int mid = vis.width() / 2;
            const QImage colRgb = m_prevColor.convertToFormat(QImage::Format_RGB888);
            for (int y = 0; y < vis.height(); ++y) {
                uchar* dst = vis.scanLine(y);
                const uchar* src = colRgb.constScanLine(y);
                std::memcpy(dst, src, size_t(mid) * 3);
                if (mid < vis.width()) { dst[mid * 3 + 0] = 220; dst[mid * 3 + 1] = 180; dst[mid * 3 + 2] = 60; }
            }
        }
        m_previewLabel->setPixmap(QPixmap::fromImage(vis).scaled(
            m_previewLabel->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }

    QImage m_fullColor;
    QImage m_fullSpec;
    QImage m_prevColor;
    QImage m_prevSpec;
    QColor m_targetColor;
    QString m_savedPath;
    QLabel* m_previewLabel = nullptr;
    QCheckBox* m_splitCheck = nullptr;
    QComboBox* m_modeCombo = nullptr;
    DragNumericEdit* m_specThresh = nullptr;
    QPushButton* m_colorBtn = nullptr;
    QLabel* m_colorSwatch = nullptr;
    DragNumericEdit* m_hueTol = nullptr;
    DragNumericEdit* m_minSat = nullptr;
    DragNumericEdit* m_minVal = nullptr;
    DragNumericEdit* m_softness = nullptr;
    QCheckBox* m_invertCheck = nullptr;
    QLineEdit* m_outputEdit = nullptr;
};

} // namespace NormalToAo
