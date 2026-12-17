#include "hotspoteditorwidget.h"

#include "dragnumericedit.h"
#include "texturecache.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSplitter>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kMinRectSize = 0.01;
constexpr int kHandleHalfSize = 4;

double snapValue(double v, int grid) {
    v = std::clamp(v, 0.0, 1.0);
    if (grid <= 0) {
        return v;
    }
    return std::clamp(std::round(v * grid) / static_cast<double>(grid), 0.0, 1.0);
}

QString nextRectName(const QVector<HotspotRect>& rects) {
    int n = rects.size() + 1;
    while (true) {
        const QString candidate = QStringLiteral("rect_%1").arg(n);
        bool exists = false;
        for (const auto& r : rects) {
            if (r.name == candidate) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            return candidate;
        }
        ++n;
    }
}

} // namespace

class HotspotCanvas final : public QWidget {
    Q_OBJECT

public:
    explicit HotspotCanvas(QWidget* parent = nullptr)
        : QWidget(parent) {
        setMinimumSize(320, 320);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void setDocument(HotspotDocument* doc) {
        m_doc = doc;
        update();
    }

    void setBackgroundImage(const QImage& image) {
        m_image = image;
        update();
    }

    void setSelectedIndex(int index) {
        m_selected = index;
        update();
    }

    void setShowGrid(bool show) {
        m_showGrid = show;
        update();
    }

    void setReadOnly(bool readOnly) {
        m_readOnly = readOnly;
        if (m_readOnly) {
            m_mode = DragMode::None;
            setCursor(Qt::ArrowCursor);
        }
        update();
    }

signals:
    void selectionChanged(int index);
    void documentModified();
    void deleteRequested();

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), QColor(0x20, 0x21, 0x24));

        const QRectF canvas = canvasRect();
        if (canvas.width() < 8.0 || canvas.height() < 8.0) {
            return;
        }

        // Checkerboard backing
        p.save();
        p.setClipRect(canvas);
        const int cell = 12;
        const int cols = static_cast<int>(std::ceil(canvas.width() / cell));
        const int rows = static_cast<int>(std::ceil(canvas.height() / cell));
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const QColor col = ((r + c) % 2 == 0) ? QColor(0x28, 0x2b, 0x31) : QColor(0x22, 0x25, 0x2a);
                p.fillRect(QRectF(canvas.left() + c * cell, canvas.top() + r * cell, cell, cell), col);
            }
        }

        if (!m_image.isNull()) {
            p.drawImage(canvas, m_image);
        } else {
            p.setPen(QColor(0x88, 0x90, 0x9b));
            p.drawText(canvas, Qt::AlignCenter,
                QStringLiteral("No Base Color texture assigned\nClick and drag to author hotspot rectangles"));
        }

        // Grid overlay
        const int grid = m_doc ? m_doc->grid : 16;
        if (m_showGrid && grid > 1) {
            QPen gridPen(QColor(255, 255, 255, 34), 1.0);
            p.setPen(gridPen);
            for (int i = 1; i < grid; ++i) {
                const double t = static_cast<double>(i) / static_cast<double>(grid);
                const double x = canvas.left() + t * canvas.width();
                const double y = canvas.top() + t * canvas.height();
                p.drawLine(QPointF(x, canvas.top()), QPointF(x, canvas.bottom()));
                p.drawLine(QPointF(canvas.left(), y), QPointF(canvas.right(), y));
            }
        }

        // Existing rectangles
        if (m_doc) {
            QFont labelFont = font();
            labelFont.setPointSize(8);
            labelFont.setBold(true);
            p.setFont(labelFont);

            for (int i = 0; i < m_doc->rectangles.size(); ++i) {
                if (i == m_selected) {
                    continue;
                }
                drawHotspotRect(p, canvas, m_doc->rectangles[i], false);
            }
            if (m_selected >= 0 && m_selected < m_doc->rectangles.size()) {
                drawHotspotRect(p, canvas, m_doc->rectangles[m_selected], true);
            }
        }

        // Rubber-band creation preview
        if (m_mode == DragMode::Create) {
            const QRectF uv = normalizedUvRect(m_createAnchorUv, m_createCurrentUv);
            const QRectF screen = uvToScreen(canvas, uv);
            p.fillRect(screen, QColor(0xff, 0xaa, 0x40, 55));
            p.setPen(QPen(QColor(0xff, 0xaa, 0x40), 1.5, Qt::DashLine));
            p.drawRect(screen);
        }

        p.restore();

        // Outer canvas border
        p.setPen(QPen(QColor(0x3a, 0x3d, 0x42), 1.0));
        p.drawRect(canvas);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton || !m_doc) {
            QWidget::mousePressEvent(event);
            return;
        }
        setFocus(Qt::MouseFocusReason);

        const QRectF canvas = canvasRect();
        if (!canvas.contains(event->position())) {
            return;
        }

        const QPointF pos = event->position();

        // 1. Check resize handles on currently selected rect
        if (!m_readOnly && m_selected >= 0 && m_selected < m_doc->rectangles.size()) {
            const Handle h = hitTestHandle(canvas, m_doc->rectangles[m_selected], pos);
            if (h != Handle::None) {
                m_mode = DragMode::Resize;
                m_activeHandle = h;
                m_dragStartRect = m_doc->rectangles[m_selected];
                m_dragStartUv = screenToUv(canvas, pos);
                return;
            }
        }

        // 2. Check hit inside any existing rect (topmost / selected first)
        int hitIndex = -1;
        if (m_selected >= 0 && m_selected < m_doc->rectangles.size()) {
            const QRectF r = uvToScreen(canvas, rectToUv(m_doc->rectangles[m_selected]));
            if (r.contains(pos)) {
                hitIndex = m_selected;
            }
        }
        if (hitIndex < 0) {
            for (int i = m_doc->rectangles.size() - 1; i >= 0; --i) {
                const QRectF r = uvToScreen(canvas, rectToUv(m_doc->rectangles[i]));
                if (r.contains(pos)) {
                    hitIndex = i;
                    break;
                }
            }
        }

        if (hitIndex >= 0) {
            if (hitIndex != m_selected) {
                m_selected = hitIndex;
                emit selectionChanged(m_selected);
            }
            if (!m_readOnly) {
                m_mode = DragMode::Move;
                m_dragStartRect = m_doc->rectangles[m_selected];
                m_dragStartUv = screenToUv(canvas, pos);
            }
            update();
            return;
        }

        // 3. Empty space: start creating a new rect
        if (!m_readOnly) {
            const int grid = m_doc->grid;
            const QPointF uv = screenToUv(canvas, pos);
            m_createAnchorUv = QPointF(snapValue(uv.x(), grid), snapValue(uv.y(), grid));
            m_createCurrentUv = m_createAnchorUv;
            m_mode = DragMode::Create;
            update();
        } else if (m_selected != -1) {
            m_selected = -1;
            emit selectionChanged(-1);
            update();
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (!m_doc) {
            return;
        }
        const QRectF canvas = canvasRect();
        const QPointF pos = event->position();

        if (m_mode == DragMode::None) {
            updateHoverCursor(canvas, pos);
            return;
        }
        if (m_readOnly) {
            return;
        }

        const int grid = m_doc->grid;
        const QPointF uv = screenToUv(canvas, pos);

        if (m_mode == DragMode::Create) {
            m_createCurrentUv = QPointF(snapValue(uv.x(), grid), snapValue(uv.y(), grid));
            update();
            return;
        }

        if (m_selected < 0 || m_selected >= m_doc->rectangles.size()) {
            return;
        }

        HotspotRect& target = m_doc->rectangles[m_selected];
        if (m_mode == DragMode::Move) {
            const double dx = uv.x() - m_dragStartUv.x();
            const double dy = uv.y() - m_dragStartUv.y();
            double nx = snapValue(m_dragStartRect.x + dx, grid);
            double ny = snapValue(m_dragStartRect.y + dy, grid);
            nx = std::clamp(nx, 0.0, std::max(0.0, 1.0 - m_dragStartRect.w));
            ny = std::clamp(ny, 0.0, std::max(0.0, 1.0 - m_dragStartRect.h));
            target.x = nx;
            target.y = ny;
            emit documentModified();
            update();
            return;
        }

        if (m_mode == DragMode::Resize) {
            double left = m_dragStartRect.x;
            double top = m_dragStartRect.y;
            double right = m_dragStartRect.x + m_dragStartRect.w;
            double bottom = m_dragStartRect.y + m_dragStartRect.h;
            const double minStep = (grid > 0) ? (1.0 / static_cast<double>(grid)) : kMinRectSize;
            const double sx = snapValue(uv.x(), grid);
            const double sy = snapValue(uv.y(), grid);

            switch (m_activeHandle) {
            case Handle::TopLeft:
                left = std::min(sx, right - minStep);
                top = std::min(sy, bottom - minStep);
                break;
            case Handle::TopRight:
                right = std::max(sx, left + minStep);
                top = std::min(sy, bottom - minStep);
                break;
            case Handle::BottomLeft:
                left = std::min(sx, right - minStep);
                bottom = std::max(sy, top + minStep);
                break;
            case Handle::BottomRight:
                right = std::max(sx, left + minStep);
                bottom = std::max(sy, top + minStep);
                break;
            case Handle::None:
                break;
            }

            target.x = std::clamp(left, 0.0, 1.0 - minStep);
            target.y = std::clamp(top, 0.0, 1.0 - minStep);
            target.w = std::clamp(right - target.x, minStep, 1.0 - target.x);
            target.h = std::clamp(bottom - target.y, minStep, 1.0 - target.y);
            emit documentModified();
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton || !m_doc) {
            QWidget::mouseReleaseEvent(event);
            return;
        }
        if (m_mode == DragMode::Create && !m_readOnly) {
            const QRectF uv = normalizedUvRect(m_createAnchorUv, m_createCurrentUv);
            if (uv.width() >= kMinRectSize && uv.height() >= kMinRectSize) {
                HotspotRect rect;
                rect.name = nextRectName(m_doc->rectangles);
                rect.x = uv.x();
                rect.y = uv.y();
                rect.w = uv.width();
                rect.h = uv.height();
                m_doc->rectangles.push_back(rect);
                m_selected = m_doc->rectangles.size() - 1;
                emit documentModified();
                emit selectionChanged(m_selected);
            } else if (m_selected != -1) {
                m_selected = -1;
                emit selectionChanged(-1);
            }
        }
        m_mode = DragMode::None;
        m_activeHandle = Handle::None;
        update();
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (!m_readOnly && (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace)) {
            if (m_selected >= 0) {
                emit deleteRequested();
                return;
            }
        }
        QWidget::keyPressEvent(event);
    }

