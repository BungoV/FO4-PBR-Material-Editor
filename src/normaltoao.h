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
#include <future>
#include <thread>
#include <vector>

#include "dragnumericedit.h"

namespace NormalToAo {

struct Params {
    float radius = 24.0f;    // horizon search radius in pixels (at full resolution)
    float strength = 1.25f;  // overall AO darkening strength
    float cavity = 0.40f;    // fine-scale normal divergence crevice darkening
    float contrast = 1.0f;   // gamma / power curve
    float minAo = 0.08f;     // floor so deep crevices don't crush to pure 0
    bool flipGreen = false;  // false = DirectX (FO4 default, Y-), true = OpenGL (Y+)
    bool tileable = true;    // wrap UVs at edges vs clamp
};

struct SlopeMip {
    int w = 0;
    int h = 0;
    // Packed (sx, sy) where sx = nx/nz, sy = ny/nz (DirectX image-space slopes)
    std::vector<float> sx;
    std::vector<float> sy;
};

inline std::vector<SlopeMip> buildSlopePyramid(const QImage& normalImg, bool flipGreen)
{
    std::vector<SlopeMip> mips;
    if (normalImg.isNull() || normalImg.width() <= 0 || normalImg.height() <= 0) return mips;

    const QImage rgba = (normalImg.format() == QImage::Format_RGBA8888)
        ? normalImg : normalImg.convertToFormat(QImage::Format_RGBA8888);
    const int w0 = rgba.width();
    const int h0 = rgba.height();

    SlopeMip base;
    base.w = w0;
    base.h = h0;
    base.sx.resize(size_t(w0) * size_t(h0));
    base.sy.resize(size_t(w0) * size_t(h0));

    const float ySign = flipGreen ? -1.0f : 1.0f;
    for (int y = 0; y < h0; ++y) {
        const uchar* row = rgba.constScanLine(y);
        float* dstX = base.sx.data() + size_t(y) * size_t(w0);
        float* dstY = base.sy.data() + size_t(y) * size_t(w0);
        for (int x = 0; x < w0; ++x) {
            const float nx = (row[x * 4 + 0] * (1.0f / 255.0f)) * 2.0f - 1.0f;
            const float ny = ((row[x * 4 + 1] * (1.0f / 255.0f)) * 2.0f - 1.0f) * ySign;
            const float nz2 = std::max(1.0f - nx * nx - ny * ny, 0.0f);
            const float invNz = 1.0f / std::max(std::sqrt(nz2), 0.30f);
            dstX[x] = std::clamp(nx * invNz, -3.5f, 3.5f);
            dstY[x] = std::clamp(ny * invNz, -3.5f, 3.5f);
        }
    }
    mips.push_back(std::move(base));

    while (mips.back().w > 2 && mips.back().h > 2 && mips.size() < 9) {
        const SlopeMip& prev = mips.back();
        SlopeMip next;
        next.w = std::max(1, prev.w / 2);
        next.h = std::max(1, prev.h / 2);
        next.sx.resize(size_t(next.w) * size_t(next.h));
        next.sy.resize(size_t(next.w) * size_t(next.h));
        for (int y = 0; y < next.h; ++y) {
            const int y0 = std::min(y * 2, prev.h - 1);
            const int y1 = std::min(y * 2 + 1, prev.h - 1);
            for (int x = 0; x < next.w; ++x) {
                const int x0 = std::min(x * 2, prev.w - 1);
                const int x1 = std::min(x * 2 + 1, prev.w - 1);
                const size_t i00 = size_t(y0) * size_t(prev.w) + size_t(x0);
                const size_t i10 = size_t(y0) * size_t(prev.w) + size_t(x1);
                const size_t i01 = size_t(y1) * size_t(prev.w) + size_t(x0);
                const size_t i11 = size_t(y1) * size_t(prev.w) + size_t(x1);
                const size_t di = size_t(y) * size_t(next.w) + size_t(x);
                next.sx[di] = 0.25f * (prev.sx[i00] + prev.sx[i10] + prev.sx[i01] + prev.sx[i11]);
                next.sy[di] = 0.25f * (prev.sy[i00] + prev.sy[i10] + prev.sy[i01] + prev.sy[i11]);
            }
        }
        mips.push_back(std::move(next));
    }
    return mips;
}

inline QImage generateFromPyramid(const std::vector<SlopeMip>& mips, const Params& p, float radiusScale = 1.0f)
{
    if (mips.empty()) return {};
    const int w = mips[0].w;
    const int h = mips[0].h;
    QImage out(w, h, QImage::Format_Grayscale8);

    const float effRadius = std::max(1.5f, p.radius * radiusScale);
    const int maxMip = int(mips.size()) - 1;

    // 16 evenly spaced ray directions around the full circle
    constexpr int kDirs = 16;
    float dirX[kDirs], dirY[kDirs];
    for (int d = 0; d < kDirs; ++d) {
        const float a = float(d) * (6.28318530718f / float(kDirs));
        dirX[d] = std::cos(a);
        dirY[d] = std::sin(a);
    }

    // Exponentially spaced step radii up to effRadius, sampling appropriate mip level per step
    struct Tap {
        float dist;
        float stepLen;
        int mip;
        float mipScale;
    };
    std::vector<Tap> taps;
    float prevD = 0.0f;
    for (float d = 1.0f; d <= effRadius + 0.25f; ) {
        const float clampedD = std::min(d, effRadius);
        const float stepLen = std::max(1.0f, clampedD - prevD);
        const int mip = std::clamp(int(std::floor(std::log2(std::max(1.0f, stepLen)))), 0, maxMip);
        taps.push_back({clampedD, stepLen, mip, 1.0f / float(1 << mip)});
        prevD = clampedD;
        if (clampedD >= effRadius) break;
        d = std::max(d + 1.0f, d * 1.55f);
    }

    auto sampleCoord = [](int v, int limit, bool wrap) -> int {
        if (wrap) {
            int m = v % limit;
            return (m < 0) ? (m + limit) : m;
        }
        return std::clamp(v, 0, limit - 1);
    };

    const bool tile = p.tileable;
    const float str = std::max(0.0f, p.strength);
    const float cav = std::max(0.0f, p.cavity);
    const float gam = std::clamp(p.contrast, 0.1f, 6.0f);
    const float floorAo = std::clamp(p.minAo, 0.0f, 0.9f);

    const unsigned hwThreads = std::max(1u, std::thread::hardware_concurrency());
    const int numWorkers = (w * h >= 65536) ? int(std::min(hwThreads, 16u)) : 1;

    auto processRows = [&](int yStart, int yEnd) {
        const SlopeMip& m0 = mips[0];
        for (int y = yStart; y < yEnd; ++y) {
            uchar* dstRow = out.scanLine(y);
            const int ym1 = sampleCoord(y - 1, h, tile);
            const int yp1 = sampleCoord(y + 1, h, tile);
            for (int x = 0; x < w; ++x) {
                float occSum = 0.0f;
                for (int d = 0; d < kDirs; ++d) {
                    const float dx = dirX[d];
                    const float dy = dirY[d];
                    float relH = 0.0f;
                    float maxSinH = 0.0f;
                    for (const Tap& t : taps) {
                        const SlopeMip& m = mips[t.mip];
                        const int sx = sampleCoord(int(std::lround((float(x) + dx * t.dist) * t.mipScale)), m.w, tile);
                        const int sy = sampleCoord(int(std::lround((float(y) + dy * t.dist) * t.mipScale)), m.h, tile);
                        const size_t idx = size_t(sy) * size_t(m.w) + size_t(sx);
                        // Height change along ray: dh/dr = -(sx * dx + sy * dy)
                        const float slopeAlong = -(m.sx[idx] * dx + m.sy[idx] * dy);
                        relH += slopeAlong * t.stepLen;
                        if (relH > 0.0f) {
                            const float sinH = relH / std::sqrt(relH * relH + t.dist * t.dist);
                            const float atten = 1.0f - (t.dist / (effRadius * 1.15f));
                            const float weighted = sinH * std::max(atten, 0.0f);
                            if (weighted > maxSinH) maxSinH = weighted;
                        }
                    }
                    occSum += maxSinH;
                }
                const float horizonOcc = (occSum / float(kDirs)) * str * 1.65f;

                // Fine-scale cavity from local normal divergence (crevices = negative div -> occluded)
                float cavOcc = 0.0f;
                if (cav > 1e-4f) {
                    const int xm1 = sampleCoord(x - 1, w, tile);
                    const int xp1 = sampleCoord(x + 1, w, tile);
                    const float dSx = m0.sx[size_t(y) * size_t(w) + size_t(xp1)] - m0.sx[size_t(y) * size_t(w) + size_t(xm1)];
                    const float dSy = m0.sy[size_t(yp1) * size_t(w) + size_t(x)] - m0.sy[size_t(ym1) * size_t(w) + size_t(x)];
                    const float div = 0.5f * (dSx + dSy);
                    cavOcc = std::clamp(-div * 0.35f, 0.0f, 1.0f) * cav;
                }

                float ao = std::clamp(1.0f - horizonOcc - cavOcc, 0.0f, 1.0f);
                ao = std::pow(ao, gam);
                ao = floorAo + (1.0f - floorAo) * ao;
                dstRow[x] = uchar(std::clamp(int(std::lround(ao * 255.0f)), 0, 255));
            }
        }
    };

    if (numWorkers <= 1) {
        processRows(0, h);
    } else {
        std::vector<std::future<void>> futs;
        futs.reserve(size_t(numWorkers));
        const int chunk = (h + numWorkers - 1) / numWorkers;
        for (int t = 0; t < numWorkers; ++t) {
            const int ys = t * chunk;
            const int ye = std::min(h, ys + chunk);
            if (ys >= ye) break;
            futs.push_back(std::async(std::launch::async, processRows, ys, ye));
        }
        for (auto& f : futs) f.get();
    }
    return out;
}

inline QImage generate(const QImage& normalImg, const Params& p)
{
    const auto mips = buildSlopePyramid(normalImg, p.flipGreen);
    return generateFromPyramid(mips, p, 1.0f);
}

class NormalToAoDialog final : public QDialog {
public:
    NormalToAoDialog(const QImage& fullNormal, const QString& defaultOutputPath, bool defaultFlipGreen, QWidget* parent = nullptr)
        : QDialog(parent), m_fullNormal(fullNormal)
    {
        setWindowTitle(tr("Generate Ambient Occlusion from Normal Map"));
        resize(760, 500);

        // Prepare downscaled preview normal map (<= 512 px) for instant live slider response
        const int maxDim = std::max(fullNormal.width(), fullNormal.height());
        m_previewScale = (maxDim > 512) ? (512.0f / float(maxDim)) : 1.0f;
        m_previewNormal = (maxDim > 512)
            ? fullNormal.scaled(std::max(1, int(std::lround(fullNormal.width() * m_previewScale))),
                                std::max(1, int(std::lround(fullNormal.height() * m_previewScale))),
                                Qt::KeepAspectRatio, Qt::SmoothTransformation)
            : fullNormal;
        m_params.flipGreen = defaultFlipGreen;
        m_previewMips = buildSlopePyramid(m_previewNormal, m_params.flipGreen);

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(10, 10, 10, 10);
        root->setSpacing(8);

        auto* mainRow = new QHBoxLayout();
        mainRow->setSpacing(10);

        // Left: live AO preview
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
        m_splitCheck->setChecked(false);
        prevBar->addWidget(m_splitCheck);
        prevBar->addStretch(1);
        auto* resInfo = new QLabel(tr("Output: %1 x %2").arg(fullNormal.width()).arg(fullNormal.height()), previewWrap);
        resInfo->setObjectName(QStringLiteral("Muted"));
        prevBar->addWidget(resInfo);
        prevLay->addLayout(prevBar);
        mainRow->addWidget(previewWrap, 1);

        // Right: controls
        auto* ctrlWrap = new QWidget(this);
        ctrlWrap->setFixedWidth(310);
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
        m_radiusEdit->setToolTip(tr("Horizon search radius in pixels for broad ambient occlusion."));
        m_strengthEdit = makeNum(0.0, 3.0, 0.05, m_params.strength, 2);
        m_strengthEdit->setToolTip(tr("Overall horizon AO darkening strength."));
        m_cavityEdit = makeNum(0.0, 2.0, 0.05, m_params.cavity, 2);
        m_cavityEdit->setToolTip(tr("Fine-scale crevice darkening derived from local normal divergence."));
        m_contrastEdit = makeNum(0.25, 4.0, 0.05, m_params.contrast, 2);
        m_contrastEdit->setToolTip(tr("Gamma contrast curve applied to the AO map."));
        m_floorEdit = makeNum(0.0, 0.5, 0.01, m_params.minAo, 2);
        m_floorEdit->setToolTip(tr("Minimum brightness floor so deep crevices never crush to pure black."));

        m_flipGreenCheck = new QCheckBox(tr("Flip Green (OpenGL Y+)"), ctrlWrap);
        m_flipGreenCheck->setChecked(m_params.flipGreen);
        m_flipGreenCheck->setToolTip(tr("Unchecked = DirectX / Fallout 4 normal convention (Y-). Check if crevices look inverted."));
        m_tileableCheck = new QCheckBox(tr("Tileable (Wrap UV)"), ctrlWrap);
        m_tileableCheck->setChecked(m_params.tileable);
        m_tileableCheck->setToolTip(tr("Wrap samples across image edges for seamless tiling textures."));

        form->addRow(tr("Radius"), m_radiusEdit);
        form->addRow(tr("Strength"), m_strengthEdit);
        form->addRow(tr("Cavity detail"), m_cavityEdit);
        form->addRow(tr("Contrast"), m_contrastEdit);
        form->addRow(tr("Min floor"), m_floorEdit);
        form->addRow(QString(), m_flipGreenCheck);
        form->addRow(QString(), m_tileableCheck);
        ctrlLay->addLayout(form);

        auto* note = new QLabel(
            tr("Generates AO purely from the tangent-space normal map (no mesh bake required). "
               "Mesh-assisted AO baking is intentionally omitted here because raw .nif geometry requires cleanup in Blender and re-import as FBX or glTF."),
            ctrlWrap);
        note->setObjectName(QStringLiteral("Muted"));
        note->setWordWrap(true);
        ctrlLay->addWidget(note);
        ctrlLay->addStretch(1);

        mainRow->addWidget(ctrlWrap);
        root->addLayout(mainRow, 1);

        // Output file path row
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

        // Debounced live preview timer
        m_previewTimer = new QTimer(this);
        m_previewTimer->setSingleShot(true);
        m_previewTimer->setInterval(25);
        connect(m_previewTimer, &QTimer::timeout, this, [this] { refreshPreview(); });

        auto schedule = [this] { m_previewTimer->start(); };
        connect(m_radiusEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [schedule](double) { schedule(); });
        connect(m_strengthEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [schedule](double) { schedule(); });
        connect(m_cavityEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [schedule](double) { schedule(); });
        connect(m_contrastEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [schedule](double) { schedule(); });
        connect(m_floorEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [schedule](double) { schedule(); });
        connect(m_tileableCheck, &QCheckBox::toggled, this, [schedule](bool) { schedule(); });
        connect(m_splitCheck, &QCheckBox::toggled, this, [schedule](bool) { schedule(); });
        connect(m_flipGreenCheck, &QCheckBox::toggled, this, [this](bool checked) {
            m_params.flipGreen = checked;
            m_previewMips = buildSlopePyramid(m_previewNormal, checked);
            m_previewTimer->start();
        });

        refreshPreview();
    }

