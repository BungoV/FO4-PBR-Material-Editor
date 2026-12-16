#pragma once

#include <QString>

class QSettings;

namespace PreviewEnvironmentSettings {

QString portableDataDir();
QString portableCacheDir();
void configurePortableStorage();
QString defaultEnvironmentPath();

QString filePath();
QString cleanEnvironmentLabel(const QString& filePath);
void migrateLegacy(QSettings& portableSettings);
void seedBundledEnvironments(QSettings& portableSettings, bool force = false);

} // namespace PreviewEnvironmentSettings
