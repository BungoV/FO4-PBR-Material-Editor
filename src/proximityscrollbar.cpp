#include "proximityscrollbar.h"

#include <QApplication>
#include <QAbstractItemView>
#include <QComboBox>
#include <QCursor>
#include <QEvent>
#include <QFrame>
#include <QLibrary>
#include <QPainter>
#include <QPainterPath>
#include <QProxyStyle>
#include <QRegion>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionSlider>

#include <algorithm>
#include <cmath>

namespace {

constexpr int kMinThumbLength = 28;
constexpr double kCollapsedEndMargin = 4.0;
constexpr double kExpandedEndMargin = 1.0;
constexpr double kCollapsedThickness = 4.0;
constexpr double kExpandedThickness = 10.0;
constexpr double kFullExpandDistPx = 10.0;
constexpr double kStartExpandDistPx = 78.0;

QColor lerpColor(const QColor& a, const QColor& b, double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return QColor(
        int(std::lround(a.red() + (b.red() - a.red()) * t)),
        int(std::lround(a.green() + (b.green() - a.green()) * t)),
        int(std::lround(a.blue() + (b.blue() - a.blue()) * t)),
        int(std::lround(a.alpha() + (b.alpha() - a.alpha()) * t)));
}

class AbsoluteSliderStyle final : public QProxyStyle
{
public:
    using QProxyStyle::QProxyStyle;
    int styleHint(StyleHint hint, const QStyleOption* option = nullptr,
                  const QWidget* widget = nullptr, QStyleHintReturn* returnData = nullptr) const override
    {
        if (hint == QStyle::SH_Slider_AbsoluteSetButtons)
            return int(Qt::LeftButton | Qt::MiddleButton);
        if (hint == QStyle::SH_ScrollBar_LeftClickAbsolutePosition)
            return 1;
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};

} // namespace

ProximityScrollBarController* ProximityScrollBarController::s_instance = nullptr;

ProximityScrollBarController::ProximityScrollBarController(QApplication* app)
    : QObject(app)
{
    s_instance = this;
    m_timer.setInterval(16);
    connect(&m_timer, &QTimer::timeout, this, &ProximityScrollBarController::tick);
    if (app) {
        app->setStyle(new AbsoluteSliderStyle(app->style()));
        app->installEventFilter(this);
    }
}

ProximityScrollBarController::~ProximityScrollBarController()
{
    if (s_instance == this)
        s_instance = nullptr;
}

void ProximityScrollBarController::install(QApplication* app)
{
    if (!app)
        return;
    if (!s_instance)
        new ProximityScrollBarController(app);
}

bool ProximityScrollBarController::eventFilter(QObject* watched, QEvent* event)
{
    const QEvent::Type type = event->type();

    if (type == QEvent::Paint) {
        if (auto* sb = qobject_cast<QScrollBar*>(watched)) {
            paintScrollBar(sb);
            return true;
        }
    }

    if (type == QEvent::Show) {
        if (auto* view = qobject_cast<QAbstractItemView*>(watched)) {
            QWidget* p = view->parentWidget();
            while (p && !qobject_cast<QComboBox*>(p)) p = p->parentWidget();
            if (auto* combo = qobject_cast<QComboBox*>(p)) {
                QWidget* popupWin = view->window();
                const bool above = popupWin && popupWin->y() < combo->mapToGlobal(QPoint(0, 0)).y();
                if (popupWin) {
                    if (auto* frame = qobject_cast<QFrame*>(popupWin)) {
                        frame->setFrameShape(QFrame::NoFrame);
                    }
                    const QRect r = popupWin->rect();
                    if (r.width() > 8 && r.height() > 8) {
                        const qreal rad = 6.0;
                        QPainterPath path;
                        if (above) {
                            path.moveTo(r.left(), r.bottom() + 1);
                            path.lineTo(r.left(), r.top() + rad);
                            path.quadTo(r.left(), r.top(), r.left() + rad, r.top());
                            path.lineTo(r.right() + 1 - rad, r.top());
                            path.quadTo(r.right() + 1, r.top(), r.right() + 1, r.top() + rad);
                            path.lineTo(r.right() + 1, r.bottom() + 1);
                            path.closeSubpath();
                        } else {
                            path.moveTo(r.left(), r.top());
                            path.lineTo(r.right() + 1, r.top());
                            path.lineTo(r.right() + 1, r.bottom() + 1 - rad);
                            path.quadTo(r.right() + 1, r.bottom() + 1, r.right() + 1 - rad, r.bottom() + 1);
                            path.lineTo(r.left() + rad, r.bottom() + 1);
                            path.quadTo(r.left(), r.bottom() + 1, r.left(), r.bottom() + 1 - rad);
                            path.closeSubpath();
                        }
                        popupWin->setMask(QRegion(path.toFillPolygon().toPolygon()));
                    }
                }
                if (combo->property("popupAbove").toBool() != above) {
                    combo->setProperty("popupAbove", above);
                    combo->style()->unpolish(combo);
                    combo->style()->polish(combo);
                }
                if (view->property("popupAbove").toBool() != above) {
                    view->setProperty("popupAbove", above);
                    view->style()->unpolish(view);
                    view->style()->polish(view);
                }
#ifdef Q_OS_WIN
                if (popupWin && popupWin->testAttribute(Qt::WA_WState_Created)) {
                    using DwmSetAttrFn = long(__stdcall*)(void*, unsigned long, const void*, unsigned long);
                    static auto dwmSetAttr = reinterpret_cast<DwmSetAttrFn>(
                        QLibrary::resolve(QStringLiteral("dwmapi"), "DwmSetWindowAttribute"));
                    if (dwmSetAttr) {
                        // DWMWA_NCRENDERING_POLICY = 2; DWMNCRP_USEWINDOWSTYLE = 0, DWMNCRP_DISABLED = 1
                        const unsigned long policy = above ? 1ul : 0ul;
                        dwmSetAttr(reinterpret_cast<void*>(popupWin->winId()), 2ul, &policy, sizeof(policy));
                    }
                }
#endif
            }
        }
    }

    switch (type) {
    case QEvent::MouseMove:
    case QEvent::HoverMove:
    case QEvent::Wheel:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::Enter:
    case QEvent::Leave:
    case QEvent::WindowDeactivate:
    case QEvent::ApplicationDeactivate:
        wake();
        break;
    default:
        break;
    }

    return QObject::eventFilter(watched, event);
}

void ProximityScrollBarController::paintScrollBar(QScrollBar* sb) const
{
    QPainter painter(sb);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const bool horizontal = (sb->orientation() == Qt::Horizontal);
    QRect r = sb->rect();
    if (!horizontal && r.width() > 12) {
        r.setLeft(r.right() - 11);
    } else if (horizontal && r.height() > 12) {
        r.setTop(r.bottom() - 11);
    }
    // Dedicated recessed track channel behind the scrollbar (transparent outside so it blends on any surface).
    const QRectF channelRect = QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5);
    const double channelRadius = std::min(channelRect.width(), channelRect.height()) * 0.5;
    painter.setPen(QPen(QColor(0x36, 0x39, 0x40), 1.0));
    painter.setBrush(QColor(0x1f, 0x21, 0x25));
    painter.drawRoundedRect(channelRect, channelRadius, channelRadius);

