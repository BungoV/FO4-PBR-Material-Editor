#pragma once

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <complex>
#include <future>
#include <thread>
#include <vector>

#include "dragnumericedit.h"

namespace NormalToAo {

struct Params {
    float radius = 16.0f;    // GTAO horizon search radius in texels (matches Bungo's Tools default)
    float strength = 1.0f;   // live AO strength: ao = clamp(1 - strength * occ, 0, 1)
    float cavity = 0.0f;     // optional fine-scale divergence cavity darkening
    float fade = 0.0f;       // optional outer-edge falloff share [0..1] (0 = sharp Cycles match)
    int slices = 8;          // GTAO slice count (8 slices = 16 half-directions)
    bool directX = true;     // true = DirectX / FO4 (Y-), false = OpenGL (Y+)
    bool tileable = true;    // wrap UVs across edges vs mirror-pad clamp
    bool sixteenBit = false; // save 16-bit Grayscale16 PNG to preserve subtle gradients
};

struct BakedField {
    int w = 0;
    int h = 0;
    std::vector<float> occ;  // raw GTAO occlusion [0..1] (= 1 - vis)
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
        // Mirror-pad for non-tileable or non-power-of-two maps (zero wraparound seam)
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

    // H_hat = (-i * wx * Gx_hat - i * wy * Gy_hat) / (wx^2 + wy^2)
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

// Bake raw GTAO horizon occlusion + fine cavity field (Jimenez et al. 2016, exact match to Bungo's Tools _nmao_horizon_vis)
inline BakedField bakeOcclusionField(const QImage& normalImg, const Params& p, float radiusScale = 1.0f)
{
    BakedField out;
    if (normalImg.isNull() || normalImg.width() <= 0 || normalImg.height() <= 0) return out;

    const QImage rgba = (normalImg.format() == QImage::Format_RGBA8888)
        ? normalImg : normalImg.convertToFormat(QImage::Format_RGBA8888);
    const int w = rgba.width();
    const int h = rgba.height();
    out.w = w;
    out.h = h;
    out.occ.assign(size_t(w) * size_t(h), 0.0f);
    out.cav.assign(size_t(w) * size_t(h), 0.0f);

    // 1. Decode tangent-space normals and slopes gx = -nx/nz, gy = -ny/nz (DirectX Y- down in image coords)
    std::vector<float> nxArr(size_t(w) * size_t(h));
    std::vector<float> nyArr(size_t(w) * size_t(h));
    std::vector<float> nzArr(size_t(w) * size_t(h));
    std::vector<float> gx(size_t(w) * size_t(h));
    std::vector<float> gy(size_t(w) * size_t(h));

    const float ySign = p.directX ? 1.0f : -1.0f;
    for (int y = 0; y < h; ++y) {
        const uchar* row = rgba.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const float nx = (row[x * 4 + 0] * (1.0f / 255.0f)) * 2.0f - 1.0f;
            const float ny = ((row[x * 4 + 1] * (1.0f / 255.0f)) * 2.0f - 1.0f) * ySign;
            const float nz = std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0f));
            const float nzSafe = std::max(nz, 0.25f);
            const float gxv = std::clamp(-nx / nzSafe, -4.0f, 4.0f);
            const float gyv = std::clamp(-ny / nzSafe, -4.0f, 4.0f);
            gx[i] = gxv;
            gy[i] = gyv;
            const float inv = 1.0f / std::sqrt(1.0f + gxv * gxv + gyv * gyv);
            nxArr[i] = -gxv * inv;
            nyArr[i] = -gyv * inv;
            nzArr[i] = inv;
        }
    }

    // 2. Frankot-Chellappa Poisson height field
    const std::vector<float> hgt = poissonHeight(gx, gy, w, h, p.tileable);

    // 3. Jimenez 2016 GTAO horizon visibility over the height field
    const float R = std::max(1.5f, p.radius * radiusScale);
    const int slices = std::clamp(p.slices, 4, 16);
    constexpr float kRatio = 1.15f;
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kHalfPi = 1.57079632679489661923f;

    std::vector<float> dists;
    for (float s = 1.0f; s < R; s *= kRatio) dists.push_back(s);
    dists.push_back(R);

    struct SliceDir {
        float dx, dy;
        std::vector<std::pair<int, int>> posOffsets;
        std::vector<std::pair<int, int>> negOffsets;
    };
    std::vector<SliceDir> sliceDirs(static_cast<size_t>(slices));
    for (int i = 0; i < slices; ++i) {
        const float phi = kPi * (float(i) + 0.5f) / float(slices);
        const float dx = std::cos(phi);
        const float dy = std::sin(phi);
        sliceDirs[size_t(i)].dx = dx;
        sliceDirs[size_t(i)].dy = dy;
        auto fillSide = [&](float sg, std::vector<std::pair<int, int>>& dst) {
            for (float s : dists) {
                const int ox = int(std::lround(sg * s * dx));
                const int oy = int(std::lround(sg * s * dy));
                if (ox == 0 && oy == 0) continue;
                if (dst.empty() || dst.back().first != ox || dst.back().second != oy)
                    dst.emplace_back(ox, oy);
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

    const bool tile = p.tileable;
    const float fade = std::clamp(p.fade, 0.0f, 1.0f);
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const int workers = (w * h >= 16384) ? int(std::min(hw, 16u)) : 1;

    auto processRows = [&](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            const int ym1 = sampleCoord(y - 1, h, tile);
            const int yp1 = sampleCoord(y + 1, h, tile);
            for (int x = 0; x < w; ++x) {
                const size_t idx = size_t(y) * size_t(w) + size_t(x);
                const float h0 = hgt[idx];
                const float nx = nxArr[idx], ny = nyArr[idx], nz = nzArr[idx];
                float acc = 0.0f;

                for (int si = 0; si < slices; ++si) {
                    const SliceDir& sd = sliceDirs[size_t(si)];
                    const float np_ = nx * sd.dx + ny * sd.dy;
                    const float lenp = std::sqrt(np_ * np_ + nz * nz);
                    const float gam = std::atan2(np_, nz);

                    auto traceSide = [&](const std::vector<std::pair<int, int>>& offs) -> float {
                        float best = -kHalfPi;
                        for (const auto& [ox, oy] : offs) {
                            const int sx = sampleCoord(x + ox, w, tile);
                            const int sy = sampleCoord(y + oy, h, tile);
                            const float dh = hgt[size_t(sy) * size_t(w) + size_t(sx)] - h0;
                            const float dist = std::hypot(float(ox), float(oy));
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

                // Fine-scale cavity from local normal divergence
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

class NormalToAoDialog final : public QDialog {
public:
    NormalToAoDialog(const QImage& fullNormal, const QString& defaultOutputPath, bool defaultFlipGreen, QWidget* parent = nullptr)
        : QDialog(parent), m_fullNormal(fullNormal)
    {
        setWindowTitle(tr("Generate Ambient Occlusion from Normal Map"));
        resize(760, 500);

        const int maxDim = std::max(fullNormal.width(), fullNormal.height());
        m_previewScale = (maxDim > 512) ? (512.0f / float(maxDim)) : 1.0f;
        m_previewNormal = (maxDim > 512)
            ? fullNormal.scaled(std::max(1, int(std::lround(fullNormal.width() * m_previewScale))),
                                std::max(1, int(std::lround(fullNormal.height() * m_previewScale))),
                                Qt::KeepAspectRatio, Qt::SmoothTransformation)
            : fullNormal;
        m_params.directX = !defaultFlipGreen;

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
        ctrlWrap->setFixedWidth(315);
        auto* ctrlLay = new QVBoxLayout(ctrlWrap);
        ctrlLay->setContentsMargins(0, 0, 0, 0);
        ctrlLay->setSpacing(8);

        auto* form = new QFormLayout();
        form->setHorizontalSpacing(8);
        form->setVerticalSpacing(6);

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
        m_directXCheck->setToolTip(tr("Checked = DirectX / Fallout 4 (Y-). Uncheck for OpenGL (Y+)."));
        m_tileableCheck = new QCheckBox(tr("Tileable (Wrap UV)"), ctrlWrap);
        m_tileableCheck->setChecked(m_params.tileable);
        m_tileableCheck->setToolTip(tr("Wrap Poisson height & horizon rays across edges for seamless textures."));
        m_16bitCheck = new QCheckBox(tr("Save 16-bit PNG"), ctrlWrap);
        m_16bitCheck->setChecked(m_params.sixteenBit);
        m_16bitCheck->setToolTip(tr("Write a 16-bit Grayscale PNG to eliminate 8-bit gradient banding."));

        form->addRow(tr("Radius"), m_radiusEdit);
        form->addRow(tr("Strength"), m_strengthEdit);
        form->addRow(tr("Cavity"), m_cavityEdit);
        form->addRow(tr("Horizon fade"), m_fadeEdit);
        form->addRow(tr("Slices"), m_slicesEdit);
        form->addRow(QString(), m_directXCheck);
        form->addRow(QString(), m_tileableCheck);
        form->addRow(QString(), m_16bitCheck);
        ctrlLay->addLayout(form);

        auto* note = new QLabel(
            tr("Uses Bungo's Tools map-only algorithm (Frankot-Chellappa Poisson height + Jimenez 2016 GTAO horizon visibility). "
               "Mesh-normal-aware baking is intentionally omitted here because raw .nif meshes require topology cleanup in Blender and re-import as FBX or glTF."),
            ctrlWrap);
        note->setObjectName(QStringLiteral("Muted"));
        note->setWordWrap(true);
        ctrlLay->addWidget(note);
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
        root->addWidget(btns);

        // Geometry-dependent controls trigger a debounced rebake of the 512px preview field;
        // Strength / Cavity / Split update instantaneously from the cached field!
        m_rebakeTimer = new QTimer(this);
        m_rebakeTimer->setSingleShot(true);
        m_rebakeTimer->setInterval(40);
        connect(m_rebakeTimer, &QTimer::timeout, this, [this] { rebakePreviewField(); });

        auto scheduleRebake = [this] { m_rebakeTimer->start(); };
        connect(m_radiusEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [scheduleRebake](double) { scheduleRebake(); });
        connect(m_fadeEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [scheduleRebake](double) { scheduleRebake(); });
        connect(m_slicesEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [scheduleRebake](double) { scheduleRebake(); });
        connect(m_directXCheck, &QCheckBox::toggled, this, [scheduleRebake](bool) { scheduleRebake(); });
        connect(m_tileableCheck, &QCheckBox::toggled, this, [scheduleRebake](bool) { scheduleRebake(); });

        connect(m_strengthEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) { refreshPreviewImage(); });
        connect(m_cavityEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double) { refreshPreviewImage(); });
        connect(m_splitCheck, &QCheckBox::toggled, this, [this](bool) { refreshPreviewImage(); });

        rebakePreviewField();
    }

    QString savedPath() const { return m_savedPath; }

private:
    void syncParams()
    {
        m_params.radius = float(m_radiusEdit->value());
        m_params.strength = float(m_strengthEdit->value());
        m_params.cavity = float(m_cavityEdit->value());
        m_params.fade = float(m_fadeEdit->value());
        m_params.slices = int(std::lround(m_slicesEdit->value()));
        m_params.directX = m_directXCheck->isChecked();
        m_params.tileable = m_tileableCheck->isChecked();
        m_params.sixteenBit = m_16bitCheck->isChecked();
    }

    void rebakePreviewField()
    {
        syncParams();
        m_previewField = bakeOcclusionField(m_previewNormal, m_params, m_previewScale);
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
        QDir().mkpath(QFileInfo(outPath).absolutePath());
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const BakedField fullField = bakeOcclusionField(m_fullNormal, m_params, 1.0f);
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
    float m_previewScale = 1.0f;
    BakedField m_previewField;
    Params m_params;
    QString m_savedPath;

    QLabel* m_previewLabel = nullptr;
    QCheckBox* m_splitCheck = nullptr;
    DragNumericEdit* m_radiusEdit = nullptr;
    DragNumericEdit* m_strengthEdit = nullptr;
    DragNumericEdit* m_cavityEdit = nullptr;
    DragNumericEdit* m_fadeEdit = nullptr;
    DragNumericEdit* m_slicesEdit = nullptr;
    QCheckBox* m_directXCheck = nullptr;
    QCheckBox* m_tileableCheck = nullptr;
    QCheckBox* m_16bitCheck = nullptr;
    QLineEdit* m_outputEdit = nullptr;
    QTimer* m_rebakeTimer = nullptr;
};

} // namespace NormalToAo
