#include "core/backends/anan/AnanSettings.h"

#include "core/AppSettings.h"
#include "core/backends/anan/P2Protocol.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <iterator>

namespace AetherSDR::anan {
namespace {

const QString kRootKey = QStringLiteral("Anan");

constexpr const char* kFieldDdc0RateKsps      = "ddc0RateKsps";
constexpr const char* kFieldDither            = "dither";
constexpr const char* kFieldRandom            = "random";
constexpr const char* kFieldDdc0AdcIndex      = "ddc0AdcIndex";
constexpr const char* kFieldBypassAdc0Filters = "bypassAdc0Filters";
constexpr const char* kFieldSpeakerAudioEnabled = "speakerAudioEnabled";
constexpr const char* kFieldBypassAdc1Filters = "bypassAdc1Filters";
constexpr const char* kFieldBandFilters       = "bandFilters";
constexpr const char* kFieldSpeakerAmpMuted   = "speakerAmpMuted";

}

QJsonObject AnanSettings::readObj()
{
    const QString json = AppSettings::instance().value(kRootKey, QString{}).toString();
    if (json.isEmpty())
        return {};
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

void AnanSettings::writeObj(const QJsonObject& obj)
{
    auto& s = AppSettings::instance();
    s.setValue(kRootKey,
               QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    s.save();
}

int AnanSettings::ddc0RateKsps()
{
    const int v = readObj().value(QLatin1String(kFieldDdc0RateKsps)).toInt(48);
    return v > 0 ? v : 48;
}

void AnanSettings::setDdc0RateKsps(int ksps)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldDdc0RateKsps)] = ksps;
    writeObj(obj);
}

bool AnanSettings::ditherEnabled()
{
    return readObj().value(QLatin1String(kFieldDither)).toBool(true);
}

void AnanSettings::setDitherEnabled(bool on)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldDither)] = on;
    writeObj(obj);
}

bool AnanSettings::randomEnabled()
{
    return readObj().value(QLatin1String(kFieldRandom)).toBool(true);
}

void AnanSettings::setRandomEnabled(bool on)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldRandom)] = on;
    writeObj(obj);
}

int AnanSettings::ddc0AdcIndex()
{
    const int v = readObj().value(QLatin1String(kFieldDdc0AdcIndex)).toInt(0);
    return v == 1 ? 1 : 0;
}

void AnanSettings::setDdc0AdcIndex(int index)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldDdc0AdcIndex)] = (index == 1 ? 1 : 0);
    writeObj(obj);
}

bool AnanSettings::bypassAdc0Filters()
{
    return readObj().value(QLatin1String(kFieldBypassAdc0Filters)).toBool(true);
}

void AnanSettings::setBypassAdc0Filters(bool on)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldBypassAdc0Filters)] = on;
    writeObj(obj);
}

bool AnanSettings::speakerAudioEnabled()
{
    return readObj().value(QLatin1String(kFieldSpeakerAudioEnabled)).toBool(false);
}

void AnanSettings::setSpeakerAudioEnabled(bool on)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldSpeakerAudioEnabled)] = on;
    writeObj(obj);
}

bool AnanSettings::bypassAdc1Filters()
{
    return readObj().value(QLatin1String(kFieldBypassAdc1Filters)).toBool(true);
}

void AnanSettings::setBypassAdc1Filters(bool on)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldBypassAdc1Filters)] = on;
    writeObj(obj);
}

bool AnanSettings::bandFiltersEnabled()
{
    return readObj().value(QLatin1String(kFieldBandFilters)).toBool(false);
}

void AnanSettings::setBandFiltersEnabled(bool on)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldBandFilters)] = on;
    writeObj(obj);
}

bool AnanSettings::speakerAmpMuted()
{
    return readObj().value(QLatin1String(kFieldSpeakerAmpMuted)).toBool(false);
}

void AnanSettings::setSpeakerAmpMuted(bool on)
{
    QJsonObject obj = readObj();
    obj[QLatin1String(kFieldSpeakerAmpMuted)] = on;
    writeObj(obj);
}

QList<int> AnanSettings::validDdc0RatesKsps()
{
    QList<int> rates;
    rates.reserve(static_cast<int>(std::size(kDdc0RatesKsps)));
    for (const int ksps : kDdc0RatesKsps)
        rates.append(ksps);
    return rates;
}

void AnanSettings::reset()
{
    writeObj({});
}

}