    const int minVal = sb->minimum();
    const int maxVal = sb->maximum();
    if (maxVal <= minVal)
        return;

    const QRect fullGroove = horizontal
        ? r.adjusted(int(kExpandedEndMargin), 0, -int(kExpandedEndMargin), 0)
        : r.adjusted(0, int(kExpandedEndMargin), 0, -int(kExpandedEndMargin));
    const int fullMaxlen = horizontal ? fullGroove.width() : fullGroove.height();
    if (fullMaxlen <= 0)
        return;

    const int range = maxVal - minVal;
    const double total = double(range) + double(sb->pageStep());
    int hitSliderLen = (total > 0.0)
        ? int(std::lround((double(sb->pageStep()) * double(fullMaxlen)) / total))
        : fullMaxlen;
    hitSliderLen = std::clamp(hitSliderLen, std::min(kMinThumbLength, fullMaxlen), fullMaxlen);
    const int hitSliderStart = QStyle::sliderPositionFromValue(
        minVal, maxVal, sb->sliderPosition(), fullMaxlen - hitSliderLen, sb->invertedAppearance());
    const QRect hitSlider = horizontal
        ? QRect(fullGroove.left() + hitSliderStart, fullGroove.top(), hitSliderLen, fullGroove.height())
        : QRect(fullGroove.left(), fullGroove.top() + hitSliderStart, fullGroove.width(), hitSliderLen);

    const QPoint localCursor = sb->mapFromGlobal(QCursor::pos());
    const bool hovered = sb->underMouse() && hitSlider.contains(localCursor);
    const bool pressed = sb->isSliderDown();

    double expand = m_expansion.value(sb, 0.0);
    if (hovered || pressed)
        expand = 1.0;

