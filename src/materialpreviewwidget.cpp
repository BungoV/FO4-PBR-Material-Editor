#include "materialpreviewwidget.h"
#include "bgsmreader.h"
#include "colorpicker.h"
#include "disclosureicon.h"
#include "dragnumericedit.h"
#include "previewenvironmentsettings.h"
#include "texturearchive.h"
#include "texturecache.h"
#include "textureimage.h"
#include "texturepacker.h"
#include "wheelfocusguard.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QDoubleSpinBox>
#include <QMimeData>
#include <QUrl>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QFormLayout>
#include <QGridLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QSet>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QThreadPool>
#include <future>
#include <QPainterPath>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStyleOptionToolButton>
#include <QStylePainter>
#include <QTabWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QHeaderView>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <QAbstractSpinBox>
#include <QContextMenuEvent>
#include <QMenu>

namespace {

// Right-click "Reset to Default" for preview-panel controls, plus "Reset All <tab>
// Settings" for the tab the control sits on. Spin boxes keep their usual edit actions
// below the reset entries. A filter with no per-control reset (the tab page itself, which
// sees right-clicks on labels and empty space) offers only the tab reset.
class ResetMenuFilter final : public QObject {
public:
    ResetMenuFilter(QObject* parent, std::function<void()> resetOne, QString tabResetLabel, std::function<void()> resetTab)
        : QObject(parent), m_resetOne(std::move(resetOne)), m_tabResetLabel(std::move(tabResetLabel)), m_resetTab(std::move(resetTab)) {}

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() != QEvent::ContextMenu)
            return QObject::eventFilter(watched, event);
        auto* widget = qobject_cast<QWidget*>(watched);
        if (!widget)
            return false;
        QMenu menu(widget);
        if (m_resetOne)
            menu.addAction(QObject::tr("Reset to Default"), m_resetOne);
        if (m_resetTab)
            menu.addAction(m_tabResetLabel, m_resetTab);
        std::unique_ptr<QMenu> editMenu;
        QLineEdit* edit = qobject_cast<QLineEdit*>(widget);
        if (!edit) {
            if (auto* spin = qobject_cast<QAbstractSpinBox*>(widget))
                edit = spin->findChild<QLineEdit*>();
        }
        if (edit && m_resetOne) {
            editMenu.reset(edit->createStandardContextMenu());
            menu.addSeparator();
            menu.addActions(editMenu->actions());
        }
        menu.exec(static_cast<QContextMenuEvent*>(event)->globalPos());
        return true;
    }

private:
    std::function<void()> m_resetOne;
    QString m_tabResetLabel;
    std::function<void()> m_resetTab;
};

// One tab's resets: each control with its own default, run in order for the whole tab.
struct TabResets {
    QString label;
    std::vector<std::pair<QWidget*, std::function<void()>>> controls;
    std::function<void()> before; // runs ahead of the controls (e.g. suppress derived-light side effects)
    std::function<void()> after;  // runs after them (e.g. re-derive lighting, reset the camera)

    void add(QWidget* control, std::function<void()> reset) { controls.emplace_back(control, std::move(reset)); }
    void resetAll() const
    {
        if (before) before();
        for (const auto& entry : controls) entry.second();
        if (after) after();
    }
    // Hooks the right-click menus up and adds the visible button at the end of the form.
    void install(QWidget* page, QFormLayout* form, const QString& buttonTooltip) const
    {
        auto shared = std::make_shared<TabResets>(*this);
        const QString tabLabel = QObject::tr("Reset All %1 Settings").arg(label);
        const auto resetTab = [shared] { shared->resetAll(); };
        page->installEventFilter(new ResetMenuFilter(page, nullptr, tabLabel, resetTab));
        for (const auto& entry : shared->controls) {
            auto* filter = new ResetMenuFilter(entry.first, entry.second, tabLabel, resetTab);
            entry.first->installEventFilter(filter);
            for (QLineEdit* child : entry.first->findChildren<QLineEdit*>())
                child->installEventFilter(filter);
        }
        auto* button = new QPushButton(QObject::tr("Reset to Defaults"), page);
        button->setToolTip(buttonTooltip + QObject::tr("\nRight-click any setting to reset just that one."));
        QObject::connect(button, &QPushButton::clicked, page, resetTab);
        form->addRow(QString(), button);
    }
};

void reportShaderFailure(const char* label, const QString& log)
{
    qWarning("PBR preview %s shader failed: %s", label, qPrintable(log));
    const QString path=qEnvironmentVariable("PBRM_SHADER_LOG");
    if(path.isEmpty())return;
    QFile file(path);
    if(file.open(QIODevice::WriteOnly|QIODevice::Append|QIODevice::Text)){
        file.write(QByteArray(label)+" shader failed:\n"+log.toUtf8()+"\n");
    }
}

struct AsyncLoadScope {
    QObject* receiver = nullptr;
    std::function<void()> onReady;
};

thread_local AsyncLoadScope* g_asyncLoadScope = nullptr;

struct ScopedAsyncLoad {
    AsyncLoadScope scope;
    AsyncLoadScope* previous = nullptr;
    ScopedAsyncLoad(QObject* receiver, std::function<void()> onReady)
        : scope{receiver, std::move(onReady)}, previous(g_asyncLoadScope)
    {
        g_asyncLoadScope = &scope;
    }
    ~ScopedAsyncLoad() { g_asyncLoadScope = previous; }
};

QImage loadTexture(const Pbr::TextureSlotState& state, const QString& root, int arraySlice = -1)
{
    if (!state.enabled || (state.path.trimmed().isEmpty() && !TextureCache::hasChannelSwaps(state.values))) return {};
    if (g_asyncLoadScope && g_asyncLoadScope->receiver) {
        bool isFull = false;
        QImage img = TextureCache::cachedPackedImage(state, root, arraySlice, &isFull);
        if (!isFull)
            TextureCache::requestPackedImage(state, root, arraySlice, g_asyncLoadScope->receiver, g_asyncLoadScope->onReady);
        return img;
    }
    // Memoized: repeated preview rebuilds during editing hit the cache, and
    // authored channel swaps are composited into the effective packed image.
    return TextureCache::packedImage(state, root, arraySlice);
}

float numberValue(const QJsonObject& values, const QString& key, float fallback)
{
    return static_cast<float>(values.value(key).toDouble(fallback));
}

bool boolValue(const QJsonObject& values, const QString& key, bool fallback)
{
    return values.contains(key) ? values.value(key).toBool(fallback) : fallback;
}

DragNumericEdit* spin(double minimum, double maximum, double step, const QString& suffix, QWidget* parent)
{
    auto* value = new DragNumericEdit(parent);
    value->setRange(minimum, maximum); value->setSingleStep(step); value->setDecimals(step < 0.1 ? 2 : 1);
    value->setSuffix(suffix); value->setKeyboardTracking(false); value->setDragSensitivity(step);
    return value;
}

QVector3D cubeDirection(int face, float u, float v)
{
    switch (face) {
    case 0: return QVector3D(1, -v, -u).normalized();
    case 1: return QVector3D(-1, -v, u).normalized();
    case 2: return QVector3D(u, 1, v).normalized();
    case 3: return QVector3D(u, -1, -v).normalized();
    case 4: return QVector3D(u, -v, 1).normalized();
    default: return QVector3D(-u, -v, -1).normalized();
    }
}

enum SpecialLayer {
    TintMaskLayer,
    SurfaceEffectsLayer,
    DynamicNormalLayer,
    SubsurfaceLayer,
    HairDirectionLayer,
    HairScatterLayer,
    TransmissionLayer,
    ImperfectionsLayer,
    WaterFlowLayer,
    FoamLayer,
    SubsurfaceDetailLayer,
    IrisMasksLayer,
    CorneaLayer,
    ClearcoatLayer,
    DistortionLayer,
    LandscapeMacroLayer,
    SecondaryGradientLayer,
    ClearcoatSecondaryLayer,
    ClearcoatTertiaryLayer,
    AnisotropyLayer,
    BentNormalLayer,
    SurfaceStateLayer,
    SixWayALayer,
    SixWayBLayer,
    StateMasksLayer,
    MotionVectorsLayer,
    DetailNormalLayer,
    SpecularColorLayer,
    RetroreflectionLayer,
    FresnelRimLayer,
    SpecialLayerCount
};

constexpr int ShadowMapSize = 2048;

QVector3D jsonColor(const QJsonObject& values, const QString& key, const QString& fallback)
{
    QColor color(values.value(key).toString(fallback));if(!color.isValid())color=QColor(fallback);
    return QVector3D(color.redF(),color.greenF(),color.blueF());
}

// Tint mask animation, as Fusion Shaders reads it: 0 None, 1 Hue Cycle, 2 Color Cycle; bit i = channel R/G/B/A animates.
int tintAnimationMode(const QJsonObject& values)
{
    const QString mode=values.value(QStringLiteral("tint_animation")).toString(QStringLiteral("None"));
    return mode==QStringLiteral("Hue Cycle")?1:(mode==QStringLiteral("Color Cycle")?2:0);
}

int tintAnimateMask(const QJsonObject& values)
{
    int mask=0;const char* keys[]={"tint_animate_r","tint_animate_g","tint_animate_b","tint_animate_a"};
    for(int i=0;i<4;++i)if(values.value(QLatin1String(keys[i])).toBool(false))mask|=1<<i;
    return mask;
}

QImage resolvedPackedImage(const Pbr::TextureSlotState& state, const QString& root,
    const QVector4D& fallback, const QVector4D& useTexture, bool alphaFromRed = false)
{
    if(!state.enabled)return {};
    QImage source=loadTexture(state,root);
    QVector4D resolvedUse=useTexture;
    if(source.isNull()){source=QImage(1,1,QImage::Format_RGBA8888);source.fill(Qt::white);resolvedUse=QVector4D();}
    else {
        const bool hasPacked = !state.path.trimmed().isEmpty();
        auto chHasSrc = [&](const char* swapKey) -> bool {
            if (hasPacked) return true;
            const QJsonValue v = state.values.value(QLatin1String(swapKey));
            return v.isObject() && !v.toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
        };
        if (!chHasSrc("swapR")) resolvedUse.setX(0.0f);
        if (!chHasSrc("swapG")) resolvedUse.setY(0.0f);
        if (!chHasSrc("swapB")) resolvedUse.setZ(0.0f);
        if (!(alphaFromRed ? chHasSrc("swapR") : chHasSrc("swapA"))) resolvedUse.setW(0.0f);
    }
    if(source.width()>512||source.height()>512){
        const QSize bounded=source.size().scaled(QSize(512,512),Qt::KeepAspectRatio);
        source=source.scaled(bounded,Qt::IgnoreAspectRatio,Qt::FastTransformation);
    }
    source=source.convertToFormat(QImage::Format_ARGB32);
    const auto byte=[](float value){return std::clamp(int(value*255.0f+.5f),0,255);};
    for(int y=0;y<source.height();++y){
        QRgb* pixels=reinterpret_cast<QRgb*>(source.scanLine(y));
        for(int x=0;x<source.width();++x){const QColor sampled=QColor::fromRgba(pixels[x]);
            pixels[x]=qRgba(resolvedUse.x()>0?sampled.red():byte(fallback.x()),
                resolvedUse.y()>0?sampled.green():byte(fallback.y()),
                resolvedUse.z()>0?sampled.blue():byte(fallback.z()),
                resolvedUse.w()>0?(alphaFromRed?sampled.red():sampled.alpha()):byte(fallback.w()));
        }
    }
    return source;
}

} // namespace

TexturePreviewCanvas::TexturePreviewCanvas(QWidget* parent) : QWidget(parent)
{
    setMinimumSize(250, 300);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setCursor(Qt::OpenHandCursor);
}

void TexturePreviewCanvas::showTexture(const QString& name, const QImage& image, const QColor& color,
    const QString& channel, const QString& error)
{
    const bool newTex = (m_name != name) || (m_image.cacheKey() != image.cacheKey());
    m_name = name; m_image = image; m_color = color; m_channel = channel; m_error = error;
    m_isolated = m_image.isNull() ? QImage() : TextureImage::isolateChannel(m_image, m_channel);
    if (newTex) { m_zoom = 1.0; m_pan = QPointF(); }
    update();
}

QRectF TexturePreviewCanvas::fittedBaseRect() const
{
    const QRectF area(22.0, 24.0, qMax(80.0, width() - 44.0), qMax(80.0, height() - 78.0));
    if (m_isolated.isNull()) {
        const double side = std::min(area.width(), area.height());
        return QRectF(area.center().x() - side * 0.5, area.center().y() - side * 0.5, side, side);
    }
    const QSizeF sz = QSizeF(m_isolated.size()).scaled(area.size(), Qt::KeepAspectRatio);
    return QRectF(area.center().x() - sz.width() * 0.5, area.center().y() - sz.height() * 0.5, sz.width(), sz.height());
}

void TexturePreviewCanvas::wheelEvent(QWheelEvent* event)
{
    const double steps = event->angleDelta().y() / 120.0;
    if (std::abs(steps) < 1e-4) return;
    const double oldZoom = m_zoom;
    const double newZoom = std::clamp(oldZoom * std::pow(1.18, steps), 0.25, 32.0);
    if (std::abs(newZoom - oldZoom) < 1e-6) return;
    const QPointF baseCenter = fittedBaseRect().center();
    const QPointF cursorPos = event->position();
    // Zoom toward cursor
    const QPointF rel = cursorPos - (baseCenter + m_pan);
    m_pan += rel * (1.0 - newZoom / oldZoom);
    m_zoom = newZoom;
    update();
    event->accept();
}

void TexturePreviewCanvas::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton) {
        m_panning = true;
        m_lastMouse = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TexturePreviewCanvas::mouseMoveEvent(QMouseEvent* event)
{
    if (m_panning) {
        const QPointF pos = event->position();
        m_pan += (pos - m_lastMouse);
        m_lastMouse = pos;
        update();
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void TexturePreviewCanvas::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_panning && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        m_panning = false;
        setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void TexturePreviewCanvas::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        m_zoom = 1.0;
        m_pan = QPointF();
        update();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void TexturePreviewCanvas::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(0x2d, 0x2f, 0x33));
    const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath clipPath;
    clipPath.addRoundedRect(frameRect, 4.0, 4.0);
    painter.setClipPath(clipPath);

    const QRectF base = fittedBaseRect();
    const QPointF center = base.center() + m_pan;
    const QSizeF scaledSize(base.width() * m_zoom, base.height() * m_zoom);
    const QRectF target(center.x() - scaledSize.width() * 0.5, center.y() - scaledSize.height() * 0.5,
                        scaledSize.width(), scaledSize.height());

    // UV-aligned power-of-two subdividing checkerboard (exact match to 2D viewport)
    const double uvW = std::max(target.width(), 1.0);
    const double uvH = std::max(target.height(), 1.0);
    const double uvPerPx = std::max(1.0 / uvW, 1.0 / uvH);
    const double stepUv = std::exp2(std::floor(std::log2(std::max(uvPerPx * 16.0, 1e-6))));
    const double tileW = stepUv * uvW;
    const double tileH = stepUv * uvH;
    const int minCol = int(std::floor(-target.left() / tileW)) - 1;
    const int maxCol = int(std::ceil((width() - target.left()) / tileW)) + 1;
    const int minRow = int(std::floor(-target.top() / tileH)) - 1;
    const int maxRow = int(std::ceil((height() - target.top()) / tileH)) + 1;
    painter.setRenderHint(QPainter::Antialiasing, false);
    for (int row = minRow; row <= maxRow; ++row) {
        const double y0 = target.top() + row * tileH;
        const double y1 = target.top() + (row + 1) * tileH;
        for (int col = minCol; col <= maxCol; ++col) {
            const double x0 = target.left() + col * tileW;
            const double x1 = target.left() + (col + 1) * tileW;
            painter.fillRect(QRectF(x0, y0, x1 - x0, y1 - y0),
                             ((row + col) & 1) ? QColor(38, 40, 44) : QColor(31, 33, 36));
        }
    }

    if (!m_isolated.isNull()) {
        painter.setRenderHint(QPainter::SmoothPixmapTransform, m_zoom < 4.0);
        painter.drawImage(target, m_isolated);
        painter.setPen(QColor(68, 72, 80));
        painter.drawRect(target);
        painter.setPen(QColor(215, 220, 228));
        painter.drawText(QRect(8, height() - 36, width() - 16, 26), Qt::AlignCenter,
            m_name + QStringLiteral(" - ") + m_channel + QStringLiteral(" - %1×%2 (%3%)")
                .arg(m_image.width()).arg(m_image.height()).arg(int(std::lround(m_zoom * 100.0))));
    } else {
        painter.fillRect(target, QColor(0x28, 0x2a, 0x2e));
        painter.setPen(QColor(68, 72, 80));
        painter.drawRect(target);
        painter.setPen(m_error.isEmpty() ? QColor(215, 220, 228) : QColor(0xe8, 0x5c, 0x5c));
        painter.drawText(target.adjusted(14.0, 14.0, -14.0, -14.0),
                         Qt::AlignCenter | Qt::TextWordWrap,
                         m_error.isEmpty() ? m_channel : m_error);
    }
    painter.setClipping(false);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0x44, 0x48, 0x50), 1.0));
    painter.drawRoundedRect(frameRect, 4.0, 4.0);
}

PbrPreviewGL::PbrPreviewGL(QWidget* parent) : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setMinimumSize(250, 300);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAcceptDrops(true);
    m_freeTimer = new QTimer(this);
    m_freeTimer->setInterval(16);
    connect(m_freeTimer, &QTimer::timeout, this, [this] { freeCameraTick(); });
    m_previewClock.start();
    m_turntableTimer = new QTimer(this);
    m_turntableTimer->setInterval(16);
    connect(m_turntableTimer, &QTimer::timeout, this, [this] {
        const qint64 now = m_previewClock.elapsed();
        m_yaw += m_turntableSpeed * float(now - m_turntableLastMs) / 1000.0f;
        while (m_yaw > 360.0f) m_yaw -= 360.0f;
        while (m_yaw < -360.0f) m_yaw += 360.0f;
        m_turntableLastMs = now;
        emit cameraChanged();
        update();
    });
    m_animationTimer = new QTimer(this);
    m_animationTimer->setInterval(16);
    connect(m_animationTimer, &QTimer::timeout, this, [this] {
        const qint64 now = m_previewClock.elapsed();
        const double dt = m_timePaused ? 0.0 : double(now - m_lastTickMs) / 1000.0 * double(m_timeScale);
        m_previewTime += dt;
        if (m_liquidEnabled && dt > 0.0) {
            // Damped spring: the liquid surface tilt oscillates back to level.
            const float omega = 6.2831853f * m_wobbleFrequency;
            const float step = float(std::min(dt, 0.05));
            m_wobbleVelocity += (-(omega * omega) * m_wobble - 2.0f * m_wobbleDamping * omega * m_wobbleVelocity) * step;
            m_wobble += m_wobbleVelocity * step;
        }
        if (m_windSimEnabled && dt > 0.0) {
            applyWindAnimation(m_previewTime);
        }
        m_lastTickMs = now;
        update();
    });
    setShape(Shape::Plane);
}

PbrPreviewGL::~PbrPreviewGL()
{
    m_vkRenderer.reset();
}

bool PbrPreviewGL::rendererReady() const
{
    return m_vkRenderer && m_vkRenderer->isReady();
}

void PbrPreviewGL::scheduleAsyncMaterialRefresh()
{
    if (m_asyncReloadScheduled) return;
    m_asyncReloadScheduled = true;
    QTimer::singleShot(0, this, [this] {
        m_asyncReloadScheduled = false;
        setMaterial(m_document, m_textureRoot);
    });
}

static const QImage& missingTextureCheckerboard()
{
    static const QImage img = [] {
        QImage out(256, 256, QImage::Format_RGBA8888);
        constexpr int cell = 32;
        for (int y = 0; y < 256; ++y) {
            uchar* row = out.scanLine(y);
            const int cy = y / cell;
            for (int x = 0; x < 256; ++x) {
                const bool magenta = ((x / cell + cy) & 1) == 0;
                row[x * 4 + 0] = magenta ? 255 : 0;
                row[x * 4 + 1] = 0;
                row[x * 4 + 2] = magenta ? 255 : 0;
                row[x * 4 + 3] = 255;
            }
        }
        return out;
    }();
    return img;
}

void PbrPreviewGL::setMaterial(const Pbr::MaterialDocument& document, const QString& textureRoot)
{
    m_document=document;m_textureRoot=textureRoot;
    ScopedAsyncLoad asyncScope(m_syncTextureLoading ? nullptr : this, [this] { scheduleAsyncMaterialRefresh(); });
    // m_uvSet: 0/1/2 preview a single layer, 3 previews the combined stack.
    const int solo=m_uvSet<=2?m_uvSet:0;
    const bool secondary=solo==1;
    const QString set=solo==1?QStringLiteral("UV1"):(solo==2?QStringLiteral("UV2"):QStringLiteral("UV0"));
    const QString prefix=solo==1?QStringLiteral("secondary"):(solo==2?QStringLiteral("tertiary"):QStringLiteral("primary"));
    auto base = document.textureSlot(set, prefix+QStringLiteral("BaseColor"));
    auto normal = document.textureSlot(set, prefix+QStringLiteral("Normal"));
    auto rmaos = document.textureSlot(set, prefix+QStringLiteral("Rmaos"));
    auto emissive = document.textureSlot(set, prefix+QStringLiteral("Emissive"));
    auto gradient = document.textureSlot(set, prefix+QStringLiteral("ParticleGradient"));
    if(document.shaderMode()==Pbr::ShaderMode::LandscapeSurface){
        base=document.textureSlot(QStringLiteral("Landscape"),QStringLiteral("baseColorArray"));
        normal=document.textureSlot(QStringLiteral("Landscape"),QStringLiteral("normalHeightArray"));
        rmaos=document.textureSlot(QStringLiteral("Landscape"),QStringLiteral("rmaosArray"));
        emissive={};gradient={};
    }
    if (base.path.isNull()) base.enabled = true;
    if (normal.path.isNull()) normal.enabled = true;
    if (rmaos.path.isNull()) rmaos.enabled = true;
    const int landscapeSlice=document.shaderMode()==Pbr::ShaderMode::LandscapeSurface?m_landscapeLayer:-1;
    // A live material comes from the node graph as images, not paths — the
    // converter previews a result that has not been written to disk yet, so
    // the document's (empty) slots must not overwrite it.
    if (!m_liveMaterial) {
        m_baseImage = loadTexture(base, textureRoot, landscapeSlice); m_normalImage = loadTexture(normal, textureRoot, landscapeSlice);
        m_rmaosImage = loadTexture(rmaos, textureRoot, landscapeSlice); m_emissiveImage = loadTexture(emissive, textureRoot);
    }
    m_gradientImage = loadTexture(gradient, textureRoot);
    // Effect materials always composite their layer stack (the particle is the
    // combined result), so overlays stay active in every view mode there.
    m_particleActive = document.shaderMode() == Pbr::ShaderMode::UnlitEffect
        || document.shaderMode() == Pbr::ShaderMode::SimpleLitEffect
        || document.shaderMode() == Pbr::ShaderMode::PhysicallyLitEffect;
    m_secondaryLayerActive = (m_uvSet == 3 || m_particleActive) && document.secondaryUvEnabled();
    m_tertiaryLayerActive = (m_uvSet == 3 || m_particleActive) && document.tertiaryUvEnabled();
    const bool combined = m_secondaryLayerActive;
    const auto secondaryBase = document.textureSlot(QStringLiteral("UV1"), QStringLiteral("secondaryBaseColor"));
    const auto secondaryNormal = document.textureSlot(QStringLiteral("UV1"), QStringLiteral("secondaryNormal"));
    const auto secondaryRmaos = document.textureSlot(QStringLiteral("UV1"), QStringLiteral("secondaryRmaos"));
    const auto secondaryEmissive = document.textureSlot(QStringLiteral("UV1"), QStringLiteral("secondaryEmissive"));
    const auto layerCoverage = document.textureSlot(QStringLiteral("UV1"), QStringLiteral("secondaryLayerCoverage"));
    m_secondaryBaseImage = combined ? loadTexture(secondaryBase, textureRoot) : QImage();
    m_secondaryNormalImage = combined ? loadTexture(secondaryNormal, textureRoot) : QImage();
    m_secondaryRmaosImage = combined ? loadTexture(secondaryRmaos, textureRoot) : QImage();
    m_secondaryEmissiveImage = combined ? loadTexture(secondaryEmissive, textureRoot) : QImage();
    m_layerCoverageImage = combined ? loadTexture(layerCoverage, textureRoot) : QImage();
    const auto tertiaryBase = document.textureSlot(QStringLiteral("UV2"), QStringLiteral("tertiaryBaseColor"));
    const auto tertiaryNormal = document.textureSlot(QStringLiteral("UV2"), QStringLiteral("tertiaryNormal"));
    const auto tertiaryRmaos = document.textureSlot(QStringLiteral("UV2"), QStringLiteral("tertiaryRmaos"));
    const auto tertiaryEmissive = document.textureSlot(QStringLiteral("UV2"), QStringLiteral("tertiaryEmissive"));
    const auto tertiaryCoverage = document.textureSlot(QStringLiteral("UV2"), QStringLiteral("tertiaryLayerCoverage"));
    m_tertiaryBaseImage = m_tertiaryLayerActive ? loadTexture(tertiaryBase, textureRoot) : QImage();
    m_tertiaryNormalImage = m_tertiaryLayerActive ? loadTexture(tertiaryNormal, textureRoot) : QImage();
    m_tertiaryRmaosImage = m_tertiaryLayerActive ? loadTexture(tertiaryRmaos, textureRoot) : QImage();
    m_tertiaryEmissiveImage = m_tertiaryLayerActive ? loadTexture(tertiaryEmissive, textureRoot) : QImage();
    m_tertiaryCoverageImage = m_tertiaryLayerActive ? loadTexture(tertiaryCoverage, textureRoot) : QImage();

    const QString heightSource = document.setting(QStringLiteral("Geometry/Source"), QStringLiteral("source"), QStringLiteral("None")).toString();
    const bool heightLandscape = heightSource.startsWith(QStringLiteral("Landscape"));
    const bool heightSecondary = heightSource.startsWith(QStringLiteral("Secondary"));
    const bool heightInputOn = normal.enabled && (!normal.values.contains(QStringLiteral("geometry_height_enabled"))
        || normal.values.value(QStringLiteral("geometry_height_enabled")).toBool(true));
    const bool heightCardActive = heightInputOn && !heightLandscape && !heightSecondary
        && (boolValue(normal.values, QStringLiteral("geometry_height_in_blue"), false)
            || !normal.values.value(QStringLiteral("swapB")).toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty());
    m_heightBlueChannel = heightSource.endsWith(QStringLiteral("Normal Blue")) || (heightSource == QLatin1String("None") && heightCardActive);
    m_heightUvSet = heightSecondary ? 1 : 0;
    const QString heightSet = heightLandscape ? QStringLiteral("Landscape") : (heightSecondary ? QStringLiteral("UV1") : QStringLiteral("UV0"));
    const QString heightPrefix = heightSecondary ? QStringLiteral("secondary") : QStringLiteral("primary");
    auto heightState = document.textureSlot(heightSet,heightLandscape
        ? (m_heightBlueChannel?QStringLiteral("normalHeightArray"):QStringLiteral("heightArray"))
        : heightPrefix+(m_heightBlueChannel?QStringLiteral("Normal"):QStringLiteral("SeparateHeight")));
    const bool heightSourceEnabled = (heightSource != QStringLiteral("None") || heightCardActive)
        && (!m_heightBlueChannel || boolValue(heightState.values, QStringLiteral("geometry_height_in_blue"), false) || heightCardActive);
    m_heightImage = heightSourceEnabled ? loadTexture(heightState, textureRoot, heightLandscape?m_landscapeLayer:-1) : QImage();
    m_overrideHeight = !heightInputOn || boolValue(heightState.values, QStringLiteral("geometry_height_override"), m_heightImage.isNull());
    m_heightFallback = numberValue(heightState.values, QStringLiteral("geometry_height"), .5f);
    m_hasHeight = heightInputOn && heightSourceEnabled && (m_overrideHeight || !m_heightImage.isNull());
    const bool sourceInvert = boolValue(heightState.values, QStringLiteral("geometry_height_invert"), false);
    m_heightInvert = document.setting(QStringLiteral("Geometry/Source"), QStringLiteral("invert"), false).toBool() != sourceInvert;
    m_heightCenter = static_cast<float>(document.setting(QStringLiteral("Geometry/Source"), QStringLiteral("center"), .5).toDouble());
    m_heightBias = static_cast<float>(document.setting(QStringLiteral("Geometry/Source"), QStringLiteral("bias"), 0.0).toDouble());

    const QJsonObject parallax = document.settingGroup(QStringLiteral("Geometry/Parallax"));
    m_parallaxEnabled = boolValue(parallax, QStringLiteral("enabled"), false);
    const QString parallaxMode = parallax.value(QStringLiteral("mode")).toString(QStringLiteral("Offset"));
    m_parallaxMode = parallaxMode == QStringLiteral("Self-Shadowed POM") ? 3
        : parallaxMode == QStringLiteral("Parallax Occlusion Mapping") ? 2 : 1;
    const QString quality = parallax.value(QStringLiteral("quality")).toString(QStringLiteral("High"));
    if (quality == QStringLiteral("Low")) { m_parallaxMinSteps=6; m_parallaxMaxSteps=12; m_parallaxRefinementSteps=1; m_parallaxShadowSteps=6; }
    else if (quality == QStringLiteral("Medium")) { m_parallaxMinSteps=8; m_parallaxMaxSteps=24; m_parallaxRefinementSteps=2; m_parallaxShadowSteps=12; }
    else if (quality == QStringLiteral("Ultra")) { m_parallaxMinSteps=16; m_parallaxMaxSteps=64; m_parallaxRefinementSteps=4; m_parallaxShadowSteps=32; }
    else { m_parallaxMinSteps=12; m_parallaxMaxSteps=40; m_parallaxRefinementSteps=3; m_parallaxShadowSteps=20; }
    if (boolValue(parallax, QStringLiteral("customQuality"), false)) {
        m_parallaxMinSteps = std::clamp(int(numberValue(parallax, QStringLiteral("minSteps"), 12)), 1, 64);
        m_parallaxMaxSteps = std::clamp(int(numberValue(parallax, QStringLiteral("maxSteps"), 40)), m_parallaxMinSteps, 128);
        m_parallaxRefinementSteps = std::clamp(int(numberValue(parallax, QStringLiteral("refinementSteps"), 3)), 0, 8);
        m_parallaxShadowSteps = std::clamp(int(numberValue(parallax, QStringLiteral("shadowSteps"), 20)), 1, 64);
    }
    m_parallaxDepth = numberValue(parallax, QStringLiteral("depth"), .05f);
    m_parallaxGrazingFade = numberValue(parallax, QStringLiteral("grazingFade"), .08f);
    m_parallaxShadowStrength = numberValue(parallax, QStringLiteral("shadowStrength"), 1.0f);
    m_parallaxShadowBias = numberValue(parallax, QStringLiteral("shadowBias"), .015f);
    m_parallaxShadowSoftness = numberValue(parallax, QStringLiteral("shadowSoftness"), .08f);
    m_parallaxClip = boolValue(parallax, QStringLiteral("silhouetteClipping"), false);
    m_parallaxDepthOutput = boolValue(parallax, QStringLiteral("depthOutput"), false);
    m_parallaxFadeStart = numberValue(parallax, QStringLiteral("fadeStart"), 512.0f);
    m_parallaxFadeEnd = numberValue(parallax, QStringLiteral("fadeEnd"), 2048.0f);
    const auto readUv = [&document](const QString& section, QVector4D& transform, float& rotation, int& address) {
        transform = QVector4D(
            float(document.setting(section, QStringLiteral("scaleU"), 1.0).toDouble()),
            float(document.setting(section, QStringLiteral("scaleV"), 1.0).toDouble()),
            float(document.setting(section, QStringLiteral("offsetU"), 0.0).toDouble()),
            float(document.setting(section, QStringLiteral("offsetV"), 0.0).toDouble()));
        rotation = float(document.setting(section, QStringLiteral("rotation"), 0.0).toDouble());
        auto parseAddr = [](const QString& m) -> int {
            if (m == QLatin1String("Mirror")) return 1;
            if (m == QLatin1String("Clamp")) return 2;
            if (m == QLatin1String("Border")) return 3;
            if (m == QLatin1String("Mirror Once") || m == QLatin1String("MirrorOnce")) return 4;
            return 0; // Wrap
        };
        const QString legacyMode = document.setting(section, QStringLiteral("address"), QStringLiteral("Wrap / Wrap")).toString();
        const QString defaultBoth = legacyMode.startsWith(QLatin1String("Clamp")) ? QStringLiteral("Clamp")
            : (legacyMode.startsWith(QLatin1String("Mirror")) ? QStringLiteral("Mirror") : QStringLiteral("Wrap"));
        const int uCode = parseAddr(document.setting(section, QStringLiteral("addressU"), defaultBoth).toString());
        const int vCode = parseAddr(document.setting(section, QStringLiteral("addressV"), defaultBoth).toString());
        address = (uCode & 7) | ((vCode & 7) << 3);
    };
    readUv(QStringLiteral("UV0"), m_uvTransform0, m_uvRotation0, m_uvAddress0);
    readUv(QStringLiteral("UV1"), m_uvTransform1, m_uvRotation1, m_uvAddress1);
    readUv(QStringLiteral("UV2"), m_uvTransform2, m_uvRotation2, m_uvAddress2);
    const auto readProjection = [&document](const QString& section, int index, int* modes, int* axes, float* sharpness) {
        const QString source = document.setting(section, QStringLiteral("source"), QString()).toString();
        modes[index] = source == QStringLiteral("World Planar") ? 1 : (source == QStringLiteral("Object Planar") ? 2 : 0);
        const QString axis = document.setting(section, QStringLiteral("projectionAxis"), QStringLiteral("Triplanar")).toString();
        axes[index] = axis == QStringLiteral("X axis") ? 1 : (axis == QStringLiteral("Y axis") ? 2 : (axis == QStringLiteral("Z axis") ? 3 : 0));
        sharpness[index] = float(document.setting(section, QStringLiteral("triplanarBlend"), 4.0).toDouble());
    };
    readProjection(QStringLiteral("UV0"), 0, m_uvSourceMode, m_uvProjAxis, m_triplanarSharp);
    readProjection(QStringLiteral("UV1"), 1, m_uvSourceMode, m_uvProjAxis, m_triplanarSharp);
    readProjection(QStringLiteral("UV2"), 2, m_uvSourceMode, m_uvProjAxis, m_triplanarSharp);
    bool oscillating = false;
    for (int i = 0; i < 3; ++i) {
        const QJsonObject osc = document.settingGroup(QStringLiteral("UV%1/Oscillation").arg(i));
        const QString wave = osc.value(QStringLiteral("waveform")).toString(QStringLiteral("Sine"));
        m_oscWave[i] = wave == QStringLiteral("Triangle") ? 1 : (wave == QStringLiteral("Pulse") ? 2 : (wave == QStringLiteral("Breathing") ? 3 : 0));
        m_oscFreq[i] = float(osc.value(QStringLiteral("frequency")).toDouble(0));
        m_oscPhase[i] = float(osc.value(QStringLiteral("phase")).toDouble(0));
        m_oscDuty[i] = float(osc.value(QStringLiteral("duty")).toDouble(.5));
        m_oscScaleAmp[i] = float(osc.value(QStringLiteral("scaleAmplitude")).toDouble(0));
        m_oscOffsetAmp[i] = QVector2D(float(osc.value(QStringLiteral("offsetAmplitudeU")).toDouble(0)),
            float(osc.value(QStringLiteral("offsetAmplitudeV")).toDouble(0)));
        m_oscRotAmp[i] = float(osc.value(QStringLiteral("rotationAmplitude")).toDouble(0));
        m_oscEmissiveAmp[i] = float(osc.value(QStringLiteral("emissiveAmplitude")).toDouble(0));
        m_oscCoverageAmp[i] = float(osc.value(QStringLiteral("coverageAmplitude")).toDouble(0));
        m_oscNormalAmp[i] = float(osc.value(QStringLiteral("normalAmplitude")).toDouble(0));
        oscillating = oscillating || (m_oscFreq[i] != 0.0f
            && (m_oscScaleAmp[i] != 0.0f || !m_oscOffsetAmp[i].isNull() || m_oscRotAmp[i] != 0.0f
                || m_oscEmissiveAmp[i] != 0.0f || m_oscCoverageAmp[i] != 0.0f || m_oscNormalAmp[i] != 0.0f));
    }
    const auto readAnimation = [&document](const QString& section) {
        return QVector4D(
            float(document.setting(section, QStringLiteral("scrollU"), 0.0).toDouble()),
            float(document.setting(section, QStringLiteral("scrollV"), 0.0).toDouble()),
            float(document.setting(section, QStringLiteral("rotationSpeed"), 0.0).toDouble()),
            float(document.setting(section, QStringLiteral("phase"), 0.0).toDouble()));
    };
    m_uvAnimation0 = readAnimation(QStringLiteral("UV0/Animation"));
    m_uvAnimation1 = readAnimation(QStringLiteral("UV1/Animation"));
    m_uvAnimation2 = readAnimation(QStringLiteral("UV2/Animation"));
    const auto animatedDynamic = document.textureSlot(set, prefix+QStringLiteral("DynamicNormal"));
    const QString dynamicSection = secondary ? QStringLiteral("DynamicNormals/Secondary") : QStringLiteral("DynamicNormals/Primary");
    const bool dynamicDriven = animatedDynamic.enabled
        && document.setting(dynamicSection, QStringLiteral("source"), QStringLiteral("Facial Expression")).toString() != QStringLiteral("Constant");
    const bool gradientAnimated=gradient.enabled&&gradient.values.value(QStringLiteral("particle_gradient_driver")).toString(QStringLiteral("Particle Age"))!=QStringLiteral("Constant");
    const auto tintSlot=document.textureSlot(set, prefix+QStringLiteral("TintMask"));
    const bool tintAnimated=tintSlot.enabled&&tintAnimationMode(tintSlot.values)!=0&&tintAnimateMask(tintSlot.values)!=0;
    // Foliage wind weights (UV0 primaryFoliageAnim: R=sway, G=branch, B=flutter, A=phase)
    {
        const auto foliageSlot = document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryFoliageAnim"));
        const QJsonObject& fv = foliageSlot.values;
        const bool hasBase = !foliageSlot.path.trimmed().isEmpty();
        auto hasSwap = [&](const char* key) {
            return hasBase || !fv.value(QLatin1String(key)).toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
        };
        m_foliageHasSwayTex = foliageSlot.enabled && hasSwap("swapR");
        m_foliageHasBranchTex = foliageSlot.enabled && hasSwap("swapG");
        m_foliageHasFlutterTex = foliageSlot.enabled && hasSwap("swapB");
        m_foliageHasPhaseTex = foliageSlot.enabled && hasSwap("swapA");
        m_foliageSwayActive = foliageSlot.enabled && fv.value(QStringLiteral("foliage_sway_enabled")).toBool(m_foliageHasSwayTex);
        m_foliageBranchActive = foliageSlot.enabled && fv.value(QStringLiteral("foliage_branch_enabled")).toBool(m_foliageHasBranchTex);
        m_foliageFlutterActive = foliageSlot.enabled && fv.value(QStringLiteral("foliage_flutter_enabled")).toBool(m_foliageHasFlutterTex);
        m_foliagePhaseActive = foliageSlot.enabled && fv.value(QStringLiteral("foliage_phase_enabled")).toBool(m_foliageHasPhaseTex);
        m_foliageSwayConst = numberValue(fv, QStringLiteral("foliage_sway"), 0.0f);
        m_foliageBranchConst = numberValue(fv, QStringLiteral("foliage_branch"), 0.0f);
        m_foliageFlutterConst = numberValue(fv, QStringLiteral("foliage_flutter"), 0.0f);
        m_foliagePhaseConst = numberValue(fv, QStringLiteral("foliage_phase"), 0.0f);
        if (m_foliageHasSwayTex || m_foliageHasBranchTex || m_foliageHasFlutterTex || m_foliageHasPhaseTex) {
            QImage raw = loadTexture(foliageSlot, textureRoot);
            if (!raw.isNull()) {
                if (raw.width() > 256 || raw.height() > 256)
                    raw = raw.scaled(256, 256, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                m_foliageWeightsImg = (raw.format() == QImage::Format_RGBA8888) ? raw : raw.convertToFormat(QImage::Format_RGBA8888);
            } else {
                m_foliageWeightsImg = QImage();
            }
        } else {
            m_foliageWeightsImg = QImage();
        }
        const QJsonObject vegMotion = document.settingGroup(QStringLiteral("Vegetation/Motion"));
        const QJsonObject vegProfile = document.settingGroup(QStringLiteral("Vegetation/Profile"));
        m_vegSwayAmount = float(vegMotion.value(QStringLiteral("swayAmount")).toDouble(0.0));
        m_vegSwaySpeed = float(vegMotion.value(QStringLiteral("swaySpeed")).toDouble(1.0));
        m_vegBranchAmount = float(vegMotion.value(QStringLiteral("branchAmount")).toDouble(0.0));
        m_vegFlutterAmount = float(vegMotion.value(QStringLiteral("flutterAmount")).toDouble(0.0));
        m_vegFlutterSpeed = float(vegMotion.value(QStringLiteral("flutterSpeed")).toDouble(2.0));
        m_vegGustStrength = float(vegMotion.value(QStringLiteral("gustStrength")).toDouble(0.35));
        m_vegTurbulence = float(vegMotion.value(QStringLiteral("turbulence")).toDouble(0.25));
        m_vegDirectionDeg = float(vegProfile.value(QStringLiteral("direction")).toDouble(0.0));
        m_vegStrength = float(vegProfile.value(QStringLiteral("strength")).toDouble(1.0));
        m_vegTimeScale = float(vegProfile.value(QStringLiteral("timeScale")).toDouble(1.0));
        m_vegGustFreq = float(vegProfile.value(QStringLiteral("gustFrequency")).toDouble(0.35));
        m_vegGustPhase = float(vegProfile.value(QStringLiteral("gustPhase")).toDouble(0.0));
    }
    const bool animated = !m_uvAnimation0.isNull() || !m_uvAnimation1.isNull() || !m_uvAnimation2.isNull() || dynamicDriven || gradientAnimated || tintAnimated
        || m_particleActive || m_liquidEnabled || oscillating || m_windSimEnabled
        || document.shaderMode()==Pbr::ShaderMode::WaterSurface;
    if (animated) { m_lastTickMs = m_previewClock.elapsed(); m_animationTimer->start(); } else m_animationTimer->stop();
    m_mirrorPrimaryUv = document.setting(QStringLiteral("UV1"), QStringLiteral("mirrorPrimary"), false).toBool();
    m_tertiaryUsesUv0 = document.setting(QStringLiteral("UV2"), QStringLiteral("mirrorPrimary"), false).toBool()
        || document.setting(QStringLiteral("UV2"), QStringLiteral("source"), QStringLiteral("Mesh UV1")).toString() == QStringLiteral("Mesh UV0");
    const QString composition = document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString();
    m_compositionMode = composition == QStringLiteral("Alpha Test") ? 1
        : composition == QStringLiteral("Alpha Blend") ? 2
        : composition == QStringLiteral("Premultiplied") ? 3
        : composition == QStringLiteral("Additive") ? 4
        : composition == QStringLiteral("Multiply") ? 5
        : composition == QStringLiteral("Physical Transmission") ? 6
        : composition == QStringLiteral("Dedicated Water Pass") ? 7 : 0;
    m_globalOpacity = float(document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("alpha"), 1.0).toDouble());
    const QString alphaSource = document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("alphaSource"), QStringLiteral("Base Color A")).toString();
    m_alphaSource = alphaSource == QStringLiteral("Particle Gradient A") ? 1
        : alphaSource.contains(QStringLiteral("×")) ? 2 : (alphaSource == QStringLiteral("Constant") ? 3 : 0);
    m_alphaThreshold = float(document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold"), .5).toDouble());
    m_depthWrite=document.setting(QStringLiteral("Transparency/Depth"),QStringLiteral("depthWrite"),m_compositionMode<=1).toBool();
    m_depthTest=document.setting(QStringLiteral("Transparency/Depth"),QStringLiteral("depthTest"),true).toBool();
    m_materialTwoSided=document.setting(QStringLiteral("Shading/Core"),QStringLiteral("twoSided"),document.thinWalled()||document.shaderMode()==Pbr::ShaderMode::HairSurface).toBool();
    const QString normalSpace = document.setting(QStringLiteral("Shading/Core"), QStringLiteral("normalSpace"), QStringLiteral("Tangent")).toString();
    m_normalSpace = normalSpace == QStringLiteral("Model") ? 1 : (normalSpace == QStringLiteral("World") ? 2 : 0);
    m_globalNormalStrength = float(document.setting(QStringLiteral("Shading/Core"), QStringLiteral("normalStrength"), 1.0).toDouble());
    m_materialIblIntensity = float(document.setting(QStringLiteral("Environment"), QStringLiteral("intensity"), 1.0).toDouble());
    m_materialDiffuseScale = float(document.setting(QStringLiteral("Environment"), QStringLiteral("diffuse"), 1.0).toDouble());
    m_materialSpecularScale = float(document.setting(QStringLiteral("Environment"), QStringLiteral("specular"), 1.0).toDouble());
    m_materialEnvironmentYaw = float(document.setting(QStringLiteral("Environment"), QStringLiteral("rotation"), 0.0).toDouble());
    auto inputOn = [](const Pbr::TextureSlotState& st, const QString& param) -> bool {
        if (!st.enabled) return false;
        const QString ek = param + QStringLiteral("_enabled");
        return st.values.contains(ek) ? st.values.value(ek).toBool(true) : true;
    };
    const bool baseColorOn = inputOn(base, QStringLiteral("base_color"));
    const bool opacityOn = inputOn(base, QStringLiteral("geometry_opacity"));
    const bool normalOn = inputOn(normal, QStringLiteral("geometry_normal"));
    const bool roughOn = inputOn(rmaos, QStringLiteral("specular_roughness"));
    const bool metalOn = inputOn(rmaos, QStringLiteral("base_metalness"));
    const bool aoOn = inputOn(rmaos, QStringLiteral("ambient_occlusion"));
    const bool specWeightOn = inputOn(rmaos, QStringLiteral("specular_weight"));
    const bool emissiveOn = inputOn(emissive, QStringLiteral("emission_color"));

    auto hasSwapPath = [](const Pbr::TextureSlotState& st, const char* swapKey) -> bool {
        const QJsonValue v = st.values.value(QLatin1String(swapKey));
        return v.isObject() && !v.toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
    };
    const bool baseHasPacked = !base.path.trimmed().isEmpty();
    const bool rmaosHasPacked = !rmaos.path.trimmed().isEmpty();
    const bool emHasPacked = !emissive.path.trimmed().isEmpty();
    if (baseColorOn && baseHasPacked && m_baseImage.isNull()
        && !boolValue(base.values, QStringLiteral("base_color_override"), false)) {
        m_baseImage = missingTextureCheckerboard();
    }

    m_hasBase = (baseColorOn || opacityOn) && !m_baseImage.isNull();
    m_hasNormal = normalOn && !m_normalImage.isNull() && !normal.path.trimmed().isEmpty();
    m_hasRmaos = rmaos.enabled && !m_rmaosImage.isNull();
    m_hasEmissive = emissiveOn && !m_emissiveImage.isNull();
    const bool hasBaseColorTex = baseColorOn && !m_baseImage.isNull() && baseHasPacked;
    const bool hasOpacityTex = opacityOn && !m_baseImage.isNull() && (baseHasPacked || hasSwapPath(base, "swapA"));
    const QColor baseColor(baseColorOn ? base.values.value(QStringLiteral("base_color")).toString(QStringLiteral("#FFFFFF")) : QStringLiteral("#FFFFFF"));
    m_baseColor = baseColor.isValid() ? baseColor : Qt::white;
    m_opacity = opacityOn ? numberValue(base.values, QStringLiteral("geometry_opacity"), 1.0f) : 1.0f;
    m_overrideBaseColor = !hasBaseColorTex || boolValue(base.values, QStringLiteral("base_color_override"), !hasBaseColorTex);
    m_overrideOpacity = !hasOpacityTex || boolValue(base.values, QStringLiteral("geometry_opacity_override"), !hasOpacityTex);
    auto blendTint = [](const QColor& raw, float amount) -> QColor {
        const QColor c = raw.isValid() ? raw : QColor(Qt::white);
        const float t = std::clamp(amount, 0.0f, 1.0f);
        return QColor::fromRgbF(
            1.0f + (float(c.redF()) - 1.0f) * t,
            1.0f + (float(c.greenF()) - 1.0f) * t,
            1.0f + (float(c.blueF()) - 1.0f) * t);
    };
    const QColor tint(baseColorOn ? base.values.value(QStringLiteral("base_color_tint")).toString(QStringLiteral("#FFFFFF")) : QStringLiteral("#FFFFFF"));
    m_tint = baseColorOn ? blendTint(tint, numberValue(base.values, QStringLiteral("base_color_tint_amount"), 1.0f)) : Qt::white;
    const auto baseExtrasSlot = document.textureSlot(set, prefix + QStringLiteral("BaseExtras"));
    const bool baseWeightOn = inputOn(baseExtrasSlot, QStringLiteral("base_weight"));
    m_colorScale = (baseWeightOn && baseExtrasSlot.values.contains(QStringLiteral("base_weight")))
        ? numberValue(baseExtrasSlot.values, QStringLiteral("base_weight"), 1.0f)
        : (baseColorOn ? numberValue(base.values, QStringLiteral("base_weight"), 1.0f) : 1.0f);
    const QColor normalColor(normalOn ? normal.values.value(QStringLiteral("geometry_normal")).toString(QStringLiteral("#8080FF")) : QStringLiteral("#8080FF"));
    m_normalColor = normalColor.isValid() ? normalColor : QColor(QStringLiteral("#8080FF"));
    m_overrideNormal = !normalOn || boolValue(normal.values, QStringLiteral("geometry_normal_override"), !m_hasNormal);
    m_normalStrength = normalOn
        ? (normal.values.contains(QStringLiteral("normal_strength"))
            ? numberValue(normal.values, QStringLiteral("normal_strength"), 1.0f)
            : numberValue(normal.values, QStringLiteral("geometry_normal_strength"), 1.0f))
        : 1.0f;
    m_roughness = roughOn ? numberValue(rmaos.values, QStringLiteral("specular_roughness"), 0.5f) : 0.5f;
    m_metallic = metalOn ? numberValue(rmaos.values, QStringLiteral("base_metalness"), 0.0f) : 0.0f;
    m_ao = aoOn ? numberValue(rmaos.values, QStringLiteral("ambient_occlusion"), 1.0f) : 1.0f;
    m_specularWeight = specWeightOn ? numberValue(rmaos.values, QStringLiteral("specular_weight"), 1.0f) : 1.0f;
    const bool hasRoughTex = m_hasRmaos && (rmaosHasPacked || hasSwapPath(rmaos, "swapR"));
    const bool hasMetalTex = m_hasRmaos && (rmaosHasPacked || hasSwapPath(rmaos, "swapG"));
    const bool hasAoTex = m_hasRmaos && (rmaosHasPacked || hasSwapPath(rmaos, "swapB"));
    const bool hasSpecWTex = m_hasRmaos && (rmaosHasPacked || hasSwapPath(rmaos, "swapA"));
    m_useRoughness = roughOn && hasRoughTex && !boolValue(rmaos.values, QStringLiteral("specular_roughness_override"), !hasRoughTex);
    m_useMetallic = metalOn && hasMetalTex && !boolValue(rmaos.values, QStringLiteral("base_metalness_override"), !hasMetalTex);
    m_useAo = aoOn && hasAoTex && !boolValue(rmaos.values, QStringLiteral("ambient_occlusion_override"), !hasAoTex);
    m_useSpecularWeight = specWeightOn && hasSpecWTex && !boolValue(rmaos.values, QStringLiteral("specular_weight_override"), !hasSpecWTex);
    // Alpha duty: RMAOS.A carries specular weight (v6) or porosity. The weight
    // samples the channel only while it owns it; porosity resolves alpha ->
    // constant -> derived saturate(rough * (1 - metal)).
    m_rmaosAlphaPorosity = rmaos.values.value(QStringLiteral("rmaos_alpha_carries")).toString(QStringLiteral("Specular Weight")) == QLatin1String("Porosity");
    {
        const auto specularColorSlot = document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primarySpecularColor"));
        const bool iorOn = inputOn(specularColorSlot, QStringLiteral("specular_ior"));
        m_specularIor = iorOn ? numberValue(specularColorSlot.values, QStringLiteral("specular_ior"), 1.5f) : 1.5f;
        m_specularIorMax = numberValue(specularColorSlot.values, QStringLiteral("specular_ior_max"), 4.25f);
        m_iorInAlpha = iorOn && !boolValue(specularColorSlot.values, QStringLiteral("specular_ior_override"), true);
    }
    m_useSpecularWeight = m_useSpecularWeight && !m_rmaosAlphaPorosity;
    m_porosityOverride = boolValue(rmaos.values, QStringLiteral("porosity_override"), false);
    m_porosityConstant = numberValue(rmaos.values, QStringLiteral("porosity"), .5f);
    // Signed curvature rides the primary normal alpha when the selector says
    // so; it has no constant. "Cone Map" reserves the alpha for a parallax
    // cone map (v6) and yields the AO-derived curvature like "None".
    m_curvatureInAlpha = m_hasNormal && normal.values.value(QStringLiteral("geometry_normal_alpha_carries")).toString(QStringLiteral("None")) == QLatin1String("Curvature");
    m_cavitySpecOcclusion = numberValue(normal.values, QStringLiteral("geometry_cavity_specular_occlusion"), 1.0f);
    const QColor emission(emissiveOn ? emissive.values.value(QStringLiteral("emission_color")).toString(QStringLiteral("#000000")) : QStringLiteral("#000000"));
    m_emissiveColor = emission.isValid() ? emission : Qt::black;
    // alphaTintMask: alpha is the emissive tint mask, filled with the emission colour (the runtime's E default),
    // so the RGB is read as overridden; off keeps alpha as the intensity scalar.
    m_emissiveAlphaTint = emissiveOn && boolValue(emissive.values, QStringLiteral("emission_alpha_tint_mask"), false);
    const bool hasEmColorTex = emissiveOn && !m_emissiveImage.isNull() && emHasPacked;
    const bool hasEmMaskTex = !m_emissiveImage.isNull() && (emHasPacked || hasSwapPath(emissive, "swapA"));
    m_overrideEmissiveColor = !hasEmColorTex || m_emissiveAlphaTint || boolValue(emissive.values, QStringLiteral("emission_color_override"), !hasEmColorTex);
    const bool emissiveMaskOn = inputOn(emissive, QStringLiteral("emission_mask"));
    m_overrideEmissiveMask = !emissiveMaskOn || !hasEmMaskTex || boolValue(emissive.values, QStringLiteral("emission_mask_override"), !hasEmMaskTex);
    m_emissiveMask = emissiveMaskOn ? numberValue(emissive.values, QStringLiteral("emission_mask"), 1.0f) : 1.0f;
    const auto emParamsSlot = document.textureSlot(set, prefix + QStringLiteral("EmissiveParams"));
    const bool emLumOn = inputOn(emParamsSlot, QStringLiteral("emission_luminance"));
    const float rawLum = !emissiveOn ? 0.0f
        : (emLumOn && emParamsSlot.values.contains(QStringLiteral("emission_luminance")))
            ? numberValue(emParamsSlot.values, QStringLiteral("emission_luminance"), 100.0f)
            : (emissive.values.contains(QStringLiteral("emission_luminance"))
                ? numberValue(emissive.values, QStringLiteral("emission_luminance"), 100.0f)
                : 100.0f);
    m_emissiveIntensity = rawLum / 100.0f;
    m_hasGradient = !m_gradientImage.isNull();
    const QColor gradientColor(gradient.values.value(QStringLiteral("particle_gradient_color")).toString(QStringLiteral("#FFFFFF")));
    m_gradientColor = gradientColor.isValid() ? gradientColor : Qt::white;
    m_overrideGradientColor = boolValue(gradient.values, QStringLiteral("particle_gradient_color_override"), !m_hasGradient);
    m_overrideGradientOpacity = boolValue(gradient.values, QStringLiteral("particle_gradient_opacity_override"), !m_hasGradient);
    m_gradientOpacity = numberValue(gradient.values, QStringLiteral("particle_gradient_opacity"), 1.0f);
    m_gradientIntensity = numberValue(gradient.values, QStringLiteral("particle_gradient_intensity"), 1.0f);
    m_gradientConstant = numberValue(gradient.values, QStringLiteral("particle_gradient_constant_driver"), .5f);
    const QString gradientDriver=gradient.values.value(QStringLiteral("particle_gradient_driver")).toString(QStringLiteral("Particle Age"));
    m_gradientDriver=gradientDriver==QStringLiteral("Global Time")?1:(gradientDriver==QStringLiteral("Vertex Alpha")?2:(gradientDriver==QStringLiteral("Constant")?3:0));
    m_unlitIntensity=float(document.setting(QStringLiteral("Shading/Unlit"),QStringLiteral("intensity"),1.0).toDouble());
    m_unlitVertexColor=document.setting(QStringLiteral("Shading/Unlit"),QStringLiteral("vertexColor"),true).toBool();
    m_unlitExposure=document.setting(QStringLiteral("Shading/Unlit"),QStringLiteral("exposure"),true).toBool();
    m_hasSecondaryBase = combined && !m_secondaryBaseImage.isNull();
    m_hasSecondaryNormal = combined && !m_secondaryNormalImage.isNull();
    m_hasSecondaryRmaos = combined && !m_secondaryRmaosImage.isNull();
    m_hasSecondaryEmissive = combined && !m_secondaryEmissiveImage.isNull();
    m_hasLayerCoverage = combined && !m_layerCoverageImage.isNull();
    m_overrideLayerCoverage=boolValue(layerCoverage.values,QStringLiteral("layer_coverage_override"),!m_hasLayerCoverage);
    m_layerCoverageFallback=numberValue(layerCoverage.values,QStringLiteral("layer_coverage"),1.0f);
    m_invertLayerCoverage=boolValue(layerCoverage.values,QStringLiteral("layer_coverage_invert"),false);
    m_layerCoverageSlotBias=numberValue(layerCoverage.values,QStringLiteral("layer_coverage_bias"),0.0f);
    m_layerCoverageSlotContrast=numberValue(layerCoverage.values,QStringLiteral("layer_coverage_contrast"),1.0f);
    const QColor secondaryBaseColor(secondaryBase.values.value(QStringLiteral("base_color")).toString(QStringLiteral("#FFFFFF")));
    m_secondaryBaseColor = secondaryBaseColor.isValid() ? secondaryBaseColor : Qt::white;
    const QColor secondaryTint(secondaryBase.values.value(QStringLiteral("base_color_tint")).toString(QStringLiteral("#FFFFFF")));
    m_secondaryTint = blendTint(secondaryTint, numberValue(secondaryBase.values, QStringLiteral("base_color_tint_amount"), 1.0f));
    m_secondaryOpacity = numberValue(secondaryBase.values, QStringLiteral("geometry_opacity"), 1.0f);
    m_secondaryColorScale = numberValue(secondaryBase.values, QStringLiteral("base_weight"), 1.0f);
    const bool secBasePacked = !secondaryBase.path.trimmed().isEmpty();
    const bool secHasBaseCol = m_hasSecondaryBase && secBasePacked;
    const bool secHasOp = m_hasSecondaryBase && (secBasePacked || hasSwapPath(secondaryBase, "swapA"));
    m_overrideSecondaryBaseColor = !secHasBaseCol || boolValue(secondaryBase.values, QStringLiteral("base_color_override"), !secHasBaseCol);
    m_overrideSecondaryOpacity = !secHasOp || boolValue(secondaryBase.values, QStringLiteral("geometry_opacity_override"), !secHasOp);
    const auto blendModeIndex = [](const QString& blend) {
        return blend == QStringLiteral("Multiply") ? 1
            : blend == QStringLiteral("Modulate 2x") ? 2
            : blend == QStringLiteral("Add") ? 3
            : blend == QStringLiteral("Screen") ? 4
            : blend == QStringLiteral("Subtract") ? 5
            : blend == QStringLiteral("Min (Darken)") ? 6
            : blend == QStringLiteral("Max (Lighten)") ? 7
            : blend == QStringLiteral("Overlay") ? 8 : 0;
    };
    m_secondaryBlendMode = blendModeIndex(secondaryBase.values.value(QStringLiteral("base_layer_blend")).toString(QStringLiteral("Masked Replace")));
    const QColor secondaryNormalColor(secondaryNormal.values.value(QStringLiteral("geometry_normal")).toString(QStringLiteral("#8080FF")));
    m_secondaryNormalColor = secondaryNormalColor.isValid() ? secondaryNormalColor : QColor(QStringLiteral("#8080FF"));
    m_secondaryNormalStrength = numberValue(secondaryNormal.values, QStringLiteral("geometry_normal_strength"), 1.0f);
    m_overrideSecondaryNormal = boolValue(secondaryNormal.values, QStringLiteral("geometry_normal_override"), !m_hasSecondaryNormal);
    m_secondaryRoughness = numberValue(secondaryRmaos.values, QStringLiteral("specular_roughness"), .5f);
    m_secondaryMetallic = numberValue(secondaryRmaos.values, QStringLiteral("base_metalness"), 0.0f);
    m_secondaryAo = numberValue(secondaryRmaos.values, QStringLiteral("ambient_occlusion"), 1.0f);
    m_secondarySpecularWeight = numberValue(secondaryRmaos.values, QStringLiteral("specular_weight"), 1.0f);
    const bool secRmaosPacked = !secondaryRmaos.path.trimmed().isEmpty();
    const bool secHasR = m_hasSecondaryRmaos && (secRmaosPacked || hasSwapPath(secondaryRmaos, "swapR"));
    const bool secHasM = m_hasSecondaryRmaos && (secRmaosPacked || hasSwapPath(secondaryRmaos, "swapG"));
    const bool secHasAo = m_hasSecondaryRmaos && (secRmaosPacked || hasSwapPath(secondaryRmaos, "swapB"));
    const bool secHasSw = m_hasSecondaryRmaos && (secRmaosPacked || hasSwapPath(secondaryRmaos, "swapA"));
    m_useSecondaryRoughness = secHasR && !boolValue(secondaryRmaos.values, QStringLiteral("specular_roughness_override"), !secHasR);
    m_useSecondaryMetallic = secHasM && !boolValue(secondaryRmaos.values, QStringLiteral("base_metalness_override"), !secHasM);
    m_useSecondaryAo = secHasAo && !boolValue(secondaryRmaos.values, QStringLiteral("ambient_occlusion_override"), !secHasAo);
    m_useSecondarySpecularWeight = secHasSw && !boolValue(secondaryRmaos.values, QStringLiteral("specular_weight_override"), !secHasSw);
    const QColor secondaryEmission(secondaryEmissive.values.value(QStringLiteral("emission_color")).toString(QStringLiteral("#FFFFFF")));
    m_secondaryEmissiveColor = secondaryEmission.isValid() ? secondaryEmission : Qt::white;
    const bool secEmPacked = !secondaryEmissive.path.trimmed().isEmpty();
    const bool secHasEmCol = m_hasSecondaryEmissive && secEmPacked;
    const bool secHasEmMask = m_hasSecondaryEmissive && (secEmPacked || hasSwapPath(secondaryEmissive, "swapA"));
    m_overrideSecondaryEmissiveColor = !secHasEmCol || boolValue(secondaryEmissive.values, QStringLiteral("emission_color_override"), !secHasEmCol);
    m_overrideSecondaryEmissiveMask = !secHasEmMask || boolValue(secondaryEmissive.values, QStringLiteral("emission_mask_override"), !secHasEmMask);
    m_secondaryEmissiveMask = numberValue(secondaryEmissive.values, QStringLiteral("emission_mask"), 1.0f);
    m_secondaryEmissiveIntensity = numberValue(secondaryEmissive.values, QStringLiteral("emission_luminance"), 0.0f) / 100.0f;
    const QJsonObject layer = document.settingGroup(QStringLiteral("UV1/Composition"));
    const QString coverageMode = layer.value(QStringLiteral("coverageMode")).toString(QStringLiteral("Multiply"));
    m_coverageMode = coverageMode == QStringLiteral("Vertex Only") ? 0
        : coverageMode == QStringLiteral("Pattern Reveal") ? 2 : (coverageMode == QStringLiteral("Height Blend") ? 3 : 1);
    // v5: the Primary Normal Alpha source is gone (Normal.A carries signed
    // curvature); unknown/legacy values resolve to Constant, which matches
    // what a BC5-era normal alpha read as (1.0).
    const QString pattern = layer.value(QStringLiteral("pattern")).toString(QStringLiteral("Constant"));
    m_patternSource = pattern == QStringLiteral("Layer Coverage R") ? 1
        : pattern == QStringLiteral("Secondary Base Alpha") ? 2 : 3;
    m_constantCoverage = float(layer.value(QStringLiteral("constantCoverage")).toDouble(1.0));
    m_coverageBias = float(layer.value(QStringLiteral("bias")).toDouble(0.0));
    m_coverageContrast = float(layer.value(QStringLiteral("contrast")).toDouble(1.0));
    m_coverageSoftness = float(layer.value(QStringLiteral("edgeSoftness")).toDouble(.1));

    m_hasTertiaryBase = m_tertiaryLayerActive && !m_tertiaryBaseImage.isNull();
    m_hasTertiaryNormal = m_tertiaryLayerActive && !m_tertiaryNormalImage.isNull();
    m_hasTertiaryRmaos = m_tertiaryLayerActive && !m_tertiaryRmaosImage.isNull();
    m_hasTertiaryEmissive = m_tertiaryLayerActive && !m_tertiaryEmissiveImage.isNull();
    m_hasTertiaryCoverage = m_tertiaryLayerActive && !m_tertiaryCoverageImage.isNull();
    m_overrideTertiaryCoverage=boolValue(tertiaryCoverage.values,QStringLiteral("layer_coverage_override"),!m_hasTertiaryCoverage);
    m_tertiaryCoverageFallback=numberValue(tertiaryCoverage.values,QStringLiteral("layer_coverage"),1.0f);
    m_invertTertiaryCoverage=boolValue(tertiaryCoverage.values,QStringLiteral("layer_coverage_invert"),false);
    m_tertiaryCoverageSlotBias=numberValue(tertiaryCoverage.values,QStringLiteral("layer_coverage_bias"),0.0f);
    m_tertiaryCoverageSlotContrast=numberValue(tertiaryCoverage.values,QStringLiteral("layer_coverage_contrast"),1.0f);
    const QColor tertiaryBaseColor(tertiaryBase.values.value(QStringLiteral("base_color")).toString(QStringLiteral("#FFFFFF")));
    m_tertiaryBaseColor = tertiaryBaseColor.isValid() ? tertiaryBaseColor : Qt::white;
    const QColor tertiaryTint(tertiaryBase.values.value(QStringLiteral("base_color_tint")).toString(QStringLiteral("#FFFFFF")));
    m_tertiaryTint = blendTint(tertiaryTint, numberValue(tertiaryBase.values, QStringLiteral("base_color_tint_amount"), 1.0f));
    m_tertiaryOpacity = numberValue(tertiaryBase.values, QStringLiteral("geometry_opacity"), 1.0f);
    m_tertiaryColorScale = numberValue(tertiaryBase.values, QStringLiteral("base_weight"), 1.0f);
    const bool terBasePacked = !tertiaryBase.path.trimmed().isEmpty();
    const bool terHasBaseCol = m_hasTertiaryBase && terBasePacked;
    const bool terHasOp = m_hasTertiaryBase && (terBasePacked || hasSwapPath(tertiaryBase, "swapA"));
    m_overrideTertiaryBaseColor = !terHasBaseCol || boolValue(tertiaryBase.values, QStringLiteral("base_color_override"), !terHasBaseCol);
    m_overrideTertiaryOpacity = !terHasOp || boolValue(tertiaryBase.values, QStringLiteral("geometry_opacity_override"), !terHasOp);
    m_tertiaryBlendMode = blendModeIndex(tertiaryBase.values.value(QStringLiteral("base_layer_blend")).toString(QStringLiteral("Masked Replace")));
    const QColor tertiaryNormalColor(tertiaryNormal.values.value(QStringLiteral("geometry_normal")).toString(QStringLiteral("#8080FF")));
    m_tertiaryNormalColor = tertiaryNormalColor.isValid() ? tertiaryNormalColor : QColor(QStringLiteral("#8080FF"));
    m_tertiaryNormalStrength = numberValue(tertiaryNormal.values, QStringLiteral("geometry_normal_strength"), 1.0f);
    m_overrideTertiaryNormal = boolValue(tertiaryNormal.values, QStringLiteral("geometry_normal_override"), !m_hasTertiaryNormal);
    m_tertiaryRoughness = numberValue(tertiaryRmaos.values, QStringLiteral("specular_roughness"), .5f);
    m_tertiaryMetallic = numberValue(tertiaryRmaos.values, QStringLiteral("base_metalness"), 0.0f);
    m_tertiaryAo = numberValue(tertiaryRmaos.values, QStringLiteral("ambient_occlusion"), 1.0f);
    m_tertiarySpecularWeight = numberValue(tertiaryRmaos.values, QStringLiteral("specular_weight"), 1.0f);
    const bool terRmaosPacked = !tertiaryRmaos.path.trimmed().isEmpty();
    const bool terHasR = m_hasTertiaryRmaos && (terRmaosPacked || hasSwapPath(tertiaryRmaos, "swapR"));
    const bool terHasM = m_hasTertiaryRmaos && (terRmaosPacked || hasSwapPath(tertiaryRmaos, "swapG"));
    const bool terHasAo = m_hasTertiaryRmaos && (terRmaosPacked || hasSwapPath(tertiaryRmaos, "swapB"));
    const bool terHasSw = m_hasTertiaryRmaos && (terRmaosPacked || hasSwapPath(tertiaryRmaos, "swapA"));
    m_useTertiaryRoughness = terHasR && !boolValue(tertiaryRmaos.values, QStringLiteral("specular_roughness_override"), !terHasR);
    m_useTertiaryMetallic = terHasM && !boolValue(tertiaryRmaos.values, QStringLiteral("base_metalness_override"), !terHasM);
    m_useTertiaryAo = terHasAo && !boolValue(tertiaryRmaos.values, QStringLiteral("ambient_occlusion_override"), !terHasAo);
    m_useTertiarySpecularWeight = terHasSw && !boolValue(tertiaryRmaos.values, QStringLiteral("specular_weight_override"), !terHasSw);
    const QColor tertiaryEmission(tertiaryEmissive.values.value(QStringLiteral("emission_color")).toString(QStringLiteral("#FFFFFF")));
    m_tertiaryEmissiveColor = tertiaryEmission.isValid() ? tertiaryEmission : Qt::white;
    m_overrideTertiaryEmissiveColor = boolValue(tertiaryEmissive.values, QStringLiteral("emission_color_override"), !m_hasTertiaryEmissive);
    m_overrideTertiaryEmissiveMask = boolValue(tertiaryEmissive.values, QStringLiteral("emission_mask_override"), !m_hasTertiaryEmissive);
    m_tertiaryEmissiveMask = numberValue(tertiaryEmissive.values, QStringLiteral("emission_mask"), 1.0f);
    m_tertiaryEmissiveIntensity = numberValue(tertiaryEmissive.values, QStringLiteral("emission_luminance"), 0.0f) / 100.0f;
    const QJsonObject tertiaryLayer = document.settingGroup(QStringLiteral("UV2/Composition"));
    const QString tCoverageMode = tertiaryLayer.value(QStringLiteral("coverageMode")).toString(QStringLiteral("Multiply"));
    m_tCoverageMode = tCoverageMode == QStringLiteral("Vertex Only") ? 0
        : tCoverageMode == QStringLiteral("Pattern Reveal") ? 2 : (tCoverageMode == QStringLiteral("Height Blend") ? 3 : 1);
    const QString tPattern = tertiaryLayer.value(QStringLiteral("pattern")).toString(QStringLiteral("Constant"));
    m_tPatternSource = tPattern == QStringLiteral("Layer Coverage R") ? 1
        : tPattern == QStringLiteral("Tertiary Base Alpha") ? 2 : 3;
    m_tConstantCoverage = float(tertiaryLayer.value(QStringLiteral("constantCoverage")).toDouble(1.0));
    m_tCoverageBias = float(tertiaryLayer.value(QStringLiteral("bias")).toDouble(0.0));
    m_tCoverageContrast = float(tertiaryLayer.value(QStringLiteral("contrast")).toDouble(1.0));
    m_tCoverageSoftness = float(tertiaryLayer.value(QStringLiteral("edgeSoftness")).toDouble(.1));
    // Height Blend coverage compares layer heights packed in Normal+Height blue.
    m_primaryHeightInBlue = boolValue(document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal")).values, QStringLiteral("geometry_height_in_blue"), false);
    m_secondaryHeightInBlue = boolValue(secondaryNormal.values, QStringLiteral("geometry_height_in_blue"), false);
    m_tertiaryHeightInBlue = boolValue(tertiaryNormal.values, QStringLiteral("geometry_height_in_blue"), false);

    for (int layer = 0; layer < 3; ++layer) {
        const QJsonObject group = document.settingGroup(QStringLiteral("Particles/Layer") + QString::number(layer));
        m_flipbookEnabled[layer] = group.value(QStringLiteral("flipbookEnabled")).toBool(false) ? 1 : 0;
        m_flipbookGrid[layer] = QVector2D(
            qMax(1.0f, float(group.value(QStringLiteral("flipbookColumns")).toDouble(4.0))),
            qMax(1.0f, float(group.value(QStringLiteral("flipbookRows")).toDouble(4.0))));
        const QString driver = group.value(QStringLiteral("flipbookDriver")).toString(QStringLiteral("Particle Age"));
        m_flipbookDriver[layer] = driver == QStringLiteral("Global Time") ? 1 : (driver == QStringLiteral("Constant") ? 2 : 0);
        m_flipbookFps[layer] = float(group.value(QStringLiteral("flipbookFps")).toDouble(0.0));
        const QString loop = group.value(QStringLiteral("flipbookLoop")).toString(QStringLiteral("Loop"));
        m_flipbookLoop[layer] = loop == QStringLiteral("Clamp") ? 1 : (loop == QStringLiteral("Ping-Pong") ? 2 : 0);
        m_flipbookBlend[layer] = group.value(QStringLiteral("flipbookBlend")).toBool(true) ? 1 : 0;
        m_flipbookConstantFrame[layer] = float(group.value(QStringLiteral("flipbookConstantFrame")).toDouble(0.0));
        m_polarUv[layer] = group.value(QStringLiteral("polarUv")).toBool(false) ? 1 : 0;
        m_layerRole[layer] = group.value(QStringLiteral("role")).toString(QStringLiteral("Color")) == QStringLiteral("Modifier") ? 1 : 0;
        m_distortStrength[layer] = float(group.value(QStringLiteral("distortStrength")).toDouble(0.0));
        m_advectSpeed[layer] = float(group.value(QStringLiteral("advectSpeed")).toDouble(0.0));
        m_erodeEnabled[layer] = group.value(QStringLiteral("erodeEnabled")).toBool(false) ? 1 : 0;
        m_erodeSoftness[layer] = float(group.value(QStringLiteral("erodeSoftness")).toDouble(.15));
        m_erodeEdgeTint[layer] = jsonColor(group, QStringLiteral("erodeEdgeTint"), QStringLiteral("#FF7A26"));
        m_erodeEdgeGlow[layer] = float(group.value(QStringLiteral("erodeEdgeGlow")).toDouble(0.0));
    }
    const QJsonObject particleGlobal = document.settingGroup(QStringLiteral("Particles/Global"));
    const QString paletteMode = particleGlobal.value(QStringLiteral("paletteMode")).toString(QStringLiteral("Off"));
    m_paletteMode = paletteMode == QStringLiteral("Gradient Ramp") ? 1 : (paletteMode == QStringLiteral("Blackbody Ramp") ? 2 : 0);
    m_paletteIntensity = float(particleGlobal.value(QStringLiteral("paletteIntensity")).toDouble(1.0));
    m_randomFlipbookStart = particleGlobal.value(QStringLiteral("randomFlipbookStart")).toBool(false) ? 1 : 0;
    m_randomPhase = float(particleGlobal.value(QStringLiteral("randomPhase")).toDouble(0.0));
    m_randomHueJitter = float(particleGlobal.value(QStringLiteral("randomHueJitter")).toDouble(0.0));
    m_particleFresnelFade = float(particleGlobal.value(QStringLiteral("fresnelFade")).toDouble(0.0));
    m_particleFresnelPower = float(particleGlobal.value(QStringLiteral("fresnelFadePower")).toDouble(2.0));
    m_particleNearFade = float(particleGlobal.value(QStringLiteral("nearFade")).toDouble(0.0));

    const QJsonObject bottleLiquid = document.settingGroup(QStringLiteral("Shading/BottleLiquid"));
    m_liquidEnabled = bottleLiquid.value(QStringLiteral("enabled")).toBool(false)
        && (document.shaderMode() == Pbr::ShaderMode::GlassSurface || document.shaderMode() == Pbr::ShaderMode::AllFeatures);
    m_liquidFill = float(bottleLiquid.value(QStringLiteral("fillLevel")).toDouble(.6));
    m_liquidColor = jsonColor(bottleLiquid, QStringLiteral("color"), QStringLiteral("#7A3B12"));
    m_liquidAbsorption = float(bottleLiquid.value(QStringLiteral("absorption")).toDouble(.6));
    m_meniscusColor = jsonColor(bottleLiquid, QStringLiteral("meniscusColor"), QStringLiteral("#D9945A"));
    m_meniscusWidth = float(bottleLiquid.value(QStringLiteral("meniscusWidth")).toDouble(.02));
    m_liquidSurfaceBrightness = float(bottleLiquid.value(QStringLiteral("surfaceBrightness")).toDouble(1.15));
    m_wobbleFrequency = float(bottleLiquid.value(QStringLiteral("wobbleFrequency")).toDouble(4.0));
    m_wobbleDamping = float(bottleLiquid.value(QStringLiteral("wobbleDamping")).toDouble(.25));
    m_maxTiltDegrees = float(bottleLiquid.value(QStringLiteral("maxTilt")).toDouble(25.0));

    m_specialImages=QVector<QImage>(SpecialLayerCount);m_specialMask=0;
    const auto addSpecial=[&](int layerIndex,const QString& key,const QVector4D& fallback,const QVector4D& useTexture,
        const QString& requestedSet=QString(),const QString& requestedPrefix=QString(),bool alphaFromRed=false){
        const QString slotSet=requestedSet.isEmpty()?set:requestedSet,slotPrefix=requestedPrefix.isEmpty()?prefix:requestedPrefix;
        const Pbr::TextureSlotState state=document.textureSlot(slotSet,slotPrefix+key);
        QImage image=resolvedPackedImage(state,textureRoot,fallback,useTexture,alphaFromRed);
        if(!image.isNull()){m_specialImages[layerIndex]=std::move(image);m_specialMask|=1<<layerIndex;}
    };
    const auto used=[](const QJsonObject& values,const QString& overrideKey){return boolValue(values,overrideKey,true)?0.0f:1.0f;};
    const auto stateFor=[&](const QString& key,const QString& requestedSet=QString(),const QString& requestedPrefix=QString()){
        const QString slotSet=requestedSet.isEmpty()?set:requestedSet,slotPrefix=requestedPrefix.isEmpty()?prefix:requestedPrefix;
        return document.textureSlot(slotSet,slotPrefix+key);
    };
    {
        const auto state=stateFor(QStringLiteral("TintMask"));
        const bool hasTm = !state.path.trimmed().isEmpty();
        auto tmUsed = [&](const char* ovKey, const char* swapKey) {
            const bool hasSrc = hasTm || !state.values.value(QLatin1String(swapKey)).toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
            return boolValue(state.values, QLatin1String(ovKey), !hasSrc) ? 0.0f : 1.0f;
        };
        addSpecial(TintMaskLayer,QStringLiteral("TintMask"),QVector4D(numberValue(state.values,"tint_mask_r",0),numberValue(state.values,"tint_mask_g",0),numberValue(state.values,"tint_mask_b",0),numberValue(state.values,"tint_mask_a",0)),
            QVector4D(tmUsed("tint_mask_r_override","swapR"),tmUsed("tint_mask_g_override","swapG"),tmUsed("tint_mask_b_override","swapB"),tmUsed("tint_mask_a_override","swapA")));
    }
    {
        const auto state=stateFor(QStringLiteral("SurfaceEffects"));
        addSpecial(SurfaceEffectsLayer,QStringLiteral("SurfaceEffects"),QVector4D(numberValue(state.values,"fuzz_weight",0),numberValue(state.values,"glints_weight",0),numberValue(state.values,"thin_film_thickness",.5f),numberValue(state.values,"thin_film_weight",0)),
            QVector4D(used(state.values,"fuzz_weight_override"),used(state.values,"glints_weight_override"),used(state.values,"thin_film_thickness_override"),used(state.values,"thin_film_weight_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("DynamicNormal"));const QVector3D color=jsonColor(state.values,"dynamic_normal","#8080FF");
        const float use = boolValue(state.values, QStringLiteral("dynamic_normal_override"), state.path.trimmed().isEmpty()) ? 0.0f : 1.0f;
        addSpecial(DynamicNormalLayer,QStringLiteral("DynamicNormal"),QVector4D(color,1),QVector4D(use,use,0,0));
    }
    {
        const auto state=stateFor(QStringLiteral("Subsurface"));const QVector3D color=jsonColor(state.values,"subsurface_color","#FFFFFF");
        // Use base colour: the colour is the shaped base colour (shader), the map is a one-channel weight mask in R.
        const bool useBase=boolValue(state.values,QStringLiteral("subsurface_use_base_color"),false);
        const bool hasWeightSwapA = !state.values.value(QStringLiteral("swapA")).toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
        const float useColor=useBase?0.0f:used(state.values,"subsurface_color_override");
        const auto params=stateFor(QStringLiteral("SubsurfaceParams"));
        const float thickness=params.enabled?numberValue(params.values,"subsurface_thickness",1):1.0f;
        addSpecial(SubsurfaceLayer,QStringLiteral("Subsurface"),QVector4D(color,thickness),
            QVector4D(useColor,useColor,useColor,1.0f),QString(),QString(),useBase && !hasWeightSwapA);
        m_sssAlphaAuthored=false;
    }
    {
        const auto state=stateFor(QStringLiteral("HairDirection"));const QVector3D flow=jsonColor(state.values,"hair_flow","#808000");const float useFlow=used(state.values,"hair_flow_override");
        addSpecial(HairDirectionLayer,QStringLiteral("HairDirection"),QVector4D(flow.x(),flow.y(),numberValue(state.values,"hair_lobe_shift",.5f),numberValue(state.values,"hair_scatter_mask",1)),QVector4D(useFlow,useFlow,used(state.values,"hair_lobe_shift_override"),used(state.values,"hair_scatter_mask_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("HairScatter"));const QVector3D color=jsonColor(state.values,"hair_scatter_color","#8B5A3C");const float useColor=used(state.values,"hair_scatter_color_override");
        addSpecial(HairScatterLayer,QStringLiteral("HairScatter"),QVector4D(color,numberValue(state.values,"hair_backlight_mask",1)),QVector4D(useColor,useColor,useColor,used(state.values,"hair_backlight_mask_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("TransmissionAbsorption"));const QVector3D color=jsonColor(state.values,"transmission_color","#FFFFFF");const float useColor=used(state.values,"transmission_color_override");
        addSpecial(TransmissionLayer,QStringLiteral("TransmissionAbsorption"),QVector4D(color,std::min(numberValue(state.values,"transmission_thickness",1),1.0f)),QVector4D(useColor,useColor,useColor,used(state.values,"transmission_thickness_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("Imperfections"));
        addSpecial(ImperfectionsLayer,QStringLiteral("Imperfections"),QVector4D(numberValue(state.values,"imperfections_smudges",0),numberValue(state.values,"imperfections_scratches",0),numberValue(state.values,"imperfections_dust",0),numberValue(state.values,"imperfections_mask",1)),QVector4D(used(state.values,"imperfections_smudges_override"),used(state.values,"imperfections_scratches_override"),used(state.values,"imperfections_dust_override"),used(state.values,"imperfections_mask_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("WaterFlow"));const QVector3D flow=jsonColor(state.values,"water_flow","#808000");const float useFlow=used(state.values,"water_flow_override");
        addSpecial(WaterFlowLayer,QStringLiteral("WaterFlow"),QVector4D(flow.x(),flow.y(),numberValue(state.values,"water_turbulence",0),numberValue(state.values,"water_shoreline",0)),QVector4D(useFlow,useFlow,used(state.values,"water_turbulence_override"),used(state.values,"water_shoreline_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("Foam"));const QVector3D color=jsonColor(state.values,"foam_color","#E8F0F2");const float useColor=used(state.values,"foam_color_override");
        addSpecial(FoamLayer,QStringLiteral("Foam"),QVector4D(color,numberValue(state.values,"foam_coverage",1)),QVector4D(useColor,useColor,useColor,used(state.values,"foam_coverage_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("SubsurfaceDetail"));
        addSpecial(SubsurfaceDetailLayer,QStringLiteral("SubsurfaceDetail"),QVector4D(numberValue(state.values,"subsurface_detail_epidermal",0),numberValue(state.values,"subsurface_detail_blood",0),numberValue(state.values,"subsurface_detail_oil",0),numberValue(state.values,"subsurface_detail_mask",1)),QVector4D(used(state.values,"subsurface_detail_epidermal_override"),used(state.values,"subsurface_detail_blood_override"),used(state.values,"subsurface_detail_oil_override"),used(state.values,"subsurface_detail_mask_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("IrisMasks"));
        addSpecial(IrisMasksLayer,QStringLiteral("IrisMasks"),QVector4D(numberValue(state.values,"iris_height",.5f),numberValue(state.values,"iris_limbal",0),numberValue(state.values,"iris_pupil",0),numberValue(state.values,"iris_cornea_coverage",1)),QVector4D(used(state.values,"iris_height_override"),used(state.values,"iris_limbal_override"),used(state.values,"iris_pupil_override"),used(state.values,"iris_cornea_coverage_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("Cornea"));const QVector3D normalColor=jsonColor(state.values,"cornea_normal","#8080FF");const float useNormal=used(state.values,"cornea_normal_override");
        addSpecial(CorneaLayer,QStringLiteral("Cornea"),QVector4D(normalColor.x(),normalColor.y(),numberValue(state.values,"cornea_roughness",.025f),numberValue(state.values,"cornea_coverage",1)),QVector4D(useNormal,useNormal,used(state.values,"cornea_roughness_override"),used(state.values,"cornea_coverage_override")));
    }
    {
        // A clearcoat can be authored on any UV layer; visible instances follow
        // the current preview mode (solo shows that layer's coat, combined
        // shows every enabled layer's coat).
        const int soloLayer=m_uvSet<=2?m_uvSet:0;const bool combinedView=m_uvSet==3;
        const auto addCoat=[&](int layerIndex,const QString& coatSet,const QString& coatPrefix,bool active){
            if(!active)return;
            QString coatName = QStringLiteral("Coat");
            auto state = stateFor(coatName, coatSet, coatPrefix);
            if (!state.enabled) { coatName = QStringLiteral("Clearcoat"); state = stateFor(coatName, coatSet, coatPrefix); }
            const QVector3D normalColor=jsonColor(state.values,"geometry_coat_normal","#8080FF");
            const float useNormal=used(state.values,"geometry_coat_normal_override");
            addSpecial(layerIndex,coatName,QVector4D(normalColor.x(),normalColor.y(),numberValue(state.values,"coat_roughness",.1f),numberValue(state.values,"coat_weight",1)),QVector4D(useNormal,useNormal,used(state.values,"coat_roughness_override"),used(state.values,"coat_weight_override")),coatSet,coatPrefix);
        };
        addCoat(ClearcoatLayer,QStringLiteral("UV0"),QStringLiteral("primary"),soloLayer==0||combinedView);
        addCoat(ClearcoatSecondaryLayer,QStringLiteral("UV1"),QStringLiteral("secondary"),soloLayer==1||(combinedView&&document.secondaryUvEnabled()));
        addCoat(ClearcoatTertiaryLayer,QStringLiteral("UV2"),QStringLiteral("tertiary"),soloLayer==2||(combinedView&&document.tertiaryUvEnabled()));
    }
    {
        QString distName = QStringLiteral("Distortion");
        auto state = stateFor(distName);
        if (!state.enabled) { distName = QStringLiteral("ScreenDistortion"); state = stateFor(distName); }
        const QVector3D direction = jsonColor(state.values,
            state.values.contains(QStringLiteral("distortion")) ? "distortion" : "distortion_direction", "#8080FF");
        const float useDirection = !state.path.trimmed().isEmpty() ? 1.0f : 0.0f;
        addSpecial(DistortionLayer, distName,
            QVector4D(direction.x(), direction.y(), numberValue(state.values, "distortion_strength", 0.05f), numberValue(state.values, "distortion_mask", 1)),
            QVector4D(useDirection, useDirection, 0.0f, 0.0f));
    }
    {
        const auto state=stateFor(QStringLiteral("Anisotropy"));const QVector3D direction=jsonColor(state.values,"geometry_tangent","#FF8000");const float useDirection=used(state.values,"geometry_tangent_override");
        addSpecial(AnisotropyLayer,QStringLiteral("Anisotropy"),QVector4D(direction.x(),direction.y(),numberValue(state.values,"specular_roughness_anisotropy",0),numberValue(state.values,"specular_anisotropy_mask",1)),QVector4D(useDirection,useDirection,used(state.values,"specular_roughness_anisotropy_override"),used(state.values,"specular_anisotropy_mask_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("BentNormal"));const QVector3D normalColor=jsonColor(state.values,"bent_normal","#8080FF");
        const float useNormal=boolValue(state.values,QStringLiteral("bent_normal_override"),state.path.trimmed().isEmpty())?0.0f:1.0f;
        addSpecial(BentNormalLayer,QStringLiteral("BentNormal"),
            QVector4D(normalColor.x(),normalColor.y(),numberValue(state.values,"bent_normal_cone_occlusion",1),numberValue(state.values,"bent_normal_mask",1)),
            QVector4D(useNormal,useNormal,used(state.values,"bent_normal_cone_occlusion_override"),used(state.values,"bent_normal_mask_override")));
    }
    {
        // v6: the constants live on the slot. RGB packs the specular colour
        // override (sRGB bytes, decoded in the shader like every sampled
        // tint) and A the constant IOR as a texel over the ceiling, so an
        // enabled slot with no map, or with a channel overridden, resolves to
        // its constants. A disabled slot is not bound: white tint, constant
        // IOR downstream.
        const auto state=stateFor(QStringLiteral("SpecularColor"));const QVector3D color=jsonColor(state.values,"specular_color","#FFFFFF");const float useColor=used(state.values,"specular_color_override");
        const float iorMax=numberValue(state.values,"specular_ior_max",4.25f);const float iorTexel=std::clamp(numberValue(state.values,"specular_ior",1.5f)/std::max(iorMax,1e-3f),0.0f,1.0f);
        addSpecial(SpecularColorLayer,QStringLiteral("SpecularColor"),QVector4D(color,iorTexel),QVector4D(useColor,useColor,useColor,used(state.values,"specular_ior_override")));
    }
    {
        // Retroreflection is its own input (bungo 2026-09-17): R masks the
        // lobe, the strength and width sit on the slot. Bound only while the
        // slot is enabled, so the slot checkbox is the feature switch.
        const auto state=stateFor(QStringLiteral("Retroreflection"));
        addSpecial(RetroreflectionLayer,QStringLiteral("Retroreflection"),QVector4D(numberValue(state.values,"retroreflection_weight",1),0,0,0),QVector4D(used(state.values,"retroreflection_weight_override"),0,0,0));
    }
    {
        const auto state=stateFor(QStringLiteral("DetailNormal"));const QVector3D normalColor=jsonColor(state.values,"detail_normal","#8080FF");
        const float useNormal=boolValue(state.values,QStringLiteral("detail_normal_override"),state.path.trimmed().isEmpty())?0.0f:1.0f;
        addSpecial(DetailNormalLayer,QStringLiteral("DetailNormal"),
            QVector4D(normalColor.x(),normalColor.y(),.5f,numberValue(state.values,"detail_normal_mask",1)),
            QVector4D(useNormal,useNormal,used(state.values,"detail_normal_roughness_variation_override"),used(state.values,"detail_normal_mask_override")));
    }
    {
        const auto state=stateFor(QStringLiteral("FresnelRim"));
        addSpecial(FresnelRimLayer,QStringLiteral("FresnelRim"),QVector4D(numberValue(state.values,"fresnel_rim_mask",1.0f),0,0,0),QVector4D(used(state.values,"fresnel_rim_mask_override"),0,0,0));
    }
    {
        // Dedicated per-state masks are per-material and live on the primary set.
        const auto masks=stateFor(QStringLiteral("StateMasks"),QStringLiteral("UV0"),QStringLiteral("primary"));
        addSpecial(StateMasksLayer,QStringLiteral("StateMasks"),
            QVector4D(numberValue(masks.values,"state_mask_r",0),numberValue(masks.values,"state_mask_g",0),numberValue(masks.values,"state_mask_b",0),numberValue(masks.values,"state_mask_a",0)),
            QVector4D(used(masks.values,"state_mask_r_override"),used(masks.values,"state_mask_g_override"),used(masks.values,"state_mask_b_override"),used(masks.values,"state_mask_a_override")),QStringLiteral("UV0"),QStringLiteral("primary"));
        // v5: state behavior comes from the runtime-owned definitions, never
        // the material. The material contributes only the SurfaceResponse
        // bindings: adhesion constant, shelter vertex channel, and StateMasks
        // channel-name bindings matched against definition state names.
        m_surfaceStates=Pbr::activeSurfaceStateDefinitions();
        const QJsonObject response=document.settingGroup(QStringLiteral("SurfaceResponse"));
        m_stateAdhesion=float(response.value(QStringLiteral("adhesion")).toDouble(1.0));
        const QString shelter=response.value(QStringLiteral("shelterChannel")).toString(QStringLiteral("None"));
        m_shelterChannel=shelter==QLatin1String("Red")?0:shelter==QLatin1String("Green")?1
            :shelter==QLatin1String("Blue")?2:shelter==QLatin1String("Alpha")?3:-1;
        const QString maskNames[4]={
            response.value(QStringLiteral("maskR")).toString(),response.value(QStringLiteral("maskG")).toString(),
            response.value(QStringLiteral("maskB")).toString(),response.value(QStringLiteral("maskA")).toString()};
        for(auto& state:m_surfaceStates){
            state.maskChannel=-1;
            for(int channel=0;channel<4;++channel)
                if(!maskNames[channel].isEmpty()&&maskNames[channel].compare(state.name,Qt::CaseInsensitive)==0){state.maskChannel=channel;break;}
        }
        m_stateAmounts.resize(m_surfaceStates.size());
    }
    {
        const auto stateA=stateFor(QStringLiteral("SixWayA"));
        // A alpha carries opacity; the override toggle lets RGB-only sheets
        // (or opaque smoke cards) ignore the texture channel. Unlike other
        // overrides it defaults OFF so existing materials keep sampling alpha.
        addSpecial(SixWayALayer,QStringLiteral("SixWayA"),
            QVector4D(numberValue(stateA.values,"six_way_right",1),numberValue(stateA.values,"six_way_top",1),numberValue(stateA.values,"six_way_front",1),numberValue(stateA.values,"six_way_opacity",1)),
            QVector4D(used(stateA.values,"six_way_right_override"),used(stateA.values,"six_way_top_override"),used(stateA.values,"six_way_front_override"),boolValue(stateA.values,QStringLiteral("six_way_opacity_override"),false)?0.0f:1.0f));
        const auto stateB=stateFor(QStringLiteral("SixWayB"));
        // B alpha is the fire/emissive mask; defaults to the constant override (0).
        addSpecial(SixWayBLayer,QStringLiteral("SixWayB"),
            QVector4D(numberValue(stateB.values,"six_way_left",1),numberValue(stateB.values,"six_way_bottom",1),numberValue(stateB.values,"six_way_back",1),numberValue(stateB.values,"six_way_fire_mask",0)),
            QVector4D(used(stateB.values,"six_way_left_override"),used(stateB.values,"six_way_bottom_override"),used(stateB.values,"six_way_back_override"),used(stateB.values,"six_way_fire_mask_override")));
        addSpecial(MotionVectorsLayer,QStringLiteral("MotionVectors"),QVector4D(.5f,.5f,0,0),QVector4D(1,1,0,0));
        Q_UNUSED(stateA);
    }
    {
        const auto state=stateFor(QStringLiteral("InteriorMap"));
        m_interiorFaces.clear();
        m_interiorEnabled=false;
        if(state.enabled&&!state.path.trimmed().isEmpty()){
            QString interiorError;
            m_interiorFaces=TextureImage::loadCubemapFaces(state.path,textureRoot,&interiorError);
            m_interiorEnabled=m_interiorFaces.size()==6;
        }
        m_interiorRoomsU=numberValue(state.values,QStringLiteral("interior_rooms_u"),1.0f);
        m_interiorRoomsV=numberValue(state.values,QStringLiteral("interior_rooms_v"),1.0f);
        m_interiorDepth=numberValue(state.values,QStringLiteral("interior_depth"),1.0f);
        m_interiorBrightness=numberValue(state.values,QStringLiteral("interior_brightness"),1.0f);
        m_interiorEmissive=numberValue(state.values,QStringLiteral("interior_window_emissive"),0.0f);
        // The cubemap's alpha (lit-window mask) has the editor-wide override: x = use the texture, y = the constant.
        m_interiorWindowMask=QVector2D(used(state.values,"interior_window_mask_override"),numberValue(state.values,QStringLiteral("interior_window_mask"),0.0f));
    }
    {
        const auto state=document.textureSlot(QStringLiteral("Landscape"),QStringLiteral("macroVariation"));const QVector3D color=jsonColor(state.values,"macro_color","#808080");const float useColor=used(state.values,"macro_color_override");
        QImage image=resolvedPackedImage(state,textureRoot,QVector4D(color,numberValue(state.values,"macro_roughness",.5f)),QVector4D(useColor,useColor,useColor,used(state.values,"macro_roughness_override")));
        if(!image.isNull()){m_specialImages[LandscapeMacroLayer]=std::move(image);m_specialMask|=1<<LandscapeMacroLayer;}
    }
    {
        const auto state=document.textureSlot(QStringLiteral("UV1"),QStringLiteral("secondaryGradient"));const QVector3D color=jsonColor(state.values,"gradient_color","#FFFFFF");const float useColor=used(state.values,"gradient_color_override");
        QImage image=resolvedPackedImage(state,textureRoot,QVector4D(color,numberValue(state.values,"gradient_coverage",1)),QVector4D(useColor,useColor,useColor,used(state.values,"gradient_coverage_override")));
        if(!image.isNull()){m_specialImages[SecondaryGradientLayer]=std::move(image);m_specialMask|=1<<SecondaryGradientLayer;}
    }
    const QJsonObject displacement=document.settingGroup(QStringLiteral("Geometry/Displacement"));
    const bool displacementTessellation=displacement.value(QStringLiteral("enabled")).toBool(false)&&m_hasHeight;
    float newPlaneAspect = 1.0f;
    const QImage* aspectSource = !m_baseImage.isNull() ? &m_baseImage
        : (!m_normalImage.isNull() ? &m_normalImage
        : (!m_rmaosImage.isNull() ? &m_rmaosImage
        : (!m_emissiveImage.isNull() ? &m_emissiveImage : nullptr)));
    if (aspectSource && aspectSource->width() > 0 && aspectSource->height() > 0)
        newPlaneAspect = std::clamp(float(aspectSource->width()) / float(aspectSource->height()), 0.25f, 4.0f);
    const bool aspectChanged = std::abs(newPlaneAspect - m_planeAspect) > 1e-3f;
    m_planeAspect = newPlaneAspect;
    if(m_displacementTessellation!=displacementTessellation || aspectChanged){
        m_displacementTessellation=displacementTessellation;
        if(m_shape==Shape::Plane){
            const int subs = m_displacementTessellation ? std::max(64, m_planeSubdivisions) : m_planeSubdivisions;
            setBaseMesh(subs > 1 ? PreviewMeshes::planeGrid(m_planeOrientation, subs, m_planeAspect) : PreviewMeshes::plane(m_planeOrientation, m_planeTwoSided, m_planeAspect));
        }
    } else if (m_windSimEnabled) {
        applyWindAnimation(m_previewTime);
    }
    m_texturesDirty = true; update();
}

void PbrPreviewGL::setBaseMesh(PreviewMesh mesh)
{
    m_baseMesh = std::move(mesh);
    m_baseMinY = 1e9f;
    m_baseMaxY = -1e9f;
    for (const PreviewVertex& v : m_baseMesh.vertices) {
        m_baseMinY = std::min(m_baseMinY, v.position.y());
        m_baseMaxY = std::max(m_baseMaxY, v.position.y());
    }
    if (m_baseMinY > m_baseMaxY) { m_baseMinY = -1.0f; m_baseMaxY = 1.0f; }
    m_mesh = m_baseMesh;
    m_meshDirty = true;
    m_vkMeshDirty = true;
    m_bvhDirty = true;
    m_accumSamples = 0;
    if (m_windSimEnabled) applyWindAnimation(m_previewTime);
}

void PbrPreviewGL::applyWindAnimation(double timeSec)
{
    if (!m_baseMesh.isValid()) return;
    if (m_mesh.vertices.size() != m_baseMesh.vertices.size()) m_mesh = m_baseMesh;

    const float strength = std::max(0.0f, m_vegStrength * m_windSimStrength);
    if (strength <= 1e-5f) {
        m_mesh.vertices = m_baseMesh.vertices;
        m_meshDirty = true; m_vkMeshDirty = true; m_bvhDirty = true; m_accumSamples = 0;
        return;
    }

    const float t = float(timeSec) * std::max(0.0f, m_vegTimeScale);
    const float dirRad = (m_vegDirectionDeg + m_windSimDirectionDeg) * 0.01745329252f;
    const float wx = std::cos(dirRad), wz = std::sin(dirRad);
    const float tx = -wz, tz = wx;

    const bool anyDocMotion = (m_vegSwayAmount > 1e-4f) || (m_vegBranchAmount > 1e-4f) || (m_vegFlutterAmount > 1e-4f);
    const float scale = std::max(0.25f, m_baseMesh.radius) * 0.22f * strength;
    const float swayAmp = (anyDocMotion ? m_vegSwayAmount : 0.35f) * scale;
    const float branchAmp = (anyDocMotion ? m_vegBranchAmount : 0.14f) * scale;
    const float flutterAmp = (anyDocMotion ? m_vegFlutterAmount : 0.08f) * scale;
    const float swaySpeed = std::max(0.05f, m_vegSwaySpeed);
    const float flutterSpeed = std::max(0.1f, m_vegFlutterSpeed);
    const float gustWave = 0.5f + 0.5f * std::sin(t * m_vegGustFreq * 6.2831853f + m_vegGustPhase)
                         * std::cos(t * m_vegGustFreq * 4.5867253f + 1.1f);
    const float gust = 1.0f + m_vegGustStrength * gustWave;
    const float invH = 1.0f / std::max(m_baseMaxY - m_baseMinY, 1e-4f);

    const bool hasImg = !m_foliageWeightsImg.isNull() && m_foliageWeightsImg.width() > 0 && m_foliageWeightsImg.height() > 0;
    const int imgW = hasImg ? m_foliageWeightsImg.width() : 0;
    const int imgH = hasImg ? m_foliageWeightsImg.height() : 0;
    const uchar* imgBits = hasImg ? m_foliageWeightsImg.constBits() : nullptr;
    const int imgStride = hasImg ? m_foliageWeightsImg.bytesPerLine() : 0;

    const int nVerts = m_baseMesh.vertices.size();
    const PreviewVertex* src = m_baseMesh.vertices.constData();
    PreviewVertex* dst = m_mesh.vertices.data();

    for (int i = 0; i < nVerts; ++i) {
        const QVector3D& p = src[i].position;
        const QVector3D& n = src[i].normal;
        const float h = std::clamp((p.y() - m_baseMinY) * invH, 0.0f, 1.0f);

        float wSway = m_foliageSwayActive ? m_foliageSwayConst : (h * h);
        float wBranch = m_foliageBranchActive ? m_foliageBranchConst : (h * 0.65f);
        float wFlutter = m_foliageFlutterActive ? m_foliageFlutterConst : h;
        float phase = m_foliagePhaseConst;

        if (hasImg) {
            float u = src[i].uv0.x() - std::floor(src[i].uv0.x());
            float v = src[i].uv0.y() - std::floor(src[i].uv0.y());
            const int px = std::clamp(int(u * float(imgW)), 0, imgW - 1);
            const int py = std::clamp(int(v * float(imgH)), 0, imgH - 1);
            const uchar* texel = imgBits + py * imgStride + px * 4;
            if (m_foliageHasSwayTex) wSway = texel[0] * (1.0f / 255.0f);
            if (m_foliageHasBranchTex) wBranch = texel[1] * (1.0f / 255.0f);
            if (m_foliageHasFlutterTex) wFlutter = texel[2] * (1.0f / 255.0f);
            if (m_foliageHasPhaseTex) phase = texel[3] * (1.0f / 255.0f);
        }

        const float phaseRad = phase * 6.2831853f;
        const float spatial = (p.x() * 0.55f + p.z() * 0.55f);

        // 1. Primary trunk / canopy sway + gust lean + cross-wind turbulence
        const float swayPrimary = std::sin(t * swaySpeed * 1.45f + spatial) * 0.65f
                                + std::sin(t * swaySpeed * 0.67f + 0.7f) * 0.35f;
        const float swayDisp = (swayPrimary + 0.30f * gust) * gust * swayAmp * wSway;
        const float turbDisp = std::sin(t * swaySpeed * 1.93f + spatial * 1.7f + 1.4f) * m_vegTurbulence * swayAmp * wSway * 0.5f;

        // 2. Secondary branch / frond bend with slight vertical droop
        const float branchWave = std::sin(t * swaySpeed * 2.75f + phaseRad + p.y() * 1.35f);
        const float branchDisp = branchWave * gust * branchAmp * wBranch;

        // 3. High-frequency leaf-edge flutter along surface normal
        const float flutterWave = std::sin(t * flutterSpeed * 6.4f + phaseRad * 3.0f + (p.x() + p.y() + p.z()) * 4.5f) * 0.7f
                                + std::cos(t * flutterSpeed * 9.7f + phaseRad * 5.0f - p.y() * 3.2f) * 0.3f;
        const float flutterDisp = flutterWave * gust * flutterAmp * wFlutter;

        const float dx = wx * (swayDisp + branchDisp * 0.65f) + tx * (turbDisp + branchDisp * 0.45f) + n.x() * flutterDisp;
        const float dy = -std::abs(branchDisp) * 0.32f - std::abs(swayDisp) * 0.12f + n.y() * flutterDisp;
        const float dz = wz * (swayDisp + branchDisp * 0.65f) + tz * (turbDisp + branchDisp * 0.45f) + n.z() * flutterDisp;

        dst[i].position = QVector3D(p.x() + dx, p.y() + dy, p.z() + dz);
    }

    m_meshDirty = true;
    m_vkMeshDirty = true;
    m_bvhDirty = true;
    m_accumSamples = 0;
}

void PbrPreviewGL::setShape(Shape shape)
{
    m_shape = shape;
    if (shape == Shape::Plane) {
        const int subs = m_displacementTessellation ? std::max(64, m_planeSubdivisions) : m_planeSubdivisions;
        setBaseMesh(subs > 1 ? PreviewMeshes::planeGrid(m_planeOrientation, subs, m_planeAspect) : PreviewMeshes::plane(m_planeOrientation, m_planeTwoSided, m_planeAspect));
    }
    else if (shape == Shape::Cube) setBaseMesh(m_cubeBevel <= 1e-4f ? PreviewMeshes::cube() : PreviewMeshes::beveledCube(m_cubeBevel));
    else if (shape == Shape::Sphere) setBaseMesh(PreviewMeshes::sphere());
    else if (!m_mesh.isValid()) return;
    m_submesh = 0; frameObject(); update();
}

void PbrPreviewGL::setCubeBevel(float bevel)
{
    const float clamped = std::clamp(bevel, 0.0f, 1.0f);
    if (std::abs(clamped - m_cubeBevel) < 1e-5f) return;
    m_cubeBevel = clamped;
    if (m_shape == Shape::Cube) {
        setBaseMesh(m_cubeBevel <= 1e-4f ? PreviewMeshes::cube() : PreviewMeshes::beveledCube(m_cubeBevel));
        update();
    }
}

void PbrPreviewGL::setPlaneOptions(PreviewMeshes::PlaneOrientation orientation, bool twoSided)
{
    m_planeOrientation = orientation; m_planeTwoSided = twoSided;
    if (m_shape == Shape::Plane) setShape(Shape::Plane);
}

void PbrPreviewGL::setPlaneSubdivisions(int subdivisions)
{
    const int clamped = std::clamp(subdivisions, 1, 64);
    if (clamped == m_planeSubdivisions) return;
    m_planeSubdivisions = clamped;
    if (m_shape == Shape::Plane) {
        const int subs = m_displacementTessellation ? std::max(64, m_planeSubdivisions) : m_planeSubdivisions;
        setBaseMesh(subs > 1 ? PreviewMeshes::planeGrid(m_planeOrientation, subs, m_planeAspect) : PreviewMeshes::plane(m_planeOrientation, m_planeTwoSided, m_planeAspect));
        update();
    }
}

void PbrPreviewGL::setFoliageWindSimulation(bool enabled, float strength, float directionDeg)
{
    const bool wasEnabled = m_windSimEnabled;
    m_windSimEnabled = enabled;
    m_windSimStrength = std::clamp(strength, 0.0f, 5.0f);
    m_windSimDirectionDeg = std::clamp(directionDeg, -180.0f, 180.0f);
    if (m_windSimEnabled) {
        applyWindAnimation(m_previewTime);
        if (!m_animationTimer->isActive()) {
            m_lastTickMs = m_previewClock.elapsed();
            m_animationTimer->start();
        }
    } else if (wasEnabled) {
        if (m_baseMesh.isValid()) {
            m_mesh = m_baseMesh;
            m_meshDirty = true;
            m_vkMeshDirty = true;
            m_bvhDirty = true;
            m_accumSamples = 0;
        }
        setMaterial(m_document, m_textureRoot);
        return;
    }
    update();
}

bool PbrPreviewGL::loadCustomMesh(const QString& path, QString* error)
{
    PreviewMesh imported = PreviewMeshes::loadStaticMesh(path, error);
    if (!imported.isValid()) return false;
    m_shape = Shape::Custom;
    setBaseMesh(std::move(imported));
    m_submesh = 0; m_hiddenSubmeshes.clear(); m_primarySelectedSubmesh = -1; m_secondarySelectedSubmeshes.clear(); m_outlineCacheKey.clear(); m_companions.clear(); m_companionsDirty = true;
    frameObject(); update(); return true;
}

void PbrPreviewGL::setUvSet(int uvSet) { const int next=std::clamp(uvSet,0,3);if(next==m_uvSet)return;m_uvSet=next;setMaterial(m_document,m_textureRoot); }
void PbrPreviewGL::setMsaaSamples(int samples) { const int next=std::clamp(samples,1,8);if(next==m_msaaSamples)return;m_msaaSamples=next;update(); }
void PbrPreviewGL::setSurfaceStateAmounts(const QVector<float>& amounts)
{
    m_stateAmounts=amounts;
    // Animated liquid detail needs the preview clock running while a
    // ripple-capable state is active.
    bool rippleActive=false;
    for(int i=0;i<m_surfaceStates.size()&&i<m_stateAmounts.size();++i)
        if(m_surfaceStates[i].ripples&&m_stateAmounts[i]>0.0f)rippleActive=true;
    if(rippleActive&&!m_animationTimer->isActive()){m_lastTickMs=m_previewClock.elapsed();m_animationTimer->start();}
    update();
}

void PbrPreviewGL::recordShaderFailure(const char* label,const QString& log)
{
    reportShaderFailure(label,log);
    const QString entry=QStringLiteral("%1: %2").arg(QLatin1String(label),log.left(400));
    if(!m_shaderErrorLog.contains(entry)){
        if(!m_shaderErrorLog.isEmpty())m_shaderErrorLog+=QLatin1Char('\n');
        m_shaderErrorLog+=entry;
        emit shaderErrorsChanged(m_shaderErrorLog);
    }
}

void PbrPreviewGL::setTimePlayback(bool paused,float scale)
{
    m_timePaused=paused;
    m_timeScale=std::clamp(scale,0.05f,8.0f);
    m_lastTickMs=m_previewClock.elapsed();
    update();
}

void PbrPreviewGL::setTimeValue(double seconds)
{
    m_previewTime=std::max(0.0,seconds);
    m_lastTickMs=m_previewClock.elapsed();
    if (m_windSimEnabled) applyWindAnimation(m_previewTime);
    update();
}

void PbrPreviewGL::setParticleSimulation(float age,bool autoAge,float ageRate,float seed)
{
    m_particleAge=std::clamp(age,0.0f,1.0f);
    m_particleAgeAuto=autoAge;
    m_particleAgeRate=std::clamp(ageRate,0.01f,10.0f);
    m_particleSeed=std::clamp(seed,0.0f,1.0f);
    update();
}
void PbrPreviewGL::setLandscapeLayer(int layer){const int next=std::clamp(layer,0,15);if(next==m_landscapeLayer)return;m_landscapeLayer=next;setMaterial(m_document,m_textureRoot);}
void PbrPreviewGL::setSubmesh(int index, bool all) { m_submesh = std::clamp(index, 0, std::max(0, int(m_mesh.submeshes.size()) - 1)); m_applyAllSubmeshes = all; update(); }

static QString detectFallout4DataDir()
{
    static bool checked = false;
    static QString cached;
    if (checked) return cached;
    checked = true;
#ifdef Q_OS_WIN
    const QStringList regKeys{
        QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\Bethesda Softworks\\Fallout4"),
        QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Bethesda Softworks\\Fallout4")
    };
    for (const QString& key : regKeys) {
        const QString p = QSettings(key, QSettings::NativeFormat).value(QStringLiteral("Installed Path")).toString().trimmed();
        if (!p.isEmpty()) {
            const QString dataDir = QDir::cleanPath(QDir(p).filePath(QStringLiteral("Data")));
            if (QDir(dataDir).exists()) {
                cached = dataDir;
                break;
            }
        }
    }
#endif
    return cached;
}

static QStringList collectSourceMaterialRoots(const QString& anchorPath)
{
    QStringList searchRoots;
    auto pushRoot = [&](const QString& rawDir, bool includeSubdirs) {
        const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(rawDir.trimmed()));
        if (clean.isEmpty() || !QDir(clean).exists()) return;
        QDir d(clean);
        if (d.dirName().compare(QStringLiteral("Textures"), Qt::CaseInsensitive) == 0
            || d.dirName().compare(QStringLiteral("Meshes"), Qt::CaseInsensitive) == 0
            || d.dirName().compare(QStringLiteral("Materials"), Qt::CaseInsensitive) == 0) {
            d.cdUp();
        }
        const QString rootPath = QDir::cleanPath(d.absolutePath());
        if (!searchRoots.contains(rootPath, Qt::CaseInsensitive))
            searchRoots.append(rootPath);
        if (includeSubdirs) {
            for (const QFileInfo& sub : d.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const QString sp = QDir::cleanPath(sub.absoluteFilePath());
                if (!searchRoots.contains(sp, Qt::CaseInsensitive))
                    searchRoots.append(sp);
            }
        }
    };
    if (!anchorPath.isEmpty() && !anchorPath.startsWith(QStringLiteral("ba2://"))) {
        QDir md = QFileInfo(anchorPath).absoluteDir();
        if (!searchRoots.contains(md.absolutePath(), Qt::CaseInsensitive))
            searchRoots.append(md.absolutePath());
        for (int up = 0; up < 6 && md.exists(); ++up) {
            if (md.dirName().compare(QStringLiteral("Meshes"), Qt::CaseInsensitive) == 0
                || md.dirName().compare(QStringLiteral("Materials"), Qt::CaseInsensitive) == 0) {
                QDir parent = md;
                if (parent.cdUp()) pushRoot(parent.absolutePath(), false);
                break;
            }
            if (!md.cdUp()) break;
        }
    }
    QSettings settings;
    for (const QString& modDir : settings.value(QStringLiteral("TextureSources/modFolders")).toStringList())
        pushRoot(modDir, false);
    for (const QString& wsDir : settings.value(QStringLiteral("Browser/workspaceFolders")).toStringList())
        pushRoot(wsDir, true);
    const QString legacyWs = settings.value(QStringLiteral("Browser/rootFolder")).toString();
    if (!legacyWs.isEmpty()) pushRoot(legacyWs, true);
    QString gameData = settings.value(QStringLiteral("TextureSources/fallout4Textures")).toString().trimmed();
    if (gameData.isEmpty()) gameData = detectFallout4DataDir();
    if (!gameData.isEmpty()) pushRoot(gameData, false);
    return searchRoots;
}

static QStringList collectSourceMaterialArchives()
{
    QStringList archives;
    QSettings settings;
    for (const QString& a : settings.value(QStringLiteral("TextureSources/archives")).toStringList()) {
        const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(a.trimmed()));
        if (!clean.isEmpty() && QFileInfo::exists(clean) && !archives.contains(clean, Qt::CaseInsensitive))
            archives.append(clean);
    }
    QString gameData = settings.value(QStringLiteral("TextureSources/fallout4Textures")).toString().trimmed();
    if (gameData.isEmpty()) gameData = detectFallout4DataDir();
    if (!gameData.isEmpty() && QDir(gameData).exists()) {
        QDir gd(gameData);
        if (gd.dirName().compare(QStringLiteral("Textures"), Qt::CaseInsensitive) == 0
            || gd.dirName().compare(QStringLiteral("Materials"), Qt::CaseInsensitive) == 0) {
            gd.cdUp();
        }
        for (const QFileInfo& fi : gd.entryInfoList({QStringLiteral("*Materials*.ba2"), QStringLiteral("* - Main.ba2")}, QDir::Files, QDir::Name)) {
            const QString clean = QDir::cleanPath(fi.absoluteFilePath());
            if (!archives.contains(clean, Qt::CaseInsensitive))
                archives.append(clean);
        }
    }
    return archives;
}

static bool loadBgsmBytes(const QString& pathSpec, QByteArray* outBytes, const QString& anchorPath = QString())
{
    if (!outBytes) return false;
    if (pathSpec.startsWith(QStringLiteral("ba2://"))) {
        const QString body = pathSpec.mid(6);
        const int sep = body.indexOf(QLatin1Char('|'));
        if (sep <= 0) return false;
        *outBytes = TextureArchive::extract(body.left(sep), body.mid(sep + 1));
        return !outBytes->isEmpty();
    }
    if (QFileInfo::exists(pathSpec)) {
        QFile f(pathSpec);
        if (f.open(QIODevice::ReadOnly)) { *outBytes = f.readAll(); return !outBytes->isEmpty(); }
    }
    // Resolve relative material path (e.g. from sRootMaterialPath) across loose Sources & BA2s
    QString rel = QDir::fromNativeSeparators(pathSpec.trimmed());
    if (rel.isEmpty()) return false;
    QString relNoMat = rel;
    if (relNoMat.startsWith(QStringLiteral("materials/"), Qt::CaseInsensitive))
        relNoMat.remove(0, 10);
    for (const QString& root : collectSourceMaterialRoots(anchorPath)) {
        const QString cand = QDir::cleanPath(QDir(root).filePath(QStringLiteral("Materials/") + relNoMat));
        if (QFileInfo::exists(cand)) {
            QFile f(cand);
            if (f.open(QIODevice::ReadOnly)) { *outBytes = f.readAll(); return !outBytes->isEmpty(); }
        }
    }
    const QString archEntry = QStringLiteral("materials/") + relNoMat;
    for (const QString& ba2 : collectSourceMaterialArchives()) {
        if (TextureArchive::contains(ba2, archEntry)) {
            *outBytes = TextureArchive::extract(ba2, archEntry);
            if (!outBytes->isEmpty()) return true;
        }
    }
    return false;
}

PbrPreviewGL::CompanionMaterial PbrPreviewGL::makeCompanionMaterial(const QString& pbrmPath, const QString& defaultTextureRoot)
{
    CompanionMaterial companion;
    companion.pbrmPath = pbrmPath;

    // Native Fallout 4 .bgsm / .bgem fallback rendering using FO4's lighting formula
    const bool isBgsmOrBgem = pbrmPath.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive)
        || pbrmPath.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)
        || pbrmPath.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
        || pbrmPath.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive);
    if (isBgsmOrBgem) {
        QByteArray rawBytes;
        if (!loadBgsmBytes(pbrmPath, &rawBytes, pbrmPath)) {
            companion.error = QStringLiteral("Could not load %1").arg(pbrmPath);
            return companion;
        }
        Bgsm::Material mat;
        if (!Bgsm::read(rawBytes, &mat, &companion.error))
            return companion;
        Bgsm::resolveRootChain(&mat, [&](const QString& refPath, QByteArray* data) {
            return loadBgsmBytes(refPath, data, pbrmPath);
        });

        QString texRoot = defaultTextureRoot;
        if (!pbrmPath.startsWith(QStringLiteral("ba2://"))) {
            QDir dir = QFileInfo(pbrmPath).absoluteDir();
            for (int up = 0; up < 6 && dir.exists(); ++up) {
                if (dir.dirName().compare(QLatin1String("Materials"), Qt::CaseInsensitive) == 0) {
                    QDir parent = dir;
                    if (parent.cdUp() && parent.exists(QStringLiteral("Textures"))) {
                        texRoot = QDir::cleanPath(parent.filePath(QStringLiteral("Textures")));
                        break;
                    }
                }
                if (!dir.cdUp()) break;
            }
        }

        const QString baseTexPath = (mat.kind == Bgsm::Kind::Bgem) ? mat.baseTexture : mat.diffuseTexture;
        if (!baseTexPath.isEmpty()) {
            companion.baseImage = TextureImage::load(baseTexPath, texRoot);
            if (companion.baseImage.isNull())
                companion.baseImage = missingTextureCheckerboard();
        }
        if (!mat.normalTexture.isEmpty()) companion.normalImage = TextureImage::load(mat.normalTexture, texRoot);
        if (mat.kind == Bgsm::Kind::Bgsm && mat.glowmap && !mat.glowTexture.isEmpty())
            companion.emissiveImage = TextureImage::load(mat.glowTexture, texRoot);
        if (mat.environmentMapping && !mat.envmapTexture.isEmpty()) {
            const QVector<QImage> faces = TextureImage::loadCubemapFaces(mat.envmapTexture, texRoot);
            if (faces.size() == 6 && !faces.front().isNull())
                companion.envCubeFaces = faces;
        }
        companion.specularColor = mat.specularColor;
        companion.iblIntensity = mat.environmentMapping
            ? std::clamp(mat.environmentMappingMaskScale, 0.25f, 3.0f) : 1.0f;

        // Convert Fallout 4 _s.dds (R = smoothness, G = specular mask) to OpenPBR RMAOS via FO4's Blinn-Phong -> GGX formula
        auto fo4SmoothToRough = [](float smooth) -> float {
            const float s = std::clamp(smooth, 0.0f, 1.0f);
            const float blinnExp = std::exp2(s * 10.0f); // FO4 range 1..1024
            return std::clamp(std::sqrt(2.0f / (blinnExp + 2.0f)), 0.04f, 1.0f);
        };

        if (mat.kind == Bgsm::Kind::Bgsm && !mat.smoothSpecTexture.isEmpty()) {
            const QImage sImg = TextureImage::load(mat.smoothSpecTexture, texRoot);
            if (!sImg.isNull()) {
                const QImage src = sImg.convertToFormat(QImage::Format_RGBA8888);
                QImage rmaos(src.size(), QImage::Format_RGBA8888);
                const float smoothMul = std::clamp(mat.smoothness, 0.0f, 1.0f);
                const float specMul = mat.specularEnabled ? std::clamp(mat.specularMult, 0.0f, 2.0f) : 0.0f;
                const float specColLuma = 0.2126f * mat.specularColor.x() + 0.7152f * mat.specularColor.y() + 0.0722f * mat.specularColor.z();
                const float effSpecScale = std::clamp(specMul * std::max(0.0f, specColLuma), 0.0f, 1.0f);
                for (int y = 0; y < src.height(); ++y) {
                    const uchar* sp = src.constScanLine(y);
                    uchar* dp = rmaos.scanLine(y);
                    for (int x = 0; x < src.width(); ++x) {
                        const float sVal = (float(sp[x * 4 + 0]) / 255.0f) * smoothMul;
                        const float gVal = (float(sp[x * 4 + 1]) / 255.0f) * effSpecScale;
                        const float envMetal = (mat.environmentMapping && mat.environmentMappingMaskScale > 0.5f)
                            ? std::clamp((float(sp[x * 4 + 1]) / 255.0f) * std::clamp(mat.environmentMappingMaskScale * 0.65f, 0.0f, 1.0f), 0.0f, 1.0f)
                            : 0.0f;
                        dp[x * 4 + 0] = uchar(std::clamp(int(std::lround(fo4SmoothToRough(sVal) * 255.0f)), 0, 255));
                        dp[x * 4 + 1] = uchar(std::clamp(int(std::lround(envMetal * 255.0f)), 0, 255));
                        dp[x * 4 + 2] = 255u; // AO = 1.0
                        dp[x * 4 + 3] = uchar(std::clamp(int(std::lround(std::clamp(gVal, 0.0f, 1.0f) * 255.0f)), 0, 255));
                    }
                }
                companion.rmaosImage = std::move(rmaos);
            }
        }

        companion.hasBase = !companion.baseImage.isNull();
        companion.hasNormal = !companion.normalImage.isNull();
        companion.hasRmaos = !companion.rmaosImage.isNull();
        companion.hasEmissive = !companion.emissiveImage.isNull();
        companion.overrideBaseColor = !companion.hasBase;
        companion.overrideNormal = !companion.hasNormal;
        companion.normalStrength = 1.0f;
        companion.normalSpace = mat.modelSpaceNormals ? 1 : 0;
        companion.roughness = fo4SmoothToRough(mat.smoothness);
        companion.metallic = 0.0f;
        companion.ao = 1.0f;
        companion.specularWeight = mat.specularEnabled ? std::clamp(mat.specularMult, 0.0f, 1.0f) : 0.0f;
        companion.useRoughness = companion.hasRmaos;
        companion.useMetallic = companion.hasRmaos && mat.environmentMapping && mat.environmentMappingMaskScale > 0.5f;
        companion.useAo = false;
        companion.useSpecularWeight = companion.hasRmaos;

        if (mat.kind == Bgsm::Kind::Bgem) {
            companion.tint = mat.baseColor;
            companion.colorScale = std::max(0.0f, mat.baseColorScale);
            if (!mat.effectLightingEnabled) {
                companion.emissiveImage = companion.baseImage;
                companion.hasEmissive = companion.hasBase;
                companion.emissiveColor = mat.baseColor;
                companion.emissiveIntensity = std::max(0.0f, mat.baseColorScale) * 0.65f;
                companion.overrideEmissiveColor = !companion.hasEmissive;
                companion.overrideEmissiveMask = true;
            }
        } else if (mat.emitEnabled) {
            companion.emissiveColor = mat.emittanceColor;
            companion.emissiveIntensity = std::max(0.0f, mat.emittanceMult);
            companion.overrideEmissiveColor = !companion.hasEmissive;
            companion.overrideEmissiveMask = true;
        }

        const bool usesAlpha = mat.alphaTest || mat.blendMode != Bgsm::AlphaBlendMode::None;
        companion.overrideOpacity = !(companion.hasBase && usesAlpha);
        companion.opacity = 1.0f;
        companion.globalOpacity = std::clamp(mat.alpha, 0.0f, 1.0f);
        companion.alphaThreshold = float(mat.alphaTestRef) / 255.0f;
        if (mat.alphaTest) companion.compositionMode = 1;
        else if (mat.blendMode == Bgsm::AlphaBlendMode::Standard) companion.compositionMode = 2;
        else if (mat.blendMode == Bgsm::AlphaBlendMode::Additive) companion.compositionMode = 4;
        else if (mat.blendMode == Bgsm::AlphaBlendMode::Multiplicative) companion.compositionMode = 5;
        else companion.compositionMode = 0;

        companion.twoSided = mat.twoSided;
        companion.uvTransform = QVector4D(mat.uScale, mat.vScale, mat.uOffset, mat.vOffset);
        return companion;
    }

    Pbr::MaterialDocument document;
    bool loaded = false;
    if (pbrmPath.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) {
        loaded = TexturePacker::loadSourceFile(pbrmPath, &document, nullptr, &companion.error);
    } else {
        loaded = document.load(pbrmPath, &companion.error);
    }
    if (!loaded) {
        companion.baseImage = missingTextureCheckerboard();
        companion.hasBase = true;
        companion.overrideBaseColor = false;
        return companion;
    }
    QString texRoot = defaultTextureRoot;
    {
        QDir dir = QFileInfo(pbrmPath).absoluteDir();
        for (int up = 0; up < 6 && dir.exists(); ++up) {
            if (dir.dirName().compare(QLatin1String("Materials"), Qt::CaseInsensitive) == 0) {
                QDir parent = dir;
                if (parent.cdUp() && parent.exists(QStringLiteral("Textures"))) {
                    texRoot = QDir::cleanPath(parent.filePath(QStringLiteral("Textures")));
                    break;
                }
            }
            if (!dir.cdUp()) break;
        }
    }
    const auto base = document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryBaseColor"));
    const auto normal = document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"));
    const auto rmaos = document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryRmaos"));
    const auto emissive = document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryEmissive"));
    companion.baseImage = loadTexture(base, texRoot);
    if (!base.path.trimmed().isEmpty() && companion.baseImage.isNull()
        && !boolValue(base.values, QStringLiteral("base_color_override"), false)) {
        companion.baseImage = missingTextureCheckerboard();
    }
    companion.normalImage = loadTexture(normal, texRoot);
    companion.rmaosImage = loadTexture(rmaos, texRoot);
    companion.emissiveImage = loadTexture(emissive, texRoot);
    companion.hasBase = !companion.baseImage.isNull();
    companion.hasNormal = !companion.normalImage.isNull();
    companion.hasRmaos = !companion.rmaosImage.isNull();
    companion.hasEmissive = !companion.emissiveImage.isNull();
    companion.baseFallback = jsonColor(base.values, QStringLiteral("base_color"), QStringLiteral("#FFFFFF"));
    {
        const QVector3D rawTint = jsonColor(base.values, QStringLiteral("base_color_tint"), QStringLiteral("#FFFFFF"));
        const float ta = std::clamp(numberValue(base.values, QStringLiteral("base_color_tint_amount"), 1.0f), 0.0f, 1.0f);
        companion.tint = QVector3D(1.0f, 1.0f, 1.0f) * (1.0f - ta) + rawTint * ta;
    }
    companion.opacity = numberValue(base.values, QStringLiteral("geometry_opacity"), 1.0f);
    companion.colorScale = numberValue(base.values, QStringLiteral("base_weight"), 1.0f);
    auto compHasSwap = [](const Pbr::TextureSlotState& st, const char* swapKey) -> bool {
        const QJsonValue v = st.values.value(QLatin1String(swapKey));
        return v.isObject() && !v.toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
    };
    const bool compBasePacked = !base.path.trimmed().isEmpty();
    const bool compHasBaseCol = companion.hasBase && compBasePacked;
    const bool compHasOp = companion.hasBase && (compBasePacked || compHasSwap(base, "swapA"));
    companion.overrideBaseColor = !compHasBaseCol || boolValue(base.values, QStringLiteral("base_color_override"), !compHasBaseCol);
    companion.overrideOpacity = !compHasOp || boolValue(base.values, QStringLiteral("geometry_opacity_override"), !compHasOp);
    companion.normalFallback = jsonColor(normal.values, QStringLiteral("geometry_normal"), QStringLiteral("#8080FF"));
    companion.overrideNormal = boolValue(normal.values, QStringLiteral("geometry_normal_override"), !companion.hasNormal);
    companion.normalStrength = numberValue(normal.values, QStringLiteral("geometry_normal_strength"), 1.0f);
    companion.roughness = numberValue(rmaos.values, QStringLiteral("specular_roughness"), .5f);
    companion.metallic = numberValue(rmaos.values, QStringLiteral("base_metalness"), 0.0f);
    companion.ao = numberValue(rmaos.values, QStringLiteral("ambient_occlusion"), 1.0f);
    companion.specularWeight = numberValue(rmaos.values, QStringLiteral("specular_weight"), 1.0f);
    const bool compRmaosPacked = !rmaos.path.trimmed().isEmpty();
    const bool compHasR = companion.hasRmaos && (compRmaosPacked || compHasSwap(rmaos, "swapR"));
    const bool compHasM = companion.hasRmaos && (compRmaosPacked || compHasSwap(rmaos, "swapG"));
    const bool compHasAo = companion.hasRmaos && (compRmaosPacked || compHasSwap(rmaos, "swapB"));
    const bool compHasSw = companion.hasRmaos && (compRmaosPacked || compHasSwap(rmaos, "swapA"));
    companion.useRoughness = compHasR && !boolValue(rmaos.values, QStringLiteral("specular_roughness_override"), !compHasR);
    companion.useMetallic = compHasM && !boolValue(rmaos.values, QStringLiteral("base_metalness_override"), !compHasM);
    companion.useAo = compHasAo && !boolValue(rmaos.values, QStringLiteral("ambient_occlusion_override"), !compHasAo);
    companion.useSpecularWeight = compHasSw && !boolValue(rmaos.values, QStringLiteral("specular_weight_override"), !compHasSw);
    companion.emissiveColor = jsonColor(emissive.values, QStringLiteral("emission_color"), QStringLiteral("#FFFFFF"));
    const bool compEmPacked = !emissive.path.trimmed().isEmpty();
    const bool compHasEmCol = companion.hasEmissive && compEmPacked;
    const bool compHasEmMask = companion.hasEmissive && (compEmPacked || compHasSwap(emissive, "swapA"));
    companion.overrideEmissiveColor = !compHasEmCol || boolValue(emissive.values, QStringLiteral("emission_alpha_tint_mask"), false)
        || boolValue(emissive.values, QStringLiteral("emission_color_override"), !compHasEmCol);
    companion.overrideEmissiveMask = !compHasEmMask || boolValue(emissive.values, QStringLiteral("emission_mask_override"), !compHasEmMask);
    companion.emissiveMask = numberValue(emissive.values, QStringLiteral("emission_mask"), 1.0f);
    companion.emissiveIntensity = numberValue(emissive.values, QStringLiteral("emission_luminance"), 0.0f) / 100.0f;
    companion.uvTransform = QVector4D(
        float(document.setting(QStringLiteral("UV0"), QStringLiteral("scaleU"), 1.0).toDouble()),
        float(document.setting(QStringLiteral("UV0"), QStringLiteral("scaleV"), 1.0).toDouble()),
        float(document.setting(QStringLiteral("UV0"), QStringLiteral("offsetU"), 0.0).toDouble()),
        float(document.setting(QStringLiteral("UV0"), QStringLiteral("offsetV"), 0.0).toDouble()));
    companion.uvRotation = float(document.setting(QStringLiteral("UV0"), QStringLiteral("rotation"), 0.0).toDouble());
    const QString address = document.setting(QStringLiteral("UV0"), QStringLiteral("address"), QStringLiteral("Wrap / Wrap")).toString();
    companion.uvAddress = address == QStringLiteral("Clamp / Clamp") ? 1 : (address == QStringLiteral("Mirror / Mirror") ? 2 : 0);
    companion.uvAnimation = QVector4D(
        float(document.setting(QStringLiteral("UV0/Animation"), QStringLiteral("scrollU"), 0.0).toDouble()),
        float(document.setting(QStringLiteral("UV0/Animation"), QStringLiteral("scrollV"), 0.0).toDouble()),
        float(document.setting(QStringLiteral("UV0/Animation"), QStringLiteral("rotationSpeed"), 0.0).toDouble()),
        float(document.setting(QStringLiteral("UV0/Animation"), QStringLiteral("phase"), 0.0).toDouble()));
    const QString composition = document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString();
    companion.compositionMode = composition == QStringLiteral("Alpha Test") ? 1
        : composition == QStringLiteral("Alpha Blend") ? 2
        : composition == QStringLiteral("Premultiplied") ? 3
        : composition == QStringLiteral("Additive") ? 4
        : composition == QStringLiteral("Multiply") ? 5
        : composition == QStringLiteral("Physical Transmission") ? 6
        : composition == QStringLiteral("Dedicated Water Pass") ? 7 : 0;
    companion.globalOpacity = float(document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("alpha"), 1.0).toDouble());
    companion.alphaThreshold = float(document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold"), .5).toDouble());
    const QString alphaSource = document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("alphaSource"), QStringLiteral("Base Color A")).toString();
    // Companions never bind a particle gradient, so gradient-driven alpha
    // falls back to the base color channel.
    companion.alphaSource = alphaSource == QStringLiteral("Constant") ? 3 : 0;
    companion.twoSided = document.setting(QStringLiteral("Shading/Core"), QStringLiteral("twoSided"),
        document.thinWalled() || document.shaderMode() == Pbr::ShaderMode::HairSurface).toBool();
    const QString normalSpace = document.setting(QStringLiteral("Shading/Core"), QStringLiteral("normalSpace"), QStringLiteral("Tangent")).toString();
    companion.normalSpace = normalSpace == QStringLiteral("Model") ? 1 : (normalSpace == QStringLiteral("World") ? 2 : 0);
    companion.globalNormalStrength = float(document.setting(QStringLiteral("Shading/Core"), QStringLiteral("normalStrength"), 1.0).toDouble());
    companion.iblIntensity = float(document.setting(QStringLiteral("Environment"), QStringLiteral("intensity"), 1.0).toDouble());
    companion.diffuseScale = float(document.setting(QStringLiteral("Environment"), QStringLiteral("diffuse"), 1.0).toDouble());
    companion.specularScale = float(document.setting(QStringLiteral("Environment"), QStringLiteral("specular"), 1.0).toDouble());
    companion.environmentYaw = float(document.setting(QStringLiteral("Environment"), QStringLiteral("rotation"), 0.0).toDouble());
    return companion;
}

void PbrPreviewGL::setCompanionMaterials(const QVector<QPair<QString, QString>>& assignments)
{
    // Keep already-loaded companion materials resident in their GPU slots so
    // switching PBR <-> Legacy (or clicking Outliner variants) is instant.
    for (auto& c : m_companions)
        c.submeshes.clear();

    auto buildCacheKey = [](const QString& pathSpec) -> QString {
        if (pathSpec.startsWith(QStringLiteral("ba2://")))
            return pathSpec.toLower();
        const QFileInfo fi(pathSpec);
        return pathSpec.toLower() + QLatin1Char('|')
            + QString::number(fi.lastModified().toMSecsSinceEpoch())
            + QLatin1Char('|') + QString::number(fi.size());
    };

    struct PendingCompanion {
        int submeshIndex;
        QString pathSpec;
        QString cacheKey;
    };
    QVector<PendingCompanion> pending;
    bool anyChanged = false;
    for (const auto& assignment : assignments) {
        if (assignment.second.isEmpty()) continue;
        int submeshIndex = -1;
        for (int i = 0; i < m_mesh.submeshes.size(); ++i)
            if (m_mesh.submeshes[i].name == assignment.first) { submeshIndex = i; break; }
        if (submeshIndex < 0) continue;

        const QString key = buildCacheKey(assignment.second);
        int companionIndex = -1;
        for (int c = 0; c < int(m_companions.size()); ++c) {
            if (m_companions[c].cacheKey == key) { companionIndex = c; break; }
        }
        if (companionIndex >= 0) {
            m_companions[companionIndex].submeshes.append(submeshIndex);
        } else {
            pending.append({submeshIndex, assignment.second, key});
        }
    }

    auto installCompanion = [this](CompanionMaterial&& loaded, int submeshIndex) {
        int targetSlot = -1;
        for (int c = 0; c < int(m_companions.size()); ++c) {
            if (m_companions[c].pbrmPath.compare(loaded.pbrmPath, Qt::CaseInsensitive) == 0) {
                targetSlot = c;
                break;
            }
        }
        int companionIndex = -1;
        if (targetSlot >= 0) {
            QVector<int> prevSubmeshes = std::move(m_companions[targetSlot].submeshes);
            m_companions[targetSlot] = std::move(loaded);
            m_companions[targetSlot].submeshes = std::move(prevSubmeshes);
            companionIndex = targetSlot;
        } else if (int(m_companions.size()) < 32) {
            companionIndex = int(m_companions.size());
            m_companions.push_back(std::move(loaded));
        } else {
            for (int c = 0; c < int(m_companions.size()); ++c) {
                if (m_companions[c].submeshes.isEmpty()) { targetSlot = c; break; }
            }
            if (targetSlot < 0) targetSlot = 0;
            m_companions[targetSlot] = std::move(loaded);
            companionIndex = targetSlot;
        }
        if (!m_companions[companionIndex].submeshes.contains(submeshIndex))
            m_companions[companionIndex].submeshes.append(submeshIndex);
    };

    const int gen = ++m_companionGen;
    if (!pending.isEmpty()) {
        if (m_syncTextureLoading) {
            for (const auto& item : pending) {
                CompanionMaterial loaded = makeCompanionMaterial(item.pathSpec, m_textureRoot);
                loaded.cacheKey = item.cacheKey;
                installCompanion(std::move(loaded), item.submeshIndex);
                anyChanged = true;
            }
        } else {
            // Decode uncached submesh companion materials in parallel off the GUI thread
            // so launch and mesh/variant switches stay instantaneous and responsive.
            QPointer<PbrPreviewGL> self(this);
            const QString texRootSnap = m_textureRoot;
            QThreadPool::globalInstance()->start([self, gen, pending, texRootSnap]() {
                std::vector<std::future<CompanionMaterial>> futs;
                futs.reserve(size_t(pending.size()));
                for (const auto& item : pending) {
                    futs.push_back(std::async(std::launch::async, [path = item.pathSpec, key = item.cacheKey, texRootSnap]() {
                        CompanionMaterial m = makeCompanionMaterial(path, texRootSnap);
                        m.cacheKey = key;
                        return m;
                    }));
                }
                auto results = std::make_shared<std::vector<std::pair<int, CompanionMaterial>>>();
                results->reserve(size_t(pending.size()));
                for (int i = 0; i < pending.size(); ++i)
                    results->push_back({pending[i].submeshIndex, futs[size_t(i)].get()});
                if (QCoreApplication* app = QCoreApplication::instance()) {
                    QMetaObject::invokeMethod(app, [self, gen, results]() {
                        if (!self || self->m_companionGen != gen) return;
                        for (auto& [subIdx, loaded] : *results) {
                        int targetSlot = -1;
                        for (int c = 0; c < int(self->m_companions.size()); ++c) {
                            if (self->m_companions[c].pbrmPath.compare(loaded.pbrmPath, Qt::CaseInsensitive) == 0) {
                                targetSlot = c;
                                break;
                            }
                        }
                        int companionIndex = -1;
                        if (targetSlot >= 0) {
                            self->m_companions[targetSlot] = std::move(loaded);
                            companionIndex = targetSlot;
                        } else if (int(self->m_companions.size()) < 32) {
                            companionIndex = int(self->m_companions.size());
                            self->m_companions.push_back(std::move(loaded));
                        } else {
                            for (int c = 0; c < int(self->m_companions.size()); ++c) {
                                if (self->m_companions[c].submeshes.isEmpty()) { targetSlot = c; break; }
                            }
                            if (targetSlot < 0) targetSlot = 0;
                            self->m_companions[targetSlot] = std::move(loaded);
                            companionIndex = targetSlot;
                        }
                        self->m_companions[companionIndex].submeshes.append(subIdx);
                    }
                    self->m_companionsDirty = true;
                    self->update();
                }, Qt::QueuedConnection);
                }
            });
        }
    }
    if (anyChanged) m_companionsDirty = true;
    update();
}

void PbrPreviewGL::updateLiveLegacyMaterial(const QString& pathSpec, const Bgsm::Material& mat)
{
    int targetSlot = -1;
    for (int c = 0; c < int(m_companions.size()); ++c) {
        if (m_companions[c].pbrmPath.compare(pathSpec, Qt::CaseInsensitive) == 0) {
            targetSlot = c;
            break;
        }
    }
    if (targetSlot < 0) return;

    auto& existing = m_companions[targetSlot];
    const QVector<int> keepSubmeshes = existing.submeshes;

    QString texRoot = m_textureRoot;
    if (!pathSpec.startsWith(QStringLiteral("ba2://"))) {
        QDir dir = QFileInfo(pathSpec).absoluteDir();
        for (int up = 0; up < 6 && dir.exists(); ++up) {
            if (dir.dirName().compare(QLatin1String("Materials"), Qt::CaseInsensitive) == 0) {
                QDir parent = dir;
                if (parent.cdUp() && parent.exists(QStringLiteral("Textures"))) {
                    texRoot = QDir::cleanPath(parent.filePath(QStringLiteral("Textures")));
                    break;
                }
            }
            if (!dir.cdUp()) break;
        }
    }

    auto fo4SmoothToRough = [](float smooth) -> float {
        const float s = std::clamp(smooth, 0.0f, 1.0f);
        const float blinnExp = std::exp2(s * 10.0f);
        return std::clamp(std::sqrt(2.0f / (blinnExp + 2.0f)), 0.04f, 1.0f);
    };

    const QString baseTexPath = (mat.kind == Bgsm::Kind::Bgem) ? mat.baseTexture : mat.diffuseTexture;
    const QString texSig = QStringLiteral("live|%1|%2|%3|%4|%5|%6|%7|%8|%9")
        .arg(baseTexPath, mat.normalTexture, mat.smoothSpecTexture, mat.glowTexture, mat.envmapTexture)
        .arg(mat.smoothness, 0, 'f', 3).arg(mat.specularMult, 0, 'f', 3)
        .arg(mat.environmentMapping ? mat.environmentMappingMaskScale : -1.0f, 0, 'f', 3)
        .arg(mat.specularEnabled ? 1 : 0);

    // Only reload/repack textures when texture paths or _s packing multipliers changed.
    if (existing.cacheKey != texSig) {
        existing.baseImage = {};
        if (!baseTexPath.isEmpty()) {
            existing.baseImage = TextureImage::load(baseTexPath, texRoot);
            if (existing.baseImage.isNull()) existing.baseImage = missingTextureCheckerboard();
        }
        existing.normalImage = !mat.normalTexture.isEmpty() ? TextureImage::load(mat.normalTexture, texRoot) : QImage{};
        existing.emissiveImage = (mat.kind == Bgsm::Kind::Bgsm && mat.glowmap && !mat.glowTexture.isEmpty())
            ? TextureImage::load(mat.glowTexture, texRoot) : QImage{};
        existing.envCubeFaces.clear();
        if (mat.environmentMapping && !mat.envmapTexture.isEmpty()) {
            const QVector<QImage> faces = TextureImage::loadCubemapFaces(mat.envmapTexture, texRoot);
            if (faces.size() == 6 && !faces.front().isNull()) existing.envCubeFaces = faces;
        }
        existing.rmaosImage = {};
        if (mat.kind == Bgsm::Kind::Bgsm && !mat.smoothSpecTexture.isEmpty()) {
            const QImage sImg = TextureImage::load(mat.smoothSpecTexture, texRoot);
            if (!sImg.isNull()) {
                const QImage src = sImg.convertToFormat(QImage::Format_RGBA8888);
                QImage rmaos(src.size(), QImage::Format_RGBA8888);
                const float smoothMul = std::clamp(mat.smoothness, 0.0f, 1.0f);
                const float specMul = mat.specularEnabled ? std::clamp(mat.specularMult, 0.0f, 2.0f) : 0.0f;
                const float specColLuma = 0.2126f * mat.specularColor.x() + 0.7152f * mat.specularColor.y() + 0.0722f * mat.specularColor.z();
                const float effSpecScale = std::clamp(specMul * std::max(0.0f, specColLuma), 0.0f, 1.0f);
                for (int y = 0; y < src.height(); ++y) {
                    const uchar* sp = src.constScanLine(y);
                    uchar* dp = rmaos.scanLine(y);
                    for (int x = 0; x < src.width(); ++x) {
                        const float sVal = (float(sp[x * 4 + 0]) / 255.0f) * smoothMul;
                        const float gVal = (float(sp[x * 4 + 1]) / 255.0f) * effSpecScale;
                        const float envMetal = (mat.environmentMapping && mat.environmentMappingMaskScale > 0.5f)
                            ? std::clamp((float(sp[x * 4 + 1]) / 255.0f) * std::clamp(mat.environmentMappingMaskScale * 0.65f, 0.0f, 1.0f), 0.0f, 1.0f)
                            : 0.0f;
                        dp[x * 4 + 0] = uchar(std::clamp(int(std::lround(fo4SmoothToRough(sVal) * 255.0f)), 0, 255));
                        dp[x * 4 + 1] = uchar(std::clamp(int(std::lround(envMetal * 255.0f)), 0, 255));
                        dp[x * 4 + 2] = 255u;
                        dp[x * 4 + 3] = uchar(std::clamp(int(std::lround(std::clamp(gVal, 0.0f, 1.0f) * 255.0f)), 0, 255));
                    }
                }
                existing.rmaosImage = std::move(rmaos);
            }
        }
        existing.cacheKey = texSig;
    }

    existing.submeshes = keepSubmeshes;
    existing.hasBase = !existing.baseImage.isNull();
    existing.hasNormal = !existing.normalImage.isNull();
    existing.hasRmaos = !existing.rmaosImage.isNull();
    existing.hasEmissive = !existing.emissiveImage.isNull();
    existing.overrideBaseColor = !existing.hasBase;
    existing.overrideNormal = !existing.hasNormal;
    existing.normalStrength = 1.0f;
    existing.normalSpace = mat.modelSpaceNormals ? 1 : 0;
    existing.roughness = fo4SmoothToRough(mat.smoothness);
    existing.metallic = 0.0f;
    existing.ao = 1.0f;
    existing.specularWeight = mat.specularEnabled ? std::clamp(mat.specularMult, 0.0f, 1.0f) : 0.0f;
    existing.specularColor = mat.specularColor;
    existing.iblIntensity = mat.environmentMapping ? std::clamp(mat.environmentMappingMaskScale, 0.25f, 3.0f) : 1.0f;
    existing.useRoughness = existing.hasRmaos;
    existing.useMetallic = existing.hasRmaos && mat.environmentMapping && mat.environmentMappingMaskScale > 0.5f;
    existing.useAo = false;
    existing.useSpecularWeight = existing.hasRmaos;
    existing.tint = QVector3D(1.0f, 1.0f, 1.0f);
    existing.colorScale = 1.0f;
    existing.emissiveIntensity = 0.0f;
    existing.overrideEmissiveColor = true;
    existing.overrideEmissiveMask = true;

    if (mat.kind == Bgsm::Kind::Bgem) {
        existing.tint = mat.baseColor;
        existing.colorScale = std::max(0.0f, mat.baseColorScale);
        if (!mat.effectLightingEnabled) {
            existing.emissiveImage = existing.baseImage;
            existing.hasEmissive = existing.hasBase;
            existing.emissiveColor = mat.baseColor;
            existing.emissiveIntensity = std::max(0.0f, mat.baseColorScale) * 0.65f;
            existing.overrideEmissiveColor = !existing.hasEmissive;
            existing.overrideEmissiveMask = true;
        }
    } else if (mat.emitEnabled) {
        existing.emissiveColor = mat.emittanceColor;
        existing.emissiveIntensity = std::max(0.0f, mat.emittanceMult);
        existing.overrideEmissiveColor = !existing.hasEmissive;
        existing.overrideEmissiveMask = true;
    }

    const bool usesAlpha = mat.alphaTest || mat.blendMode != Bgsm::AlphaBlendMode::None;
    existing.overrideOpacity = !(existing.hasBase && usesAlpha);
    existing.opacity = 1.0f;
    existing.globalOpacity = std::clamp(mat.alpha, 0.0f, 1.0f);
    existing.alphaThreshold = float(mat.alphaTestRef) / 255.0f;
    if (mat.alphaTest) existing.compositionMode = 1;
    else if (mat.blendMode == Bgsm::AlphaBlendMode::Standard) existing.compositionMode = 2;
    else if (mat.blendMode == Bgsm::AlphaBlendMode::Additive) existing.compositionMode = 4;
    else if (mat.blendMode == Bgsm::AlphaBlendMode::Multiplicative) existing.compositionMode = 5;
    else existing.compositionMode = 0;

    existing.twoSided = mat.twoSided;
    existing.uvTransform = QVector4D(mat.uScale, mat.vScale, mat.uOffset, mat.vOffset);
    m_companionsDirty = true;
    update();
}

void PbrPreviewGL::setProjection(Projection value) { if(m_projection==value)return; m_projection = value; update(); emit cameraChanged(); emit projectionChanged(); }
void PbrPreviewGL::setBackground(Background value) { m_background = value; update(); }
void PbrPreviewGL::setFlatTiling(int repeats)
{
    // Odd counts keep the authored tile centred; even ones would straddle it.
    const int clamped = std::clamp(repeats, 1, 9) | 1;
    if (m_flatTiling == clamped) return;
    m_flatTiling = clamped;
    update();
}
void PbrPreviewGL::setDebugView(DebugView value) { m_debugView = value; update(); }
void PbrPreviewGL::setDebugViewLeft(DebugView value) { m_debugViewLeft = value; update(); }

void PbrPreviewGL::setSourceComparisonImages(const QImage& diffuse, const QImage& spec, const QImage& normal,
    const QImage& extra, const QImage& glow)
{
    m_sourceImages[0] = diffuse; m_sourceImages[1] = spec; m_sourceImages[2] = normal;
    m_sourceImages[3] = extra;   m_sourceImages[4] = glow;
    m_sourceDirty = true;
    update();
}

void PbrPreviewGL::setNativeMaterial(const NativeMaterial& material)
{
    m_nativeMaterial = material;
    update();
}

void PbrPreviewGL::setLiveMaterialImages(const QImage& base, const QImage& normal,
    const QImage& rmaos, const QImage& emissive)
{
    // Lets the converter shade the graph's assembled result directly, before
    // anything has been converted to disk.
    m_liveMaterial = !base.isNull();
    if (m_liveMaterial) {
        m_baseImage = base;
        m_normalImage = normal;
        m_rmaosImage = rmaos;
        m_emissiveImage = emissive;
    }
    m_texturesDirty = true;
    update();
}

void PbrPreviewGL::clearLiveMaterial()
{
    if (!m_liveMaterial) return;
    m_liveMaterial = false;
    m_baseImage = m_normalImage = m_rmaosImage = m_emissiveImage = QImage();
    m_texturesDirty = true;
    update();
}

void PbrPreviewGL::setNodeOutputImage(const QImage& image)
{
    m_nodeOutputImage = image;
    m_nodeOutputDirty = true;
    update();
}

namespace {
class PbrmSplitPillOverlay final : public QWidget {
public:
    QString text;
    bool dragging = false;
    explicit PbrmSplitPillOverlay(QWidget* owner)
        : QWidget(owner, Qt::Tool | Qt::FramelessWindowHint)
    {
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_ShowWithoutActivating, true);
        setAutoFillBackground(false);
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setBrush(QColor(32, 34, 38, 230));
        p.setPen(QPen(dragging ? QColor(77, 140, 255, 255) : QColor(99, 105, 118, 235), 1.0));
        p.drawRoundedRect(r, 6.0, 6.0);
        QFont pf = font();
        pf.setPointSizeF(8.5);
        pf.setBold(true);
        p.setFont(pf);
        p.setPen(QColor(235, 238, 244));
        p.drawText(r, Qt::AlignCenter, text);
    }
};
} // namespace

void PbrPreviewGL::setDebugSplit(float fraction)
{
    m_debugSplit = std::clamp(fraction, 0.0f, 0.98f);
    if (m_debugSplit <= 0.001f) {
        m_splitDrag = false;
        updateSplitPill(false, 0.0, 0.0, false);
    }
    update();
}

void PbrPreviewGL::setSplitLabels(const QString& leftLabel, const QString& rightLabel)
{
    m_splitLabelLeft = leftLabel;
    m_splitLabelRight = rightLabel;
}

void PbrPreviewGL::updateSplitPill(bool show, qreal splitX, qreal mouseY, bool dragging)
{
    if (!show || !dragging || !isVisible() || m_debugSplit <= 0.001f) {
        if (m_splitPill && m_splitPill->isVisible())
            m_splitPill->hide();
        return;
    }
    if (!m_splitPill) {
        m_splitPill = new PbrmSplitPillOverlay(window());
    }
    auto* pill = static_cast<PbrmSplitPillOverlay*>(m_splitPill);
    pill->text = QStringLiteral("%1  |  %2").arg(m_splitLabelLeft, m_splitLabelRight);
    pill->dragging = dragging;

    QFont pf = pill->font();
    pf.setPointSizeF(8.5);
    pf.setBold(true);
    const QFontMetricsF fm(pf);
    const int pw = int(std::ceil(fm.horizontalAdvance(pill->text) + 18.0));
    const int ph = 22;
    const int lx = int(std::lround(std::clamp(splitX - pw * 0.5, 6.0, std::max(6.0, qreal(width()) - pw - 6.0))));
    const qreal wantY = (mouseY - ph - 12.0 >= 6.0) ? (mouseY - ph - 12.0) : (mouseY + 14.0);
    const int ly = int(std::lround(std::clamp(wantY, 6.0, std::max(6.0, qreal(height()) - ph - 6.0))));
    const QPoint gpos = mapToGlobal(QPoint(lx, ly));
    pill->setGeometry(gpos.x(), gpos.y(), pw, ph);
    if (!pill->isVisible())
        pill->show();
    pill->raise();
    pill->update();
}

void PbrPreviewGL::hideEvent(QHideEvent* event)
{
    m_splitDrag = false;
    updateSplitPill(false, 0.0, 0.0, false);
    QWidget::hideEvent(event);
}

double PbrPreviewGL::splitScreenX(double fraction) const
{
    // In flat view the split lives on the TEXTURE, so its screen position has
    // to be projected like the divider is. Hit-testing and dragging both come
    // through here: when only the drawing knew, the line moved with the texture
    // while the grab zone stayed at a screen fraction, and zooming in far
    // enough put them far enough apart that the divider could not be picked up
    // at all.
    if (!m_flatView) return width() * fraction;
    const QMatrix4x4 mvp = projectionMatrix() * viewMatrix() * objectModelMatrix();
    const QVector4D clip = mvp * QVector4D(float(fraction) * 2.0f - 1.0f, 0, 0, 1);
    if (std::abs(clip.w()) < 1e-6f) return width() * fraction;
    return (clip.x() / clip.w() * 0.5f + 0.5f) * width();
}

bool PbrPreviewGL::nearDebugSplit(const QPointF& point) const
{
    // Only grabbable while a split is actually shown, and only within a few
    // pixels of the line so it never steals an orbit drag.
    if (m_debugSplit <= 0.001f) return false;
    return std::abs(point.x() - splitScreenX(m_debugSplit)) <= 8.0;
}

void PbrPreviewGL::dragDebugSplit(const QPointF& point)
{
    if (width() <= 0) return;
    double fraction = point.x() / double(width());
    if (m_flatView) {
        // Map the cursor back onto the texture's U by projecting its two edges
        // and interpolating between them, so the divider follows the pointer
        // at any zoom instead of racing ahead of it.
        const double left = splitScreenX(0.0), right = splitScreenX(1.0);
        if (std::abs(right - left) > 1e-3) fraction = (point.x() - left) / (right - left);
    }
    fraction = std::clamp(fraction, 0.02, 0.98);
    if (qFuzzyCompare(float(fraction), m_debugSplit)) return;
    m_debugSplit = float(fraction);
    emit debugSplitDragged(m_debugSplit);
    update();
}
void PbrPreviewGL::setTonemapOperator(int op) { m_tonemapOperator = std::clamp(op, 0, 4); update(); }

void PbrPreviewGL::setTurntable(bool enabled, float degreesPerSecond)
{
    m_turntableSpeed = degreesPerSecond;
    if (enabled == m_turntableTimer->isActive()) return;
    if (enabled) { m_turntableLastMs = m_previewClock.elapsed(); m_turntableTimer->start(); }
    else m_turntableTimer->stop();
}

QImage PbrPreviewGL::captureScreenshot()
{
    const int pixelWidth = std::max(16, int(width() * devicePixelRatioF()));
    const int pixelHeight = std::max(16, int(height() * devicePixelRatioF()));
    return renderVulkanImage(pixelWidth, pixelHeight, true);
}
void PbrPreviewGL::setBloom(bool enabled, float strength) { m_bloomEnabled = enabled; m_bloomStrength = std::clamp(strength, 0.0f, 3.0f); update(); }
void PbrPreviewGL::setGlare(bool enabled, float fNumber) { m_glareEnabled = enabled; m_glareFNumber = std::clamp(fNumber, 1.0f, 32.0f); update(); }
void PbrPreviewGL::setExposure(float ev) { m_exposure = std::clamp(ev, -10.0f, 10.0f); update(); }
void PbrPreviewGL::setSsao(bool enabled, float strength) { m_ssaoEnabled = enabled; m_ssaoStrength = std::clamp(strength, 0.0f, 1.0f); update(); }
void PbrPreviewGL::setGroundEnabled(bool value) { m_groundEnabled = value; update(); }
void PbrPreviewGL::setGroundColor(const QColor& color) { if (color.isValid()) { m_groundColor = color; update(); } }
void PbrPreviewGL::setGroundScale(float scale) { m_groundScale = std::clamp(scale, 0.1f, 50.0f); update(); }
bool PbrPreviewGL::specularColorLayerBound() const { return (m_specialMask&(1<<SpecularColorLayer))!=0; }
void PbrPreviewGL::setShadows(bool enabled, float intensity) { m_shadowsEnabled=enabled;m_shadowIntensity=std::clamp(intensity,0.0f,1.0f);update(); }
void PbrPreviewGL::setDerivedEnvironmentShadow(bool enabled, float directionalWeight) { m_derivedEnvironmentShadow=enabled;m_derivedEnvironmentShadowWeight=std::clamp(directionalWeight,0.0f,1.0f);update(); }
void PbrPreviewGL::setComparisonEnabled(bool value) { m_comparisonEnabled = value; update(); }

void PbrPreviewGL::setEnvironmentCubemap(const QString& path, const QString& textureRoot)
{
    if (m_environmentLoaded && path == m_environmentPath && textureRoot == m_environmentTextureRoot)
        return;
    m_environmentPath = path;
    m_environmentTextureRoot = textureRoot;
    m_environmentLoaded = true;
    struct CachedEnv {
        QString path;
        QString textureRoot;
        QVector<QImage> faces;
        EnvironmentLight light;
        QString error;
        bool valid = false;
    };
    static CachedEnv s_lastEnv;
    QString error;
    if (s_lastEnv.valid && s_lastEnv.path == path && s_lastEnv.textureRoot == textureRoot) {
        m_environmentFaces = s_lastEnv.faces;
        m_cachedEnvironmentLight = s_lastEnv.light;
        error = s_lastEnv.error;
    } else {
        m_environmentFaces = TextureImage::loadCubemapFaces(path, textureRoot, &error);
        m_cachedEnvironmentLight = QFileInfo(path).suffix().compare(QStringLiteral("exr"), Qt::CaseInsensitive) == 0
            ? deriveEnvironmentLight(m_environmentFaces) : EnvironmentLight{};
        s_lastEnv = {path, textureRoot, m_environmentFaces, m_cachedEnvironmentLight, error, true};
    }
    m_environmentDirty = true;
    m_vkEnvDirty = true;
    update();
}

PbrPreviewGL::EnvironmentLight PbrPreviewGL::deriveEnvironmentLight(const QVector<QImage>& faces, float environmentYaw)
{
    EnvironmentLight result;
    if (faces.size() != 6 || faces.front().isNull() || faces.front().width() != faces.front().height()
        || faces.front().format() != QImage::Format_RGBA32FPx4) return result;
    const int size = faces.front().width();
    for (const QImage& face : faces)
        if (face.size() != QSize(size, size) || face.format() != QImage::Format_RGBA32FPx4) return result;

    const int stride = std::max(1, size / 256);
    const int radius = std::max(1, stride);
    const auto localColor = [radius, size](const QImage& image, int x, int y) {
        QVector3D color;
        int count = 0;
        for (int oy : {-radius, 0, radius}) for (int ox : {-radius, 0, radius}) {
            const int sx = std::clamp(x + ox, 0, size - 1), sy = std::clamp(y + oy, 0, size - 1);
            const float* pixel = reinterpret_cast<const float*>(image.constScanLine(sy)) + sx * 4;
            const QVector3D value(std::max(pixel[0], 0.0f), std::max(pixel[1], 0.0f), std::max(pixel[2], 0.0f));
            if (qIsFinite(value.x()) && qIsFinite(value.y()) && qIsFinite(value.z())) { color += value; ++count; }
        }
        return count > 0 ? color / float(count) : QVector3D();
    };
    const auto luminance = [](const QVector3D& color) { return QVector3D::dotProduct(color, QVector3D(.2126f, .7152f, .0722f)); };

    double weightedLuminance = 0, solidAngleSum = 0;
    float maximumLuminance = 0;
    QVector3D maximumDirection, maximumColor;
    for (int face = 0; face < 6; ++face) for (int y = stride / 2; y < size; y += stride) for (int x = stride / 2; x < size; x += stride) {
        const float u = 2.0f * (float(x) + .5f) / float(size) - 1.0f;
        const float v = 2.0f * (float(y) + .5f) / float(size) - 1.0f;
        const float solidAngle = std::pow(1.0f + u * u + v * v, -1.5f);
        const QVector3D color = localColor(faces[face], x, y);
        const float value = luminance(color);
        weightedLuminance += double(value) * solidAngle; solidAngleSum += solidAngle;
        if (value > maximumLuminance) { maximumLuminance = value; maximumDirection = cubeDirection(face, u, v); maximumColor = color; }
    }
    // Exact unblurred per-pixel integration of sun/light excess flux above 6.0 for energy-conserving Path Tracing NEE
    QVector3D excessFlux, excessDirSum;
    double excessWeightSum = 0.0;
    const float pixelArea = 4.0f / float(size * size);
    for (int face = 0; face < 6; ++face) {
        const QImage& img = faces[face];
        for (int y = 0; y < size; ++y) {
            const float v = 2.0f * (float(y) + 0.5f) / float(size) - 1.0f;
            const float* row = reinterpret_cast<const float*>(img.constScanLine(y));
            for (int x = 0; x < size; ++x) {
                const float r = row[x * 4 + 0];
                const float g = row[x * 4 + 1];
                const float b = row[x * 4 + 2];
                if (!(r > 6.0f || g > 6.0f || b > 6.0f)) continue;
                if (!qIsFinite(r) || !qIsFinite(g) || !qIsFinite(b)) continue;
                const float u = 2.0f * (float(x) + 0.5f) / float(size) - 1.0f;
                const float dOmega = pixelArea * std::pow(1.0f + u * u + v * v, -1.5f);
                const QVector3D ex(std::max(r - 6.0f, 0.0f), std::max(g - 6.0f, 0.0f), std::max(b - 6.0f, 0.0f));
                excessFlux += ex * dOmega;
                const float w = luminance(ex) * dOmega;
                excessDirSum += cubeDirection(face, u, v) * w;
                excessWeightSum += double(w);
            }
        }
    }
    const float averageLuminance = solidAngleSum > 0 ? float(weightedLuminance / solidAngleSum) : 0;
    if (!(maximumLuminance > std::max(averageLuminance * 1.25f, 1.0e-5f))) return result;

    const float threshold = std::min(maximumLuminance * .9f, std::max(averageLuminance * 1.5f, maximumLuminance * .35f));
    QVector3D directionSum, colorSum;
    double weightSum = 0;
    for (int face = 0; face < 6; ++face) for (int y = stride / 2; y < size; y += stride) for (int x = stride / 2; x < size; x += stride) {
        const float u = 2.0f * (float(x) + .5f) / float(size) - 1.0f;
        const float v = 2.0f * (float(y) + .5f) / float(size) - 1.0f;
        const QVector3D color = localColor(faces[face], x, y);
        const float value = luminance(color);
        if (value < threshold) continue;
        const float solidAngle = std::pow(1.0f + u * u + v * v, -1.5f);
        const float weight = (value - threshold) * solidAngle;
        directionSum += cubeDirection(face, u, v) * weight; colorSum += color * weight; weightSum += weight;
    }
    const bool hasStrongSun = (excessWeightSum > 0.05 && excessDirSum.lengthSquared() > 1.0e-8f);
    const QVector3D cubeLight = hasStrongSun
        ? excessDirSum.normalized()
        : (directionSum.lengthSquared() > 1.0e-8f ? directionSum.normalized() : maximumDirection);
    const QVector3D patchColor = hasStrongSun
        ? excessFlux
        : (weightSum > 0 ? colorSum / float(weightSum) : maximumColor);
    QVector3D worldLight(cubeLight.x(), -cubeLight.z(), cubeLight.y());
    worldLight.normalize();
    const float maximumChannel = std::max({patchColor.x(), patchColor.y(), patchColor.z(), 1.0e-6f});
    const QVector3D normalizedColor = patchColor / maximumChannel;
    result.valid = true;
    result.yaw = std::remainder(qRadiansToDegrees(std::atan2(worldLight.x(), worldLight.z())) - environmentYaw, 360.0f);
    result.pitch = std::clamp(qRadiansToDegrees(std::asin(std::clamp(worldLight.y(), -1.0f, 1.0f))), -89.0f, 89.0f);
    const float contrast = luminance(weightSum > 0 ? colorSum / float(weightSum) : maximumColor) / std::max(averageLuminance, 1.0e-5f);
    result.intensity = std::clamp(1.0f + std::log2(std::max(contrast, 1.0f)), .1f, 8.0f);
    result.sunFlux = std::min(std::max({excessFlux.x(), excessFlux.y(), excessFlux.z()}), 64.0f);
    result.color = QColor::fromRgbF(std::clamp(normalizedColor.x(), 0.0f, 1.0f), std::clamp(normalizedColor.y(), 0.0f, 1.0f), std::clamp(normalizedColor.z(), 0.0f, 1.0f));
    return result;
}

PbrPreviewGL::EnvironmentLight PbrPreviewGL::derivedEnvironmentLight(float environmentYaw) const
{
    EnvironmentLight result = m_cachedEnvironmentLight;
    if (result.valid) result.yaw = std::remainder(result.yaw - environmentYaw, 360.0f);
    return result;
}

void PbrPreviewGL::setLighting(float keyIntensity, const QColor& keyColor, float keyYaw, float keyPitch,
    float environmentIntensity, float environmentYaw, float exposure)
{
    m_keyIntensity = keyIntensity; m_keyColor = keyColor; m_keyYaw = keyYaw; m_keyPitch = std::clamp(keyPitch, -89.0f, 89.0f);
    m_environmentIntensity = environmentIntensity; m_environmentYaw = environmentYaw; m_exposure = exposure; update();
}

void PbrPreviewGL::setExtraLights(bool fillEnabled, float fillIntensity, const QColor& fillColor, float fillYaw, float fillPitch,
                                  bool rimEnabled, float rimIntensity, const QColor& rimColor, float rimYaw, float rimPitch)
{
    m_fillEnabled = fillEnabled; m_fillIntensity = fillIntensity; m_fillColor = fillColor;
    m_fillYaw = fillYaw; m_fillPitch = std::clamp(fillPitch, -89.0f, 89.0f);
    m_rimEnabled = rimEnabled; m_rimIntensity = rimIntensity; m_rimColor = rimColor;
    m_rimYaw = rimYaw; m_rimPitch = std::clamp(rimPitch, -89.0f, 89.0f);
    update();
}

void PbrPreviewGL::setAxisView(AxisView value)
{
    m_pan = {};
    switch (value) {
    case AxisView::Front: m_yaw = 0; m_pitch = 0; break;
    case AxisView::Back: m_yaw = 180; m_pitch = 0; break;
    case AxisView::Left: m_yaw = -90; m_pitch = 0; break;
    case AxisView::Right: m_yaw = 90; m_pitch = 0; break;
    case AxisView::Top: m_yaw = 0; m_pitch = -90; break;
    case AxisView::Bottom: m_yaw = 0; m_pitch = 90; break;
    }
    // Blender/NifSkope semantics: snapping to an axis view goes orthographic.
    if (m_projection != Projection::Orthographic) {
        m_projection = Projection::Orthographic;
        emit projectionChanged();
    }
    update(); emit cameraChanged();
}

void PbrPreviewGL::copyCameraFrom(const PbrPreviewGL* other)
{
    if (!other) return;
    if (qFuzzyCompare(m_yaw, other->m_yaw) && qFuzzyCompare(m_pitch, other->m_pitch)
        && m_pan == other->m_pan && qFuzzyCompare(m_distance, other->m_distance)
        && m_projection == other->m_projection) return;
    m_yaw = other->m_yaw;
    m_pitch = other->m_pitch;
    m_pan = other->m_pan;
    m_distance = other->m_distance;
    m_projection = other->m_projection;
    update();
}

void PbrPreviewGL::setObjectTransform(const QVector3D& rotationDegrees, const QVector3D& translation)
{
    if (m_objectRotation == rotationDegrees && m_objectTranslation == translation) return;
    if (m_liquidEnabled) {
        // Moving the bottle kicks the slosh spring.
        const QVector3D rotationDelta = rotationDegrees - m_objectRotation;
        const QVector3D translationDelta = translation - m_objectTranslation;
        m_wobbleVelocity += QVector2D(
            translationDelta.x() * 6.0f + rotationDelta.z() * .06f,
            translationDelta.z() * 6.0f - rotationDelta.x() * .06f);
    }
    m_objectRotation = rotationDegrees;
    m_objectTranslation = translation;
    m_bvhDirty = true; // trace triangles are stored with the model transform baked in
    update();
}

QMatrix4x4 PbrPreviewGL::objectModelMatrix() const
{
    QMatrix4x4 model;
    model.translate(m_objectTranslation);
    model.rotate(m_objectRotation.z(), 0, 0, 1);
    model.rotate(m_objectRotation.y(), 0, 1, 0);
    model.rotate(m_objectRotation.x(), 1, 0, 0);
    return model;
}

void PbrPreviewGL::frameObject()
{
    // Center the (possibly moved) object: cancel its view-space offset.
    QMatrix4x4 rotation;
    rotation.rotate(m_pitch, 1, 0, 0);
    rotation.rotate(m_yaw, 0, 1, 0);
    const QVector3D viewOffset = rotation.map(m_objectTranslation);
    m_pan = QVector2D(-viewOffset.x(), -viewOffset.y());
    m_distance = 3.2f;
    update();
    emit cameraChanged();
}
void PbrPreviewGL::resetView() { m_yaw = 0; m_pitch = 0; m_projection = Projection::Perspective; frameObject(); }


QMatrix4x4 PbrPreviewGL::viewMatrix() const
{
    if(m_freeCamera){QMatrix4x4 view;view.rotate(m_pitch,1,0,0);view.rotate(m_yaw,0,1,0);view.translate(-m_freeEye);return view;}
    QMatrix4x4 view; view.translate(m_pan.x(),m_pan.y(),-m_distance); view.rotate(m_pitch,1,0,0); view.rotate(m_yaw,0,1,0); return view;
}

QVector3D PbrPreviewGL::cameraEye() const
{
    return (viewMatrix().inverted()*QVector4D(0,0,0,1)).toVector3DAffine();
}

void MaterialPreviewWidget::fillViewPicker(QComboBox* picker)
{
    // Mirrors the Render mode combo, grouped the way Substance splits it: full
    // shading versus a single channel viewed raw. Headers go in as disabled
    // rows so they read as captions rather than choices.
    const auto addHeader=[picker](const QString& text){
        picker->addItem(text);
        if (auto* model=qobject_cast<QStandardItemModel*>(picker->model()))
            if (QStandardItem* item=model->item(picker->count()-1)) {
                item->setEnabled(false);
                QFont font=item->font(); font.setBold(true); font.setPointSizeF(std::max(7.5, font.pointSizeF() - 1.0)); item->setFont(font);
            }
    };
    const auto addMode=[picker](const QString& text,PbrPreviewGL::DebugView mode){
        picker->addItem(text,int(mode));
    };
    addHeader(tr("SHADING"));
    addMode(tr("Real-Time"),PbrPreviewGL::DebugView::Shaded);
    picker->addItem(tr("Path Traced"), QStringLiteral("pathtraced"));
    addMode(tr("PBR Validation (Albedo)"),PbrPreviewGL::DebugView::Validation);
    if (m_converterMode) {
        addMode(tr("Original (FO4)"),PbrPreviewGL::DebugView::NativeFo4);
        addMode(tr("Original (FO76)"),PbrPreviewGL::DebugView::NativeFo76);
    }
    addHeader(tr("OPENPBR INPUTS"));
    addMode(tr("Base Color / Diffuse"),PbrPreviewGL::DebugView::BaseColor);
    addMode(tr("Base Metalness"),PbrPreviewGL::DebugView::Metallic);
    addMode(tr("Specular Roughness"),PbrPreviewGL::DebugView::Roughness);
    addMode(tr("Specular Weight"),PbrPreviewGL::DebugView::F0);
    addMode(tr("Geometry Normal"),PbrPreviewGL::DebugView::Normals);
    addMode(tr("Ambient Occlusion"),PbrPreviewGL::DebugView::AmbientOcclusion);
    addMode(tr("Geometry Opacity"),PbrPreviewGL::DebugView::Opacity);
    addMode(tr("Geometry Height"),PbrPreviewGL::DebugView::Height);
    addMode(tr("Emission"),PbrPreviewGL::DebugView::Emissive);
    addMode(tr("Curvature"),PbrPreviewGL::DebugView::Curvature);
    const auto addSlotMode=[picker](const QString& text, const QString& desc){
        picker->addItem(text, QStringLiteral("slot:") + desc);
    };
    addHeader(tr("EXTENDED INPUTS"));
    addSlotMode(tr("Specular Color"),      QStringLiteral("primarySpecularColor||specular_color|1|#FFFFFF"));
    addSlotMode(tr("Emission Mask"),       QStringLiteral("primaryEmissive|swapA|emission_mask|0|1.0"));
    addSlotMode(tr("Coat Weight"),         QStringLiteral("primaryCoat||coat_weight|0|0.0"));
    addSlotMode(tr("Coat Roughness"),      QStringLiteral("primaryCoat|swapG|coat_roughness|0|0.1"));
    addSlotMode(tr("Coat Normal"),         QStringLiteral("primaryCoatNormal||geometry_coat_normal|1|#8080FF"));
    addSlotMode(tr("Subsurface Weight"),   QStringLiteral("primarySubsurface||subsurface_weight|0|0.0"));
    addSlotMode(tr("Subsurface Color"),    QStringLiteral("primarySubsurfaceColor||subsurface_color|1|#FFFFFF"));
    addSlotMode(tr("Fuzz Weight"),         QStringLiteral("primaryFuzz||fuzz_weight|0|0.0"));
    addSlotMode(tr("Thin Film Weight"),    QStringLiteral("primaryThinFilm||thin_film_weight|0|0.0"));
    addSlotMode(tr("Transmission Weight"), QStringLiteral("primaryTransmission||transmission_weight|0|0.0"));
    addSlotMode(tr("Anisotropy"),          QStringLiteral("primaryAnisotropy||specular_roughness_anisotropy|0|0.0"));
    addSlotMode(tr("Detail Normal"),       QStringLiteral("primaryDetailNormal||geometry_detail_normal|1|#8080FF"));
    addSlotMode(tr("Bent Normal"),         QStringLiteral("primaryBentNormal||geometry_bent_normal|1|#8080FF"));
    addSlotMode(tr("Tint Mask"),           QStringLiteral("primaryTintMask||tint_mask|1|#000000"));
    addSlotMode(tr("Porosity"),            QStringLiteral("primaryRmaos|swapA|porosity|0|0.0"));
    addSlotMode(tr("Distortion"),          QStringLiteral("primaryDistortion||distortion|1|#808080"));
    addSlotMode(tr("Fresnel Rim"),         QStringLiteral("primaryFresnelRim||fresnel_rim_mask|0|0.0"));
    addSlotMode(tr("Surface State Masks"), QStringLiteral("primaryStateMasks||surface_state_mask_1|1|#000000"));
    if (m_converterMode) {
        addHeader(tr("SOURCE MAPS"));
        addMode(tr("Diffuse"),PbrPreviewGL::DebugView::SourceDiffuse);
        addMode(tr("Specular / reflectance"),PbrPreviewGL::DebugView::SourceSpec);
        addMode(tr("Source normal"),PbrPreviewGL::DebugView::SourceNormal);
    }
    picker->setCurrentIndex(1); // Material
}

void MaterialPreviewWidget::setSplitPickerVisible(bool visible)
{
    if (!m_overlayChannelLeft) return;
    m_overlayChannelLeft->setVisible(visible);
    layoutViewportOverlay();
}

void MaterialPreviewWidget::setSplitPickerCurrentMap(const QString& portId)
{
    if (!m_overlayChannelLeft || m_splitPickerMode!=SplitPicker::Maps) return;
    const int target=m_overlayChannelLeft->findData(portId);
    if (target<0 || target==m_overlayChannelLeft->currentIndex()) return;
    QSignalBlocker blocker(m_overlayChannelLeft);
    m_overlayChannelLeft->setCurrentIndex(target);
}

void MaterialPreviewWidget::setSplitPickerMode(SplitPicker mode,
    const QVector<MapEntry>& maps)
{
    if (!m_overlayChannelLeft) return;
    // Re-selecting the same kind of node, or just re-evaluating the graph,
    // must not rebuild the list: that would snap the picker back to its first
    // entry and undo the view the user chose.
    if (m_splitPickerMode==mode && (mode!=SplitPicker::Maps || m_splitPickerMaps==maps)) return;
    m_splitPickerMode=mode;
    m_splitPickerMaps=mode==SplitPicker::Maps?maps:QVector<MapEntry>{};
    QSignalBlocker blocker(m_overlayChannelLeft);
    m_overlayChannelLeft->clear();
    switch (mode) {
    case SplitPicker::Channels:
        // A single map has channels, not shading modes. RGB first, since that
        // is what the node already shows before you narrow it down.
        m_overlayChannelLeft->addItem(tr("RGB"),1|2|4);
        m_overlayChannelLeft->addItem(tr("Red"),1);
        m_overlayChannelLeft->addItem(tr("Green"),2);
        m_overlayChannelLeft->addItem(tr("Blue"),4);
        m_overlayChannelLeft->addItem(tr("Alpha"),8);
        m_overlayChannelLeft->setCurrentIndex(0);
        break;
    case SplitPicker::Maps:
        // The whole material first, then the textures it is made of and the
        // maps packed inside them, so the default is the same shaded view the
        // graph's two ends have always given.
        m_overlayChannelLeft->addItem(tr("Material"),QString());
        for (const MapEntry& map : maps) {
            m_overlayChannelLeft->addItem(map.label,map.id);
            if (!map.header) continue;
            if (auto* model=qobject_cast<QStandardItemModel*>(m_overlayChannelLeft->model()))
                if (QStandardItem* item=model->item(m_overlayChannelLeft->count()-1)) {
                    item->setEnabled(false);
                    QFont font=item->font();font.setItalic(true);font.setBold(true);item->setFont(font);
                }
        }
        m_overlayChannelLeft->setCurrentIndex(0);
        break;
    case SplitPicker::Views:
        fillViewPicker(m_overlayChannelLeft);
        if (m_debugLeft) {
            const int target=m_overlayChannelLeft->findData(m_debugLeft->currentData().toInt());
            if (target>=0) m_overlayChannelLeft->setCurrentIndex(target);
        }
        break;
    }
    layoutViewportOverlay();
}

void MaterialPreviewWidget::buildViewportOverlay()
{
    // Parented to the GL widget so they float over the render, and they drive
    // the Display-page controls instead of duplicating their state.
    m_overlayTile=new QToolButton(m_materialCanvas);
    m_overlayTile->setCheckable(true);
    m_overlayTile->setText(tr("Tile"));
    m_overlayTile->setToolTip(tr("Toggle 3×3 tiled preview in 2D mode to inspect seamless tiling and UV Address Mode U/V."));
    m_overlayTile->setCursor(Qt::ArrowCursor);
    m_overlayTile->setVisible(m_flatView && m_flatView->isChecked());
    connect(m_overlayTile,&QToolButton::toggled,this,[this](bool tiled){
        if (m_flatTiling && m_flatTiling->isChecked()!=tiled) m_flatTiling->setChecked(tiled);
    });
    if (m_flatTiling) connect(m_flatTiling,&QCheckBox::toggled,this,[this](bool on){
        if (m_overlayTile && m_overlayTile->isChecked()!=on) {
            QSignalBlocker blocker(m_overlayTile);
            m_overlayTile->setChecked(on);
        }
    });

    class SplitOverlayButton final : public QToolButton {
    public:
        using QToolButton::QToolButton;
        bool swapped = false;
    protected:
        void paintEvent(QPaintEvent*) override {
            QStylePainter p(this);
            QStyleOptionToolButton opt;
            initStyleOption(&opt);
            opt.text.clear();
            p.drawComplexControl(QStyle::CC_ToolButton, opt);

            const QFontMetrics fm(font());
            const QRect tightA = fm.tightBoundingRect(QLatin1String("A"));
            constexpr int gap = 3;
            const int cx = width() / 2;

            const QColor col = opt.palette.color(QPalette::ButtonText);
            const bool isSwapped = property("swapped").toBool();
            p.setPen(col);
            p.drawText(QRect(0, 0, cx - gap, height()), Qt::AlignVCenter | Qt::AlignRight, isSwapped ? QLatin1String("B") : QLatin1String("A"));
            p.drawText(QRect(cx + 1 + gap, 0, width() - (cx + 1 + gap), height()), Qt::AlignVCenter | Qt::AlignLeft, isSwapped ? QLatin1String("A") : QLatin1String("B"));

            const int baseY = (height() + fm.ascent() - fm.descent()) / 2;
            const int yTop = baseY + tightA.top();
            const int barH = tightA.height() + 2;
            p.fillRect(cx, yTop - 1, 1, barH, col);
        }
    };
    m_viewA = int(PbrPreviewGL::DebugView::Shaded);
    m_viewB = int(PbrPreviewGL::DebugView::BaseColor);

    auto* splitBtn = new SplitOverlayButton(m_materialCanvas);
    m_overlaySplit = splitBtn;
    m_overlaySplit->setObjectName(QStringLiteral("ViewportSplitButton"));
    m_overlaySplit->setCheckable(true);
    m_overlaySplit->setText(tr("A|B"));
    m_overlaySplit->setFixedSize(38, 26);
    m_overlaySplit->setContextMenuPolicy(Qt::CustomContextMenu);
    m_overlaySplit->setToolTip(tr("Toggle A | B split-screen comparison (drag the vertical divider in the viewport; right-click to swap A and B)."));
    m_overlaySplit->setCursor(Qt::ArrowCursor);
    connect(m_overlaySplit, &QToolButton::customContextMenuRequested, this, [this](const QPoint&) {
        swapSplitViews();
    });
    connect(m_overlaySplit, &QToolButton::toggled, this, [this](bool on) {
        if (!m_debugSplit) return;
        if (on) {
            if (m_pathTrace && m_pathTrace->isChecked()) {
                QSignalBlocker pb(m_pathTrace);
                m_pathTrace->setChecked(false);
                m_materialCanvas->setPathTraced(false);
            }
            if (m_debugSplit->value() < 1.0) m_debugSplit->setValue(50.0);
        } else {
            m_debugSplit->setValue(0.0);
        }
        syncSplitViewsToCanvas();
        layoutViewportOverlay();
    });
    if (m_debugSplit) {
        connect(m_debugSplit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double v) {
            const bool active = v > 0.5;
            if (m_overlaySplit && m_overlaySplit->isChecked() != active) {
                QSignalBlocker b(m_overlaySplit);
                m_overlaySplit->setChecked(active);
            }
            syncSplitViewsToCanvas();
        });
    }

    m_overlayDimension = new QToolButton(m_materialCanvas);
    m_overlayDimension->setCheckable(true);
    m_overlayDimension->setText(tr("3D"));
    m_overlayDimension->setFixedSize(38, 26);
    m_overlayDimension->setToolTip(tr("Switch between the 3D mesh and a flat 2D view of the material."));
    m_overlayDimension->setCursor(Qt::ArrowCursor);
    connect(m_overlayDimension, &QToolButton::toggled, this, [this](bool flat) {
        m_overlayDimension->setText(flat ? tr("2D") : tr("3D"));
        if (m_overlayTile) m_overlayTile->setVisible(flat);
        if (m_flatView && m_flatView->isChecked() != flat) m_flatView->setChecked(flat);
        layoutViewportOverlay();
    });
    if (m_flatView) connect(m_flatView, &QCheckBox::toggled, this, [this](bool on) {
        if (m_overlayDimension && m_overlayDimension->isChecked() != on) {
            QSignalBlocker blocker(m_overlayDimension);
            m_overlayDimension->setChecked(on);
            m_overlayDimension->setText(on ? tr("2D") : tr("3D"));
        }
        if (m_overlayTile) m_overlayTile->setVisible(on);
        layoutViewportOverlay();
    });

    // Converter-only left picker (hidden in normal editor mode; searchable A|B picker handles both sides)
    m_overlayChannelLeft = new QComboBox(m_materialCanvas);
    m_overlayChannelLeft->setCursor(Qt::ArrowCursor);
    m_overlayChannelLeft->setToolTip(tr("What the LEFT half shows - the node you have selected."));
    fillViewPicker(m_overlayChannelLeft);
    m_overlayChannelLeft->hide();

    class ViewModeButton final : public QPushButton {
    public:
        using QPushButton::QPushButton;
    protected:
        void paintEvent(QPaintEvent*) override {
            QPainter p(this);
            QStyleOptionButton opt;
            initStyleOption(&opt);
            const QString savedText = opt.text;
            opt.text.clear();
            style()->drawControl(QStyle::CE_PushButton, &opt, &p, this);
            const QRect textRect = rect().adjusted(7, 0, -25, 0);
            p.setPen(isEnabled() ? QColor(0xe6, 0xe8, 0xeb) : QColor(0x77, 0x7c, 0x84));
            const QString elided = fontMetrics().elidedText(savedText, Qt::ElideRight, std::max(0, textRect.width()));
            p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, elided);
            static const QPixmap kChev(QStringLiteral(":/chevron_down.xpm"));
            if (!kChev.isNull()) {
                const int cx = width() - 17;
                const int cy = (height() - kChev.height()) / 2;
                p.drawPixmap(cx, cy, kChev);
            }
        }
    };

    m_overlayViewBtn = new ViewModeButton(m_materialCanvas);
    m_overlayViewBtn->setObjectName(QStringLiteral("ViewportViewModeButton"));
    m_overlayViewBtn->setCursor(Qt::ArrowCursor);
    m_overlayViewBtn->setFixedHeight(26);
    m_overlayViewBtn->setToolTip(tr("Select Primary (A) view or mark Secondary (B) view for A|B split comparison"));
    m_overlayViewBtn->setStyleSheet(QStringLiteral(
        "QPushButton#ViewportViewModeButton { background: #232529; color: #e6e8eb; "
        "border: 1px solid #3c3f45; border-radius: 3px; min-height: 24px; max-height: 24px; "
        "padding: 0px 24px 0px 6px; text-align: left; outline: none; } "
        "QPushButton#ViewportViewModeButton:hover { background: #2e3239; border-color: #707887; } "
        "QPushButton#ViewportViewModeButton[menuOpen=\"down\"] { background: #26282d; border: 1px solid #444850; "
        "border-bottom-color: #26282d; border-top-left-radius: 3px; border-top-right-radius: 3px; "
        "border-bottom-left-radius: 0px; border-bottom-right-radius: 0px; color: #f2f3f5; } "
        "QPushButton#ViewportViewModeButton[menuOpen=\"up\"] { background: #26282d; border: 1px solid #444850; "
        "border-top-color: #26282d; border-top-left-radius: 0px; border-top-right-radius: 0px; "
        "border-bottom-left-radius: 3px; border-bottom-right-radius: 3px; color: #f2f3f5; }"));

    m_overlayViewPopup = new QFrame(m_overlayViewBtn, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    m_overlayViewPopup->setObjectName(QStringLiteral("ViewportViewModePopup"));
    auto* vmPopLay = new QVBoxLayout(m_overlayViewPopup);
    vmPopLay->setContentsMargins(3, 3, 3, 3);
    vmPopLay->setSpacing(3);

    m_overlayViewSearch = new QLineEdit(m_overlayViewPopup);
    m_overlayViewSearch->setPlaceholderText(tr("Search views & channels..."));
    m_overlayViewSearch->setClearButtonEnabled(true);
    m_overlayViewSearch->setStyleSheet(QStringLiteral(
        "QLineEdit { background: #1c1e22; border: 1px solid #3c3f45; border-radius: 3px; "
        "color: #e6e8eb; padding: 3px 6px; margin: 0px; min-height: 20px; max-height: 22px; } "
        "QLineEdit:focus { border-color: #528bff; }"));
    vmPopLay->addWidget(m_overlayViewSearch);

    m_overlayViewList = new QListWidget(m_overlayViewPopup);
    m_overlayViewList->setFrameShape(QFrame::NoFrame);
    m_overlayViewList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_overlayViewList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_overlayViewList->setSelectionMode(QAbstractItemView::NoSelection);
    m_overlayViewList->setFocusPolicy(Qt::NoFocus);
    m_overlayViewList->setFixedHeight(340);
    m_overlayViewList->setStyleSheet(QStringLiteral(
        "QListWidget { background: transparent; border: none; outline: 0; padding: 0px; }"
        "QListWidget::item { background: transparent; border: none; padding: 0px; margin: 0px; }"
        "QScrollBar:vertical { width: 12px; background: transparent; border: none; margin: 0px 0px 0px 3px; }"));
    vmPopLay->addWidget(m_overlayViewList);

    struct VmPopupHideWatch final : public QObject {
        QPointer<QPushButton> btn;
        explicit VmPopupHideWatch(QPushButton* b, QObject* parent) : QObject(parent), btn(b) {}
        bool eventFilter(QObject* o, QEvent* e) override {
            if (e->type() == QEvent::Hide && btn) {
                btn->setProperty("menuOpen", QString());
                btn->style()->unpolish(btn);
                btn->style()->polish(btn);
                btn->update();
            }
            return QObject::eventFilter(o, e);
        }
    };
    m_overlayViewPopup->installEventFilter(new VmPopupHideWatch(m_overlayViewBtn, m_overlayViewPopup));

    connect(m_overlayViewBtn, &QPushButton::clicked, this, [this] {
        if (!m_overlayViewPopup || !m_overlayViewBtn) return;
        if (m_overlayViewPopup->isVisible()) {
            m_overlayViewPopup->hide();
            return;
        }
        m_overlayViewPopup->setFixedWidth(m_overlayViewBtn->width());
        if (m_overlayViewSearch) {
            QSignalBlocker b(m_overlayViewSearch);
            m_overlayViewSearch->clear();
        }
        rebuildOverlayViewList();
        m_overlayViewPopup->adjustSize();
        const int popH = m_overlayViewPopup->sizeHint().height();
        const QPoint below = m_overlayViewBtn->mapToGlobal(QPoint(0, m_overlayViewBtn->height() - 1));
        QScreen* scr = m_overlayViewBtn->screen();
        const bool openBelow = !scr || (below.y() + popH <= scr->availableGeometry().bottom() - 4);
        m_overlayViewBtn->setProperty("menuOpen", openBelow ? QStringLiteral("down") : QStringLiteral("up"));
        m_overlayViewBtn->style()->unpolish(m_overlayViewBtn);
        m_overlayViewBtn->style()->polish(m_overlayViewBtn);
        m_overlayViewBtn->update();
        if (openBelow) {
            m_overlayViewPopup->setStyleSheet(QStringLiteral(
                "QFrame#ViewportViewModePopup { background: #26282d; border: 1px solid #444850; border-top: none; "
                "border-top-left-radius: 0px; border-top-right-radius: 0px; "
                "border-bottom-left-radius: 6px; border-bottom-right-radius: 6px; }"));
            m_overlayViewPopup->move(below);
        } else {
            m_overlayViewPopup->setStyleSheet(QStringLiteral(
                "QFrame#ViewportViewModePopup { background: #26282d; border: 1px solid #444850; border-bottom: none; "
                "border-top-left-radius: 6px; border-top-right-radius: 6px; "
                "border-bottom-left-radius: 0px; border-bottom-right-radius: 0px; }"));
            m_overlayViewPopup->move(m_overlayViewBtn->mapToGlobal(QPoint(0, -popH + 1)));
        }
        m_overlayViewPopup->show();
        if (m_overlayViewSearch) m_overlayViewSearch->setFocus();
    });
    connect(m_overlayViewSearch, &QLineEdit::textChanged, this, [this](const QString&) {
        rebuildOverlayViewList();
    });

    // Single PBR / Legacy toggle button in the 3D viewport (top-left):
    // switches all submeshes between PBR (.pbrmsrc / .pbrm) and Legacy FO4 (.bgsm / .bgem).
    m_overlayMaterialMode = new QToolButton(m_materialCanvas);
    m_overlayMaterialMode->setCheckable(true);
    m_overlayMaterialMode->setText(tr("PBR"));
    m_overlayMaterialMode->setCursor(Qt::ArrowCursor);
    m_overlayMaterialMode->setToolTip(tr("Toggle all submeshes between PBR (.pbrmsrc / .pbrm) and Legacy Fallout 4 (.bgsm / .bgem) materials."));
    connect(m_overlayMaterialMode, &QToolButton::toggled, this, [this](bool legacy) {
        togglePbrLegacyMode(legacy);
    });
    m_overlayMaterialMode->hide();

    connect(m_overlayChannelLeft, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        const QVariant mode = m_overlayChannelLeft->itemData(index);
        if (!mode.isValid()) return;
        if (m_splitPickerMode == SplitPicker::Channels) { emit splitChannelsChanged(mode.toInt()); return; }
        if (m_splitPickerMode == SplitPicker::Maps) { emit splitMapChanged(mode.toString()); return; }
        if (!m_debugLeft) return;
        const int target = m_debugLeft->findData(mode.toInt());
        if (target >= 0 && m_debugLeft->currentIndex() != target) m_debugLeft->setCurrentIndex(target);
    });
    if (m_debugLeft) connect(m_debugLeft, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (m_overlayChannelLeft && m_splitPickerMode == SplitPicker::Views) {
            const int target = m_overlayChannelLeft->findData(m_debugLeft->itemData(index).toInt());
            QSignalBlocker blocker(m_overlayChannelLeft);
            if (target >= 0) m_overlayChannelLeft->setCurrentIndex(target);
        }
    });
    if (m_debug) connect(m_debug, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        const bool splitOn = m_debugSplit && m_debugSplit->value() > 0.5;
        if (!splitOn && !(m_pathTrace && m_pathTrace->isChecked())) {
            m_viewA = m_debug->itemData(index);
            if (m_overlayViewBtn) m_overlayViewBtn->setText(viewModeLabel(m_viewA));
            if (m_overlayViewPopup && m_overlayViewPopup->isVisible()) rebuildOverlayViewList();
        }
    });

    m_overlayViewBtn->setText(viewModeLabel(m_viewA));
    m_materialCanvas->installEventFilter(this);
    layoutViewportOverlay();
}

QString MaterialPreviewWidget::viewModeLabel(const QVariant& view) const
{
    if (view.typeId() == QMetaType::QString) {
        const QString s = view.toString();
        if (s == QLatin1String("pathtraced")) return tr("Path Traced");
        for (const auto& entry : m_customViewEntries) {
            if (entry.second == view) return entry.first;
        }
        return s;
    }
    switch (static_cast<PbrPreviewGL::DebugView>(view.toInt())) {
    case PbrPreviewGL::DebugView::Shaded:           return tr("Real-Time");
    case PbrPreviewGL::DebugView::Validation:       return tr("PBR Validation (Albedo)");
    case PbrPreviewGL::DebugView::NativeFo4:        return tr("Original (FO4)");
    case PbrPreviewGL::DebugView::NativeFo76:       return tr("Original (FO76)");
    case PbrPreviewGL::DebugView::BaseColor:        return tr("Base Color / Diffuse");
    case PbrPreviewGL::DebugView::Metallic:         return tr("Base Metalness");
    case PbrPreviewGL::DebugView::Roughness:        return tr("Specular Roughness");
    case PbrPreviewGL::DebugView::F0:               return tr("Specular Weight");
    case PbrPreviewGL::DebugView::Normals:          return tr("Geometry Normal");
    case PbrPreviewGL::DebugView::AmbientOcclusion: return tr("Ambient Occlusion");
    case PbrPreviewGL::DebugView::Opacity:          return tr("Geometry Opacity");
    case PbrPreviewGL::DebugView::Emissive:         return tr("Emission Luminance");
    case PbrPreviewGL::DebugView::EmissiveColor:    return tr("Emission Color");
    case PbrPreviewGL::DebugView::EmissiveMask:     return tr("Emissive Mask");
    case PbrPreviewGL::DebugView::TangentNormal:    return tr("Tangent-Space Normal");
    case PbrPreviewGL::DebugView::Height:           return tr("Height / Parallax");
    case PbrPreviewGL::DebugView::Curvature:        return tr("Curvature");
    case PbrPreviewGL::DebugView::RoughnessMetallic:return tr("Roughness / Metallic");
    case PbrPreviewGL::DebugView::Rmaos:            return tr("Packed RMAOS");
    case PbrPreviewGL::DebugView::LayerCoverage:    return tr("Layer Coverage");
    case PbrPreviewGL::DebugView::UvChecker:        return tr("UV Checker");
    case PbrPreviewGL::DebugView::Wireframe:        return tr("Wireframe");
    case PbrPreviewGL::DebugView::TangentBasis:     return tr("Tangent Basis");
    case PbrPreviewGL::DebugView::SourceDiffuse:    return tr("Source Diffuse");
    case PbrPreviewGL::DebugView::SourceSpec:       return tr("Source Specular");
    case PbrPreviewGL::DebugView::SourceNormal:     return tr("Source Normal");
    default:                                        return tr("Real-Time");
    }
}

void MaterialPreviewWidget::syncSplitViewsToCanvas()
{
    if (!m_materialCanvas) return;
    const bool splitOn = m_debugSplit && m_debugSplit->value() > 0.5;
    auto toDebugView = [](const QVariant& v) -> PbrPreviewGL::DebugView {
        if (v.typeId() == QMetaType::QString) {
            if (v.toString() == QLatin1String("pathtraced")) return PbrPreviewGL::DebugView::Shaded;
            return PbrPreviewGL::DebugView::NodeOutput;
        }
        return static_cast<PbrPreviewGL::DebugView>(v.toInt());
    };
    const QString lblA = viewModeLabel(m_viewA);
    const QString lblB = viewModeLabel(m_viewB);
    m_materialCanvas->setSplitLabels(lblA, lblB);
    if (m_overlayViewBtn) m_overlayViewBtn->setText(lblA);

    if (splitOn) {
        if (m_pathTrace && m_pathTrace->isChecked()) {
            QSignalBlocker pb(m_pathTrace);
            m_pathTrace->setChecked(false);
        }
        m_materialCanvas->setPathTraced(false);
        if (m_viewA.typeId() == QMetaType::QString && m_viewA.toString().startsWith(QLatin1String("slot:")))
            previewSlotInput(m_viewA.toString().mid(5));
        else if (m_viewB.typeId() == QMetaType::QString && m_viewB.toString().startsWith(QLatin1String("slot:")))
            previewSlotInput(m_viewB.toString().mid(5));
        const auto leftView = toDebugView(m_viewA);
        const auto rightView = toDebugView(m_viewB);
        if (m_debugLeft) {
            QSignalBlocker lb(m_debugLeft);
            const int li = m_debugLeft->findData(int(leftView));
            if (li >= 0) m_debugLeft->setCurrentIndex(li);
        }
        if (m_debug) {
            QSignalBlocker rb(m_debug);
            const int ri = m_debug->findData(int(rightView));
            if (ri >= 0) m_debug->setCurrentIndex(ri);
        }
        m_materialCanvas->setDebugViewLeft(leftView);
        m_materialCanvas->setDebugView(rightView);
    } else {
        if (m_viewA.typeId() == QMetaType::QString && m_viewA.toString() == QLatin1String("pathtraced")) {
            if (m_debug) {
                QSignalBlocker rb(m_debug);
                const int si = m_debug->findData(int(PbrPreviewGL::DebugView::Shaded));
                if (si >= 0) m_debug->setCurrentIndex(si);
            }
            m_materialCanvas->setDebugView(PbrPreviewGL::DebugView::Shaded);
            m_materialCanvas->setDebugViewLeft(PbrPreviewGL::DebugView::Shaded);
            if (m_pathTrace && !m_pathTrace->isChecked()) m_pathTrace->setChecked(true);
            else m_materialCanvas->setPathTraced(true);
        } else {
            if (m_pathTrace && m_pathTrace->isChecked()) m_pathTrace->setChecked(false);
            else m_materialCanvas->setPathTraced(false);
            if (m_viewA.typeId() == QMetaType::QString && m_viewA.toString().startsWith(QLatin1String("slot:"))) {
                previewSlotInput(m_viewA.toString().mid(5));
            } else {
                const auto v = toDebugView(m_viewA);
                if (m_debug) {
                    QSignalBlocker rb(m_debug);
                    const int ri = m_debug->findData(int(v));
                    if (ri >= 0) m_debug->setCurrentIndex(ri);
                }
                m_materialCanvas->setDebugView(v);
                m_materialCanvas->setDebugViewLeft(v);
            }
        }
    }
    if (m_overlayViewPopup && m_overlayViewPopup->isVisible())
        rebuildOverlayViewList();
}

void MaterialPreviewWidget::applyPrimaryView(const QVariant& view)
{
    m_viewA = view;
    syncSplitViewsToCanvas();
    savePreviewSettings();
}

void MaterialPreviewWidget::applySecondaryView(const QVariant& view)
{
    m_viewB = view;
    syncSplitViewsToCanvas();
    savePreviewSettings();
}

void MaterialPreviewWidget::swapSplitViews()
{
    std::swap(m_viewA, m_viewB);
    m_splitSwapped = !m_splitSwapped;
    if (m_overlaySplit) {
        // Flip painted A|B <-> B|A label via dynamic property read or cast
        m_overlaySplit->setProperty("swapped", m_splitSwapped);
        // Update SplitOverlayButton::swapped directly via repaint helper below
        m_overlaySplit->update();
    }
    syncSplitViewsToCanvas();
    savePreviewSettings();
}

void MaterialPreviewWidget::rebuildOverlayViewList()
{
    if (!m_overlayViewList) return;
    const QString filter = m_overlayViewSearch ? m_overlayViewSearch->text().trimmed() : QString();
    m_overlayViewList->clear();

    const QString kPillBase = QStringLiteral(
        "QToolButton { border-radius: 3px; font-size: 7.5pt; font-weight: 700; padding: 0px; "
        "min-width: 18px; max-width: 18px; min-height: 16px; max-height: 16px; } ");
    const QString kPillOff = kPillBase + QStringLiteral(
        "QToolButton { background: #2d3036; border: 1px solid #444850; color: #8c929c; } "
        "QToolButton:hover { background: #3d414a; border-color: #6b7280; color: #ffffff; } "
        "QToolButton:pressed { background: #484c54; border-color: #707887; color: #ffffff; }");
    const QString kPillOn = kPillBase + QStringLiteral(
        "QToolButton { background: #4772b3; border: 1px solid #5d8cd4; color: #ffffff; } "
        "QToolButton:hover { background: #5280c7; border-color: #7aa6eb; color: #ffffff; } "
        "QToolButton:pressed { background: #3a5d94; border-color: #4d79bd; color: #ffffff; }");

    auto addSectionHeader = [this](const QString& title) {
        auto* it = new QListWidgetItem(m_overlayViewList);
        it->setFlags(Qt::NoItemFlags);
        auto* lbl = new QLabel(title, m_overlayViewList);
        lbl->setStyleSheet(QStringLiteral(
            "color: #8c929c; font-size: 7.5pt; font-weight: 700; padding: 6px 6px 3px 6px; background: transparent;"));
        it->setSizeHint(QSize(0, 24));
        m_overlayViewList->setItemWidget(it, lbl);
    };

    auto addRow = [&](const QString& label, const QVariant& viewId) {
        const bool isPrimary = (m_viewA == viewId);
        const bool isSecondary = (m_viewB == viewId);
        auto* it = new QListWidgetItem(m_overlayViewList);
        it->setFlags(Qt::ItemIsEnabled);
        it->setSizeHint(QSize(0, 26));

        auto* row = new QWidget(m_overlayViewList);
        row->setObjectName(QStringLiteral("VmRow"));
        row->setAttribute(Qt::WA_Hover, true);
        row->setMouseTracking(true);
        row->setStyleSheet(isPrimary
            ? QStringLiteral("QWidget#VmRow { background: #334d80; border-radius: 3px; }")
            : QStringLiteral("QWidget#VmRow { background: transparent; border-radius: 3px; } QWidget#VmRow:hover { background: #32353b; }"));
        auto* hl = new QHBoxLayout(row);
        hl->setContentsMargins(6, 3, 3, 3);
        hl->setSpacing(3);

        auto* nameBtn = new QPushButton(label, row);
        nameBtn->setFlat(true);
        nameBtn->setCursor(Qt::PointingHandCursor);
        nameBtn->setStyleSheet(isPrimary
            ? QStringLiteral("QPushButton { background: transparent; border: none; color: #ffffff; text-align: left; padding: 0px; min-height: 0px; max-height: 20px; }")
            : QStringLiteral("QPushButton { background: transparent; border: none; color: #e6e8eb; text-align: left; padding: 0px; min-height: 0px; max-height: 20px; }"));
        connect(nameBtn, &QPushButton::clicked, row, [this, viewId] {
            applyPrimaryView(viewId);
            if (m_overlayViewPopup) m_overlayViewPopup->hide();
        });
        hl->addWidget(nameBtn, 1);

        auto* pillA = new QToolButton(row);
        pillA->setText(QStringLiteral("A"));
        pillA->setAttribute(Qt::WA_Hover, true);
        pillA->setCursor(Qt::PointingHandCursor);
        pillA->setToolTip(tr("Set as Primary (A) view"));
        pillA->setStyleSheet(isPrimary ? kPillOn : kPillOff);
        connect(pillA, &QToolButton::clicked, row, [this, viewId] {
            applyPrimaryView(viewId);
        });
        hl->addWidget(pillA, 0);

        auto* pillB = new QToolButton(row);
        pillB->setText(QStringLiteral("B"));
        pillB->setAttribute(Qt::WA_Hover, true);
        pillB->setCursor(Qt::PointingHandCursor);
        pillB->setToolTip(tr("Set as Secondary (B) view for A|B split comparison"));
        pillB->setStyleSheet(isSecondary ? kPillOn : kPillOff);
        connect(pillB, &QToolButton::clicked, row, [this, viewId] {
            applySecondaryView(viewId);
        });
        hl->addWidget(pillB, 0);

        m_overlayViewList->setItemWidget(it, row);
    };

    const QVector<QPair<QString, QVariant>> shadingModes = [this] {
        QVector<QPair<QString, QVariant>> list{
            {tr("Real-Time"), int(PbrPreviewGL::DebugView::Shaded)},
            {tr("Path Traced"), QStringLiteral("pathtraced")},
            {tr("PBR Validation (Albedo)"), int(PbrPreviewGL::DebugView::Validation)},
        };
        if (m_converterMode) {
            list.append({tr("Original (FO4)"), int(PbrPreviewGL::DebugView::NativeFo4)});
            list.append({tr("Original (FO76)"), int(PbrPreviewGL::DebugView::NativeFo76)});
        }
        return list;
    }();

    bool addedShadingHdr = false;
    for (const auto& entry : shadingModes) {
        if (!filter.isEmpty() && !entry.first.contains(filter, Qt::CaseInsensitive)) continue;
        if (!addedShadingHdr) {
            addedShadingHdr = true;
            addSectionHeader(tr("SHADING"));
        }
        addRow(entry.first, entry.second);
    }

    QVector<QPair<QString, QVariant>> channels{
        {tr("Base Color / Diffuse"), int(PbrPreviewGL::DebugView::BaseColor)},
        {tr("Base Metalness"), int(PbrPreviewGL::DebugView::Metallic)},
        {tr("Specular Roughness"), int(PbrPreviewGL::DebugView::Roughness)},
        {tr("Specular Weight"), int(PbrPreviewGL::DebugView::F0)},
        {tr("Geometry Normal"), int(PbrPreviewGL::DebugView::Normals)},
        {tr("Tangent-Space Normal"), int(PbrPreviewGL::DebugView::TangentNormal)},
        {tr("Ambient Occlusion"), int(PbrPreviewGL::DebugView::AmbientOcclusion)},
        {tr("Geometry Opacity"), int(PbrPreviewGL::DebugView::Opacity)},
        {tr("Height / Parallax"), int(PbrPreviewGL::DebugView::Height)},
        {tr("Curvature"), int(PbrPreviewGL::DebugView::Curvature)},
        {tr("Emission Luminance"), int(PbrPreviewGL::DebugView::Emissive)},
        {tr("Emission Color"), int(PbrPreviewGL::DebugView::EmissiveColor)},
        {tr("Emissive Mask"), int(PbrPreviewGL::DebugView::EmissiveMask)},
        {tr("Roughness / Metallic"), int(PbrPreviewGL::DebugView::RoughnessMetallic)},
        {tr("Packed RMAOS"), int(PbrPreviewGL::DebugView::Rmaos)},
        {tr("Layer Coverage"), int(PbrPreviewGL::DebugView::LayerCoverage)},
        {tr("UV Checker"), int(PbrPreviewGL::DebugView::UvChecker)},
        {tr("Wireframe"), int(PbrPreviewGL::DebugView::Wireframe)},
        {tr("Tangent Basis"), int(PbrPreviewGL::DebugView::TangentBasis)},
    };
    if (m_converterMode) {
        channels.append({tr("Source Diffuse"), int(PbrPreviewGL::DebugView::SourceDiffuse)});
        channels.append({tr("Source Specular"), int(PbrPreviewGL::DebugView::SourceSpec)});
        channels.append({tr("Source Normal"), int(PbrPreviewGL::DebugView::SourceNormal)});
    }
    for (const auto& entry : m_customViewEntries)
        channels.append(entry);

    bool addedChanHdr = false;
    for (const auto& entry : channels) {
        if (!filter.isEmpty() && !entry.first.contains(filter, Qt::CaseInsensitive)) continue;
        if (!addedChanHdr) {
            addedChanHdr = true;
            addSectionHeader(tr("CHANNELS"));
        }
        addRow(entry.first, entry.second);
    }
}

void MaterialPreviewWidget::layoutViewportOverlay()
{
    if (!m_overlayDimension || !m_overlayViewBtn || !m_materialCanvas) return;
    const int margin = 10, spacing = 6;
    const int rowH = 26;
    const int dimensionWidth = 38;
    const int splitWidth = 38;
    const int tileWidth = (m_overlayTile && m_overlayTile->isVisible()) ? 38 : 0;
    const int fixedOthers = dimensionWidth + spacing + splitWidth + spacing
        + (tileWidth > 0 ? (tileWidth + spacing) : 0);
    const int maxAvail = std::max(120, m_materialCanvas->width() - margin * 2 - fixedOthers);
    const int channelWidth = std::min(240, maxAvail);

    if (m_overlayChannelLeft && m_overlayChannelLeft->isVisible()) {
        m_overlayChannelLeft->setGeometry(margin, margin, channelWidth, rowH);
        m_overlayChannelLeft->raise();
    }
    if (m_overlayMaterialMode && m_overlayMaterialMode->isVisible()) {
        const int leftX = (m_overlayChannelLeft && m_overlayChannelLeft->isVisible())
            ? (margin + channelWidth + spacing) : margin;
        const int modeW = std::max(m_overlayMaterialMode->sizeHint().width(), 54);
        m_overlayMaterialMode->resize(modeW, rowH);
        m_overlayMaterialMode->move(leftX, margin);
        m_overlayMaterialMode->raise();
    }
    const int right = m_materialCanvas->width() - margin;
    const int bottomY = m_materialCanvas->height() - margin - rowH;
    m_overlayViewBtn->setFixedSize(channelWidth, rowH);
    m_overlayViewBtn->move(right - channelWidth, bottomY);
    const int dimX = right - channelWidth - spacing - dimensionWidth;
    m_overlayDimension->setFixedSize(dimensionWidth, rowH);
    m_overlayDimension->move(dimX, bottomY);
    int nextLeftX = dimX;
    if (m_overlaySplit) {
        m_overlaySplit->setFixedSize(splitWidth, rowH);
        nextLeftX -= (spacing + splitWidth);
        m_overlaySplit->move(nextLeftX, bottomY);
        m_overlaySplit->raise();
    }
    if (m_overlayTile) {
        m_overlayTile->setFixedSize(38, rowH);
        m_overlayTile->move(nextLeftX - spacing - 38, bottomY);
        m_overlayTile->raise();
    }
    m_overlayDimension->raise();
    m_overlayViewBtn->raise();

    // Supplied toolbar along the bottom, centred. Bottom because the top
    // corners are taken and because a brush strip belongs near the thing being
    // painted rather than over it.
    if (m_viewportToolbar && m_viewportToolbar->isVisible()) {
        // sizeHint() is (-1,-1) on a widget with no layout and no content, and
        // subtracting that from the canvas height puts the bar a pixel BELOW
        // the bottom edge — off-screen, with nothing to suggest why. Fall back
        // to whatever size it currently has.
        const QSize hint = m_viewportToolbar->sizeHint();
        const QSize bar(hint.width() > 0 ? hint.width() : m_viewportToolbar->width(),
            hint.height() > 0 ? hint.height() : m_viewportToolbar->height());
        const int width = std::clamp(bar.width(), 1, std::max(1, m_materialCanvas->width() - margin * 2));
        const int height = std::clamp(bar.height(), 1, std::max(1, m_materialCanvas->height() - margin * 2));
        m_viewportToolbar->setGeometry((m_materialCanvas->width() - width) / 2,
            m_materialCanvas->height() - height - margin, width, height);
        m_viewportToolbar->raise();
    }
}

void MaterialPreviewWidget::setViewportToolbar(QWidget* toolbar)
{
    if (m_viewportToolbar == toolbar) return;
    if (m_viewportToolbar) m_viewportToolbar->setParent(nullptr);
    m_viewportToolbar = toolbar;
    if (m_viewportToolbar && m_materialCanvas) {
        m_viewportToolbar->setParent(m_materialCanvas);
        m_viewportToolbar->installEventFilter(this); // re-place it when it resizes
        layoutViewportOverlay();
    }
}

bool MaterialPreviewWidget::isInspectorVisible() const
{
    if (!m_previewSplitter || !m_settingsBottom) return false;
    const QList<int> sz = m_previewSplitter->sizes();
    return m_settingsBottom->isVisible() && (sz.size() < 2 || sz[1] > 0);
}

void MaterialPreviewWidget::setInspectorVisible(bool visible)
{
    if (!m_previewSplitter || !m_settingsBottom) return;
    QList<int> sz = m_previewSplitter->sizes();
    if (sz.size() < 2) return;
    const int total = std::max(1, sz[0] + sz[1]);
    if (!visible) {
        if (sz[1] > 0) m_savedInspectorHeight = sz[1];
        m_previewSplitter->setSizes({total, 0});
    } else {
        m_settingsBottom->show();
        const int want = std::clamp(m_savedInspectorHeight, 180, std::max(220, total / 2));
        m_previewSplitter->setSizes({std::max(160, total - want), want});
    }
    QSettings().setValue(QStringLiteral("Preview/settingsSplitter"), m_previewSplitter->saveState());
    emit inspectorVisibilityChanged(isInspectorVisible());
}

QWidget* MaterialPreviewWidget::detachInspectorPanel()
{
    if (!m_settingsBottom) return nullptr;
    m_settingsBottom->setParent(nullptr);
    m_settingsBottom->show();
    return m_settingsBottom;
}

void MaterialPreviewWidget::attachInspectorPanel(QWidget* panel, bool abovePreview)
{
    if (!m_previewSplitter || !panel) return;
    if (panel->parentWidget() == m_previewSplitter) {
        const int idx = m_previewSplitter->indexOf(panel);
        const int want = abovePreview ? 0 : 1;
        if (idx != want) m_previewSplitter->insertWidget(want, panel);
        panel->show();
        return;
    }
    m_previewSplitter->insertWidget(abovePreview ? 0 : 1, panel);
    m_previewSplitter->setCollapsible(0, abovePreview);
    m_previewSplitter->setCollapsible(1, !abovePreview);
    m_previewSplitter->setSizes({420, 460});
    panel->show();
}

bool MaterialPreviewWidget::eventFilter(QObject* watched,QEvent* event)
{
    if ((watched==m_materialCanvas || watched==m_viewportToolbar)
        && (event->type()==QEvent::Resize || event->type()==QEvent::Show
            || event->type()==QEvent::Hide))
        layoutViewportOverlay();
    return QFrame::eventFilter(watched,event);
}

void PbrPreviewGL::navGizmoLayout(QPointF& center,float& radius,float& ballRadius) const
{
    radius=38.0f;
    ballRadius=10.0f;
    // Top right: Blender-style gizmo placement; view buttons sit at bottom right.
    center=QPointF(width()-radius-18.0,radius+18.0);
}

void PbrPreviewGL::navGizmoBalls(QPointF positions[6],float depths[6]) const
{
    QPointF center;float radius,ballRadius;
    navGizmoLayout(center,radius,ballRadius);
    QMatrix4x4 rotation;rotation.rotate(m_pitch,1,0,0);rotation.rotate(m_yaw,0,1,0);
    const float d=radius-ballRadius;
    // World axis k appears in view space at column k; screen y is flipped,
    // view-space +z points toward the camera.
    for(int k=0;k<3;++k){
        const float sx=rotation(0,k),sy=rotation(1,k),dz=rotation(2,k);
        positions[k*2]=center+QPointF(sx*d,-sy*d);depths[k*2]=dz;
        positions[k*2+1]=center+QPointF(-sx*d,sy*d);depths[k*2+1]=-dz;
    }
}

int PbrPreviewGL::navGizmoHitTest(const QPointF& position) const
{
    QPointF center;float radius,ballRadius;
    navGizmoLayout(center,radius,ballRadius);
    QPointF positions[6];float depths[6];
    navGizmoBalls(positions,depths);
    int best=-1;float bestDepth=-1.0e9f;
    const float hitRadius=ballRadius+3.0f;
    for(int i=0;i<6;++i){
        const QPointF d=position-positions[i];
        if(d.x()*d.x()+d.y()*d.y()<=hitRadius*hitRadius&&depths[i]>bestDepth){best=i;bestDepth=depths[i];}
    }
    if(best>=0)return best;
    const QPointF dc=position-center;
    if(dc.x()*dc.x()+dc.y()*dc.y()<=radius*radius)return 6;
    return -1;
}

void PbrPreviewGL::drawNavGizmo(QPainter& painter)
{
    QPointF center;float radius,ballRadius;
    navGizmoLayout(center,radius,ballRadius);
    painter.setRenderHint(QPainter::Antialiasing,true);
    painter.setRenderHint(QPainter::TextAntialiasing,true);

    // 2D is texture space, so the orbit ball would be meaningless — there is no
    // camera to orbit and no third axis. Show the UV frame instead.
    if(m_flatView){
        // Same ball radius, pen weight, font and label treatment as the 3D
        // gizmo below — the two are the same control in different spaces, so
        // they should not look like two different widgets.
        QFont uvFont=painter.font();
        uvFont.setPixelSize(int(ballRadius*1.35f));
        uvFont.setBold(true);
        painter.setFont(uvFont);
        // U and V share the axis colours X and Y use, since that is what they
        // correspond to; the origin sits where the 3D gizmo's centre ball does.
        const double arm=radius*0.72;
        struct Axis{QPointF tip;QColor color;const char* label;};
        const Axis axes[2]={
            {QPointF(center.x()+arm,center.y()),QColor(226,87,87),"U"},
            {QPointF(center.x(),center.y()-arm),QColor(140,200,75),"V"}};
        for(const Axis& axis:axes){
            QPen pen(axis.color,2.2);
            pen.setCapStyle(Qt::RoundCap);
            painter.setPen(pen);
            painter.drawLine(center,axis.tip);
            painter.setBrush(axis.color);
            painter.setPen(Qt::NoPen);
            painter.drawEllipse(axis.tip,double(ballRadius),double(ballRadius));
            painter.setPen(QColor(20,20,20));
            painter.drawText(QRectF(axis.tip.x()-ballRadius,axis.tip.y()-ballRadius,
                ballRadius*2,ballRadius*2),Qt::AlignCenter,QLatin1String(axis.label));
        }
        return;
    }

    QPointF positions[6];float depths[6];
    navGizmoBalls(positions,depths);
    if(m_navHover>=0||m_navDrag){
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(255,255,255,26));
        painter.drawEllipse(center,radius+3.0,radius+3.0);
    }
    static const QColor axisColors[3]={QColor(226,87,87),QColor(140,200,75),QColor(70,138,235)};
    static const char* axisLabels[3]={"X","Y","Z"};
    int order[6]={0,1,2,3,4,5};
    std::sort(order,order+6,[&depths](int a,int b){return depths[a]<depths[b];});
    QFont font=painter.font();
    font.setPixelSize(int(ballRadius*1.35f));
    font.setBold(true);
    painter.setFont(font);
    for(int index=0;index<6;++index){
        const int i=order[index];
        const int k=i/2;
        const bool positive=!(i&1);
        const bool hover=i==m_navHover;
        const float t=(depths[i]+1.0f)*0.5f;
        const float alpha=0.35f+0.65f*t;
        const QColor color=axisColors[k];
        if(positive){
            const QPointF delta=positions[i]-center;
            const double len=std::hypot(delta.x(),delta.y());
            if(len>double(ballRadius)){
                QColor lineColor=color;lineColor.setAlphaF(alpha);
                QPen pen(lineColor,2.2);
                pen.setCapStyle(Qt::FlatCap);
                painter.setPen(pen);
                painter.drawLine(center,positions[i]-delta*(double(ballRadius)/len));
            }
        }
        if(positive||hover){
            QColor fill=color;fill.setAlphaF(positive?alpha:(0.25f+0.5f*t));
            painter.setBrush(fill);
            painter.setPen(hover?QPen(QColor(255,255,255,230),1.6):QPen(Qt::NoPen));
            painter.drawEllipse(positions[i],double(ballRadius),double(ballRadius));
            if(positive){
                painter.setPen(QColor(20,20,20,int(255*alpha)));
                painter.drawText(QRectF(positions[i].x()-ballRadius,positions[i].y()-ballRadius,ballRadius*2,ballRadius*2),
                    Qt::AlignCenter,QLatin1String(axisLabels[k]));
            }
        }else{
            QColor ring=color;ring.setAlphaF(alpha);
            painter.setBrush(QColor(0,0,0,int(90*alpha)));
            painter.setPen(QPen(ring,1.8));
            painter.drawEllipse(positions[i],double(ballRadius),double(ballRadius));
        }
    }
}

void PbrPreviewGL::drawViewportOverlays(QPainter& painter)
{
    if (m_screenshotMode) return; // captures show the clean render only
    drawSelectionOutlines(painter);
    drawNavGizmo(painter); // orientation lives in the gizmo; the grid stays label-free
    if (m_debugView != DebugView::Wireframe && m_debugSplit > 0.001f) {
        // Divider between the two halves of the split view. In flat view the
        // shader splits on the texture's U, so the line is projected from the
        // plane rather than parked at a screen fraction — otherwise the drawn
        // line and the actual seam drift apart the moment the view moves.
        int splitX = int(std::lround(width() * m_debugSplit));
        int top = 0, bottom = height();
        if (m_flatView) {
            const QMatrix4x4 mvp = projectionMatrix() * viewMatrix() * objectModelMatrix();
            const float u = float(m_debugSplit) * 2.0f - 1.0f;
            const auto project = [&](const QVector4D& point) {
                const QVector4D clip = mvp * point;
                return std::abs(clip.w()) > 1e-6f
                    ? QPointF((clip.x() / clip.w() * 0.5f + 0.5f) * width(),
                              (0.5f - clip.y() / clip.w() * 0.5f) * height())
                    : QPointF(splitX, 0);
            };
            const QPointF a = project(QVector4D(u, 1, 0, 1)), b = project(QVector4D(u, -1, 0, 1));
            splitX = int(std::lround(splitScreenX(m_debugSplit)));
            top = int(std::min(a.y(), b.y()));
            bottom = int(std::max(a.y(), b.y()));
        }
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(QPen(QColor(0, 0, 0, 170), 3.0));
        painter.drawLine(splitX, top, splitX, bottom);
        painter.setPen(QPen(m_splitDrag ? QColor(0x4d, 0x8c, 0xff) : QColor(0xe8, 0xec, 0xf2), 1.0));
        painter.drawLine(splitX, top, splitX, bottom);
    }
    int bottomLeftStackY = height() - 10;
    if (m_vkRenderer && m_vkRenderer->isReady()) {
        const auto& vk = VkContext::shared();
        const QString badge = QStringLiteral("Vulkan 1.2 - %1").arg(vk.deviceName());
        QFont badgeFont = painter.font();
        badgeFont.setPointSizeF(8.0);
        painter.setFont(badgeFont);
        const QFontMetrics fm(badgeFont);
        const int th = fm.height() + 6;
        const int pillTop = bottomLeftStackY - th;
        int rightBound = width() - 10;
        for (QObject* child : children()) {
            auto* w = qobject_cast<QWidget*>(child);
            if (!w || !w->isVisible()) continue;
            const QRect g = w->geometry();
            if (g.bottom() >= pillTop - 2 && g.top() <= bottomLeftStackY + 2 && g.left() > 10)
                rightBound = std::min(rightBound, g.left() - 10);
        }
        const int maxPillW = rightBound - 10;
        if (maxPillW >= 84) {
            const QString shown = fm.elidedText(badge, Qt::ElideRight, std::max(1, maxPillW - 14));
            const int tw = std::min(maxPillW, fm.horizontalAdvance(shown) + 14);
            const QRectF pill(10, pillTop, tw, th);
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(18, 20, 24, 155));
            painter.drawRoundedRect(pill, 4.0, 4.0);
            painter.setPen(QColor(195, 210, 228, 215));
            painter.drawText(pill, Qt::AlignCenter, shown);
        }
        bottomLeftStackY -= (th + 6);
    }
    if(m_pathTraced){
        // Convergence readout for the progressive path-traced render (elide or hide when viewport is very narrow).
        const int lineTop = bottomLeftStackY - 18;
        int ptRight = width() - 10;
        for (QObject* child : children()) {
            auto* w = qobject_cast<QWidget*>(child);
            if (!w || !w->isVisible()) continue;
            const QRect g = w->geometry();
            if (g.bottom() >= lineTop - 2 && g.top() <= bottomLeftStackY + 2 && g.left() > 10)
                ptRight = std::min(ptRight, g.left() - 10);
        }
        const int maxPtW = ptRight - 10;
        if (maxPtW >= 96) {
            painter.setPen(QColor(223,226,230,200));
            const QString denName = activeTraceDenoiserName();
            const QString denTag = denName.isEmpty() ? QString() : (QStringLiteral(" - ") + denName);
            const QString fullPt = m_accumSamples>=m_traceMaxSamples
                ? tr("Converged (%1 spp)%2").arg(m_traceMaxSamples).arg(denTag)
                : tr("%1 / %2 spp%3").arg(m_accumSamples).arg(m_traceMaxSamples).arg(denTag);
            const QString elidedPt = QFontMetrics(painter.font()).elidedText(fullPt, Qt::ElideRight, maxPtW);
            painter.drawText(QRectF(10, lineTop, maxPtW, 18), Qt::AlignLeft|Qt::AlignVCenter, elidedPt);
            bottomLeftStackY -= 20;
        }
    }
    if(m_freeCamera){
        // FPS crosshair + flight hint.
        painter.setRenderHint(QPainter::Antialiasing,true);
        const QPointF center(width()*0.5,height()*0.5);
        painter.setPen(QPen(QColor(240,240,240,220),1.4));
        painter.drawLine(center-QPointF(7,0),center-QPointF(2,0));
        painter.drawLine(center+QPointF(2,0),center+QPointF(7,0));
        painter.drawLine(center-QPointF(0,7),center-QPointF(0,2));
        painter.drawLine(center+QPointF(0,2),center+QPointF(0,7));
        painter.setPen(QColor(223,226,230,220));
        painter.drawText(QRectF(10,bottomLeftStackY-18,width()-20,18),Qt::AlignLeft|Qt::AlignVCenter,
            tr("Free camera - WASD fly - Q/E down/up - Shift boost - wheel speed %1x - LMB confirm - RMB/Esc back")
                .arg(double(m_freeCamSpeed),0,'f',2));
    }
    drawMaskPaintOverlay(painter);
}

void PbrPreviewGL::drawMaskPaintOverlay(QPainter& painter)
{
    // The painted mask, tinted over the texture. Flat view only: the mask lives
    // in UV space and the 2D plane IS the UV square, so one quad-to-quad
    // transform puts it exactly where the texels are. Projecting a UV mask onto
    // arbitrary 3D geometry with QPainter is not something this can do — the
    // brush still works there, it just paints without the tint.
    if(m_flatView&&!m_maskOverlay.isNull()){
        const QMatrix4x4 mvp=projectionMatrix()*viewMatrix()*objectModelMatrix();
        const auto project=[&](float u,float v){
            // The XY plane spans -1..1 in object space for u,v = 0..1, and its
            // V runs UP the screen — verified by --brush-check, not assumed.
            // So no flip here: v=0 is the bottom edge. The mask image's row 0 is
            // v=0 too (MaskPaint::rasterizeFill writes row = uv.y * height), so
            // the quad below lists image (0,0) against the BOTTOM-left corner.
            const QVector4D clip=mvp*QVector4D(u*2.0f-1.0f,v*2.0f-1.0f,0.0f,1.0f);
            if(qFuzzyIsNull(clip.w()))return QPointF(-1,-1);
            return QPointF((clip.x()/clip.w()*0.5f+0.5f)*width(),
                (0.5f-clip.y()/clip.w()*0.5f)*height());
        };
        // Image (0,0) is mask row 0, which is v=0, which is the plane's BOTTOM.
        const QPolygonF target({project(0,0),project(1,0),project(1,1),project(0,1)});
        QTransform transform;
        const QPolygonF source({QPointF(0,0),QPointF(m_maskOverlay.width(),0),
            QPointF(m_maskOverlay.width(),m_maskOverlay.height()),QPointF(0,m_maskOverlay.height())});
        if(QTransform::quadToQuad(source,target,transform)){
            painter.save();
            painter.setRenderHint(QPainter::SmoothPixmapTransform,true);
            painter.setTransform(transform,true);
            painter.drawImage(0,0,tintedMask(m_maskOverlay));
            painter.restore();
        }
    }
    // The brush ring. Sized from the UV radius through the same projection, so
    // it shows the footprint on the TEXTURE rather than a fixed screen circle
    // that lies the moment you zoom.
    if(m_maskPaint&&m_brushCursor.x()>=0){
        double pixels=24.0;
        if(m_flatView){
            const QMatrix4x4 mvp=projectionMatrix()*viewMatrix()*objectModelMatrix();
            const auto projectX=[&](float u){
                const QVector4D clip=mvp*QVector4D(u*2.0f-1.0f,0.0f,0.0f,1.0f);
                return qFuzzyIsNull(clip.w())?0.0:double((clip.x()/clip.w()*0.5f+0.5f)*width());
            };
            pixels=std::abs(projectX(m_maskBrushRadius)-projectX(0.0f));
        }
        pixels=std::clamp(pixels,3.0,double(std::max(width(),height())));
        painter.save();
        painter.setBrush(Qt::NoBrush);
        // Two rings, dark under light, so the cursor stays visible over both a
        // blown-out highlight and a black diffuse.
        painter.setPen(QPen(QColor(0,0,0,150),3.0));
        painter.drawEllipse(m_brushCursor,pixels,pixels);
        painter.setPen(QPen(QColor(255,255,255,220),1.0));
        painter.drawEllipse(m_brushCursor,pixels,pixels);
        painter.restore();
    }
}

QImage PbrPreviewGL::tintedMask(const QImage& mask)
{
    // 0.5 is neutral and draws nothing. Below it forces dielectric and reads
    // red; above forces metal and reads cyan. Opacity tracks distance from
    // neutral, which is exactly the strength applyMetallicCorrection uses, so
    // a faint stroke looks faint.
    const QImage source=mask.convertToFormat(QImage::Format_RGBA8888);
    QImage tint(source.width(),source.height(),QImage::Format_RGBA8888);
    for(int y=0;y<source.height();++y){
        const uchar* in=source.constScanLine(y);
        uchar* out=tint.scanLine(y);
        for(int x=0;x<source.width();++x){
            const float value=in[x*4]/255.0f;
            const float strength=std::clamp(std::abs(value-0.5f)*2.0f,0.0f,1.0f);
            const bool metal=value>=0.5f;
            out[x*4]=metal?40:235;
            out[x*4+1]=metal?200:70;
            out[x*4+2]=metal?235:60;
            out[x*4+3]=uchar(std::lround(strength*150.0f));
        }
    }
    return tint;
}

void PbrPreviewGL::setGridEnabled(bool enabled)
{
    if(m_gridEnabled==enabled)return;
    m_gridEnabled=enabled;update();
}

void PbrPreviewGL::setTrianglePickingEnabled(bool enabled)
{
    m_trianglePicking=enabled;
    setCursor(enabled?Qt::CrossCursor:Qt::ArrowCursor);
    if(!enabled)unsetCursor();
}

QPointF PbrPreviewGL::pickUv(const QPointF& widgetPos) const
{
    // Same raycast as pickTriangle, keeping the barycentric weights it already
    // computes and throws away. Interpolating the vertex UVs with them is what
    // puts a brush stroke on the texel the cursor is over rather than on the
    // triangle's centre.
    float u = 0, v = 0;
    const int triangle = pickTriangle(widgetPos, &u, &v);
    if (triangle < 0) return QPointF(-1, -1);
    const qsizetype base = qsizetype(triangle) * 3;
    if (base + 2 >= m_mesh.indices.size()) return QPointF(-1, -1);
    const QVector2D& a = m_mesh.vertices[int(m_mesh.indices[base])].uv0;
    const QVector2D& b = m_mesh.vertices[int(m_mesh.indices[base + 1])].uv0;
    const QVector2D& c = m_mesh.vertices[int(m_mesh.indices[base + 2])].uv0;
    const QVector2D uv = a * (1.0f - u - v) + b * u + c * v;
    return QPointF(uv.x(), uv.y());
}

void PbrPreviewGL::setMaskPaintEnabled(bool enabled)
{
    if (m_maskPaint == enabled) return;
    m_maskPaint = enabled;
    m_painting = false;
    m_brushCursor = QPointF(-1, -1);
    // The ring has to follow the cursor without a button held, and the 3D view
    // only tracks the mouse when something else asked it to.
    setMouseTracking(true);
    setCursor(enabled ? Qt::BlankCursor : Qt::ArrowCursor);
    update();
}

void PbrPreviewGL::setMaskBrushRadius(float uvRadius)
{
    m_maskBrushRadius = std::clamp(uvRadius, 0.002f, 0.5f);
    update();
}

void PbrPreviewGL::setMaskOverlay(const QImage& mask)
{
    m_maskOverlay = mask;
    update();
}

int PbrPreviewGL::pickTriangle(const QPointF& widgetPos) const
{
    return pickTriangle(widgetPos, nullptr, nullptr);
}

int PbrPreviewGL::pickSubmeshAt(const QPointF& widgetPos) const
{
    const int tri = pickTriangle(widgetPos, nullptr, nullptr);
    if (tri < 0) return -1;
    const int idx = tri * 3;
    for (int i = 0; i < m_mesh.submeshes.size(); ++i) {
        const auto& sm = m_mesh.submeshes[i];
        if (idx >= sm.firstIndex && idx < sm.firstIndex + sm.indexCount)
            return i;
    }
    return -1;
}

void PbrPreviewGL::setSubmeshVisible(int index, bool visible)
{
    if (visible) m_hiddenSubmeshes.remove(index);
    else m_hiddenSubmeshes.insert(index);
    update();
}

bool PbrPreviewGL::isSubmeshVisible(int index) const
{
    return !m_hiddenSubmeshes.contains(index);
}

void PbrPreviewGL::clearHiddenSubmeshes()
{
    m_hiddenSubmeshes.clear();
    m_outlineCacheKey.clear();
    update();
}

void PbrPreviewGL::setSelectedSubmeshes(int primarySubmesh, const QSet<int>& secondarySubmeshes)
{
    if (m_primarySelectedSubmesh == primarySubmesh && m_secondarySelectedSubmeshes == secondarySubmeshes)
        return;
    m_primarySelectedSubmesh = primarySubmesh;
    m_secondarySelectedSubmeshes = secondarySubmeshes;
    m_secondarySelectedSubmeshes.remove(primarySubmesh);
    m_outlineCacheKey.clear();
    update();
}

void PbrPreviewGL::drawSelectionOutlines(QPainter& painter)
{
    if (m_flatView || m_mesh.submeshes.isEmpty()) return;
    if (m_primarySelectedSubmesh < 0 && m_secondarySelectedSubmeshes.isEmpty()) return;
    const int w = width(), h = height();
    if (w < 8 || h < 8) return;

    const QMatrix4x4 mvp = projectionMatrix() * viewMatrix() * objectModelMatrix();
    QByteArray key;
    key.reserve(128);
    key.append(reinterpret_cast<const char*>(mvp.constData()), sizeof(float) * 16);
    key.append(reinterpret_cast<const char*>(&w), sizeof(int));
    key.append(reinterpret_cast<const char*>(&h), sizeof(int));
    key.append(reinterpret_cast<const char*>(&m_primarySelectedSubmesh), sizeof(int));
    QList<int> secSorted(m_secondarySelectedSubmeshes.cbegin(), m_secondarySelectedSubmeshes.cend());
    std::sort(secSorted.begin(), secSorted.end());
    for (int s : secSorted) key.append(reinterpret_cast<const char*>(&s), sizeof(int));
    QList<int> hidSorted(m_hiddenSubmeshes.cbegin(), m_hiddenSubmeshes.cend());
    std::sort(hidSorted.begin(), hidSorted.end());
    key.append('|');
    for (int s : hidSorted) key.append(reinterpret_cast<const char*>(&s), sizeof(int));

    if (key != m_outlineCacheKey || m_outlineOverlay.size() != QSize(w, h)) {
        m_outlineCacheKey = key;
        const int sw = w * 2, sh = h * 2;
        const size_t total = size_t(sw) * size_t(sh);
        m_outlineMask.assign(total, 0u);
        m_outlineDepth.assign(total, 1e9f);

        auto rasterizeSubmesh = [&](int smIdx, uint8_t id) {
            if (smIdx < 0 || smIdx >= m_mesh.submeshes.size() || m_hiddenSubmeshes.contains(smIdx)) return;
            const auto& sm = m_mesh.submeshes[smIdx];
            const int end = std::min(int(m_mesh.indices.size()), sm.firstIndex + sm.indexCount);
            for (int ii = sm.firstIndex; ii + 2 < end; ii += 3) {
                const quint32 i0 = m_mesh.indices[ii], i1 = m_mesh.indices[ii + 1], i2 = m_mesh.indices[ii + 2];
                if (i0 >= quint32(m_mesh.vertices.size()) || i1 >= quint32(m_mesh.vertices.size()) || i2 >= quint32(m_mesh.vertices.size()))
                    continue;
                const QVector4D c0 = mvp * QVector4D(m_mesh.vertices[i0].position, 1.0f);
                const QVector4D c1 = mvp * QVector4D(m_mesh.vertices[i1].position, 1.0f);
                const QVector4D c2 = mvp * QVector4D(m_mesh.vertices[i2].position, 1.0f);
                if (c0.w() <= 1e-4f || c1.w() <= 1e-4f || c2.w() <= 1e-4f) continue;
                const float x0 = (c0.x() / c0.w() * 0.5f + 0.5f) * float(sw);
                const float y0 = (0.5f - c0.y() / c0.w() * 0.5f) * float(sh);
                const float z0 = c0.z() / c0.w();
                const float x1 = (c1.x() / c1.w() * 0.5f + 0.5f) * float(sw);
                const float y1 = (0.5f - c1.y() / c1.w() * 0.5f) * float(sh);
                const float z1 = c1.z() / c1.w();
                const float x2 = (c2.x() / c2.w() * 0.5f + 0.5f) * float(sw);
                const float y2 = (0.5f - c2.y() / c2.w() * 0.5f) * float(sh);
                const float z2 = c2.z() / c2.w();

                const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                if (std::abs(area) < 1e-4f) continue;
                const float invArea = 1.0f / area;

                const int minX = std::max(0, int(std::floor(std::min({x0, x1, x2}))));
                const int maxX = std::min(sw - 1, int(std::ceil(std::max({x0, x1, x2}))));
                const int minY = std::max(0, int(std::floor(std::min({y0, y1, y2}))));
                const int maxY = std::min(sh - 1, int(std::ceil(std::max({y0, y1, y2}))));
                if (minX > maxX || minY > maxY) continue;

                for (int py = minY; py <= maxY; ++py) {
                    const float fy = float(py) + 0.5f;
                    uint8_t* mRow = m_outlineMask.data() + size_t(py) * size_t(sw);
                    float* dRow = m_outlineDepth.data() + size_t(py) * size_t(sw);
                    for (int px = minX; px <= maxX; ++px) {
                        const float fx = float(px) + 0.5f;
                        const float w0 = ((x1 - fx) * (y2 - fy) - (y1 - fy) * (x2 - fx)) * invArea;
                        const float w1 = ((x2 - fx) * (y0 - fy) - (y2 - fy) * (x0 - fx)) * invArea;
                        const float w2 = 1.0f - w0 - w1;
                        if (w0 >= -1e-4f && w1 >= -1e-4f && w2 >= -1e-4f) {
                            const float z = w0 * z0 + w1 * z1 + w2 * z2;
                            if (z < dRow[px]) {
                                dRow[px] = z;
                                mRow[px] = id;
                            }
                        }
                    }
                }
            }
        };

        for (int s : secSorted) rasterizeSubmesh(s, 1u);
        if (m_primarySelectedSubmesh >= 0) rasterizeSubmesh(m_primarySelectedSubmesh, 2u);

        if (m_outlineOverlay.size() != QSize(w, h) || m_outlineOverlay.format() != QImage::Format_ARGB32_Premultiplied)
            m_outlineOverlay = QImage(w, h, QImage::Format_ARGB32_Premultiplied);
        m_outlineOverlay.fill(Qt::transparent);

        // Evaluate 2x supersampled 2-subpixel edge coverage and 2x2 downsample with proper premultiplied alpha
        auto sampleMask = [&](int sx, int sy) -> uint8_t {
            if (sx < 0 || sy < 0 || sx >= sw || sy >= sh) return 0u;
            return m_outlineMask[size_t(sy) * size_t(sw) + size_t(sx)];
        };
        auto edgeAtSub = [&](int sx, int sy) -> uint8_t {
            const uint8_t c = sampleMask(sx, sy);
            // 2-subpixel radius (1.0 logical px stroke) gives crisp, anti-aliased Blender silhouette width
            static constexpr int kOff[12][2] = {
                {-1, 0}, {1, 0}, {0, -1}, {0, 1},
                {-1, -1}, {1, -1}, {-1, 1}, {1, 1},
                {-2, 0}, {2, 0}, {0, -2}, {0, 2}
            };
            uint8_t best = 0u;
            for (const auto& o : kOff) {
                const uint8_t nv = sampleMask(sx + o[0], sy + o[1]);
                if (nv != c && nv > best) best = nv;
            }
            if (best == 2u) return 2u;
            if (best == 1u && c == 0u) return 1u;
            return 0u;
        };

        for (int y = 0; y < h; ++y) {
            auto* dst = reinterpret_cast<QRgb*>(m_outlineOverlay.scanLine(y));
            const int sy0 = y * 2;
            for (int x = 0; x < w; ++x) {
                const int sx0 = x * 2;
                int pHits = 0, sHits = 0;
                for (int dy = 0; dy < 2; ++dy) {
                    for (int dx = 0; dx < 2; ++dx) {
                        const uint8_t e = edgeAtSub(sx0 + dx, sy0 + dy);
                        if (e == 2u) ++pHits;
                        else if (e == 1u) ++sHits;
                    }
                }
                if (pHits > 0) {
                    const int alpha = std::min(255, pHits * 64);
                    dst[x] = qPremultiply(qRgba(255, 168, 52, alpha));
                } else if (sHits > 0) {
                    const int alpha = std::min(255, sHits * 64);
                    dst[x] = qPremultiply(qRgba(224, 82, 38, alpha));
                }
            }
        }
    }

    painter.drawImage(0, 0, m_outlineOverlay);

    // Draw Blender-style origin dots at each selected submesh's actual node/shape origin
    auto drawOriginDot = [&](int smIdx, const QColor& fill) {
        if (smIdx < 0 || smIdx >= m_mesh.submeshes.size() || m_hiddenSubmeshes.contains(smIdx)) return;
        const auto& sm = m_mesh.submeshes[smIdx];
        const QVector4D clip = mvp * QVector4D(sm.origin, 1.0f);
        if (clip.w() <= 1e-4f) return;
        const QPointF pt((clip.x() / clip.w() * 0.5f + 0.5f) * float(w),
                         (0.5f - clip.y() / clip.w() * 0.5f) * float(h));
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(QColor(0x14, 0x15, 0x17, 235), 1.2));
        painter.setBrush(fill);
        painter.drawEllipse(pt, 2.8, 2.8);
    };
    for (int s : secSorted) drawOriginDot(s, QColor(0xe0, 0x52, 0x26));
    if (m_primarySelectedSubmesh >= 0) drawOriginDot(m_primarySelectedSubmesh, QColor(0xff, 0xaa, 0x38));
}

int PbrPreviewGL::pickTriangle(const QPointF& widgetPos, float* outU, float* outV) const
{
    if(!m_mesh.isValid())return -1;
    // Widget point -> world ray, then bring the ray into OBJECT space so the
    // CPU intersection runs against the raw vertex data.
    const float ndcX=float(widgetPos.x())/float(std::max(width(),1))*2.0f-1.0f;
    const float ndcY=1.0f-float(widgetPos.y())/float(std::max(height(),1))*2.0f;
    const QMatrix4x4 inverse=(projectionMatrix()*viewMatrix()).inverted();
    const QVector4D nearPoint4=inverse*QVector4D(ndcX,ndcY,-1.0f,1.0f);
    const QVector4D farPoint4=inverse*QVector4D(ndcX,ndcY,1.0f,1.0f);
    if(qFuzzyIsNull(nearPoint4.w())||qFuzzyIsNull(farPoint4.w()))return -1;
    const QMatrix4x4 modelInverse=objectModelMatrix().inverted();
    const QVector3D origin=modelInverse.map(nearPoint4.toVector3DAffine());
    const QVector3D target=modelInverse.map(farPoint4.toVector3DAffine());
    const QVector3D direction=(target-origin).normalized();

    int best=-1;
    float bestDistance=std::numeric_limits<float>::max();
    for(qsizetype i=0;i+2<m_mesh.indices.size();i+=3){
        const QVector3D& a=m_mesh.vertices[int(m_mesh.indices[i])].position;
        const QVector3D& b=m_mesh.vertices[int(m_mesh.indices[i+1])].position;
        const QVector3D& c=m_mesh.vertices[int(m_mesh.indices[i+2])].position;
        // Möller–Trumbore, two-sided.
        const QVector3D edge1=b-a,edge2=c-a;
        const QVector3D h=QVector3D::crossProduct(direction,edge2);
        const float det=QVector3D::dotProduct(edge1,h);
        if(std::abs(det)<1e-9f)continue;
        const float invDet=1.0f/det;
        const QVector3D s=origin-a;
        const float u=invDet*QVector3D::dotProduct(s,h);
        if(u<0.0f||u>1.0f)continue;
        const QVector3D q=QVector3D::crossProduct(s,edge1);
        const float v=invDet*QVector3D::dotProduct(direction,q);
        if(v<0.0f||u+v>1.0f)continue;
        const float t=invDet*QVector3D::dotProduct(edge2,q);
        if(t>1e-5f&&t<bestDistance){
            bestDistance=t;best=int(i/3);
            if(outU)*outU=u;
            if(outV)*outV=v;
        }
    }
    return best;
}

void PbrPreviewGL::setHighlightTriangles(const QVector<quint32>& triangles)
{
    m_highlightTriangles=triangles;
    m_highlightDirty=true;
    update();
}

void PbrPreviewGL::setFreeCamera(bool enabled)
{
    if(m_freeCamera==enabled)return;
    if(enabled){
        m_freeEye=cameraEye(); // still the orbit camera: seamless hand-off
        m_freeEntryYaw=m_yaw;m_freeEntryPitch=m_pitch;m_freeEntryPan=m_pan;m_freeEntryDistance=m_distance;
    }
    m_freeCamera=enabled;
    m_freeKeys=0;
    if(enabled){
        setFocus();
        grabKeyboard();
        setCursor(Qt::BlankCursor);
        m_recentering=true;
        QCursor::setPos(mapToGlobal(QPoint(width()/2,height()/2)));
        m_freeClock.start();
        m_freeTimer->start();
    }else{
        m_freeTimer->stop();
        releaseKeyboard();
        unsetCursor();
        // Fold the flight back into the orbit model: same rotation, the orbit
        // target sits m_distance ahead of the eye.
        QMatrix4x4 rotation;rotation.rotate(m_pitch,1,0,0);rotation.rotate(m_yaw,0,1,0);
        const QVector3D v=rotation.map(m_freeEye);
        m_distance=std::clamp(v.z(),.25f,25.0f);
        m_pan=QVector2D(-v.x(),-v.y());
        emit cameraChanged();
    }
    update();
}

void PbrPreviewGL::cancelFreeCamera()
{
    if(!m_freeCamera)return;
    m_freeCamera=false;
    m_freeKeys=0;
    m_freeTimer->stop();
    releaseKeyboard();
    unsetCursor();
    // Return to the pose the flight started from.
    m_yaw=m_freeEntryYaw;m_pitch=m_freeEntryPitch;m_pan=m_freeEntryPan;m_distance=m_freeEntryDistance;
    emit cameraChanged();
    update();
}

void PbrPreviewGL::freeCameraTick()
{
    if(!m_freeCamera)return;
    const float dt=std::min(float(m_freeClock.restart())/1000.0f,.1f);
    if(!m_freeKeys){update();return;}
    QMatrix4x4 rotation;rotation.rotate(m_pitch,1,0,0);rotation.rotate(m_yaw,0,1,0);
    const QMatrix4x4 inverse=rotation.inverted();
    const QVector3D forward=inverse.mapVector(QVector3D(0,0,-1));
    const QVector3D right=inverse.mapVector(QVector3D(1,0,0));
    QVector3D move;
    if(m_freeKeys&1u)move+=forward;
    if(m_freeKeys&4u)move-=forward;
    if(m_freeKeys&2u)move-=right;
    if(m_freeKeys&8u)move+=right;
    if(m_freeKeys&16u)move-=QVector3D(0,1,0);
    if(m_freeKeys&32u)move+=QVector3D(0,1,0);
    if(!move.isNull()){
        const float boost=(m_freeKeys&64u)?3.0f:1.0f;
        m_freeEye+=move.normalized()*(2.2f*m_freeCamSpeed*boost*dt);
        update();
    }
}

void PbrPreviewGL::setFov(float degrees)
{
    m_fov = std::clamp(degrees, 20.0f, 90.0f);
    m_accumSamples = 0;
    update();
}

void PbrPreviewGL::setUvTiling(float scale)
{
    m_uvTiling = std::clamp(scale, 0.25f, 8.0f);
    m_accumSamples = 0;
    update();
}

void PbrPreviewGL::setBackgroundBlur(float blur)
{
    m_backgroundBlur = std::clamp(blur, 0.0f, 1.0f);
    m_accumSamples = 0;
    update();
}

void PbrPreviewGL::setWireframeOverlay(bool enabled)
{
    m_wireframeOverlay = enabled;
    update();
}

QMatrix4x4 PbrPreviewGL::projectionMatrix() const
{
    QMatrix4x4 projection; const float aspect=float(std::max(width(),1))/float(std::max(height(),1));
    if(m_projection==Projection::Perspective)projection.perspective(m_fov,aspect,.02f,100.0f);
    else{const float h=1.45f*m_distance/3.2f;projection.ortho(-h*aspect,h*aspect,-h,h,-100.0f,100.0f);}
    return projection;
}

QVector3D PbrPreviewGL::keyDirection() const
{
    const float yaw=qDegreesToRadians(m_keyYaw),pitch=qDegreesToRadians(m_keyPitch),cp=std::cos(pitch);
    return QVector3D(std::sin(yaw)*cp,std::sin(pitch),std::cos(yaw)*cp).normalized();
}


void PbrPreviewGL::setPathTraced(bool enabled)
{
    if (m_pathTraced == enabled) return;
    m_pathTraced = enabled;
    m_accumSamples = 0;
    update();
}

void PbrPreviewGL::setFlatView(bool enabled)
{
    if (m_flatView == enabled) return;
    m_flatView = enabled;
    if (enabled) {
        m_shapeBeforeFlat = m_shape;
        if (m_shape == Shape::Custom && m_mesh.isValid())
            m_meshBeforeFlat = m_mesh;
        setPlaneOptions(PreviewMeshes::PlaneOrientation::XY, true);
        setShape(Shape::Plane);
        setProjection(Projection::Orthographic);
        setAxisView(AxisView::Front);
        // Square the camera explicitly: AxisView::Front sets the intent, but a
        // yaw or pitch carried in from the 3D view would leave the plane
        // skewed, and orbit is locked out from here on so it could never be
        // corrected by hand.
        m_yaw = 0.0f;
        m_pitch = 0.0f;
        frameObject();
    } else {
        if (m_shapeBeforeFlat == Shape::Custom && m_meshBeforeFlat.isValid()) {
            m_shape = Shape::Custom;
            setBaseMesh(m_meshBeforeFlat);
            m_submesh = 0;
        } else {
            setShape(m_shapeBeforeFlat);
        }
        setProjection(Projection::Perspective);
        frameObject();
    }
    emit projectionChanged();
    update();
}

void PbrPreviewGL::setTraceDenoiserMode(int mode)
{
    const int clamped = std::clamp(mode, 0, 3);
    if (m_traceDenoiserMode == clamped) return;
    m_traceDenoiserMode = clamped;
    m_lastTraceFrame = QImage();
    update();
}

QString PbrPreviewGL::activeTraceDenoiserName() const
{
    if (!m_vkRenderer) return QString();
    return m_vkRenderer->activeDenoiserName(static_cast<VkPreviewRenderer::TraceDenoiserMode>(m_traceDenoiserMode));
}

void PbrPreviewGL::setPathTraceSettings(int maxBounces, int maxSamples, float fireflyClamp)
{
    const int b = std::clamp(maxBounces, 1, 8);
    const int s = std::clamp(maxSamples, 16, 2048);
    const float f = std::clamp(fireflyClamp, 1.0f, 100.0f);
    if (m_traceBounces == b && m_traceMaxSamples == s && std::abs(m_traceFireflyClamp - f) < 1e-4f) return;
    const bool needReset = (m_traceBounces != b) || (std::abs(m_traceFireflyClamp - f) >= 1e-4f);
    m_traceBounces = b;
    m_traceMaxSamples = s;
    m_traceFireflyClamp = f;
    if (needReset) m_accumSamples = 0;
    update();
}


bool PbrPreviewGL::ensureVulkanReady()
{
    if (m_vkRenderer && m_vkRenderer->isReady()) return true;
    if (!m_vkRenderer) m_vkRenderer = std::make_unique<VkPreviewRenderer>();
    QString vkErr;
    if (!m_vkRenderer->initialize(&vkErr)) {
        m_shaderErrorLog = QStringLiteral("Vulkan 1.2 initialization failed: %1").arg(vkErr);
        return false;
    }
    m_vkMeshDirty = true;
    m_vkEnvDirty = true;
    return true;
}

QImage PbrPreviewGL::renderVulkanImage(int pixelWidth, int pixelHeight, bool forScreenshot)
{
    if (!ensureVulkanReady()) return {};
    if (m_vkMeshDirty) {
        m_vkRenderer->setMesh(m_mesh);
        m_vkMeshDirty = false;
    }
    if (m_vkEnvDirty) {
        m_vkRenderer->setEnvironment(m_environmentFaces);
        m_vkEnvDirty = false;
    }

    const int soloLayer = (m_uvSet <= 2) ? m_uvSet : 0;
    const QString activeUvSet = (soloLayer == 1) ? QStringLiteral("UV1")
        : ((soloLayer == 2) ? QStringLiteral("UV2") : QStringLiteral("UV0"));
    const QString activePrefix = (soloLayer == 1) ? QStringLiteral("secondary")
        : ((soloLayer == 2) ? QStringLiteral("tertiary") : QStringLiteral("primary"));
    const auto slot = [this, &activeUvSet, &activePrefix](const QString& suffix) {
        return m_document.textureSlot(activeUvSet, activePrefix + suffix);
    };
    const auto specSlot = slot(QStringLiteral("SpecularColor"));
    const QColor specFallback = specSlot.enabled
        ? QColor(specSlot.values.value(QStringLiteral("specular_color")).toString(QStringLiteral("#FFFFFF")))
        : QColor(Qt::white);

    const int hVal = int(std::clamp(m_heightFallback, 0.0f, 1.0f) * 255.0f + 0.5f);
    // Compose extraMasks RGBA (R=anisotropy, G=tangent, B=retroreflection, A=fresnel_rim_mask)
    // Cached by source QImage cacheKeys so Vulkan does not re-upload every frame.
    static qint64 s_extraKeys[3] = {0, 0, 0};
    static QImage s_extraCached;
    QImage extraMasksImg;
    {
        const QImage& anImg = m_specialImages[AnisotropyLayer];
        const QImage& rtImg = m_specialImages[RetroreflectionLayer];
        const QImage& rmImg = m_specialImages[FresnelRimLayer];
        const qint64 k0 = anImg.isNull() ? 0 : anImg.cacheKey();
        const qint64 k1 = rtImg.isNull() ? 0 : rtImg.cacheKey();
        const qint64 k2 = rmImg.isNull() ? 0 : rmImg.cacheKey();
        if (k0 == 0 && k1 == 0 && k2 == 0) {
            s_extraKeys[0] = s_extraKeys[1] = s_extraKeys[2] = 0;
            s_extraCached = QImage();
        } else if (k0 == s_extraKeys[0] && k1 == s_extraKeys[1] && k2 == s_extraKeys[2] && !s_extraCached.isNull()) {
            extraMasksImg = s_extraCached;
        } else {
            const int w = std::max({anImg.width(), rtImg.width(), rmImg.width(), 1});
            const int h = std::max({anImg.height(), rtImg.height(), rmImg.height(), 1});
            const QImage an = anImg.isNull() ? QImage() : anImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
            const QImage rt = rtImg.isNull() ? QImage() : rtImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
            const QImage rm = rmImg.isNull() ? QImage() : rmImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
            extraMasksImg = QImage(w, h, QImage::Format_RGBA8888);
            for (int y = 0; y < h; ++y) {
                uchar* dst = extraMasksImg.scanLine(y);
                const uchar* pAn = an.isNull() ? nullptr : an.constScanLine(y);
                const uchar* pRt = rt.isNull() ? nullptr : rt.constScanLine(y);
                const uchar* pRm = rm.isNull() ? nullptr : rm.constScanLine(y);
                for (int x = 0; x < w; ++x) {
                    dst[x * 4 + 0] = pAn ? pAn[x * 4 + 0] : 255;
                    dst[x * 4 + 1] = pAn ? pAn[x * 4 + 1] : 0;
                    dst[x * 4 + 2] = pRt ? pRt[x * 4 + 0] : 255;
                    dst[x * 4 + 3] = pRm ? pRm[x * 4 + 0] : 255;
                }
            }
            s_extraKeys[0] = k0; s_extraKeys[1] = k1; s_extraKeys[2] = k2;
            s_extraCached = extraMasksImg;
        }
    }
    // Compose bentAndDist RGBA (RG=bentNormal, BA=distortion RG offset field)
    static qint64 s_bdKeys[2] = {0, 0};
    static QImage s_bdCached;
    QImage bentAndDistImg;
    {
        const QImage& bnImg = m_specialImages[BentNormalLayer];
        const QImage& dsImg = m_specialImages[DistortionLayer];
        const qint64 k0 = bnImg.isNull() ? 0 : bnImg.cacheKey();
        const qint64 k1 = dsImg.isNull() ? 0 : dsImg.cacheKey();
        if (k0 == 0 && k1 == 0) {
            s_bdKeys[0] = s_bdKeys[1] = 0;
            s_bdCached = QImage();
        } else if (k0 == s_bdKeys[0] && k1 == s_bdKeys[1] && !s_bdCached.isNull()) {
            bentAndDistImg = s_bdCached;
        } else {
            const int w = std::max({bnImg.width(), dsImg.width(), 1});
            const int h = std::max({bnImg.height(), dsImg.height(), 1});
            const QImage bn = bnImg.isNull() ? QImage() : bnImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
            const QImage ds = dsImg.isNull() ? QImage() : dsImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
            bentAndDistImg = QImage(w, h, QImage::Format_RGBA8888);
            for (int y = 0; y < h; ++y) {
                uchar* dst = bentAndDistImg.scanLine(y);
                const uchar* pBn = bn.isNull() ? nullptr : bn.constScanLine(y);
                const uchar* pDs = ds.isNull() ? nullptr : ds.constScanLine(y);
                for (int x = 0; x < w; ++x) {
                    dst[x * 4 + 0] = pBn ? pBn[x * 4 + 0] : 128;
                    dst[x * 4 + 1] = pBn ? pBn[x * 4 + 1] : 128;
                    dst[x * 4 + 2] = pDs ? pDs[x * 4 + 0] : 128;
                    dst[x * 4 + 3] = pDs ? pDs[x * 4 + 1] : 128;
                }
            }
            s_bdKeys[0] = k0; s_bdKeys[1] = k1;
            s_bdCached = bentAndDistImg;
        }
    }
    auto inputOn = [](const Pbr::TextureSlotState& st, const QString& param) -> bool {
        if (!st.enabled) return false;
        const QString ek = param + QStringLiteral("_enabled");
        return st.values.contains(ek) ? st.values.value(ek).toBool(true) : true;
    };
    const auto dynSlot = slot(QStringLiteral("DynamicNormal"));
    const bool dynOn = inputOn(dynSlot, QStringLiteral("dynamic_normal")) && !m_specialImages[DynamicNormalLayer].isNull() && !dynSlot.path.trimmed().isEmpty();
    QImage effectiveNormalImg = m_normalImage;
    if (dynOn) {
        if (effectiveNormalImg.isNull() || m_overrideNormal) {
            effectiveNormalImg = m_specialImages[DynamicNormalLayer];
        } else {
            const int w = std::max(effectiveNormalImg.width(), m_specialImages[DynamicNormalLayer].width());
            const int h = std::max(effectiveNormalImg.height(), m_specialImages[DynamicNormalLayer].height());
            const QImage n0 = effectiveNormalImg.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
            const QImage n1 = m_specialImages[DynamicNormalLayer].scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
            effectiveNormalImg = QImage(w, h, QImage::Format_RGBA8888);
            for (int y = 0; y < h; ++y) {
                uchar* dst = effectiveNormalImg.scanLine(y);
                const uchar* p0 = n0.constScanLine(y);
                const uchar* p1 = n1.constScanLine(y);
                for (int x = 0; x < w; ++x) {
                    const float x0 = (p0[x * 4 + 0] / 255.0f) * 2.0f - 1.0f;
                    const float y0 = (p0[x * 4 + 1] / 255.0f) * 2.0f - 1.0f;
                    const float x1 = (p1[x * 4 + 0] / 255.0f) * 2.0f - 1.0f;
                    const float y1 = (p1[x * 4 + 1] / 255.0f) * 2.0f - 1.0f;
                    const float bx = std::clamp((x0 + x1) * 0.5f + 0.5f, 0.0f, 1.0f);
                    const float by = std::clamp((y0 + y1) * 0.5f + 0.5f, 0.0f, 1.0f);
                    dst[x * 4 + 0] = uchar(bx * 255.0f + 0.5f);
                    dst[x * 4 + 1] = uchar(by * 255.0f + 0.5f);
                    dst[x * 4 + 2] = p0[x * 4 + 2];
                    dst[x * 4 + 3] = p0[x * 4 + 3];
                }
            }
        }
    }
    // Extended texture maps (slots 13..19) for all 20 scalar-only OpenPBR inputs
    auto hasSwapPathExt = [](const Pbr::TextureSlotState& st, const QString& swapKey) {
        return !st.values.value(swapKey).toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
    };
    auto loadSlotImg = [&](const Pbr::TextureSlotState& st) -> QImage {
        return loadTexture(st, m_textureRoot);
    };
    auto packChannel = [](const QImage& a, int aCh, uchar aDef,
                          const QImage& b, int bCh, uchar bDef,
                          const QImage& c, int cCh, uchar cDef,
                          const QImage& d, int dCh, uchar dDef) -> QImage {
        const int w = std::max({a.width(), b.width(), c.width(), d.width(), 0});
        const int h = std::max({a.height(), b.height(), c.height(), d.height(), 0});
        if (w <= 0 || h <= 0) return {};
        auto prep = [w, h](const QImage& img) -> QImage {
            if (img.isNull()) return {};
            QImage r = (img.width() == w && img.height() == h) ? img : img.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            return (r.format() == QImage::Format_RGBA8888) ? r : r.convertToFormat(QImage::Format_RGBA8888);
        };
        const QImage pa = prep(a), pb = prep(b), pc = prep(c), pd = prep(d);
        QImage out(w, h, QImage::Format_RGBA8888);
        for (int y = 0; y < h; ++y) {
            uchar* dst = out.scanLine(y);
            const uchar* sa = pa.isNull() ? nullptr : pa.constScanLine(y);
            const uchar* sb = pb.isNull() ? nullptr : pb.constScanLine(y);
            const uchar* sc = pc.isNull() ? nullptr : pc.constScanLine(y);
            const uchar* sd = pd.isNull() ? nullptr : pd.constScanLine(y);
            for (int x = 0; x < w; ++x) {
                dst[x * 4 + 0] = sa ? sa[x * 4 + aCh] : aDef;
                dst[x * 4 + 1] = sb ? sb[x * 4 + bCh] : bDef;
                dst[x * 4 + 2] = sc ? sc[x * 4 + cCh] : cDef;
                dst[x * 4 + 3] = sd ? sd[x * 4 + dCh] : dDef;
            }
        }
        return out;
    };
    const auto txSlotExt = slot(QStringLiteral("Transmission"));
    const auto txScatSlotExt = slot(QStringLiteral("TransmissionScatter"));
    const auto txParamsSlotExt = slot(QStringLiteral("TransmissionParams"));
    const auto coatColSlotExt = slot(QStringLiteral("CoatColor"));
    const auto coatParamsSlotExt = slot(QStringLiteral("CoatParams"));
    const auto fuzzColSlotExt = slot(QStringLiteral("FuzzColor"));
    const auto sssParamsSlotExt = slot(QStringLiteral("SubsurfaceParams"));
    const auto baseExtrasSlotExt = slot(QStringLiteral("BaseExtras"));
    const auto emParamsSlotExt = slot(QStringLiteral("EmissiveParams"));
    const auto tfParamsSlotExt = slot(QStringLiteral("ThinFilmParams"));
    const auto retroSlotExt = slot(QStringLiteral("Retroreflection"));

    const QImage txImg = loadSlotImg(txSlotExt);
    const QImage txScatRaw = loadSlotImg(txScatSlotExt);
    const QImage retroRaw = loadSlotImg(retroSlotExt);
    const QImage coatColRaw = loadSlotImg(coatColSlotExt);
    const QImage coatParamsRaw = loadSlotImg(coatParamsSlotExt);
    const QImage fuzzColImg = loadSlotImg(fuzzColSlotExt);
    const QImage sssParamsImg = loadSlotImg(sssParamsSlotExt);
    const QImage baseExtrasRaw = loadSlotImg(baseExtrasSlotExt);
    const QImage emParamsRaw = loadSlotImg(emParamsSlotExt);
    const QImage tfParamsRaw = loadSlotImg(tfParamsSlotExt);
    const QImage txParamsRaw = loadSlotImg(txParamsSlotExt);

    // Cache composite extended slots by source cache keys
    static qint64 s_extKeys[10] = {};
    static QImage s_txScatPacked, s_coatColPacked, s_misc1Packed, s_misc2Packed;
    const qint64 curExtKeys[10] = {
        txScatRaw.isNull() ? 0 : txScatRaw.cacheKey(),
        retroRaw.isNull() ? 0 : retroRaw.cacheKey(),
        coatColRaw.isNull() ? 0 : coatColRaw.cacheKey(),
        coatParamsRaw.isNull() ? 0 : coatParamsRaw.cacheKey(),
        baseExtrasRaw.isNull() ? 0 : baseExtrasRaw.cacheKey(),
        emParamsRaw.isNull() ? 0 : emParamsRaw.cacheKey(),
        tfParamsRaw.isNull() ? 0 : tfParamsRaw.cacheKey(),
        txParamsRaw.isNull() ? 0 : txParamsRaw.cacheKey(),
        0, 0
    };
    if (std::memcmp(s_extKeys, curExtKeys, sizeof(s_extKeys)) != 0) {
        std::memcpy(s_extKeys, curExtKeys, sizeof(s_extKeys));
        s_txScatPacked = packChannel(txScatRaw, 0, 0, txScatRaw, 1, 0, txScatRaw, 2, 0, retroRaw, 1, 64);
        s_coatColPacked = packChannel(coatColRaw, 0, 255, coatColRaw, 1, 255, coatColRaw, 2, 255, coatParamsRaw, 2, 0);
        s_misc1Packed = packChannel(baseExtrasRaw, 0, 255, baseExtrasRaw, 1, 0, emParamsRaw, 0, 255, tfParamsRaw, 0, 51);
        s_misc2Packed = packChannel(coatParamsRaw, 0, 77, coatParamsRaw, 1, 255, txParamsRaw, 0, 0, txParamsRaw, 1, 128);
    }

    // Combined Material (m_uvSet == 3): composite UV1 & UV2 over UV0 on CPU (cached by image keys & composition params)
    QImage effectiveBaseImg = m_baseImage;
    QImage effectiveRmaosImg = m_rmaosImage;
    QImage effectiveEmissiveImg = m_emissiveImage;
    if (m_uvSet == 3 && (m_secondaryLayerActive || m_tertiaryLayerActive)) {
        QByteArray compKey;
        auto appendVal = [&compKey](const auto& v) {
            compKey.append(reinterpret_cast<const char*>(&v), sizeof(v));
        };
        const qint64 imgKeys[] = {
            effectiveBaseImg.cacheKey(), effectiveNormalImg.cacheKey(),
            effectiveRmaosImg.cacheKey(), effectiveEmissiveImg.cacheKey(),
            m_secondaryBaseImage.cacheKey(), m_secondaryNormalImage.cacheKey(),
            m_secondaryRmaosImage.cacheKey(), m_secondaryEmissiveImage.cacheKey(),
            m_layerCoverageImage.cacheKey(),
            m_tertiaryBaseImage.cacheKey(), m_tertiaryNormalImage.cacheKey(),
            m_tertiaryRmaosImage.cacheKey(), m_tertiaryEmissiveImage.cacheKey(),
            m_tertiaryCoverageImage.cacheKey(),
        };
        compKey.append(reinterpret_cast<const char*>(imgKeys), sizeof(imgKeys));
        const QRgb colorKeys[] = {
            m_baseColor.rgba(), m_normalColor.rgba(), m_emissiveColor.rgba(),
            m_secondaryBaseColor.rgba(), m_secondaryNormalColor.rgba(), m_secondaryEmissiveColor.rgba(),
            m_tertiaryBaseColor.rgba(), m_tertiaryNormalColor.rgba(), m_tertiaryEmissiveColor.rgba(),
        };
        compKey.append(reinterpret_cast<const char*>(colorKeys), sizeof(colorKeys));
        const float floatKeys[] = {
            m_roughness, m_metallic, m_ao, m_specularWeight,
            m_secondaryRoughness, m_secondaryMetallic, m_secondaryAo, m_secondarySpecularWeight, m_secondaryEmissiveIntensity,
            m_hasLayerCoverage ? m_layerCoverageFallback : m_constantCoverage, m_coverageBias, m_coverageContrast, m_coverageSoftness,
            m_tertiaryRoughness, m_tertiaryMetallic, m_tertiaryAo, m_tertiarySpecularWeight, m_tertiaryEmissiveIntensity,
            m_hasTertiaryCoverage ? m_tertiaryCoverageFallback : m_tConstantCoverage, m_tCoverageBias, m_tCoverageContrast, m_tCoverageSoftness,
        };
        compKey.append(reinterpret_cast<const char*>(floatKeys), sizeof(floatKeys));
        appendVal(m_secondaryLayerActive);
        appendVal(m_tertiaryLayerActive);

        static QByteArray s_combinedKey;
        static QImage s_combinedBase, s_combinedNormal, s_combinedRmaos, s_combinedEmissive;
        if (compKey == s_combinedKey) {
            effectiveBaseImg = s_combinedBase;
            effectiveNormalImg = s_combinedNormal;
            effectiveRmaosImg = s_combinedRmaos;
            effectiveEmissiveImg = s_combinedEmissive;
        } else {
            auto compositeLayer = [](const QImage& baseImg, const QColor& baseDef,
                                     const QImage& overImg, const QColor& overDef,
                                     const QImage& covImg, float constCov, float bias, float contrast, float softness,
                                     bool isNormal) -> QImage {
                if (overImg.isNull() && overDef == baseDef && constCov <= 1e-4f) return baseImg;
                const int w = std::max({baseImg.width(), overImg.width(), covImg.width(), 64});
                const int h = std::max({baseImg.height(), overImg.height(), covImg.height(), 64});
                auto prep = [w, h](const QImage& img) -> QImage {
                    if (img.isNull()) return {};
                    QImage r = (img.width() == w && img.height() == h) ? img : img.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                    return (r.format() == QImage::Format_RGBA8888) ? r : r.convertToFormat(QImage::Format_RGBA8888);
                };
                const QImage pb = prep(baseImg), po = prep(overImg), pc = prep(covImg);
                QImage out(w, h, QImage::Format_RGBA8888);
                const uchar bDef[4] = {uchar(baseDef.red()), uchar(baseDef.green()), uchar(baseDef.blue()), uchar(baseDef.alpha())};
                const uchar oDef[4] = {uchar(overDef.red()), uchar(overDef.green()), uchar(overDef.blue()), uchar(overDef.alpha())};
                const float soft = std::max(softness, 1e-3f);
                for (int y = 0; y < h; ++y) {
                    uchar* dst = out.scanLine(y);
                    const uchar* sb = pb.isNull() ? nullptr : pb.constScanLine(y);
                    const uchar* so = po.isNull() ? nullptr : po.constScanLine(y);
                    const uchar* sc = pc.isNull() ? nullptr : pc.constScanLine(y);
                    for (int x = 0; x < w; ++x) {
                        const float rawCov = sc ? (sc[x * 4 + 0] / 255.0f) : constCov;
                        float t = (rawCov - 0.5f) * contrast + 0.5f + bias;
                        t = std::clamp((t - (0.5f - soft * 0.5f)) / soft, 0.0f, 1.0f);
                        t = t * t * (3.0f - 2.0f * t);
                        for (int c = 0; c < 4; ++c) {
                            const float bv = sb ? sb[x * 4 + c] : bDef[c];
                            const float ov = so ? so[x * 4 + c] : oDef[c];
                            const float v = (isNormal && c == 3) ? bv : (bv + (ov - bv) * t);
                            dst[x * 4 + c] = uchar(std::clamp(v + 0.5f, 0.0f, 255.0f));
                        }
                    }
                }
                return out;
            };
            if (m_secondaryLayerActive) {
                const float cCov = m_hasLayerCoverage ? m_layerCoverageFallback : m_constantCoverage;
                effectiveBaseImg = compositeLayer(effectiveBaseImg, m_baseColor, m_secondaryBaseImage, m_secondaryBaseColor,
                    m_layerCoverageImage, cCov, m_coverageBias, m_coverageContrast, m_coverageSoftness, false);
                effectiveNormalImg = compositeLayer(effectiveNormalImg, m_normalColor, m_secondaryNormalImage, m_secondaryNormalColor,
                    m_layerCoverageImage, cCov, m_coverageBias, m_coverageContrast, m_coverageSoftness, true);
                effectiveRmaosImg = compositeLayer(effectiveRmaosImg, QColor::fromRgbF(m_roughness, m_metallic, m_ao, m_specularWeight),
                    m_secondaryRmaosImage, QColor::fromRgbF(m_secondaryRoughness, m_secondaryMetallic, m_secondaryAo, m_secondarySpecularWeight),
                    m_layerCoverageImage, cCov, m_coverageBias, m_coverageContrast, m_coverageSoftness, false);
                if (!m_secondaryEmissiveImage.isNull() || m_secondaryEmissiveIntensity > 1e-4f)
                    effectiveEmissiveImg = compositeLayer(effectiveEmissiveImg, m_emissiveColor, m_secondaryEmissiveImage, m_secondaryEmissiveColor,
                        m_layerCoverageImage, cCov, m_coverageBias, m_coverageContrast, m_coverageSoftness, false);
            }
            if (m_tertiaryLayerActive) {
                const float cCov = m_hasTertiaryCoverage ? m_tertiaryCoverageFallback : m_tConstantCoverage;
                effectiveBaseImg = compositeLayer(effectiveBaseImg, m_baseColor, m_tertiaryBaseImage, m_tertiaryBaseColor,
                    m_tertiaryCoverageImage, cCov, m_tCoverageBias, m_tCoverageContrast, m_tCoverageSoftness, false);
                effectiveNormalImg = compositeLayer(effectiveNormalImg, m_normalColor, m_tertiaryNormalImage, m_tertiaryNormalColor,
                    m_tertiaryCoverageImage, cCov, m_tCoverageBias, m_tCoverageContrast, m_tCoverageSoftness, true);
                effectiveRmaosImg = compositeLayer(effectiveRmaosImg, QColor::fromRgbF(m_roughness, m_metallic, m_ao, m_specularWeight),
                    m_tertiaryRmaosImage, QColor::fromRgbF(m_tertiaryRoughness, m_tertiaryMetallic, m_tertiaryAo, m_tertiarySpecularWeight),
                    m_tertiaryCoverageImage, cCov, m_tCoverageBias, m_tCoverageContrast, m_tCoverageSoftness, false);
                if (!m_tertiaryEmissiveImage.isNull() || m_tertiaryEmissiveIntensity > 1e-4f)
                    effectiveEmissiveImg = compositeLayer(effectiveEmissiveImg, m_emissiveColor, m_tertiaryEmissiveImage, m_tertiaryEmissiveColor,
                        m_tertiaryCoverageImage, cCov, m_tCoverageBias, m_tCoverageContrast, m_tCoverageSoftness, false);
            }
            s_combinedKey = compKey;
            s_combinedBase = effectiveBaseImg;
            s_combinedNormal = effectiveNormalImg;
            s_combinedRmaos = effectiveRmaosImg;
            s_combinedEmissive = effectiveEmissiveImg;
        }
    }

    m_vkRenderer->setTextures(
        effectiveBaseImg, m_baseColor,
        effectiveNormalImg, m_normalColor,
        effectiveRmaosImg, QColor::fromRgbF(m_roughness, m_metallic, m_ao, m_specularWeight),
        effectiveEmissiveImg, m_emissiveColor,
        m_specialImages[SpecularColorLayer], specFallback,
        m_heightImage, QColor(hVal, hVal, hVal),
        m_specialImages[SubsurfaceLayer], Qt::white,
        m_specialImages[ClearcoatLayer], QColor(128, 128, 25, 255),
        m_specialImages[SurfaceEffectsLayer], QColor(255, 255, 128, 255),
        m_specialImages[TintMaskLayer], QColor(0, 0, 0, 0),
        m_specialImages[DetailNormalLayer], QColor(128, 128, 255, 255),
        bentAndDistImg, QColor(128, 128, 128, 128),
        extraMasksImg, QColor(255, 0, 255, 255),
        txImg, QColor(255, 255, 255, 255),
        s_txScatPacked, QColor(0, 0, 0, 64),
        s_coatColPacked, QColor(255, 255, 255, 0),
        fuzzColImg, QColor(255, 255, 255, 128),
        sssParamsImg, QColor(255, 255, 128, 255),
        s_misc1Packed, QColor(255, 0, 255, 51),
        s_misc2Packed, QColor(77, 255, 0, 128));

    if (m_companionsDirty && m_vkRenderer) {
        QVector<VkPreviewRenderer::CompanionMaterialData> vkComp;
        vkComp.reserve(m_companions.size());
        for (const auto& c : m_companions) {
            VkPreviewRenderer::CompanionMaterialData d;
            d.cacheKey = c.cacheKey;
            d.base = c.baseImage;
            d.normal = c.normalImage;
            d.rmaos = c.rmaosImage;
            d.emissive = c.emissiveImage;
            d.envCubeFaces = c.envCubeFaces;
            d.specularColor = c.specularColor;
            d.iblIntensity = c.iblIntensity;
            d.baseFallback = QColor::fromRgbF(std::clamp(c.baseFallback.x(), 0.0f, 1.0f),
                                              std::clamp(c.baseFallback.y(), 0.0f, 1.0f),
                                              std::clamp(c.baseFallback.z(), 0.0f, 1.0f));
            d.tint = c.tint;
            d.opacity = c.opacity;
            d.colorScale = c.colorScale;
            d.roughness = c.roughness;
            d.metallic = c.metallic;
            d.ao = c.ao;
            d.specularWeight = c.specularWeight;
            d.normalStrength = c.normalStrength * c.globalNormalStrength;
            d.normalFallback = QColor::fromRgbF(std::clamp(c.normalFallback.x(), 0.0f, 1.0f),
                                                std::clamp(c.normalFallback.y(), 0.0f, 1.0f),
                                                std::clamp(c.normalFallback.z(), 0.0f, 1.0f));
            d.emissiveColor = QColor::fromRgbF(std::clamp(c.emissiveColor.x(), 0.0f, 1.0f),
                                               std::clamp(c.emissiveColor.y(), 0.0f, 1.0f),
                                               std::clamp(c.emissiveColor.z(), 0.0f, 1.0f));
            d.emissiveIntensity = c.emissiveIntensity;
            d.emissiveMask = c.emissiveMask;
            d.uvTransform = c.uvTransform;
            d.uvRotation = c.uvRotation;
            d.compositionMode = c.compositionMode;
            d.globalOpacity = c.globalOpacity;
            d.alphaThreshold = c.alphaThreshold;
            d.hasBase = c.hasBase;
            d.hasNormal = c.hasNormal;
            d.hasRmaos = c.hasRmaos;
            d.hasEmissive = c.hasEmissive;
            d.overrideBaseColor = c.overrideBaseColor;
            d.overrideOpacity = c.overrideOpacity;
            d.overrideNormal = c.overrideNormal;
            d.useRoughness = c.useRoughness;
            d.useMetallic = c.useMetallic;
            d.useAo = c.useAo;
            d.useSpecularWeight = c.useSpecularWeight;
            d.overrideEmissiveColor = c.overrideEmissiveColor;
            d.overrideEmissiveMask = c.overrideEmissiveMask;
            vkComp.push_back(std::move(d));
        }
        m_vkRenderer->setCompanionMaterials(vkComp);
        m_companionsDirty = false;
    }

    VkPreviewRenderer::RenderParams p{};
    p.width = std::max(16, pixelWidth);
    p.height = std::max(16, pixelHeight);
    if (!m_flatView && !m_mesh.submeshes.isEmpty()
        && (!m_companions.empty() || !m_hiddenSubmeshes.isEmpty())) {
        for (int i = 0; i < m_mesh.submeshes.size(); ++i) {
            if (m_hiddenSubmeshes.contains(i)) continue;
            int compIdx = -1;
            for (int c = 0; c < int(m_companions.size()); ++c) {
                if (m_companions[c].submeshes.contains(i)) { compIdx = c; break; }
            }
            const auto& sm = m_mesh.submeshes[i];
            if (sm.indexCount > 0)
                p.submeshDraws.push_back({uint32_t(sm.firstIndex), uint32_t(sm.indexCount), compIdx});
        }
        // If all submeshes are hidden, push a zero-count sentinel so renderer skips drawing instead of falling back to full mesh.
        if (p.submeshDraws.isEmpty())
            p.submeshDraws.push_back({0u, 0u, -1});
    }
    p.msaaSamples = m_msaaSamples;
    p.backgroundMode = m_flatView ? 5 : int(m_background);
    p.backgroundBlur = m_flatView ? 0.0f : m_backgroundBlur;
    p.drawGround = m_groundEnabled && !m_flatView;
    p.groundColor = m_groundColor;
    p.groundScale = m_groundScale;
    p.drawGrid = m_gridEnabled && !m_flatView;
    p.wireframe = (m_debugView == DebugView::Wireframe);
    p.wireframeOverlay = m_wireframeOverlay && !m_flatView;
    p.uniforms.uPreviewExtra[0] = m_flatView ? 1.0f : m_uvTiling;
    p.uniforms.uPreviewExtra[1] = 0.0f;
    p.uniforms.uPreviewExtra[2] = m_derivedEnvironmentShadow ? (m_cachedEnvironmentLight.sunFlux * m_environmentIntensity) : 0.0f;
    p.uniforms.uPreviewExtra[3] = 0.0f;
    p.bloomEnabled = m_bloomEnabled && m_debugView == DebugView::Shaded && m_debugViewLeft == DebugView::Shaded;
    p.bloomStrength = m_bloomStrength;
    p.glareEnabled = m_glareEnabled;
    p.glareFNumber = m_glareFNumber;
    p.ssaoEnabled = m_ssaoEnabled && !m_flatView && m_debugView == DebugView::Shaded && m_debugViewLeft == DebugView::Shaded;
    p.ssaoStrength = m_ssaoStrength;
    p.model = objectModelMatrix();
    if (m_flatView && m_flatTiling > 1) {
        p.model.scale(float(m_flatTiling), float(m_flatTiling), 1.0f);
    }
    const QMatrix4x4 view = viewMatrix();
    const QMatrix4x4 proj = projectionMatrix();
    p.viewProj = proj * view;
    p.invViewProj = p.viewProj.inverted();

    const QVector3D lightDir = keyDirection();
    // For low-horizon EXR maps (e.g. Sunrise at 0.3° elevation), a near-horizontal shadow frustum
    // shoots shadows far beyond the 5-unit ground plane. Clamp the shadow-casting elevation to >= 12°
    // when lighting is derived from the EXR so the sun still casts a crisp long shadow in the exact
    // EXR azimuth direction.
    QVector3D shadowDir = lightDir;
    if (m_derivedEnvironmentShadow && m_keyPitch < 12.0f) {
        const float yaw = qDegreesToRadians(m_keyYaw);
        const float pitch = qDegreesToRadians(12.0f);
        const float cp = std::cos(pitch);
        shadowDir = QVector3D(std::sin(yaw) * cp, std::sin(pitch), std::cos(yaw) * cp).normalized();
    }
    const QVector3D up = std::abs(QVector3D::dotProduct(shadowDir, QVector3D(0, 1, 0))) > 0.95f
        ? QVector3D(0, 0, 1) : QVector3D(0, 1, 0);
    QMatrix4x4 lightView, lightProj;
    lightView.lookAt(shadowDir * 6.0f, QVector3D(), up);
    lightProj.ortho(-5.2f, 5.2f, -5.2f, 5.2f, 0.1f, 12.0f);
    QMatrix4x4 vkDepthRemap;
    vkDepthRemap.scale(1.0f, 1.0f, 0.5f);
    vkDepthRemap(2, 3) = 0.5f;
    p.lightViewProj = vkDepthRemap * lightProj * lightView;

    const QVector3D eye = cameraEye();
    p.uniforms.uCameraPos[0] = eye.x();
    p.uniforms.uCameraPos[1] = eye.y();
    p.uniforms.uCameraPos[2] = eye.z();
    p.uniforms.uCameraPos[3] = m_exposure;

    p.uniforms.uKeyDirIntensity[0] = lightDir.x();
    p.uniforms.uKeyDirIntensity[1] = lightDir.y();
    p.uniforms.uKeyDirIntensity[2] = lightDir.z();
    p.uniforms.uKeyDirIntensity[3] = effectiveKeyIntensity();

    p.uniforms.uKeyColor[0] = float(m_keyColor.redF());
    p.uniforms.uKeyColor[1] = float(m_keyColor.greenF());
    p.uniforms.uKeyColor[2] = float(m_keyColor.blueF());
    p.uniforms.uKeyColor[3] = m_environmentIntensity;

    auto dirFromAngles = [](float yawDeg, float pitchDeg) {
        const float y = qDegreesToRadians(yawDeg), pt = qDegreesToRadians(pitchDeg), cp = std::cos(pt);
        return QVector3D(std::sin(y) * cp, std::sin(pt), std::cos(y) * cp).normalized();
    };
    const QVector3D fillDir = dirFromAngles(m_fillYaw, m_fillPitch);
    p.uniforms.uFillDirIntensity[0] = fillDir.x();
    p.uniforms.uFillDirIntensity[1] = fillDir.y();
    p.uniforms.uFillDirIntensity[2] = fillDir.z();
    p.uniforms.uFillDirIntensity[3] = m_fillEnabled ? std::max(0.0f, m_fillIntensity) : 0.0f;
    p.uniforms.uFillColor[0] = float(m_fillColor.redF());
    p.uniforms.uFillColor[1] = float(m_fillColor.greenF());
    p.uniforms.uFillColor[2] = float(m_fillColor.blueF());
    p.uniforms.uFillColor[3] = 0.0f;

    const QVector3D rimDir = dirFromAngles(m_rimYaw, m_rimPitch);
    p.uniforms.uRimDirIntensity[0] = rimDir.x();
    p.uniforms.uRimDirIntensity[1] = rimDir.y();
    p.uniforms.uRimDirIntensity[2] = rimDir.z();
    p.uniforms.uRimDirIntensity[3] = m_rimEnabled ? std::max(0.0f, m_rimIntensity) : 0.0f;
    p.uniforms.uRimColor[0] = float(m_rimColor.redF());
    p.uniforms.uRimColor[1] = float(m_rimColor.greenF());
    p.uniforms.uRimColor[2] = float(m_rimColor.blueF());
    p.uniforms.uRimColor[3] = 0.0f;

    p.uniforms.uEnvParams[0] = qDegreesToRadians(m_environmentYaw);
    p.uniforms.uEnvParams[2] = m_shadowIntensity;
    p.uniforms.uEnvParams[3] = (m_shadowsEnabled && !m_flatView) ? 1.0f : 0.0f;

    p.uniforms.uBaseColorWeight[0] = float(m_baseColor.redF());
    p.uniforms.uBaseColorWeight[1] = float(m_baseColor.greenF());
    p.uniforms.uBaseColorWeight[2] = float(m_baseColor.blueF());
    p.uniforms.uBaseColorWeight[3] = m_colorScale;

    p.uniforms.uBaseTintOpacity[0] = float(m_tint.redF());
    p.uniforms.uBaseTintOpacity[1] = float(m_tint.greenF());
    p.uniforms.uBaseTintOpacity[2] = float(m_tint.blueF());
    p.uniforms.uBaseTintOpacity[3] = m_opacity;

    p.uniforms.uRmaosFallback[0] = m_roughness;
    p.uniforms.uRmaosFallback[1] = m_metallic;
    p.uniforms.uRmaosFallback[2] = m_ao;
    p.uniforms.uRmaosFallback[3] = m_specularWeight;

    const bool specColOn = inputOn(specSlot, QStringLiteral("specular_color"));
    const bool specIorOn = inputOn(specSlot, QStringLiteral("specular_ior"));
    p.uniforms.uSpecColorIor[0] = specColOn ? float(specFallback.redF()) : 1.0f;
    p.uniforms.uSpecColorIor[1] = specColOn ? float(specFallback.greenF()) : 1.0f;
    p.uniforms.uSpecColorIor[2] = specColOn ? float(specFallback.blueF()) : 1.0f;
    p.uniforms.uSpecColorIor[3] = specIorOn ? float(specSlot.values.value(QStringLiteral("specular_ior")).toDouble(1.5)) : 1.5f;

    p.uniforms.uEmissiveColorLum[0] = float(m_emissiveColor.redF());
    p.uniforms.uEmissiveColorLum[1] = float(m_emissiveColor.greenF());
    p.uniforms.uEmissiveColorLum[2] = float(m_emissiveColor.blueF());
    p.uniforms.uEmissiveColorLum[3] = m_emissiveIntensity;

    auto coatSlot = slot(QStringLiteral("Coat"));
    if (!coatSlot.enabled) coatSlot = slot(QStringLiteral("Clearcoat"));
    const auto coatColSlot = slot(QStringLiteral("CoatColor"));
    const auto coatParamsSlot = slot(QStringLiteral("CoatParams"));
    const bool coatWeightOn = inputOn(coatSlot, QStringLiteral("coat_weight"));
    const bool coatRoughOn = inputOn(coatSlot, QStringLiteral("coat_roughness"));
    const bool coatColOn = inputOn(coatColSlot, QStringLiteral("coat_color"));
    const bool coatIorOn = inputOn(coatParamsSlot, QStringLiteral("coat_ior"));
    const bool coatDarkOn = inputOn(coatParamsSlot, QStringLiteral("coat_darkening"));
    const bool coatAnisoOn = inputOn(coatParamsSlot, QStringLiteral("coat_roughness_anisotropy"));
    const QString coatColHex = (coatColOn && coatColSlot.values.contains(QStringLiteral("coat_color")))
        ? coatColSlot.values.value(QStringLiteral("coat_color")).toString(QStringLiteral("#FFFFFF"))
        : (coatWeightOn ? coatSlot.values.value(QStringLiteral("coat_color")).toString(QStringLiteral("#FFFFFF")) : QStringLiteral("#FFFFFF"));
    const QColor coatCol(coatColHex);
    p.uniforms.uCoatParams[0] = coatWeightOn ? float(coatSlot.values.value(QStringLiteral("coat_weight")).toDouble(1.0)) : 0.0f;
    p.uniforms.uCoatParams[1] = coatRoughOn ? float(coatSlot.values.value(QStringLiteral("coat_roughness")).toDouble(0.1)) : 0.1f;
    p.uniforms.uCoatParams[2] = float((coatIorOn && coatParamsSlot.values.contains(QStringLiteral("coat_ior")))
        ? coatParamsSlot.values.value(QStringLiteral("coat_ior")).toDouble(1.6)
        : (coatWeightOn ? coatSlot.values.value(QStringLiteral("coat_ior")).toDouble(1.6) : 1.6));
    p.uniforms.uCoatParams[3] = float((coatDarkOn && coatParamsSlot.values.contains(QStringLiteral("coat_darkening")))
        ? coatParamsSlot.values.value(QStringLiteral("coat_darkening")).toDouble(1.0)
        : (coatWeightOn ? coatSlot.values.value(QStringLiteral("coat_darkening")).toDouble(1.0) : 1.0));
    p.uniforms.uCoatColorAbs[0] = float(coatCol.redF());
    p.uniforms.uCoatColorAbs[1] = float(coatCol.greenF());
    p.uniforms.uCoatColorAbs[2] = float(coatCol.blueF());
    p.uniforms.uCoatColorAbs[3] = coatWeightOn ? float(coatSlot.values.value(QStringLiteral("coat_absorption")).toDouble(1.0)) : 1.0f;

    const auto fxSlot = slot(QStringLiteral("SurfaceEffects"));
    const auto fuzzColSlot = slot(QStringLiteral("FuzzColor"));
    const auto tfParamsSlot = slot(QStringLiteral("ThinFilmParams"));
    const bool fuzzWOn = inputOn(fxSlot, QStringLiteral("fuzz_weight"));
    const bool fuzzColOn = inputOn(fuzzColSlot, QStringLiteral("fuzz_color"));
    const bool fuzzRoughOn = inputOn(fuzzColSlot, QStringLiteral("fuzz_roughness"));
    const bool glintsWOn = inputOn(fxSlot, QStringLiteral("glints_weight"));
    const bool tfWOn = inputOn(fxSlot, QStringLiteral("thin_film_weight"));
    const bool tfThickOn = inputOn(fxSlot, QStringLiteral("thin_film_thickness"));
    const bool tfIorOn = inputOn(tfParamsSlot, QStringLiteral("thin_film_ior"));
    const QString fuzzColHex = (fuzzColOn && fuzzColSlot.values.contains(QStringLiteral("fuzz_color")))
        ? fuzzColSlot.values.value(QStringLiteral("fuzz_color")).toString(QStringLiteral("#FFFFFF"))
        : (fuzzWOn ? fxSlot.values.value(QStringLiteral("fuzz_color")).toString(QStringLiteral("#FFFFFF")) : QStringLiteral("#FFFFFF"));
    const QColor fuzzCol(fuzzColHex);
    p.uniforms.uFuzzColorRough[0] = float(fuzzCol.redF());
    p.uniforms.uFuzzColorRough[1] = float(fuzzCol.greenF());
    p.uniforms.uFuzzColorRough[2] = float(fuzzCol.blueF());
    p.uniforms.uFuzzColorRough[3] = float((fuzzRoughOn && fuzzColSlot.values.contains(QStringLiteral("fuzz_roughness")))
        ? fuzzColSlot.values.value(QStringLiteral("fuzz_roughness")).toDouble(0.5)
        : (fuzzWOn ? fxSlot.values.value(QStringLiteral("fuzz_roughness")).toDouble(0.5) : 0.5));
    p.uniforms.uFilmFuzzWeights[0] = fuzzWOn ? float(fxSlot.values.value(QStringLiteral("fuzz_weight")).toDouble(0.0)) : 0.0f;
    p.uniforms.uFilmFuzzWeights[1] = tfWOn ? float(fxSlot.values.value(QStringLiteral("thin_film_weight")).toDouble(0.0)) : 0.0f;
    p.uniforms.uFilmFuzzWeights[2] = tfThickOn ? float(fxSlot.values.value(QStringLiteral("thin_film_thickness")).toDouble(0.5)) : 0.5f;
    p.uniforms.uFilmFuzzWeights[3] = float((tfIorOn && tfParamsSlot.values.contains(QStringLiteral("thin_film_ior")))
        ? tfParamsSlot.values.value(QStringLiteral("thin_film_ior")).toDouble(1.4)
        : (tfWOn ? fxSlot.values.value(QStringLiteral("thin_film_ior")).toDouble(1.4) : 1.4));

    const auto sssSlot = slot(QStringLiteral("Subsurface"));
    const auto sssParamsSlot = slot(QStringLiteral("SubsurfaceParams"));
    const auto baseExtrasVk = slot(QStringLiteral("BaseExtras"));
    const bool sssColorOn = inputOn(sssSlot, QStringLiteral("subsurface_color"));
    const bool sssWeightOn = inputOn(sssSlot, QStringLiteral("subsurface_weight"));
    const bool sssAnisoOn = inputOn(sssParamsSlot, QStringLiteral("subsurface_scatter_anisotropy"));
    const bool sssScaleOn = inputOn(sssParamsSlot, QStringLiteral("subsurface_scale"));
    const bool diffRoughOn = inputOn(baseExtrasVk, QStringLiteral("base_diffuse_roughness"));
    auto hasSwapPath = [](const Pbr::TextureSlotState& st, const QString& swapKey) {
        return !st.values.value(swapKey).toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
    };
    const bool hasSssImg = !m_specialImages[SubsurfaceLayer].isNull();
    const bool hasSssColorMap = sssColorOn && hasSssImg && !sssSlot.path.trimmed().isEmpty()
        && !sssSlot.values.value(QStringLiteral("subsurface_color_override")).toBool(false);
    const bool hasSssWeightMap = sssWeightOn && hasSssImg && hasSwapPath(sssSlot, QStringLiteral("swapA"))
        && !sssSlot.values.value(QStringLiteral("subsurface_weight_override")).toBool(false);
    const QColor sssCol(sssColorOn ? sssSlot.values.value(QStringLiteral("subsurface_color")).toString(QStringLiteral("#FFFFFF")) : QStringLiteral("#FFFFFF"));
    p.uniforms.uSubsurfaceColorW[0] = float(sssCol.redF());
    p.uniforms.uSubsurfaceColorW[1] = float(sssCol.greenF());
    p.uniforms.uSubsurfaceColorW[2] = float(sssCol.blueF());
    p.uniforms.uSubsurfaceColorW[3] = hasSssWeightMap ? 1.0f : (sssWeightOn ? float(sssSlot.values.value(QStringLiteral("subsurface_weight")).toDouble(1.0)) : 0.0f);
    p.uniforms.uSubsurfaceParams[0] = (m_document.thinWalled() && sssWeightOn) ? 1.0f : 0.0f;
    p.uniforms.uSubsurfaceParams[1] = sssAnisoOn ? float(sssParamsSlot.values.value(QStringLiteral("subsurface_scatter_anisotropy")).toDouble(0.0)) : 0.0f;
    p.uniforms.uSubsurfaceParams[2] = float((diffRoughOn && baseExtrasVk.values.contains(QStringLiteral("base_diffuse_roughness")))
        ? baseExtrasVk.values.value(QStringLiteral("base_diffuse_roughness")).toDouble(0.0)
        : (inputOn(slot(QStringLiteral("BaseColor")), QStringLiteral("base_color"))
            ? slot(QStringLiteral("BaseColor")).values.value(QStringLiteral("base_diffuse_roughness")).toDouble(0.0) : 0.0));
    p.uniforms.uSubsurfaceParams[3] = m_normalStrength;
    p.uniforms.uSubsurfaceBaseShape[0] = (sssColorOn && sssSlot.values.value(QStringLiteral("subsurface_use_base_color")).toBool(false)) ? 1.0f : 0.0f;
    p.uniforms.uSubsurfaceBaseShape[1] = float(sssSlot.values.value(QStringLiteral("subsurface_base_color_saturation")).toDouble(2.0));
    p.uniforms.uSubsurfaceBaseShape[2] = float(sssSlot.values.value(QStringLiteral("subsurface_base_color_brightness")).toDouble(1.0));
    const auto baseSlotVk = slot(QStringLiteral("BaseColor"));
    const auto emSlotVk = slot(QStringLiteral("Emissive"));
    const auto coatSlotVk = slot(QStringLiteral("Coat"));
    const bool hasOpacityMap = inputOn(baseSlotVk, QStringLiteral("geometry_opacity")) && !m_baseImage.isNull() && (!m_overrideOpacity)
        && (hasSwapPath(baseSlotVk, QStringLiteral("swapA")) || !baseSlotVk.path.trimmed().isEmpty());
    const bool hasEmissiveMaskMap = inputOn(emSlotVk, QStringLiteral("emission_mask")) && !m_emissiveImage.isNull() && hasSwapPath(emSlotVk, QStringLiteral("swapA"))
        && !emSlotVk.values.value(QStringLiteral("emission_mask_override")).toBool(false);
    const bool hasSpecImg = !m_specialImages[SpecularColorLayer].isNull();
    const bool hasSpecColorMap = specColOn && hasSpecImg && !specSlot.path.trimmed().isEmpty()
        && !specSlot.values.value(QStringLiteral("specular_color_override")).toBool(false);
    const bool hasSpecIorMap = specIorOn && hasSpecImg && hasSwapPath(specSlot, QStringLiteral("swapA"))
        && !specSlot.values.value(QStringLiteral("specular_ior_override")).toBool(false);
    const bool hasCoatImg = !m_specialImages[ClearcoatLayer].isNull();
    const bool hasCoatNormalMap = inputOn(coatSlotVk, QStringLiteral("geometry_coat_normal")) && hasCoatImg && !coatSlotVk.path.trimmed().isEmpty()
        && !coatSlotVk.values.value(QStringLiteral("geometry_coat_normal_override")).toBool(false);
    const bool hasCoatRoughMap = coatRoughOn && hasCoatImg && hasSwapPath(coatSlotVk, QStringLiteral("swapB"))
        && !coatSlotVk.values.value(QStringLiteral("coat_roughness_override")).toBool(false);
    const bool hasCoatWeightMap = coatWeightOn && hasCoatImg && hasSwapPath(coatSlotVk, QStringLiteral("swapA"))
        && !coatSlotVk.values.value(QStringLiteral("coat_weight_override")).toBool(false);
    const bool hasSfxImg = !m_specialImages[SurfaceEffectsLayer].isNull();
    const bool hasFuzzMap = fuzzWOn && hasSfxImg && hasSwapPath(fxSlot, QStringLiteral("swapR"))
        && !fxSlot.values.value(QStringLiteral("fuzz_weight_override")).toBool(false);
    const bool hasFilmThickMap = tfThickOn && hasSfxImg && hasSwapPath(fxSlot, QStringLiteral("swapB"))
        && !fxSlot.values.value(QStringLiteral("thin_film_thickness_override")).toBool(false);
    const bool hasFilmWeightMap = tfWOn && hasSfxImg && hasSwapPath(fxSlot, QStringLiteral("swapA"))
        && !fxSlot.values.value(QStringLiteral("thin_film_weight_override")).toBool(false);
    const int texFlags2 = (hasSssColorMap ? 1 : 0) | (hasSssWeightMap ? 2 : 0)
        | (hasOpacityMap ? 4 : 0) | (hasEmissiveMaskMap ? 8 : 0)
        | (hasSpecColorMap ? 16 : 0) | (hasSpecIorMap ? 32 : 0)
        | (hasCoatNormalMap ? 64 : 0) | (hasCoatRoughMap ? 128 : 0) | (hasCoatWeightMap ? 256 : 0)
        | (hasFuzzMap ? 512 : 0) | (hasFilmThickMap ? 1024 : 0) | (hasFilmWeightMap ? 2048 : 0);
    p.uniforms.uSubsurfaceBaseShape[3] = float(texFlags2);
    if (hasSpecIorMap)
        p.uniforms.uSpecColorIor[3] = std::max(1e-4f, float(specSlot.values.value(QStringLiteral("specular_ior_max")).toDouble(4.25)));

    // Custom / FO4 extension effects: Glints, Retroreflection, Anisotropy, Fresnel Rim
    const auto retroSlot = slot(QStringLiteral("Retroreflection"));
    const auto anisoSlot = slot(QStringLiteral("Anisotropy"));
    const auto rimSlot = slot(QStringLiteral("FresnelRim"));
    const bool retroWOn = inputOn(retroSlot, QStringLiteral("retroreflection_weight"));
    const bool retroROn = inputOn(retroSlot, QStringLiteral("retroreflection_roughness"));
    const bool anisoOn = inputOn(anisoSlot, QStringLiteral("specular_roughness_anisotropy"));
    const bool tangOn = inputOn(anisoSlot, QStringLiteral("geometry_tangent"));
    const bool rimOn = inputOn(rimSlot, QStringLiteral("fresnel_rim_mask"));
    const bool hasGlintsMap = glintsWOn && hasSfxImg && hasSwapPath(fxSlot, QStringLiteral("swapG"))
        && !fxSlot.values.value(QStringLiteral("glints_weight_override")).toBool(false);
    p.uniforms.uCustomEffects0[0] = glintsWOn ? float(fxSlot.values.value(QStringLiteral("glints_weight")).toDouble(0.0)) : 0.0f;
    p.uniforms.uCustomEffects0[1] = retroWOn ? float(retroSlot.values.value(QStringLiteral("retroreflection_weight")).toDouble(0.0)) : 0.0f;
    p.uniforms.uCustomEffects0[2] = retroROn ? float(retroSlot.values.value(QStringLiteral("retroreflection_roughness")).toDouble(0.25)) : 0.25f;
    p.uniforms.uCustomEffects0[3] = anisoOn ? float(anisoSlot.values.value(QStringLiteral("specular_roughness_anisotropy")).toDouble(0.0)) : 0.0f;
    p.uniforms.uCustomEffects1[0] = tangOn ? float(anisoSlot.values.value(QStringLiteral("geometry_tangent")).toDouble(0.0)) : 0.0f;
    const float rimIntensity = rimOn ? float(rimSlot.values.value(QStringLiteral("fresnel_rim_intensity")).toDouble(1.0)) : 0.0f;
    const float rimPower = float(rimSlot.values.value(QStringLiteral("fresnel_rim_power")).toDouble(2.0));
    const bool rimUseNorm = rimSlot.values.value(QStringLiteral("fresnel_rim_use_normal")).toBool(true);
    const QString rimLightStr = rimSlot.values.value(QStringLiteral("fresnel_rim_lighting")).toString(QStringLiteral("Emissive (Glow)"));
    const int rimLightMode = rimLightStr.startsWith(QLatin1String("Lit Rim")) ? 2 : (rimLightStr.startsWith(QLatin1String("Lit")) ? 1 : 0);
    p.uniforms.uCustomEffects1[1] = rimIntensity;
    p.uniforms.uCustomEffects1[2] = rimPower;
    const bool hasAnisoMap = anisoOn && !m_specialImages[AnisotropyLayer].isNull() && hasSwapPath(anisoSlot, QStringLiteral("swapR"))
        && !anisoSlot.values.value(QStringLiteral("specular_roughness_anisotropy_override")).toBool(false);
    const bool hasTangMap = tangOn && !m_specialImages[AnisotropyLayer].isNull() && hasSwapPath(anisoSlot, QStringLiteral("swapG"))
        && !anisoSlot.values.value(QStringLiteral("geometry_tangent_override")).toBool(false);
    const bool hasRetroMap = retroWOn && !m_specialImages[RetroreflectionLayer].isNull() && hasSwapPath(retroSlot, QStringLiteral("swapR"))
        && !retroSlot.values.value(QStringLiteral("retroreflection_weight_override")).toBool(false);
    const bool hasRimMaskMap = rimOn && !m_specialImages[FresnelRimLayer].isNull() && hasSwapPath(rimSlot, QStringLiteral("swapR"))
        && !rimSlot.values.value(QStringLiteral("fresnel_rim_mask_override")).toBool(false);
    QColor rimCol0(0, 0, 0), rimCol1(255, 255, 255);
    const QJsonArray rimStops = rimSlot.values.value(QStringLiteral("fresnel_rim_stops")).toArray();
    if (!rimStops.isEmpty()) {
        const QJsonObject firstStop = rimStops.first().toObject();
        const QJsonObject lastStop = rimStops.last().toObject();
        if (firstStop.contains(QStringLiteral("color"))) rimCol0 = QColor(firstStop.value(QStringLiteral("color")).toString(QStringLiteral("#000000")));
        if (lastStop.contains(QStringLiteral("color"))) rimCol1 = QColor(lastStop.value(QStringLiteral("color")).toString(QStringLiteral("#FFFFFF")));
    }
    p.uniforms.uFresnelRimColor0[0] = float(rimCol0.redF());
    p.uniforms.uFresnelRimColor0[1] = float(rimCol0.greenF());
    p.uniforms.uFresnelRimColor0[2] = float(rimCol0.blueF());
    p.uniforms.uFresnelRimColor0[3] = float(rimSlot.values.value(QStringLiteral("fresnel_rim_start")).toDouble(0.0));
    p.uniforms.uFresnelRimColor1[0] = float(rimCol1.redF());
    p.uniforms.uFresnelRimColor1[1] = float(rimCol1.greenF());
    p.uniforms.uFresnelRimColor1[2] = float(rimCol1.blueF());
    p.uniforms.uFresnelRimColor1[3] = float(rimSlot.values.value(QStringLiteral("fresnel_rim_end")).toDouble(1.0));

    // Tint Masks 1..4
    const auto tintSlotVk = slot(QStringLiteral("TintMask"));
    const bool hasTintImg = tintSlotVk.enabled && !m_specialImages[TintMaskLayer].isNull();
    auto fillTint = [&](float dst[4], const QString& paramName, const QString& colKey, const QString& swapKey) {
        const bool chOn = inputOn(tintSlotVk, paramName);
        const QColor c(tintSlotVk.values.value(colKey).toString(QStringLiteral("#FFFFFF")));
        dst[0] = float(c.redF()); dst[1] = float(c.greenF()); dst[2] = float(c.blueF());
        const bool chPresent = chOn && hasTintImg && (!tintSlotVk.path.trimmed().isEmpty() || hasSwapPath(tintSlotVk, swapKey));
        dst[3] = (chPresent && c != QColor(255, 255, 255)) ? 1.0f : 0.0f;
    };
    fillTint(p.uniforms.uTintColorR, QStringLiteral("tint_mask_1"), QStringLiteral("tint_color_r"), QStringLiteral("swapR"));
    fillTint(p.uniforms.uTintColorG, QStringLiteral("tint_mask_2"), QStringLiteral("tint_color_g"), QStringLiteral("swapG"));
    fillTint(p.uniforms.uTintColorB, QStringLiteral("tint_mask_3"), QStringLiteral("tint_color_b"), QStringLiteral("swapB"));
    fillTint(p.uniforms.uTintColorA, QStringLiteral("tint_mask_4"), QStringLiteral("tint_color_a"), QStringLiteral("swapA"));

    // Detail Normal + Bent Normal
    const auto detailSlotVk = slot(QStringLiteral("DetailNormal"));
    const auto bentSlotVk = slot(QStringLiteral("BentNormal"));
    const bool detailOn = inputOn(detailSlotVk, QStringLiteral("detail_normal"));
    const bool detailMaskOn = inputOn(detailSlotVk, QStringLiteral("detail_normal_mask"));
    const bool bentOn = inputOn(bentSlotVk, QStringLiteral("bent_normal"));
    const bool hasDetailNorm = detailOn && !m_specialImages[DetailNormalLayer].isNull() && !detailSlotVk.path.trimmed().isEmpty();
    const bool hasDetailMaskMap = hasDetailNorm && detailMaskOn && hasSwapPath(detailSlotVk, QStringLiteral("swapA"))
        && !detailSlotVk.values.value(QStringLiteral("detail_normal_mask_override")).toBool(false);
    const bool hasBentNorm = bentOn && !m_specialImages[BentNormalLayer].isNull() && !bentSlotVk.path.trimmed().isEmpty();
    p.uniforms.uCustomEffects1[3] = float((rimUseNorm ? 1 : 0) | ((rimLightMode & 3) << 1) | (hasGlintsMap ? 8 : 0)
        | (hasAnisoMap ? 16 : 0) | (hasTangMap ? 32 : 0) | (hasRetroMap ? 64 : 0) | (hasRimMaskMap ? 128 : 0)
        | (hasDetailMaskMap ? 256 : 0));
    p.uniforms.uDetailBentParams[0] = float(detailSlotVk.values.value(QStringLiteral("detail_normal_strength")).toDouble(1.0));
    p.uniforms.uDetailBentParams[1] = float(detailSlotVk.values.value(QStringLiteral("detail_normal_scale")).toDouble(4.0));
    p.uniforms.uDetailBentParams[2] = hasDetailNorm ? 1.0f : 0.0f;
    p.uniforms.uDetailBentParams[3] = hasBentNorm ? 1.0f : 0.0f;
    const bool specAaOn = m_document.setting(QStringLiteral("Shading/Core"), QStringLiteral("specularAa"), true).toBool();
    const float specAaScale = specAaOn ? float(m_document.setting(QStringLiteral("Shading/Core"), QStringLiteral("specularAaStrength"), 1.0).toDouble()) : 0.0f;
    const bool sssRadiusOn = inputOn(sssParamsSlot, QStringLiteral("subsurface_radius"));
    const bool sssThickOn = inputOn(sssParamsSlot, QStringLiteral("subsurface_thickness"));
    const float sssScaleBase = float((sssScaleOn && sssParamsSlot.values.contains(QStringLiteral("subsurface_scale")))
        ? sssParamsSlot.values.value(QStringLiteral("subsurface_scale")).toDouble(1.0)
        : (sssWeightOn ? sssSlot.values.value(QStringLiteral("subsurface_scale")).toDouble(1.0) : 1.0));
    const float sssRadiusMul = sssRadiusOn ? float(sssParamsSlot.values.value(QStringLiteral("subsurface_radius")).toDouble(1.0)) : 1.0f;
    p.uniforms.uSubsurfaceExtra[0] = sssScaleBase * sssRadiusMul;
    p.uniforms.uSubsurfaceExtra[1] = specAaScale;
    p.uniforms.uSubsurfaceExtra[2] = rimOn ? float(rimSlot.values.value(QStringLiteral("fresnel_rim_opacity")).toDouble(0.0)) : 0.0f;
    p.uniforms.uSubsurfaceExtra[3] = detailMaskOn ? float(detailSlotVk.values.value(QStringLiteral("detail_normal_mask")).toDouble(1.0)) : 1.0f;

    // OpenPBR Transmission + Coat Anisotropy + Distortion + Curvature + Porosity
    const auto txSlot = slot(QStringLiteral("Transmission"));
    const auto txParamsSlot = slot(QStringLiteral("TransmissionParams"));
    const auto txScatSlot = slot(QStringLiteral("TransmissionScatter"));
    const auto distSlot = slot(QStringLiteral("Distortion"));
    const bool distOn = inputOn(distSlot, QStringLiteral("distortion"));
    const bool txWOn = inputOn(txSlot, QStringLiteral("transmission_weight"));
    const bool txColOn = inputOn(txSlot, QStringLiteral("transmission_color"));
    const bool txDepthOn = inputOn(txParamsSlot, QStringLiteral("transmission_depth"));
    const bool txAnisoOn = inputOn(txParamsSlot, QStringLiteral("transmission_scatter_anisotropy"));
    const bool txScatOn = inputOn(txScatSlot, QStringLiteral("transmission_scatter"));
    const QColor txCol(txColOn ? txSlot.values.value(QStringLiteral("transmission_color")).toString(QStringLiteral("#FFFFFF")) : QStringLiteral("#FFFFFF"));
    const QColor txScatCol(txScatOn ? txScatSlot.values.value(QStringLiteral("transmission_scatter")).toString(QStringLiteral("#000000")) : QStringLiteral("#000000"));
    p.uniforms.uTransmissionParams[0] = txWOn ? float(txSlot.values.value(QStringLiteral("transmission_weight")).toDouble(0.0)) : 0.0f;
    p.uniforms.uTransmissionParams[1] = txDepthOn ? float(txParamsSlot.values.value(QStringLiteral("transmission_depth")).toDouble(0.0)) : 0.0f;
    p.uniforms.uTransmissionParams[2] = txAnisoOn ? float(txParamsSlot.values.value(QStringLiteral("transmission_scatter_anisotropy")).toDouble(0.0)) : 0.0f;
    p.uniforms.uTransmissionParams[3] = coatAnisoOn ? float(coatParamsSlot.values.value(QStringLiteral("coat_roughness_anisotropy")).toDouble(0.0)) : 0.0f;
    p.uniforms.uTransmissionColor[0] = float(txCol.redF());
    p.uniforms.uTransmissionColor[1] = float(txCol.greenF());
    p.uniforms.uTransmissionColor[2] = float(txCol.blueF());
    p.uniforms.uTransmissionColor[3] = distOn ? float(distSlot.values.value(QStringLiteral("distortion_strength")).toDouble(0.05)) : 0.0f;
    p.uniforms.uTransmissionScatter[0] = float(txScatCol.redF());
    p.uniforms.uTransmissionScatter[1] = float(txScatCol.greenF());
    p.uniforms.uTransmissionScatter[2] = float(txScatCol.blueF());
    p.uniforms.uTransmissionScatter[3] = sssThickOn
        ? std::clamp(1.0f - 0.75f * float(sssParamsSlot.values.value(QStringLiteral("subsurface_thickness")).toDouble(0.0)), 0.15f, 1.0f)
        : 1.0f;

    const auto normSlotVk = slot(QStringLiteral("Normal"));
    const auto rmaosSlotVk = slot(QStringLiteral("Rmaos"));
    const bool curvOn = inputOn(normSlotVk, QStringLiteral("curvature"))
        && (normSlotVk.values.contains(QStringLiteral("curvature")) || hasSwapPath(normSlotVk, QStringLiteral("swapA"))
            || normSlotVk.values.value(QStringLiteral("geometry_normal_alpha_carries")).toString() == QLatin1String("Curvature"));
    const bool hasCurvMap = curvOn && !m_normalImage.isNull() && hasSwapPath(normSlotVk, QStringLiteral("swapA"));
    const bool poroOn = inputOn(rmaosSlotVk, QStringLiteral("porosity"))
        && (rmaosSlotVk.values.contains(QStringLiteral("porosity")) || hasSwapPath(rmaosSlotVk, QStringLiteral("swapA"))
            || rmaosSlotVk.values.value(QStringLiteral("rmaos_alpha_carries")).toString() == QLatin1String("Porosity"));
    const bool hasPoroMap = poroOn && m_hasRmaos && hasSwapPath(rmaosSlotVk, QStringLiteral("swapA"))
        && !rmaosSlotVk.values.value(QStringLiteral("porosity_override")).toBool(false);
    p.uniforms.uSurfaceDataExtra[0] = curvOn ? float(normSlotVk.values.value(QStringLiteral("curvature")).toDouble(0.5)) : 0.5f;
    p.uniforms.uSurfaceDataExtra[1] = hasCurvMap ? 2.0f : (curvOn ? 1.0f : 0.0f);
    p.uniforms.uSurfaceDataExtra[2] = poroOn ? float(rmaosSlotVk.values.value(QStringLiteral("porosity")).toDouble(0.5)) : 0.0f;
    p.uniforms.uSurfaceDataExtra[3] = hasPoroMap ? 2.0f : (poroOn ? 1.0f : 0.0f);

    p.uniforms.uFlags0[0] = ((m_hasBase && !m_overrideBaseColor) || (m_uvSet == 3 && !effectiveBaseImg.isNull())) ? 1.0f : 0.0f;
    p.uniforms.uFlags0[1] = ((m_hasNormal && !m_overrideNormal) || dynOn || (m_uvSet == 3 && !effectiveNormalImg.isNull())) ? 1.0f : 0.0f;
    p.uniforms.uFlags0[2] = (m_hasRmaos || (m_uvSet == 3 && !effectiveRmaosImg.isNull())) ? 1.0f : 0.0f;
    const auto emSlotFlag = slot(QStringLiteral("Emissive"));
    p.uniforms.uFlags0[3] = (inputOn(emSlotFlag, QStringLiteral("emission_color")) && m_hasEmissive && !emSlotFlag.path.trimmed().isEmpty()
        && !emSlotFlag.values.value(QStringLiteral("emission_color_override")).toBool(false)) ? 1.0f : 0.0f;

    // Extended texture flags (texFlags3: 20-bit bitmask for slots 13..19) + UV transform/animation/oscillation
    const auto hasMapDirect = [&](const Pbr::TextureSlotState& st, const QString& param, const QImage& img, const QString& swapKey = QString()) -> bool {
        if (!inputOn(st, param) || img.isNull()) return false;
        if (st.values.value(param + QStringLiteral("_override")).toBool(false)) return false;
        return swapKey.isEmpty() ? !st.path.trimmed().isEmpty() : hasSwapPathExt(st, swapKey);
    };
    const int texFlags3 =
        (hasMapDirect(txSlotExt, QStringLiteral("transmission_color"), txImg) ? (1 << 0) : 0) |
        (hasMapDirect(txSlotExt, QStringLiteral("transmission_weight"), txImg, QStringLiteral("swapA")) ? (1 << 1) : 0) |
        (hasMapDirect(txScatSlotExt, QStringLiteral("transmission_scatter"), s_txScatPacked) ? (1 << 2) : 0) |
        (hasMapDirect(retroSlotExt, QStringLiteral("retroreflection_roughness"), s_txScatPacked, QStringLiteral("swapG")) ? (1 << 3) : 0) |
        (hasMapDirect(coatColSlotExt, QStringLiteral("coat_color"), s_coatColPacked) ? (1 << 4) : 0) |
        (hasMapDirect(coatParamsSlotExt, QStringLiteral("coat_roughness_anisotropy"), s_coatColPacked, QStringLiteral("swapB")) ? (1 << 5) : 0) |
        (hasMapDirect(fuzzColSlotExt, QStringLiteral("fuzz_color"), fuzzColImg) ? (1 << 6) : 0) |
        (hasMapDirect(fuzzColSlotExt, QStringLiteral("fuzz_roughness"), fuzzColImg, QStringLiteral("swapA")) ? (1 << 7) : 0) |
        (hasMapDirect(sssParamsSlotExt, QStringLiteral("subsurface_radius"), sssParamsImg, QStringLiteral("swapR")) ? (1 << 8) : 0) |
        (hasMapDirect(sssParamsSlotExt, QStringLiteral("subsurface_thickness"), sssParamsImg, QStringLiteral("swapG")) ? (1 << 9) : 0) |
        (hasMapDirect(sssParamsSlotExt, QStringLiteral("subsurface_scatter_anisotropy"), sssParamsImg, QStringLiteral("swapB")) ? (1 << 10) : 0) |
        (hasMapDirect(sssParamsSlotExt, QStringLiteral("subsurface_scale"), sssParamsImg, QStringLiteral("swapA")) ? (1 << 11) : 0) |
        (hasMapDirect(baseExtrasSlotExt, QStringLiteral("base_weight"), s_misc1Packed, QStringLiteral("swapR")) ? (1 << 12) : 0) |
        (hasMapDirect(baseExtrasSlotExt, QStringLiteral("base_diffuse_roughness"), s_misc1Packed, QStringLiteral("swapG")) ? (1 << 13) : 0) |
        (hasMapDirect(emParamsSlotExt, QStringLiteral("emission_luminance"), s_misc1Packed, QStringLiteral("swapR")) ? (1 << 14) : 0) |
        (hasMapDirect(tfParamsSlotExt, QStringLiteral("thin_film_ior"), s_misc1Packed, QStringLiteral("swapR")) ? (1 << 15) : 0) |
        (hasMapDirect(coatParamsSlotExt, QStringLiteral("coat_ior"), s_misc2Packed, QStringLiteral("swapR")) ? (1 << 16) : 0) |
        (hasMapDirect(coatParamsSlotExt, QStringLiteral("coat_darkening"), s_misc2Packed, QStringLiteral("swapG")) ? (1 << 17) : 0) |
        (hasMapDirect(txParamsSlotExt, QStringLiteral("transmission_depth"), s_misc2Packed, QStringLiteral("swapR")) ? (1 << 18) : 0) |
        (hasMapDirect(txParamsSlotExt, QStringLiteral("transmission_scatter_anisotropy"), s_misc2Packed, QStringLiteral("swapG")) ? (1 << 19) : 0);

    // Evaluate UV transform + scroll/rotate animation + oscillation ("breathing") for active layer
    const QVector4D uvXform = (soloLayer == 1) ? m_uvTransform1 : ((soloLayer == 2) ? m_uvTransform2 : m_uvTransform0);
    const QVector4D uvAnim = (soloLayer == 1) ? m_uvAnimation1 : ((soloLayer == 2) ? m_uvAnimation2 : m_uvAnimation0);
    const float uvRotDeg = (soloLayer == 1) ? m_uvRotation1 : ((soloLayer == 2) ? m_uvRotation2 : m_uvRotation0);
    const int oscIdx = std::clamp(soloLayer, 0, 2);
    float oscWaveVal = 0.0f;
    if (m_oscFreq[oscIdx] > 1e-5f) {
        const double cyc = std::fmod(m_previewTime * double(m_oscFreq[oscIdx]) + double(m_oscPhase[oscIdx]), 1.0);
        const float ph = float(cyc < 0.0 ? cyc + 1.0 : cyc);
        if (m_oscWave[oscIdx] == 1) oscWaveVal = 1.0f - 4.0f * std::abs(ph - 0.5f); // Triangle
        else if (m_oscWave[oscIdx] == 2) oscWaveVal = (ph < m_oscDuty[oscIdx]) ? 1.0f : -1.0f; // Pulse
        else if (m_oscWave[oscIdx] == 3) { const float s = 0.5f - 0.5f * std::cos(ph * 6.2831853f); oscWaveVal = (s * s * (3.0f - 2.0f * s)) * 2.0f - 1.0f; } // Breathing
        else oscWaveVal = std::sin(ph * 6.2831853f); // Sine
    }
    const float tAnim = float(m_previewTime) + uvAnim.w();
    const float scaleOsc = std::max(0.05f, 1.0f + m_oscScaleAmp[oscIdx] * oscWaveVal);
    const float uvTileMul = m_flatView ? 1.0f : std::max(m_uvTiling, 0.01f);
    p.uniforms.uUvTransform[0] = uvXform.x() * uvTileMul * scaleOsc;
    p.uniforms.uUvTransform[1] = uvXform.y() * uvTileMul * scaleOsc;
    p.uniforms.uUvTransform[2] = uvXform.z() + uvAnim.x() * tAnim + m_oscOffsetAmp[oscIdx].x() * oscWaveVal;
    p.uniforms.uUvTransform[3] = uvXform.w() + uvAnim.y() * tAnim + m_oscOffsetAmp[oscIdx].y() * oscWaveVal;
    p.uniforms.uUvAnimExtra[0] = qDegreesToRadians(uvRotDeg + uvAnim.z() * tAnim + m_oscRotAmp[oscIdx] * oscWaveVal);
    p.uniforms.uUvAnimExtra[1] = float(texFlags3);
    p.uniforms.uUvAnimExtra[2] = std::max(0.0f, 1.0f + m_oscEmissiveAmp[oscIdx] * oscWaveVal);
    p.uniforms.uUvAnimExtra[3] = std::clamp(1.0f + m_oscCoverageAmp[oscIdx] * oscWaveVal, 0.0f, 2.0f);
    if (m_oscNormalAmp[oscIdx] > 1e-4f)
        p.uniforms.uSubsurfaceParams[3] = std::max(0.0f, m_normalStrength * (1.0f + m_oscNormalAmp[oscIdx] * oscWaveVal));

    p.uniforms.uFlags1[0] = float(int(m_debugView));
    p.uniforms.uFlags1[1] = float(int(m_debugViewLeft));
    p.uniforms.uFlags1[2] = (m_debugSplit > 0.001f)
        ? float(std::clamp(splitScreenX(m_debugSplit) / std::max(1.0, double(width())), 0.002, 1.0))
        : 0.0f;
    p.uniforms.uFlags1[3] = float(m_tonemapOperator);

    const QString compMode = m_document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString();
    const double alphaThreshFallback = m_document.setting(QStringLiteral("Transparency/AlphaTest"), QStringLiteral("threshold"), 0.5).toDouble();
    const bool ditherCutout = m_document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("dither"), false).toBool();
    p.uniforms.uViewportSize[2] = float(m_document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold"), alphaThreshFallback).toDouble());
    const int alphaModeCode = (compMode == QLatin1String("Alpha Test")) ? 1
        : (compMode == QLatin1String("Alpha Blend")) ? 2
        : (compMode == QLatin1String("Premultiplied")) ? 3
        : (compMode == QLatin1String("Additive")) ? 4
        : (compMode == QLatin1String("Multiply")) ? 5 : 0;
    p.uniforms.uViewportSize[3] = float(alphaModeCode | (ditherCutout ? 8 : 0));

    const bool hasHeightSource = m_hasHeight && (m_heightBlueChannel ? !m_normalImage.isNull() : (!m_heightImage.isNull() && !m_overrideHeight));
    p.uniforms.uParallaxParams[0] = (m_parallaxEnabled && hasHeightSource) ? 1.0f : 0.0f;
    p.uniforms.uParallaxParams[1] = m_parallaxDepth;
    p.uniforms.uParallaxParams[2] = m_heightCenter;
    const int flatTileFlag = (m_flatView && m_flatTiling > 1) ? (m_flatTiling & 15) : 0;
    p.uniforms.uParallaxParams[3] = float((m_heightBlueChannel ? 1 : 0) | (m_heightInvert ? 2 : 0) | (m_emissiveAlphaTint ? 4 : 0) | ((m_uvAddress0 & 0x3F) << 3) | (flatTileFlag << 9));
    p.uniforms.uRmaosMapMask[0] = (m_hasRmaos && m_useRoughness) ? 1.0f : 0.0f;
    p.uniforms.uRmaosMapMask[1] = (m_hasRmaos && m_useMetallic) ? 1.0f : 0.0f;
    p.uniforms.uRmaosMapMask[2] = (m_hasRmaos && m_useAo) ? 1.0f : 0.0f;
    p.uniforms.uRmaosMapMask[3] = (m_hasRmaos && m_useSpecularWeight) ? 1.0f : 0.0f;

    // Evaluate active dynamic surface states (Wetness, Dust, Frost, Heat, Blood)
    QVector3D stTint(1.0f, 1.0f, 1.0f);
    QVector3D stCoatCol(0.5f, 0.5f, 0.5f);
    float stCoatW = 0.0f;
    float stRoughW = 0.0f;
    float stRoughTargetSum = 0.0f;
    float stMetalKill = 0.0f;
    float stGlowIntensity = 0.0f;
    QVector3D stGlowCol(1.0f, 0.35f, 0.05f);
    float stDirBias = 0.0f;
    float stWetCoat = 0.0f;
    const auto ssmSlot = slot(QStringLiteral("SurfaceStateMasks"));
    for (int i = 0; i < m_surfaceStates.size() && i < m_stateAmounts.size(); ++i) {
        const auto& st = m_surfaceStates[i];
        if (!st.enabled) continue;
        float rawAmt = m_stateAmounts[i];
        if (i < 4) {
            const QString maskParam = QStringLiteral("surface_state_mask_%1").arg(i + 1);
            if (inputOn(ssmSlot, maskParam)) {
                const float maskVal = float(ssmSlot.values.value(maskParam).toDouble(0.0));
                if (rawAmt > 1e-4f) rawAmt *= maskVal;
                else rawAmt = maskVal;
            }
        }
        const float amt = std::clamp(rawAmt * m_stateAdhesion, 0.0f, 1.0f);
        if (amt <= 1e-4f) continue;
        const QColor col(st.color);
        const QVector3D c(float(col.redF()), float(col.greenF()), float(col.blueF()));
        if (st.blendMode == 0) {
            // Darken / wet multiplier
            stTint *= QVector3D(
                1.0f + (c.x() - 1.0f) * amt,
                1.0f + (c.y() - 1.0f) * amt,
                1.0f + (c.z() - 1.0f) * amt);
        } else if (st.blendMode == 1) {
            // Tint
            stTint *= QVector3D(
                1.0f + (c.x() - 1.0f) * amt,
                1.0f + (c.y() - 1.0f) * amt,
                1.0f + (c.z() - 1.0f) * amt);
            const float w = amt * 0.45f;
            stCoatCol = stCoatCol * (1.0f - w) + c * w;
            stCoatW = std::min(1.0f, stCoatW + w);
        } else {
            // Opaque coat overlay (Dust, Frost, Blood)
            const float w = amt * 0.85f;
            stCoatCol = (stCoatW <= 1e-4f) ? c : (stCoatCol * (1.0f - w) + c * w);
            stCoatW = std::min(1.0f, stCoatW + w);
        }
        const float rw = std::clamp(float(st.roughnessWeight) * amt, 0.0f, 1.0f);
        if (rw > 1e-4f) {
            const float target = (st.roughnessMode == 1)
                ? std::clamp(m_roughness + float(st.roughnessTarget) * amt, 0.04f, 1.0f)
                : std::clamp(float(st.roughnessTarget), 0.04f, 1.0f);
            stRoughTargetSum += target * rw;
            stRoughW += rw;
        }
        if (st.killMetallic) stMetalKill = std::max(stMetalKill, amt);
        if (st.filmF0 > 0.001 || st.tagLiquid) stWetCoat = std::max(stWetCoat, amt * 0.75f);
        if (st.glowIntensity > 0.001) {
            const float g = float(st.glowIntensity) * amt;
            if (g > stGlowIntensity) stGlowCol = c;
            stGlowIntensity += g;
        }
        stDirBias = std::max(stDirBias, float(st.directionality) * amt);
    }
    p.uniforms.uStateTint[0] = stTint.x();
    p.uniforms.uStateTint[1] = stTint.y();
    p.uniforms.uStateTint[2] = stTint.z();
    p.uniforms.uStateTint[3] = std::clamp(stCoatW, 0.0f, 1.0f);
    p.uniforms.uStateCoatColor[0] = stCoatCol.x();
    p.uniforms.uStateCoatColor[1] = stCoatCol.y();
    p.uniforms.uStateCoatColor[2] = stCoatCol.z();
    p.uniforms.uStateCoatColor[3] = std::clamp(stRoughW, 0.0f, 1.0f);
    p.uniforms.uStateParams[0] = (stRoughW > 1e-4f) ? std::clamp(stRoughTargetSum / stRoughW, 0.04f, 1.0f) : 0.5f;
    p.uniforms.uStateParams[1] = std::clamp(stMetalKill, 0.0f, 1.0f);
    p.uniforms.uStateParams[2] = stGlowIntensity;
    p.uniforms.uStateParams[3] = stWetCoat;
    p.uniforms.uStateGlowColor[0] = stGlowCol.x();
    p.uniforms.uStateGlowColor[1] = stGlowCol.y();
    p.uniforms.uStateGlowColor[2] = stGlowCol.z();
    p.uniforms.uStateGlowColor[3] = std::clamp(stDirBias, 0.0f, 1.0f);
    if (stWetCoat > 0.01f && stWetCoat > p.uniforms.uCoatParams[0]) {
        p.uniforms.uCoatParams[0] = stWetCoat;
        p.uniforms.uCoatParams[1] = std::min(p.uniforms.uCoatParams[1], 0.06f);
        p.uniforms.uCoatParams[2] = 1.33f;
    }

    if (m_pathTraced && m_vkRenderer->supportsRayQuery()) {
        QByteArray stateHash;
        stateHash.append(reinterpret_cast<const char*>(&p.uniforms), sizeof(p.uniforms));
        stateHash.append(reinterpret_cast<const char*>(p.model.constData()), sizeof(float) * 16);
        stateHash.append(reinterpret_cast<const char*>(p.viewProj.constData()), sizeof(float) * 16);
        stateHash.append(reinterpret_cast<const char*>(&p.width), sizeof(int) * 4);
        stateHash.append(reinterpret_cast<const char*>(&p.drawGround), sizeof(bool));
        const QRgb gRgb = p.groundColor.rgb();
        stateHash.append(reinterpret_cast<const char*>(&gRgb), sizeof(gRgb));
        stateHash.append(reinterpret_cast<const char*>(&p.groundScale), sizeof(p.groundScale));
        stateHash.append(reinterpret_cast<const char*>(&m_materialGeneration), sizeof(int));
        const qint64 texKeys[4] = {
            m_baseImage.cacheKey(), m_normalImage.cacheKey(),
            m_rmaosImage.cacheKey(), m_emissiveImage.cacheKey()
        };
        stateHash.append(reinterpret_cast<const char*>(texKeys), sizeof(texKeys));
        if (stateHash != m_traceStateHash) {
            m_traceStateHash = stateHash;
            m_accumSamples = 0;
            m_traceBatchSize = 1;
            m_lastTraceFrame = QImage();
        }
        if (!forScreenshot && m_accumSamples >= m_traceMaxSamples && !m_lastTraceFrame.isNull()) {
            return m_lastTraceFrame;
        }
        const int remaining = std::max(1, m_traceMaxSamples - m_accumSamples);
        const int maxBatch = m_vkRenderer->maxTraceBatchSize();
        const int interactiveSpp = (maxBatch >= 64) ? 4 : (maxBatch >= 24 ? 2 : 1);
        const int batch = forScreenshot
            ? std::min(16, remaining)
            : (m_accumSamples == 0 ? std::min(interactiveSpp, remaining) : std::min(m_traceBatchSize, remaining));
        QElapsedTimer batchTimer;
        batchTimer.start();
        const auto requestedDenoiser = static_cast<VkPreviewRenderer::TraceDenoiserMode>(m_traceDenoiserMode);
        // In Auto mode: use 100% on-GPU Vulkan A-Trous for live viewport frames (0.2 ms, zero stutter),
        // and reserve NVIDIA OptiX RTX AI for screenshots or when explicitly selected in the Denoiser dropdown.
        const auto frameDenoiser = (requestedDenoiser == VkPreviewRenderer::TraceDenoiserMode::Auto)
            ? (forScreenshot ? VkPreviewRenderer::TraceDenoiserMode::OptiX : VkPreviewRenderer::TraceDenoiserMode::VulkanAtrous)
            : requestedDenoiser;
        const QImage frame = m_vkRenderer->renderPathTracedFrame(
            p, m_accumSamples, m_traceBounces, m_traceFireflyClamp, frameDenoiser, batch);
        const double ms = double(batchTimer.nsecsElapsed()) * 1e-6;
        if (!frame.isNull()) {
            m_accumSamples += batch;
            if (!forScreenshot) {
                m_lastTraceFrame = frame;
                // Adaptive batch sizing bounded by detected GPU tier (discrete vs iGPU + VRAM)
                // and live measured ms/sample: stays 1-spp snappy while orbiting or on weak GPUs,
                // and ramps up to 32-64 spp/frame on high-end discrete RT cards (e.g. Blackwell).
                if (m_accumSamples > 0) {
                    const int maxBatch = m_vkRenderer->maxTraceBatchSize();
                    const double budgetMs = m_vkRenderer->targetTraceFrameMs();
                    const double msPerSample = std::max(ms / double(batch), 0.12);
                    const int target = std::clamp(int(std::round(budgetMs / msPerSample)), 1, maxBatch);
                    m_traceBatchSize = std::min(target, std::max(m_traceBatchSize * 2, 4));
                }
                if (m_accumSamples < m_traceMaxSamples) {
                    QTimer::singleShot(8, this, [this] { update(); });
                }
            }
        }
        return frame;
    }
    return m_vkRenderer->renderFrame(p);
}

void PbrPreviewGL::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (!m_lastRenderedFrame.isNull() && event && event->oldSize().isValid() && event->oldSize() != event->size()) {
        m_isResizing = true;
        if (!m_resizeSettleTimer) {
            m_resizeSettleTimer = new QTimer(this);
            m_resizeSettleTimer->setSingleShot(true);
            connect(m_resizeSettleTimer, &QTimer::timeout, this, [this] {
                m_isResizing = false;
                update();
            });
        }
        m_resizeSettleTimer->start(100);
    }
}

void PbrPreviewGL::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(0x2d, 0x2f, 0x33));
    const QRectF frameRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath clipPath;
    clipPath.addRoundedRect(frameRect, 4.0, 4.0);
    painter.setClipPath(clipPath);
    if (!m_vkRenderer && m_shaderErrorLog.isEmpty()) {
        painter.fillRect(rect(), QColor(26, 26, 29));
        painter.setPen(QColor(138, 144, 156));
        painter.drawText(rect(), Qt::AlignCenter, tr("Initializing Vulkan 1.2 viewport…"));
        if (!m_vulkanInitScheduled) {
            m_vulkanInitScheduled = true;
            QPointer<PbrPreviewGL> self(this);
            QThreadPool::globalInstance()->start([self]() {
                const QString prof = qEnvironmentVariable("PBRM_STARTUP_PROFILE");
                QElapsedTimer et;
                if (!prof.isEmpty()) et.start();
                auto rendererHolder = std::make_shared<std::unique_ptr<VkPreviewRenderer>>(std::make_unique<VkPreviewRenderer>());
                QString vkErr;
                const bool ok = (*rendererHolder)->initialize(&vkErr);
                if (!prof.isEmpty()) {
                    QFile f(prof);
                    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                        f.write(QStringLiteral("preview: asyncVkInit (+%1 ms, ok=%2)\n").arg(et.elapsed()).arg(ok).toUtf8());
                }
                if (QCoreApplication* app = QCoreApplication::instance()) {
                    QMetaObject::invokeMethod(app, [self, rendererHolder, ok, vkErr]() {
                        if (!self) return; // rendererHolder cleanly destroys VkPreviewRenderer
                        if (!ok) {
                            self->m_shaderErrorLog = QStringLiteral("Vulkan 1.2 initialization failed: %1").arg(vkErr);
                        } else if (!self->m_vkRenderer) {
                            self->m_vkRenderer = std::move(*rendererHolder);
                            self->m_vkMeshDirty = true;
                            self->m_vkEnvDirty = true;
                        }
                        self->update();
                    }, Qt::QueuedConnection);
                }
            });
        }
        return;
    }
    QImage frame;
    if (m_isResizing && !m_lastRenderedFrame.isNull()) {
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        frame = m_lastRenderedFrame;
    } else {
        const int pixelWidth = std::max(16, int(width() * devicePixelRatioF()));
        const int pixelHeight = std::max(16, int(height() * devicePixelRatioF()));
        frame = renderVulkanImage(pixelWidth, pixelHeight, false);
        if (!frame.isNull()) m_lastRenderedFrame = frame;
    }
    if (!frame.isNull()) {
        painter.drawImage(rect(), frame);
    } else {
        painter.fillRect(rect(), QColor(26, 26, 29));
        painter.setPen(QColor(220, 120, 120));
        painter.drawText(rect().adjusted(16, 16, -16, -16), Qt::AlignCenter | Qt::TextWordWrap,
            m_shaderErrorLog.isEmpty() ? tr("Vulkan 1.2 renderer unavailable.") : m_shaderErrorLog);
    }
    drawViewportOverlays(painter);
    painter.setClipping(false);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0x44, 0x48, 0x50), 1.0));
    painter.drawRoundedRect(frameRect, 4.0, 4.0);
}


void PbrPreviewGL::mousePressEvent(QMouseEvent* event)
{
    setFocus();
    if(m_freeCamera){
        if(event->button()==Qt::LeftButton)setFreeCamera(false);      // confirm the flown position
        else if(event->button()==Qt::RightButton)cancelFreeCamera();  // back to where the flight started
        event->accept();return;
    }
    // The brush takes an unmodified LMB before anything else claims it. Shift
    // and Ctrl still pan and dolly, so the view stays navigable mid-stroke
    // without disarming the brush.
    if(m_maskPaint&&event->button()==Qt::LeftButton&&!(event->modifiers()&(Qt::ShiftModifier|Qt::ControlModifier))
        &&navGizmoHitTest(event->position())<0){
        const QPointF uv=pickUv(event->position());
        if(uv.x()>=0.0){
            m_painting=true;
            m_brushCursor=event->position();
            emit maskPainted(uv);
            event->accept();return;
        }
    }
    if(m_trianglePicking&&event->button()==Qt::LeftButton&&!(event->modifiers()&(Qt::ShiftModifier|Qt::ControlModifier))
        &&navGizmoHitTest(event->position())<0){
        const int triangle=pickTriangle(event->position());
        if(triangle>=0){emit meshTrianglePicked(triangle);event->accept();return;}
    }
    if(event->button()==Qt::LeftButton){
        const int hit=navGizmoHitTest(event->position());
        if(hit>=0&&hit<6){
            static const AxisView axisViews[6]={AxisView::Right,AxisView::Left,AxisView::Top,AxisView::Bottom,AxisView::Front,AxisView::Back};
            setAxisView(axisViews[hit]);
            event->accept();return;
        }
        if(hit==6){m_navDrag=true;m_lastMouse=event->position();update();event->accept();return;}
        // The split divider is a handle: grab it and it follows the cursor.
        if (nearDebugSplit(event->position())) {
            m_splitDrag = true;
            setCursor(Qt::SplitHCursor);
            updateSplitPill(true, splitScreenX(m_debugSplit), event->position().y(), true);
            update();
            event->accept();
            return;
        }
    }
    if (event->button() == Qt::LeftButton) {
        m_clickStartPos = event->position();
        m_clickMoved = false;
    }
    m_lastMouse=event->position();m_dragButton=event->button();event->accept();
}

void PbrPreviewGL::mouseMoveEvent(QMouseEvent* event)
{
    if(m_freeCamera){
        if(m_recentering){m_recentering=false;m_lastMouse=event->position();return;}
        const QPointF center(width()*0.5,height()*0.5);
        const QPointF delta=event->position()-center;
        if(!delta.isNull()){
            m_yaw+=float(delta.x())*.2f;
            m_pitch=std::clamp(m_pitch+float(delta.y())*.2f,-89.9f,89.9f);
            m_recentering=true;
            QCursor::setPos(mapToGlobal(QPoint(width()/2,height()/2)));
            update();
        }
        event->accept();return;
    }
    if (m_splitDrag) {
        dragDebugSplit(event->position());
        m_lastMouse = event->position();
        setCursor(Qt::SplitHCursor);
        updateSplitPill(true, splitScreenX(m_debugSplit), event->position().y(), true);
        event->accept();
        return;
    }
    updateSplitPill(false, 0.0, 0.0, false);
    if(m_maskPaint){
        // The ring tracks whether or not a button is down, so the brush size is
        // visible before committing to a stroke.
        m_brushCursor=event->position();
        if(m_painting){
            const QPointF uv=pickUv(event->position());
            if(uv.x()>=0.0)emit maskPainted(uv);
            m_lastMouse=event->position();
            update();event->accept();return;
        }
        update();
    }
    // Show the resize cursor whenever the divider is under the pointer, so it
    // reads as a handle rather than a painted line.
    if(m_dragButton==Qt::NoButton&&!m_maskPaint)
        setCursor(nearDebugSplit(event->position())?Qt::SplitHCursor:Qt::ArrowCursor);
    if (m_dragButton == Qt::LeftButton && !m_clickMoved
        && (event->position() - m_clickStartPos).manhattanLength() > 4.0) {
        m_clickMoved = true;
    }
    const QPointF delta=event->position()-m_lastMouse;m_lastMouse=event->position();
    if(m_navDrag){
        // The nav gizmo is another way to orbit, so it is locked out in 2D too.
        if(!m_flatView){
            m_yaw+=float(delta.x())*.5f;m_pitch=std::clamp(m_pitch+float(delta.y())*.5f,-89.9f,89.9f);
            update();emit cameraChanged();
        }
        return;
    }
    if(m_dragButton==Qt::NoButton){
        const int hover=navGizmoHitTest(event->position());
        if(hover!=m_navHover){m_navHover=hover;update();}
    }
    // Camera bindings match the NifSkope build (Blender scheme): MMB orbit,
    // Shift+MMB pan, Ctrl+MMB dolly, wheel zoom.
    if(m_dragButton==Qt::MiddleButton){
        if(event->modifiers()&Qt::ShiftModifier){const float scale=.0035f*m_distance;m_pan+=QVector2D(float(delta.x())*scale,float(-delta.y())*scale);}
        else if(event->modifiers()&Qt::ControlModifier){m_distance=std::clamp(m_distance+float(delta.x()+delta.y())*.012f,.25f,25.0f);}
        // 2D is a texture view, so the camera stays square: pan and zoom only.
        // Orbiting it turned the plane into a skewed parallelogram, which is
        // not a 2D view of anything. Environment spin is still allowed.
        else if(!m_flatView){m_yaw+=float(delta.x())*.5f;m_pitch=std::clamp(m_pitch+float(delta.y())*.5f,-89.9f,89.9f);}
        update();emit cameraChanged();
    }
    else if(m_dragButton==Qt::LeftButton&&(event->modifiers()&Qt::ShiftModifier)){
        if(m_derivedEnvironmentShadow){emit environmentYawDragged(float(delta.x())*.4f);}
        else{m_keyYaw+=float(delta.x())*.5f;m_keyPitch=std::clamp(m_keyPitch-float(delta.y())*.5f,-89.0f,89.0f);update();emit lightAnglesChanged(m_keyYaw,m_keyPitch);}
    }
    else if(m_dragButton==Qt::LeftButton&&(event->modifiers()&Qt::ControlModifier)){
        // Ctrl+LMB spins the environment (and its derived lighting) around the object.
        emit environmentYawDragged(float(delta.x())*.4f);
    }
}

void PbrPreviewGL::mouseReleaseEvent(QMouseEvent* event)
{
    const bool wasClick = (event->button() == Qt::LeftButton && m_dragButton == Qt::LeftButton
                           && !m_clickMoved && !m_painting && !m_navDrag && !m_splitDrag && !m_flatView
                           && !m_trianglePicking && !m_maskPaint);
    if(m_painting&&event->button()==Qt::LeftButton){m_painting=false;update();}
    if(m_navDrag&&event->button()==Qt::LeftButton){m_navDrag=false;update();}
    if (m_splitDrag && event->button() == Qt::LeftButton) {
        m_splitDrag = false;
        updateSplitPill(false, 0.0, 0.0, false);
        update();
    }
    if(event->button()==m_dragButton)m_dragButton=Qt::NoButton;
    if (wasClick) {
        const int hit = pickSubmeshAt(event->position());
        const bool additive = (event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier)) != 0;
        emit submeshClicked(hit, additive);
    }
    event->accept();
}

void PbrPreviewGL::wheelEvent(QWheelEvent* event)
{
    if(m_freeCamera){
        m_freeCamSpeed=std::clamp(m_freeCamSpeed*(event->angleDelta().y()>0?1.25f:0.8f),.05f,50.0f);
        update();event->accept();return;
    }
    m_distance=std::clamp(m_distance*std::pow(.85f,float(event->angleDelta().y())/120.0f),.25f,25.0f);update();emit cameraChanged();event->accept();
}

void PbrPreviewGL::keyPressEvent(QKeyEvent* event)
{
    if(event->key()==Qt::Key_F&&(event->modifiers()&Qt::ShiftModifier)){setFreeCamera(!m_freeCamera);event->accept();return;}
    if(m_freeCamera){
        switch(event->key()){
        case Qt::Key_Escape:cancelFreeCamera();event->accept();return;
        case Qt::Key_W:m_freeKeys|=1u;event->accept();return;
        case Qt::Key_A:m_freeKeys|=2u;event->accept();return;
        case Qt::Key_S:m_freeKeys|=4u;event->accept();return;
        case Qt::Key_D:m_freeKeys|=8u;event->accept();return;
        case Qt::Key_Q:m_freeKeys|=16u;event->accept();return;
        case Qt::Key_E:m_freeKeys|=32u;event->accept();return;
        case Qt::Key_Shift:m_freeKeys|=64u;event->accept();return;
        default:event->accept();return; // the flight owns the keyboard
        }
    }
    const bool ctrl=event->modifiers()&Qt::ControlModifier;
    const bool shift=event->modifiers()&Qt::ShiftModifier;
    const bool keypad=event->modifiers()&Qt::KeypadModifier;
    if(event->key()==Qt::Key_F){frameObject();event->accept();return;}
    // Flat 2D is a locked square texture view. Orbit is already blocked on the
    // mouse, but the whole Blender numpad block was still live — an axis snap
    // there tilts the plane away and leaves no way back, since the very
    // controls that would recover it are the ones that are locked out. Framing
    // and Home stay; everything that moves the camera does not.
    if(m_flatView&&(keypad||event->key()==Qt::Key_1||event->key()==Qt::Key_3
        ||event->key()==Qt::Key_5||event->key()==Qt::Key_7)){event->accept();return;}
    if(event->key()==Qt::Key_Home){resetView();event->accept();return;}
    if(event->key()==Qt::Key_5){setProjection(m_projection==Projection::Perspective?Projection::Orthographic:Projection::Perspective);event->accept();return;}
    if(event->key()==Qt::Key_1){setAxisView(ctrl?AxisView::Back:AxisView::Front);event->accept();return;}
    if(event->key()==Qt::Key_3){setAxisView(ctrl?AxisView::Left:AxisView::Right);event->accept();return;}
    if(event->key()==Qt::Key_7){setAxisView(ctrl?AxisView::Bottom:AxisView::Top);event->accept();return;}
    if(keypad){
        // The rest of the Blender numpad block (as in the NifSkope build):
        // 2/4/6/8 orbit steps (Shift pans), 9 opposite view, +/- zoom steps.
        const auto orbitStep=[this](float pitchDelta,float yawDelta){
            m_yaw+=yawDelta;m_pitch=std::clamp(m_pitch+pitchDelta,-89.9f,89.9f);update();emit cameraChanged();
        };
        const auto panStep=[this](float x,float y){
            m_pan+=QVector2D(x,y)*(0.10f*m_distance);update();emit cameraChanged();
        };
        switch(event->key()){
        case Qt::Key_2:if(shift)panStep(0,1);else orbitStep(15,0);event->accept();return;
        case Qt::Key_8:if(shift)panStep(0,-1);else orbitStep(-15,0);event->accept();return;
        case Qt::Key_4:if(shift)panStep(1,0);else orbitStep(0,-15);event->accept();return;
        case Qt::Key_6:if(shift)panStep(-1,0);else orbitStep(0,15);event->accept();return;
        case Qt::Key_9:m_yaw+=180.0f;m_pitch=-m_pitch;update();emit cameraChanged();event->accept();return;
        case Qt::Key_Plus:m_distance=std::clamp(m_distance/1.2f,.25f,25.0f);update();emit cameraChanged();event->accept();return;
        case Qt::Key_Minus:m_distance=std::clamp(m_distance*1.2f,.25f,25.0f);update();emit cameraChanged();event->accept();return;
        case Qt::Key_Period:frameObject();event->accept();return;
        default:break;
        }
    }
    QWidget::keyPressEvent(event);
}

void PbrPreviewGL::keyReleaseEvent(QKeyEvent* event)
{
    if(m_freeCamera&&!event->isAutoRepeat()){
        switch(event->key()){
        case Qt::Key_W:m_freeKeys&=~1u;break;
        case Qt::Key_A:m_freeKeys&=~2u;break;
        case Qt::Key_S:m_freeKeys&=~4u;break;
        case Qt::Key_D:m_freeKeys&=~8u;break;
        case Qt::Key_Q:m_freeKeys&=~16u;break;
        case Qt::Key_E:m_freeKeys&=~32u;break;
        case Qt::Key_Shift:m_freeKeys&=~64u;break;
        default:break;
        }
        event->accept();return;
    }
    QWidget::keyReleaseEvent(event);
}

void PbrPreviewGL::focusOutEvent(QFocusEvent* event)
{
    if(m_freeCamera)setFreeCamera(false); // never leave the keyboard grabbed
    QWidget::focusOutEvent(event);
}

void PbrPreviewGL::leaveEvent(QEvent* event)
{
    if(m_navHover!=-1){m_navHover=-1;update();}
    // Drop the ring on the way out, and end any stroke the release was missed
    // for — dragging off the widget must not leave the brush stuck down.
    if(m_brushCursor.x()>=0){m_brushCursor=QPointF(-1,-1);update();}
    m_painting=false;
    QWidget::leaveEvent(event);
}

void PbrPreviewGL::dragEnterEvent(QDragEnterEvent* event)
{
    const QMimeData* md = event->mimeData();
    if (!md) return;
    if (md->hasFormat(QStringLiteral("application/x-fo4-pbrm-tab-index"))
        || md->hasFormat(QStringLiteral("application/x-fo4-pbrm-active-material"))) {
        event->acceptProposedAction();
        return;
    }
    if (md->hasUrls()) {
        for (const QUrl& u : md->urls()) {
            if (!u.isLocalFile()) continue;
            const QString f = u.toLocalFile();
            if (PreviewMeshes::isSupportedMeshExtension(f)
                || f.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
                || f.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    event->ignore();
}

void PbrPreviewGL::dragMoveEvent(QDragMoveEvent* event)
{
    event->acceptProposedAction();
}

void PbrPreviewGL::dropEvent(QDropEvent* event)
{
    const QMimeData* md = event->mimeData();
    if (!md) return;
    const bool useActive = md->hasFormat(QStringLiteral("application/x-fo4-pbrm-active-material"));
    QString materialFile;
    QString meshFile;
    if (md->hasUrls()) {
        for (const QUrl& u : md->urls()) {
            if (!u.isLocalFile()) continue;
            const QString f = u.toLocalFile();
            if (PreviewMeshes::isSupportedMeshExtension(f)) { meshFile = f; break; }
            if (f.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
                || f.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) {
                materialFile = f;
                break;
            }
        }
    }
    if (!meshFile.isEmpty()) {
        event->acceptProposedAction();
        emit meshFileDropped(meshFile);
        return;
    }
    if (useActive || !materialFile.isEmpty()) {
        int hit = pickSubmeshAt(event->position());
        if (hit < 0 && m_mesh.submeshes.size() == 1) hit = 0;
        event->acceptProposedAction();
        emit materialDroppedOnSubmesh(hit, materialFile, useActive);
        return;
    }
    event->ignore();
}

MaterialPreviewWidget::MaterialPreviewWidget(QWidget* parent, bool converterMode, const QString& initialTextureRoot) : QFrame(parent), m_converterMode(converterMode), m_textureRoot(initialTextureRoot)
{
    setObjectName(QStringLiteral("PreviewPanel"));
    setAcceptDrops(true);
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
    m_previewSplitter=new QSplitter(Qt::Vertical,this);
    m_previewSplitter->setHandleWidth(3);
    auto* canvasHost=new QFrame(m_previewSplitter);
    canvasHost->setObjectName(QStringLiteral("PreviewViewportPanel"));
    auto* canvasLayout=new QVBoxLayout(canvasHost);
    canvasLayout->setContentsMargins(6,6,6,6);canvasLayout->setSpacing(6);
    auto makeCloseBtn = [](const QString& tip, QWidget* parent) {
        auto* btn = new QToolButton(parent);
        btn->setObjectName(QStringLiteral("PaneCloseButton"));
        btn->setAutoRaise(true);
        btn->setFixedSize(18, 18);
        btn->setToolTip(tip);
        QPixmap pm(20, 20);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        {
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(QPen(QColor(0xb0, 0xb5, 0xbd), 1.3, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(2.5, 2.5), QPointF(7.5, 7.5));
            p.drawLine(QPointF(7.5, 2.5), QPointF(2.5, 7.5));
        }
        btn->setIcon(QIcon(pm));
        btn->setIconSize(QSize(10, 10));
        return btn;
    };
    auto* titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(6);
    m_title=new QLabel(tr("Material Preview"),canvasHost);m_title->setObjectName(QStringLiteral("SectionTitle"));
    auto* previewCloseBtn = makeCloseBtn(tr("Close Material Preview (F9)"), canvasHost);
    connect(previewCloseBtn, &QToolButton::clicked, this, &MaterialPreviewWidget::closeViewportRequested);
    titleRow->addWidget(m_title, 1);
    titleRow->addWidget(previewCloseBtn, 0, Qt::AlignVCenter);
    canvasLayout->addLayout(titleRow);
    auto* shaderErrorLabel=new QLabel(canvasHost);
    shaderErrorLabel->setWordWrap(true);
    shaderErrorLabel->setStyleSheet(QStringLiteral("background:#5a2326;color:#ffd4d6;border:1px solid #8a3a3e;border-radius:2px;padding:4px;"));
    shaderErrorLabel->hide();
    canvasLayout->addWidget(shaderErrorLabel);

    // Scene Outliner (placed in the Outliner tab below the 3D viewport)
    m_outlinerPanel = new QWidget(this);
    auto* outlinerLayout = new QVBoxLayout(m_outlinerPanel);
    outlinerLayout->setContentsMargins(6, 6, 6, 6);
    outlinerLayout->setSpacing(6);
    m_outlinerFilter = new QLineEdit(m_outlinerPanel);
    m_outlinerFilter->setPlaceholderText(tr("Filter scene…"));
    m_outlinerFilter->setClearButtonEnabled(true);
    outlinerLayout->addWidget(m_outlinerFilter);

    class SceneOutlinerTree final : public QTreeWidget {
    public:
        using QTreeWidget::QTreeWidget;
        std::function<void(const QString&)> onMeshDropped;
        std::function<void(const QString&, const QString&, bool)> onMaterialDropped; // submeshName, materialPath, useActive
    protected:
        void drawRow(QPainter* painter, const QStyleOptionViewItem& options, const QModelIndex& index) const override {
            const QModelIndex col0 = index.siblingAtColumn(0);
            const bool isSel = selectionModel() && selectionModel()->isSelected(col0);
            bool paintedBg = false;
            if (isSel) {
                const bool isPrimary = (currentIndex().siblingAtColumn(0) == col0);
                painter->fillRect(QRect(0, options.rect.top(), viewport()->width(), options.rect.height()),
                                  isPrimary ? QColor(0x33, 0x4d, 0x80) : QColor(0x1d, 0x31, 0x4d));
                paintedBg = true;
            } else if (col0.data(Qt::UserRole + 2).toString() == QLatin1String("submesh") && selectionModel()) {
                const int rows = model()->rowCount(col0);
                for (int r = 0; r < rows; ++r) {
                    if (selectionModel()->isSelected(model()->index(r, 0, col0))) {
                        painter->fillRect(QRect(0, options.rect.top(), viewport()->width(), options.rect.height()), QColor(0x1d, 0x31, 0x4d));
                        paintedBg = true;
                        break;
                    }
                }
            }
            if (!paintedBg) {
                const QModelIndex hov = viewport()->underMouse()
                    ? indexAt(viewport()->mapFromGlobal(QCursor::pos()))
                    : QModelIndex();
                if (hov.isValid() && hov.siblingAtColumn(0) == col0) {
                    painter->fillRect(QRect(0, options.rect.top(), viewport()->width(), options.rect.height()), QColor(0x32, 0x35, 0x3b));
                } else if (options.features & QStyleOptionViewItem::Alternate) {
                    painter->fillRect(QRect(0, options.rect.top(), viewport()->width(), options.rect.height()), QColor(0x2d, 0x30, 0x34));
                }
            }
            QTreeWidget::drawRow(painter, options, index);
        }
        void drawBranches(QPainter* painter, const QRect& rect, const QModelIndex& index) const override {
            if (!model() || !model()->hasChildren(index)) return;
            static const QPixmap kDown(QStringLiteral(":/chevron_down.xpm"));
            static const QPixmap kRight(QStringLiteral(":/chevron_right.xpm"));
            const QPixmap& pm = isExpanded(index) ? kDown : kRight;
            if (pm.isNull()) return;
            const int ind = indentation();
            const int cellLeft = rect.right() - ind + 1;
            const int px = cellLeft + 2 + (ind - 2 - pm.width()) / 2;
            const int py = rect.top() + (rect.height() - pm.height()) / 2;
            painter->drawPixmap(px, py, pm);
        }
        void mouseMoveEvent(QMouseEvent* e) override {
            QTreeWidget::mouseMoveEvent(e);
            viewport()->update();
        }
        void leaveEvent(QEvent* e) override {
            QTreeWidget::leaveEvent(e);
            viewport()->update();
        }
        void dragEnterEvent(QDragEnterEvent* e) override {
            const QMimeData* md = e->mimeData();
            if (md && (md->hasFormat(QStringLiteral("application/x-fo4-pbrm-tab-index"))
                       || md->hasFormat(QStringLiteral("application/x-fo4-pbrm-active-material")))) {
                e->acceptProposedAction();
                return;
            }
            if (md && md->hasUrls()) {
                for (const QUrl& u : md->urls()) {
                    if (!u.isLocalFile()) continue;
                    const QString f = u.toLocalFile();
                    if (PreviewMeshes::isSupportedMeshExtension(f)
                        || f.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
                        || f.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) {
                        e->acceptProposedAction();
                        return;
                    }
                }
            }
            e->ignore();
        }
        void dragMoveEvent(QDragMoveEvent* e) override {
            if (QTreeWidgetItem* hit = itemAt(e->position().toPoint()))
                setCurrentItem(hit);
            e->acceptProposedAction();
        }
        void dropEvent(QDropEvent* e) override {
            const QMimeData* md = e->mimeData();
            if (!md) return;
            const bool useActive = md->hasFormat(QStringLiteral("application/x-fo4-pbrm-active-material"));
            QString meshFile, matFile;
            if (md->hasUrls()) {
                for (const QUrl& u : md->urls()) {
                    if (!u.isLocalFile()) continue;
                    const QString f = u.toLocalFile();
                    if (PreviewMeshes::isSupportedMeshExtension(f)) { meshFile = f; break; }
                    if (f.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
                        || f.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) {
                        matFile = f;
                        break;
                    }
                }
            }
            if (!meshFile.isEmpty()) {
                e->acceptProposedAction();
                if (onMeshDropped) onMeshDropped(meshFile);
                return;
            }
            if (useActive || !matFile.isEmpty()) {
                QTreeWidgetItem* hit = itemAt(e->position().toPoint());
                QString submeshName;
                if (hit) {
                    submeshName = hit->data(0, Qt::UserRole).toString();
                    if (submeshName.isEmpty() && hit->parent())
                        submeshName = hit->parent()->data(0, Qt::UserRole).toString();
                }
                if (!submeshName.isEmpty()) {
                    e->acceptProposedAction();
                    if (onMaterialDropped) onMaterialDropped(submeshName, matFile, useActive);
                    return;
                }
            }
            e->ignore();
        }
    };
    auto* outlinerTree = new SceneOutlinerTree(m_outlinerPanel);
    outlinerTree->setColumnCount(2);
    outlinerTree->setHeaderHidden(true);
    outlinerTree->header()->setStretchLastSection(false);
    outlinerTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    outlinerTree->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    outlinerTree->header()->resizeSection(1, 20);
    outlinerTree->setAlternatingRowColors(false);
    outlinerTree->setIndentation(16);
    outlinerTree->setUniformRowHeights(true);
    outlinerTree->setIconSize(QSize(16, 16));
    outlinerTree->setAcceptDrops(true);
    outlinerTree->setDropIndicatorShown(true);
    outlinerTree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    outlinerTree->setContextMenuPolicy(Qt::CustomContextMenu);
    outlinerTree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    class OutlinerSelectionDelegate final : public QStyledItemDelegate {
    public:
        explicit OutlinerSelectionDelegate(QTreeWidget* tree) : QStyledItemDelegate(tree), m_tree(tree) {}
        void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
            QStyleOptionViewItem opt(option);
            initStyleOption(&opt, index);
            if (!m_tree) { QStyledItemDelegate::paint(painter, opt, index); return; }
            const QModelIndex col0 = index.siblingAtColumn(0);
            const QString kind = col0.data(Qt::UserRole + 2).toString();
            const bool isSubmesh = (kind == QLatin1String("submesh"));
            const bool isSelected = (opt.state & QStyle::State_Selected) != 0;
            bool childMatSelected = false;
            bool childMatPrimary = false;
            if (isSubmesh) {
                const int rows = index.model()->rowCount(col0);
                for (int r = 0; r < rows; ++r) {
                    const QModelIndex ch = index.model()->index(r, 0, col0);
                    if (m_tree->selectionModel() && m_tree->selectionModel()->isSelected(ch)) {
                        childMatSelected = true;
                        if (m_tree->currentIndex().siblingAtColumn(0) == ch) childMatPrimary = true;
                    }
                }
            }
            if (isSelected || childMatSelected) {
                const bool isPrimary = (m_tree->currentIndex().siblingAtColumn(0) == col0) || childMatPrimary;
                const QColor bgCol = (isSelected && m_tree->currentIndex().siblingAtColumn(0) == col0)
                    ? QColor(0x33, 0x4d, 0x80)
                    : QColor(0x1d, 0x31, 0x4d);
                painter->save();
                painter->fillRect(opt.rect, bgCol);
                int x = opt.rect.left() + 3;
                if (!opt.icon.isNull()) {
                    const QSize isz = opt.decorationSize.isValid() ? opt.decorationSize : QSize(16, 16);
                    const int iy = opt.rect.top() + (opt.rect.height() - isz.height()) / 2;
                    if (index.column() == 1) {
                        const int ix = opt.rect.left() + (opt.rect.width() - isz.width()) / 2;
                        opt.icon.paint(painter, QRect(ix, iy, isz.width(), isz.height()));
                    } else {
                        painter->setRenderHint(QPainter::Antialiasing, true);
                        painter->setBrush(Qt::NoBrush);
                        painter->setPen(QPen(QColor(0x9a, 0xb2, 0xd8, isSelected ? 175 : 130), 0.95));
                        painter->drawRoundedRect(QRectF(x + 0.75, iy + 0.75, isz.width() - 1.5, isz.height() - 1.5), 3.0, 3.0);
                        opt.icon.paint(painter, QRect(x, iy, isz.width(), isz.height()));
                        x += isz.width() + 5;
                    }
                }
                if (!opt.text.isEmpty()) {
                    const QColor textCol = isSubmesh
                        ? (isPrimary ? QColor(0xff, 0xaa, 0x40) : QColor(0xe0, 0x6c, 0x44))
                        : QColor(0xe6, 0xe9, 0xef);
                    painter->setPen(textCol);
                    painter->setFont(opt.font);
                    const QRect textRect(x, opt.rect.top(), std::max(0, opt.rect.right() - x - 4), opt.rect.height());
                    const QString elided = painter->fontMetrics().elidedText(opt.text, Qt::ElideRight, textRect.width());
                    painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);
                }
                painter->restore();
                return;
            }
            if (index.column() == 1 && !isSelected && !childMatSelected) {
                const bool rowHovered = m_tree && m_tree->viewport()->underMouse()
                    && m_tree->indexAt(m_tree->viewport()->mapFromGlobal(QCursor::pos())).siblingAtColumn(0) == col0;
                if (rowHovered)
                    painter->fillRect(opt.rect, QColor(0x32, 0x35, 0x3b));
                else if (opt.features & QStyleOptionViewItem::Alternate)
                    painter->fillRect(opt.rect, opt.palette.alternateBase());
                if (!opt.icon.isNull()) {
                    const QSize isz = opt.decorationSize.isValid() ? opt.decorationSize : QSize(16, 16);
                    const int ix = opt.rect.left() + (opt.rect.width() - isz.width()) / 2;
                    const int iy = opt.rect.top() + (opt.rect.height() - isz.height()) / 2;
                    opt.icon.paint(painter, QRect(ix, iy, isz.width(), isz.height()));
                }
                return;
            }
            QStyledItemDelegate::paint(painter, opt, index);
        }
    private:
        QTreeWidget* m_tree = nullptr;
    };
    outlinerTree->setMouseTracking(true);
    outlinerTree->setAlternatingRowColors(true);
    outlinerTree->setItemDelegate(new OutlinerSelectionDelegate(outlinerTree));
    outlinerTree->onMeshDropped = [this](const QString& path) { importMeshFile(path, true); };
    outlinerTree->onMaterialDropped = [this](const QString& submeshName, const QString& matPath, bool useActive) {
        assignTemporarySubmeshMaterial(submeshName, matPath, useActive);
    };
    m_sceneOutliner = outlinerTree;
    outlinerLayout->addWidget(m_sceneOutliner, 1);

    connect(m_outlinerFilter, &QLineEdit::textChanged, this, [this] { rebuildSceneOutliner(); });
    auto syncOutlinerSelection = [this] {
        if (!m_sceneOutliner || !m_materialCanvas) return;
        int primaryIdx = -1;
        QSet<int> selectedSet;
        auto itemSubmeshIndex = [](QTreeWidgetItem* it) -> int {
            if (!it) return -1;
            const QString kind = it->data(0, Qt::UserRole + 2).toString();
            if (kind == QLatin1String("submesh") || kind == QLatin1String("material"))
                return it->data(0, Qt::UserRole + 1).toInt();
            return -1;
        };
        if (QTreeWidgetItem* cur = m_sceneOutliner->currentItem()) {
            if (cur->isSelected()) primaryIdx = itemSubmeshIndex(cur);
        }
        for (QTreeWidgetItem* sel : m_sceneOutliner->selectedItems()) {
            const int idx = itemSubmeshIndex(sel);
            if (idx >= 0) selectedSet.insert(idx);
        }
        if (primaryIdx < 0 && !selectedSet.isEmpty())
            primaryIdx = *selectedSet.cbegin();
        QSet<int> secondarySet = selectedSet;
        secondarySet.remove(primaryIdx);
        m_materialCanvas->setSelectedSubmeshes(primaryIdx, secondarySet);

        // Tint selected mesh names in the Outliner (primary = orange, secondary = red-orange)
        QTreeWidgetItem* root = m_sceneOutliner->topLevelItem(0);
        if (root) {
            for (int i = 0; i < root->childCount(); ++i) {
                QTreeWidgetItem* smItem = root->child(i);
                const int idx = smItem->data(0, Qt::UserRole + 1).toInt();
                const bool isVis = m_materialCanvas->isSubmeshVisible(idx);
                if (idx == primaryIdx) smItem->setForeground(0, QColor(0xff, 0xaa, 0x38));
                else if (secondarySet.contains(idx)) smItem->setForeground(0, QColor(0xe0, 0x6c, 0x44));
                else smItem->setForeground(0, isVis ? QColor(0xe6, 0xe9, 0xef) : QColor(0x78, 0x7e, 0x8a));
            }
        }
        m_sceneOutliner->viewport()->update();
    };
    connect(m_sceneOutliner, &QTreeWidget::itemSelectionChanged, this, syncOutlinerSelection);
    connect(m_sceneOutliner, &QTreeWidget::currentItemChanged, this, [syncOutlinerSelection](QTreeWidgetItem*, QTreeWidgetItem*) {
        syncOutlinerSelection();
    });
    connect(m_sceneOutliner, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int col) {
        if (!item) return;
        const QString kind = item->data(0, Qt::UserRole + 2).toString();
        if (col == 1 && kind == QLatin1String("submesh")) {
            const int smIdx = item->data(0, Qt::UserRole + 1).toInt();
            if (smIdx >= 0) {
                m_materialCanvas->setSubmeshVisible(smIdx, !m_materialCanvas->isSubmeshVisible(smIdx));
                rebuildSceneOutliner();
            }
            return;
        }
        if (col == 0 && kind == QLatin1String("material")) {
            const QString smName = item->data(0, Qt::UserRole).toString();
            const QString matPath = item->data(0, Qt::UserRole + 3).toString();
            if (!smName.isEmpty() && !matPath.isEmpty() && m_submeshAssignments.value(smName) != matPath) {
                m_submeshAssignments.insert(smName, matPath);
                applySubmeshAssignments();
                // Update text brightness among sibling material rows without resetting selection
                if (QTreeWidgetItem* parent = item->parent()) {
                    for (int i = 0; i < parent->childCount(); ++i) {
                        QTreeWidgetItem* sib = parent->child(i);
                        const bool active = (sib->data(0, Qt::UserRole + 3).toString() == matPath);
                        QFont sf = sib->font(0);
                        sf.setBold(active);
                        sib->setFont(0, sf);
                        sib->setForeground(0, active ? QColor(0xe6, 0xe9, 0xef) : QColor(0x8e, 0x95, 0xa2));
                    }
                }
            }
        }
    });
    connect(m_sceneOutliner, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int col) {
        if (!item || col != 0) return;
        if (item->data(0, Qt::UserRole + 2).toString() == QLatin1String("material")) {
            const QString matPath = item->data(0, Qt::UserRole + 3).toString();
            if (!matPath.isEmpty()) {
                const bool fromBa2 = matPath.startsWith(QStringLiteral("ba2://"));
                const QString dp = fromBa2 ? matPath.section(QLatin1Char('|'), 1) : matPath;
                const bool isKnownMat = dp.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive);
                if (isKnownMat && (fromBa2 || QFileInfo::exists(matPath))) {
                    emit materialActivated(matPath);
                }
            }
        }
    });
    connect(m_sceneOutliner, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QTreeWidgetItem* item = m_sceneOutliner->itemAt(pos);
        if (!item) return;
        const QString kind = item->data(0, Qt::UserRole + 2).toString();
        QString submeshName = item->data(0, Qt::UserRole).toString();
        int smIdx = item->data(0, Qt::UserRole + 1).toInt();
        if (submeshName.isEmpty() && item->parent()) {
            submeshName = item->parent()->data(0, Qt::UserRole).toString();
            smIdx = item->parent()->data(0, Qt::UserRole + 1).toInt();
        }
        QMenu menu(m_sceneOutliner);
        if (!submeshName.isEmpty()) {
            const QString rowMat = (kind == QLatin1String("material")) ? item->data(0, Qt::UserRole + 3).toString() : QString();
            const QString assigned = !rowMat.isEmpty() ? rowMat : m_submeshAssignments.value(submeshName);
            const bool fromBa2 = assigned.startsWith(QStringLiteral("ba2://"));
            const bool isLooseFile = !assigned.isEmpty() && !fromBa2 && QFileInfo::exists(assigned);
            const QString dp = fromBa2 ? assigned.section(QLatin1Char('|'), 1) : assigned;
            const bool isOpenableMat = !assigned.isEmpty() && (fromBa2 || isLooseFile)
                && (dp.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
                    || dp.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive));
            if (isOpenableMat) {
                menu.addAction(tr("Open Material in Tab"), this, [this, assigned] {
                    emit materialActivated(assigned);
                });
            }
            menu.addAction(tr("Assign Material (.pbrm / .pbrmsrc / .bgsm / .bgem)…"), this, [this, submeshName] {
                const QString cur = m_submeshAssignments.value(submeshName);
                const QString start = (!cur.isEmpty() && !cur.startsWith(QStringLiteral("ba2://")))
                    ? QFileInfo(cur).absolutePath()
                    : QFileInfo(m_assignmentsMeshPath).absolutePath();
                const QString picked = QFileDialog::getOpenFileName(this, tr("Assign Material to %1").arg(submeshName),
                    start, tr("Materials (*.pbrm *.pbrmsrc *.bgsm *.bgem);;PBR Materials (*.pbrm *.pbrmsrc);;Fallout 4 Materials (*.bgsm *.bgem)"));
                if (!picked.isEmpty())
                    assignTemporarySubmeshMaterial(submeshName, picked, false);
            });
            menu.addAction(tr("Use Edited Material (Temporary)"), this, [this, submeshName] {
                assignTemporarySubmeshMaterial(submeshName, QString(), true);
            });
            if (m_autoSubmeshAssignments.contains(submeshName)) {
                menu.addAction(tr("Reset to Auto-Detected Material"), this, [this, submeshName] {
                    m_submeshAssignments.insert(submeshName, m_autoSubmeshAssignments.value(submeshName));
                    m_tempSubmeshOverrides.remove(submeshName);
                    applySubmeshAssignments();
                    rebuildSceneOutliner();
                });
            }
            if (isLooseFile) {
                menu.addAction(tr("Show Material in Explorer"), this, [assigned] {
                    QProcess::startDetached(QStringLiteral("explorer.exe"),
                        {QStringLiteral("/select,") + QDir::toNativeSeparators(assigned)});
                });
            }
            menu.addSeparator();
            if (smIdx >= 0) {
                const bool vis = m_materialCanvas->isSubmeshVisible(smIdx);
                menu.addAction(vis ? tr("Hide Mesh") : tr("Show Mesh"), this, [this, smIdx, vis] {
                    m_materialCanvas->setSubmeshVisible(smIdx, !vis);
                    rebuildSceneOutliner();
                });
                menu.addAction(tr("Isolate This Mesh"), this, [this, smIdx] {
                    const int n = m_materialCanvas->mesh().submeshes.size();
                    for (int i = 0; i < n; ++i) m_materialCanvas->setSubmeshVisible(i, i == smIdx);
                    rebuildSceneOutliner();
                });
            }
        } else if (kind.isEmpty() && !m_assignmentsMeshPath.isEmpty() && QFileInfo::exists(m_assignmentsMeshPath)) {
            const QString meshPath = m_assignmentsMeshPath;
            menu.addAction(tr("Show Mesh in Explorer"), this, [meshPath] {
                QProcess::startDetached(QStringLiteral("explorer.exe"),
                    {QStringLiteral("/select,") + QDir::toNativeSeparators(meshPath)});
            });
            menu.addSeparator();
        }
        menu.addAction(tr("Show All Meshes"), this, [this] {
            m_materialCanvas->clearHiddenSubmeshes();
            rebuildSceneOutliner();
        });
        if (!m_assignmentsMeshPath.isEmpty() && !m_submeshAssignments.isEmpty()) {
            menu.addSeparator();
            menu.addAction(tr("Save Material Assignments to .pbrmset"), this, [this] {
                m_tempSubmeshOverrides.clear();
                saveSubmeshAssignments();
                rebuildSceneOutliner();
            });
        }
        menu.exec(m_sceneOutliner->viewport()->mapToGlobal(pos));
    });

    m_stack=new QStackedWidget(canvasHost);
    m_previewContainer=new QWidget(m_stack);
    auto* previewSplit=new QHBoxLayout(m_previewContainer);previewSplit->setContentsMargins(0,0,0,0);previewSplit->setSpacing(2);
    m_materialCanvas=new PbrPreviewGL(m_previewContainer);
    m_referenceCanvas=new PbrPreviewGL(m_previewContainer);
    m_referenceCanvas->hide();
    previewSplit->addWidget(m_materialCanvas,1);previewSplit->addWidget(m_referenceCanvas,1);
    m_textureCanvas=new TexturePreviewCanvas(m_stack);
    m_stack->addWidget(m_previewContainer);m_stack->addWidget(m_textureCanvas);
    connect(m_materialCanvas,&PbrPreviewGL::shaderErrorsChanged,this,[shaderErrorLabel](const QString& log){
        shaderErrorLabel->setText(tr("Shader error — the preview may be incomplete:\n")+log.left(600));
        shaderErrorLabel->setVisible(!log.isEmpty());
    });
    connect(m_materialCanvas,&PbrPreviewGL::meshFileDropped,this,[this](const QString& path){
        importMeshFile(path, true);
    });
    connect(m_materialCanvas,&PbrPreviewGL::materialDroppedOnSubmesh,this,[this](int submeshIndex, const QString& materialPath, bool useEdited){
        const auto& mesh = m_materialCanvas->mesh();
        if (mesh.submeshes.isEmpty()) return;
        const int idx = (submeshIndex >= 0 && submeshIndex < mesh.submeshes.size()) ? submeshIndex : 0;
        assignTemporarySubmeshMaterial(mesh.submeshes[idx].name, materialPath, useEdited);
    });
    connect(m_materialCanvas, &PbrPreviewGL::submeshClicked, this, [this, syncOutlinerSelection](int hitIdx, bool additive) {
        if (!m_sceneOutliner) return;
        QTreeWidgetItem* root = m_sceneOutliner->topLevelItem(0);
        if (!root) return;
        QSignalBlocker b(m_sceneOutliner);
        if (!additive) m_sceneOutliner->clearSelection();
        if (hitIdx >= 0) {
            for (int i = 0; i < root->childCount(); ++i) {
                QTreeWidgetItem* smItem = root->child(i);
                if (smItem->data(0, Qt::UserRole + 1).toInt() == hitIdx) {
                    if (additive && smItem->isSelected()) {
                        smItem->setSelected(false);
                    } else {
                        smItem->setSelected(true);
                        m_sceneOutliner->setCurrentItem(smItem, 0, QItemSelectionModel::NoUpdate);
                    }
                    break;
                }
            }
        } else if (!additive) {
            m_sceneOutliner->setCurrentItem(nullptr);
        }
        syncOutlinerSelection();
    });
    connect(m_materialCanvas,&PbrPreviewGL::cameraChanged,this,[this]{if(m_referenceCanvas->isVisible())m_referenceCanvas->copyCameraFrom(m_materialCanvas);});
    connect(m_referenceCanvas,&PbrPreviewGL::cameraChanged,this,[this]{if(m_referenceCanvas->isVisible())m_materialCanvas->copyCameraFrom(m_referenceCanvas);});
    m_buttonHost=new QWidget(canvasHost);m_buttons=new QHBoxLayout(m_buttonHost);m_buttons->setContentsMargins(0,0,0,0);m_buttons->setSpacing(6);
    canvasLayout->addWidget(m_stack,1);
    canvasLayout->addWidget(m_buttonHost);
    auto* settingsPanel=new QFrame(m_previewSplitter);
    settingsPanel->setObjectName(QStringLiteral("PreviewSettingsPanel"));
    m_settingsBottom=settingsPanel;
    auto* settingsLayout=new QVBoxLayout(m_settingsBottom);
    settingsLayout->setContentsMargins(6,6,6,6);settingsLayout->setSpacing(6);
    buildPreviewControls(settingsLayout);
    // After the Display page exists, not before: the overlay listens to
    // m_debug, m_debugLeft and m_flatView, and connecting to them while they
    // were still null silently dropped every settings-to-overlay link. The
    // overlay could drive the settings but never learned when they changed.
    buildViewportOverlay();
    m_previewSplitter->addWidget(canvasHost);
    m_previewSplitter->addWidget(m_settingsBottom);
    m_previewSplitter->setStretchFactor(0,1);
    m_previewSplitter->setStretchFactor(1,0);
    m_previewSplitter->setCollapsible(0,false);
    m_previewSplitter->setCollapsible(1,true);
    layout->addWidget(m_previewSplitter,1);
    {
        QSettings settings;
        const QByteArray state=settings.value(QStringLiteral("Preview/settingsSplitter")).toByteArray();
        if(!state.isEmpty())m_previewSplitter->restoreState(state);
        else m_previewSplitter->setSizes({420,460});
    }
    connect(m_previewSplitter,&QSplitter::splitterMoved,this,[this]{
        const QList<int> sz = m_previewSplitter->sizes();
        if (sz.size() >= 2 && sz[1] > 0) m_savedInspectorHeight = sz[1];
        QSettings().setValue(QStringLiteral("Preview/settingsSplitter"),m_previewSplitter->saveState());
        emit inspectorVisibilityChanged(isInspectorVisible());
    });
    if (m_converterMode) {
        const QString openKey=QStringLiteral("Preview/convSettingsOpen");
        m_controls->setCheckable(true);
        m_controls->setToolTip(tr("Show or hide the preview's scene, lighting and display settings."));
        const auto applyFold=[this](bool open){
            for(QObject* child:m_controls->children())
                if(auto* widget=qobject_cast<QWidget*>(child))widget->setVisible(open);
            m_controls->setMaximumHeight(open?QWIDGETSIZE_MAX:26);
            m_settingsBottom->setMaximumHeight(open?QWIDGETSIZE_MAX:30);
        };
        connect(m_controls,&QGroupBox::toggled,this,[this,applyFold,openKey](bool open){
            applyFold(open);
            QSettings().setValue(openKey,open);
            m_previewSplitter->setSizes(open?QList<int>{420,460}:QList<int>{10000,30});
        });
        const bool open=QSettings().value(openKey,false).toBool();
        m_controls->setChecked(open);
        applyFold(open);
        if(!open)m_previewSplitter->setSizes({10000,30});
    }
    // The settings tabs live in scroll areas; without the guard, scrolling the
    // panel silently changes any combo under the cursor and savePreviewSettings
    // persists the accident (this is how projection kept flipping to ortho).
    for(QComboBox* combo:m_controls->findChildren<QComboBox*>())WheelFocusGuard::install(combo);
    connect(m_materialCanvas,&PbrPreviewGL::lightAnglesChanged,this,[this](float yaw,float pitch){QSignalBlocker a(m_keyYaw),b(m_keyPitch);m_keyYaw->setValue(yaw);m_keyPitch->setValue(pitch);savePreviewSettings();});
    loadPreviewSettings();showFullMaterial();
}

void MaterialPreviewWidget::buildPreviewControls(QVBoxLayout* layout)
{
    // The vertical splitter divider is the one mechanism for sizing the
    // settings; drag it down to give the viewport the room.
    m_controls=new QGroupBox(m_converterMode ? tr("Preview Settings") : QString(), this);
    m_controls->setObjectName(m_converterMode?QStringLiteral("ConverterPreviewSettings")
                                             :QStringLiteral("PreviewSettings"));
    if (!m_converterMode) {
        m_controls->setFlat(true);
        m_controls->setStyleSheet(QStringLiteral("QGroupBox { border: none; margin: 0px; padding: 0px; }"));
    }
    auto* box=new QVBoxLayout(m_controls);box->setContentsMargins(m_converterMode ? 6 : 0, m_converterMode ? 8 : 0, m_converterMode ? 6 : 0, m_converterMode ? 6 : 0);box->setSpacing(0);
    auto* tabs=new QTabWidget(m_controls);tabs->setObjectName(QStringLiteral("PreviewSettingsTabs"));tabs->setMovable(true);m_previewTabs=tabs;
    auto* inspCloseBtn = new QToolButton(tabs);
    inspCloseBtn->setObjectName(QStringLiteral("PaneCloseButton"));
    inspCloseBtn->setAutoRaise(true);
    inspCloseBtn->setFixedSize(18, 18);
    inspCloseBtn->setToolTip(tr("Close Preview Inspector (F10)"));
    {
        QPixmap pm(20, 20);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(0xb0, 0xb5, 0xbd), 1.3, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(2.5, 2.5), QPointF(7.5, 7.5));
        p.drawLine(QPointF(7.5, 2.5), QPointF(2.5, 7.5));
        inspCloseBtn->setIcon(QIcon(pm));
        inspCloseBtn->setIconSize(QSize(10, 10));
    }
    connect(inspCloseBtn, &QToolButton::clicked, this, &MaterialPreviewWidget::closeInspectorRequested);
    auto* inspCorner = new QWidget(tabs);
    auto* inspCornerLay = new QHBoxLayout(inspCorner);
    inspCornerLay->setContentsMargins(0, 0, 0, 6);
    inspCornerLay->setSpacing(0);
    inspCornerLay->addWidget(inspCloseBtn, 0, Qt::AlignTop);
    tabs->setCornerWidget(inspCorner, Qt::TopRightCorner);
    // The tab pages outgrew the fixed panel height; scrolling beats letting
    // the form layout compress and clip its rows.
    const auto wrapSettingsTab=[tabs](QWidget* page){
        auto* host=new QWidget(tabs);
        auto* hostLay=new QVBoxLayout(host);
        hostLay->setContentsMargins(0, 6, 6, 6);
        hostLay->setSpacing(0);
        auto* scroll=new QScrollArea(host);
        scroll->setWidget(page);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        hostLay->addWidget(scroll);
        return host;
    };

    const auto addHeading=[](QFormLayout* form,const QString& text){auto* heading=new QLabel(text,form->parentWidget());heading->setObjectName(QStringLiteral("PreviewSubheading"));form->addRow(heading);};

    auto* scene=new QWidget(tabs);auto* sceneForm=new QFormLayout(scene);sceneForm->setContentsMargins(6,0,6,0);sceneForm->setVerticalSpacing(6);
    addHeading(sceneForm,tr("Preview Object"));
    auto* modelField=new QWidget(scene);auto* modelRow=new QHBoxLayout(modelField);modelRow->setContentsMargins(0,0,0,0);modelRow->setSpacing(6);
    m_shape=new QComboBox(modelField);m_shape->setObjectName(QStringLiteral("PreviewModel"));
    m_shape->addItem(tr("Plane"), int(PbrPreviewGL::Shape::Plane));
    m_shape->addItem(tr("Cube"), int(PbrPreviewGL::Shape::Cube));
    m_shape->addItem(tr("Sphere"), int(PbrPreviewGL::Shape::Sphere));
    m_shape->addItem(tr("Imported Mesh"), int(PbrPreviewGL::Shape::Custom));
    m_shape->setToolTip(tr("Choose the geometry used to preview the current material."));modelRow->addWidget(m_shape,1);
    m_loadMesh=new QPushButton(tr("Import…"),modelField);m_loadMesh->setToolTip(tr("Import a static NIF, FBX, OBJ, or glTF/GLB preview mesh (or drag-and-drop onto the viewport)."));modelRow->addWidget(m_loadMesh);sceneForm->addRow(tr("Model"),modelField);
    m_cubeBevelLabel=new QLabel(tr("Bevel"),scene);
    m_cubeBevel=new DragNumericEdit(scene);m_cubeBevel->setRange(0.0,1.0);m_cubeBevel->setSingleStep(0.02);m_cubeBevel->setDecimals(2);m_cubeBevel->setDragSensitivity(0.005);m_cubeBevel->setValue(0.0);
    m_cubeBevel->setToolTip(tr("Edge bevel radius for the Cube preview mesh (0 = no bevel, 1 = sphere)."));
    sceneForm->addRow(m_cubeBevelLabel,m_cubeBevel);
    m_planeOptionsLabel=new QLabel(tr("Plane setup"),scene);
    m_planeOptions=new QWidget(scene);auto* planeRow=new QHBoxLayout(m_planeOptions);planeRow->setContentsMargins(0,0,0,0);planeRow->setSpacing(6);
    m_planeOrientation=new QComboBox(m_planeOptions);m_planeOrientation->addItems({tr("Facing Camera (XY)"),tr("Ground Plane (XZ)"),tr("Side Plane (YZ)")});planeRow->addWidget(m_planeOrientation,1);
    m_twoSided=new QCheckBox(tr("Two-sided"),m_planeOptions);m_twoSided->setChecked(true);planeRow->addWidget(m_twoSided);sceneForm->addRow(m_planeOptionsLabel,m_planeOptions);
    m_planeSubdivisionsLabel=new QLabel(tr("Plane subdivisions"),scene);
    m_planeSubdivisions=new DragNumericEdit(scene);m_planeSubdivisions->setRange(1,64);m_planeSubdivisions->setSingleStep(1);m_planeSubdivisions->setDecimals(0);m_planeSubdivisions->setDragSensitivity(0.25);m_planeSubdivisions->setValue(16);
    m_planeSubdivisions->setToolTip(tr("Grid subdivisions on the Plane preview mesh (1 = single quad, 16-64 = smooth foliage wind bending & displacement)."));
    sceneForm->addRow(m_planeSubdivisionsLabel,m_planeSubdivisions);
    m_uvSetLabel=new QLabel(tr("Material layers"),scene);
    m_uvSet=new QComboBox(scene);m_uvSet->setObjectName(QStringLiteral("PreviewMaterialLayers"));m_uvSet->addItems({tr("Primary Material (UV0)"),tr("Secondary Material (UV1)"),tr("Tertiary Material (UV2)"),tr("Combined Material (All Layers)")});m_uvSet->setToolTip(tr("Choose which authored material layer and mesh UV set to preview."));sceneForm->addRow(m_uvSetLabel,m_uvSet);
    m_uvTiling=new DragNumericEdit(scene);m_uvTiling->setRange(0.25,8.0);m_uvTiling->setSingleStep(0.25);m_uvTiling->setDecimals(2);m_uvTiling->setDragSensitivity(0.05);m_uvTiling->setValue(1.0);m_uvTiling->setSuffix(QStringLiteral("x"));
    m_uvTiling->setToolTip(tr("Preview UV repeat multiplier on 3D geometry (Sphere, Cube, Plane, or Imported Mesh)."));
    sceneForm->addRow(tr("UV tiling"),m_uvTiling);
    m_landscapeLayerLabel=new QLabel(tr("Landscape layer"),scene);m_landscapeLayer=new QComboBox(scene);for(int i=0;i<16;++i)m_landscapeLayer->addItem(tr("Layer %1").arg(i),i);sceneForm->addRow(m_landscapeLayerLabel,m_landscapeLayer);
    m_submeshLabel=new QLabel(tr("Submeshes"),scene);
    m_submeshOptions=new QWidget(scene);auto* submeshRow=new QHBoxLayout(m_submeshOptions);submeshRow->setContentsMargins(0,0,0,0);submeshRow->setSpacing(6);
    m_submesh=new QComboBox(m_submeshOptions);submeshRow->addWidget(m_submesh,1);m_allSubmeshes=new QCheckBox(tr("All"),m_submeshOptions);m_allSubmeshes->setToolTip(tr("Apply the material to every submesh in the imported model."));m_allSubmeshes->setChecked(true);submeshRow->addWidget(m_allSubmeshes);
    m_submeshMaterials=new QPushButton(tr("Materials…"),m_submeshOptions);m_submeshMaterials->setToolTip(tr("Assign saved .pbrm materials to individual submeshes. Unassigned submeshes use the material being edited. Assignments are stored next to the mesh in a .pbrmset file."));submeshRow->addWidget(m_submeshMaterials);sceneForm->addRow(m_submeshLabel,m_submeshOptions);
    m_importStatus=new QLabel(scene);m_importStatus->setObjectName(QStringLiteral("Muted"));m_importStatus->setWordWrap(true);sceneForm->addRow(m_importStatus);

    addHeading(sceneForm,tr("Stage"));
    m_ground=new QCheckBox(tr("Show ground plane"),scene);m_ground->setChecked(true);
    m_groundColor=new ColorEdit(QColor(0x7f,0x7f,0x7f),false,scene);
    m_groundColor->setToolTip(tr("Albedo color of the studio ground plane."));
    m_groundScale=new DragNumericEdit(scene);m_groundScale->setRange(0.25,20.0);m_groundScale->setSingleStep(0.25);m_groundScale->setDecimals(2);m_groundScale->setDragSensitivity(0.05);m_groundScale->setValue(1.0);m_groundScale->setSuffix(QStringLiteral("x"));
    m_groundScale->setToolTip(tr("Size multiplier for the studio ground plane (default 1.00x)."));
    m_grid=new QCheckBox(tr("Ground grid with axis directions"),scene);m_grid->setChecked(true);m_grid->setToolTip(tr("NifSkope-style grid on the ground: X axis red, Z axis blue, direction labels at the ends."));
    sceneForm->addRow(QString(),m_ground);
    sceneForm->addRow(tr("Ground color"),m_groundColor);
    sceneForm->addRow(tr("Ground scale"),m_groundScale);
    sceneForm->addRow(QString(),m_grid);

    addHeading(sceneForm,tr("Camera"));
    m_projection=new QComboBox(scene);m_projection->addItems({tr("Perspective"),tr("Orthographic")});sceneForm->addRow(tr("Projection"),m_projection);
    m_fov=new DragNumericEdit(scene);m_fov->setRange(20.0,90.0);m_fov->setSingleStep(1.0);m_fov->setDecimals(0);m_fov->setDragSensitivity(0.5);m_fov->setValue(45.0);m_fov->setSuffix(tr("°"));
    m_fov->setToolTip(tr("Vertical camera field of view in Perspective mode."));
    sceneForm->addRow(tr("Field of view"),m_fov);
    m_view=new QComboBox(scene);m_view->addItems({tr("Free"),tr("Front"),tr("Back"),tr("Left"),tr("Right"),tr("Top"),tr("Bottom")});m_view->setToolTip(tr("Snap the camera to a standard axis view."));sceneForm->addRow(tr("Axis view"),m_view);
    auto* cameraActions=new QWidget(scene);auto* cameraRow=new QHBoxLayout(cameraActions);cameraRow->setContentsMargins(0,0,0,0);cameraRow->setSpacing(6);
    auto* frame=new QPushButton(tr("Frame Object"),cameraActions);frame->setToolTip(tr("Frame the preview object (F)."));auto* reset=new QPushButton(tr("Reset Camera"),cameraActions);reset->setToolTip(tr("Restore the default camera position (Home)."));cameraRow->addWidget(frame);cameraRow->addWidget(reset);cameraRow->addStretch();sceneForm->addRow(QString(),cameraActions);
    auto* turntableRow=new QWidget(scene);auto* turntableLayout=new QHBoxLayout(turntableRow);turntableLayout->setContentsMargins(0,0,0,0);turntableLayout->setSpacing(6);
    auto* turntable=new QCheckBox(tr("Turntable"),turntableRow);
    turntable->setToolTip(tr("Continuously orbit the camera around the object so speculars and reflections sweep past without dragging."));
    auto* turntableSpeed=new DragNumericEdit(turntableRow);
    turntableSpeed->setRange(-180,180);turntableSpeed->setDecimals(0);turntableSpeed->setSingleStep(5);turntableSpeed->setValue(20);turntableSpeed->setSuffix(tr(" °/s"));turntableSpeed->setEnabled(false);
    turntableSpeed->setToolTip(tr("Orbit speed; negative reverses direction."));
    turntableLayout->addWidget(turntable);turntableLayout->addWidget(turntableSpeed,1);
    sceneForm->addRow(QString(),turntableRow);
    const auto applyTurntable=[this,turntable,turntableSpeed]{
        turntableSpeed->setEnabled(turntable->isChecked());
        m_materialCanvas->setTurntable(turntable->isChecked(),float(turntableSpeed->value()));
    };
    connect(turntable,&QCheckBox::toggled,this,[applyTurntable](bool){applyTurntable();});
    connect(turntableSpeed,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[applyTurntable](double){applyTurntable();});

    addHeading(sceneForm,tr("Object Transform"));
    const auto makeObjectField=[scene](double minimum,double maximum,double step,const QString& tooltip,const QString& suffix=QString()){
        auto* field=new DragNumericEdit(scene);field->setRange(minimum,maximum);field->setSingleStep(step);field->setDecimals(2);field->setDragSensitivity(step);if(!suffix.isEmpty())field->setSuffix(suffix);field->setToolTip(tooltip);return field;
    };
    const auto makeTripleRow=[scene](DragNumericEdit* x,DragNumericEdit* y,DragNumericEdit* z){
        auto* row=new QWidget(scene);auto* layout=new QHBoxLayout(row);layout->setContentsMargins(0,0,0,0);layout->setSpacing(6);
        layout->addWidget(x,1);layout->addWidget(y,1);layout->addWidget(z,1);return row;
    };
    m_objectRotationX=makeObjectField(-360,360,1,tr("Rotation around the X axis."),QStringLiteral("°"));
    m_objectRotationY=makeObjectField(-360,360,1,tr("Rotation around the Y axis."),QStringLiteral("°"));
    m_objectRotationZ=makeObjectField(-360,360,1,tr("Rotation around the Z axis."),QStringLiteral("°"));
    m_objectPositionX=makeObjectField(-10,10,.01,tr("Object position along the X axis."));
    m_objectPositionY=makeObjectField(-10,10,.01,tr("Object position along the Y axis."));
    m_objectPositionZ=makeObjectField(-10,10,.01,tr("Object position along the Z axis."));
    sceneForm->addRow(tr("Rotation X / Y / Z"),makeTripleRow(m_objectRotationX,m_objectRotationY,m_objectRotationZ));
    sceneForm->addRow(tr("Position X / Y / Z"),makeTripleRow(m_objectPositionX,m_objectPositionY,m_objectPositionZ));
    auto* objectActions=new QWidget(scene);auto* objectRow=new QHBoxLayout(objectActions);objectRow->setContentsMargins(0,0,0,0);objectRow->setSpacing(6);
    auto* resetObject=new QPushButton(tr("Reset Transform"),objectActions);resetObject->setToolTip(tr("Return the preview object to the origin with no rotation."));objectRow->addWidget(resetObject);objectRow->addStretch();sceneForm->addRow(QString(),objectActions);
    const auto applyObjectTransform=[this]{
        m_materialCanvas->setObjectTransform(
            QVector3D(float(m_objectRotationX->value()),float(m_objectRotationY->value()),float(m_objectRotationZ->value())),
            QVector3D(float(m_objectPositionX->value()),float(m_objectPositionY->value()),float(m_objectPositionZ->value())));
        savePreviewSettings();
    };
    for(DragNumericEdit* field:{m_objectRotationX,m_objectRotationY,m_objectRotationZ,m_objectPositionX,m_objectPositionY,m_objectPositionZ})
        connect(field,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[applyObjectTransform](double){applyObjectTransform();});
    connect(resetObject,&QPushButton::clicked,this,[this,applyObjectTransform]{
        for(DragNumericEdit* field:{m_objectRotationX,m_objectRotationY,m_objectRotationZ,m_objectPositionX,m_objectPositionY,m_objectPositionZ}){QSignalBlocker blocker(field);field->setValue(0);}
        applyObjectTransform();
    });

    addHeading(sceneForm,tr("Animation"));
    auto* timePause=new QCheckBox(tr("Pause animation"),scene);
    timePause->setToolTip(tr("Freezes UV animation, flipbooks, advection, water, and vegetation motion for inspection."));
    auto* timeValue=new DragNumericEdit(scene);timeValue->setRange(0,100000);timeValue->setSingleStep(.01);timeValue->setDecimals(2);timeValue->setDragSensitivity(.02);timeValue->setSuffix(tr(" s"));timeValue->setEnabled(false);
    timeValue->setToolTip(tr("Scrub the animation clock while paused."));
    auto* timeSpeed=new DragNumericEdit(scene);timeSpeed->setRange(.05,8);timeSpeed->setSingleStep(.01);timeSpeed->setDecimals(2);timeSpeed->setDragSensitivity(.01);timeSpeed->setValue(1);timeSpeed->setSuffix(QStringLiteral("x"));
    timeSpeed->setToolTip(tr("Playback speed multiplier."));
    sceneForm->addRow(QString(),timePause);
    sceneForm->addRow(tr("Time"),timeValue);
    sceneForm->addRow(tr("Speed"),timeSpeed);
    connect(timePause,&QCheckBox::toggled,this,[this,timeValue,timeSpeed](bool paused){
        timeValue->setEnabled(paused);
        if(paused){QSignalBlocker blocker(timeValue);timeValue->setValue(m_materialCanvas->timeValue());}
        m_materialCanvas->setTimePlayback(paused,float(timeSpeed->value()));
    });
    connect(timeValue,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double seconds){m_materialCanvas->setTimeValue(seconds);});
    connect(timeSpeed,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this,timePause](double scale){m_materialCanvas->setTimePlayback(timePause->isChecked(),float(scale));});

    addHeading(sceneForm,tr("Foliage Wind Simulation"));
    m_windSimEnabled=new QCheckBox(tr("Simulate wind"),scene);
    m_windSimEnabled->setToolTip(tr("Deform the preview mesh in real time using the Foliage Sway, Branch Bend, Flutter, and Phase weight maps (or height gradient fallback)."));
    m_windSimStrength=new DragNumericEdit(scene);m_windSimStrength->setRange(0.0,5.0);m_windSimStrength->setSingleStep(0.05);m_windSimStrength->setDecimals(2);m_windSimStrength->setDragSensitivity(0.02);m_windSimStrength->setValue(1.0);m_windSimStrength->setSuffix(QStringLiteral("x"));m_windSimStrength->setEnabled(false);
    m_windSimStrength->setToolTip(tr("Preview wind strength multiplier."));
    m_windSimDirection=new DragNumericEdit(scene);m_windSimDirection->setRange(-180.0,180.0);m_windSimDirection->setSingleStep(5.0);m_windSimDirection->setDecimals(0);m_windSimDirection->setDragSensitivity(0.5);m_windSimDirection->setValue(0.0);m_windSimDirection->setSuffix(tr("°"));m_windSimDirection->setEnabled(false);
    m_windSimDirection->setToolTip(tr("Preview wind heading offset in degrees."));
    sceneForm->addRow(QString(),m_windSimEnabled);
    sceneForm->addRow(tr("Wind strength"),m_windSimStrength);
    sceneForm->addRow(tr("Wind direction"),m_windSimDirection);
    const auto applyWindSim=[this]{
        const bool on = m_windSimEnabled->isChecked();
        m_windSimStrength->setEnabled(on);
        m_windSimDirection->setEnabled(on);
        m_materialCanvas->setFoliageWindSimulation(on, float(m_windSimStrength->value()), float(m_windSimDirection->value()));
        savePreviewSettings();
    };
    connect(m_windSimEnabled,&QCheckBox::toggled,this,[applyWindSim](bool){applyWindSim();});
    connect(m_windSimStrength,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[applyWindSim](double){applyWindSim();});
    connect(m_windSimDirection,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[applyWindSim](double){applyWindSim();});
    {
        // The model, its submeshes, the material layer and the landscape layer say WHAT is
        // previewed rather than how; a reset leaves them alone.
        TabResets r;r.label=tr("Scene");
        r.add(m_planeOrientation,[this]{m_planeOrientation->setCurrentIndex(0);});
        r.add(m_twoSided,[this]{m_twoSided->setChecked(true);});
        r.add(m_planeSubdivisions,[this]{m_planeSubdivisions->setValue(16);});
        r.add(m_windSimStrength,[this]{m_windSimStrength->setValue(1.0);});
        r.add(m_windSimDirection,[this]{m_windSimDirection->setValue(0.0);});
        r.add(m_windSimEnabled,[this]{m_windSimEnabled->setChecked(false);});
        r.add(m_uvTiling,[this]{m_uvTiling->setValue(1.0);});
        r.add(m_ground,[this]{m_ground->setChecked(true);});
        r.add(m_groundColor,[this]{m_groundColor->setColor(QColor(0x7f,0x7f,0x7f));});
        r.add(m_groundScale,[this]{m_groundScale->setValue(1.0);});
        r.add(m_cubeBevel,[this]{m_cubeBevel->setValue(0.0);});
        r.add(m_grid,[this]{m_grid->setChecked(true);});
        r.add(m_projection,[this]{m_projection->setCurrentIndex(0);});
        r.add(m_fov,[this]{m_fov->setValue(45.0);});
        r.add(turntableSpeed,[turntableSpeed]{turntableSpeed->setValue(20);});
        r.add(turntable,[turntable]{turntable->setChecked(false);});
        for(DragNumericEdit* field:{m_objectRotationX,m_objectRotationY,m_objectRotationZ,m_objectPositionX,m_objectPositionY,m_objectPositionZ})
            r.add(field,[field]{field->setValue(0.0);});
        r.add(timeSpeed,[timeSpeed]{timeSpeed->setValue(1.0);});
        r.add(timePause,[timePause]{timePause->setChecked(false);});
        r.after=[this]{m_materialCanvas->resetView();};
        r.install(scene,sceneForm,tr("Put the plane setup, UV tiling, stage, camera, object transform and animation back to their defaults, and reset the camera. The model and material layer stay as they are."));
    }
    if (m_outlinerPanel) {
        m_outlinerPanel->setParent(tabs);
        tabs->addTab(m_outlinerPanel, tr("Outliner"));
    }
    tabs->addTab(wrapSettingsTab(scene),tr("Scene"));

    auto* lighting=new QWidget(tabs);auto* lightingForm=new QFormLayout(lighting);lightingForm->setContentsMargins(6,0,6,0);lightingForm->setVerticalSpacing(6);
    addHeading(lightingForm,tr("Environment"));
    m_cubemap=new QComboBox(lighting);
    m_cubemap->setObjectName(QStringLiteral("PreviewEnvironment"));m_cubemap->setToolTip(tr("Choose an HDRI panorama (.exr / .hdr) or DDS cubemap for reflections and ambient light."));
    auto* envMapField=new QWidget(lighting);auto* envMapRow=new QHBoxLayout(envMapField);envMapRow->setContentsMargins(0,0,0,0);envMapRow->setSpacing(6);
    envMapRow->addWidget(m_cubemap,1);
    auto* envBrowse=new QPushButton(tr("Browse…"),envMapField);
    envBrowse->setToolTip(tr("Load an .exr, .hdr, or .dds environment map into the preview."));
    envMapRow->addWidget(envBrowse);
    connect(envBrowse,&QPushButton::clicked,this,[this]{
        const QString fileName=QFileDialog::getOpenFileName(this,tr("Choose Environment Map"),QString(),tr("Environment maps (*.exr *.hdr *.dds)"));
        if(fileName.isEmpty())return;
        const QString clean=QDir::cleanPath(fileName);
        int idx=m_cubemap->findData(clean);
        if(idx<0){
            QSettings s(PreviewEnvironmentSettings::filePath(),QSettings::IniFormat);
            QStringList names=s.value(QStringLiteral("PreviewCubemaps/names")).toStringList();
            QStringList paths=s.value(QStringLiteral("PreviewCubemaps/paths")).toStringList();
            names.append(QFileInfo(clean).completeBaseName());
            paths.append(clean);
            s.setValue(QStringLiteral("PreviewCubemaps/names"),names);
            s.setValue(QStringLiteral("PreviewCubemaps/paths"),paths);
            s.setValue(QStringLiteral("PreviewCubemaps/activePath"),clean);
            s.sync();
            reloadPreviewCubemaps();
        } else {
            m_cubemap->setCurrentIndex(idx);
        }
    });
    m_deriveExrLighting=new QCheckBox(tr("Lighting derived from the EXR"),lighting);m_deriveExrLighting->setObjectName(QStringLiteral("DeriveExrLighting"));m_deriveExrLighting->setEnabled(false);m_deriveExrLighting->setToolTip(tr("With an EXR environment loaded, the key light and shadow direction derive from its dominant radiance so the sun is never counted twice."));
    m_environmentIntensity=spin(0,8,.1,QString(),lighting);m_environmentYaw=spin(-360,360,1,tr("°"),lighting);
    lightingForm->addRow(tr("Map"),envMapField);
    lightingForm->addRow(QString(),m_deriveExrLighting);
    lightingForm->addRow(tr("Intensity"),m_environmentIntensity);
    lightingForm->addRow(tr("Rotation"),m_environmentYaw);

    addHeading(lightingForm,tr("Key Light"));
    m_lightingPreset=new QComboBox(lighting);m_lightingPreset->addItems({tr("Three-Point Studio"),tr("Studio"),tr("Direct Sun"),tr("Outdoor Shadow"),tr("Interior"),tr("Neutral Validation"),tr("Rim Backlight"),tr("Overhead Softbox"),tr("Custom")});m_lightingPreset->setToolTip(tr("Apply a complete preview-lighting preset (including Three-Point Studio: Key + Fill + Rim)."));
    m_keyIntensity=spin(0,20,.25,QString(),lighting);m_keyYaw=spin(-360,360,1,tr("°"),lighting);m_keyPitch=spin(-89,89,1,tr("°"),lighting);
    m_temperature=new QComboBox(lighting);m_temperature->setPlaceholderText(tr("From EXR"));m_temperature->addItem(tr("Warm 3200 K"),3200);m_temperature->addItem(tr("Neutral 5500 K"),5500);m_temperature->addItem(tr("Daylight 6500 K"),6500);m_temperature->addItem(tr("Cool 9000 K"),9000);m_temperature->setCurrentIndex(1);
    m_keyColor=new ColorEdit(temperatureColor(5500),false,lighting);
    m_shadows=new QCheckBox(tr("Cast"),lighting);m_shadows->setObjectName(QStringLiteral("PreviewShadows"));m_shadows->setChecked(true);
    m_shadowIntensity=spin(0,1,.05,QString(),lighting);m_shadowIntensity->setObjectName(QStringLiteral("PreviewShadowIntensity"));m_shadowIntensity->setValue(.75);
    lightingForm->addRow(tr("Preset"),m_lightingPreset);
    lightingForm->addRow(tr("Intensity"),m_keyIntensity);
    lightingForm->addRow(tr("Color temperature"),m_temperature);
    lightingForm->addRow(tr("Color"),m_keyColor);
    auto* directionField=new QWidget(lighting);auto* directionRow=new QHBoxLayout(directionField);directionRow->setContentsMargins(0,0,0,0);directionRow->setSpacing(6);directionRow->addWidget(new QLabel(tr("Azimuth"),directionField));directionRow->addWidget(m_keyYaw,1);directionRow->addWidget(new QLabel(tr("Elevation"),directionField));directionRow->addWidget(m_keyPitch,1);lightingForm->addRow(tr("Direction"),directionField);
    auto* shadowField=new QWidget(lighting);auto* shadowRow=new QHBoxLayout(shadowField);shadowRow->setContentsMargins(0,0,0,0);shadowRow->setSpacing(6);shadowRow->addWidget(m_shadows);shadowRow->addWidget(new QLabel(tr("Strength"),shadowField));shadowRow->addWidget(m_shadowIntensity,1);lightingForm->addRow(tr("Shadows"),shadowField);

    addHeading(lightingForm,tr("Fill Light"));
    m_fillEnabled=new QCheckBox(tr("Enable fill light"),lighting);
    m_fillIntensity=spin(0,20,.25,QString(),lighting);m_fillIntensity->setValue(1.5);
    m_fillColor=new ColorEdit(QColor(QStringLiteral("#DCE8FF")),false,lighting);
    m_fillYaw=spin(-360,360,1,tr("°"),lighting);m_fillYaw->setValue(55.0);
    m_fillPitch=spin(-89,89,1,tr("°"),lighting);m_fillPitch->setValue(20.0);
    lightingForm->addRow(QString(),m_fillEnabled);
    lightingForm->addRow(tr("Intensity"),m_fillIntensity);
    lightingForm->addRow(tr("Color"),m_fillColor);
    auto* fillDirField=new QWidget(lighting);auto* fillDirRow=new QHBoxLayout(fillDirField);fillDirRow->setContentsMargins(0,0,0,0);fillDirRow->setSpacing(6);fillDirRow->addWidget(new QLabel(tr("Azimuth"),fillDirField));fillDirRow->addWidget(m_fillYaw,1);fillDirRow->addWidget(new QLabel(tr("Elevation"),fillDirField));fillDirRow->addWidget(m_fillPitch,1);lightingForm->addRow(tr("Direction"),fillDirField);

    addHeading(lightingForm,tr("Rim Light"));
    m_rimEnabled=new QCheckBox(tr("Enable rim / back light"),lighting);
    m_rimIntensity=spin(0,20,.25,QString(),lighting);m_rimIntensity->setValue(2.5);
    m_rimColor=new ColorEdit(QColor(QStringLiteral("#FFF0DC")),false,lighting);
    m_rimYaw=spin(-360,360,1,tr("°"),lighting);m_rimYaw->setValue(155.0);
    m_rimPitch=spin(-89,89,1,tr("°"),lighting);m_rimPitch->setValue(35.0);
    lightingForm->addRow(QString(),m_rimEnabled);
    lightingForm->addRow(tr("Intensity"),m_rimIntensity);
    lightingForm->addRow(tr("Color"),m_rimColor);
    auto* rimDirField=new QWidget(lighting);auto* rimDirRow=new QHBoxLayout(rimDirField);rimDirRow->setContentsMargins(0,0,0,0);rimDirRow->setSpacing(6);rimDirRow->addWidget(new QLabel(tr("Azimuth"),rimDirField));rimDirRow->addWidget(m_rimYaw,1);rimDirRow->addWidget(new QLabel(tr("Elevation"),rimDirField));rimDirRow->addWidget(m_rimPitch,1);lightingForm->addRow(tr("Direction"),rimDirField);

    {
        // Fresh-install lighting: the default environment, lit by its own EXR when it has
        // one, with the stock key rig (4, -35/45, 5500 K) underneath for when it does not.
        TabResets r;r.label=tr("Lighting");
        // Derived mode parks the key controls (disabled, intensity 0). Leave it first so the
        // stock rig lands on live controls; the derive checkbox, reset last, then captures
        // that rig as the manual light and hands the scene back to the EXR.
        r.before=[this]{
            m_applyingLightingPreset=true;
            if(m_deriveExrLighting->isChecked()){m_deriveExrLightingPreferred=false;refreshDerivedEnvironmentLight(false);}
        };
        r.add(m_environmentIntensity,[this]{m_environmentIntensity->setValue(2.0);});
        r.add(m_environmentYaw,[this]{m_environmentYaw->setValue(0.0);});
        r.add(m_keyIntensity,[this]{m_keyIntensity->setValue(4.0);});
        r.add(m_keyYaw,[this]{m_keyYaw->setValue(-35.0);});
        r.add(m_keyPitch,[this]{m_keyPitch->setValue(45.0);});
        r.add(m_temperature,[this]{const int i=m_temperature->findData(5500);if(i>=0)m_temperature->setCurrentIndex(i);m_keyColor->setColor(temperatureColor(5500));});
        r.add(m_keyColor,[this]{m_keyColor->setColor(temperatureColor(m_temperature->currentIndex()>=0?m_temperature->currentData().toInt():5500));});
        r.add(m_shadowIntensity,[this]{m_shadowIntensity->setValue(0.75);});
        r.add(m_shadows,[this]{m_shadows->setChecked(true);});
        r.add(m_fillIntensity,[this]{m_fillIntensity->setValue(1.5);});
        r.add(m_fillColor,[this]{m_fillColor->setColor(QColor(QStringLiteral("#DCE8FF")));});
        r.add(m_fillYaw,[this]{m_fillYaw->setValue(55.0);});
        r.add(m_fillPitch,[this]{m_fillPitch->setValue(20.0);});
        r.add(m_fillEnabled,[this]{m_fillEnabled->setChecked(false);});
        r.add(m_rimIntensity,[this]{m_rimIntensity->setValue(2.5);});
        r.add(m_rimColor,[this]{m_rimColor->setColor(QColor(QStringLiteral("#FFF0DC")));});
        r.add(m_rimYaw,[this]{m_rimYaw->setValue(155.0);});
        r.add(m_rimPitch,[this]{m_rimPitch->setValue(35.0);});
        r.add(m_rimEnabled,[this]{m_rimEnabled->setChecked(false);});
        r.add(m_cubemap,[this]{m_cubemap->setCurrentIndex(0);});
        r.add(m_deriveExrLighting,[this]{m_deriveExrLighting->setChecked(true);});
        r.after=[this]{
            // The checkbox handler does nothing while it is disabled (no EXR to derive
            // from); the preference still goes back to "derive" for the next EXR.
            m_deriveExrLightingPreferred=true;
            refreshDerivedEnvironmentLight(true);
            m_applyingLightingPreset=false;
            m_lightingPreset->setCurrentIndex(m_lightingPreset->count()-1);
            savePreviewSettings();
        };
        r.install(lighting,lightingForm,tr("Put the environment, key, fill and rim lights and shadows back to their defaults: the default environment map, lit by its own EXR."));
    }
    tabs->addTab(wrapSettingsTab(lighting),tr("Lighting"));

    auto* display=new QWidget(tabs);auto* displayForm=new QFormLayout(display);displayForm->setContentsMargins(6,0,6,0);displayForm->setVerticalSpacing(6);
    m_exposure=spin(-8,8,.25,tr(" EV"),display);
    m_tonemap=new QComboBox(display);m_tonemap->addItems({tr("ACES"),tr("AgX"),tr("Reinhard"),tr("Linear (None)"),tr("GT7 (Physical)")});m_tonemap->setCurrentIndex(4);
    m_tonemap->setToolTip(tr("HDR-to-display transform. ACES is filmic and punchy, AgX keeps saturated emissives from skewing hue, Reinhard is the soft legacy curve, Linear clamps raw output for honest comparisons. "
                             "GT7 (Physical) is Polyphony Digital's Gran Turismo 7 operator: scene 1.0 = 100 nits mapped to a 250-nit SDR paper white, with hue-preserving highlight desaturation in ICtCp. "
                             "Midtones read about 1.4 EV darker than Reinhard at the same exposure by design (mid-grey 0.18 lands at 5.8% display-linear); raise Exposure rather than expecting a match."));
    m_background=new QComboBox(display);m_background->addItems({tr("Environment"),tr("Neutral Gray"),tr("Black"),tr("White"),tr("Checkerboard")});
    // Kept as hidden backing controls synchronized with the viewport top-right overlay bar.
    m_debug=new QComboBox(display);m_debug->setObjectName(QStringLiteral("PreviewRenderMode"));m_debug->hide();
    m_debugLeft=new QComboBox(display);m_debugLeft->setObjectName(QStringLiteral("PreviewRenderModeLeft"));
    m_debugLeft->setToolTip(tr("What the LEFT half of the split view renders. Shaded compares against the lit material; Base Color gives the flat unlit texture; any channel makes an A | B comparison."));
    const auto addRenderMode=[this](const QString& name,PbrPreviewGL::DebugView mode){m_debug->addItem(name,int(mode));m_debugLeft->addItem(name,int(mode));};
    addRenderMode(tr("Shaded"),PbrPreviewGL::DebugView::Shaded);addRenderMode(tr("Base Color / Diffuse"),PbrPreviewGL::DebugView::BaseColor);addRenderMode(tr("Opacity"),PbrPreviewGL::DebugView::Opacity);
    addRenderMode(tr("Normal Map (Tangent Space)"),PbrPreviewGL::DebugView::TangentNormal);addRenderMode(tr("Normal (World Space)"),PbrPreviewGL::DebugView::Normals);addRenderMode(tr("Height"),PbrPreviewGL::DebugView::Height);
    addRenderMode(tr("Roughness"),PbrPreviewGL::DebugView::Roughness);addRenderMode(tr("Metallic"),PbrPreviewGL::DebugView::Metallic);addRenderMode(tr("Roughness + Metallic (R/G)"),PbrPreviewGL::DebugView::RoughnessMetallic);
    addRenderMode(tr("Ambient Occlusion"),PbrPreviewGL::DebugView::AmbientOcclusion);addRenderMode(tr("Specular F0"),PbrPreviewGL::DebugView::F0);addRenderMode(tr("RMAOS (Packed RGB)"),PbrPreviewGL::DebugView::Rmaos);
    addRenderMode(tr("Emissive Color"),PbrPreviewGL::DebugView::EmissiveColor);addRenderMode(tr("Emissive Mask"),PbrPreviewGL::DebugView::EmissiveMask);addRenderMode(tr("Emissive (Final)"),PbrPreviewGL::DebugView::Emissive);addRenderMode(tr("Layer Coverage"),PbrPreviewGL::DebugView::LayerCoverage);
    addRenderMode(tr("Curvature (Normal.A)"),PbrPreviewGL::DebugView::Curvature);
    addRenderMode(tr("PBR Validation"),PbrPreviewGL::DebugView::Validation);
    if(m_converterMode){
        // The source material shaded its own way — put this on one half of the
        // split and Shaded on the other to judge a conversion directly.
        addRenderMode(tr("Native FO4 (Specular/Gloss)"),PbrPreviewGL::DebugView::NativeFo4);
        addRenderMode(tr("Native FO76 (Reflectance)"),PbrPreviewGL::DebugView::NativeFo76);
        // Compare the converted channels against the ORIGINAL game maps.
        addRenderMode(tr("Source Diffuse (FO4/76)"),PbrPreviewGL::DebugView::SourceDiffuse);
        addRenderMode(tr("Source Spec / Reflectance"),PbrPreviewGL::DebugView::SourceSpec);
        addRenderMode(tr("Source Normal"),PbrPreviewGL::DebugView::SourceNormal);
        addRenderMode(tr("Source Lighting / Greyscale"),PbrPreviewGL::DebugView::SourceExtra);
    }
    addRenderMode(tr("UV Checker"),PbrPreviewGL::DebugView::UvChecker);addRenderMode(tr("Wireframe"),PbrPreviewGL::DebugView::Wireframe);addRenderMode(tr("Tangent Basis"),PbrPreviewGL::DebugView::TangentBasis);
    m_debugSplit=new DragNumericEdit(display);
    m_debugSplit->setRange(0.0,98.0);
    m_debugSplit->setDecimals(0);
    m_debugSplit->setSingleStep(5.0);
    m_debugSplit->setSuffix(QStringLiteral(" %"));
    m_debugSplit->setToolTip(tr("Split the viewport: fully shaded material left of the divider, the inspected map to the right. 0 lets the map fill the view."));
    auto* bloomRow=new QWidget(display);auto* bloomLayout=new QHBoxLayout(bloomRow);bloomLayout->setContentsMargins(0,0,0,0);bloomLayout->setSpacing(6);
    m_bloom=new QCheckBox(tr("Bloom"),bloomRow);m_bloom->setChecked(true);
    m_bloom->setToolTip(tr("Post-process glow on bright highlights and emissives. Editor preference only; never stored in the material."));
    m_bloomStrength=new DragNumericEdit(bloomRow);
    m_bloomStrength->setRange(0.05,2.0);m_bloomStrength->setDecimals(2);m_bloomStrength->setSingleStep(0.05);m_bloomStrength->setValue(0.4);
    m_bloomStrength->setToolTip(tr("How strongly the blurred highlights are added back."));
    bloomLayout->addWidget(m_bloom);bloomLayout->addWidget(m_bloomStrength,1);
    auto* glareRow=new QWidget(display);auto* glareLayout=new QHBoxLayout(glareRow);glareLayout->setContentsMargins(0,0,0,0);glareLayout->setSpacing(6);
    m_glare=new QCheckBox(tr("Physical glare"),glareRow);m_glare->setChecked(false);
    m_glare->setToolTip(tr("Replaces the bloom with the diffraction glare of a real lens aperture: the Airy pattern of a circular "
                           "f-stop over 6 um sensor pixels, red spreading wider than blue, energy-conserving (the glow is light "
                           "taken from the highlight, not added). Computed on the HDR image before the tonemap curve. "
                           "Derived from Fraunhofer diffraction; not Gran Turismo's weights. Shaded view only. Additive and Multiply materials keep the classic bloom; the path tracer has none."));
    m_glareFNumber=new DragNumericEdit(glareRow);
    m_glareFNumber->setRange(1.4,22.0);m_glareFNumber->setDecimals(1);m_glareFNumber->setSingleStep(0.5);m_glareFNumber->setValue(8.0);m_glareFNumber->setPrefix(QStringLiteral("f/"));
    m_glareFNumber->setToolTip(tr("Aperture f-number. Smaller openings (higher f/) diffract more: about 2% of the light at f/1.4, 9% at f/8, 28% at f/22."));
    glareLayout->addWidget(m_glare);glareLayout->addWidget(m_glareFNumber,1);
    auto* ssaoRow=new QWidget(display);auto* ssaoLayout=new QHBoxLayout(ssaoRow);ssaoLayout->setContentsMargins(0,0,0,0);ssaoLayout->setSpacing(6);
    m_ssao=new QCheckBox(tr("SSAO"),ssaoRow);m_ssao->setChecked(true);
    m_ssao->setToolTip(tr("Screen-space ambient occlusion: contact darkening where surfaces meet, derived from scene depth. Editor preference only; never stored in the material."));
    m_ssaoStrength=new DragNumericEdit(ssaoRow);
    m_ssaoStrength->setRange(0.05,1.0);m_ssaoStrength->setDecimals(2);m_ssaoStrength->setSingleStep(0.05);m_ssaoStrength->setValue(0.5);
    m_ssaoStrength->setToolTip(tr("How strongly the occlusion darkens the scene."));
    ssaoLayout->addWidget(m_ssao);ssaoLayout->addWidget(m_ssaoStrength,1);
    m_antiAliasing=new QComboBox(display);m_antiAliasing->addItem(tr("Off"),1);m_antiAliasing->addItem(tr("MSAA 2x"),2);m_antiAliasing->addItem(tr("MSAA 4x"),4);m_antiAliasing->addItem(tr("MSAA 8x"),8);m_antiAliasing->setCurrentIndex(2);m_antiAliasing->setToolTip(tr("Multisampled viewport rendering. Editor preference only; never stored in the material."));
    auto* traceRow=new QWidget(display);auto* traceLayout=new QHBoxLayout(traceRow);traceLayout->setContentsMargins(0,0,0,0);traceLayout->setSpacing(6);
    // Hidden backing checkboxes synchronized with the viewport top-right 3D/2D + Tile buttons.
    m_flatView=new QCheckBox(display);m_flatView->hide();
    m_flatTiling=new QCheckBox(display);m_flatTiling->setEnabled(false);m_flatTiling->hide();
    connect(m_flatView,&QCheckBox::toggled,this,[this](bool on){
        m_materialCanvas->setFlatView(on);
        m_shape->setEnabled(!on);
        m_flatTiling->setEnabled(on);
        savePreviewSettings();
    });
    connect(m_flatTiling,&QCheckBox::toggled,this,[this](bool on){
        m_materialCanvas->setFlatTiling(on?3:1);
        savePreviewSettings();
    });
    m_pathTrace=new QCheckBox(tr("Path Traced"),traceRow);
    m_pathTrace->setToolTip(tr("Hardware Vulkan progressive path tracing: true soft shadows, multi-bounce GI, emissive illumination, and reflections, converging while the camera is still."));
    traceLayout->addWidget(m_pathTrace);traceLayout->addStretch();
    m_traceDenoiser = new QComboBox(display);
    m_traceDenoiser->addItem(tr("Auto (Hardware)"), 0);
    m_traceDenoiser->addItem(tr("OptiX RTX AI (NVIDIA)"), 1);
    m_traceDenoiser->addItem(tr("Vulkan A-Trous (All GPUs)"), 2);
    m_traceDenoiser->addItem(tr("Off"), 3);
    m_traceDenoiser->setEnabled(false);
    m_traceDenoiser->setToolTip(tr("Auto selects NVIDIA OptiX Tensor Core AI denoising on RTX GPUs and falls back to the G-buffer guided Vulkan A-Trous wavelet denoiser on all other GPUs."));
    m_traceBouncesEdit = new DragNumericEdit(display);
    m_traceBouncesEdit->setRange(1, 8); m_traceBouncesEdit->setDecimals(0); m_traceBouncesEdit->setSingleStep(1); m_traceBouncesEdit->setValue(4);
    m_traceBouncesEdit->setEnabled(false);
    m_traceBouncesEdit->setToolTip(tr("Maximum indirect light bounces per ray (1-8)."));
    m_traceMaxSamplesEdit = new DragNumericEdit(display);
    m_traceMaxSamplesEdit->setRange(16, 2048); m_traceMaxSamplesEdit->setDecimals(0); m_traceMaxSamplesEdit->setSingleStep(16); m_traceMaxSamplesEdit->setValue(512);
    m_traceMaxSamplesEdit->setEnabled(false);
    m_traceMaxSamplesEdit->setToolTip(tr("Target samples per pixel before progressive accumulation stops."));
    m_traceFireflyEdit = new DragNumericEdit(display);
    m_traceFireflyEdit->setRange(1.0, 100.0); m_traceFireflyEdit->setDecimals(1); m_traceFireflyEdit->setSingleStep(1.0); m_traceFireflyEdit->setValue(20.0);
    m_traceFireflyEdit->setEnabled(false);
    m_traceFireflyEdit->setToolTip(tr("Clamps per-sample radiance spikes to reduce bright firefly noise."));
    m_compare=new QCheckBox(display);m_compare->hide();

    addHeading(displayForm,tr("Viewport"));
    displayForm->addRow(tr("Background"),m_background);
    m_backgroundBlur=new DragNumericEdit(display);m_backgroundBlur->setRange(0.0,1.0);m_backgroundBlur->setSingleStep(0.05);m_backgroundBlur->setDecimals(2);m_backgroundBlur->setDragSensitivity(0.02);m_backgroundBlur->setValue(0.0);
    m_backgroundBlur->setToolTip(tr("Blur the HDRI skybox behind the model while keeping sharp surface reflections."));
    displayForm->addRow(tr("Background blur"),m_backgroundBlur);
    displayForm->addRow(tr("Anti-aliasing"),m_antiAliasing);
    m_wireframeOverlay=new QCheckBox(tr("Wireframe overlay"),display);
    m_wireframeOverlay->setToolTip(tr("Draw the mesh wireframe over the shaded preview."));
    displayForm->addRow(QString(),m_wireframeOverlay);
    auto* screenshotButton=new QPushButton(tr("Save Screenshot…"),display);
    screenshotButton->setToolTip(tr("Save the current viewport render to a PNG, without the gizmo and overlays."));
    displayForm->addRow(QString(),screenshotButton);

    addHeading(displayForm,tr("Post-Processing"));
    displayForm->addRow(tr("Exposure"),m_exposure);
    displayForm->addRow(tr("Tonemap"),m_tonemap);
    displayForm->addRow(QString(),bloomRow);
    displayForm->addRow(QString(),glareRow);
    displayForm->addRow(QString(),ssaoRow);

    addHeading(displayForm,tr("Split & Reference"));
    displayForm->addRow(tr("Split divider"),m_debugSplit);
    displayForm->addRow(tr("Split left mode"),m_debugLeft);
    auto* referenceRow=new QWidget(display);auto* referenceLayout=new QHBoxLayout(referenceRow);referenceLayout->setContentsMargins(0,0,0,0);referenceLayout->setSpacing(6);
    auto* referenceLoad=new QPushButton(tr("Load…"),referenceRow);referenceLoad->setToolTip(tr("Show a second read-only material beside this one with a synchronized camera. Lighting and environment are snapshotted when the reference loads."));
    auto* referenceClear=new QPushButton(tr("Clear"),referenceRow);referenceClear->setEnabled(false);
    m_referenceLabel=new QLabel(tr("None"),referenceRow);m_referenceLabel->setObjectName(QStringLiteral("Muted"));
    referenceLayout->addWidget(referenceLoad);referenceLayout->addWidget(referenceClear);referenceLayout->addWidget(m_referenceLabel,1);
    displayForm->addRow(tr("Reference"),referenceRow);

    addHeading(displayForm,tr("Path Tracing"));
    displayForm->addRow(QString(),traceRow);
    displayForm->addRow(tr("Denoiser"),m_traceDenoiser);
    displayForm->addRow(tr("Max bounces"),m_traceBouncesEdit);
    displayForm->addRow(tr("Max samples"),m_traceMaxSamplesEdit);
    displayForm->addRow(tr("Firefly clamp"),m_traceFireflyEdit);
    {
        // Same defaults loadPreviewSettings() uses for a fresh install. Each control's own
        // handler applies the value to the canvases and saves it, so no signals are blocked.
        TabResets r;r.label=tr("Display");
        r.add(m_background,[this]{m_background->setCurrentIndex(0);});
        r.add(m_backgroundBlur,[this]{m_backgroundBlur->setValue(0.0);});
        r.add(m_antiAliasing,[this]{m_antiAliasing->setCurrentIndex(m_antiAliasing->findData(4));});
        r.add(m_wireframeOverlay,[this]{m_wireframeOverlay->setChecked(false);});
        r.add(m_exposure,[this]{m_exposure->setValue(0.0);});
        r.add(m_tonemap,[this]{m_tonemap->setCurrentIndex(4);});
        r.add(m_bloomStrength,[this]{m_bloomStrength->setValue(0.4);});
        r.add(m_glareFNumber,[this]{m_glareFNumber->setValue(8.0);});
        r.add(m_glare,[this]{m_glare->setChecked(false);});
        r.add(m_bloom,[this]{m_bloom->setChecked(true);});
        r.add(m_ssaoStrength,[this]{m_ssaoStrength->setValue(0.5);});
        r.add(m_ssao,[this]{m_ssao->setChecked(true);});
        r.add(m_debugSplit,[this]{m_debugSplit->setValue(m_converterMode?50.0:0.0);});
        r.add(m_debugLeft,[this]{m_debugLeft->setCurrentIndex(std::max(0,m_debugLeft->findData(int(PbrPreviewGL::DebugView::Shaded))));});
        r.add(m_traceBouncesEdit,[this]{m_traceBouncesEdit->setValue(4);});
        r.add(m_traceMaxSamplesEdit,[this]{m_traceMaxSamplesEdit->setValue(512);});
        r.add(m_traceFireflyEdit,[this]{m_traceFireflyEdit->setValue(20.0);});
        r.add(m_traceDenoiser,[this]{m_traceDenoiser->setCurrentIndex(0);});
        r.add(m_pathTrace,[this]{m_pathTrace->setChecked(false);});
        r.install(display,displayForm,tr("Put every setting on this tab back to its default. The reference material and the camera are not touched."));
    }
    connect(screenshotButton,&QPushButton::clicked,this,[this]{
        QSettings settings;
        const QString start=settings.value(QStringLiteral("Preview/screenshotDirectory"),settings.value(QStringLiteral("recentDirectory"))).toString();
        const QString suggested=QDir(start.isEmpty()?QDir::homePath():start).filePath(QStringLiteral("material-preview.png"));
        const QString fileName=QFileDialog::getSaveFileName(this,tr("Save viewport screenshot"),suggested,tr("PNG image (*.png)"));
        if(fileName.isEmpty())return;
        const QImage image=m_materialCanvas->captureScreenshot();
        if(!image.save(fileName)){QMessageBox::warning(this,tr("Screenshot"),tr("Could not write %1").arg(fileName));return;}
        settings.setValue(QStringLiteral("Preview/screenshotDirectory"),QFileInfo(fileName).absolutePath());
    });
    connect(referenceLoad,&QPushButton::clicked,this,[this,referenceClear]{
        QSettings settings;
        const QString start=settings.value(QStringLiteral("Preview/referenceDirectory"),settings.value(QStringLiteral("recentDirectory"))).toString();
        const QString fileName=QFileDialog::getOpenFileName(this,tr("Load reference material"),start,tr("PBR materials (*.pbrmsrc *.pbrm)"));
        if(fileName.isEmpty())return;
        QString error;
        Pbr::MaterialDocument reference;
        const bool loaded = fileName.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)
            ? TexturePacker::loadSourceFile(fileName, &reference, nullptr, &error)
            : reference.load(fileName, &error);
        if(!loaded){QMessageBox::warning(this,tr("Reference material"),error);return;}
        settings.setValue(QStringLiteral("Preview/referenceDirectory"),QFileInfo(fileName).absolutePath());
        m_referenceDocument=reference;
        const auto curShape = static_cast<PbrPreviewGL::Shape>(m_shape->currentData().toInt());
        m_referenceCanvas->setShape(curShape == PbrPreviewGL::Shape::Custom ? PbrPreviewGL::Shape::Sphere : curShape);
        m_referenceCanvas->setLighting(float(m_keyIntensity->value()),m_keyColor->color(),float(m_keyYaw->value()),float(m_keyPitch->value()),float(m_environmentIntensity->value()),float(m_environmentYaw->value()),float(m_exposure->value()));
        m_referenceCanvas->setShadows(m_shadows->isChecked(),float(m_shadowIntensity->value()));
        m_referenceCanvas->setEnvironmentCubemap(m_cubemap->currentData().toString(),m_textureRoot);
        m_referenceCanvas->setMsaaSamples(m_antiAliasing->currentData().toInt());
        m_referenceCanvas->setUvSet(m_uvSet->currentIndex());
        m_referenceCanvas->setMaterial(m_referenceDocument,m_textureRoot);
        m_referenceCanvas->copyCameraFrom(m_materialCanvas);
        m_referenceCanvas->show();
        referenceClear->setEnabled(true);
        m_referenceLabel->setText(QFileInfo(fileName).fileName());
    });
    connect(referenceClear,&QPushButton::clicked,this,[this,referenceClear]{
        m_referenceCanvas->hide();
        referenceClear->setEnabled(false);
        m_referenceLabel->setText(tr("None"));
    });
    tabs->addTab(wrapSettingsTab(display),tr("Display"));
    auto* states=new QWidget(tabs);auto* statesForm=new QFormLayout(states);statesForm->setContentsMargins(6,6,6,6);statesForm->setVerticalSpacing(6);
    auto* statesIntro=new QLabel(tr("Simulates the runtime's per-state amounts, with the tag interaction physics applied. Preview-only; never stored in the material."),states);
    statesIntro->setObjectName(QStringLiteral("Muted"));statesIntro->setWordWrap(true);statesForm->addRow(statesIntro);
    m_stateRows=new QWidget(states);auto* stateRowsForm=new QFormLayout(m_stateRows);stateRowsForm->setContentsMargins(0,0,0,0);stateRowsForm->setVerticalSpacing(6);
    statesForm->addRow(m_stateRows);
    m_weatherSim=new QComboBox(states);
    m_weatherSim->addItems({tr("None"),tr("Rain Storm"),tr("Dust Storm"),tr("Blizzard"),tr("Heat Wave")});
    m_weatherSim->setToolTip(tr("Drives the raw amounts on a looping 30-second weather timeline so accumulation, washing, and drying play out through the tag physics."));
    statesForm->addRow(tr("Weather"),m_weatherSim);
    auto* weatherHint=new QLabel(tr("Sliders are driven by the weather simulation."),states);
    weatherHint->setObjectName(QStringLiteral("Muted"));weatherHint->setWordWrap(true);weatherHint->setVisible(false);
    statesForm->addRow(QString(),weatherHint);
    auto* statesReset=new QPushButton(tr("Clear States"),states);statesForm->addRow(QString(),statesReset);
    m_weatherTimer=new QTimer(this);m_weatherTimer->setInterval(100);
    connect(m_weatherTimer,&QTimer::timeout,this,[this]{tickWeatherSimulation();});
    connect(m_weatherSim,qOverload<int>(&QComboBox::currentIndexChanged),this,[this,weatherHint](int index){
        m_weatherClock=0;
        weatherHint->setVisible(index!=0);
        for(DragNumericEdit* field:m_stateFields)field->setEnabled(index==0);
        if(index==0){m_weatherTimer->stop();applyStateAmounts();}
        else m_weatherTimer->start();
    });
    connect(statesReset,&QPushButton::clicked,this,[this]{
        {QSignalBlocker blocker(m_weatherSim);m_weatherSim->setCurrentIndex(0);}
        m_weatherTimer->stop();
        for(DragNumericEdit* field:m_stateFields){QSignalBlocker blocker(field);field->setValue(0);field->setEnabled(true);}
        applyStateAmounts();
    });
    // Surface-state preview simulation is temporarily hidden until runtime state simulation is brought back.
    states->hide();
    box->addWidget(tabs);
    layout->addWidget(m_controls);

    auto updatePlane=[this]{m_materialCanvas->setPlaneOptions(static_cast<PreviewMeshes::PlaneOrientation>(m_planeOrientation->currentIndex()),m_twoSided->isChecked());savePreviewSettings();};
    connect(m_planeOrientation,qOverload<int>(&QComboBox::currentIndexChanged),this,[updatePlane](int){updatePlane();});connect(m_twoSided,&QCheckBox::toggled,this,[updatePlane](bool){updatePlane();});
    connect(m_planeSubdivisions,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double v){
        m_materialCanvas->setPlaneSubdivisions(int(std::lround(v)));
        m_referenceCanvas->setPlaneSubdivisions(int(std::lround(v)));
        refreshMeshControls();
        savePreviewSettings();
    });
    connect(m_cubeBevel,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double v){
        m_materialCanvas->setCubeBevel(float(v));
        m_referenceCanvas->setCubeBevel(float(v));
        refreshMeshControls();
        savePreviewSettings();
    });
    connect(m_shape,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int){
        const auto shape = static_cast<PbrPreviewGL::Shape>(m_shape->currentData().toInt());
        if(shape==PbrPreviewGL::Shape::Custom){m_loadMesh->click();return;}
        m_materialCanvas->setShape(shape);refreshMeshControls();savePreviewSettings();});
    connect(m_loadMesh,&QPushButton::clicked,this,[this]{
        QSettings settings;
        const QString path=QFileDialog::getOpenFileName(this,tr("Load static preview mesh"),
            settings.value(QStringLiteral("Preview/lastMeshDirectory"),settings.value(QStringLiteral("Preview/lastFbxDirectory"))).toString(),
            tr("Static Meshes (*.nif *.fbx *.obj *.gltf *.glb);;Fallout 4 NIF (*.nif);;FBX Mesh (*.fbx);;OBJ Mesh (*.obj);;glTF / GLB (*.gltf *.glb)"));
        if(path.isEmpty()){if(static_cast<PbrPreviewGL::Shape>(m_shape->currentData().toInt())==PbrPreviewGL::Shape::Custom&&!m_materialCanvas->mesh().sourcePath.size()){QSignalBlocker b(m_shape);m_shape->setCurrentIndex(0);}return;}
        if(!importMeshFile(path, false)){QSignalBlocker b(m_shape);m_shape->setCurrentIndex(0);}
    });
    connect(m_submesh,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){
        m_materialCanvas->setSubmesh(i, m_allSubmeshes->isChecked());
        if (!m_allSubmeshes->isChecked()) {
            const int n = m_materialCanvas->mesh().submeshes.size();
            for (int k = 0; k < n; ++k) m_materialCanvas->setSubmeshVisible(k, k == i);
            rebuildSceneOutliner();
        }
        savePreviewSettings();
    });
    connect(m_allSubmeshes,&QCheckBox::toggled,this,[this](bool all){
        m_submesh->setEnabled(!all);
        m_materialCanvas->setSubmesh(m_submesh->currentIndex(), all);
        if (all) {
            m_materialCanvas->clearHiddenSubmeshes();
        } else {
            const int cur = m_submesh->currentIndex();
            const int n = m_materialCanvas->mesh().submeshes.size();
            for (int k = 0; k < n; ++k) m_materialCanvas->setSubmeshVisible(k, k == cur);
        }
        rebuildSceneOutliner();
        savePreviewSettings();
    });
    connect(m_submeshMaterials,&QPushButton::clicked,this,[this]{showSubmeshMaterialsDialog();});
    connect(m_uvSet,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){m_materialCanvas->setUvSet(i);const QString layer=i==1?tr("Secondary (UV1)"):(i==2?tr("Tertiary (UV2)"):(i==3?tr("Combined (All Layers)"):tr("Primary (UV0)")));m_title->setText(tr("Material Preview • %1").arg(layer));savePreviewSettings();});
    connect(m_landscapeLayer,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){m_materialCanvas->setLandscapeLayer(i);savePreviewSettings();});
    connect(m_antiAliasing,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int){m_materialCanvas->setMsaaSamples(m_antiAliasing->currentData().toInt());savePreviewSettings();});
    connect(m_cubemap,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int){
        if(m_cubemap->currentIndex()<0)return;
        const QString path=m_cubemap->currentData().toString();m_materialCanvas->setEnvironmentCubemap(path,m_textureRoot);
        QSettings settings(PreviewEnvironmentSettings::filePath(),QSettings::IniFormat);PreviewEnvironmentSettings::migrateLegacy(settings);settings.setValue(QStringLiteral("PreviewCubemaps/activePath"),path);settings.sync();
        refreshDerivedEnvironmentLight(true);
    });
    connect(m_projection,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){m_materialCanvas->setProjection(static_cast<PbrPreviewGL::Projection>(i));m_fov->setEnabled(i==0);savePreviewSettings();});
    connect(m_fov,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double v){m_materialCanvas->setFov(float(v));m_referenceCanvas->setFov(float(v));savePreviewSettings();});
    connect(m_uvTiling,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double v){m_materialCanvas->setUvTiling(float(v));m_referenceCanvas->setUvTiling(float(v));savePreviewSettings();});
    connect(m_view,qOverload<int>(&QComboBox::activated),this,[this](int i){if(i>0)m_materialCanvas->setAxisView(static_cast<PbrPreviewGL::AxisView>(i-1));m_view->setCurrentIndex(0);});
    connect(frame,&QPushButton::clicked,m_materialCanvas,&PbrPreviewGL::frameObject);connect(reset,&QPushButton::clicked,m_materialCanvas,&PbrPreviewGL::resetView);
    connect(m_lightingPreset,qOverload<int>(&QComboBox::activated),this,[this](int index){if(index<m_lightingPreset->count()-1)applyLightingPreset(index);});
    auto updateLight=[this]{m_materialCanvas->setLighting(float(m_keyIntensity->value()),m_keyColor->color(),float(m_keyYaw->value()),float(m_keyPitch->value()),float(m_environmentIntensity->value()),float(m_environmentYaw->value()),float(m_exposure->value()));savePreviewSettings();};
    const auto overrideDerived=[this]{
        if(m_applyingLightingPreset||m_applyingDerivedLight)return;
        if(m_deriveExrLighting->isChecked()){
            m_deriveExrLightingPreferred=false;m_manualLightStored=false;QSignalBlocker blocker(m_deriveExrLighting);m_deriveExrLighting->setChecked(false);
        }
        m_lightingPreset->setCurrentIndex(m_lightingPreset->count()-1);
    };
    for(auto* s:{m_keyIntensity,m_keyYaw,m_keyPitch})connect(s,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[overrideDerived,updateLight](double){overrideDerived();updateLight();});
    for(auto* s:{m_environmentIntensity,m_exposure})connect(s,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this,updateLight](double){if(!m_applyingLightingPreset&&!m_deriveExrLighting->isChecked())m_lightingPreset->setCurrentIndex(m_lightingPreset->count()-1);updateLight();});
    connect(m_environmentYaw,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this,updateLight](double){if(m_deriveExrLighting->isChecked())refreshDerivedEnvironmentLight(false);else{if(!m_applyingLightingPreset)m_lightingPreset->setCurrentIndex(m_lightingPreset->count()-1);updateLight();}});
    connect(m_temperature,qOverload<int>(&QComboBox::currentIndexChanged),this,[this,overrideDerived,updateLight](int){overrideDerived();m_keyColor->setColor(temperatureColor(m_temperature->currentData().toInt()));updateLight();});
    connect(m_keyColor,&ColorEdit::colorChanged,this,[overrideDerived,updateLight](const QColor&){overrideDerived();updateLight();});
    connect(m_deriveExrLighting,&QCheckBox::toggled,this,[this](bool checked){
        if(!m_deriveExrLighting->isEnabled()||m_applyingDerivedLight)return;
        m_deriveExrLightingPreferred=checked;
        if(checked)refreshDerivedEnvironmentLight(true);else{restoreManualLight();m_lightingPreset->setCurrentIndex(m_lightingPreset->count()-1);savePreviewSettings();}
    });
    auto updateShadows=[this]{m_shadowIntensity->setEnabled(m_shadows->isChecked());m_materialCanvas->setShadows(m_shadows->isChecked(),float(m_shadowIntensity->value()));savePreviewSettings();};
    connect(m_shadows,&QCheckBox::toggled,this,[updateShadows](bool){updateShadows();});connect(m_shadowIntensity,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[updateShadows](double){updateShadows();});
    auto updateExtraLights=[this]{
        const bool fOn=m_fillEnabled->isChecked(), rOn=m_rimEnabled->isChecked();
        m_fillIntensity->setEnabled(fOn);m_fillColor->setEnabled(fOn);m_fillYaw->setEnabled(fOn);m_fillPitch->setEnabled(fOn);
        m_rimIntensity->setEnabled(rOn);m_rimColor->setEnabled(rOn);m_rimYaw->setEnabled(rOn);m_rimPitch->setEnabled(rOn);
        m_materialCanvas->setExtraLights(fOn,float(m_fillIntensity->value()),m_fillColor->color(),float(m_fillYaw->value()),float(m_fillPitch->value()),
                                         rOn,float(m_rimIntensity->value()),m_rimColor->color(),float(m_rimYaw->value()),float(m_rimPitch->value()));
        m_referenceCanvas->setExtraLights(fOn,float(m_fillIntensity->value()),m_fillColor->color(),float(m_fillYaw->value()),float(m_fillPitch->value()),
                                          rOn,float(m_rimIntensity->value()),m_rimColor->color(),float(m_rimYaw->value()),float(m_rimPitch->value()));
        if(!m_applyingLightingPreset) m_lightingPreset->setCurrentIndex(m_lightingPreset->count()-1);
        savePreviewSettings();
    };
    connect(m_fillEnabled,&QCheckBox::toggled,this,[updateExtraLights](bool){updateExtraLights();});
    connect(m_rimEnabled,&QCheckBox::toggled,this,[updateExtraLights](bool){updateExtraLights();});
    for(auto* s:{m_fillIntensity,m_fillYaw,m_fillPitch,m_rimIntensity,m_rimYaw,m_rimPitch})
        connect(s,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[updateExtraLights](double){updateExtraLights();});
    connect(m_fillColor,&ColorEdit::colorChanged,this,[updateExtraLights](const QColor&){updateExtraLights();});
    connect(m_rimColor,&ColorEdit::colorChanged,this,[updateExtraLights](const QColor&){updateExtraLights();});
    connect(m_background,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){m_materialCanvas->setBackground(static_cast<PbrPreviewGL::Background>(i));m_backgroundBlur->setEnabled(i==0);savePreviewSettings();});
    connect(m_backgroundBlur,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double v){m_materialCanvas->setBackgroundBlur(float(v));m_referenceCanvas->setBackgroundBlur(float(v));savePreviewSettings();});
    connect(m_wireframeOverlay,&QCheckBox::toggled,this,[this](bool v){m_materialCanvas->setWireframeOverlay(v);m_referenceCanvas->setWireframeOverlay(v);savePreviewSettings();});
    connect(m_debug,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){m_materialCanvas->setDebugView(static_cast<PbrPreviewGL::DebugView>(m_debug->itemData(i).toInt()));savePreviewSettings();});
    connect(m_ground,&QCheckBox::toggled,this,[this](bool v){m_groundColor->setEnabled(v);m_groundScale->setEnabled(v);m_materialCanvas->setGroundEnabled(v);savePreviewSettings();});
    connect(m_groundColor,&ColorEdit::colorChanged,this,[this](const QColor& c){m_materialCanvas->setGroundColor(c);m_referenceCanvas->setGroundColor(c);savePreviewSettings();});
    connect(m_groundScale,QOverload<double>::of(&QDoubleSpinBox::valueChanged),this,[this](double v){m_materialCanvas->setGroundScale(float(v));m_referenceCanvas->setGroundScale(float(v));savePreviewSettings();});
    connect(m_compare,&QCheckBox::toggled,this,[this](bool v){m_materialCanvas->setComparisonEnabled(v);savePreviewSettings();});
    connect(m_grid,&QCheckBox::toggled,this,[this](bool v){m_materialCanvas->setGridEnabled(v);m_referenceCanvas->setGridEnabled(v);savePreviewSettings();});
    connect(m_debugSplit,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double v){m_materialCanvas->setDebugSplit(float(v)/100.0f);savePreviewSettings();});
    // Dragging the divider in the viewport is the same setting; keep the field
    // in step without letting it echo back and fight the drag.
    connect(m_materialCanvas,&PbrPreviewGL::debugSplitDragged,this,[this](float fraction){
        QSignalBlocker blocker(m_debugSplit);
        m_debugSplit->setValue(double(fraction)*100.0);
        savePreviewSettings();
    });
    connect(m_debugLeft,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){m_materialCanvas->setDebugViewLeft(static_cast<PbrPreviewGL::DebugView>(m_debugLeft->itemData(i).toInt()));savePreviewSettings();});
    const auto applyBloom=[this]{
        m_bloomStrength->setEnabled(m_bloom->isChecked()&&!m_glare->isChecked());m_glare->setEnabled(m_bloom->isChecked());m_glareFNumber->setEnabled(m_bloom->isChecked()&&m_glare->isChecked());m_materialCanvas->setGlare(m_glare->isChecked(),float(m_glareFNumber->value()));m_referenceCanvas->setGlare(m_glare->isChecked(),float(m_glareFNumber->value()));
        m_materialCanvas->setBloom(m_bloom->isChecked(),float(m_bloomStrength->value()));
        m_referenceCanvas->setBloom(m_bloom->isChecked(),float(m_bloomStrength->value()));
        savePreviewSettings();
    };
    connect(m_bloom,&QCheckBox::toggled,this,applyBloom);
    connect(m_glare,&QCheckBox::toggled,this,applyBloom);
    connect(m_glareFNumber,qOverload<double>(&QDoubleSpinBox::valueChanged),this,applyBloom);
    connect(m_bloomStrength,qOverload<double>(&QDoubleSpinBox::valueChanged),this,applyBloom);
    const auto applySsao=[this]{
        m_ssaoStrength->setEnabled(m_ssao->isChecked());
        m_materialCanvas->setSsao(m_ssao->isChecked(),float(m_ssaoStrength->value()));
        m_referenceCanvas->setSsao(m_ssao->isChecked(),float(m_ssaoStrength->value()));
        savePreviewSettings();
    };
    connect(m_ssao,&QCheckBox::toggled,this,applySsao);
    connect(m_ssaoStrength,qOverload<double>(&QDoubleSpinBox::valueChanged),this,applySsao);
    connect(m_pathTrace,&QCheckBox::toggled,this,[this](bool checked){
        m_materialCanvas->setPathTraced(checked); // reference canvas stays rasterized
        m_traceDenoiser->setEnabled(checked);
        m_traceBouncesEdit->setEnabled(checked);
        m_traceMaxSamplesEdit->setEnabled(checked);
        m_traceFireflyEdit->setEnabled(checked);
        if (checked) m_viewA = QStringLiteral("pathtraced");
        else m_viewA = m_debug ? m_debug->currentData() : QVariant(int(PbrPreviewGL::DebugView::Shaded));
        if (m_overlayViewBtn) m_overlayViewBtn->setText(viewModeLabel(m_viewA));
        if (m_overlayViewPopup && m_overlayViewPopup->isVisible()) rebuildOverlayViewList();
        savePreviewSettings();
    });
    const auto applyPathTraceSettings = [this] {
        m_materialCanvas->setPathTraceSettings(
            int(std::lround(m_traceBouncesEdit->value())),
            int(std::lround(m_traceMaxSamplesEdit->value())),
            float(m_traceFireflyEdit->value()));
        savePreviewSettings();
    };
    connect(m_traceBouncesEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, applyPathTraceSettings);
    connect(m_traceMaxSamplesEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, applyPathTraceSettings);
    connect(m_traceFireflyEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, applyPathTraceSettings);
    connect(m_traceDenoiser,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int){
        m_materialCanvas->setTraceDenoiserMode(m_traceDenoiser->currentData().toInt());
        savePreviewSettings();
    });
    connect(m_tonemap,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int index){
        m_materialCanvas->setTonemapOperator(index);
        m_referenceCanvas->setTonemapOperator(index);
        savePreviewSettings();
    });
    // Ctrl+LMB in the viewport spins the environment; the spin drives the
    // whole chain, including the EXR-derived lighting refresh.
    connect(m_materialCanvas,&PbrPreviewGL::environmentYawDragged,this,[this](float delta){
        double yaw=m_environmentYaw->value()+double(delta);
        while(yaw>180.0)yaw-=360.0;
        while(yaw<-180.0)yaw+=360.0;
        m_environmentYaw->setValue(yaw);
    });
    // Axis-view snaps (numpad or gizmo) force orthographic; keep the combo honest.
    connect(m_materialCanvas,&PbrPreviewGL::projectionChanged,this,[this]{
        QSignalBlocker blocker(m_projection);
        m_projection->setCurrentIndex(m_materialCanvas->projection()==PbrPreviewGL::Projection::Perspective?0:1);
        m_referenceCanvas->setProjection(m_materialCanvas->projection());
        savePreviewSettings();
    });
}

void MaterialPreviewWidget::refreshMeshControls()
{
    const auto& mesh=m_materialCanvas->mesh();QSignalBlocker blocker(m_submesh);m_submesh->clear();
    for(const auto& submesh:mesh.submeshes) m_submesh->addItem(submesh.name);
    const auto curShape = static_cast<PbrPreviewGL::Shape>(m_shape->currentData().toInt());
    const bool showSubmeshes=curShape==PbrPreviewGL::Shape::Custom&&m_submesh->count()>1;
    m_submeshLabel->setVisible(showSubmeshes);m_submeshOptions->setVisible(showSubmeshes);
    m_submesh->setEnabled(showSubmeshes&&!m_allSubmeshes->isChecked());
    if(mesh.sourcePath!=m_assignmentsMeshPath){m_assignmentsMeshPath=mesh.sourcePath;loadSubmeshAssignments();}
    applySubmeshAssignments();
    rebuildSceneOutliner();
    const QString uvHint=mesh.hasUv1?tr("Uses the mesh's authored UV1 coordinates."):tr("This mesh has no distinct UV1 coordinates; UV1 mirrors UV0 for preview.");
    m_uvSet->setItemData(1,uvHint,Qt::ToolTipRole);m_uvSet->setItemData(2,uvHint,Qt::ToolTipRole);m_uvSet->setItemData(3,uvHint,Qt::ToolTipRole);
    const bool showPlaneOptions=curShape==PbrPreviewGL::Shape::Plane;m_planeOptionsLabel->setVisible(showPlaneOptions);m_planeOptions->setVisible(showPlaneOptions);m_planeSubdivisionsLabel->setVisible(showPlaneOptions);m_planeSubdivisions->setVisible(showPlaneOptions);
    const bool showBevelOptions=curShape==PbrPreviewGL::Shape::Cube;m_cubeBevelLabel->setVisible(showBevelOptions);m_cubeBevel->setVisible(showBevelOptions);
    QString status=mesh.sourcePath.isEmpty()?tr("Built-in mesh: %1 vertices, %2 triangles.").arg(mesh.vertices.size()).arg(mesh.indices.size()/3):mesh.diagnostics.join(QStringLiteral(" "));
    m_shape->setToolTip(status);m_importStatus->setText(status);m_importStatus->setToolTip(mesh.sourcePath);m_importStatus->setVisible(curShape==PbrPreviewGL::Shape::Custom);m_materialCanvas->setSubmesh(m_submesh->currentIndex(),m_allSubmeshes->isChecked());
}

static QStringList resolveAllMaterialsForSubmesh(const QString& meshPath, const QString& rawMaterialPath)
{
    QStringList found;
    QString mat = QDir::fromNativeSeparators(rawMaterialPath.trimmed());
    if (mat.isEmpty()) return found;

    // Strip leading "materials/" if present and build base relative path without .bgsm/.bgem/.pbrm/.pbrmsrc
    QString relNoExt = mat;
    if (relNoExt.startsWith(QStringLiteral("materials/"), Qt::CaseInsensitive))
        relNoExt.remove(0, 10);
    for (const QString& ext : {QStringLiteral(".bgsm"), QStringLiteral(".bgem"), QStringLiteral(".bgsmsrc"), QStringLiteral(".bgemsrc"), QStringLiteral(".pbrm"), QStringLiteral(".pbrmsrc")}) {
        if (relNoExt.endsWith(ext, Qt::CaseInsensitive)) {
            relNoExt.chop(ext.size());
            break;
        }
    }
    if (relNoExt.isEmpty()) return found;
    const QString leafName = QFileInfo(relNoExt).fileName();
    const QStringList searchRoots = collectSourceMaterialRoots(meshPath);

    auto findFirstLoose = [&](const QString& ext) -> QString {
        for (const QString& root : searchRoots) {
            const QDir rd(root);
            const QString candMat = QDir::cleanPath(rd.filePath(QStringLiteral("Materials/") + relNoExt + ext));
            if (QFileInfo::exists(candMat)) return candMat;
            const QString candDirect = QDir::cleanPath(rd.filePath(relNoExt + ext));
            if (QFileInfo::exists(candDirect)) return candDirect;
            if (!leafName.isEmpty() && leafName != relNoExt) {
                const QString candLeaf = QDir::cleanPath(rd.filePath(leafName + ext));
                if (QFileInfo::exists(candLeaf)) return candLeaf;
            }
        }
        return {};
    };

    // Strict display & priority order: 1. .pbrmsrc, 2. .pbrm, 3. .bgsm / .bgem (loose then BA2)
    const QString srcPath = findFirstLoose(QStringLiteral(".pbrmsrc"));
    if (!srcPath.isEmpty()) found.append(srcPath);

    const QString pbrmPath = findFirstLoose(QStringLiteral(".pbrm"));
    if (!pbrmPath.isEmpty()) found.append(pbrmPath);

    const bool wantBgem = mat.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)
        || mat.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive);
    const QString bgsmSrcPath = findFirstLoose(wantBgem ? QStringLiteral(".bgemsrc") : QStringLiteral(".bgsmsrc"));
    if (!bgsmSrcPath.isEmpty()) found.append(bgsmSrcPath);
    const QStringList fo4Exts = wantBgem
        ? QStringList{QStringLiteral(".bgem"), QStringLiteral(".bgsm")}
        : QStringList{QStringLiteral(".bgsm"), QStringLiteral(".bgem")};
    QString fo4Path;
    for (const QString& ext : fo4Exts) {
        for (const QString& root : searchRoots) {
            const QDir rd(root);
            const QString candMat = QDir::cleanPath(rd.filePath(QStringLiteral("Materials/") + relNoExt + ext));
            if (QFileInfo::exists(candMat)) { fo4Path = candMat; break; }
            const QString candDirect = QDir::cleanPath(rd.filePath(relNoExt + ext));
            if (QFileInfo::exists(candDirect)) { fo4Path = candDirect; break; }
        }
        if (!fo4Path.isEmpty()) break;
    }
    if (fo4Path.isEmpty()) {
        const QStringList archives = collectSourceMaterialArchives();
        for (const QString& ext : fo4Exts) {
            const QString archEntry = QStringLiteral("materials/") + relNoExt + ext;
            for (const QString& ba2 : archives) {
                if (TextureArchive::contains(ba2, archEntry)) {
                    fo4Path = QStringLiteral("ba2://") + ba2 + QLatin1Char('|') + archEntry;
                    break;
                }
            }
            if (!fo4Path.isEmpty()) break;
        }
    }
    if (!fo4Path.isEmpty()) found.append(fo4Path);
    return found;
}

bool MaterialPreviewWidget::importMeshFile(const QString& path, bool confirmReplace)
{
    if (path.trimmed().isEmpty()) return false;
    const QString prevMesh = m_materialCanvas->mesh().sourcePath;
    if (confirmReplace && !prevMesh.isEmpty()
        && QDir::cleanPath(prevMesh).compare(QDir::cleanPath(path), Qt::CaseInsensitive) != 0) {
        const auto reply = QMessageBox::question(this, tr("Replace Preview Mesh"),
            tr("Replace current mesh \"%1\" with \"%2\"?")
                .arg(QFileInfo(prevMesh).fileName(), QFileInfo(path).fileName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (reply != QMessageBox::Yes) return false;
    }
    QString error;
    if (!m_materialCanvas->loadCustomMesh(path, &error)) {
        QMessageBox::warning(this, tr("Mesh import failed"), error);
        return false;
    }
    QSettings settings;
    settings.setValue(QStringLiteral("Preview/lastMeshDirectory"), QFileInfo(path).absolutePath());
    settings.setValue(QStringLiteral("Preview/customMesh"), path);
    {
        QSignalBlocker b(m_shape);
        const int customIdx = m_shape->findData(int(PbrPreviewGL::Shape::Custom));
        if (customIdx >= 0) m_shape->setCurrentIndex(customIdx);
    }
    refreshMeshControls();
    savePreviewSettings();
    return true;
}

void MaterialPreviewWidget::reloadSubmeshMaterials()
{
    loadSubmeshAssignments();
    applySubmeshAssignments();
    rebuildSceneOutliner();
}

void MaterialPreviewWidget::updateLiveLegacyMaterial(const QString& pathSpec, const Bgsm::Material& mat)
{
    if (m_materialCanvas) m_materialCanvas->updateLiveLegacyMaterial(pathSpec, mat);
}

static int materialVariantKindForPath(const QString& pathSpec)
{
    const QString p = pathSpec.startsWith(QStringLiteral("ba2://"))
        ? pathSpec.section(QLatin1Char('|'), 1) : pathSpec;
    if (p.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) return 0;
    if (p.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)) return 1;
    if (p.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive)
        || p.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)
        || p.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
        || p.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive)) return 2;
    return -1;
}

void MaterialPreviewWidget::togglePbrLegacyMode(bool legacy)
{
    const auto& mesh = m_materialCanvas->mesh();
    bool changed = false;
    for (const auto& sm : mesh.submeshes) {
        const QStringList variants = m_availableSubmeshMaterials.value(sm.name);
        QString target;
        if (legacy) {
            for (const QString& mp : variants) {
                if (materialVariantKindForPath(mp) == 2) { target = mp; break; }
            }
        } else {
            // Prefer .pbrmsrc first, then .pbrm
            for (const QString& mp : variants) {
                if (materialVariantKindForPath(mp) == 0) { target = mp; break; }
            }
            if (target.isEmpty()) {
                for (const QString& mp : variants) {
                    if (materialVariantKindForPath(mp) == 1) { target = mp; break; }
                }
            }
        }
        if (!target.isEmpty()
            && (m_submeshAssignments.value(sm.name).compare(target, Qt::CaseInsensitive) != 0
                || m_tempSubmeshOverrides.contains(sm.name))) {
            m_submeshAssignments.insert(sm.name, target);
            m_tempSubmeshOverrides.remove(sm.name);
            changed = true;
        }
    }
    if (changed) {
        applySubmeshAssignments();
        rebuildSceneOutliner();
    } else {
        updateVariantOverlayState();
    }
}

void MaterialPreviewWidget::updateVariantOverlayState()
{
    if (!m_overlayMaterialMode) return;
    bool hasPbr = false, hasLegacy = false;
    bool anyPbrActive = false, anyLegacyOnDual = false;
    const auto& mesh = m_materialCanvas->mesh();
    for (const auto& sm : mesh.submeshes) {
        const QStringList variants = m_availableSubmeshMaterials.value(sm.name);
        const int activeKind = materialVariantKindForPath(m_submeshAssignments.value(sm.name));
        bool smPbr = false, smLegacy = false;
        for (const QString& mp : variants) {
            const int k = materialVariantKindForPath(mp);
            if (k == 0 || k == 1) { smPbr = true; hasPbr = true; }
            else if (k == 2) { smLegacy = true; hasLegacy = true; }
        }
        if (smPbr && smLegacy) {
            if (activeKind == 0 || activeKind == 1) anyPbrActive = true;
            else if (activeKind == 2) anyLegacyOnDual = true;
        }
    }
    const bool isLegacy = anyLegacyOnDual && !anyPbrActive;
    {
        QSignalBlocker b(m_overlayMaterialMode);
        m_overlayMaterialMode->setChecked(isLegacy);
        m_overlayMaterialMode->setText(isLegacy ? tr("Legacy") : tr("PBR"));
    }
    m_overlayMaterialMode->setVisible(hasPbr && hasLegacy);
    layoutViewportOverlay();
}

void MaterialPreviewWidget::assignTemporarySubmeshMaterial(const QString& submeshName, const QString& materialPath, bool useEditedMaterial)
{
    if (submeshName.isEmpty()) return;
    if (useEditedMaterial || materialPath.trimmed().isEmpty()) {
        m_submeshAssignments.remove(submeshName);
        m_tempSubmeshOverrides.insert(submeshName);
    } else if (QFileInfo::exists(materialPath)) {
        m_submeshAssignments.insert(submeshName, QDir::cleanPath(materialPath));
        m_tempSubmeshOverrides.insert(submeshName);
    }
    applySubmeshAssignments();
    rebuildSceneOutliner();
}

void MaterialPreviewWidget::rebuildSceneOutliner()
{
    if (!m_sceneOutliner) return;
    QSignalBlocker block(m_sceneOutliner);
    m_sceneOutliner->clear();

    auto makeEyeIcon = [](bool visible) {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor col = visible ? QColor(0xf0, 0xf2, 0xf5) : QColor(0x64, 0x6a, 0x76);
        p.setPen(QPen(col, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        if (visible) {
            QPainterPath eye;
            eye.moveTo(2.0, 8.0);
            eye.cubicTo(4.5, 4.0, 11.5, 4.0, 14.0, 8.0);
            eye.cubicTo(11.5, 12.0, 4.5, 12.0, 2.0, 8.0);
            p.drawPath(eye);
            p.setBrush(col);
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(8.0, 8.0), 2.15, 2.15);
        } else {
            // Clean Blender-style closed eyelid curve (downward)
            QPainterPath lid;
            lid.moveTo(2.2, 6.8);
            lid.cubicTo(5.0, 9.8, 11.0, 9.8, 13.8, 6.8);
            p.drawPath(lid);
        }
        return QIcon(pm);
    };
    auto makeMeshIcon = []() {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(0xe6, 0x91, 0x45), 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        QPolygonF tri;
        tri << QPointF(3.8, 4.4) << QPointF(12.2, 4.4) << QPointF(8.0, 11.8);
        p.drawPolygon(tri);
        return QIcon(pm);
    };
    auto makeMatIcon = [](const QColor& accent) {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF circle(3.4, 3.4, 9.2, 9.2);
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        // Blender-style 2x2 checkered material circle (top-right & bottom-left quadrants filled)
        p.drawPie(circle, 0 * 16, 90 * 16);
        p.drawPie(circle, 180 * 16, 90 * 16);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(accent, 1.15));
        p.drawEllipse(circle);
        return QIcon(pm);
    };
    static const QIcon kEyeOn = makeEyeIcon(true);
    static const QIcon kEyeOff = makeEyeIcon(false);
    static const QIcon kMeshIcon = makeMeshIcon();
    static const QIcon kMatSrc = makeMatIcon(QColor(0xd2, 0x65, 0x6f));     // .pbrmsrc (coral-red)
    static const QIcon kMatPbrm = makeMatIcon(QColor(0xe2, 0xb4, 0x6a));    // .pbrm (warm gold)
    static const QIcon kMatBgsmSrc = makeMatIcon(QColor(0x5b, 0xc0, 0xbe)); // .bgsmsrc / .bgemsrc (teal)
    static const QIcon kMatBgsm = makeMatIcon(QColor(0x7d, 0x9e, 0xc4));    // .bgsm / .bgem (steel blue)
    static const QIcon kMatTemp = makeMatIcon(QColor(0x6e, 0xc8, 0x9b)); // temporary override (green)
    static const QIcon kMatEdit = makeMatIcon(QColor(0xd2, 0x65, 0x6f));
    static const QIcon kSceneFileIcon = []() {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor accent(0xe6, 0x91, 0x45);
        const QPointF top(8.0, 3.4), ur(11.9, 5.7), lr(11.9, 10.3), bot(8.0, 12.6), ll(4.1, 10.3), ul(4.1, 5.7), ctr(8.0, 8.0);
        QPolygonF topFace;
        topFace << top << ur << ctr << ul;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0xe6, 0x91, 0x45, 70));
        p.drawPolygon(topFace);
        QPolygonF hex;
        hex << top << ur << lr << bot << ll << ul;
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(accent, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolygon(hex);
        p.setPen(QPen(accent, 1.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(ul, ctr);
        p.drawLine(ur, ctr);
        p.drawLine(ctr, bot);
        return QIcon(pm);
    }();

    const auto& mesh = m_materialCanvas->mesh();
    const QString filter = m_outlinerFilter ? m_outlinerFilter->text().trimmed() : QString();
    const QString rootLabel = !mesh.sourcePath.isEmpty()
        ? QFileInfo(mesh.sourcePath).fileName()
        : (m_shape ? m_shape->currentText() : tr("Preview Mesh"));

    auto* rootItem = new QTreeWidgetItem(m_sceneOutliner);
    rootItem->setIcon(0, kSceneFileIcon);
    rootItem->setText(0, rootLabel);
    rootItem->setToolTip(0, mesh.sourcePath.isEmpty() ? rootLabel : QDir::toNativeSeparators(mesh.sourcePath));
    rootItem->setForeground(0, QColor(0xd8, 0xde, 0xe8));
    QFont rf = rootItem->font(0);
    rf.setBold(true);
    rootItem->setFont(0, rf);

    for (int i = 0; i < mesh.submeshes.size(); ++i) {
        const auto& sm = mesh.submeshes[i];
        const QString assigned = m_submeshAssignments.value(sm.name);
        const bool isTemp = m_tempSubmeshOverrides.contains(sm.name);
        const bool isVis = m_materialCanvas->isSubmeshVisible(i);

        // Build ordered list of all available materials for this submesh:
        // .pbrmsrc first, .pbrm second, .bgsm / .bgem third (plus any custom/temp override).
        QStringList matList = m_availableSubmeshMaterials.value(sm.name);
        if (!assigned.isEmpty() && !matList.contains(assigned, Qt::CaseInsensitive))
            matList.prepend(assigned);

        if (!filter.isEmpty()) {
            bool anyMatch = sm.name.contains(filter, Qt::CaseInsensitive)
                || sm.materialPath.contains(filter, Qt::CaseInsensitive);
            for (const QString& mp : matList) {
                if (mp.contains(filter, Qt::CaseInsensitive)) { anyMatch = true; break; }
            }
            if (!anyMatch) continue;
        }

        auto* smItem = new QTreeWidgetItem(rootItem);
        smItem->setIcon(0, kMeshIcon);
        smItem->setText(0, sm.name);
        smItem->setToolTip(0, tr("%1 — %2 triangles\nDrop a .pbrm / .pbrmsrc or top tab here to temporarily replace its material.")
            .arg(sm.name).arg(sm.indexCount / 3));
        smItem->setIcon(1, isVis ? kEyeOn : kEyeOff);
        smItem->setToolTip(1, isVis ? tr("Hide mesh in viewport") : tr("Show mesh in viewport"));
        smItem->setData(0, Qt::UserRole, sm.name);
        smItem->setData(0, Qt::UserRole + 1, i);
        smItem->setData(0, Qt::UserRole + 2, QStringLiteral("submesh"));
        smItem->setForeground(0, isVis ? QColor(0xe6, 0xe9, 0xef) : QColor(0x78, 0x7e, 0x8a));

        if (matList.isEmpty()) {
            auto* matItem = new QTreeWidgetItem(smItem);
            matItem->setIcon(0, kMatEdit);
            matItem->setText(0, isTemp ? tr("Edited Material (temp)") : tr("Edited Material"));
            if (!sm.materialPath.isEmpty())
                matItem->setToolTip(0, tr("Using edited material (mesh references: %1)").arg(sm.materialPath));
            matItem->setData(0, Qt::UserRole, sm.name);
            matItem->setData(0, Qt::UserRole + 1, i);
            matItem->setData(0, Qt::UserRole + 2, QStringLiteral("material"));
            matItem->setForeground(0, isVis ? QColor(0xe6, 0xe9, 0xef) : QColor(0x78, 0x7e, 0x8a));
        } else {
            for (const QString& mp : matList) {
                const bool fromBa2 = mp.startsWith(QStringLiteral("ba2://"));
                const QString displayPath = fromBa2 ? mp.section(QLatin1Char('|'), 1) : mp;
                const bool isFo4Src = displayPath.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
                    || displayPath.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive);
                const bool isFo4Legacy = displayPath.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive)
                    || displayPath.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive);
                const bool isActive = (mp.compare(assigned, Qt::CaseInsensitive) == 0);
                const bool showTemp = isActive && isTemp;
                QString matLabel = QFileInfo(displayPath).fileName();
                if (showTemp) matLabel += tr(" (temp)");
                const QString matTip = fromBa2
                    ? tr("Fallout 4 archive material: %1\n(%2)\nClick to preview on mesh.").arg(displayPath, QDir::toNativeSeparators(mp.mid(6).section(QLatin1Char('|'), 0, 0)))
                    : tr("%1\nClick to preview on mesh; double-click to open in tab.").arg(QDir::toNativeSeparators(mp));
                const bool isPbrmCompiled = displayPath.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive);
                const QIcon matIcon = showTemp ? kMatTemp
                    : (isFo4Src ? kMatBgsmSrc : (isFo4Legacy ? kMatBgsm : (isPbrmCompiled ? kMatPbrm : kMatSrc)));
                const QColor baseCol = showTemp ? QColor(0x7d, 0xd3, 0xa8) : (isActive ? QColor(0xe6, 0xe9, 0xef) : QColor(0x8e, 0x95, 0xa2));

                auto* matItem = new QTreeWidgetItem(smItem);
                matItem->setIcon(0, matIcon);
                matItem->setText(0, matLabel);
                matItem->setToolTip(0, matTip);
                matItem->setData(0, Qt::UserRole, sm.name);
                matItem->setData(0, Qt::UserRole + 1, i);
                matItem->setData(0, Qt::UserRole + 2, QStringLiteral("material"));
                matItem->setData(0, Qt::UserRole + 3, mp);
                QFont mf = matItem->font(0);
                mf.setBold(isActive && matList.size() > 1);
                matItem->setFont(0, mf);
                matItem->setForeground(0, isVis ? baseCol : baseCol.darker(155));
            }
        }
        smItem->setExpanded(true);
    }
    rootItem->setExpanded(true);
    updateVariantOverlayState();
}

void MaterialPreviewWidget::loadSubmeshAssignments()
{
    m_submeshAssignments.clear();
    m_autoSubmeshAssignments.clear();
    m_availableSubmeshMaterials.clear();
    m_tempSubmeshOverrides.clear();
    if(m_assignmentsMeshPath.isEmpty())return;
    // 1. Load saved .pbrmset sidecar assignments if present
    QFile sidecar(m_assignmentsMeshPath+QStringLiteral(".pbrmset"));
    if(sidecar.open(QIODevice::ReadOnly)){
        const QJsonObject root=QJsonDocument::fromJson(sidecar.readAll()).object();
        const QJsonObject assignments=root.value(QStringLiteral("assignments")).toObject();
        const QDir meshDir=QFileInfo(m_assignmentsMeshPath).dir();
        for(auto it=assignments.begin();it!=assignments.end();++it){
            const QString stored=it.value().toString();
            if(stored.isEmpty())continue;
            if(stored.contains(QStringLiteral("::"))){
                m_submeshAssignments.insert(it.key(),stored);
                continue;
            }
            if(stored.startsWith(QStringLiteral("ba2://"))){
                const QString body=stored.mid(6);
                const int sep=body.indexOf(QLatin1Char('|'));
                if(sep>0 && TextureArchive::contains(body.left(sep),body.mid(sep+1)))
                    m_submeshAssignments.insert(it.key(),stored);
                continue;
            }
            const QString resolved=QDir::isAbsolutePath(stored)?stored:QDir::cleanPath(meshDir.filePath(stored));
            if(QFileInfo::exists(resolved))
                m_submeshAssignments.insert(it.key(),resolved);
        }
    }
    // 2. Discover ALL available material variants (.pbrmsrc -> .pbrm -> .bgsm/.bgem) via Sources
    const auto& mesh = m_materialCanvas->mesh();
    for (const auto& sm : mesh.submeshes) {
        if (sm.materialPath.isEmpty()) continue;
        const QStringList allFound = resolveAllMaterialsForSubmesh(m_assignmentsMeshPath, sm.materialPath);
        if (!allFound.isEmpty()) {
            m_availableSubmeshMaterials.insert(sm.name, allFound);
            m_autoSubmeshAssignments.insert(sm.name, allFound.first());
            if (!m_submeshAssignments.contains(sm.name))
                m_submeshAssignments.insert(sm.name, allFound.first());
        }
    }
}

void MaterialPreviewWidget::saveSubmeshAssignments() const
{
    if(m_assignmentsMeshPath.isEmpty())return;
    const QString sidecarPath=m_assignmentsMeshPath+QStringLiteral(".pbrmset");
    if(m_submeshAssignments.isEmpty()){QFile::remove(sidecarPath);return;}
    const QDir meshDir=QFileInfo(m_assignmentsMeshPath).dir();
    QJsonObject assignments;
    for(auto it=m_submeshAssignments.begin();it!=m_submeshAssignments.end();++it){
        if(it.value().contains(QStringLiteral("::")) || it.value().startsWith(QStringLiteral("ba2://"))){
            assignments.insert(it.key(),it.value());
        } else {
            const QString relative=meshDir.relativeFilePath(it.value());
            assignments.insert(it.key(),relative.startsWith(QStringLiteral(".."))?it.value():relative);
        }
    }
    QJsonObject root;
    root.insert(QStringLiteral("schema"),QStringLiteral("FO4.PBRM.MaterialSet"));
    root.insert(QStringLiteral("version"),1);
    root.insert(QStringLiteral("assignments"),assignments);
    QSaveFile sidecar(sidecarPath);
    if(sidecar.open(QIODevice::WriteOnly)){
        const QByteArray payload=QJsonDocument(root).toJson(QJsonDocument::Indented);
        if(sidecar.write(payload)==payload.size()) sidecar.commit();
    }
}

void MaterialPreviewWidget::applySubmeshAssignments()
{
    QVector<QPair<QString,QString>> assignments;
    assignments.reserve(m_submeshAssignments.size());
    for(auto it=m_submeshAssignments.begin();it!=m_submeshAssignments.end();++it) {
        // If this submesh's assigned material is the one currently open in the editor,
        // omit it from static companions so live edits show up in real time on that submesh.
        if (!m_activeDocumentPath.isEmpty()
            && QDir::cleanPath(QDir::fromNativeSeparators(it.value())).compare(m_activeDocumentPath, Qt::CaseInsensitive) == 0) {
            continue;
        }
        assignments.append({it.key(),it.value()});
    }
    m_materialCanvas->setCompanionMaterials(assignments);
}

void MaterialPreviewWidget::showSubmeshMaterialsDialog()
{
    const auto& mesh=m_materialCanvas->mesh();
    if(mesh.submeshes.isEmpty())return;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Submesh Materials"));
    dialog.setMinimumWidth(560);
    auto* layout=new QVBoxLayout(&dialog);
    auto* info=new QLabel(tr("Assign a saved .pbrm material to each submesh. Unassigned submeshes use the material being edited (full fidelity); assigned submeshes render their material through the standard PBR path. Assignments are saved next to the mesh as %1.")
        .arg(QFileInfo(m_assignmentsMeshPath).fileName()+QStringLiteral(".pbrmset")),&dialog);
    info->setWordWrap(true);layout->addWidget(info);
    auto* grid=new QGridLayout;grid->setColumnStretch(1,1);layout->addLayout(grid);
    QVector<QLineEdit*> pathEdits;
    for(int i=0;i<mesh.submeshes.size();++i){
        const QString name=mesh.submeshes[i].name;
        grid->addWidget(new QLabel(name,&dialog),i,0);
        auto* pathEdit=new QLineEdit(m_submeshAssignments.value(name),&dialog);
        pathEdit->setPlaceholderText(tr("Edited material"));
        grid->addWidget(pathEdit,i,1);
        auto* browse=new QToolButton(&dialog);browse->setText(QStringLiteral("…"));
        connect(browse,&QToolButton::clicked,&dialog,[this,pathEdit]{
            const QString start=pathEdit->text().isEmpty()?QFileInfo(m_assignmentsMeshPath).path():QFileInfo(pathEdit->text()).path();
            const QString path=QFileDialog::getOpenFileName(pathEdit,tr("Choose Material"),start,tr("PBR Materials (*.pbrm)"));
            if(!path.isEmpty())pathEdit->setText(QDir::toNativeSeparators(path));
        });
        grid->addWidget(browse,i,2);
        auto* clear=new QToolButton(&dialog);clear->setText(tr("Clear"));
        connect(clear,&QToolButton::clicked,pathEdit,&QLineEdit::clear);
        grid->addWidget(clear,i,3);
        pathEdits.append(pathEdit);
    }
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    layout->addWidget(buttons);
    if(dialog.exec()!=QDialog::Accepted)return;
    m_submeshAssignments.clear();
    QStringList missing;
    for(int i=0;i<mesh.submeshes.size();++i){
        const QString path=pathEdits[i]->text().trimmed();
        if(path.isEmpty())continue;
        if(path.startsWith(QStringLiteral("ba2://"))){
            const QString body=path.mid(6);
            const int sep=body.indexOf(QLatin1Char('|'));
            if(sep<=0 || !TextureArchive::contains(body.left(sep),body.mid(sep+1))){
                missing<<tr("%1: %2").arg(mesh.submeshes[i].name,path);
                continue;
            }
            m_submeshAssignments.insert(mesh.submeshes[i].name,path);
            continue;
        }
        if(!QFileInfo::exists(path)){missing<<tr("%1: %2").arg(mesh.submeshes[i].name,path);continue;}
        m_submeshAssignments.insert(mesh.submeshes[i].name,path);
    }
    if(!missing.isEmpty())
        QMessageBox::warning(this,tr("Missing Materials"),tr("These assignments were skipped because the file does not exist:\n%1").arg(missing.join(QLatin1Char('\n'))));
    saveSubmeshAssignments();
    applySubmeshAssignments();
    rebuildSceneOutliner();
}

void MaterialPreviewWidget::applyLightingPreset(int index)
{
    struct Preset{double key,yaw,pitch,env,exposure;int temperature;bool fillOn;double fillInt,fillYaw,fillPitch;const char* fillHex;bool rimOn;double rimInt,rimYaw,rimPitch;const char* rimHex;};
    static const Preset values[]={
        {4.2,-35,40,0.45,0,5500, true, 1.5, 55, 20, "#DCE8FF", true, 2.5, 155, 35, "#FFF0DC"}, // Three-Point Studio
        {4,-35,45,1,0,5500,      false,1.5, 55, 20, "#DCE8FF", false,2.5, 155, 35, "#FFF0DC"}, // Studio
        {7,-45,55,.65,.25,6500,  false,1.5, 55, 20, "#DCE8FF", false,2.5, 155, 35, "#FFF0DC"}, // Direct Sun
        {1.4,-25,35,1.6,0,9000,  false,1.5, 55, 20, "#DCE8FF", false,2.5, 155, 35, "#FFF0DC"}, // Outdoor Shadow
        {2.1,25,25,.55,-.25,3200,false,1.5, 55, 20, "#DCE8FF", false,2.5, 155, 35, "#FFF0DC"}, // Interior
        {3.2,-30,40,.8,0,6500,   false,1.5, 55, 20, "#DCE8FF", false,2.5, 155, 35, "#FFF0DC"}, // Neutral Validation
        {6,155,35,.45,0,9000,    false,1.5, 55, 20, "#DCE8FF", false,2.5, 155, 35, "#FFF0DC"}, // Rim Backlight
        {3.5,0,75,1.1,0,5500,    false,1.5, 55, 20, "#DCE8FF", false,2.5, 155, 35, "#FFF0DC"}  // Overhead Softbox
    };
    const auto& p=values[std::clamp(index,0,int(std::size(values))-1)];m_applyingLightingPreset=true;m_deriveExrLightingPreferred=false;m_manualLightStored=false;
    QSignalBlocker deriveBlocker(m_deriveExrLighting),presetBlocker(m_lightingPreset),colorBlocker(m_keyColor),keyBlocker(m_keyIntensity),yawBlocker(m_keyYaw),pitchBlocker(m_keyPitch),environmentBlocker(m_environmentIntensity),exposureBlocker(m_exposure),temperatureBlocker(m_temperature);
    QSignalBlocker fb(m_fillEnabled),fib(m_fillIntensity),fcb(m_fillColor),fyb(m_fillYaw),fpb(m_fillPitch),rb(m_rimEnabled),rib(m_rimIntensity),rcb(m_rimColor),ryb(m_rimYaw),rpb(m_rimPitch);
    m_deriveExrLighting->setChecked(false);m_lightingPreset->setCurrentIndex(index);m_keyColor->setColor(temperatureColor(p.temperature));m_keyIntensity->setValue(p.key);m_keyYaw->setValue(p.yaw);m_keyPitch->setValue(p.pitch);m_environmentIntensity->setValue(p.env);m_exposure->setValue(p.exposure);
    m_fillEnabled->setChecked(p.fillOn);m_fillIntensity->setValue(p.fillInt);m_fillColor->setColor(QColor(QString::fromLatin1(p.fillHex)));m_fillYaw->setValue(p.fillYaw);m_fillPitch->setValue(p.fillPitch);
    m_rimEnabled->setChecked(p.rimOn);m_rimIntensity->setValue(p.rimInt);m_rimColor->setColor(QColor(QString::fromLatin1(p.rimHex)));m_rimYaw->setValue(p.rimYaw);m_rimPitch->setValue(p.rimPitch);
    m_fillIntensity->setEnabled(p.fillOn);m_fillColor->setEnabled(p.fillOn);m_fillYaw->setEnabled(p.fillOn);m_fillPitch->setEnabled(p.fillOn);
    m_rimIntensity->setEnabled(p.rimOn);m_rimColor->setEnabled(p.rimOn);m_rimYaw->setEnabled(p.rimOn);m_rimPitch->setEnabled(p.rimOn);
    const int tempIndex=m_temperature->findData(p.temperature);if(tempIndex>=0)m_temperature->setCurrentIndex(tempIndex);m_applyingLightingPreset=false;
    setDerivedLightingControls(false);m_materialCanvas->setDerivedEnvironmentShadow(false,0);
    m_materialCanvas->setLighting(float(m_keyIntensity->value()),m_keyColor->color(),float(m_keyYaw->value()),float(m_keyPitch->value()),float(m_environmentIntensity->value()),float(m_environmentYaw->value()),float(m_exposure->value()));
    m_materialCanvas->setExtraLights(p.fillOn,float(p.fillInt),m_fillColor->color(),float(p.fillYaw),float(p.fillPitch),
                                     p.rimOn,float(p.rimInt),m_rimColor->color(),float(p.rimYaw),float(p.rimPitch));
    savePreviewSettings();
}

void MaterialPreviewWidget::setDerivedLightingControls(bool derived)
{
    m_keyIntensity->setEnabled(!derived);m_temperature->setEnabled(!derived);m_keyColor->setEnabled(!derived);m_keyYaw->setEnabled(!derived);m_keyPitch->setEnabled(!derived);
    const QString explanation=derived?tr("The EXR environment is providing all the light, so the key is off and only its "
                                         "direction is taken from the map. Uncheck \"Derive lighting from EXR\" to use this instead."):QString();
    for(QWidget* control:{static_cast<QWidget*>(m_keyIntensity),static_cast<QWidget*>(m_temperature),static_cast<QWidget*>(m_keyColor),static_cast<QWidget*>(m_keyYaw),static_cast<QWidget*>(m_keyPitch)})control->setToolTip(explanation);
}

void MaterialPreviewWidget::captureManualLight()
{
    if(m_manualLightStored)return;
    m_manualKeyIntensity=m_keyIntensity->value();m_manualKeyYaw=m_keyYaw->value();m_manualKeyPitch=m_keyPitch->value();m_manualKeyColor=m_keyColor->color();m_manualTemperature=m_temperature->currentData().toInt();m_manualShadows=m_shadows->isChecked();m_manualLightStored=true;
}

void MaterialPreviewWidget::restoreManualLight()
{
    // Leaving derived mode has to happen whether or not there is a captured
    // rig to go back to. Bailing early when there was nothing stored — the case
    // for any session that opened straight into an EXR — left the key controls
    // disabled and the key still forced to zero, so turning derivation off
    // looked like it did nothing.
    m_applyingDerivedLight=true;
    {
        QSignalBlocker intensityBlocker(m_keyIntensity),yawBlocker(m_keyYaw),pitchBlocker(m_keyPitch),colorBlocker(m_keyColor),temperatureBlocker(m_temperature),shadowBlocker(m_shadows);
        if(m_manualLightStored){
            m_keyIntensity->setValue(m_manualKeyIntensity);m_keyYaw->setValue(m_manualKeyYaw);m_keyPitch->setValue(m_manualKeyPitch);m_keyColor->setColor(m_manualKeyColor);m_shadows->setChecked(m_manualShadows);
            const int temperatureIndex=m_temperature->findData(m_manualTemperature);m_temperature->setCurrentIndex(temperatureIndex);
        }
        // Derived mode parks the key at zero. Handing that back would make the
        // scene no brighter than it was, which reads as the toggle being dead.
        if(m_keyIntensity->value()<=0.0){
            m_keyIntensity->setValue(4);
            if(m_temperature->currentIndex()<0){
                const int neutral=m_temperature->findData(5500);
                if(neutral>=0)m_temperature->setCurrentIndex(neutral);
                m_keyColor->setColor(temperatureColor(5500));
            }
        }
    }
    m_manualLightStored=false;m_applyingDerivedLight=false;setDerivedLightingControls(false);m_materialCanvas->setDerivedEnvironmentShadow(false,0);
    m_materialCanvas->setLighting(float(m_keyIntensity->value()),m_keyColor->color(),float(m_keyYaw->value()),float(m_keyPitch->value()),float(m_environmentIntensity->value()),float(m_environmentYaw->value()),float(m_exposure->value()));m_materialCanvas->setShadows(m_shadows->isChecked(),float(m_shadowIntensity->value()));
}

void MaterialPreviewWidget::refreshDerivedEnvironmentLight(bool enableShadows)
{
    const bool wasActive=m_deriveExrLighting->isChecked();
    const PbrPreviewGL::EnvironmentLight light=m_materialCanvas->derivedEnvironmentLight(float(m_environmentYaw->value()));
    // An EXR carries its own lighting, so deriving from it is the DEFAULT while
    // one is loaded — adding an analytic key on top would double-count the sun
    // that is already in the map. It is not, however, a life sentence: this
    // used to force itself on and hold the checkbox permanently disabled, so
    // with an EXR loaded every key control was dead and nothing the user could
    // reach brought them back. The stored preference was written on every save
    // and then never read. Offer the choice whenever there is something to
    // derive FROM, and honour what was chosen.
    const bool active=light.valid&&m_deriveExrLightingPreferred;
    m_applyingDerivedLight=true;
    {
        QSignalBlocker deriveBlocker(m_deriveExrLighting);m_deriveExrLighting->setEnabled(light.valid);m_deriveExrLighting->setChecked(active);
        m_deriveExrLighting->setToolTip(light.valid
            ? tr("The EXR environment lights the scene by itself. Turn this off to light it with the "
                 "key light instead — the HDRI still provides ambient, so expect the sun to count twice.")
            : tr("Only an .exr environment carries lighting to derive. The current cubemap has none, "
                 "so the key light below is in charge."));
    }
    if(active){
        captureManualLight();
        QSignalBlocker intensityBlocker(m_keyIntensity),yawBlocker(m_keyYaw),pitchBlocker(m_keyPitch),colorBlocker(m_keyColor),temperatureBlocker(m_temperature),presetBlocker(m_lightingPreset),shadowBlocker(m_shadows),environmentBlocker(m_environmentIntensity);
        // The EXR is about to become the only light in the scene. If its
        // intensity is off, zeroing the key below leaves nothing lighting the
        // material — and the key control is disabled from here, so there is no
        // way back. Lift it to full rather than go dark.
        if(m_environmentIntensity->value()<=0.0)m_environmentIntensity->setValue(2.0);
        m_keyIntensity->setValue(0);m_keyYaw->setValue(light.yaw);m_keyPitch->setValue(light.pitch);m_keyColor->setColor(light.color);m_temperature->setCurrentIndex(-1);m_lightingPreset->setCurrentIndex(m_lightingPreset->count()-1);if(enableShadows)m_shadows->setChecked(true);
        const float directionalWeight=std::clamp((light.intensity-1.0f)/7.0f,.2f,.85f);
        if(!wasActive||enableShadows){
            setDerivedLightingControls(true);
            m_materialCanvas->setDerivedEnvironmentShadow(true,directionalWeight);
            m_materialCanvas->setShadows(m_shadows->isChecked(),float(m_shadowIntensity->value()));
        }
        m_materialCanvas->setLighting(0,m_keyColor->color(),float(m_keyYaw->value()),float(m_keyPitch->value()),float(m_environmentIntensity->value()),float(m_environmentYaw->value()),float(m_exposure->value()));
    }else if(wasActive)restoreManualLight();else{setDerivedLightingControls(false);m_materialCanvas->setDerivedEnvironmentShadow(false,0);}
    m_applyingDerivedLight=false;savePreviewSettings();
}

QColor MaterialPreviewWidget::temperatureColor(int kelvin) const
{
    const double t=std::clamp(kelvin,1000,40000)/100.0;double r,g,b;
    if(t<=66){r=255;g=99.4708025861*std::log(t)-161.1195681661;b=t<=19?0:138.5177312231*std::log(t-10)-305.0447927307;}
    else{r=329.698727446*std::pow(t-60,-.1332047592);g=288.1221695283*std::pow(t-60,-.0755148492);b=255;}
    return QColor(std::clamp(int(r),0,255),std::clamp(int(g),0,255),std::clamp(int(b),0,255));
}

void MaterialPreviewWidget::loadPreviewSettings()
{
    QSettings s;
    bool needsSave = false;
    if (s.value(QStringLiteral("Preview/settingsVersion"), 0).toInt() != 1) {
        s.beginGroup(QStringLiteral("Preview")); s.remove(QString()); s.endGroup();
        needsSave = true;
    }
    QSignalBlocker a(m_shape),b(m_projection),c(m_background),d(m_debug),e(m_ground),f(m_compare),gridBlocker(m_grid),h(m_planeOrientation),i(m_twoSided),j(m_allSubmeshes),k(m_uvSet),landscapeBlocker(m_landscapeLayer),aaBlocker(m_antiAliasing);
    QSignalBlocker l(m_keyIntensity),m(m_keyYaw),n(m_keyPitch),o(m_environmentIntensity),p(m_environmentYaw),q(m_exposure),r(m_temperature),shadowBlocker(m_shadows),shadowIntensityBlocker(m_shadowIntensity),deriveBlocker(m_deriveExrLighting),presetBlocker(m_lightingPreset);
    {
        int savedShape = std::clamp(s.value(QStringLiteral("Preview/shape"), 0).toInt(), 0, 4);
        if (savedShape == 4) savedShape = int(PbrPreviewGL::Shape::Cube); // migrated legacy BeveledCube
        const int idx = m_shape->findData(savedShape);
        m_shape->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    {
        QSignalBlocker bb(m_cubeBevel);
        m_cubeBevel->setValue(std::clamp(s.value(QStringLiteral("Preview/cubeBevel"), 0.0).toDouble(), 0.0, 1.0));
        m_materialCanvas->setCubeBevel(float(m_cubeBevel->value()));
        m_referenceCanvas->setCubeBevel(float(m_cubeBevel->value()));
    }
    m_planeOrientation->setCurrentIndex(std::clamp(s.value(QStringLiteral("Preview/planeOrientation"),0).toInt(),0,2));m_twoSided->setChecked(s.value(QStringLiteral("Preview/twoSided"),true).toBool());
    {
        QSignalBlocker sb(m_planeSubdivisions);
        const int subs = std::clamp(s.value(QStringLiteral("Preview/planeSubdivisions"), 16).toInt(), 1, 64);
        m_planeSubdivisions->setValue(subs);
        m_materialCanvas->setPlaneSubdivisions(subs);
        m_referenceCanvas->setPlaneSubdivisions(subs);
    }
    {
        QSignalBlocker we(m_windSimEnabled), ws(m_windSimStrength), wd(m_windSimDirection);
        const bool windOn = s.value(QStringLiteral("Preview/windSimEnabled"), false).toBool();
        const double windStr = std::clamp(s.value(QStringLiteral("Preview/windSimStrength"), 1.0).toDouble(), 0.0, 5.0);
        const double windDir = std::clamp(s.value(QStringLiteral("Preview/windSimDirection"), 0.0).toDouble(), -180.0, 180.0);
        m_windSimEnabled->setChecked(windOn);
        m_windSimStrength->setValue(windStr);
        m_windSimDirection->setValue(windDir);
        m_windSimStrength->setEnabled(windOn);
        m_windSimDirection->setEnabled(windOn);
        m_materialCanvas->setFoliageWindSimulation(windOn, float(windStr), float(windDir));
    }
    m_projection->setCurrentIndex(std::clamp(s.value(m_converterMode?QStringLiteral("Preview/convProjection")
        :QStringLiteral("Preview/projection"),0).toInt(),0,1));m_background->setCurrentIndex(std::clamp(s.value(QStringLiteral("Preview/background"),0).toInt(),0,4));const int debugIndex=m_debug->findData(std::clamp(s.value(m_converterMode?QStringLiteral("Preview/convDebug"):QStringLiteral("Preview/debug"),0).toInt(),0,24));m_debug->setCurrentIndex(debugIndex>=0?debugIndex:0);
    m_ground->setChecked(s.value(QStringLiteral("Preview/ground"),true).toBool());
    {
        QSignalBlocker gcb(m_groundColor);
        const QColor gc(s.value(QStringLiteral("Preview/groundColor"), QStringLiteral("#7f7f7f")).toString());
        m_groundColor->setColor(gc.isValid() ? gc : QColor(0x7f, 0x7f, 0x7f));
        m_groundColor->setEnabled(m_ground->isChecked());
        m_materialCanvas->setGroundColor(m_groundColor->color());
        m_referenceCanvas->setGroundColor(m_groundColor->color());
        if (m_groundScale) {
            QSignalBlocker gsb(m_groundScale);
            m_groundScale->setValue(std::clamp(s.value(QStringLiteral("Preview/groundScale"), 1.0).toDouble(), 0.25, 20.0));
            m_groundScale->setEnabled(m_ground->isChecked());
            m_materialCanvas->setGroundScale(float(m_groundScale->value()));
            m_referenceCanvas->setGroundScale(float(m_groundScale->value()));
        }
    }
    m_grid->setChecked(s.value(QStringLiteral("Preview/grid"),true).toBool());m_materialCanvas->setGridEnabled(m_grid->isChecked());m_referenceCanvas->setGridEnabled(m_grid->isChecked());{QSignalBlocker splitBlocker(m_debugSplit);m_debugSplit->setValue(m_converterMode?50.0:s.value(QStringLiteral("Preview/debugSplit"),0.0).toDouble());}m_materialCanvas->setDebugSplit(float(m_debugSplit->value())/100.0f);{QSignalBlocker leftBlocker(m_debugLeft);const int leftIndex=m_debugLeft->findData(std::clamp(s.value(m_converterMode?QStringLiteral("Preview/convDebugLeft"):QStringLiteral("Preview/debugLeft"),0).toInt(),0,24));m_debugLeft->setCurrentIndex(leftIndex>=0?leftIndex:0);}m_materialCanvas->setDebugViewLeft(static_cast<PbrPreviewGL::DebugView>(m_debugLeft->currentData().toInt()));{QSignalBlocker bloomBlocker(m_bloom),bloomStrengthBlocker(m_bloomStrength);m_bloom->setChecked(s.value(QStringLiteral("Preview/bloom"),true).toBool());m_bloomStrength->setValue(s.value(QStringLiteral("Preview/bloomStrength"),0.4).toDouble());}{QSignalBlocker glareBlocker(m_glare),glareFBlocker(m_glareFNumber);m_glare->setChecked(s.value(QStringLiteral("Preview/glare"),false).toBool());m_glareFNumber->setValue(s.value(QStringLiteral("Preview/glareFNumber"),8.0).toDouble());}m_bloomStrength->setEnabled(m_bloom->isChecked()&&!m_glare->isChecked());m_glare->setEnabled(m_bloom->isChecked());m_glareFNumber->setEnabled(m_bloom->isChecked()&&m_glare->isChecked());m_materialCanvas->setGlare(m_glare->isChecked(),float(m_glareFNumber->value()));m_referenceCanvas->setGlare(m_glare->isChecked(),float(m_glareFNumber->value()));m_materialCanvas->setBloom(m_bloom->isChecked(),float(m_bloomStrength->value()));m_referenceCanvas->setBloom(m_bloom->isChecked(),float(m_bloomStrength->value()));{QSignalBlocker tonemapBlocker(m_tonemap);m_tonemap->setCurrentIndex(std::clamp(s.value(QStringLiteral("Preview/tonemap"),4).toInt(),0,4));}m_materialCanvas->setTonemapOperator(m_tonemap->currentIndex());m_referenceCanvas->setTonemapOperator(m_tonemap->currentIndex());{QSignalBlocker ssaoBlocker(m_ssao),ssaoStrengthBlocker(m_ssaoStrength);m_ssao->setChecked(s.value(QStringLiteral("Preview/ssao"),true).toBool());m_ssaoStrength->setValue(s.value(QStringLiteral("Preview/ssaoStrength"),0.5).toDouble());}m_ssaoStrength->setEnabled(m_ssao->isChecked());m_materialCanvas->setSsao(m_ssao->isChecked(),float(m_ssaoStrength->value()));m_referenceCanvas->setSsao(m_ssao->isChecked(),float(m_ssaoStrength->value()));{QSignalBlocker pathTraceBlocker(m_pathTrace),traceDenoiseBlocker(m_traceDenoiser),bouncesBlocker(m_traceBouncesEdit),samplesBlocker(m_traceMaxSamplesEdit),fireflyBlocker(m_traceFireflyEdit);m_pathTrace->setChecked(s.value(QStringLiteral("Preview/pathTraced"),false).toBool());const int dMode=std::clamp(s.value(QStringLiteral("Preview/traceDenoiserMode"),0).toInt(),0,3);const int dIdx=m_traceDenoiser->findData(dMode);m_traceDenoiser->setCurrentIndex(dIdx>=0?dIdx:0);m_traceBouncesEdit->setValue(s.value(QStringLiteral("Preview/traceBounces"),4).toInt());m_traceMaxSamplesEdit->setValue(s.value(QStringLiteral("Preview/traceMaxSamples"),512).toInt());m_traceFireflyEdit->setValue(s.value(QStringLiteral("Preview/traceFireflyClamp"),20.0).toDouble());}m_materialCanvas->setPathTraced(m_pathTrace->isChecked());m_materialCanvas->setTraceDenoiserMode(m_traceDenoiser->currentData().toInt());m_materialCanvas->setPathTraceSettings(int(std::lround(m_traceBouncesEdit->value())),int(std::lround(m_traceMaxSamplesEdit->value())),float(m_traceFireflyEdit->value()));const bool ptOn=m_pathTrace->isChecked();m_traceDenoiser->setEnabled(ptOn);m_traceBouncesEdit->setEnabled(ptOn);m_traceMaxSamplesEdit->setEnabled(ptOn);m_traceFireflyEdit->setEnabled(ptOn);if(ptOn){m_viewA=QStringLiteral("pathtraced");}else{m_viewA=m_debug?m_debug->currentData():QVariant(int(PbrPreviewGL::DebugView::Shaded));}m_viewB=s.value(QStringLiteral("Preview/viewB"),int(PbrPreviewGL::DebugView::BaseColor));if(m_overlayViewBtn)m_overlayViewBtn->setText(viewModeLabel(m_viewA));m_materialCanvas->setSplitLabels(viewModeLabel(m_viewA),viewModeLabel(m_viewB));m_compare->setChecked(s.value(QStringLiteral("Preview/compare"),false).toBool());m_allSubmeshes->setChecked(s.value(QStringLiteral("Preview/allSubmeshes"),true).toBool());m_uvSet->setCurrentIndex(std::clamp(s.value(QStringLiteral("Preview/layers"),0).toInt(),0,3));m_landscapeLayer->setCurrentIndex(std::clamp(s.value(QStringLiteral("Preview/landscapeLayer"),0).toInt(),0,15));m_materialCanvas->setLandscapeLayer(m_landscapeLayer->currentIndex());
    const int aaIndex=m_antiAliasing->findData(s.value(QStringLiteral("Preview/antiAliasing"),4).toInt());m_antiAliasing->setCurrentIndex(aaIndex>=0?aaIndex:2);m_materialCanvas->setMsaaSamples(m_antiAliasing->currentData().toInt());
    {
        const auto restoreField=[&s](DragNumericEdit* field,const QString& key){QSignalBlocker blocker(field);field->setValue(s.value(key,0.0).toDouble());};
        restoreField(m_objectRotationX,QStringLiteral("Preview/objectRotationX"));restoreField(m_objectRotationY,QStringLiteral("Preview/objectRotationY"));restoreField(m_objectRotationZ,QStringLiteral("Preview/objectRotationZ"));
        restoreField(m_objectPositionX,QStringLiteral("Preview/objectPositionX"));restoreField(m_objectPositionY,QStringLiteral("Preview/objectPositionY"));restoreField(m_objectPositionZ,QStringLiteral("Preview/objectPositionZ"));
        m_materialCanvas->setObjectTransform(
            QVector3D(float(m_objectRotationX->value()),float(m_objectRotationY->value()),float(m_objectRotationZ->value())),
            QVector3D(float(m_objectPositionX->value()),float(m_objectPositionY->value()),float(m_objectPositionZ->value())));
    }
    m_keyIntensity->setValue(s.value(QStringLiteral("Preview/keyIntensity"),4).toDouble());m_keyYaw->setValue(s.value(QStringLiteral("Preview/keyYaw"),-35).toDouble());m_keyPitch->setValue(s.value(QStringLiteral("Preview/keyPitch"),45).toDouble());m_environmentIntensity->setValue(s.value(QStringLiteral("Preview/environmentIntensity"),2.0).toDouble());m_environmentYaw->setValue(s.value(QStringLiteral("Preview/environmentYaw"),0).toDouble());m_exposure->setValue(s.value(QStringLiteral("Preview/exposure"),0).toDouble());
    m_shadows->setChecked(s.value(QStringLiteral("Preview/shadows"),true).toBool());m_shadowIntensity->setValue(s.value(QStringLiteral("Preview/shadowIntensity"),.75).toDouble());m_shadowIntensity->setEnabled(m_shadows->isChecked());m_deriveExrLightingPreferred=s.value(QStringLiteral("Preview/deriveExrLighting"),true).toBool();m_lightingPreset->setCurrentIndex(m_lightingPreset->count()-1);
    // A rig with no light in it renders pure black and gives no hint why, and
    // once EXR lighting is derived the key control is disabled — so the state
    // cannot be undone from the panel it came from, and every later save
    // writes the darkness back. Treat a lightless restore as corrupt and take
    // the stock rig instead. Derived lighting counts as no key, because
    // refreshDerivedEnvironmentLight is about to zero it.
    if(m_environmentIntensity->value()<=0.0&&(m_deriveExrLightingPreferred||m_keyIntensity->value()<=0.0)){
        qWarning("Preview lighting: stored rig has neither key nor environment light; restoring defaults");
        m_keyIntensity->setValue(4);m_keyYaw->setValue(-35);m_keyPitch->setValue(45);m_environmentIntensity->setValue(2.0);
        needsSave = true;
    }
    const int temperature=m_temperature->findData(s.value(QStringLiteral("Preview/temperature"),5500).toInt());if(temperature>=0)m_temperature->setCurrentIndex(temperature);
    m_keyColor->setColor(QColor(s.value(QStringLiteral("Preview/keyColor"),temperatureColor(m_temperature->currentData().toInt()).name()).toString()));
    m_materialCanvas->setPlaneOptions(static_cast<PreviewMeshes::PlaneOrientation>(m_planeOrientation->currentIndex()),m_twoSided->isChecked());
    const auto restoredShape = static_cast<PbrPreviewGL::Shape>(m_shape->currentData().toInt());
    const QString deferredMeshPath = (restoredShape == PbrPreviewGL::Shape::Custom)
        ? s.value(QStringLiteral("Preview/customMesh"), s.value(QStringLiteral("Preview/customFbx"))).toString()
        : QString();
    if (restoredShape != PbrPreviewGL::Shape::Custom)
        m_materialCanvas->setShape(restoredShape);
    // After the shape restore, never before: flat view switches the shape to a
    // plane, and the line above would put the mesh straight back.
    // The converter opens flat — conversion work is judging maps against each
    // other, which is a 2D job. The author workspace still starts on the mesh.
    // Stored per mode, so choosing otherwise sticks.
    m_flatView->setChecked(s.value(m_converterMode?QStringLiteral("Preview/convFlatView")
                                                 :QStringLiteral("Preview/flatView"),
        m_converterMode).toBool());
    m_flatTiling->setChecked(s.value(QStringLiteral("Preview/flatTiling"),false).toBool());
    m_materialCanvas->setProjection(static_cast<PbrPreviewGL::Projection>(m_projection->currentIndex()));m_fov->setEnabled(m_projection->currentIndex()==0);
    {QSignalBlocker fb(m_fov),ub(m_uvTiling),bb(m_backgroundBlur),wb(m_wireframeOverlay);
     m_fov->setValue(s.value(QStringLiteral("Preview/fov"),45.0).toDouble());
     m_uvTiling->setValue(s.value(QStringLiteral("Preview/uvTiling"),1.0).toDouble());
     m_backgroundBlur->setValue(s.value(QStringLiteral("Preview/backgroundBlur"),0.0).toDouble());
     m_wireframeOverlay->setChecked(s.value(QStringLiteral("Preview/wireframeOverlay"),false).toBool());}
    m_backgroundBlur->setEnabled(m_background->currentIndex()==0);
    m_materialCanvas->setFov(float(m_fov->value()));m_referenceCanvas->setFov(float(m_fov->value()));
    m_materialCanvas->setUvTiling(float(m_uvTiling->value()));m_referenceCanvas->setUvTiling(float(m_uvTiling->value()));
    m_materialCanvas->setBackgroundBlur(float(m_backgroundBlur->value()));m_referenceCanvas->setBackgroundBlur(float(m_backgroundBlur->value()));
    m_materialCanvas->setWireframeOverlay(m_wireframeOverlay->isChecked());m_referenceCanvas->setWireframeOverlay(m_wireframeOverlay->isChecked());
    m_materialCanvas->setBackground(static_cast<PbrPreviewGL::Background>(m_background->currentIndex()));m_materialCanvas->setDebugView(static_cast<PbrPreviewGL::DebugView>(m_debug->currentData().toInt()));m_materialCanvas->setGroundEnabled(m_ground->isChecked());m_materialCanvas->setComparisonEnabled(m_compare->isChecked());m_materialCanvas->setUvSet(m_uvSet->currentIndex());
    {QSignalBlocker fb(m_fillEnabled),fib(m_fillIntensity),fcb(m_fillColor),fyb(m_fillYaw),fpb(m_fillPitch),rb(m_rimEnabled),rib(m_rimIntensity),rcb(m_rimColor),ryb(m_rimYaw),rpb(m_rimPitch);
     m_fillEnabled->setChecked(s.value(QStringLiteral("Preview/fillEnabled"),false).toBool());
     m_fillIntensity->setValue(s.value(QStringLiteral("Preview/fillIntensity"),1.5).toDouble());
     m_fillColor->setColor(QColor(s.value(QStringLiteral("Preview/fillColor"),QStringLiteral("#DCE8FF")).toString()));
     m_fillYaw->setValue(s.value(QStringLiteral("Preview/fillYaw"),55.0).toDouble());
     m_fillPitch->setValue(s.value(QStringLiteral("Preview/fillPitch"),20.0).toDouble());
     m_rimEnabled->setChecked(s.value(QStringLiteral("Preview/rimEnabled"),false).toBool());
     m_rimIntensity->setValue(s.value(QStringLiteral("Preview/rimIntensity"),2.5).toDouble());
     m_rimColor->setColor(QColor(s.value(QStringLiteral("Preview/rimColor"),QStringLiteral("#FFF0DC")).toString()));
     m_rimYaw->setValue(s.value(QStringLiteral("Preview/rimYaw"),155.0).toDouble());
     m_rimPitch->setValue(s.value(QStringLiteral("Preview/rimPitch"),35.0).toDouble());}
    {const bool fOn=m_fillEnabled->isChecked(), rOn=m_rimEnabled->isChecked();
     m_fillIntensity->setEnabled(fOn);m_fillColor->setEnabled(fOn);m_fillYaw->setEnabled(fOn);m_fillPitch->setEnabled(fOn);
     m_rimIntensity->setEnabled(rOn);m_rimColor->setEnabled(rOn);m_rimYaw->setEnabled(rOn);m_rimPitch->setEnabled(rOn);
     m_materialCanvas->setExtraLights(fOn,float(m_fillIntensity->value()),m_fillColor->color(),float(m_fillYaw->value()),float(m_fillPitch->value()),
                                      rOn,float(m_rimIntensity->value()),m_rimColor->color(),float(m_rimYaw->value()),float(m_rimPitch->value()));
     m_referenceCanvas->setExtraLights(fOn,float(m_fillIntensity->value()),m_fillColor->color(),float(m_fillYaw->value()),float(m_fillPitch->value()),
                                       rOn,float(m_rimIntensity->value()),m_rimColor->color(),float(m_rimYaw->value()),float(m_rimPitch->value()));}
    m_materialCanvas->setLighting(float(m_keyIntensity->value()),m_keyColor->color(),float(m_keyYaw->value()),float(m_keyPitch->value()),float(m_environmentIntensity->value()),float(m_environmentYaw->value()),float(m_exposure->value()));m_materialCanvas->setShadows(m_shadows->isChecked(),float(m_shadowIntensity->value()));
    if (needsSave) savePreviewSettings();
    // Defer heavy 3D startup loads (custom NIF mesh + submesh textures + EXR HDRI decode/prefilter)
    // until right after the main window is visible and interactive on screen.
    QTimer::singleShot(220, this, [this, deferredMeshPath] {
        const QString prof = qEnvironmentVariable("PBRM_STARTUP_PROFILE");
        QElapsedTimer et;
        if (!prof.isEmpty()) et.start();
        auto logP = [&](const char* phase) {
            if (prof.isEmpty()) return;
            QFile f(prof);
            if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                f.write(QStringLiteral("preview: %1 (+%2 ms)\n").arg(QLatin1String(phase)).arg(et.elapsed()).toUtf8());
        };
        if (!deferredMeshPath.isEmpty()) {
            QString error;
            if (!m_materialCanvas->loadCustomMesh(deferredMeshPath, &error)) {
                QSignalBlocker sb(m_shape);
                m_shape->setCurrentIndex(0);
                m_materialCanvas->setShape(PbrPreviewGL::Shape::Plane);
            }
            logP("loadCustomMesh");
        }
        reloadPreviewCubemaps();
        logP("reloadPreviewCubemaps");
        refreshMeshControls();
        logP("refreshMeshControls");
    });
}

MaterialPreviewWidget::~MaterialPreviewWidget()
{
    if (m_saveSettingsTimer && m_saveSettingsTimer->isActive()) {
        m_saveSettingsTimer->stop();
        writePreviewSettingsNow();
    }
}

void MaterialPreviewWidget::savePreviewSettings() const
{
    if (!m_saveSettingsTimer) {
        auto* self = const_cast<MaterialPreviewWidget*>(this);
        m_saveSettingsTimer = new QTimer(self);
        m_saveSettingsTimer->setSingleShot(true);
        QObject::connect(m_saveSettingsTimer, &QTimer::timeout, self, [self]{ self->writePreviewSettingsNow(); });
    }
    m_saveSettingsTimer->start(250);
}

void MaterialPreviewWidget::writePreviewSettingsNow() const
{
    const bool preserveManual=m_manualLightStored&&m_deriveExrLighting->isChecked();
    QSettings s;s.setValue(QStringLiteral("Preview/settingsVersion"),1);s.setValue(QStringLiteral("Preview/shape"),m_shape->currentData().toInt());s.setValue(QStringLiteral("Preview/cubeBevel"),m_cubeBevel->value());s.setValue(QStringLiteral("Preview/planeOrientation"),m_planeOrientation->currentIndex());s.setValue(QStringLiteral("Preview/twoSided"),m_twoSided->isChecked());s.setValue(m_converterMode?QStringLiteral("Preview/convProjection")
        :QStringLiteral("Preview/projection"),m_projection->currentIndex());s.setValue(QStringLiteral("Preview/background"),m_background->currentIndex());s.setValue(m_converterMode?QStringLiteral("Preview/convDebug"):QStringLiteral("Preview/debug"),m_debug->currentData());s.setValue(QStringLiteral("Preview/ground"),m_ground->isChecked());s.setValue(QStringLiteral("Preview/grid"),m_grid->isChecked());if(!m_converterMode)s.setValue(QStringLiteral("Preview/debugSplit"),m_debugSplit->value());s.setValue(QStringLiteral("Preview/viewB"),m_viewB);s.setValue(m_converterMode?QStringLiteral("Preview/convDebugLeft"):QStringLiteral("Preview/debugLeft"),m_debugLeft->currentData());s.setValue(QStringLiteral("Preview/bloom"),m_bloom->isChecked());s.setValue(QStringLiteral("Preview/bloomStrength"),m_bloomStrength->value());s.setValue(QStringLiteral("Preview/glare"),m_glare->isChecked());s.setValue(QStringLiteral("Preview/glareFNumber"),m_glareFNumber->value());s.setValue(QStringLiteral("Preview/tonemap"),m_tonemap->currentIndex());s.setValue(QStringLiteral("Preview/ssao"),m_ssao->isChecked());s.setValue(QStringLiteral("Preview/ssaoStrength"),m_ssaoStrength->value());s.setValue(QStringLiteral("Preview/pathTraced"),m_pathTrace->isChecked());s.setValue(QStringLiteral("Preview/traceDenoiserMode"),m_traceDenoiser->currentData().toInt());s.setValue(QStringLiteral("Preview/traceBounces"),int(std::lround(m_traceBouncesEdit->value())));s.setValue(QStringLiteral("Preview/traceMaxSamples"),int(std::lround(m_traceMaxSamplesEdit->value())));s.setValue(QStringLiteral("Preview/traceFireflyClamp"),m_traceFireflyEdit->value());s.setValue(QStringLiteral("Preview/compare"),m_compare->isChecked());s.setValue(QStringLiteral("Preview/allSubmeshes"),m_allSubmeshes->isChecked());s.setValue(QStringLiteral("Preview/layers"),m_uvSet->currentIndex());s.setValue(QStringLiteral("Preview/landscapeLayer"),m_landscapeLayer->currentIndex());s.setValue(QStringLiteral("Preview/antiAliasing"),m_antiAliasing->currentData());s.setValue(m_converterMode?QStringLiteral("Preview/convFlatView"):QStringLiteral("Preview/flatView"),m_flatView->isChecked());s.setValue(QStringLiteral("Preview/flatTiling"),m_flatTiling->isChecked());s.setValue(QStringLiteral("Preview/objectRotationX"),m_objectRotationX->value());s.setValue(QStringLiteral("Preview/objectRotationY"),m_objectRotationY->value());s.setValue(QStringLiteral("Preview/objectRotationZ"),m_objectRotationZ->value());s.setValue(QStringLiteral("Preview/objectPositionX"),m_objectPositionX->value());s.setValue(QStringLiteral("Preview/objectPositionY"),m_objectPositionY->value());s.setValue(QStringLiteral("Preview/objectPositionZ"),m_objectPositionZ->value());s.setValue(QStringLiteral("Preview/keyIntensity"),preserveManual?m_manualKeyIntensity:m_keyIntensity->value());s.setValue(QStringLiteral("Preview/keyYaw"),preserveManual?m_manualKeyYaw:m_keyYaw->value());s.setValue(QStringLiteral("Preview/keyPitch"),preserveManual?m_manualKeyPitch:m_keyPitch->value());s.setValue(QStringLiteral("Preview/temperature"),preserveManual?m_manualTemperature:m_temperature->currentData());s.setValue(QStringLiteral("Preview/keyColor"),(preserveManual?m_manualKeyColor:m_keyColor->color()).name());s.setValue(QStringLiteral("Preview/shadows"),preserveManual?m_manualShadows:m_shadows->isChecked());s.setValue(QStringLiteral("Preview/shadowIntensity"),m_shadowIntensity->value());s.setValue(QStringLiteral("Preview/environmentIntensity"),m_environmentIntensity->value());s.setValue(QStringLiteral("Preview/environmentYaw"),m_environmentYaw->value());s.setValue(QStringLiteral("Preview/exposure"),m_exposure->value());s.setValue(QStringLiteral("Preview/deriveExrLighting"),m_deriveExrLightingPreferred);
    s.setValue(QStringLiteral("Preview/fov"),m_fov->value());
    s.setValue(QStringLiteral("Preview/groundColor"),m_groundColor->color().name());
    if (m_groundScale) s.setValue(QStringLiteral("Preview/groundScale"),m_groundScale->value());
    s.setValue(QStringLiteral("Preview/uvTiling"),m_uvTiling->value());
    s.setValue(QStringLiteral("Preview/backgroundBlur"),m_backgroundBlur->value());
    s.setValue(QStringLiteral("Preview/wireframeOverlay"),m_wireframeOverlay->isChecked());
    s.setValue(QStringLiteral("Preview/fillEnabled"),m_fillEnabled->isChecked());
    s.setValue(QStringLiteral("Preview/fillIntensity"),m_fillIntensity->value());
    s.setValue(QStringLiteral("Preview/fillColor"),m_fillColor->color().name());
    s.setValue(QStringLiteral("Preview/fillYaw"),m_fillYaw->value());
    s.setValue(QStringLiteral("Preview/fillPitch"),m_fillPitch->value());
    s.setValue(QStringLiteral("Preview/rimEnabled"),m_rimEnabled->isChecked());
    s.setValue(QStringLiteral("Preview/rimIntensity"),m_rimIntensity->value());
    s.setValue(QStringLiteral("Preview/rimColor"),m_rimColor->color().name());
    s.setValue(QStringLiteral("Preview/rimYaw"),m_rimYaw->value());
    s.setValue(QStringLiteral("Preview/planeSubdivisions"),int(std::lround(m_planeSubdivisions->value())));
    s.setValue(QStringLiteral("Preview/windSimEnabled"),m_windSimEnabled->isChecked());
    s.setValue(QStringLiteral("Preview/windSimStrength"),m_windSimStrength->value());
    s.setValue(QStringLiteral("Preview/windSimDirection"),m_windSimDirection->value());
    s.setValue(QStringLiteral("Preview/rimPitch"),m_rimPitch->value());
}

void MaterialPreviewWidget::reloadPreviewCubemaps()
{
    QSettings s(PreviewEnvironmentSettings::filePath(),QSettings::IniFormat);
    PreviewEnvironmentSettings::migrateLegacy(s);
    PreviewEnvironmentSettings::seedBundledEnvironments(s);
    const QString bundledDefault=PreviewEnvironmentSettings::defaultEnvironmentPath();
    QString defaultPath=s.value(QStringLiteral("PreviewCubemaps/defaultPath"),bundledDefault).toString();
    if((defaultPath.compare(QLatin1String("Shared/Cubemaps/mipblur_DefaultOutside1.dds"),Qt::CaseInsensitive)==0
        || (QFileInfo(defaultPath).isAbsolute() && !QFile::exists(defaultPath)))
       && QFile::exists(bundledDefault))
        defaultPath=bundledDefault;
    QString active=s.value(QStringLiteral("PreviewCubemaps/activePath"),defaultPath).toString();
    if(QFileInfo(active).isAbsolute() && !QFile::exists(active))
        active=defaultPath;
    const QStringList names=s.value(QStringLiteral("PreviewCubemaps/names")).toStringList();
    const QStringList paths=s.value(QStringLiteral("PreviewCubemaps/paths")).toStringList();
    QSignalBlocker blocker(m_cubemap);m_cubemap->clear();
    QSet<QString> seenPaths;
    auto addUnique = [&](const QString& label, const QString& rawPath) {
        const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(rawPath));
        const QString key = clean.toLower();
        if (clean.isEmpty() || seenPaths.contains(key)) return;
        seenPaths.insert(key);
        m_cubemap->addItem(label, clean);
    };
    if (!defaultPath.trimmed().isEmpty())
        addUnique(tr("Default - %1").arg(PreviewEnvironmentSettings::cleanEnvironmentLabel(defaultPath)), defaultPath);
    for(int i=0;i<qMin(names.size(),paths.size());++i) addUnique(names[i], paths[i]);
    const QStringList envFolders = s.value(QStringLiteral("PreviewCubemaps/folders")).toStringList();
    for (const QString& folder : envFolders) {
        if (!QDir(folder).exists()) continue;
        QStringList found;
        QDirIterator it(folder, {QStringLiteral("*.exr"), QStringLiteral("*.hdr"), QStringLiteral("*.dds")},
                        QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) found.append(it.next());
        found.sort(Qt::CaseInsensitive);
        for (const QString& full : found)
            addUnique(PreviewEnvironmentSettings::cleanEnvironmentLabel(full), full);
    }
    const QString activeNorm = QDir::cleanPath(QDir::fromNativeSeparators(active)).toLower();
    int index = -1;
    for (int i = 0; i < m_cubemap->count(); ++i) {
        if (m_cubemap->itemData(i).toString().toLower() == activeNorm) { index = i; break; }
    }
    if(index<0)index=0;
    m_cubemap->setCurrentIndex(index);m_materialCanvas->setEnvironmentCubemap(m_cubemap->currentData().toString(),m_textureRoot);refreshDerivedEnvironmentLight(true);
}

void MaterialPreviewWidget::dragEnterEvent(QDragEnterEvent* event)
{
    if (!event->mimeData()->hasUrls()) return;
    for (const QUrl& u : event->mimeData()->urls()) {
        if (!u.isLocalFile()) continue;
        const QString f = u.toLocalFile();
        if (PreviewMeshes::isSupportedMeshExtension(f)
            || f.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".hdr"), Qt::CaseInsensitive)) {
            event->acceptProposedAction();
            return;
        }
    }
}

void MaterialPreviewWidget::dropEvent(QDropEvent* event)
{
    for (const QUrl& u : event->mimeData()->urls()) {
        if (!u.isLocalFile()) continue;
        const QString path = u.toLocalFile();
        if (PreviewMeshes::isSupportedMeshExtension(path)) {
            if (importMeshFile(path, true))
                event->acceptProposedAction();
            return;
        }
        if (path.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)
            || path.endsWith(QStringLiteral(".hdr"), Qt::CaseInsensitive)) {
            const QString native = QDir::toNativeSeparators(path);
            QSettings s(PreviewEnvironmentSettings::filePath(), QSettings::IniFormat);
            PreviewEnvironmentSettings::migrateLegacy(s);
            QStringList names = s.value(QStringLiteral("PreviewCubemaps/names")).toStringList();
            QStringList paths = s.value(QStringLiteral("PreviewCubemaps/paths")).toStringList();
            if (!paths.contains(native, Qt::CaseInsensitive)) {
                names.append(QFileInfo(path).completeBaseName());
                paths.append(native);
                s.setValue(QStringLiteral("PreviewCubemaps/names"), names);
                s.setValue(QStringLiteral("PreviewCubemaps/paths"), paths);
            }
            s.setValue(QStringLiteral("PreviewCubemaps/activePath"), native);
            s.sync();
            reloadPreviewCubemaps();
            event->acceptProposedAction();
            return;
        }
    }
}

void MaterialPreviewWidget::setRenderMode(PbrPreviewGL::DebugView view)
{
    const int index=m_debug->findData(int(view));
    if(index<0){m_materialCanvas->setDebugView(view);return;} // node output has no combo row
    QSignalBlocker blocker(m_debug);
    m_debug->setCurrentIndex(index);
    m_materialCanvas->setDebugView(view);
}

void MaterialPreviewWidget::setRenderModeLeft(PbrPreviewGL::DebugView view)
{
    const int index=m_debugLeft->findData(int(view));
    if(index<0){m_materialCanvas->setDebugViewLeft(view);return;}
    QSignalBlocker blocker(m_debugLeft);
    m_debugLeft->setCurrentIndex(index);
    m_materialCanvas->setDebugViewLeft(view);
}

void MaterialPreviewWidget::setTextureRoot(const QString& root)
{
    const QString cleanNew = QDir::cleanPath(QDir::fromNativeSeparators(root));
    const QString cleanOld = QDir::cleanPath(QDir::fromNativeSeparators(m_textureRoot));
    if (cleanNew.compare(cleanOld, Qt::CaseInsensitive) == 0) return;
    m_textureRoot = root;
    // Only reload preview cubemaps if no environment is loaded yet or the active cubemap is relative (mod-local).
    const QString curEnv = m_cubemap ? m_cubemap->currentData().toString() : QString();
    if (curEnv.isEmpty() || (!curEnv.startsWith(QLatin1String(":/")) && !QFileInfo(curEnv).isAbsolute()))
        reloadPreviewCubemaps();
}
void MaterialPreviewWidget::previewSlotInput(const QString& descriptor)
{
    const QStringList parts = descriptor.split(QLatin1Char('|'));
    if (parts.size() < 5) return;
    const QString& slotKey = parts[0];
    const QString& swapKey = parts[1];
    const QString& paramName = parts[2];
    const bool isColor = (parts[3] == QLatin1String("1"));
    const QString& defVal = parts[4];

    const int layerIdx = m_uvSet ? m_uvSet->currentIndex() : 0;
    const QString uvSet = (layerIdx == 1) ? QStringLiteral("UV1")
        : (layerIdx == 2 ? QStringLiteral("UV2") : QStringLiteral("UV0"));
    QString resolvedSlotKey = slotKey;
    if (layerIdx == 1 && resolvedSlotKey.startsWith(QLatin1String("primary")))
        resolvedSlotKey.replace(0, 7, QStringLiteral("secondary"));
    else if (layerIdx == 2 && resolvedSlotKey.startsWith(QLatin1String("primary")))
        resolvedSlotKey.replace(0, 7, QStringLiteral("tertiary"));
    const Pbr::TextureSlotState state = m_document.textureSlot(uvSet, resolvedSlotKey);
    QImage img;
    QString path;
    QString channelHint;
    const QJsonObject linkObj = state.values.value(QStringLiteral("link_") + paramName).toObject();
    if (!linkObj.isEmpty()) {
        path = linkObj.value(QStringLiteral("path")).toString().trimmed();
        channelHint = linkObj.value(QStringLiteral("swizzle")).toString().trimmed().toUpper();
    }
    if (path.isEmpty() && !swapKey.isEmpty()) {
        const QJsonObject swObj = state.values.value(swapKey).toObject();
        path = swObj.value(QStringLiteral("path")).toString().trimmed();
        const QJsonValue chVal = swObj.value(QStringLiteral("channel"));
        if (chVal.isDouble()) {
            static const char kIdx[4] = {'R', 'G', 'B', 'A'};
            channelHint = QString(QLatin1Char(kIdx[qBound(0, chVal.toInt(0), 3)]));
        } else {
            channelHint = chVal.toString().trimmed().toUpper();
        }
    }
    if (path.isEmpty()) {
        path = state.path.trimmed();
    }
    if (!path.isEmpty()) {
        img = TextureCache::image(path, m_textureRoot);
        if (!img.isNull() && !isColor && channelHint.size() == 1) {
            const char ch = channelHint.at(0).toLatin1();
            int chIdx = 0;
            if (ch == 'G') chIdx = 1;
            else if (ch == 'B') chIdx = 2;
            else if (ch == 'A') chIdx = 3;
            const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);
            QImage gray(rgba.width(), rgba.height(), QImage::Format_RGBA8888);
            for (int y = 0; y < rgba.height(); ++y) {
                const uchar* src = rgba.constScanLine(y);
                uchar* dst = gray.scanLine(y);
                for (int x = 0; x < rgba.width(); ++x) {
                    const uchar v = src[x * 4 + chIdx];
                    dst[x * 4 + 0] = v;
                    dst[x * 4 + 1] = v;
                    dst[x * 4 + 2] = v;
                    dst[x * 4 + 3] = 255;
                }
            }
            img = std::move(gray);
        }
    }
    if (img.isNull()) {
        img = QImage(4, 4, QImage::Format_RGBA8888);
        if (isColor) {
            QColor c(state.values.value(paramName).toString(defVal));
            if (!c.isValid()) c = QColor(defVal);
            img.fill(c);
        } else {
            const double v = std::clamp(state.values.value(paramName).toDouble(defVal.toDouble()), 0.0, 1.0);
            const int g = qRound(v * 255.0);
            img.fill(QColor(g, g, g));
        }
    }
    m_materialCanvas->setNodeOutputImage(img);
    m_textureName = paramName;
    m_textureColor = QColor(120, 136, 168);
    m_textureError.clear();
    m_textureImage = img;
    m_title->setText(paramName + tr(" - Texture Preview"));
    m_textureCanvas->showTexture(paramName, img, m_textureColor, QStringLiteral("RGBA"), QString());
    m_stack->setCurrentWidget(m_textureCanvas);
    m_controls->hide();
    m_buttonHost->show();
    rebuildChannelButtons(isColor ? QStringList{QStringLiteral("RGB")} : QStringList{QStringLiteral("R")});
}

void MaterialPreviewWidget::refreshCustomViewPickerEntries()
{
    m_customViewEntries.clear();
    const QJsonObject uv0 = m_document.textureSet(QStringLiteral("UV0"));
    for (auto it = uv0.constBegin(); it != uv0.constEnd(); ++it) {
        if (!it.key().startsWith(QLatin1String("primaryCustom_"))) continue;
        const QString rawName = it.key().mid(14);
        const QJsonObject vals = it.value().toObject().value(QStringLiteral("values")).toObject();
        const QString ct = vals.value(QStringLiteral("custom_type")).toString(QStringLiteral("Scalar"));
        const bool isNorm = ct.contains(QLatin1String("Normal"), Qt::CaseInsensitive);
        const bool isCol = isNorm || ct.contains(QLatin1String("Color"), Qt::CaseInsensitive);
        const QString defV = isNorm ? QStringLiteral("#8080FF")
            : (isCol ? QStringLiteral("#FFFFFF") : QStringLiteral("1.0"));
        const QString desc = QStringLiteral("slot:%1||custom_%2|%3|%4")
            .arg(it.key(), rawName, isCol ? QStringLiteral("1") : QStringLiteral("0"), defV);
        m_customViewEntries.append({tr("Custom: %1").arg(rawName), desc});
    }
    if (m_overlayViewPopup && m_overlayViewPopup->isVisible())
        rebuildOverlayViewList();
    if (m_viewA.typeId() == QMetaType::QString
        && m_viewA.toString().startsWith(QLatin1String("slot:"))) {
        previewSlotInput(m_viewA.toString().mid(5));
    }
}

void MaterialPreviewWidget::setMaterial(const Pbr::MaterialDocument& document){
    m_document=document;
    const QString normDoc = document.fileName().isEmpty() ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(document.fileName()));
    const bool activePathChanged = (normDoc.compare(m_activeDocumentPath, Qt::CaseInsensitive) != 0);
    if (activePathChanged) m_activeDocumentPath = normDoc;
    const bool landscape=document.shaderMode()==Pbr::ShaderMode::LandscapeSurface;
    m_landscapeLayerLabel->setVisible(landscape);m_landscapeLayer->setVisible(landscape);
    m_uvSetLabel->setVisible(!landscape);m_uvSet->setVisible(!landscape);
    m_materialCanvas->setMaterial(m_document,m_textureRoot);
    if (activePathChanged && !m_submeshAssignments.isEmpty()) applySubmeshAssignments();
    rebuildStateControls();refreshCustomViewPickerEntries();
    if(m_stack->currentWidget()==m_previewContainer)showFullMaterial();
}

void MaterialPreviewWidget::rebuildStateControls()
{
    // v5: the simulator runs the active runtime definitions (built-in defaults
    // or a user-loaded definitions JSON), never material-authored states.
    const QVector<Pbr::SurfaceStateSpec> resolved=Pbr::activeSurfaceStateDefinitions();
    // Preserve simulated amounts across material edits by state name.
    QHash<QString,double> previous;
    for(int i=0;i<m_resolvedStates.size()&&i<m_stateFields.size();++i)
        previous.insert(m_resolvedStates[i].name,m_stateFields[i]->value());
    m_resolvedStates=resolved;
    auto* form=static_cast<QFormLayout*>(m_stateRows->layout());
    while(form->rowCount()>0)form->removeRow(0);
    m_stateFields.clear();
    const bool manual=m_weatherSim->currentIndex()==0;
    for(const auto& state:m_resolvedStates){
        auto* field=new DragNumericEdit(m_stateRows);
        field->setRange(0,1);field->setSingleStep(.005);field->setDecimals(3);field->setDragSensitivity(.004);
        field->setValue(previous.value(state.name,0.0));
        QStringList tags;
        if(state.tagLiquid)tags<<tr("liquid");if(state.tagParticulate)tags<<tr("particulate");if(state.tagFrozen)tags<<tr("frozen");
        if(state.tagThermal)tags<<tr("thermal");if(state.tagViscous)tags<<tr("viscous");
        field->setToolTip(tags.isEmpty()?tr("Untagged state; ignores the interaction physics."):tr("Tags: %1.").arg(tags.join(QStringLiteral(", "))));
        field->setEnabled(manual);
        connect(field,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this](double){applyStateAmounts();});
        form->addRow(state.name,field);
        m_stateFields.append(field);
    }
    applyStateAmounts();
}

void MaterialPreviewWidget::applyStateAmounts()
{
    QVector<float> raw;
    raw.reserve(m_stateFields.size());
    for(DragNumericEdit* field:m_stateFields)raw.append(float(field->value()));
    m_materialCanvas->setSurfaceStateAmounts(Pbr::surfaceStateInteractions(m_resolvedStates,raw));
}

void MaterialPreviewWidget::tickWeatherSimulation()
{
    // Looping 30 s event: build up, hold, then decay. The envelope is the
    // exposure target; each state's amount chases it at its own authored
    // gain/dry rate, so cloth soaks fast and stays damp long after the storm.
    m_weatherClock+=.1;
    const double phase=std::fmod(m_weatherClock,30.0)/30.0;
    const double buildUp=std::clamp(phase/.35,0.0,1.0);
    const double decay=std::clamp((1.0-phase)/.35,0.0,1.0);
    const double envelope=std::min(buildUp,decay);
    const int mode=m_weatherSim->currentIndex();
    for(int i=0;i<m_resolvedStates.size()&&i<m_stateFields.size();++i){
        const auto& state=m_resolvedStates[i];
        double target=0;
        if(mode==1&&state.tagLiquid&&!state.tagViscous)target=envelope;
        else if(mode==2&&state.tagParticulate)target=envelope;
        else if(mode==3){if(state.tagFrozen)target=envelope;else if(state.tagLiquid&&!state.tagViscous)target=envelope*.25;}
        else if(mode==4&&state.tagThermal)target=envelope;
        const double current=m_stateFields[i]->value();
        const double rate=target>current?state.gainRate:state.dryRate;
        const double next=current+(target-current)*std::min(1.0,rate*1.2*.1);
        QSignalBlocker blocker(m_stateFields[i]);
        m_stateFields[i]->setValue(next);
    }
    applyStateAmounts();
}

void MaterialPreviewWidget::inspectTexture(const QString& name,const QString& path,const QStringList& channels,const QColor& color)
{
    m_textureName=name;m_textureColor=color;m_textureError.clear();m_textureImage=TextureImage::load(path,m_textureRoot,&m_textureError);
    m_title->setText(name+tr(" - Texture Preview"));m_textureCanvas->showTexture(name,m_textureImage,color,QStringLiteral("RGBA"),m_textureError);m_stack->setCurrentWidget(m_textureCanvas);m_controls->hide();m_buttonHost->show();rebuildChannelButtons(channels);
}

void MaterialPreviewWidget::showFullMaterial()
{
    const int layerIndex=m_uvSet->currentIndex();const QString layer=layerIndex==1?tr("Secondary (UV1)"):(layerIndex==2?tr("Tertiary (UV2)"):(layerIndex==3?tr("Combined (All Layers)"):tr("Primary (UV0)")));
    m_title->setText(tr("Material Preview - %1").arg(layer));
    m_stack->setCurrentWidget(m_previewContainer);m_controls->show();
    while(QLayoutItem* item=m_buttons->takeAt(0)){delete item->widget();delete item;}m_buttonHost->hide();
}

void MaterialPreviewWidget::rebuildChannelButtons(const QStringList& channels)
{
    while(QLayoutItem* item=m_buttons->takeAt(0)){delete item->widget();delete item;}
    QStringList names{QStringLiteral("RGBA")};names.append(channels);
    for(const QString& channel:names){
        auto* button=new QToolButton(m_buttonHost);
        button->setText(channel);
        button->setCheckable(true);
        button->setAutoExclusive(true);
        button->setChecked(channel==QStringLiteral("RGBA"));
        button->setFixedHeight(26);
        connect(button,&QToolButton::clicked,this,[this,channel]{m_textureCanvas->showTexture(m_textureName,m_textureImage,m_textureColor,channel,m_textureError);});
        m_buttons->addWidget(button);
    }
    m_buttons->addStretch();
    auto* ret=new QToolButton(m_buttonHost);
    ret->setText(tr("Return"));
    ret->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    ret->setFixedHeight(26);
    {
        QPixmap pm(28, 28);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(0xE2, 0xE5, 0xEB), 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        // Crisp return arrow (left-pointing arrowhead + curved return tail)
        p.drawLine(QPointF(3.5, 6.0), QPointF(6.5, 3.2));
        p.drawLine(QPointF(3.5, 6.0), QPointF(6.5, 8.8));
        QPainterPath path;
        path.moveTo(4.0, 6.0);
        path.lineTo(9.2, 6.0);
        path.cubicTo(11.6, 6.0, 11.6, 10.8, 9.2, 10.8);
        path.lineTo(5.2, 10.8);
        p.drawPath(path);
        ret->setIcon(QIcon(pm));
        ret->setIconSize(QSize(14, 14));
    }
    ret->setToolTip(tr("Return to the material viewport."));
    connect(ret,&QToolButton::clicked,this,&MaterialPreviewWidget::showFullMaterial);
    m_buttons->addWidget(ret);
}
