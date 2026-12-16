#include "openpbrinputcard.h"

#include "colorpicker.h"
#include "disclosureicon.h"
#include "dragnumericedit.h"
#include "texturecache.h"
#include "textureimage.h"
#include "texturepacker.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QPointer>
#include <QThreadPool>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>
#include <functional>

namespace {

class ThumbPreviewButton final : public QToolButton {
public:
    explicit ThumbPreviewButton(QWidget* parent = nullptr) : QToolButton(parent) {
        m_clickTimer.setSingleShot(true);
        connect(&m_clickTimer, &QTimer::timeout, this, [this] {
            if (onSingleClick) onSingleClick();
        });
    }
    std::function<void()> onSingleClick;
    std::function<void()> onDoubleClick;
protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && m_clickTimer.isActive()) {
            // Second press of a double-click: cancel pending single-click immediately
            m_clickTimer.stop();
        }
        QToolButton::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && rect().contains(event->pos())) {
            if (m_ignoreNextRelease) {
                m_ignoreNextRelease = false;
                QToolButton::mouseReleaseEvent(event);
                return;
            }
            m_clickTimer.start(std::min(240, QApplication::doubleClickInterval()));
        }
        QToolButton::mouseReleaseEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            m_clickTimer.stop();
            m_ignoreNextRelease = true;
            if (onDoubleClick) onDoubleClick();
            event->accept();
            return;
        }
        QToolButton::mouseDoubleClickEvent(event);
    }
private:
    QTimer m_clickTimer;
    bool m_ignoreNextRelease = false;
};

QIcon makeGearIcon(const QColor& color)
{
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.translate(8.0, 8.0);

    // 8 gear teeth
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    for (int i = 0; i < 8; ++i) {
        p.save();
        p.rotate(i * 45.0);
        p.drawRoundedRect(QRectF(-1.2, -6.2, 2.4, 2.2), 0.5, 0.5);
        p.restore();
    }
    // Outer ring
    p.setPen(QPen(color, 1.9));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(0.0, 0.0), 3.6, 3.6);
    return QIcon(pm);
}

QIcon makeLinkIcon(const QColor& color)
{
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.translate(8.0, 8.0);
    p.rotate(-45.0);
    QPen pen(color, 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(-6.8, -2.7, 6.2, 5.4), 2.6, 2.6);
    p.drawRoundedRect(QRectF(0.6, -2.7, 6.2, 5.4), 2.6, 2.6);
    p.drawLine(QPointF(-2.0, 0.0), QPointF(2.0, 0.0));
    return QIcon(pm);
}

QIcon makeSparkleIcon(const QColor& color)
{
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(color);

    auto drawStar = [&](double cx, double cy, double rOuter, double rInner) {
        QPainterPath path;
        for (int i = 0; i < 8; ++i) {
            const double ang = i * (3.14159265358979323846 / 4.0) - (3.14159265358979323846 / 2.0);
            const double r = (i % 2 == 0) ? rOuter : rInner;
            const QPointF pt(cx + std::cos(ang) * r, cy + std::sin(ang) * r);
            if (i == 0) path.moveTo(pt);
            else path.lineTo(pt);
        }
        path.closeSubpath();
        p.drawPath(path);
    };
    drawStar(6.8, 8.6, 5.6, 1.55);
    drawStar(12.6, 3.8, 2.6, 0.75);
    return QIcon(pm);
}

QString computeRelativeTexturePath(const QString& absPath)
{
    const QString norm = QDir::fromNativeSeparators(absPath.trimmed());
    if (norm.isEmpty()) return QString();
    const int tIdx = norm.indexOf(QStringLiteral("/Textures/"), 0, Qt::CaseInsensitive);
    if (tIdx >= 0) return norm.mid(tIdx + 10);
    return QFileInfo(norm).fileName();
}

QString detectPackedDdsSwizzle(const QString& ddsPath, const QString& paramName,
                               bool isNormal, bool isColor, bool* matchedToken = nullptr)
{
    if (matchedToken) *matchedToken = false;
    static const char kChChars[4] = {'r', 'g', 'b', 'a'};
    const QString base = QFileInfo(ddsPath).completeBaseName().toLower();
    const QString myTok = TexturePacker::parameterToken(paramName).toLower();
    const QStringList parts = base.split(QLatin1Char('_'), Qt::SkipEmptyParts);
    auto tokenWidth = [](const QString& t) -> int {
        if (t == QLatin1String("bc") || t == QLatin1String("ec") || t == QLatin1String("ssc")
            || t == QLatin1String("sc") || t == QLatin1String("cc") || t == QLatin1String("tc")
            || t == QLatin1String("ts") || t == QLatin1String("fc"))
            return 3;
        if (t == QLatin1String("n") || t == QLatin1String("cn") || t == QLatin1String("bn")
            || t == QLatin1String("dn") || t == QLatin1String("dyn") || t == QLatin1String("dist"))
            return 2;
        return 1;
    };
    const QHash<QString, QString>& allToks = TexturePacker::canonicalParameterTokens();
    QSet<QString> knownToks;
    for (auto it = allToks.cbegin(); it != allToks.cend(); ++it) knownToks.insert(it.value().toLower());
    int start = parts.size();
    while (start > 0 && knownToks.contains(parts[start - 1]))
        --start;
    int offset = 0;
    for (int i = start; i < parts.size(); ++i) {
        const int w = tokenWidth(parts[i]);
        if (parts[i] == myTok && offset < 4) {
            QString sw;
            for (int c = 0; c < w && (offset + c) < 4; ++c)
                sw.append(QChar::fromLatin1(kChChars[offset + c]));
            if (!sw.isEmpty()) {
                if (matchedToken) *matchedToken = true;
                return sw;
            }
        }
        offset += w;
    }
    return isNormal ? QStringLiteral("rg") : (isColor ? QStringLiteral("rgb") : QStringLiteral("r"));
}

bool extractLinkFromPbrm(const QString& pbrmPath, const QString& paramName,
                         bool isNormal, bool isColor, QJsonObject* outLink, QString* outError)
{
    QFile f(pbrmPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (outError) *outError = QObject::tr("Cannot open %1").arg(pbrmPath);
        return false;
    }
    const QByteArray raw = f.readAll();
    if (raw.size() < 12 || raw.left(4) != "PBRM") {
        if (outError) *outError = QObject::tr("File is not a valid compiled .pbrm binary.");
        return false;
    }
    quint32 ver = 0, sz = 0;
    memcpy(&ver, raw.constData() + 4, 4);
    memcpy(&sz, raw.constData() + 8, 4);
    if (ver != 7 || qint64(12) + qint64(sz) > raw.size()) {
        if (outError) *outError = QObject::tr("Expected PBRM v7 material (got v%1).").arg(ver);
        return false;
    }
    const QJsonObject root = QJsonDocument::fromJson(raw.mid(12, int(sz))).object();
    const QJsonArray textures = root.value(QStringLiteral("textures")).toArray();
    const QJsonObject inputs = root.value(QStringLiteral("inputs")).toObject();
    const QJsonValue entry = inputs.value(paramName);
    if (!entry.isObject()) {
        if (outError) *outError = QObject::tr("\"%1\" does not have a texture bound for %2.")
            .arg(QFileInfo(pbrmPath).fileName(), paramName);
        return false;
    }
    const QJsonObject bind = entry.toObject();
    const int texIdx = bind.value(QStringLiteral("tex")).toInt(-1);
    if (texIdx < 0 || texIdx >= textures.size()) {
        if (outError) *outError = QObject::tr("Invalid texture index %1 in %2.")
            .arg(texIdx).arg(QFileInfo(pbrmPath).fileName());
        return false;
    }
    const QString swz = bind.value(QStringLiteral("swizzle"))
        .toString(isNormal ? QStringLiteral("rg") : (isColor ? QStringLiteral("rgb") : QStringLiteral("r"))).toLower();
    const bool srgb = bind.value(QStringLiteral("srgb")).toBool(isColor && !isNormal);
    const QString relPath = QDir::fromNativeSeparators(textures.at(texIdx).toString().trimmed());
    const QString normPbrm = QDir::fromNativeSeparators(pbrmPath);
    QString absDds;
    QString sourcePbrmRel;
    const int mIdx = normPbrm.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
    if (mIdx > 0) {
        absDds = QDir::cleanPath(normPbrm.left(mIdx) + QStringLiteral("/Textures/") + relPath);
        sourcePbrmRel = normPbrm.mid(mIdx + 11);
    } else {
        absDds = QDir::cleanPath(QFileInfo(pbrmPath).absoluteDir().filePath(relPath));
        sourcePbrmRel = QFileInfo(pbrmPath).fileName();
    }

    if (outLink) {
        *outLink = QJsonObject{
            {QStringLiteral("path"), absDds},
            {QStringLiteral("relativePath"), relPath},
            {QStringLiteral("swizzle"), swz},
            {QStringLiteral("srgb"), srgb},
            {QStringLiteral("sourcePbrm"), normPbrm},
            {QStringLiteral("sourcePbrmRelative"), sourcePbrmRel},
        };
    }
    return true;
}

