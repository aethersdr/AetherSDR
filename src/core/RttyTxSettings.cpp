#include "core/RttyTxSettings.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/RadioSettingsScope.h"

#include <QJsonValue>
#include <QString>

#include <algorithm>

namespace AetherSDR {

namespace {

const QString kFeature = QStringLiteral("RttyTransmit");

int intOr(const QJsonObject& doc, const char* name, int fallback)
{
    const QJsonValue v = doc.value(QLatin1String(name));
    return v.isDouble() ? v.toInt(fallback) : fallback;
}

bool boolOr(const QJsonObject& doc, const char* name, bool fallback)
{
    const QJsonValue v = doc.value(QLatin1String(name));
    return v.isBool() ? v.toBool() : fallback;
}

} // namespace

RttyTxConfig RttyTxConfig::fromJson(const QJsonObject& doc)
{
    RttyTxConfig c;
    FldigiRttyMod::Settings& m = c.modem;
    m.stopBits = intOr(doc, "stopBits", m.stopBits);
    m.ita2Figures = boolOr(doc, "ita2Figures", m.ita2Figures);
    m.unshiftOnSpace = boolOr(doc, "unshiftOnSpace", m.unshiftOnSpace);
    m.crCrLf = boolOr(doc, "crCrLf", m.crCrLf);
    m.autoCrLf = boolOr(doc, "autoCrLf", m.autoCrLf);
    m.autoCrLfCount = intOr(doc, "autoCrLfCount", m.autoCrLfCount);
    m.preambleLtrs = intOr(doc, "preambleLtrs", m.preambleLtrs);
    m.shaped = boolOr(doc, "shaped", m.shaped);
    m.softStart = boolOr(doc, "softStart", m.softStart);
    m.softStartMs = intOr(doc, "softStartMs", m.softStartMs);
    c.driveDbFs = intOr(doc, "driveDbFs", c.driveDbFs);
    c.idleLimitS = intOr(doc, "idleLimitS", c.idleLimitS);
    return c.clamped();
}

QJsonObject RttyTxConfig::toJson() const
{
    return QJsonObject{
        {QStringLiteral("stopBits"), modem.stopBits},
        {QStringLiteral("ita2Figures"), modem.ita2Figures},
        {QStringLiteral("unshiftOnSpace"), modem.unshiftOnSpace},
        {QStringLiteral("crCrLf"), modem.crCrLf},
        {QStringLiteral("autoCrLf"), modem.autoCrLf},
        {QStringLiteral("autoCrLfCount"), modem.autoCrLfCount},
        {QStringLiteral("preambleLtrs"), modem.preambleLtrs},
        {QStringLiteral("shaped"), modem.shaped},
        {QStringLiteral("softStart"), modem.softStart},
        {QStringLiteral("softStartMs"), modem.softStartMs},
        {QStringLiteral("driveDbFs"), driveDbFs},
        {QStringLiteral("idleLimitS"), idleLimitS},
    };
}

RttyTxConfig RttyTxConfig::clamped() const
{
    RttyTxConfig c = *this;
    c.modem.stopBits = std::clamp(c.modem.stopBits, 0, 2);
    c.modem.autoCrLfCount = std::clamp(c.modem.autoCrLfCount, kMinimumAutoCrLfCount, kMaximumAutoCrLfCount);
    c.modem.preambleLtrs = std::clamp(c.modem.preambleLtrs, 0, kMaximumPreambleLtrs);
    c.modem.softStartMs = std::clamp(c.modem.softStartMs, 0, kMaximumSoftStartMs);
    c.driveDbFs = std::clamp(c.driveDbFs, kMinimumDriveDbFs, kMaximumDriveDbFs);
    c.idleLimitS = std::clamp(c.idleLimitS, kMinimumIdleLimitS, kMaximumIdleLimitS);
    return c;
}

RttyTxConfig RttyTxConfig::load(const RadioSettingsScope& scope)
{
    if (!scope.isValid() || !scope.hasRadioIdentity()) {
        return {};
    }
    int version = 0;
    const QJsonObject doc = scope.featureExact(kFeature, &version);
    return version == kSchemaVersion ? fromJson(doc) : RttyTxConfig{};
}

bool RttyTxConfig::save(const RadioSettingsScope& scope) const
{
    if (!scope.isValid() || !scope.hasRadioIdentity()) {
        qCWarning(lcDax) << "RTTY transmit settings not stored: no radio identity yet";
        return false;
    }
    int version = 0;
    AppSettings::FeatureReadStatus state;
    QJsonObject doc = scope.featureExact(kFeature, &version, &state);
    if (version > kSchemaVersion || state == AppSettings::FeatureReadStatus::Corrupt
        || state == AppSettings::FeatureReadStatus::Unavailable) {
        qCWarning(lcDax) << "RTTY transmit settings not stored: document unreadable or newer than schema"
                         << kSchemaVersion;
        return false;
    }
    const QJsonObject fields = clamped().toJson();
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        doc.insert(it.key(), it.value());
    }
    if (!scope.setFeature(kFeature, kSchemaVersion, doc)) {
        qCWarning(lcDax) << "RTTY transmit settings write did not persist";
        return false;
    }
    return true;
}

} // namespace AetherSDR