private:
    enum class DragMode { None, Create, Move, Resize };
    enum class Handle { None, TopLeft, TopRight, BottomLeft, BottomRight };

    QRectF canvasRect() const {
        const double pad = 10.0;
        const double availW = std::max(0.0, static_cast<double>(width()) - pad * 2.0);
        const double availH = std::max(0.0, static_cast<double>(height()) - pad * 2.0);
        const double side = std::min(availW, availH);
        const double left = (static_cast<double>(width()) - side) * 0.5;
        const double top = (static_cast<double>(height()) - side) * 0.5;
        return QRectF(left, top, side, side);
    }

    static QRectF rectToUv(const HotspotRect& r) {
        return QRectF(r.x, r.y, r.w, r.h);
    }

    static QRectF normalizedUvRect(const QPointF& a, const QPointF& b) {
        const double x0 = std::clamp(std::min(a.x(), b.x()), 0.0, 1.0);
        const double y0 = std::clamp(std::min(a.y(), b.y()), 0.0, 1.0);
        const double x1 = std::clamp(std::max(a.x(), b.x()), 0.0, 1.0);
        const double y1 = std::clamp(std::max(a.y(), b.y()), 0.0, 1.0);
        return QRectF(x0, y0, x1 - x0, y1 - y0);
    }

    static QRectF uvToScreen(const QRectF& canvas, const QRectF& uv) {
        return QRectF(canvas.left() + uv.x() * canvas.width(),
            canvas.top() + uv.y() * canvas.height(),
            uv.width() * canvas.width(),
            uv.height() * canvas.height());
    }

    static QPointF screenToUv(const QRectF& canvas, const QPointF& pos) {
        if (canvas.width() <= 0.0 || canvas.height() <= 0.0) {
            return QPointF(0.0, 0.0);
        }
        return QPointF(std::clamp((pos.x() - canvas.left()) / canvas.width(), 0.0, 1.0),
            std::clamp((pos.y() - canvas.top()) / canvas.height(), 0.0, 1.0));
    }

    static QRectF handleRect(const QPointF& center) {
        return QRectF(center.x() - kHandleHalfSize, center.y() - kHandleHalfSize,
            kHandleHalfSize * 2.0, kHandleHalfSize * 2.0);
    }

    static Handle hitTestHandle(const QRectF& canvas, const HotspotRect& r, const QPointF& pos) {
        const QRectF screen = uvToScreen(canvas, rectToUv(r));
        const double hitPad = 3.0;
        if (handleRect(screen.topLeft()).adjusted(-hitPad, -hitPad, hitPad, hitPad).contains(pos)) {
            return Handle::TopLeft;
        }
        if (handleRect(screen.topRight()).adjusted(-hitPad, -hitPad, hitPad, hitPad).contains(pos)) {
            return Handle::TopRight;
        }
        if (handleRect(screen.bottomLeft()).adjusted(-hitPad, -hitPad, hitPad, hitPad).contains(pos)) {
            return Handle::BottomLeft;
        }
        if (handleRect(screen.bottomRight()).adjusted(-hitPad, -hitPad, hitPad, hitPad).contains(pos)) {
            return Handle::BottomRight;
        }
        return Handle::None;
    }

    void updateHoverCursor(const QRectF& canvas, const QPointF& pos) {
        if (m_readOnly || !m_doc || !canvas.contains(pos)) {
            setCursor(Qt::ArrowCursor);
            return;
        }
        if (m_selected >= 0 && m_selected < m_doc->rectangles.size()) {
            const Handle h = hitTestHandle(canvas, m_doc->rectangles[m_selected], pos);
            if (h == Handle::TopLeft || h == Handle::BottomRight) {
                setCursor(Qt::SizeFDiagCursor);
                return;
            }
            if (h == Handle::TopRight || h == Handle::BottomLeft) {
                setCursor(Qt::SizeBDiagCursor);
                return;
            }
        }
        for (int i = m_doc->rectangles.size() - 1; i >= 0; --i) {
            if (uvToScreen(canvas, rectToUv(m_doc->rectangles[i])).contains(pos)) {
                setCursor(Qt::SizeAllCursor);
                return;
            }
        }
        setCursor(Qt::CrossCursor);
    }

    void drawHotspotRect(QPainter& p, const QRectF& canvas, const HotspotRect& r, bool selected) const {
        const QRectF screen = uvToScreen(canvas, rectToUv(r));
        const QColor fill = selected ? QColor(0xff, 0xaa, 0x40, 56) : QColor(0x2d, 0x48, 0x66, 72);
        const QColor border = selected ? QColor(0xff, 0xaa, 0x40) : QColor(0x6d, 0xa0, 0xd9);
        p.fillRect(screen, fill);
        p.setPen(QPen(border, selected ? 2.0 : 1.5));
        p.drawRect(screen);

        if (screen.width() >= 28.0 && screen.height() >= 16.0) {
            QString label = r.name;
            if (r.tileU || r.tileV) {
                QString flags;
                if (r.tileU) flags += QStringLiteral("U");
                if (r.tileV) flags += QStringLiteral("V");
                label += QStringLiteral(" [%1]").arg(flags);
            }
            p.setPen(QColor(0, 0, 0, 190));
            p.drawText(screen.translated(1.0, 1.0), Qt::AlignCenter, label);
            p.setPen(selected ? QColor(0xff, 0xe4, 0xb8) : QColor(0xe6, 0xec, 0xf5));
            p.drawText(screen, Qt::AlignCenter, label);
        }

        if (selected && !m_readOnly) {
            const QPointF corners[4] = {
                screen.topLeft(), screen.topRight(), screen.bottomLeft(), screen.bottomRight()
            };
            p.setPen(QPen(QColor(0x18, 0x1a, 0x1f), 1.0));
            p.setBrush(QColor(0xff, 0xaa, 0x40));
            for (const QPointF& c : corners) {
                p.drawRect(handleRect(c));
            }
            p.setBrush(Qt::NoBrush);
        }
    }

    HotspotDocument* m_doc = nullptr;
    QImage m_image;
    int m_selected = -1;
    bool m_showGrid = true;
    bool m_readOnly = false;
    DragMode m_mode = DragMode::None;
    Handle m_activeHandle = Handle::None;
    HotspotRect m_dragStartRect;
    QPointF m_dragStartUv;
    QPointF m_createAnchorUv;
    QPointF m_createCurrentUv;
};