bool isDefaultTexSettings(const QJsonObject& obj, bool isColor)
{
    if (obj.isEmpty()) return true;
    const QString defFilter = isColor ? QStringLiteral("Nice") : QStringLiteral("Box");
    if (obj.value(QStringLiteral("noMips")).toBool(false)) return false;
    if (obj.value(QStringLiteral("mipFilter")).toString(defFilter) != defFilter) return false;
    if (std::abs(obj.value(QStringLiteral("mipFilterStrength")).toDouble(0.5) - 0.5) > 1e-4) return false;
    if (obj.value(QStringLiteral("clampU")).toBool(false)) return false;
    if (obj.value(QStringLiteral("clampV")).toBool(false)) return false;
    if (obj.value(QStringLiteral("maxResolution")).toInt(0) != 0) return false;
    if (obj.value(QStringLiteral("uncompressed")).toBool(false)) return false;
    if (obj.value(QStringLiteral("encodingQuality")).toString(QStringLiteral("Normal")) != QLatin1String("Normal")) return false;
    if (obj.value(QStringLiteral("flipGreen")).toBool(false)) return false;
    if (std::abs(obj.value(QStringLiteral("brightnessScale")).toDouble(1.0) - 1.0) > 1e-4) return false;
    if (std::abs(obj.value(QStringLiteral("brightnessOffset")).toDouble(0.0)) > 1e-4) return false;
    if (std::abs(obj.value(QStringLiteral("saturation")).toDouble(1.0) - 1.0) > 1e-4) return false;
    if (std::abs(obj.value(QStringLiteral("hueShift")).toDouble(0.0)) > 1e-4) return false;
    if (obj.value(QStringLiteral("invert")).toBool(false)) return false;
    return true;
}

} // namespace

OpenPbrInputCard::OpenPbrInputCard(const OpenPbrInputSpec& spec,
                                   const Pbr::TextureSlotState& slotState,
                                   const QString& textureRoot,
                                   bool isSourceFile,
                                   QWidget* parent)
    : QFrame(parent)
    , m_spec(spec)
    , m_textureRoot(textureRoot)
    , m_isSourceFile(isSourceFile)
{
    setObjectName(QStringLiteral("Card"));
    setAttribute(Qt::WA_Hover, true);
    setFrameShape(QFrame::StyledPanel);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    setProperty("searchText", spec.title + QLatin1Char(' ') + spec.paramName + QLatin1Char(' ') + spec.subtitle);
    setAcceptDrops(true);

    // Extract this single input's path + constant + enabled state from the backing slot.
    if (!spec.swapKey.isEmpty()) {
        const QJsonObject swap = slotState.values.value(spec.swapKey).toObject();
        m_path = swap.value(QStringLiteral("path")).toString().trimmed();
        m_sourceChannel = swap.value(QStringLiteral("channel")).toString(QStringLiteral("R"));
        if (m_path.isEmpty() && slotState.enabled && !slotState.path.trimmed().isEmpty()
            && !slotState.values.value(spec.overrideKey).toBool(true)) {
            m_path = slotState.path.trimmed();
        }
    } else {
        m_path = slotState.path.trimmed();
    }

    if (spec.isColor) {
        m_constantValue = slotState.values.value(spec.paramName).toString(spec.defaultColor);
    } else {
        m_constantValue = slotState.values.value(spec.paramName).toDouble(spec.defaultNumber);
    }
    m_texSettings = slotState.values.value(QStringLiteral("texSettings_") + spec.paramName).toObject();
    m_linkInfo = slotState.values.value(QStringLiteral("link_") + spec.paramName).toObject();
    if (!m_linkInfo.isEmpty() && m_path.isEmpty())
        m_path = m_linkInfo.value(QStringLiteral("path")).toString().trimmed();

    const QString enabledKey = spec.paramName + QStringLiteral("_enabled");
    const bool hasCustomConstant = slotState.values.contains(spec.paramName);
    if (slotState.values.contains(enabledKey)) {
        m_enabled = slotState.enabled && slotState.values.value(enabledKey).toBool(false);
    } else {
        m_enabled = slotState.enabled && (!m_path.isEmpty() || hasCustomConstant
            || spec.paramName == QLatin1String("base_color")
            || spec.paramName == QLatin1String("geometry_normal")
            || spec.paramName == QLatin1String("specular_roughness")
            || spec.paramName == QLatin1String("base_metalness")
            || spec.paramName == QLatin1String("ambient_occlusion"));
    }
    m_expanded = m_enabled && (!m_path.isEmpty() || spec.defaultExpanded);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(6, 3, 6, 3);
    outer->setSpacing(6);

    // Header row
    auto* header = new QHBoxLayout();
    header->setSpacing(6);

    m_enableButton = new QToolButton(this);
    m_enableButton->setObjectName(QStringLiteral("InputToggle"));
    m_enableButton->setCheckable(true);
    m_enableButton->setChecked(m_enabled);
    m_enableButton->setFixedSize(26, 26);
    m_enableButton->setToolTip(tr("Enable or disable %1.").arg(spec.title));
    header->addWidget(m_enableButton);

    m_collapseButton = new QToolButton(this);
    m_collapseButton->setObjectName(QStringLiteral("DisclosureButton"));
    m_collapseButton->setFixedSize(26, 26);
    m_collapseButton->setIconSize(QSize(14, 14));
    m_collapseButton->setToolTip(tr("Expand or collapse %1.").arg(spec.title));
    header->addWidget(m_collapseButton);

    auto* thumbBtn = new ThumbPreviewButton(this);
    thumbBtn->onSingleClick = [this] { emit previewRequested(m_spec.slotKey); };
    thumbBtn->onDoubleClick = [this] { openInDefaultApp(); };
    m_previewButton = thumbBtn;
    m_previewButton->setObjectName(QStringLiteral("InputPreviewButton"));
    m_previewButton->setProperty("inspectOnly", true);
    m_previewButton->setText(spec.badge);
    m_previewButton->setFixedSize(46, 26);
    m_previewButton->setCursor(Qt::PointingHandCursor);
    m_previewButton->setStyleSheet(QStringLiteral(
        "QToolButton { background: %1; color: white; font-weight: 600; border: 1px solid rgba(255, 255, 255, 28); border-radius: 3px; padding: 0px; }"
        "QToolButton:hover { border: 1px solid #a8b2c2; }"
        "QToolButton:pressed { border: 1px solid #d0d8e4; }")
                                       .arg(spec.badgeColor.name()));
    m_previewButton->setToolTip(tr("Click: preview %1 in viewport. Double-click: open in default app. Right-click: menu.").arg(spec.title));
    m_previewButton->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_previewButton, &QWidget::customContextMenuRequested, this, [this](const QPoint& p) {
        showThumbnailMenu(m_previewButton->mapToGlobal(p));
    });
    setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this, &QWidget::customContextMenuRequested, this, [this](const QPoint& p) {
        showThumbnailMenu(mapToGlobal(p));
    });
    header->addWidget(m_previewButton);

    auto* titles = new QVBoxLayout();
    titles->setContentsMargins(2, 0, 0, 0);
    titles->setSpacing(0);
    m_title = new QLabel(spec.title, this);
    m_title->setObjectName(QStringLiteral("SectionTitle"));
    m_subtitle = new QLabel(spec.subtitle + QStringLiteral(" - ") + spec.paramName, this);
    m_subtitle->setObjectName(QStringLiteral("Muted"));
    titles->addWidget(m_title);
    titles->addWidget(m_subtitle);
    header->addLayout(titles, 1);

    m_toolsButton = new QToolButton(this);
    m_toolsButton->setObjectName(QStringLiteral("CardToolsButton"));
    m_toolsButton->setProperty("inspectOnly", true);
    m_toolsButton->setFixedSize(26, 26);
    m_toolsButton->setIconSize(QSize(16, 16));
    static const QIcon kSparkleIcon = makeSparkleIcon(QColor(0xc8, 0xcd, 0xd4));
    m_toolsButton->setIcon(kSparkleIcon);
    m_toolsButton->setToolTip(tr("Generate, upscale, or edit %1 texture.").arg(spec.title));
    connect(m_toolsButton, &QToolButton::clicked, this, [this] {
        emit toolsRequested(m_spec.slotKey, m_spec.paramName,
                            m_toolsButton->mapToGlobal(QPoint(0, m_toolsButton->height())));
    });
    header->addWidget(m_toolsButton, 0, Qt::AlignVCenter);

    m_linkButton = new QToolButton(this);
    m_linkButton->setObjectName(QStringLiteral("CardLinkButton"));
    m_linkButton->setProperty("inspectOnly", true);
    m_linkButton->setFixedSize(26, 26);
    m_linkButton->setIconSize(QSize(16, 16));
    connect(m_linkButton, &QToolButton::clicked, this, &OpenPbrInputCard::openLinkMenu);
    updateLinkButtonStyle();
    header->addWidget(m_linkButton, 0, Qt::AlignVCenter);

    m_gearButton = new QToolButton(this);
    m_gearButton->setObjectName(QStringLiteral("CardGearButton"));
    m_gearButton->setProperty("inspectOnly", true);
    m_gearButton->setFixedSize(26, 26);
    m_gearButton->setIconSize(QSize(16, 16));
    m_gearButton->setToolTip(tr("Texture compile settings for %1 (mips, filter, max resolution, adjustments).").arg(spec.title));
    connect(m_gearButton, &QToolButton::clicked, this, &OpenPbrInputCard::openTextureSettingsDialog);
    updateGearButtonStyle();
    header->addWidget(m_gearButton, 0, Qt::AlignVCenter);

    m_menuButton = new QToolButton(this);
    m_menuButton->setObjectName(QStringLiteral("CardMenuButton"));
    m_menuButton->setProperty("inspectOnly", true);
    m_menuButton->setText(QStringLiteral("…"));
    m_menuButton->setFixedSize(26, 26);
    m_menuButton->setToolTip(tr("Actions for %1 (Fill Out Matching Maps, Reset to Default, Open, Show in Explorer).").arg(spec.title));
    connect(m_menuButton, &QToolButton::clicked, this, [this] {
        showThumbnailMenu(m_menuButton->mapToGlobal(QPoint(0, m_menuButton->height())));
    });
    header->addWidget(m_menuButton, 0, Qt::AlignVCenter);

    m_removeButton = new QToolButton(this);
    m_removeButton->setObjectName(QStringLiteral("CustomRemoveButton"));
    m_removeButton->setText(QStringLiteral("×"));
    m_removeButton->setFixedSize(26, 26);
    m_removeButton->setCursor(Qt::PointingHandCursor);
    m_removeButton->setToolTip(tr("Remove %1").arg(spec.title));
    m_removeButton->hide();
    connect(m_removeButton, &QToolButton::clicked, this, &OpenPbrInputCard::removeRequested);
    header->addWidget(m_removeButton, 0, Qt::AlignTop);

    outer->addLayout(header);

    // Body: single texture row + single constant value row (+ optional CS2 map-owned params)
    m_body = new QWidget(this);
    m_bodyLayout = new QVBoxLayout(m_body);
    m_bodyLayout->setContentsMargins(64, 0, 0, 3);
    m_bodyLayout->setSpacing(6);
    auto* bodyLayout = m_bodyLayout;

    auto* pathRow = new QHBoxLayout();
    pathRow->setSpacing(6);
    m_pathEdit = new QLineEdit(m_path, m_body);
    m_pathEdit->setPlaceholderText(tr("Drop or browse a texture (.png / .tga / .dds) — constant used when empty"));
    m_browseButton = new QPushButton(tr("Browse…"), m_body);
    m_clearButton = new QPushButton(tr("Clear"), m_body);
    pathRow->addWidget(m_pathEdit, 1);
    pathRow->addWidget(m_browseButton);
    pathRow->addWidget(m_clearButton);
    bodyLayout->addLayout(pathRow);

    m_infoLabel = new QLabel(m_body);
    m_infoLabel->setObjectName(QStringLiteral("Muted"));
    bodyLayout->addWidget(m_infoLabel);

    auto* valRow = new QHBoxLayout();
    valRow->setContentsMargins(0, 0, 0, 0);
    valRow->setSpacing(6);
    auto* valLabel = new QLabel(tr("Constant value"), m_body);
    valLabel->setFixedWidth(LabelColumnWidth);
    valRow->addWidget(valLabel);
    auto installLocalReset = [](QWidget* target, const std::function<void()>& fn) {
        auto* act = new QAction(QObject::tr("Reset to Default\tCtrl+Backspace"), target);
        act->setProperty("isDefaultResetAction", true);
        act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backspace));
        act->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        target->addAction(act);
        QObject::connect(act, &QAction::triggered, target, [target, fn] {
            if (target->isEnabled()) fn();
        });
        auto bindMenu = [act](QWidget* w) {
            if (!w) return;
            w->setContextMenuPolicy(Qt::CustomContextMenu);
            QObject::connect(w, &QWidget::customContextMenuRequested, w, [w, act](const QPoint& pos) {
                if (!w->isEnabled()) return;
                QMenu menu(w);
                menu.addAction(act);
                menu.exec(w->mapToGlobal(pos));
            });
        };
        bindMenu(target);
        for (QWidget* ch : target->findChildren<QWidget*>()) bindMenu(ch);
    };
    if (spec.isColor) {
        m_colorEdit = new ColorEdit(QColor(m_constantValue.toString(spec.defaultColor)), false, m_body);
        valRow->addWidget(m_colorEdit, 1);
        connect(m_colorEdit, &ColorEdit::colorChanged, this, [this](const QColor& c) {
            m_constantValue = c.name().toUpper();
            emitChange();
        });
        installLocalReset(m_colorEdit, [this] {
            const QColor def(m_spec.defaultColor);
            m_colorEdit->setColor(def);
            m_constantValue = def.name().toUpper();
            emitChange();
        });
    } else {
        m_numberEdit = new DragNumericEdit(m_body);
        m_numberEdit->setRange(spec.minNumber, spec.maxNumber);
        m_numberEdit->setSingleStep(spec.stepNumber);
        m_numberEdit->setDecimals(4);
        m_numberEdit->setValue(m_constantValue.toDouble(spec.defaultNumber));
        valRow->addWidget(m_numberEdit, 1);
        connect(m_numberEdit, &DragNumericEdit::valueChanged, this, [this](double v) {
            m_constantValue = v;
            emitChange();
        });
        installLocalReset(m_numberEdit, [this] { m_numberEdit->setValue(m_spec.defaultNumber); });
    }
    bodyLayout->addLayout(valRow);
    outer->addWidget(m_body);

    connect(m_enableButton, &QToolButton::toggled, this, [this](bool on) {
        m_enabled = on;
        if (on && !m_expanded) m_expanded = true;
        updateUiState();
        emitChange();
    });
    connect(m_collapseButton, &QToolButton::clicked, this, [this] {
        m_expanded = !m_expanded;
        updateUiState();
    });
    // Single-click / double-click handled by ThumbPreviewButton above so double-click does not trigger viewport preview.
    connect(m_browseButton, &QPushButton::clicked, this, &OpenPbrInputCard::browseTexture);
    connect(m_clearButton, &QPushButton::clicked, this, [this] {
        const bool wasLinked = !m_linkInfo.isEmpty();
        m_linkInfo = QJsonObject{};
        m_path.clear();
        m_pathEdit->clear();
        updateLinkButtonStyle();
        updateUiState();
        updateThumbnail();
        if (wasLinked)
            emit linkChanged(m_spec.slotKey, m_spec.swapKey, m_spec.overrideKey, m_spec.paramName, QJsonObject{});
        else
            emitChange();
    });
    connect(m_pathEdit, &QLineEdit::editingFinished, this, [this] {
        const QString next = m_pathEdit->text().trimmed();
        if (next == m_path) return;
        m_path = next;
        if (!m_path.isEmpty() && !m_enabled) {
            m_enabled = true;
            const QSignalBlocker b(m_enableButton);
            m_enableButton->setChecked(true);
        }
        updateUiState();
        updateThumbnail();
        emitChange();
    });

    updateUiState();
    updateThumbnail();
}

