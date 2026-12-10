#include "colorrampwidget.h"

#include "dragnumericedit.h"

#include <QColorDialog>
#include <QComboBox>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

class ColorRampWidget::RampBar final : public QWidget {
public:
    explicit RampBar(ColorRampWidget* owner) : QWidget(owner), m_owner(owner)
    {
        setFixedHeight(26);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        setToolTip(tr("Center (0.0, left) → Edge (1.0, right). Drag stops to move; double-click to add a stop."));
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRectF barRect(6.0, 2.0, qMax(10.0, width() - 12.0), height() - 10.0);

        // Checkerboard background so weight = 0 gaps read clearly.
        p.save();
        p.setClipRect(barRect);
        constexpr int tile = 5;
        for (int y = int(barRect.top()); y < int(barRect.bottom()) + tile; y += tile) {
            for (int x = int(barRect.left()); x < int(barRect.right()) + tile; x += tile) {
                const bool odd = (((x - int(barRect.left())) / tile) + ((y - int(barRect.top())) / tile)) & 1;
                p.fillRect(x, y, tile, tile, odd ? QColor(0x2d, 0x30, 0x36) : QColor(0x1f, 0x21, 0x26));
            }
        }

        // Sample ramp horizontally across pixels for exact Linear / Ease / Constant preview.
        const int w = qMax(1, int(std::ceil(barRect.width())));
        QImage strip(w, 1, QImage::Format_RGBA8888);
        uchar* row = strip.scanLine(0);
        const QString interp = m_owner->interpolation();
        const auto& stops = m_owner->m_stops;
        for (int x = 0; x < w; ++x) {
            const double t = (w > 1) ? double(x) / double(w - 1) : 0.0;
            QColor c = sampleRamp(stops, t, interp);
            row[x * 4 + 0] = uchar(c.red());
            row[x * 4 + 1] = uchar(c.green());
            row[x * 4 + 2] = uchar(c.blue());
            row[x * 4 + 3] = uchar(c.alpha());
        }
        p.drawImage(barRect, strip);
        p.restore();

        // Border around bar
        p.setPen(QPen(QColor(0x52, 0x57, 0x62), 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(barRect, 2.0, 2.0);

        // Draw stop handles along the bottom edge
        for (int i = 0; i < stops.size(); ++i) {
            const double sx = barRect.left() + std::clamp(stops[i].pos, 0.0, 1.0) * barRect.width();
            const bool sel = (i == m_owner->m_selected);
            QPolygonF tri;
            tri << QPointF(sx, barRect.bottom() - 2.0)
                << QPointF(sx - 5.0, height() - 1.0)
                << QPointF(sx + 5.0, height() - 1.0);
            p.setPen(QPen(sel ? QColor(0xff, 0xaa, 0x40) : QColor(0x98, 0xa0, 0xad), sel ? 1.5 : 1.0));
            QColor fill = stops[i].color;
            fill.setAlpha(255);
            p.setBrush(fill);
            p.drawPolygon(tri);
        }
    }

    void mousePressEvent(QMouseEvent* e) override
    {
        if (!isEnabled() || e->button() != Qt::LeftButton) return;
        const double barLeft = 6.0;
        const double barW = qMax(10.0, width() - 12.0);
        const double x = e->position().x();
        int best = -1;
        double bestDist = 10.0;
        for (int i = 0; i < m_owner->m_stops.size(); ++i) {
            const double sx = barLeft + m_owner->m_stops[i].pos * barW;
            const double d = std::abs(x - sx);
            if (d < bestDist) { bestDist = d; best = i; }
        }
        if (best >= 0) {
            m_owner->m_selected = best;
            m_dragging = true;
            m_owner->syncControlsFromSelection();
            update();
        }
    }

    void mouseMoveEvent(QMouseEvent* e) override
    {
        if (!m_dragging || !isEnabled()) return;
        const double barLeft = 6.0;
        const double barW = qMax(10.0, width() - 12.0);
        const double t = std::clamp((e->position().x() - barLeft) / barW, 0.0, 1.0);
        if (m_owner->m_selected >= 0 && m_owner->m_selected < m_owner->m_stops.size()) {
            m_owner->m_stops[m_owner->m_selected].pos = std::round(t * 1000.0) / 1000.0;
            m_owner->sortAndKeepSelection();
            m_owner->syncControlsFromSelection();
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* e) override
    {
        if (m_dragging && e->button() == Qt::LeftButton) {
            m_dragging = false;
            m_owner->emitChanged();
        }
    }

    void mouseDoubleClickEvent(QMouseEvent* e) override
    {
        if (!isEnabled() || e->button() != Qt::LeftButton) return;
        const double barLeft = 6.0;
        const double barW = qMax(10.0, width() - 12.0);
        const double t = std::clamp((e->position().x() - barLeft) / barW, 0.0, 1.0);
        const QColor sampled = sampleRamp(m_owner->m_stops, t, m_owner->interpolation());
        Stop s;
        s.pos = std::round(t * 1000.0) / 1000.0;
        s.color = QColor(sampled.red(), sampled.green(), sampled.blue());
        s.weight = std::round((sampled.alpha() / 255.0) * 100.0) / 100.0;
        m_owner->m_stops.append(s);
        m_owner->m_selected = m_owner->m_stops.size() - 1;
        m_owner->sortAndKeepSelection();
        m_owner->syncControlsFromSelection();
        update();
        m_owner->emitChanged();
    }

private:
    static QColor sampleRamp(const QVector<Stop>& stops, double t, const QString& interp)
    {
        if (stops.isEmpty()) return QColor(0, 0, 0, 0);
        if (t <= stops.first().pos) {
            QColor c = stops.first().color;
            c.setAlpha(int(std::lround(std::clamp(stops.first().weight, 0.0, 1.0) * 255.0)));
            return c;
        }
        if (t >= stops.last().pos) {
            QColor c = stops.last().color;
            c.setAlpha(int(std::lround(std::clamp(stops.last().weight, 0.0, 1.0) * 255.0)));
            return c;
        }
        for (int i = 0; i + 1 < stops.size(); ++i) {
            const Stop& a = stops[i];
            const Stop& b = stops[i + 1];
            if (t >= a.pos && t <= b.pos) {
                if (interp == QLatin1String("Constant") || b.pos <= a.pos + 1e-6) {
                    QColor c = a.color;
                    c.setAlpha(int(std::lround(std::clamp(a.weight, 0.0, 1.0) * 255.0)));
                    return c;
                }
                double f = (t - a.pos) / (b.pos - a.pos);
                if (interp == QLatin1String("Ease"))
                    f = f * f * (3.0 - 2.0 * f);
                const int r = int(std::lround(a.color.red() + (b.color.red() - a.color.red()) * f));
                const int g = int(std::lround(a.color.green() + (b.color.green() - a.color.green()) * f));
                const int bl = int(std::lround(a.color.blue() + (b.color.blue() - a.color.blue()) * f));
                const int al = int(std::lround(std::clamp(a.weight + (b.weight - a.weight) * f, 0.0, 1.0) * 255.0));
                return QColor(r, g, bl, al);
            }
        }
        return QColor(0, 0, 0, 0);
    }

    ColorRampWidget* m_owner = nullptr;
    bool m_dragging = false;
};

ColorRampWidget::ColorRampWidget(QWidget* parent)
    : QWidget(parent), m_stops(defaultStops())
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 2, 0, 2);
    root->setSpacing(6);

    // Top row: Center -> Edge label + Interp + Add/Remove stop buttons
    auto* topRow = new QHBoxLayout();
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(6);
    auto* hint = new QLabel(tr("Center → Edge"), this);
    hint->setObjectName(QStringLiteral("Muted"));
    m_interpCombo = new QComboBox(this);
    m_interpCombo->addItems({tr("Linear"), tr("Ease"), tr("Constant")});
    m_interpCombo->setToolTip(tr("Blend curve between gradient stops: Linear, Ease (smooth), or Constant (hard bands)."));
    m_addBtn = new QToolButton(this);
    m_addBtn->setObjectName(QStringLiteral("SquareIconButton"));
    m_addBtn->setText(QStringLiteral("+"));
    m_addBtn->setFixedSize(26, 26);
    m_addBtn->setToolTip(tr("Add a new gradient stop."));
    m_removeBtn = new QToolButton(this);
    m_removeBtn->setObjectName(QStringLiteral("SquareIconButton"));
    m_removeBtn->setText(QStringLiteral("−"));
    m_removeBtn->setFixedSize(26, 26);
    m_removeBtn->setToolTip(tr("Remove the selected gradient stop."));
    topRow->addWidget(hint);
    topRow->addStretch(1);
    topRow->addWidget(m_interpCombo);
    topRow->addWidget(m_addBtn);
    topRow->addWidget(m_removeBtn);
    root->addLayout(topRow);

    m_bar = new RampBar(this);
    root->addWidget(m_bar);

    // Bottom row: selected stop Pos, Weight (0 = gap), Color
    auto* stopRow = new QHBoxLayout();
    stopRow->setContentsMargins(0, 0, 0, 0);
    stopRow->setSpacing(6);

    auto* posLbl = new QLabel(tr("Pos"), this);
    posLbl->setObjectName(QStringLiteral("Muted"));
    m_posEdit = new DragNumericEdit(this);
    m_posEdit->setRange(0.0, 1.0);
    m_posEdit->setDecimals(3);
    m_posEdit->setSingleStep(0.01);
    m_posEdit->setDragSensitivity(0.005);
    m_posEdit->setToolTip(tr("Stop position: 0.0 = dead center facing camera, 1.0 = silhouette edge."));

    auto* wLbl = new QLabel(tr("Weight"), this);
    wLbl->setObjectName(QStringLiteral("Muted"));
    m_weightEdit = new DragNumericEdit(this);
    m_weightEdit->setRange(0.0, 1.0);
    m_weightEdit->setDecimals(2);
    m_weightEdit->setSingleStep(0.02);
    m_weightEdit->setDragSensitivity(0.01);
    m_weightEdit->setToolTip(tr("Strength at this stop (0.0 creates an invisible gap showing the base surface)."));

    m_colorBtn = new QPushButton(this);
    m_colorBtn->setFixedWidth(44);
    m_colorBtn->setToolTip(tr("Choose color for the selected gradient stop."));

    stopRow->addWidget(posLbl);
    stopRow->addWidget(m_posEdit, 1);
    stopRow->addWidget(wLbl);
    stopRow->addWidget(m_weightEdit, 1);
    stopRow->addWidget(m_colorBtn);
    root->addLayout(stopRow);

    connect(m_interpCombo, &QComboBox::currentTextChanged, this, [this] {
        if (m_updating) return;
        m_bar->update();
        emitChanged();
    });
    connect(m_addBtn, &QToolButton::clicked, this, [this] {
        double newPos = 0.5;
        if (m_selected >= 0 && m_selected + 1 < m_stops.size())
            newPos = 0.5 * (m_stops[m_selected].pos + m_stops[m_selected + 1].pos);
        else if (m_selected > 0)
            newPos = 0.5 * (m_stops[m_selected - 1].pos + m_stops[m_selected].pos);
        Stop s{std::round(newPos * 1000.0) / 1000.0, QColor(0x66, 0xb8, 0xff), 1.0};
        m_stops.append(s);
        m_selected = m_stops.size() - 1;
        sortAndKeepSelection();
        syncControlsFromSelection();
        m_bar->update();
        emitChanged();
    });
    connect(m_removeBtn, &QToolButton::clicked, this, [this] {
        if (m_stops.size() <= 2) return;
        m_stops.removeAt(std::clamp(m_selected, 0, int(m_stops.size()) - 1));
        m_selected = std::clamp(m_selected, 0, int(m_stops.size()) - 1);
        syncControlsFromSelection();
        m_bar->update();
        emitChanged();
    });
    connect(m_posEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        if (m_updating || m_selected < 0 || m_selected >= m_stops.size()) return;
        m_stops[m_selected].pos = std::clamp(v, 0.0, 1.0);
        sortAndKeepSelection();
        m_bar->update();
        emitChanged();
    });
    connect(m_weightEdit, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        if (m_updating || m_selected < 0 || m_selected >= m_stops.size()) return;
        m_stops[m_selected].weight = std::clamp(v, 0.0, 1.0);
        m_bar->update();
        emitChanged();
    });
    connect(m_colorBtn, &QPushButton::clicked, this, [this] {
        if (m_selected < 0 || m_selected >= m_stops.size()) return;
        const QColor chosen = QColorDialog::getColor(m_stops[m_selected].color, this, tr("Gradient Stop Color"));
        if (!chosen.isValid()) return;
        m_stops[m_selected].color = chosen;
        updateColorButton();
        m_bar->update();
        emitChanged();
    });

    syncControlsFromSelection();
}