HotspotEditorWidget::HotspotEditorWidget(QWidget* parent)
    : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    // Top toolbar card
    auto* toolbarCard = new QFrame(this);
    toolbarCard->setObjectName(QStringLiteral("Card"));
    auto* toolbarLayout = new QHBoxLayout(toolbarCard);
    toolbarLayout->setContentsMargins(6, 6, 6, 6);
    toolbarLayout->setSpacing(6);

    auto* fileLabel = new QLabel(QStringLiteral("Hotspot file"), toolbarCard);
    toolbarLayout->addWidget(fileLabel);

    m_pathEdit = new QLineEdit(toolbarCard);
    m_pathEdit->setReadOnly(true);
    m_pathEdit->setPlaceholderText(QStringLiteral("No .hotspot file linked — click New… or Open…"));
    toolbarLayout->addWidget(m_pathEdit, 1);

    m_newButton = new QPushButton(QStringLiteral("New…"), toolbarCard);
    m_openButton = new QPushButton(QStringLiteral("Open…"), toolbarCard);
    m_saveButton = new QPushButton(QStringLiteral("Save"), toolbarCard);
    m_saveButton->setEnabled(false);
    toolbarLayout->addWidget(m_newButton);
    toolbarLayout->addWidget(m_openButton);
    toolbarLayout->addWidget(m_saveButton);

    auto* gridLabel = new QLabel(QStringLiteral("Grid"), toolbarCard);
    toolbarLayout->addWidget(gridLabel);

    m_gridCombo = new QComboBox(toolbarCard);
    m_gridCombo->addItem(QStringLiteral("Off"), 0);
    m_gridCombo->addItem(QStringLiteral("4×4"), 4);
    m_gridCombo->addItem(QStringLiteral("8×8"), 8);
    m_gridCombo->addItem(QStringLiteral("16×16"), 16);
    m_gridCombo->addItem(QStringLiteral("32×32"), 32);
    m_gridCombo->addItem(QStringLiteral("64×64"), 64);
    m_gridCombo->setCurrentIndex(3);
    toolbarLayout->addWidget(m_gridCombo);

    m_showGridCheck = new QCheckBox(QStringLiteral("Show grid"), toolbarCard);
    m_showGridCheck->setChecked(true);
    toolbarLayout->addWidget(m_showGridCheck);

    root->addWidget(toolbarCard);

    // Main split area: Canvas (left) + Inspector (right)
    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    auto* canvasCard = new QFrame(splitter);
    canvasCard->setObjectName(QStringLiteral("Card"));
    auto* canvasLayout = new QVBoxLayout(canvasCard);
    canvasLayout->setContentsMargins(6, 6, 6, 6);
    m_canvas = new HotspotCanvas(canvasCard);
    m_canvas->setDocument(&m_doc);
    canvasLayout->addWidget(m_canvas, 1);

    auto* inspectorCard = new QFrame(splitter);
    inspectorCard->setObjectName(QStringLiteral("Card"));
    inspectorCard->setMinimumWidth(280);
    auto* inspectorLayout = new QVBoxLayout(inspectorCard);
    inspectorLayout->setContentsMargins(6, 6, 6, 6);
    inspectorLayout->setSpacing(6);

    auto* listTitle = new QLabel(QStringLiteral("Rectangles"), inspectorCard);
    listTitle->setObjectName(QStringLiteral("SectionTitle"));
    inspectorLayout->addWidget(listTitle);

    auto* listActions = new QHBoxLayout();
    listActions->setSpacing(6);
    m_addButton = new QPushButton(QStringLiteral("Add"), inspectorCard);
    m_duplicateButton = new QPushButton(QStringLiteral("Duplicate"), inspectorCard);
    m_deleteButton = new QPushButton(QStringLiteral("Delete"), inspectorCard);
    listActions->addWidget(m_addButton);
    listActions->addWidget(m_duplicateButton);
    listActions->addWidget(m_deleteButton);
    listActions->addStretch(1);
    inspectorLayout->addLayout(listActions);

    m_rectList = new QListWidget(inspectorCard);
    m_rectList->setMinimumHeight(130);
    inspectorLayout->addWidget(m_rectList, 1);

    m_inspectorForm = new QWidget(inspectorCard);
    auto* form = new QFormLayout(m_inspectorForm);
    form->setContentsMargins(0, 3, 0, 0);
    form->setSpacing(6);

    m_nameEdit = new QLineEdit(m_inspectorForm);
    m_tagEdit = new QLineEdit(m_inspectorForm);
    m_tagEdit->setPlaceholderText(QStringLiteral("e.g. trim, panel, bevel"));

    auto makeCoordSpin = [this]() {
        auto* spin = new DragNumericEdit(m_inspectorForm);
        spin->setRange(0.0, 1.0);
        spin->setDecimals(4);
        spin->setSingleStep(0.01);
        spin->setDragSensitivity(0.005);
        return spin;
    };
    m_xSpin = makeCoordSpin();
    m_ySpin = makeCoordSpin();
    m_wSpin = makeCoordSpin();
    m_hSpin = makeCoordSpin();
    m_wSpin->setRange(kMinRectSize, 1.0);
    m_hSpin->setRange(kMinRectSize, 1.0);

    m_tileUCheck = new QCheckBox(QStringLiteral("Tile horizontally (U)"), m_inspectorForm);
    m_tileVCheck = new QCheckBox(QStringLiteral("Tile vertically (V)"), m_inspectorForm);
    m_allowRotateCheck = new QCheckBox(QStringLiteral("Allow 90° rotation"), m_inspectorForm);
    m_allowMirrorCheck = new QCheckBox(QStringLiteral("Allow UV mirroring"), m_inspectorForm);

    form->addRow(QStringLiteral("Name"), m_nameEdit);
    form->addRow(QStringLiteral("Tag"), m_tagEdit);
    form->addRow(QStringLiteral("X"), m_xSpin);
    form->addRow(QStringLiteral("Y"), m_ySpin);
    form->addRow(QStringLiteral("Width"), m_wSpin);
    form->addRow(QStringLiteral("Height"), m_hSpin);
    form->addRow(QString(), m_tileUCheck);
    form->addRow(QString(), m_tileVCheck);
    form->addRow(QString(), m_allowRotateCheck);
    form->addRow(QString(), m_allowMirrorCheck);

    inspectorLayout->addWidget(m_inspectorForm);

    splitter->addWidget(canvasCard);
    splitter->addWidget(inspectorCard);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    root->addWidget(splitter, 1);

    // Wire signals
    connect(m_newButton, &QPushButton::clicked, this, &HotspotEditorWidget::createNewFile);
    connect(m_openButton, &QPushButton::clicked, this, &HotspotEditorWidget::openExistingFile);
    connect(m_saveButton, &QPushButton::clicked, this, &HotspotEditorWidget::saveCurrentFile);

    connect(m_gridCombo, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (m_updatingUi || idx < 0) return;
        m_doc.grid = m_gridCombo->itemData(idx).toInt();
        setDirty(true);
        m_canvas->update();
    });
    connect(m_showGridCheck, &QCheckBox::toggled, m_canvas, &HotspotCanvas::setShowGrid);

    connect(m_canvas, &HotspotCanvas::selectionChanged, this, [this](int idx) {
        m_selectedIndex = idx;
        m_updatingUi = true;
        m_rectList->setCurrentRow(idx);
        m_updatingUi = false;
        syncInspectorFromSelection();
    });
    connect(m_canvas, &HotspotCanvas::documentModified, this, [this]() {
        setDirty(true);
        syncRectList();
        syncInspectorFromSelection();
    });
    connect(m_canvas, &HotspotCanvas::deleteRequested, this, [this]() {
        if (m_deleteButton->isEnabled()) {
            m_deleteButton->click();
        }
    });

    connect(m_rectList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_updatingUi) return;
        m_selectedIndex = row;
        m_canvas->setSelectedIndex(row);
        syncInspectorFromSelection();
    });

    connect(m_addButton, &QPushButton::clicked, this, [this]() {
        if (m_readOnly) return;
        HotspotRect r;
        r.name = nextRectName(m_doc.rectangles);
        m_doc.rectangles.push_back(r);
        m_selectedIndex = m_doc.rectangles.size() - 1;
        setDirty(true);
        syncRectList();
        m_canvas->setSelectedIndex(m_selectedIndex);
        syncInspectorFromSelection();
    });

    connect(m_duplicateButton, &QPushButton::clicked, this, [this]() {
        if (m_readOnly || m_selectedIndex < 0 || m_selectedIndex >= m_doc.rectangles.size()) return;
        HotspotRect copy = m_doc.rectangles[m_selectedIndex];
        copy.name = nextRectName(m_doc.rectangles);
        const double step = (m_doc.grid > 0) ? (1.0 / static_cast<double>(m_doc.grid)) : 0.05;
        copy.x = std::clamp(copy.x + step, 0.0, std::max(0.0, 1.0 - copy.w));
        copy.y = std::clamp(copy.y + step, 0.0, std::max(0.0, 1.0 - copy.h));
        m_doc.rectangles.push_back(copy);
        m_selectedIndex = m_doc.rectangles.size() - 1;
        setDirty(true);
        syncRectList();
        m_canvas->setSelectedIndex(m_selectedIndex);
        syncInspectorFromSelection();
    });

    connect(m_deleteButton, &QPushButton::clicked, this, [this]() {
        if (m_readOnly || m_selectedIndex < 0 || m_selectedIndex >= m_doc.rectangles.size()) return;
        m_doc.rectangles.removeAt(m_selectedIndex);
        if (m_selectedIndex >= m_doc.rectangles.size()) {
            m_selectedIndex = m_doc.rectangles.size() - 1;
        }
        setDirty(true);
        syncRectList();
        m_canvas->setSelectedIndex(m_selectedIndex);
        syncInspectorFromSelection();
    });

    auto wireEdit = [this]() {
        if (!m_updatingUi) {
            applyInspectorToSelection();
        }
    };
    connect(m_nameEdit, &QLineEdit::textEdited, this, wireEdit);
    connect(m_tagEdit, &QLineEdit::textEdited, this, wireEdit);
    connect(m_xSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [wireEdit](double) { wireEdit(); });
    connect(m_ySpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [wireEdit](double) { wireEdit(); });
    connect(m_wSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [wireEdit](double) { wireEdit(); });
    connect(m_hSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [wireEdit](double) { wireEdit(); });
    connect(m_tileUCheck, &QCheckBox::toggled, this, [wireEdit](bool) { wireEdit(); });
    connect(m_tileVCheck, &QCheckBox::toggled, this, [wireEdit](bool) { wireEdit(); });
    connect(m_allowRotateCheck, &QCheckBox::toggled, this, [wireEdit](bool) { wireEdit(); });
    connect(m_allowMirrorCheck, &QCheckBox::toggled, this, [wireEdit](bool) { wireEdit(); });

    syncInspectorFromSelection();
}