bool OpenPbrInputCard::isSpecActive(const OpenPbrInputSpec& spec, const Pbr::TextureSlotState& slotState)
{
    QString path;
    if (!spec.swapKey.isEmpty()) {
        const QJsonObject swap = slotState.values.value(spec.swapKey).toObject();
        path = swap.value(QStringLiteral("path")).toString().trimmed();
        if (path.isEmpty() && slotState.enabled && !slotState.path.trimmed().isEmpty()
            && !slotState.values.value(spec.overrideKey).toBool(true)) {
            path = slotState.path.trimmed();
        }
    } else {
        path = slotState.path.trimmed();
    }
    const QJsonObject linkInfo = slotState.values.value(QStringLiteral("link_") + spec.paramName).toObject();
    if (!linkInfo.isEmpty() && path.isEmpty())
        path = linkInfo.value(QStringLiteral("path")).toString().trimmed();

    const QString enabledKey = spec.paramName + QStringLiteral("_enabled");
    const bool hasCustomConstant = slotState.values.contains(spec.paramName);
    if (slotState.values.contains(enabledKey))
        return slotState.enabled && slotState.values.value(enabledKey).toBool(false);
    return slotState.enabled && (!path.isEmpty() || hasCustomConstant
        || spec.paramName == QLatin1String("base_color")
        || spec.paramName == QLatin1String("geometry_normal")
        || spec.paramName == QLatin1String("specular_roughness")
        || spec.paramName == QLatin1String("base_metalness")
        || spec.paramName == QLatin1String("ambient_occlusion"));
}

bool OpenPbrInputCard::isInputActive() const
{
    return m_enabled;
}

void OpenPbrInputCard::setExpanded(bool expanded)
{
    if (m_expanded == expanded) return;
    m_expanded = expanded;
    updateUiState();
}

void OpenPbrInputCard::setRemovable(bool removable)
{
    if (m_removeButton)
        m_removeButton->setVisible(removable);
}

void OpenPbrInputCard::resetToDefaults()
{
    if (m_colorEdit && m_colorEdit->isEnabled())
        m_colorEdit->setColor(QColor(m_spec.defaultColor));
    if (m_numberEdit && m_numberEdit->isEnabled())
        m_numberEdit->setValue(m_spec.defaultNumber);
    if (m_body) {
        for (QAction* act : m_body->findChildren<QAction*>()) {
            if (act->property("isDefaultResetAction").toBool())
                act->trigger();
        }
    }
}

void OpenPbrInputCard::updateGearButtonStyle()
{
    if (!m_gearButton) return;
    static const QIcon kGearDefault = makeGearIcon(QColor(0xc8, 0xcd, 0xd4));
    static const QIcon kGearCustom  = makeGearIcon(QColor(0xff, 0xaa, 0x40));
    const bool customized = !isDefaultTexSettings(m_texSettings, m_spec.isColor);
    m_gearButton->setIcon(customized ? kGearCustom : kGearDefault);
}