    const double endMargin = kCollapsedEndMargin
        + (kExpandedEndMargin - kCollapsedEndMargin) * expand;
    const double thickness = kCollapsedThickness
        + (kExpandedThickness - kCollapsedThickness) * expand;
    const double radius = thickness * 0.5;

    const double maxlen = std::max(1.0, (horizontal ? double(r.width()) : double(r.height())) - 2.0 * endMargin);
    double sliderlen = (total > 0.0)
        ? (double(sb->pageStep()) * maxlen) / total
        : maxlen;
    sliderlen = std::clamp(sliderlen, std::min(double(kMinThumbLength), maxlen), maxlen);
    const double posRatio = (range > 0)
        ? double(sb->sliderPosition() - minVal) / double(range)
        : 0.0;
    const double effRatio = sb->invertedAppearance() ? (1.0 - posRatio) : posRatio;
    const double sliderstart = (horizontal ? double(r.left()) : double(r.top())) + endMargin + effRatio * (maxlen - sliderlen);

    // Center thumb inside its dedicated track channel so it expands smoothly
    // in all directions to fill the track when approached/hovered.
    QRectF thumbRect;
    if (horizontal) {
        const double cy = r.top() + r.height() * 0.5;
        thumbRect = QRectF(sliderstart,
                           cy - thickness * 0.5,
                           sliderlen,
                           thickness);
    } else {
        const double cx = r.left() + r.width() * 0.5;
        thumbRect = QRectF(cx - thickness * 0.5,
                           sliderstart,
                           thickness,
                           sliderlen);
    }

    QColor thumbColor;
    if (pressed) {
        thumbColor = QColor(0xa6, 0xac, 0xb6);
    } else if (hovered) {
        thumbColor = QColor(0x8e, 0x94, 0x9e);
    } else {
        thumbColor = lerpColor(QColor(0x58, 0x5c, 0x64, 185),
                               QColor(0x76, 0x7b, 0x84, 240),
                               expand);
    }

    painter.setPen(Qt::NoPen);
    painter.setBrush(thumbColor);
    painter.drawRoundedRect(thumbRect, radius, radius);
}

void ProximityScrollBarController::wake()
{
    m_idleTicks = 0;
    if (!m_timer.isActive())
        m_timer.start();
}

void ProximityScrollBarController::tick()
{
    const QPoint gpos = QCursor::pos();
    const bool cursorMoved = (gpos != m_lastCursorPos);
    m_lastCursorPos = gpos;
    if (cursorMoved)
        m_idleTicks = 0;
    else
        ++m_idleTicks;

    bool anyAnimating = false;
    QHash<const QWidget*, bool> seen;

    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* top : topLevels) {
        if (!top || !top->isVisible())
            continue;
        const bool cursorInWindow = top->frameGeometry().contains(gpos);
        const auto scrollBars = top->findChildren<QScrollBar*>();
        for (QScrollBar* sb : scrollBars) {
            if (!sb || !sb->isVisible() || sb->maximum() <= sb->minimum())
                continue;
            seen.insert(sb, true);
            m_tracked.insert(sb, sb);

            double target = 0.0;
            if (sb->isSliderDown()) {
                target = 1.0;
            } else if (cursorInWindow) {
                const QRect gr(sb->mapToGlobal(QPoint(0, 0)), sb->size());
                const int dx = std::max({gr.left() - gpos.x(), 0, gpos.x() - gr.right()});
                const int dy = std::max({gr.top() - gpos.y(), 0, gpos.y() - gr.bottom()});
                const double dist = std::hypot(double(dx), double(dy));
                const double t = std::clamp(
                    (kStartExpandDistPx - dist) / (kStartExpandDistPx - kFullExpandDistPx),
                    0.0, 1.0);
                target = t * t * (3.0 - 2.0 * t);
            }

            const double cur = m_expansion.value(sb, 0.0);
            double next = cur + (target - cur) * 0.28;
            if (std::abs(target - next) < 0.004)
                next = target;

            if (next != cur) {
                m_expansion.insert(sb, next);
                sb->update();
                anyAnimating = true;
            } else if (next != target) {
                anyAnimating = true;
            }
        }
    }

    for (auto it = m_tracked.begin(); it != m_tracked.end(); ) {
        if (it.value().isNull() || !seen.contains(it.key())) {
            m_expansion.remove(it.key());
            it = m_tracked.erase(it);
        } else {
            ++it;
        }
    }

    if (!anyAnimating && m_idleTicks >= 6)
        m_timer.stop();
}
