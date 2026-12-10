#pragma once

#include <QHash>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QTimer>

class QApplication;
class QScrollBar;

// Smooth, Blender-style proximity-unfolding scrollbars.
//
// Every QScrollBar keeps a constant 12 px layout extent (zero content reflow)
// while painting a thin ~3 px pill tucked against the outer edge when the
// cursor is far away, smoothly widening to an 8 px rounded pill as the cursor
// approaches within ~78 px or hovers/drags the scrollbar.
class ProximityScrollBarController : public QObject {
public:
    explicit ProximityScrollBarController(QApplication* app);
    ~ProximityScrollBarController() override;

    static void install(QApplication* app);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void wake();
    void tick();
    void paintScrollBar(QScrollBar* sb) const;

    QTimer m_timer;
    QPoint m_lastCursorPos;
    int m_idleTicks = 0;
    QHash<const QScrollBar*, QPointer<QScrollBar>> m_tracked;
    QHash<const QWidget*, double> m_expansion;

    static ProximityScrollBarController* s_instance;
};