void OpenPbrInputCard::updateLinkButtonStyle()
{
    if (!m_linkButton) return;
    static const QIcon kLinkDefault = makeLinkIcon(QColor(0xc8, 0xcd, 0xd4));
    static const QIcon kLinkActive  = makeLinkIcon(QColor(0xff, 0xff, 0xff));
    const bool linked = !m_linkInfo.isEmpty();
    if (property("linked").toBool() != linked) {
        setProperty("linked", linked);
        style()->unpolish(this);
        style()->polish(this);
        update();
    }
    m_linkButton->setIcon(linked ? kLinkActive : kLinkDefault);
    if (linked) {
        m_linkButton->setStyleSheet(QStringLiteral(
            "QToolButton { padding: 0px; min-height: 24px; max-height: 24px; min-width: 24px; max-width: 24px; "
            "border: 1px solid #f0a54a; background: #a66524; border-radius: 3px; }"
            "QToolButton:hover { background: #bf762c; border-color: #ffbe6b; }"));
    } else if (!m_linkButton->styleSheet().isEmpty()) {
        m_linkButton->setStyleSheet(QString());
    }
    if (linked) {
        const QString rel = m_linkInfo.value(QStringLiteral("relativePath")).toString();
        const QString swz = m_linkInfo.value(QStringLiteral("swizzle")).toString().toUpper();
        m_linkButton->setToolTip(tr("Linked to %1 (%2) - pass-through (not re-packed). Click to change or unlink.").arg(rel, swz));
    } else {
        m_linkButton->setToolTip(tr("Link %1 from another compiled .pbrm material (safely reuses its packed texture across repacks).").arg(m_spec.title));
    }
}

void OpenPbrInputCard::openLinkMenu()
{
    if (!m_enableButton || !m_enableButton->isEnabled())
        return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Link %1 - From Compiled Material (.pbrm)").arg(m_spec.title));
    dlg.resize(520, 224);
    auto* lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(9, 9, 9, 9);
    lay->setSpacing(9);
    auto* form = new QFormLayout();
    form->setHorizontalSpacing(9);
    form->setVerticalSpacing(6);

    auto* pbrmRow = new QHBoxLayout();
    pbrmRow->setSpacing(6);
    auto* pbrmEdit = new QLineEdit(m_linkInfo.value(QStringLiteral("sourcePbrm")).toString(), &dlg);
    pbrmEdit->setReadOnly(true);
    pbrmEdit->setPlaceholderText(tr("Pick or drop a compiled .pbrm material"));
    auto* pbrmBrowse = new QPushButton(tr("Browse…"), &dlg);
    pbrmRow->addWidget(pbrmEdit, 1);
    pbrmRow->addWidget(pbrmBrowse);
    form->addRow(tr("Source .pbrm"), pbrmRow);

    auto* ddsEdit = new QLineEdit(m_linkInfo.value(QStringLiteral("path")).toString(), &dlg);
    ddsEdit->setReadOnly(true);
    ddsEdit->setPlaceholderText(tr("Resolved automatically from source .pbrm at compile time"));
    form->addRow(tr("Resolved .dds"), ddsEdit);

    auto* chRowWidget = new QWidget(&dlg);
    auto* chRow = new QHBoxLayout(chRowWidget);
    chRow->setContentsMargins(0, 0, 0, 0);
    chRow->setSpacing(6);
    const char chChars[4] = {'R', 'G', 'B', 'A'};
    const QColor chColors[4] = {QColor(210, 86, 86), QColor(92, 184, 108), QColor(88, 152, 224), QColor(178, 132, 212)};
    QToolButton* chBtns[4] = {};
    for (int i = 0; i < 4; ++i) {
        auto* b = new QToolButton(chRowWidget);
        b->setText(QString(QLatin1Char(chChars[i])));
        b->setCheckable(true);
        b->setFixedSize(26, 26);
        b->setStyleSheet(QStringLiteral(
            "QToolButton { padding: 0px; min-height: 24px; max-height: 24px; min-width: 24px; max-width: 24px; border: 1px solid #444850; border-radius: 3px; background: #2b2d32; color: #b8bec8; font-weight: 600; }"
            "QToolButton:hover:!disabled { border-color: #6c7380; }"
            "QToolButton:disabled { color: #686e78; background: #25272b; border-color: #363940; }"
            "QToolButton:checked { background: %1; border-color: %2; color: #ffffff; }")
            .arg(chColors[i].darker(130).name(), chColors[i].name()));
        chBtns[i] = b;
        chRow->addWidget(b);
    }
    chRow->addStretch(1);
    chRowWidget->setMinimumHeight(26);
    form->addRow(tr("Channel"), chRowWidget);

    auto setSwizzleButtons = [&](const QString& swzRaw) {
        const QString s = swzRaw.trimmed().toUpper();
        for (int i = 0; i < 4; ++i) {
            const QSignalBlocker blk(chBtns[i]);
            chBtns[i]->setChecked(s.contains(QLatin1Char(chChars[i])));
        }
        bool any = false;
        for (int i = 0; i < 4; ++i) any = any || chBtns[i]->isChecked();
        if (!any) {
            const QSignalBlocker blk(chBtns[0]);
            chBtns[0]->setChecked(true);
        }
    };
    auto currentSwizzle = [&]() -> QString {
        QString out;
        for (int i = 0; i < 4; ++i)
            if (chBtns[i]->isChecked()) out.append(QChar::fromLatin1(chChars[i]).toLower());
        if (out.isEmpty()) out = QStringLiteral("r");
        if (m_spec.isColor && !m_spec.isNormal && out.size() == 1)
            out = QString(3, out.at(0)); // monochrome sRGB -> "rrr"/"ggg"/...
        return out;
    };

    const QString initSwz = m_linkInfo.value(QStringLiteral("swizzle")).toString();
    if (!m_linkInfo.isEmpty() && !initSwz.isEmpty())
        setSwizzleButtons(initSwz);

    auto* relPreview = new QLabel(&dlg);
    relPreview->setObjectName(QStringLiteral("Muted"));
    relPreview->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Relative path"), relPreview);
    lay->addLayout(form);

    bool detectedSrgb = m_linkInfo.value(QStringLiteral("srgb")).toBool(m_spec.isColor && !m_spec.isNormal);
    QString detectedRel = m_linkInfo.value(QStringLiteral("relativePath")).toString();

    auto computeRel = [&](const QString& absPath) -> QString {
        const QString norm = QDir::fromNativeSeparators(absPath.trimmed());
        if (norm.isEmpty()) return QString();
        const int tIdx = norm.indexOf(QStringLiteral("/Textures/"), 0, Qt::CaseInsensitive);
        if (tIdx >= 0) return norm.mid(tIdx + 10);
        return QFileInfo(norm).fileName();
    };
    auto* btnRow = new QHBoxLayout();
    auto* unlinkBtn = new QPushButton(tr("Unlink"), &dlg);
    unlinkBtn->setEnabled(!m_linkInfo.isEmpty());
    btnRow->addWidget(unlinkBtn);
    btnRow->addStretch(1);
    auto* applyBtn = new QPushButton(tr("Apply Link"), &dlg);
    auto* cancelBtn = new QPushButton(tr("Cancel"), &dlg);
    btnRow->addWidget(applyBtn);
    btnRow->addWidget(cancelBtn);

    auto refreshPreview = [&]() {
        const bool hasPbrm = !pbrmEdit->text().trimmed().isEmpty() && !ddsEdit->text().trimmed().isEmpty();
        for (int i = 0; i < 4; ++i) {
            chBtns[i]->setEnabled(false); // Read-only indicator: channel is always resolved from source .pbrm
            if (!hasPbrm) {
                const QSignalBlocker blk(chBtns[i]);
                chBtns[i]->setChecked(false);
            }
        }
        applyBtn->setEnabled(hasPbrm);
        const QString rel = !detectedRel.isEmpty() ? detectedRel : computeRel(ddsEdit->text());
        relPreview->setText(!hasPbrm ? tr("(none)") : QStringLiteral("%1 (%2)").arg(rel, currentSwizzle().toUpper()));
    };
    refreshPreview();

    connect(pbrmBrowse, &QPushButton::clicked, &dlg, [&]() {
        const QString startDir = !pbrmEdit->text().trimmed().isEmpty()
            ? QFileInfo(pbrmEdit->text().trimmed()).absolutePath()
            : (!m_textureRoot.isEmpty() ? m_textureRoot : QDir::homePath());
        const QString pbrmPath = QFileDialog::getOpenFileName(&dlg,
            tr("Select compiled .pbrm to link %1 from").arg(m_spec.title),
            startDir, tr("Compiled PBR Material (*.pbrm);;All files (*.*)"));
        if (pbrmPath.isEmpty()) return;

        QFile f(pbrmPath);
        if (!f.open(QIODevice::ReadOnly)) {
            QMessageBox::warning(&dlg, tr("Link failed"), tr("Cannot open %1").arg(pbrmPath));
            return;
        }
        const QByteArray raw = f.readAll();
        if (raw.size() < 12 || raw.left(4) != "PBRM") {
            QMessageBox::warning(&dlg, tr("Link failed"), tr("File is not a valid compiled .pbrm binary."));
            return;
        }
        quint32 ver = 0, sz = 0;
        memcpy(&ver, raw.constData() + 4, 4);
        memcpy(&sz, raw.constData() + 8, 4);
        if (ver != 7 || qint64(12) + qint64(sz) > raw.size()) {
            QMessageBox::warning(&dlg, tr("Link failed"), tr("Expected PBRM v7 material (got v%1).").arg(ver));
            return;
        }
        const QJsonObject root = QJsonDocument::fromJson(raw.mid(12, int(sz))).object();
        const QJsonArray textures = root.value(QStringLiteral("textures")).toArray();
        const QJsonObject inputs = root.value(QStringLiteral("inputs")).toObject();
        const QJsonValue entry = inputs.value(m_spec.paramName);
        if (!entry.isObject()) {
            QMessageBox::information(&dlg, tr("Input not textured"),
                tr("\"%1\" does not have a texture bound for %2.").arg(QFileInfo(pbrmPath).fileName(), m_spec.paramName));
            return;
        }
        const QJsonObject bind = entry.toObject();
        const int texIdx = bind.value(QStringLiteral("tex")).toInt(-1);
        const QString swz = bind.value(QStringLiteral("swizzle")).toString(m_spec.isNormal ? QStringLiteral("rg") : (m_spec.isColor ? QStringLiteral("rgb") : QStringLiteral("r"))).toUpper();
        detectedSrgb = bind.value(QStringLiteral("srgb")).toBool(m_spec.isColor && !m_spec.isNormal);
        if (texIdx < 0 || texIdx >= textures.size()) {
            QMessageBox::warning(&dlg, tr("Link failed"), tr("Invalid texture index %1 in %2.").arg(texIdx).arg(QFileInfo(pbrmPath).fileName()));
            return;
        }
        const QString relPath = QDir::fromNativeSeparators(textures.at(texIdx).toString().trimmed());
        QString absDds;
        const QString normPbrm = QDir::fromNativeSeparators(pbrmPath);
        const int mIdx = normPbrm.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
        if (mIdx > 0)
            absDds = QDir::cleanPath(normPbrm.left(mIdx) + QStringLiteral("/Textures/") + relPath);
        else
            absDds = QDir::cleanPath(QFileInfo(pbrmPath).absoluteDir().filePath(relPath));

        pbrmEdit->setText(QDir::fromNativeSeparators(pbrmPath));
        ddsEdit->setText(absDds);
        detectedRel = relPath;
        setSwizzleButtons(swz);
        refreshPreview();
    });

    // Accept compiled .pbrm drag-and-drop directly onto the Link dialog (material-level linking only).
    dlg.setAcceptDrops(true);
    class LinkDropFilter final : public QObject {
    public:
        std::function<void(const QString&)> onDropFile;
        bool eventFilter(QObject* obj, QEvent* ev) override {
            if (ev->type() == QEvent::DragEnter) {
                auto* de = static_cast<QDragEnterEvent*>(ev);
                if (de->mimeData()->hasUrls()) {
                    for (const QUrl& u : de->mimeData()->urls()) {
                        const QString f = u.toLocalFile();
                        if (u.isLocalFile() && f.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)) {
                            de->acceptProposedAction();
                            return true;
                        }
                    }
                }
            } else if (ev->type() == QEvent::Drop) {
                auto* de = static_cast<QDropEvent*>(ev);
                for (const QUrl& u : de->mimeData()->urls()) {
                    const QString f = u.toLocalFile();
                    if (u.isLocalFile() && f.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)) {
                        if (onDropFile) onDropFile(f);
                        de->acceptProposedAction();
                        return true;
                    }
                }
            }
            return QObject::eventFilter(obj, ev);
        }
    };
    auto* linkDrop = new LinkDropFilter();
    linkDrop->setParent(&dlg);
    linkDrop->onDropFile = [&](const QString& dropped) {
        if (dropped.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)) {
            QJsonObject linkObj;
            QString err;
            if (extractLinkFromPbrm(dropped, m_spec.paramName, m_spec.isNormal, m_spec.isColor, &linkObj, &err)) {
                pbrmEdit->setText(linkObj.value(QStringLiteral("sourcePbrm")).toString());
                ddsEdit->setText(linkObj.value(QStringLiteral("path")).toString());
                detectedRel = linkObj.value(QStringLiteral("relativePath")).toString();
                detectedSrgb = linkObj.value(QStringLiteral("srgb")).toBool(m_spec.isColor && !m_spec.isNormal);
                setSwizzleButtons(linkObj.value(QStringLiteral("swizzle")).toString().toUpper());
                refreshPreview();
            } else {
                QMessageBox::information(&dlg, tr("Cannot Link Input"), err);
            }
        }
    };
    dlg.installEventFilter(linkDrop);

    lay->addLayout(btnRow);

    bool doUnlink = false;
    connect(unlinkBtn, &QPushButton::clicked, &dlg, [&]() { doUnlink = true; dlg.accept(); });
    connect(applyBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted) return;

    if (doUnlink) {
        m_linkInfo = QJsonObject{};
        m_path.clear();
        m_pathEdit->clear();
        updateLinkButtonStyle();
        updateUiState();
        updateThumbnail();
        emit linkChanged(m_spec.slotKey, m_spec.swapKey, m_spec.overrideKey, m_spec.paramName, QJsonObject{});
        return;
    }

    const QString absDds = QDir::fromNativeSeparators(ddsEdit->text().trimmed());
    if (absDds.isEmpty()) return;
    const QString relPath = !detectedRel.isEmpty() ? detectedRel : computeRel(absDds);
    const QString swz = currentSwizzle();
    const QString srcPbrm = QDir::fromNativeSeparators(pbrmEdit->text().trimmed());
    QString srcPbrmRel;
    const int pmIdx = srcPbrm.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
    if (pmIdx > 0) srcPbrmRel = srcPbrm.mid(pmIdx + 11);
    else srcPbrmRel = QFileInfo(srcPbrm).fileName();
    m_linkInfo = QJsonObject{
        {QStringLiteral("path"), absDds},
        {QStringLiteral("relativePath"), relPath},
        {QStringLiteral("swizzle"), swz},
        {QStringLiteral("srgb"), detectedSrgb},
        {QStringLiteral("sourcePbrm"), srcPbrm},
        {QStringLiteral("sourcePbrmRelative"), srcPbrmRel},
    };
    m_enabled = true;
    m_path = absDds;
    m_sourceChannel = swz.left(1).toUpper();
    {
        const QSignalBlocker b(m_enableButton);
        m_enableButton->setChecked(true);
    }
    updateLinkButtonStyle();
    updateUiState();
    updateThumbnail();
    emit linkChanged(m_spec.slotKey, m_spec.swapKey, m_spec.overrideKey, m_spec.paramName, m_linkInfo);
}

