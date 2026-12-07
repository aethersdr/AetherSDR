#pragma once

#include <QList>
#include <QString>

class QJsonObject;

namespace AetherSDR::anan {

class AnanSettings {
public:
    static int ddc0RateKsps();
    static void setDdc0RateKsps(int ksps);

    static bool ditherEnabled();
    static void setDitherEnabled(bool on);
    static bool randomEnabled();
    static void setRandomEnabled(bool on);
    static int ddc0AdcIndex();
    static void setDdc0AdcIndex(int index);
    static bool bypassAdc0Filters();
    static void setBypassAdc0Filters(bool on);
    static bool bypassAdc1Filters();
    static void setBypassAdc1Filters(bool on);

    static bool speakerAudioEnabled();
    static void setSpeakerAudioEnabled(bool on);

    static bool bandFiltersEnabled();
    static void setBandFiltersEnabled(bool on);

    static bool speakerAmpMuted();
    static void setSpeakerAmpMuted(bool on);

    [[nodiscard]] static QList<int> validDdc0RatesKsps();

    static void reset();

private:
    static QJsonObject readObj();
    static void writeObj(const QJsonObject& obj);
};

}
