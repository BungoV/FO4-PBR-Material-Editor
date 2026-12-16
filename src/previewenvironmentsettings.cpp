#include "previewenvironmentsettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>

namespace PreviewEnvironmentSettings {

QString portableDataDir()
{
    static QString resolved;
    if (!resolved.isEmpty()) return resolved;

    const QString candidate = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("data"));
    if (QDir().mkpath(candidate)) {
        const QString probe = QDir(candidate).filePath(QStringLiteral(".write_probe"));
        QFile f(probe);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.close();
            QFile::remove(probe);
            resolved = candidate;
            return resolved;
        }
    }
    resolved = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (!resolved.isEmpty()) QDir().mkpath(resolved);
    return resolved;
}

QString portableCacheDir()
{
    const QString dir = QDir(portableDataDir()).filePath(QStringLiteral("cache"));
    QDir().mkpath(dir);
    return dir;
}

void configurePortableStorage()
{
    const QString dataDir = portableDataDir();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dataDir);
}

QString defaultEnvironmentPath()
{
    const QDir appDir(QCoreApplication::applicationDirPath());
    const QStringList candidates{
        appDir.filePath(QStringLiteral("environments/lago_disola_2k.exr")),
        appDir.filePath(QStringLiteral("../resources/environments/lago_disola_2k.exr")),
    };
    for (const QString& c : candidates) {
        if (QFile::exists(c))
            return QDir::cleanPath(c);
    }
    return QStringLiteral("Shared/Cubemaps/mipblur_DefaultOutside1.dds");
}

QString filePath()
{
    return QDir(portableDataDir()).filePath(QStringLiteral("preview-environments.ini"));
}

QString cleanEnvironmentLabel(const QString& filePath)
{
    QString label = QFileInfo(filePath).completeBaseName();
    label.remove(QRegularExpression(QStringLiteral("_[0-9]+[Kk]_HDR$")));
    label.remove(QRegularExpression(QStringLiteral("_[0-9]+[Kk]$")));
    static const QHash<QString, QString> kFriendlyNames{
        {QStringLiteral("lago_disola"),          QStringLiteral("Alpine Lake")},
        {QStringLiteral("aarfontein_sunrise"),   QStringLiteral("Sunrise")},
        {QStringLiteral("valley_of_desolation"), QStringLiteral("Clear Desert")},
        {QStringLiteral("waterkloof_farm"),      QStringLiteral("Countryside")},
        {QStringLiteral("herkulessaulen"),       QStringLiteral("Forest")},
        {QStringLiteral("poolbeg"),              QStringLiteral("Coast")},
        {QStringLiteral("abandoned_garage"),     QStringLiteral("Garage")},
        {QStringLiteral("ferndale_studio_01"),   QStringLiteral("Studio Bright")},
        {QStringLiteral("ferndale_studio_07"),   QStringLiteral("Studio Soft")},
    };
    const auto it = kFriendlyNames.constFind(label.toLower());
    if (it != kFriendlyNames.cend())
        return it.value();
    if (label.contains(QLatin1Char('_'))) {
        QStringList words = label.split(QLatin1Char('_'), Qt::SkipEmptyParts);
        for (QString& w : words) {
            if (!w.isEmpty() && w.at(0).isLower())
                w[0] = w.at(0).toUpper();
        }
        label = words.join(QLatin1Char(' '));
    }
    return label;
}

void migrateLegacy(QSettings& portableSettings)
{
    constexpr auto migrationKey = "Catalog/migratedFromRegistry";
    if (portableSettings.value(QString::fromLatin1(migrationKey), false).toBool()) return;

    QSettings legacy(QSettings::NativeFormat, QSettings::UserScope,
        QCoreApplication::organizationName(), QCoreApplication::applicationName());
    const QStringList keys {
        QStringLiteral("PreviewCubemaps/defaultPath"),
        QStringLiteral("PreviewCubemaps/activePath"),
        QStringLiteral("PreviewCubemaps/names"),
        QStringLiteral("PreviewCubemaps/paths")
    };
    for (const QString& key : keys) {
        if (!portableSettings.contains(key) && legacy.contains(key))
            portableSettings.setValue(key, legacy.value(key));
    }
    portableSettings.setValue(QString::fromLatin1(migrationKey), true);
    portableSettings.sync();
}

void seedBundledEnvironments(QSettings& portableSettings, bool force)
{
    constexpr auto seededKey = "PreviewCubemaps/bundledSeeded";
    if (!force && portableSettings.value(QString::fromLatin1(seededKey), false).toBool())
        return;

    const QString bundledDefault = defaultEnvironmentPath();
    if (QFile::exists(bundledDefault)) {
        QStringList names = portableSettings.value(QStringLiteral("PreviewCubemaps/names")).toStringList();
        QStringList paths = portableSettings.value(QStringLiteral("PreviewCubemaps/paths")).toStringList();
        QSet<QString> seen;
        for (const QString& p : paths)
            seen.insert(QDir::cleanPath(QDir::fromNativeSeparators(p)).toLower());

        const QDir envDir(QFileInfo(bundledDefault).absolutePath());
        const QStringList bundled = envDir.entryList(
            {QStringLiteral("*.exr"), QStringLiteral("*.hdr"), QStringLiteral("*.dds")},
            QDir::Files, QDir::Name);
        for (const QString& f : bundled) {
            const QString full = QDir::cleanPath(envDir.filePath(f));
            const QString key = full.toLower();
            if (seen.contains(key)) continue;
            seen.insert(key);
            names.append(cleanEnvironmentLabel(full));
            paths.append(QDir::toNativeSeparators(full));
        }
        portableSettings.setValue(QStringLiteral("PreviewCubemaps/names"), names);
        portableSettings.setValue(QStringLiteral("PreviewCubemaps/paths"), paths);
    }
    portableSettings.setValue(QString::fromLatin1(seededKey), true);
    portableSettings.sync();
}

} // namespace PreviewEnvironmentSettings