void OpenPbrInputCard::openTextureSettingsDialog()
{
    const bool editable = m_pathEdit && m_pathEdit->isEnabled();

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Texture Settings — %1").arg(m_spec.title));
    dlg.setMinimumWidth(460);

    auto* root = new QVBoxLayout(&dlg);
    root->setContentsMargins(9, 9, 9, 9);
    root->setSpacing(9);

    auto addSection = [&](const QString& title) -> QFormLayout* {
        auto* card = new QFrame(&dlg);
        card->setObjectName(QStringLiteral("Card"));
        auto* lay = new QVBoxLayout(card);
        lay->setContentsMargins(6, 6, 6, 6);
        lay->setSpacing(6);
        auto* lbl = new QLabel(title, card);
        lbl->setObjectName(QStringLiteral("SectionTitle"));
        lay->addWidget(lbl);
        auto* form = new QFormLayout();
        form->setContentsMargins(0, 2, 0, 0);
        form->setHorizontalSpacing(6);
        form->setVerticalSpacing(6);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        lay->addLayout(form);
        root->addWidget(card);
        return form;
    };

    // 1. Mip Map / Downsample Settings
    QFormLayout* mipForm = addSection(tr("Mip Map / Downsample Settings"));
    auto* noMipsCheck = new QCheckBox(&dlg);
    noMipsCheck->setChecked(m_texSettings.value(QStringLiteral("noMips")).toBool(false));
    mipForm->addRow(tr("No Mips"), noMipsCheck);

    const QString defaultMipFilter = m_spec.isColor ? QStringLiteral("Nice") : QStringLiteral("Box");
    auto* mipFilterCombo = new QComboBox(&dlg);
    mipFilterCombo->addItems({
        QStringLiteral("Box"),
        QStringLiteral("Nice"),
        QStringLiteral("Lanczos"),
        QStringLiteral("Sharpen Soft"),
        QStringLiteral("Sharpen Medium"),
        QStringLiteral("Sharpen Strong"),
        QStringLiteral("Blur")
    });
    const int filterIdx = mipFilterCombo->findText(m_texSettings.value(QStringLiteral("mipFilter")).toString(defaultMipFilter));
    if (filterIdx >= 0) mipFilterCombo->setCurrentIndex(filterIdx);
    mipForm->addRow(tr("Desired Mip Filter"), mipFilterCombo);

    auto* mipStrengthSpin = new DragNumericEdit(&dlg);
    mipStrengthSpin->setRange(0.0, 1.0);
    mipStrengthSpin->setDecimals(4);
    mipStrengthSpin->setSingleStep(0.05);
    mipStrengthSpin->setValue(m_texSettings.value(QStringLiteral("mipFilterStrength")).toDouble(0.5));
    mipForm->addRow(tr("Mip Filter Strength [0..1]"), mipStrengthSpin);

    auto* clampUCheck = new QCheckBox(&dlg);
    clampUCheck->setChecked(m_texSettings.value(QStringLiteral("clampU")).toBool(false));
    mipForm->addRow(tr("Downsample Edge Clamp U"), clampUCheck);

    auto* clampVCheck = new QCheckBox(&dlg);
    clampVCheck->setChecked(m_texSettings.value(QStringLiteral("clampV")).toBool(false));
    mipForm->addRow(tr("Downsample Edge Clamp V"), clampVCheck);

    auto syncMipEnabled = [&]() {
        const bool mipsOn = editable && !noMipsCheck->isChecked();
        mipFilterCombo->setEnabled(mipsOn);
        mipStrengthSpin->setEnabled(mipsOn);
        clampUCheck->setEnabled(mipsOn);
        clampVCheck->setEnabled(mipsOn);
    };
    connect(noMipsCheck, &QCheckBox::toggled, &dlg, syncMipEnabled);

    // 2. Compression / Output
    QFormLayout* compForm = addSection(tr("Compression / Output"));
    auto* maxResCombo = new QComboBox(&dlg);
    maxResCombo->addItem(tr("Auto (Source)"), 0);
    for (int res : {8192, 4096, 2048, 1024, 512, 256, 128, 64})
        maxResCombo->addItem(QStringLiteral("%1×%1").arg(res), res);
    const int resIdx = maxResCombo->findData(m_texSettings.value(QStringLiteral("maxResolution")).toInt(0));
    if (resIdx >= 0) maxResCombo->setCurrentIndex(resIdx);
    compForm->addRow(tr("Max Output Resolution"), maxResCombo);

    auto* uncompressedCheck = new QCheckBox(&dlg);
    uncompressedCheck->setChecked(m_texSettings.value(QStringLiteral("uncompressed")).toBool(false));
    compForm->addRow(tr("Uncompressed (RGBA8)"), uncompressedCheck);

    auto* qualityCombo = new QComboBox(&dlg);
    qualityCombo->addItems({QStringLiteral("Fast"), QStringLiteral("Normal"), QStringLiteral("High")});
    const int qualIdx = qualityCombo->findText(m_texSettings.value(QStringLiteral("encodingQuality")).toString(QStringLiteral("Normal")));
    if (qualIdx >= 0) qualityCombo->setCurrentIndex(qualIdx);
    compForm->addRow(tr("Encoding Quality"), qualityCombo);

    // 3. Normal Map Conversion (normal maps only)
    QCheckBox* flipGreenCheck = nullptr;
    if (m_spec.isNormal) {
        QFormLayout* normForm = addSection(tr("Normal Map Conversion"));
        flipGreenCheck = new QCheckBox(&dlg);
        flipGreenCheck->setChecked(m_texSettings.value(QStringLiteral("flipGreen")).toBool(false));
        normForm->addRow(tr("Flip Green (Y) (OpenGL ↔ DirectX)"), flipGreenCheck);
    }

    // 4. Adjustments
    QFormLayout* adjForm = addSection(tr("Adjustments"));
    auto* scaleSpin = new DragNumericEdit(&dlg);
    scaleSpin->setRange(0.0, 4.0);
    scaleSpin->setDecimals(4);
    scaleSpin->setSingleStep(0.05);
    scaleSpin->setValue(m_texSettings.value(QStringLiteral("brightnessScale")).toDouble(1.0));
    adjForm->addRow(tr("Brightness Scale"), scaleSpin);

    auto* offsetSpin = new DragNumericEdit(&dlg);
    offsetSpin->setRange(-1.0, 1.0);
    offsetSpin->setDecimals(4);
    offsetSpin->setSingleStep(0.02);
    offsetSpin->setValue(m_texSettings.value(QStringLiteral("brightnessOffset")).toDouble(0.0));
    adjForm->addRow(tr("Brightness Offset"), offsetSpin);

    DragNumericEdit* satSpin = nullptr;
    DragNumericEdit* hueSpin = nullptr;
    if (m_spec.isColor) {
        satSpin = new DragNumericEdit(&dlg);
        satSpin->setRange(0.0, 2.0);
        satSpin->setDecimals(4);
        satSpin->setSingleStep(0.05);
        satSpin->setValue(m_texSettings.value(QStringLiteral("saturation")).toDouble(1.0));
        adjForm->addRow(tr("Saturation"), satSpin);

        hueSpin = new DragNumericEdit(&dlg);
        hueSpin->setRange(-180.0, 180.0);
        hueSpin->setDecimals(1);
        hueSpin->setSingleStep(1.0);
        hueSpin->setDragSensitivity(0.5);
        hueSpin->setSuffix(QStringLiteral("°"));
        hueSpin->setValue(m_texSettings.value(QStringLiteral("hueShift")).toDouble(0.0));
        adjForm->addRow(tr("Hue Shift"), hueSpin);
    }

    auto* invertCheck = new QCheckBox(&dlg);
    invertCheck->setChecked(m_texSettings.value(QStringLiteral("invert")).toBool(false));
    adjForm->addRow(tr("Invert"), invertCheck);

    if (!editable) {
        noMipsCheck->setEnabled(false);
        maxResCombo->setEnabled(false);
        uncompressedCheck->setEnabled(false);
        qualityCombo->setEnabled(false);
        if (flipGreenCheck) flipGreenCheck->setEnabled(false);
        scaleSpin->setEnabled(false);
        offsetSpin->setEnabled(false);
        if (satSpin) satSpin->setEnabled(false);
        if (hueSpin) hueSpin->setEnabled(false);
        invertCheck->setEnabled(false);
    }
    syncMipEnabled();

    // Footer buttons (disable default/autoDefault so pressing Enter inside a numeric field never closes the dialog)
    auto* footer = new QHBoxLayout();
    auto* resetBtn = new QPushButton(tr("Reset To Defaults"), &dlg);
    resetBtn->setAutoDefault(false);
    resetBtn->setEnabled(editable);
    footer->addWidget(resetBtn);
    footer->addStretch(1);
    auto* acceptBtn = new QPushButton(tr("Accept"), &dlg);
    acceptBtn->setAutoDefault(false);
    acceptBtn->setDefault(false);
    acceptBtn->setEnabled(editable);
    auto* cancelBtn = new QPushButton(editable ? tr("Cancel") : tr("Close"), &dlg);
    cancelBtn->setAutoDefault(false);
    footer->addWidget(acceptBtn);
    footer->addWidget(cancelBtn);
    root->addLayout(footer);

    const QJsonObject originalSettings = m_texSettings;

    auto buildSettingsObj = [&]() {
        QJsonObject next;
        if (noMipsCheck->isChecked()) next.insert(QStringLiteral("noMips"), true);
        if (mipFilterCombo->currentText() != defaultMipFilter) next.insert(QStringLiteral("mipFilter"), mipFilterCombo->currentText());
        if (std::abs(mipStrengthSpin->value() - 0.5) > 1e-4) next.insert(QStringLiteral("mipFilterStrength"), mipStrengthSpin->value());
        if (clampUCheck->isChecked()) next.insert(QStringLiteral("clampU"), true);
        if (clampVCheck->isChecked()) next.insert(QStringLiteral("clampV"), true);
        if (maxResCombo->currentData().toInt() > 0) next.insert(QStringLiteral("maxResolution"), maxResCombo->currentData().toInt());
        if (uncompressedCheck->isChecked()) next.insert(QStringLiteral("uncompressed"), true);
        if (qualityCombo->currentText() != QLatin1String("Normal")) next.insert(QStringLiteral("encodingQuality"), qualityCombo->currentText());
        if (flipGreenCheck && flipGreenCheck->isChecked()) next.insert(QStringLiteral("flipGreen"), true);
        if (std::abs(scaleSpin->value() - 1.0) > 1e-4) next.insert(QStringLiteral("brightnessScale"), scaleSpin->value());
        if (std::abs(offsetSpin->value()) > 1e-4) next.insert(QStringLiteral("brightnessOffset"), offsetSpin->value());
        if (satSpin && std::abs(satSpin->value() - 1.0) > 1e-4) next.insert(QStringLiteral("saturation"), satSpin->value());
        if (hueSpin && std::abs(hueSpin->value()) > 1e-4) next.insert(QStringLiteral("hueShift"), hueSpin->value());
        if (invertCheck->isChecked()) next.insert(QStringLiteral("invert"), true);
        return next;
    };

    QTimer liveTimer(&dlg);
    liveTimer.setSingleShot(true);
    liveTimer.setInterval(40);
    auto pushLive = [&]() {
        if (!editable) return;
        m_texSettings = buildSettingsObj();
        updateGearButtonStyle();
        updateThumbnail();
        emit textureSettingsChanged(m_spec.slotKey, m_spec.paramName, m_texSettings);
    };
    connect(&liveTimer, &QTimer::timeout, &dlg, pushLive);
    auto scheduleLive = [&]() { if (editable) liveTimer.start(); };

    connect(scaleSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [scheduleLive](double) { scheduleLive(); });
    connect(offsetSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [scheduleLive](double) { scheduleLive(); });
    if (satSpin) connect(satSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [scheduleLive](double) { scheduleLive(); });
    if (hueSpin) connect(hueSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &dlg, [scheduleLive](double) { scheduleLive(); });
    connect(invertCheck, &QCheckBox::toggled, &dlg, [scheduleLive](bool) { scheduleLive(); });
    if (flipGreenCheck) connect(flipGreenCheck, &QCheckBox::toggled, &dlg, [scheduleLive](bool) { scheduleLive(); });

    connect(resetBtn, &QPushButton::clicked, &dlg, [&]() {
        noMipsCheck->setChecked(false);
        mipFilterCombo->setCurrentText(defaultMipFilter);
        mipStrengthSpin->setValue(0.5);
        clampUCheck->setChecked(false);
        clampVCheck->setChecked(false);
        maxResCombo->setCurrentIndex(0);
        uncompressedCheck->setChecked(false);
        qualityCombo->setCurrentText(QStringLiteral("Normal"));
        if (flipGreenCheck) flipGreenCheck->setChecked(false);
        scaleSpin->setValue(1.0);
        offsetSpin->setValue(0.0);
        if (satSpin) satSpin->setValue(1.0);
        if (hueSpin) hueSpin->setValue(0.0);
        invertCheck->setChecked(false);
        scheduleLive();
    });
    connect(acceptBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted || !editable) {
        liveTimer.stop();
        if (editable && m_texSettings != originalSettings) {
            m_texSettings = originalSettings;
            updateGearButtonStyle();
            updateThumbnail();
            emit textureSettingsChanged(m_spec.slotKey, m_spec.paramName, m_texSettings);
        }
        return;
    }

    liveTimer.stop();
    m_texSettings = buildSettingsObj();
    updateGearButtonStyle();
    updateThumbnail();
    emit textureSettingsChanged(m_spec.slotKey, m_spec.paramName, m_texSettings);
}

