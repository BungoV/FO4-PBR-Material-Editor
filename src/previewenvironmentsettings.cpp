#include "previewenvironmentsettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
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
        appDir.filePath(QStringLiteral("environments/DayEnvironmentHDRI071_2K_HDR.exr")),
        appDir.filePath(QStringLiteral("../resources/environments/DayEnvironmentHDRI071_2K_HDR.exr")),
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

} // namespace PreviewEnvironmentSettings
