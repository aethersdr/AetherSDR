// The radio's voice-stage gauges (#7524 condition 3), socket-free:
//
//   T-GAUGE-1  MeterModel routes TX:EQPEAK, TX:LEVELERGAIN and TX:CFCGAIN as the
//              HL2 declares them (source TX, no explicit waveform index):
//              defined or not, a sample unconverted, cleared on withdrawal,
//              on disconnect (clear) and on a TX slice change, and says so
//   T-GAUGE-2  the TX proc applet builds one gauge per stage, hidden; each
//              shows only while its meter is defined, a reading moves it, a
//              reset or a withdrawal puts it back to its floor (no reading);
//              the Phone applet no longer carries them

#include "TestSettingsProfile.h"
#include "gui/HGauge.h"
#include "gui/PhoneCwApplet.h"
#include "gui/TxProcApplet.h"
#include "models/MeterModel.h"

#include <QApplication>

#include <cmath>
#include <cstdio>
#include <vector>

using namespace AetherSDR;
using Stage = MeterModel::TxStageMeter;

namespace {

int failures = 0;

void check(bool condition, const char* description)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", description);
    if (!condition) {
        ++failures;
    }
}

bool near(float a, float b) { return std::fabs(a - b) < 0.01f; }

// As Hl2Backend::defineMeters declares them.
MeterDef hl2Meter(int index, const char* source, const char* name, const char* unit)
{
    MeterDef d;
    d.index = index;
    d.source = QString::fromLatin1(source);
    d.name = QString::fromLatin1(name);
    d.unit = QString::fromLatin1(unit);
    d.low = -100.0;
    d.high = 20.0;
    return d;
}

void defineHl2(MeterModel& model, bool eq, bool leveler, bool cfc)
{
    model.defineMeter(hl2Meter(1, "SLC", "LEVEL", "dBm"));
    model.defineMeter(hl2Meter(9, "TX", "ALCGAIN", "dB"));
    if (eq) {
        model.defineMeter(hl2Meter(13, "TX", "EQPEAK", "dBFS"));
    }
    if (leveler) {
        model.defineMeter(hl2Meter(14, "TX", "LEVELERGAIN", "dB"));
    }
    if (cfc) {
        model.defineMeter(hl2Meter(15, "TX", "CFCGAIN", "dB"));
    }
}

void modelRouting()
{
    {
        MeterModel model;
        defineHl2(model, false, false, false);
        check(!model.hasTxStageMeter(Stage::EqPeak) && !model.hasTxStageMeter(Stage::LevelerGain)
                  && !model.hasTxStageMeter(Stage::CfcGain),
              "T-GAUGE-1: an HL2 with no stage on defines no stage meter");
    }
    MeterModel model;
    defineHl2(model, true, false, true);
    check(model.hasTxStageMeter(Stage::EqPeak) && !model.hasTxStageMeter(Stage::LevelerGain)
              && model.hasTxStageMeter(Stage::CfcGain),
          "T-GAUGE-1: each defined stage meter is reported, and only those");
    check(!model.hasTxStageMeterValue(Stage::EqPeak),
          "T-GAUGE-1: defined is not a reading");

    std::vector<std::pair<int, float>> seen;
    QObject::connect(&model, &MeterModel::txStageMeterChanged,
                     [&seen](int which, float v) { seen.emplace_back(which, v); });
    model.updateValueByName(QStringLiteral("TX"), QStringLiteral("EQPEAK"), -7.5f);
    model.updateValueByName(QStringLiteral("TX"), QStringLiteral("CFCGAIN"), 2.25f);
    check(seen.size() == 2 && seen[0].first == 0 && near(seen[0].second, -7.5f)
              && seen[1].first == 2 && near(seen[1].second, 2.25f),
          "T-GAUGE-1: samples reach the signal unconverted, by stage");
    check(model.hasTxStageMeterValue(Stage::EqPeak)
              && near(model.txStageMeterValue(Stage::EqPeak), -7.5f)
              && near(model.txStageMeterValue(Stage::CfcGain), 2.25f),
          "T-GAUGE-1: ... and the accessors");
    check(!model.updateValueByName(QStringLiteral("TX"), QStringLiteral("LEVELERGAIN"), 3.0f)
              && !model.hasTxStageMeterValue(Stage::LevelerGain),
          "T-GAUGE-1: an undefined stage takes no sample");
    check(near(model.alcGainDb(), 0.0f) && !model.hasAlcGainValue(),
          "T-GAUGE-1: a stage sample is not an ALC gain");

    seen.clear();
    model.removeMeter(13);
    check(!model.hasTxStageMeter(Stage::EqPeak) && !model.hasTxStageMeterValue(Stage::EqPeak)
              && seen.size() == 1 && seen[0].first == 0,
          "T-GAUGE-1: withdrawing EQPEAK clears its reading and says so");
    check(model.hasTxStageMeterValue(Stage::CfcGain),
          "T-GAUGE-1: ... and leaves the CFC's");

    seen.clear();
    model.setActiveTxSlice(1);
    check(!model.hasTxStageMeterValue(Stage::CfcGain) && seen.size() == 1 && seen[0].first == 2,
          "T-GAUGE-1: a TX slice change clears the readings and says so");

    model.setActiveTxSlice(0);
    model.updateValueByName(QStringLiteral("TX"), QStringLiteral("CFCGAIN"), 1.0f);
    model.clear();
    check(!model.hasTxStageMeter(Stage::CfcGain) && !model.hasTxStageMeterValue(Stage::CfcGain),
          "T-GAUGE-1: disconnect (clear) drops the definitions and the readings");
}