void HotspotEditorWidget::setMaterialContext(const QString& materialFilePath,
    const QString& textureRoot,
    const Pbr::TextureSlotState& baseColorSlot,
    const QString& hotspotFileSetting,
    bool readOnly) {
    m_materialFilePath = materialFilePath;
    m_textureRoot = textureRoot;
    m_baseColorSlot = baseColorSlot;
    setReadOnly(readOnly);
    refreshTexturePreview();

    const QString resolved = resolveHotspotSetting(hotspotFileSetting);
    if (!resolved.isEmpty() && QFileInfo::exists(resolved)) {
        loadFromPath(resolved);
    } else if (!hotspotFileSetting.isEmpty()) {
        m_currentFilePath = resolved;
        m_pathEdit->setText(hotspotFileSetting);
        m_doc = HotspotDocument{};
        m_selectedIndex = -1;
        setDirty(false);
        syncFromDocument();
    } else {
        // Also check for a sibling <materialBaseName>.hotspot when inspecting compiled .pbrm
        QString sibling;
        if (!materialFilePath.isEmpty()) {
            const QFileInfo fi(materialFilePath);
            const QString candidate = fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".hotspot"));
            if (QFileInfo::exists(candidate)) {
                sibling = candidate;
            }
        }
        if (!sibling.isEmpty()) {
            loadFromPath(sibling);
        } else {
            m_currentFilePath.clear();
            m_pathEdit->clear();
            m_doc = HotspotDocument{};
            m_selectedIndex = -1;
            setDirty(false);
            syncFromDocument();
        }
    }
}

