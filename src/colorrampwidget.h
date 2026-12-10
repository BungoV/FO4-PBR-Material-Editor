#pragma once

#include <QColor>
#include <QJsonArray>
#include <QVector>
#include <QWidget>

class QComboBox;
class QPushButton;
class QToolButton;
class DragNumericEdit;

class ColorRampWidget final : public QWidget {
    Q_OBJECT
public:
    struct Stop {
        double pos = 0.0;      // 0.0 (Center) .. 1.0 (Edge)
        QColor color = Qt::white;
        double weight = 1.0;   // 0.0 (transparent gap) .. 1.0 (full strength)
    };

    explicit ColorRampWidget(QWidget* parent = nullptr);

    void setStops(const QVector<Stop>& stops);
    QVector<Stop> stops() const { return m_stops; }

    void setInterpolation(const QString& mode);
    QString interpolation() const;

    QJsonArray toJson() const;
    static QVector<Stop> fromJson(const QJsonArray& arr);
    static QVector<Stop> defaultStops();

signals:
    void changed();

private:
    class RampBar;

    void syncControlsFromSelection();
    void sortAndKeepSelection();
    void updateColorButton();
    void emitChanged();

    QVector<Stop> m_stops;
    int m_selected = 0;
    bool m_updating = false;

    RampBar* m_bar = nullptr;
    QComboBox* m_interpCombo = nullptr;
    DragNumericEdit* m_posEdit = nullptr;
    DragNumericEdit* m_weightEdit = nullptr;
    QPushButton* m_colorBtn = nullptr;
    QToolButton* m_addBtn = nullptr;
    QToolButton* m_removeBtn = nullptr;
};