HGauge* gauge(QWidget& applet, const char* name)
{
    // HGauge has no Q_OBJECT: find it as a QWidget (phone_cw_level_meter_state_test).
    return static_cast<HGauge*>(applet.findChild<QWidget*>(QString::fromLatin1(name)));
}

void appletGauges()
{
    TxProcApplet applet;
    HGauge* eq = gauge(applet, "txProcEqGauge");
    HGauge* lvl = gauge(applet, "txProcLevelerGauge");
    HGauge* cfc = gauge(applet, "txProcCfcGauge");
    check(eq && lvl && cfc, "T-GAUGE-2: one gauge per stage, in the TX proc applet");
    if (!eq || !lvl || !cfc) {
        return;
    }
    {
        PhoneCwApplet phone;
        check(!gauge(phone, "phoneRadioEqGauge") && !gauge(phone, "phoneRadioLevelerGauge")
                  && !gauge(phone, "phoneRadioCfcGauge") && gauge(phone, "phoneAlcGainGauge"),
              "T-GAUGE-2: the Phone applet keeps ALC Gain and no longer carries the stage gauges");
    }
    check(eq->isHidden() && lvl->isHidden() && cfc->isHidden(),
          "T-GAUGE-2: every stage gauge is built hidden (the panel is shared)");
    check(!eq->accessibleName().isEmpty() && !lvl->accessibleName().isEmpty()
              && !cfc->accessibleName().isEmpty() && !eq->accessibleDescription().isEmpty()
              && !lvl->accessibleDescription().isEmpty() && !cfc->accessibleDescription().isEmpty(),
          "T-GAUGE-2: each gauge has an accessible name and description");

    applet.setHasTxStageMeter(0, true);
    applet.setHasTxStageMeter(2, true);
    check(!eq->isHidden() && lvl->isHidden() && !cfc->isHidden(),
          "T-GAUGE-2: a defined meter shows its gauge, and only its gauge");

    applet.updateTxStageMeter(0, -7.5f);
    applet.updateTxStageMeter(2, 3.0f);
    check(near(eq->value(), -7.5f) && near(cfc->value(), 3.0f),
          "T-GAUGE-2: a reading moves its gauge");
    applet.updateTxStageMeter(5, 1.0f);
    applet.setHasTxStageMeter(-1, true);
    check(near(eq->value(), -7.5f) && lvl->isHidden(), "T-GAUGE-2: an index out of range is ignored");

    applet.resetTxStageMeters();
    check(near(eq->value(), -40.0f) && near(lvl->value(), 0.0f) && near(cfc->value(), -20.0f),
          "T-GAUGE-2: a reset puts each gauge at its floor (no reading)");

    applet.updateTxStageMeter(2, 4.0f);
    applet.setHasTxStageMeter(2, false);
    check(cfc->isHidden() && near(cfc->value(), -20.0f),
          "T-GAUGE-2: a withdrawn meter hides its gauge and drops the reading");
}

}  // namespace

int main(int argc, char** argv)
{
    qputenv("AETHER_AUTOMATION", "1");
    TestSettingsProfile profile(QStringLiteral("tx-stage-gauges-test"));
    QApplication app(argc, argv);
    modelRouting();
    appletGauges();
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
