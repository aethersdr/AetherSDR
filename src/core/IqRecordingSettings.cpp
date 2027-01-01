#include "core/IqRecordingSettings.h"

#include "core/AppSettings.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace AetherSDR {

namespace {
const QString kRootKey = QStringLiteral("IqRecording");
const QString kFolder = QStringLiteral("folder");
const QString kVersion = QStringLiteral("version");

QJsonObject readObject()
{
    return QJsonDocument::fromJson(AppSettings::instance().value(kRootKey, QString{}).toString().toUtf8()).object();
}
} // namespace

QString IqRecordingSettings::defaultFolder()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
        .filePath(QStringLiteral("iq-recordings"));
}

QString IqRecordingSettings::folder()
{
    const QString chosen = readObject().value(kFolder).toString();
    return chosen.isEmpty() ? defaultFolder() : chosen;
}

void IqRecordingSettings::setFolder(const QString& folder)
{
    QJsonObject object = readObject();
    // A later AetherSDR's object is left alone: writing it back as this
    // version could drop what that release added.
    if (object.value(kVersion).toInt(0) > kSchemaVersion) { return; }
    object.insert(kVersion, kSchemaVersion);
    object.insert(kFolder, folder);
    AppSettings& settings = AppSettings::instance();
    settings.setValue(kRootKey, QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    settings.save();
}

} // namespace AetherSDR
