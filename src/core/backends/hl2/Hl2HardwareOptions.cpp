#include "core/backends/hl2/Hl2HardwareOptions.h"

#include "core/RadioSettingsScope.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QtGlobal>

#include <cmath>

namespace AetherSDR {

namespace {
constexpr const char* kFieldCodec       = "codec";
constexpr const char* kFieldDither      = "ditherBit";
constexpr const char* kFieldRandom      = "randomBit";
constexpr const char* kFieldFilterBoard = "filterBoard";
constexpr const char* kFieldN2adrHpf    = "n2adrHpf";
constexpr const char* kFieldCl1         = "cl1RefClock";
constexpr const char* kFieldAtu         = "atuGateware";
constexpr const char* kFieldSpeaker     = "speakerLevelPercent";
constexpr const char* kFieldMicBoost    = "codecMicBoost";

bool boolField(const QJsonObject& doc, const char* key, bool defaultValue)
{
    const QJsonValue v = doc.value(QLatin1String(key));
    return v.isBool() ? v.toBool() : defaultValue;
}

int intField(const QJsonObject& doc, const char* key, int defaultValue)
{
    const QJsonValue v = doc.value(QLatin1String(key));
    if (!v.isDouble())
        return defaultValue;
    const double d = v.toDouble();
    if (!std::isfinite(d))
        return defaultValue;
    return static_cast<int>(std::llround(d));
}
}

Hl2HardwareOptions Hl2HardwareOptions::load(const RadioSettingsScope& scope,
                                            std::optional<Codec>* storedCodec,
                                            std::optional<FilterBoard>* storedFilterBoard)
{
    Hl2HardwareOptions opts;
    if (storedCodec) {
        storedCodec->reset();
    }
    if (storedFilterBoard) {
        storedFilterBoard->reset();
    }
    if (!scope.isValid())
        return opts;
    const QJsonObject doc = scope.feature(QLatin1String(kFeature));
    if (doc.isEmpty())
        return opts;
    opts.codec = clampCodec(intField(doc, kFieldCodec, static_cast<int>(opts.codec)));
    if (storedCodec && doc.contains(QLatin1String(kFieldCodec))) {
        *storedCodec = opts.codec;
    }
    opts.ditherBit   = boolField(doc, kFieldDither, opts.ditherBit);
    opts.randomBit   = boolField(doc, kFieldRandom, opts.randomBit);
    opts.filterBoard = clampFilterBoard(
        intField(doc, kFieldFilterBoard, static_cast<int>(opts.filterBoard)));
    if (storedFilterBoard && doc.contains(QLatin1String(kFieldFilterBoard))) {
        *storedFilterBoard = opts.filterBoard;
    }
    opts.n2adrHpf    = boolField(doc, kFieldN2adrHpf, opts.n2adrHpf);
    opts.cl1RefClock = boolField(doc, kFieldCl1, opts.cl1RefClock);
    opts.atuGateware = boolField(doc, kFieldAtu, opts.atuGateware);
    opts.codecMicBoost = boolField(doc, kFieldMicBoost, opts.codecMicBoost);
    opts.speakerLevelPercent = clampSpeakerLevel(
        intField(doc, kFieldSpeaker, opts.speakerLevelPercent));
    return opts;
}

void Hl2HardwareOptions::save(const RadioSettingsScope& scope,
                              const Hl2HardwareOptions& opts, bool writeCodec,
                              bool writeFilterBoard)
{
    if (!scope.isValid())
        return;
    int storedVersion = 0;
    AppSettings::FeatureReadStatus status = AppSettings::FeatureReadStatus::Unavailable;
    QJsonObject doc = scope.featureExact(QLatin1String(kFeature), &storedVersion, &status);
    if (status == AppSettings::FeatureReadStatus::Corrupt
        || status == AppSettings::FeatureReadStatus::Unavailable
        || storedVersion > kSchemaVersion) {
        qWarning("Hl2HardwareOptions: refusing to overwrite unreadable or newer hardware options");
        return;
    }
    if (writeCodec) {
        doc[QLatin1String(kFieldCodec)] = static_cast<int>(opts.codec);
    }
    doc[QLatin1String(kFieldDither)]      = opts.ditherBit;
    doc[QLatin1String(kFieldRandom)]      = opts.randomBit;
    if (writeFilterBoard) {
        doc[QLatin1String(kFieldFilterBoard)] = static_cast<int>(opts.filterBoard);
    }
    doc[QLatin1String(kFieldN2adrHpf)]    = opts.n2adrHpf;
    doc[QLatin1String(kFieldCl1)]         = opts.cl1RefClock;
    doc[QLatin1String(kFieldAtu)]         = opts.atuGateware;
    doc[QLatin1String(kFieldMicBoost)]    = opts.codecMicBoost;
    doc[QLatin1String(kFieldSpeaker)]     = clampSpeakerLevel(opts.speakerLevelPercent);
    if (!scope.setFeature(QLatin1String(kFeature), kSchemaVersion, doc))
        qWarning("Hl2HardwareOptions: hardware options did not persist");
    AppSettings::instance().save();
}

}