void OpenPbrInputCard::addExtraWidget(QWidget* widget)
{
    if (!widget || !m_bodyLayout) return;
    widget->setParent(m_body);
    m_bodyLayout->addWidget(widget);
}

void OpenPbrInputCard::openInDefaultApp()
{
    const QString trimmed = m_path.trimmed();
    if (!trimmed.isEmpty()) {
        const QString resolved = TextureImage::resolvePath(trimmed, m_textureRoot);
        if (!resolved.isEmpty() && QFileInfo::exists(resolved)) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(resolved));
            return;
        }
    }
    emit previewRequested(m_spec.slotKey);
}

void OpenPbrInputCard::showThumbnailMenu(const QPoint& globalPos)
{
    const QString trimmed = m_path.trimmed();
    const QString resolved = trimmed.isEmpty() ? QString() : TextureImage::resolvePath(trimmed, m_textureRoot);
    const bool hasFile = !resolved.isEmpty() && QFileInfo::exists(resolved);

    QMenu menu(this);
    QAction* openAct = menu.addAction(tr("Open in Default App"), this, &OpenPbrInputCard::openInDefaultApp);
    openAct->setEnabled(hasFile);
    QAction* explorerAct = menu.addAction(tr("Show in Explorer"), this, [resolved] {
        QProcess::startDetached(QStringLiteral("explorer.exe"),
            {QStringLiteral("/select,") + QDir::toNativeSeparators(resolved)});
    });
    explorerAct->setEnabled(hasFile);
    menu.addAction(tr("Preview in Viewport"), this, [this] { emit previewRequested(m_spec.slotKey); });
    menu.addSeparator();
    const bool cardEditable = m_enableButton && m_enableButton->isEnabled();
    const bool editable = m_pathEdit && m_pathEdit->isEnabled();
    const bool isLinked = !m_linkInfo.isEmpty();
    QAction* linkAct = menu.addAction(isLinked ? tr("Edit Link…") : tr("Link to .pbrm / .dds…"), this, &OpenPbrInputCard::openLinkMenu);
    linkAct->setEnabled(cardEditable);
    QAction* texSetAct = menu.addAction(tr("Texture Settings…"), this, &OpenPbrInputCard::openTextureSettingsDialog);
    texSetAct->setEnabled(cardEditable && !isLinked);
    menu.addSeparator();
    QAction* fillAct = menu.addAction(tr("Fill Out Matching Maps…"), this, [this, trimmed] {
        emit fillMatchingRequested(m_spec.paramName, trimmed);
    });
    fillAct->setEnabled(editable && !trimmed.isEmpty());
    QAction* resetAct = menu.addAction(tr("Reset to Default"), this, &OpenPbrInputCard::resetToDefaults);
    resetAct->setEnabled(editable);
    fillAct->setToolTip(tr("Scan this folder for sibling maps with matching filename suffixes and plug them into their OpenPBR inputs."));
    menu.addSeparator();
    QAction* copyAct = menu.addAction(tr("Copy Path"), this, [trimmed] {
        if (QClipboard* cb = QApplication::clipboard()) cb->setText(trimmed);
    });
    copyAct->setEnabled(!trimmed.isEmpty());
    QAction* clearAct = menu.addAction(isLinked ? tr("Unlink") : tr("Clear"), this, [this] {
        const bool wasLinked = !m_linkInfo.isEmpty();
        m_linkInfo = QJsonObject{};
        m_path.clear();
        m_pathEdit->clear();
        updateLinkButtonStyle();
        updateUiState();
        updateThumbnail();
        if (wasLinked)
            emit linkChanged(m_spec.slotKey, m_spec.swapKey, m_spec.overrideKey, m_spec.paramName, QJsonObject{});
        else
            emitChange();
    });
    clearAct->setEnabled(cardEditable && (!trimmed.isEmpty() || isLinked));
    menu.exec(globalPos);
}