void HotspotEditorWidget::setReadOnly(bool readOnly) {
    m_readOnly = readOnly;
    m_canvas->setReadOnly(readOnly);
    m_newButton->setEnabled(!readOnly);
    m_openButton->setEnabled(!readOnly);
    m_saveButton->setEnabled(!readOnly && m_dirty);
    m_gridCombo->setEnabled(!readOnly);
    m_addButton->setEnabled(!readOnly);
    syncInspectorFromSelection();
}

QString HotspotEditorWidget::resolvedHotspotPath() const {
    return m_currentFilePath;
}

void HotspotEditorWidget::refreshTexturePreview() {
    if (m_baseColorSlot.path.trimmed().isEmpty()) {
        m_canvas->setBackgroundImage(QImage());
        return;
    }
    bool isFullRes = false;
    const QImage cached = TextureCache::cachedPackedImage(m_baseColorSlot, m_textureRoot, -1, &isFullRes);
    if (!cached.isNull()) {
        m_canvas->setBackgroundImage(cached);
    }
    if (!isFullRes) {
        TextureCache::requestPackedImage(m_baseColorSlot, m_textureRoot, -1, this, [this]() {
            bool full = false;
            const QImage img = TextureCache::cachedPackedImage(m_baseColorSlot, m_textureRoot, -1, &full);
            if (!img.isNull()) {
                m_canvas->setBackgroundImage(img);
            }
        });
    }
}

