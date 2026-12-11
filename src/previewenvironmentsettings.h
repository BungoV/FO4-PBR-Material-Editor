#pragma once

#include <QString>

class QSettings;

namespace PreviewEnvironmentSettings {

QString portableDataDir();
QString portableCacheDir();
void configurePortableStorage();
QString defaultEnvironmentPath();

QString filePath();
void migrateLegacy(QSettings& portableSettings);

} // namespace PreviewEnvironmentSettings