void OpenPbrInputCard::updateUiState()
{
    m_enableButton->setIcon(m_enabled ? QIcon(QStringLiteral(":/check.xpm")) : QIcon());
    m_enableButton->setIconSize(QSize(14, 14));
    m_title->setEnabled(m_enabled);
    m_subtitle->setVisible(m_expanded);
    m_subtitle->setEnabled(m_enabled);
    m_collapseButton->setIcon(disclosureArrowIcon(m_expanded, 14,
        m_enabled ? QColor(223, 226, 230) : QColor(140, 146, 156)));
    m_body->setVisible(m_expanded);
    m_body->setEnabled(m_enabled);

    const bool linked = !m_linkInfo.isEmpty();
    const bool hasTex = !m_path.trimmed().isEmpty();
    if (m_gearButton) m_gearButton->setEnabled(!linked);
    if (m_pathEdit) {
        m_pathEdit->setReadOnly(linked);
        if (linked) {
            const QSignalBlocker b(m_pathEdit);
            m_pathEdit->setText(tr("Linked: %1 (%2)")
                .arg(m_linkInfo.value(QStringLiteral("relativePath")).toString(),
                     m_linkInfo.value(QStringLiteral("swizzle")).toString().toUpper()));
        }
    }
    m_browseButton->setEnabled(m_enabled && !linked);
    m_clearButton->setEnabled(m_enabled && (hasTex || linked));
    if (m_numberEdit) m_numberEdit->setEnabled(m_enabled && !hasTex && !linked);
    if (m_colorEdit) m_colorEdit->setEnabled(m_enabled && !hasTex && !linked);
}

