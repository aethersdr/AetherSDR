#include "FlexStatusTestSupport.h"
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "models/MeterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QCoreApplication>
#include <QFile>
#include <QSignalSpy>

#include <cmath>
#include <cstdio>
#include <memory>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) {
        ++g_failures;
    }
}

constexpr int kBeforeFilterMeter = 21;
constexpr int kAfterFilterMeter = 24;
constexpr int kConfirmSamples = 5;

qint16 rawDb(float db)
{
    return static_cast<qint16>(std::lround(db * 128.0f));
}

MeterDef filterMeter(int index, const QString& name)
{
    MeterDef def;
    def.index = index;
    def.source = QStringLiteral("TX-");
    def.sourceIndex = 8;
    def.name = name;
    def.unit = QStringLiteral("dBFS");
    def.low = -150.0;
    def.high = 20.0;
    return def;
}

struct Fixture {
    RadioModel model;
    QSignalSpy warnings{&model, &RadioModel::txFilterBlockingAudio};

    Fixture()
    {
        model.meterModel().defineMeter(
            filterMeter(kBeforeFilterMeter, QStringLiteral("SC_FILT_1")));
        model.meterModel().defineMeter(
            filterMeter(kAfterFilterMeter, QStringLiteral("SC_FILT_2")));
    }

    void reportTransmitting(bool on)
    {
        FlexStatusTestPeer::status(model, QStringLiteral("interlock"),
            {{"tx_client_handle", "0x0"}, {"state", on ? "TRANSMITTING" : "READY"}});
    }

    void reportLevels(float before, float after, int packets)
    {
        for (int i = 0; i < packets; ++i) {
            model.meterModel().updateValues({kBeforeFilterMeter, kAfterFilterMeter},
                                            {rawDb(before), rawDb(after)});
        }
    }

    void reportTxSlice(const QString& mode)
    {
        FlexStatusTestPeer::status(model, QStringLiteral("slice 0"),
            {{"in_use", "1"}, {"client_handle", "0x0"}, {"pan", "0x40000000"},
             {"mode", mode}, {"tx", "1"}});
    }
};

void testAttenuationThreshold()
{
    struct Case {
        float before;
        float after;
        qsizetype expected;
        const char* what;
    };
    const Case cases[] = {
        {-7.70f, -11.31f, 0, "3.6 dB of attenuation gives no warning"},
        {-8.30f, -38.95f, 0, "30.7 dB of attenuation gives no warning"},
        {-9.16f, -48.16f, 0, "39 dB of attenuation gives no warning"},
        {-9.16f, -50.16f, 1, "41 dB of attenuation warns"},
        {-9.16f, -55.85f, 1, "46.7 dB of attenuation warns"},
        {-8.88f, -64.98f, 1, "56.1 dB of attenuation warns"},
        {-70.0f, -140.0f, 0, "no warning without audio ahead of the filter"},
    };
    for (const Case& c : cases) {
        Fixture f;
        f.reportTxSlice(QStringLiteral("USB"));
        f.reportTransmitting(true);
        f.reportLevels(c.before, c.after, 2 * kConfirmSamples);
        check(f.warnings.size() == c.expected, c.what);
    }
}

void testOneWarningPerTransmission()
{
    Fixture f;
    f.reportTxSlice(QStringLiteral("USB"));
    f.reportLevels(-9.0f, -65.0f, 2 * kConfirmSamples);
    check(f.warnings.isEmpty(), "no warning while receiving");

    f.reportTransmitting(true);
    f.reportLevels(-9.0f, -65.0f, kConfirmSamples - 1);
    check(f.warnings.isEmpty(), "no warning before the confirmation count");
    f.reportLevels(-9.0f, -65.0f, 1);
    check(f.warnings.size() == 1, "the confirmation count warns");
    f.reportLevels(-9.0f, -65.0f, 4 * kConfirmSamples);
    check(f.warnings.size() == 1, "one transmission warns once");

    f.reportTransmitting(false);
    f.reportTransmitting(true);
    f.reportLevels(-9.0f, -65.0f, 4 * kConfirmSamples);
    check(f.warnings.size() == 2,
          "the next transmission warns again without receive-time meters");
}

void testCwIsExcluded()
{
    for (const QString& mode : {QStringLiteral("CW"), QStringLiteral("USB")}) {
        Fixture f;
        f.reportTxSlice(mode);
        const SliceModel* tx = f.model.txSlice();
        check(tx && tx->mode() == mode, "the TX slice reports the mode under test");
        f.reportTransmitting(true);
        f.reportLevels(-9.0f, -65.0f, 2 * kConfirmSamples);
        const bool cw = mode == QStringLiteral("CW");
        check(f.warnings.size() == (cw ? 0 : 1),
              cw ? "a CW transmission gives no warning" : "a USB transmission warns");
        if (!cw && !f.warnings.isEmpty()) {
            check(f.warnings.constFirst().at(2).toString() == tx->panId()
                      && !tx->panId().isEmpty(),
                  "the warning names the TX slice's panadapter");
        }
    }
}

void testWarningUsesThePanadapterFallbackChain()
{
    QFile file(QStringLiteral(AETHER_SOURCE_DIR "/src/gui/MainWindow.cpp"));
    check(file.open(QIODevice::ReadOnly | QIODevice::Text), "MainWindow.cpp opens");
    const QString source = QString::fromUtf8(file.readAll());
    const qsizetype start = source.indexOf(QStringLiteral("&RadioModel::txFilterBlockingAudio"));
    const qsizetype card = source.indexOf(QStringLiteral("showTxFilterNotification("), start);
    check(start >= 0 && card > start
              && source.mid(start, card - start)
                     .contains(QStringLiteral("spectrumForPanIdOrTxSlice(panId)")),
          "the TX filter warning tries the TX and active slices before the status bar");
}

}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("radiomodel-tx-filter-loss"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();
    testAttenuationThreshold();
    testOneWarningPerTransmission();
    testCwIsExcluded();
    testWarningUsesThePanadapterFallbackChain();
    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
