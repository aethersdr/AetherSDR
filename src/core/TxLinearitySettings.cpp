#include "core/TxLinearitySettings.h"

#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/RadioSettingsScope.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace AetherSDR {
namespace {

const QString kRootKey = QStringLiteral("TxLinearity");
constexpr int kRadioSchemaVersion = 1;

constexpr const char* kFieldDaxChannel = "daxChannel";
constexpr const char* kFieldAverages = "averages";
constexpr const char* kFieldTimeout = "timeoutSec";
constexpr const char* kFieldWindow = "window";
constexpr const char* kFieldMaxOrder = "maxOrder";
constexpr const char* kFieldPowerSource = "powerSource";
constexpr const char* kFieldOwedTuneMode = "owedTuneMode";
constexpr const char* kFieldOwedReceiver = "owedReceiver";

QJsonObject stored()
{
    const QString json = AppSettings::instance().value(kRootKey, QString{}).toString();
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

// Null: nothing is owed there any more. Never the family's row: a debt is one
// radio's.
bool storeOwed(const RadioSettingsScope& radio, const char* field, const QJsonValue& what)
{
    const auto failed = [&](const char* why) {
        qCWarning(lcTransmit) << "Linearity check:" << field << "not stored:" << why;
        return false;
    };
    if (!radio.isValid() || !radio.hasRadioIdentity()) {
        return failed("no radio identity");
    }
    int version = 0;
    AppSettings::FeatureReadStatus status;
    QJsonObject doc = radio.featureExact(kRootKey, &version, &status);
    if (version > kRadioSchemaVersion || status == AppSettings::FeatureReadStatus::Corrupt
        || status == AppSettings::FeatureReadStatus::Unavailable) {
        return failed("the radio's document is unreadable or newer");
    }
    if (what.isNull()) {
        if (!doc.contains(QLatin1String(field))) {
            return true;
        }
        doc.remove(QLatin1String(field));
    } else {
        doc[QLatin1String(field)] = what;
    }
    const bool written = doc.isEmpty() ? radio.removeFeature(kRootKey)
                                       : radio.setFeature(kRootKey, kRadioSchemaVersion, doc);
    return written || failed("the write did not persist");
}

QJsonValue owed(const RadioSettingsScope& radio, const char* field)
{
    return radio.hasRadioIdentity() ? radio.featureExact(kRootKey).value(QLatin1String(field))
                                    : QJsonValue();
}

// Read one field, keeping the caller's default when the key is absent OR
// stored with the wrong JSON type. isDouble()/isString() rather than a bare
// toInt() so a document that has drifted degrades field by field instead of
// silently substituting zero — which for `averages` or `timeoutSec` would be a
// meaningfully wrong configuration, not a cosmetic one.
int readInt(const QJsonObject& obj, const char* field, int fallback)
{
    const QJsonValue v = obj.value(QLatin1String(field));
    return v.isDouble() ? v.toInt(fallback) : fallback;
}

QString readString(const QJsonObject& obj, const char* field, const QString& fallback)
{
    const QJsonValue v = obj.value(QLatin1String(field));
    return v.isString() ? v.toString() : fallback;
}

}  // namespace

QString TxLinearitySettings::rootKey()
{
    return kRootKey;
}

void TxLinearitySettings::clampToValidRanges()
{
    daxChannel = std::clamp(daxChannel, 1, 4);
    averages = std::clamp(averages, 1, 64);
    // Never above the 10 s ceiling, and never zero — "no timeout" is
    // not a configuration that can exist.
    timeoutSec = std::clamp(timeoutSec, 1, 10);
    // Odd orders only, and 7 is the practical limit for a feedback path with
    // ~80 dB of dynamic range.
    if (maxOrder != 3 && maxOrder != 5 && maxOrder != 7) {
        maxOrder = 7;
    }
    // An unrecognized window name falls back to the default rather than
    // leaving the combo with no valid selection; windowKindFromKey() applies
    // the same fallback on the DSP side, so the two agree.
    if (window != QStringLiteral("blackman-harris-7")
        && window != QStringLiteral("blackman-harris-4")
        && window != QStringLiteral("hann") && window != QStringLiteral("flat-top")) {
        window = QStringLiteral("blackman-harris-7");
    }
}

TxLinearitySettings TxLinearitySettings::load()
{
    TxLinearitySettings out;

    const QJsonObject obj = stored();   // empty: the defaults ARE the answer
    out.daxChannel = readInt(obj, kFieldDaxChannel, out.daxChannel);
    out.averages = readInt(obj, kFieldAverages, out.averages);
    out.timeoutSec = readInt(obj, kFieldTimeout, out.timeoutSec);
    out.window = readString(obj, kFieldWindow, out.window);
    out.maxOrder = readInt(obj, kFieldMaxOrder, out.maxOrder);
    out.powerSource = readString(obj, kFieldPowerSource, out.powerSource);

    out.clampToValidRanges();
    return out;
}

void TxLinearitySettings::save() const
{
    QJsonObject obj;
    obj[QLatin1String(kFieldDaxChannel)] = daxChannel;
    obj[QLatin1String(kFieldAverages)] = averages;
    obj[QLatin1String(kFieldTimeout)] = timeoutSec;
    obj[QLatin1String(kFieldWindow)] = window;
    obj[QLatin1String(kFieldMaxOrder)] = maxOrder;
    obj[QLatin1String(kFieldPowerSource)] = powerSource;
    AppSettings& settings = AppSettings::instance();
    settings.setValue(kRootKey,
                      QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    settings.save();
}

QString TxLinearitySettings::owedTuneMode(const RadioSettingsScope& radio)
{
    return owed(radio, kFieldOwedTuneMode).toString();
}

bool TxLinearitySettings::setOwedTuneMode(const RadioSettingsScope& radio, const QString& mode)
{
    return storeOwed(radio, kFieldOwedTuneMode, mode.isEmpty() ? QJsonValue() : QJsonValue(mode));
}

QJsonObject TxLinearitySettings::owedReceiver(const RadioSettingsScope& radio)
{
    return owed(radio, kFieldOwedReceiver).toObject();
}

bool TxLinearitySettings::setOwedReceiver(const RadioSettingsScope& radio, const QJsonObject& receiver)
{
    return storeOwed(radio, kFieldOwedReceiver, receiver.isEmpty() ? QJsonValue() : QJsonValue(receiver));
}

}  // namespace AetherSDR