void HotspotEditorWidget::loadFromPath(const QString& filePath) {
    QString err;
    HotspotDocument loaded;
    if (!loaded.load(filePath, &err)) {
        emit statusMessageRequested(QStringLiteral("Failed to load hotspot file: %1").arg(err));
        return;
    }
    m_doc = loaded;
    m_currentFilePath = QFileInfo(filePath).absoluteFilePath();
    m_pathEdit->setText(toAuthoredPath(m_currentFilePath));
    m_selectedIndex = m_doc.rectangles.isEmpty() ? -1 : 0;
    setDirty(false);
    syncFromDocument();
}

bool HotspotEditorWidget::confirmDiscardUnsavedChanges() {
    if (!m_dirty || m_readOnly)
        return true;
    const auto choice = QMessageBox::question(
        this,
        QStringLiteral("Unsaved Hotspot Layout"),
        QStringLiteral("The current hotspot layout has unsaved changes.\nSave before continuing?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (choice == QMessageBox::Cancel)
        return false;
    if (choice == QMessageBox::Save) {
        saveCurrentFile();
        return !m_dirty;
    }
    return true;
}

void HotspotEditorWidget::createNewFile() {
    if (m_readOnly) return;
    if (!confirmDiscardUnsavedChanges()) return;
    QString suggestedDir = QDir::currentPath();
    QString suggestedName = QStringLiteral("material.hotspot");
    if (!m_materialFilePath.isEmpty()) {
        const QFileInfo fi(m_materialFilePath);
        suggestedDir = fi.absolutePath();
        suggestedName = fi.completeBaseName() + QStringLiteral(".hotspot");
    }
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("Create Hotspot Layout"),
        QDir(suggestedDir).filePath(suggestedName),
        QStringLiteral("Hotspot Layouts (*.hotspot);;All Files (*.*)"));
    if (path.isEmpty()) return;

    const QString finalPath = path.endsWith(QStringLiteral(".hotspot"), Qt::CaseInsensitive)
        ? path
        : path + QStringLiteral(".hotspot");

    QString err;
    if (!m_doc.save(finalPath, &err)) {
        QMessageBox::warning(this, QStringLiteral("Hotspot Save Failed"), err);
        return;
    }
    m_currentFilePath = QFileInfo(finalPath).absoluteFilePath();
    const QString authored = toAuthoredPath(m_currentFilePath);
    m_pathEdit->setText(authored);
    setDirty(false);
    emit hotspotFileChanged(authored);
    emit statusMessageRequested(QStringLiteral("Created hotspot layout: %1").arg(QFileInfo(finalPath).fileName()));
}

void HotspotEditorWidget::openExistingFile() {
    if (m_readOnly) return;
    if (!confirmDiscardUnsavedChanges()) return;
    const QString startDir = !m_materialFilePath.isEmpty()
        ? QFileInfo(m_materialFilePath).absolutePath()
        : QDir::currentPath();
    const QString path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("Open Hotspot Layout"),
        startDir,
        QStringLiteral("Hotspot Layouts (*.hotspot);;All Files (*.*)"));
    if (path.isEmpty()) return;

    const QString prev = m_currentFilePath;
    loadFromPath(path);
    if (m_currentFilePath != prev && !m_currentFilePath.isEmpty())
        emit hotspotFileChanged(toAuthoredPath(m_currentFilePath));
}

