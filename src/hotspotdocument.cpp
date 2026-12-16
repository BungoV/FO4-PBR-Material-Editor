#include "hotspotdocument.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <algorithm>
#include <cmath>

namespace {
double r4(double v) { return std::round(v * 10000.0) / 10000.0; }
}

QJsonObject HotspotDocument::toJson() const
{
    QJsonArray arr;
    for (const HotspotRect& r : rectangles) {
        QJsonObject o{
            {QStringLiteral("name"), r.name},
            {QStringLiteral("x"), r4(std::clamp(r.x, 0.0, 1.0))},
            {QStringLiteral("y"), r4(std::clamp(r.y, 0.0, 1.0))},
            {QStringLiteral("w"), r4(std::clamp(r.w, 0.001, 1.0))},
            {QStringLiteral("h"), r4(std::clamp(r.h, 0.001, 1.0))},
            {QStringLiteral("tileU"), r.tileU},
            {QStringLiteral("tileV"), r.tileV},
            {QStringLiteral("allowRotate"), r.allowRotate},
            {QStringLiteral("allowMirror"), r.allowMirror},
        };
        if (!r.tag.trimmed().isEmpty())
            o.insert(QStringLiteral("tag"), r.tag.trimmed());
        arr.append(o);
    }
    return QJsonObject{
        {QStringLiteral("version"), version},
        {QStringLiteral("grid"), grid},
        {QStringLiteral("rectangles"), arr}
    };
}

HotspotDocument HotspotDocument::fromJson(const QJsonObject& obj)
{
    HotspotDocument doc;
    doc.version = obj.value(QStringLiteral("version")).toInt(1);
    doc.grid = std::clamp(obj.value(QStringLiteral("grid")).toInt(16), 0, 128);
    const QJsonArray arr = obj.value(QStringLiteral("rectangles")).toArray();
    doc.rectangles.reserve(arr.size());
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        HotspotRect r;
        r.name = o.value(QStringLiteral("name")).toString(QStringLiteral("rect"));
        r.tag = o.value(QStringLiteral("tag")).toString();
        r.x = std::clamp(o.value(QStringLiteral("x")).toDouble(0.0), 0.0, 0.999);
        r.y = std::clamp(o.value(QStringLiteral("y")).toDouble(0.0), 0.0, 0.999);
        r.w = std::clamp(o.value(QStringLiteral("w")).toDouble(0.25), 0.001, 1.0 - r.x);
        r.h = std::clamp(o.value(QStringLiteral("h")).toDouble(0.25), 0.001, 1.0 - r.y);
        r.tileU = o.value(QStringLiteral("tileU")).toBool(false);
        r.tileV = o.value(QStringLiteral("tileV")).toBool(false);
        r.allowRotate = o.value(QStringLiteral("allowRotate")).toBool(true);
        r.allowMirror = o.value(QStringLiteral("allowMirror")).toBool(true);
        doc.rectangles.append(r);
    }
    return doc;
}

bool HotspotDocument::load(const QString& filePath, QString* error)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Unable to open %1: %2").arg(filePath, f.errorString());
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument jdoc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !jdoc.isObject()) {
        if (error) *error = QStringLiteral("Invalid .hotspot JSON: %1").arg(pe.errorString());
        return false;
    }
    *this = fromJson(jdoc.object());
    return true;
}

bool HotspotDocument::save(const QString& filePath, QString* error) const
{
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QSaveFile f(filePath);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Unable to write %1: %2").arg(filePath, f.errorString());
        return false;
    }
    f.write(QJsonDocument(toJson()).toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        if (error) *error = QStringLiteral("Failed to commit %1: %2").arg(filePath, f.errorString());
        return false;
    }
    return true;
}