void OpenPbrInputCard::updateThumbnail()
{
    const QString trimmed = m_path.trimmed();
    if (trimmed.isEmpty()) {
        m_previewButton->setIcon(QIcon());
        m_previewButton->setText(m_spec.badge);
        m_infoLabel->hide();
        return;
    }

    const bool isLooseSource = m_isSourceFile
        || trimmed.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)
        || trimmed.endsWith(QStringLiteral(".tga"), Qt::CaseInsensitive)
        || trimmed.endsWith(QStringLiteral(".tif"), Qt::CaseInsensitive)
        || trimmed.endsWith(QStringLiteral(".tiff"), Qt::CaseInsensitive)
        || trimmed.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)
        || trimmed.endsWith(QStringLiteral(".psd"), Qt::CaseInsensitive)
        || trimmed.endsWith(QStringLiteral(".psb"), Qt::CaseInsensitive);
    const QString texRoot = m_textureRoot;
    QPointer<OpenPbrInputCard> self(this);
    QThreadPool::globalInstance()->start([self, trimmed, texRoot, isLooseSource]() {
        const TextureImage::Diagnostics info = TextureImage::inspect(trimmed, texRoot);
        QMetaObject::invokeMethod(self, [self, trimmed, isLooseSource, info]() {
            if (!self || self->m_path.trimmed() != trimmed) return;
            if (info.valid) {
                const bool isPot = (info.width > 0 && (info.width & (info.width - 1)) == 0)
                    && (info.height > 0 && (info.height & (info.height - 1)) == 0);
                const double mib = double(info.fileSize) / (1024.0 * 1024.0);
                if (isLooseSource) {
                    const QString potNote = isPot ? QString() : tr(" - non-power-of-two");
                    self->m_infoLabel->setText(tr("%1×%2 - %3 - %4 MiB (source)%5")
                        .arg(info.width).arg(info.height).arg(info.format).arg(mib, 0, 'f', 2).arg(potNote));
                } else {
                    self->m_infoLabel->setText(info.summary());
                }
                self->m_infoLabel->setStyleSheet(isPot ? QString() : QStringLiteral("color: #d4a259;"));
                self->m_infoLabel->show();
            } else {
                self->m_infoLabel->setText(tr("Unresolved texture path"));
                self->m_infoLabel->setStyleSheet(QStringLiteral("color: #d96b6b;"));
                self->m_infoLabel->show();
            }
        }, Qt::QueuedConnection);
    });

    Pbr::TextureSlotState thumbState;
    thumbState.enabled = true;
    thumbState.path = trimmed;
    if (!m_texSettings.isEmpty()) {
        thumbState.values.insert(QStringLiteral("texSettings_") + m_spec.paramName, m_texSettings);
        thumbState.values.insert(QStringLiteral("_singleInputPreview"), true);
    }
    const QSize thumbSize(42, 22);
    auto applyThumb = [this, thumbSize, trimmed](const QImage& img) {
        if (img.isNull() || m_path.trimmed() != trimmed) return;
        QImage shown = img;
        if (!m_spec.isColor && !m_spec.isNormal) {
            const QString ch = !m_linkInfo.isEmpty()
                ? m_linkInfo.value(QStringLiteral("swizzle")).toString(QStringLiteral("R")).left(1).toUpper()
                : m_sourceChannel.left(1).toUpper();
            if (ch == QLatin1String("R") || ch == QLatin1String("G")
                || ch == QLatin1String("B") || ch == QLatin1String("A")) {
                shown = TextureImage::isolateChannel(img, ch);
            }
        }
        if (shown.size() != thumbSize) {
            // Fit, don't fill: the texture keeps its own aspect ratio (a square map
            // stays square), centred on a transparent slot. Cropping it to the wide
            // 42x22 slot cut off its top and bottom.
            const QImage scaled = shown.scaled(thumbSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            QImage slot(thumbSize, QImage::Format_ARGB32_Premultiplied);
            slot.fill(Qt::transparent);
            QPainter painter(&slot);
            painter.drawImage((thumbSize.width() - scaled.width()) / 2, (thumbSize.height() - scaled.height()) / 2, scaled);
            painter.end();
            shown = slot;
        }
        m_previewButton->setIcon(QIcon(QPixmap::fromImage(shown)));
        m_previewButton->setIconSize(thumbSize);
        m_previewButton->setText(QString());
    };
    const QImage cached = TextureCache::cachedThumbnail(thumbState, m_textureRoot, thumbSize);
    if (!cached.isNull()) {
        applyThumb(cached);
    } else {
        TextureCache::requestThumbnail(thumbState, m_textureRoot, thumbSize, this, applyThumb);
    }
}

void OpenPbrInputCard::emitChange()
{
    emit inputEdited(m_spec.slotKey, m_spec.swapKey, m_spec.overrideKey, m_spec.paramName,
                     m_enabled, m_path.trimmed(), m_constantValue);
}

void OpenPbrInputCard::browseTexture()
{
    const QString startDir = !m_path.isEmpty() ? QFileInfo(m_path).absolutePath() : m_textureRoot;
    const QString chosen = QFileDialog::getOpenFileName(this, tr("Select %1 texture").arg(m_spec.title),
        startDir, tr("Images (*.png *.tga *.tif *.tiff *.exr *.psd *.psb *.dds *.jpg *.jpeg *.webp *.bmp);;All files (*.*)"));
    if (chosen.isEmpty()) return;
    m_path = chosen;
    m_pathEdit->setText(chosen);
    if (!m_enabled) {
        m_enabled = true;
        const QSignalBlocker b(m_enableButton);
        m_enableButton->setChecked(true);
    }
    updateUiState();
    updateThumbnail();
    emitChange();
}

void OpenPbrInputCard::dragEnterEvent(QDragEnterEvent* event)
{
    if (!m_enableButton || !m_enableButton->isEnabled() || !event->mimeData()->hasUrls())
        return;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (!url.isLocalFile()) continue;
        const QString f = url.toLocalFile();
        const bool isPbrm = f.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
        bool matchedPacked = false;
        if (f.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive))
            detectPackedDdsSwizzle(f, m_spec.paramName, m_spec.isNormal, m_spec.isColor, &matchedPacked);
        const bool isLinkDrop = isPbrm || matchedPacked || (f.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive) && (event->modifiers() & Qt::AltModifier));
        const bool isTexDrop = f.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".tga"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".tif"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".tiff"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".psd"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".psb"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".jpg"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".jpeg"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".webp"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".bmp"), Qt::CaseInsensitive);
        if (isLinkDrop || isTexDrop) {
            setProperty("dragHover", isLinkDrop ? QStringLiteral("link") : QStringLiteral("texture"));
            style()->unpolish(this);
            style()->polish(this);
            update();
            event->acceptProposedAction();
            return;
        }
    }
}

void OpenPbrInputCard::dragLeaveEvent(QDragLeaveEvent* event)
{
    if (!property("dragHover").toString().isEmpty()) {
        setProperty("dragHover", QVariant());
        style()->unpolish(this);
        style()->polish(this);
        update();
    }
    QFrame::dragLeaveEvent(event);
}

void OpenPbrInputCard::dropEvent(QDropEvent* event)
{
    if (!property("dragHover").toString().isEmpty()) {
        setProperty("dragHover", QVariant());
        style()->unpolish(this);
        style()->polish(this);
        update();
    }
    if (!m_enableButton || !m_enableButton->isEnabled()) return;
    auto applyLinkObj = [this](const QJsonObject& linkObj) {
        m_linkInfo = linkObj;
        m_enabled = true;
        m_path = linkObj.value(QStringLiteral("path")).toString();
        m_sourceChannel = linkObj.value(QStringLiteral("swizzle")).toString().left(1).toUpper();
        {
            const QSignalBlocker b(m_enableButton);
            m_enableButton->setChecked(true);
        }
        updateLinkButtonStyle();
        updateUiState();
        updateThumbnail();
        emit linkChanged(m_spec.slotKey, m_spec.swapKey, m_spec.overrideKey, m_spec.paramName, m_linkInfo);
    };

    for (const QUrl& url : event->mimeData()->urls()) {
        if (!url.isLocalFile()) continue;
        const QString f = QDir::fromNativeSeparators(url.toLocalFile());

        // Dropping a .pbrmsrc resolves its compiled .pbrm via compileTarget.outputPbrmPath and links from it.
        if (f.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) {
            TexturePacker::SourceCompileTarget srcTarget;
            if (TexturePacker::loadSourceFile(f, nullptr, &srcTarget)
                && !srcTarget.outputPbrmPath.isEmpty() && QFileInfo::exists(srcTarget.outputPbrmPath)) {
                QJsonObject linkObj;
                QString err;
                if (extractLinkFromPbrm(srcTarget.outputPbrmPath, m_spec.paramName, m_spec.isNormal, m_spec.isColor, &linkObj, &err))
                    applyLinkObj(linkObj);
                else
                    QMessageBox::information(this, tr("Cannot Link Input"), err);
            } else {
                QMessageBox::information(this, tr("Material Not Compiled Yet"),
                    tr("\"%1\" has not been compiled to a .pbrm yet. Compile it first so its packed .dds textures can be linked.").arg(QFileInfo(f).fileName()));
            }
            event->acceptProposedAction();
            return;
        }

        // Dropping a compiled .pbrm (from Explorer or the left-side Materials browser) links this input directly.
        if (f.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)) {
            QJsonObject linkObj;
            QString err;
            if (extractLinkFromPbrm(f, m_spec.paramName, m_spec.isNormal, m_spec.isColor, &linkObj, &err)) {
                applyLinkObj(linkObj);
            } else {
                QMessageBox::information(this, tr("Cannot Link Input"), err);
            }
            event->acceptProposedAction();
            return;
        }

        // Dropping a packed .dds auto-detects its packed channel and links it (Alt+drop forces link on any .dds).
        if (f.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive)) {
            bool matchedPacked = false;
            const QString swz = detectPackedDdsSwizzle(f, m_spec.paramName, m_spec.isNormal, m_spec.isColor, &matchedPacked);
            const bool forceLink = (event->modifiers() & Qt::AltModifier);
            if (matchedPacked || forceLink) {
                const QJsonObject linkObj{
                    {QStringLiteral("path"), f},
                    {QStringLiteral("relativePath"), computeRelativeTexturePath(f)},
                    {QStringLiteral("swizzle"), swz},
                    {QStringLiteral("srgb"), m_spec.isColor && !m_spec.isNormal},
                    {QStringLiteral("sourcePbrm"), QString()},
                };
                applyLinkObj(linkObj);
                event->acceptProposedAction();
                return;
            }
        }

        if (f.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".tga"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".dds"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".tif"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".tiff"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".exr"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".psd"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".psb"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".jpg"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".jpeg"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".webp"), Qt::CaseInsensitive)
            || f.endsWith(QStringLiteral(".bmp"), Qt::CaseInsensitive)) {
            const bool wasLinked = !m_linkInfo.isEmpty();
            m_linkInfo = QJsonObject{};
            m_path = f;
            m_pathEdit->setText(f);
            if (!m_enabled) {
                m_enabled = true;
                const QSignalBlocker b(m_enableButton);
                m_enableButton->setChecked(true);
            }
            updateLinkButtonStyle();
            updateUiState();
            updateThumbnail();
            if (wasLinked)
                emit linkChanged(m_spec.slotKey, m_spec.swapKey, m_spec.overrideKey, m_spec.paramName, QJsonObject{});
            emitChange();
            event->acceptProposedAction();
            return;
        }
    }
}