void HotspotEditorWidget::saveCurrentFile() {
    if (m_readOnly) return;
    if (m_currentFilePath.isEmpty()) {
        createNewFile();
        return;
    }
    QString err;
    if (!m_doc.save(m_currentFilePath, &err)) {
        QMessageBox::warning(this, QStringLiteral("Hotspot Save Failed"), err);
        return;
    }
    setDirty(false);
    emit statusMessageRequested(QStringLiteral("Saved %1").arg(QFileInfo(m_currentFilePath).fileName()));
}

void HotspotEditorWidget::syncFromDocument() {
    m_updatingUi = true;
    int gridIdx = m_gridCombo->findData(m_doc.grid);
    if (gridIdx < 0) gridIdx = 3;
    m_gridCombo->setCurrentIndex(gridIdx);
    m_updatingUi = false;

    syncRectList();
    m_canvas->setSelectedIndex(m_selectedIndex);
    m_canvas->update();
    syncInspectorFromSelection();
}

void HotspotEditorWidget::syncRectList() {
    m_updatingUi = true;
    m_rectList->clear();
    for (const auto& r : m_doc.rectangles) {
        QString label = QStringLiteral("%1  (%2, %3 - %4×%5)")
            .arg(r.name)
            .arg(r.x, 0, 'f', 2)
            .arg(r.y, 0, 'f', 2)
            .arg(r.w, 0, 'f', 2)
            .arg(r.h, 0, 'f', 2);
        if (!r.tag.isEmpty()) {
            label += QStringLiteral("  #%1").arg(r.tag);
        }
        m_rectList->addItem(label);
    }
    if (m_selectedIndex >= 0 && m_selectedIndex < m_rectList->count()) {
        m_rectList->setCurrentRow(m_selectedIndex);
    }
    m_updatingUi = false;
}

