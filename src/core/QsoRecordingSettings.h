#pragma once

#include "core/AppSettings.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace AetherSDR {

class QsoRecordingSettings {
public:
    static bool processedRx()
    {
        return readObj().value(QStringLiteral("processedRx")).toBool(true);
    }
    static void setProcessedRx(bool on)
    {
        QJsonObject object = readObj();
        object[QStringLiteral("processedRx")] = on;
        AppSettings& settings = AppSettings::instance();
        settings.setValue(QStringLiteral("QsoRecording"),
                          QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
        settings.save();
    }

private:
    static QJsonObject readObj()
    {
        return QJsonDocument::fromJson(
            AppSettings::instance().value(QStringLiteral("QsoRecording"), QString{})
                .toString().toUtf8()).object();
    }
};

} // namespace AetherSDR