void ColorRampWidget::setStops(const QVector<Stop>& stops)
{
    m_stops = stops.size() >= 2 ? stops : defaultStops();
    std::sort(m_stops.begin(), m_stops.end(), [](const Stop& a, const Stop& b) { return a.pos < b.pos; });
    m_selected = std::clamp(m_selected, 0, int(m_stops.size()) - 1);
    syncControlsFromSelection();
    m_bar->update();
}

void ColorRampWidget::setInterpolation(const QString& mode)
{
    m_updating = true;
    const int idx = m_interpCombo->findText(mode);
    if (idx >= 0) m_interpCombo->setCurrentIndex(idx);
    m_updating = false;
    m_bar->update();
}

QString ColorRampWidget::interpolation() const
{
    return m_interpCombo ? m_interpCombo->currentText() : QStringLiteral("Linear");
}

QJsonArray ColorRampWidget::toJson() const
{
    QJsonArray arr;
    for (const Stop& s : m_stops) {
        arr.append(QJsonObject{
            {QStringLiteral("pos"), std::round(s.pos * 1000.0) / 1000.0},
            {QStringLiteral("color"), s.color.name(QColor::HexRgb).toUpper()},
            {QStringLiteral("weight"), std::round(s.weight * 1000.0) / 1000.0}
        });
    }
    return arr;
}