    QString savedPath() const { return m_savedPath; }

private:
    void syncParams()
    {
        m_params.radius = float(m_radiusEdit->value());
        m_params.strength = float(m_strengthEdit->value());
        m_params.cavity = float(m_cavityEdit->value());
        m_params.contrast = float(m_contrastEdit->value());
        m_params.minAo = float(m_floorEdit->value());
        m_params.flipGreen = m_flipGreenCheck->isChecked();
        m_params.tileable = m_tileableCheck->isChecked();
    }

    void refreshPreview()
    {
        syncParams();
        QImage ao = generateFromPyramid(m_previewMips, m_params, m_previewScale);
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
        const QImage fullAo = generate(m_fullNormal, m_params);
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
    std::vector<SlopeMip> m_previewMips;
    Params m_params;
    QString m_savedPath;

    QLabel* m_previewLabel = nullptr;
    QCheckBox* m_splitCheck = nullptr;
    DragNumericEdit* m_radiusEdit = nullptr;
    DragNumericEdit* m_strengthEdit = nullptr;
    DragNumericEdit* m_cavityEdit = nullptr;
    DragNumericEdit* m_contrastEdit = nullptr;
    DragNumericEdit* m_floorEdit = nullptr;
    QCheckBox* m_flipGreenCheck = nullptr;
    QCheckBox* m_tileableCheck = nullptr;
    QLineEdit* m_outputEdit = nullptr;
    QTimer* m_previewTimer = nullptr;
};

} // namespace NormalToAo