void HotspotEditorWidget::syncInspectorFromSelection() {
    const bool hasSel = m_selectedIndex >= 0 && m_selectedIndex < m_doc.rectangles.size();
    m_duplicateButton->setEnabled(!m_readOnly && hasSel);
    m_deleteButton->setEnabled(!m_readOnly && hasSel);
    m_inspectorForm->setEnabled(hasSel && !m_readOnly);

    m_updatingUi = true;
    if (hasSel) {
        const HotspotRect& r = m_doc.rectangles[m_selectedIndex];
        m_nameEdit->setText(r.name);
        m_tagEdit->setText(r.tag);
        m_xSpin->setValue(r.x);
        m_ySpin->setValue(r.y);
        m_wSpin->setValue(r.w);
        m_hSpin->setValue(r.h);
        m_tileUCheck->setChecked(r.tileU);
        m_tileVCheck->setChecked(r.tileV);
        m_allowRotateCheck->setChecked(r.allowRotate);
        m_allowMirrorCheck->setChecked(r.allowMirror);
    } else {
        m_nameEdit->clear();
        m_tagEdit->clear();
        m_xSpin->setValue(0.0);
        m_ySpin->setValue(0.0);
        m_wSpin->setValue(0.25);
        m_hSpin->setValue(0.25);
        m_tileUCheck->setChecked(false);
        m_tileVCheck->setChecked(false);
        m_allowRotateCheck->setChecked(true);
        m_allowMirrorCheck->setChecked(true);
    }
    m_updatingUi = false;
}

void HotspotEditorWidget::applyInspectorToSelection() {
    if (m_readOnly || m_selectedIndex < 0 || m_selectedIndex >= m_doc.rectangles.size()) {
        return;
    }
    HotspotRect& r = m_doc.rectangles[m_selectedIndex];
    r.name = m_nameEdit->text().trimmed().isEmpty() ? QStringLiteral("rect") : m_nameEdit->text().trimmed();
    r.tag = m_tagEdit->text().trimmed();
    r.x = std::clamp(m_xSpin->value(), 0.0, 1.0 - kMinRectSize);
    r.y = std::clamp(m_ySpin->value(), 0.0, 1.0 - kMinRectSize);
    r.w = std::clamp(m_wSpin->value(), kMinRectSize, 1.0 - r.x);
    r.h = std::clamp(m_hSpin->value(), kMinRectSize, 1.0 - r.y);
    r.tileU = m_tileUCheck->isChecked();
    r.tileV = m_tileVCheck->isChecked();
    r.allowRotate = m_allowRotateCheck->isChecked();
    r.allowMirror = m_allowMirrorCheck->isChecked();

    setDirty(true);
    syncRectList();
    m_canvas->update();
}

void HotspotEditorWidget::setDirty(bool dirty) {
    m_dirty = dirty;
    m_saveButton->setEnabled(!m_readOnly && (m_dirty || (m_currentFilePath.isEmpty() && !m_doc.rectangles.isEmpty())));
    m_saveButton->setText(m_dirty ? QStringLiteral("Save *") : QStringLiteral("Save"));
}

QString HotspotEditorWidget::toAuthoredPath(const QString& absolutePath) const {
    if (absolutePath.isEmpty()) return {};
    if (!m_materialFilePath.isEmpty()) {
        const QDir baseDir = QFileInfo(m_materialFilePath).absoluteDir();
        const QString rel = baseDir.relativeFilePath(absolutePath);
        if (!rel.startsWith(QStringLiteral("../..")) && !QDir::isAbsolutePath(rel)) {
            return QDir::fromNativeSeparators(rel);
        }
    }
    return QDir::fromNativeSeparators(absolutePath);
}

QString HotspotEditorWidget::resolveHotspotSetting(const QString& setting) const {
    const QString trimmed = setting.trimmed();
    if (trimmed.isEmpty()) return {};
    if (QFileInfo(trimmed).isAbsolute()) {
        return QFileInfo(trimmed).absoluteFilePath();
    }
    if (!m_materialFilePath.isEmpty()) {
        return QFileInfo(QFileInfo(m_materialFilePath).absoluteDir().filePath(trimmed)).absoluteFilePath();
    }
    return QFileInfo(trimmed).absoluteFilePath();
}

#include "hotspoteditorwidget.moc"