QVector<ColorRampWidget::Stop> ColorRampWidget::fromJson(const QJsonArray& arr)
{
    QVector<Stop> out;
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        if (!o.contains(QStringLiteral("pos"))) continue;
        QColor c(o.value(QStringLiteral("color")).toString(QStringLiteral("#FFFFFF")));
        if (!c.isValid()) c = Qt::white;
        out.append({
            std::clamp(o.value(QStringLiteral("pos")).toDouble(0.0), 0.0, 1.0),
            c,
            std::clamp(o.value(QStringLiteral("weight")).toDouble(1.0), 0.0, 1.0)
        });
    }
    return out.size() >= 2 ? out : defaultStops();
}

QVector<ColorRampWidget::Stop> ColorRampWidget::defaultStops()
{
    return {
        {0.0, QColor(0x00, 0x00, 0x00), 0.0},
        {0.6, QColor(0x28, 0x68, 0xb8), 0.0},
        {1.0, QColor(0x66, 0xc8, 0xff), 1.0}
    };
}

void ColorRampWidget::sortAndKeepSelection()
{
    if (m_selected < 0 || m_selected >= m_stops.size()) return;
    const Stop target = m_stops[m_selected];
    std::stable_sort(m_stops.begin(), m_stops.end(), [](const Stop& a, const Stop& b) { return a.pos < b.pos; });
    for (int i = 0; i < m_stops.size(); ++i) {
        if (m_stops[i].pos == target.pos && m_stops[i].color == target.color && m_stops[i].weight == target.weight) {
            m_selected = i;
            break;
        }
    }
}

void ColorRampWidget::syncControlsFromSelection()
{
    if (m_stops.isEmpty()) return;
    m_selected = std::clamp(m_selected, 0, int(m_stops.size()) - 1);
    const Stop& s = m_stops[m_selected];
    m_updating = true;
    m_posEdit->setValue(s.pos);
    m_weightEdit->setValue(s.weight);
    m_removeBtn->setEnabled(m_stops.size() > 2);
    updateColorButton();
    m_updating = false;
}

void ColorRampWidget::updateColorButton()
{
    if (m_selected < 0 || m_selected >= m_stops.size()) return;
    const QColor& c = m_stops[m_selected].color;
    m_colorBtn->setStyleSheet(QStringLiteral(
        "QPushButton { background: %1; border: 1px solid #6b7280; border-radius: 3px; }"
        "QPushButton:hover { border-color: #a8b2c2; }").arg(c.name()));
}

void ColorRampWidget::emitChanged()
{
    emit changed();
}
