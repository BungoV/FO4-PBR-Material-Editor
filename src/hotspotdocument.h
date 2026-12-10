#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

struct HotspotRect {
    QString name = QStringLiteral("rect");
    QString tag;
    double x = 0.0;
    double y = 0.0;
    double w = 0.25;
    double h = 0.25;
    bool tileU = false;
    bool tileV = false;
    bool allowRotate = true;
    bool allowMirror = true;
};

struct HotspotDocument {
    int version = 1;
    int grid = 16;
    QVector<HotspotRect> rectangles;

    QJsonObject toJson() const;
    static HotspotDocument fromJson(const QJsonObject& obj);

    bool load(const QString& filePath, QString* error = nullptr);
    bool save(const QString& filePath, QString* error = nullptr) const;
};
