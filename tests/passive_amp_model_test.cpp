// Passive amplifier (no data link): the output estimate, the band it is made
// on, the settings round trip, the bundled presets, and where the shared TX
// meters take their power from once one is in line. No GUI, no radio, no RF;
// the settings store is a private temporary profile.
//
// Run:  ./build/passive_amp_model_test

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/PeripheralSettings.h"
#include "gui/SharedTxMeterSelection.h"
#include "models/MeterModel.h"
#include "models/PassiveAmpModel.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QStringList>

#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-72s %s\n", ok ? "[ OK ]" : "[FAIL]", name, detail.c_str());
    if (!ok) {
        ++g_failed;
    }
}

bool near(double a, double b, double tol = 1e-6)
{
    return std::fabs(a - b) <= tol;
}

std::string num(double v)
{
    return std::to_string(v);
}

PassiveAmpConfig referenceConfig()
{
    PassiveAmpConfig c;
    c.name = QStringLiteral("Test PA");
    c.nominalWatts = 100.0;
    c.maxOutputWatts = 125.0;
    c.maxInputWatts = 5.0;
    c.defaultGain = {14.0, PassiveAmpGainSource::Datasheet, QDate()};
    c.limitDrive = true;
    return c;
}

PassiveAmpRadio hl2Radio();

// Ties the model to the HL2 the way the user does: connected, then
// "Use with the connected radio".
void tieToHl2(PassiveAmpModel& model)
{
    model.setConnectedRadio(hl2Radio());
    model.bindToConnectedRadio();
}

void estimateMath()
{
    const PassiveAmpConfig c = referenceConfig();
    const PassiveAmpEstimate e = estimatePassiveAmpOutput(c, QStringLiteral("40m"), 4.0);
    // 4 W + 14 dB = 4 * 10^1.4 = 100.475 W
    report("gain math: 4 W + 14 dB", e.available && near(e.watts, 4.0 * std::pow(10.0, 1.4), 1e-9),
           num(e.watts));
    report("gain math: not saturated, over nominal at 100.5 W",
           !e.saturated && e.overNominal && !e.inputAboveMaximum);
    const PassiveAmpEstimate low = estimatePassiveAmpOutput(c, QStringLiteral("40m"), 1.0);
    report("gain math: 1 W + 14 dB = 25.1 W, under nominal",
           near(low.watts, 25.118864315, 1e-6) && !low.overNominal, num(low.watts));
    const PassiveAmpEstimate zero = estimatePassiveAmpOutput(c, QStringLiteral("40m"), 0.0);
    report("gain math: no drive, no output", zero.available && zero.watts == 0.0);
    const PassiveAmpEstimate negative = estimatePassiveAmpOutput(c, QStringLiteral("40m"), -3.0);
    report("gain math: negative drive reads as none", negative.watts == 0.0);
}

void saturation()
{
    const PassiveAmpConfig c = referenceConfig();
    const PassiveAmpEstimate e = estimatePassiveAmpOutput(c, QStringLiteral("20m"), 5.0);
    // 5 W + 14 dB = 125.6 W, above the 125 W ceiling
    report("saturation: capped at maximum output", e.saturated && near(e.watts, 125.0), num(e.watts));
    report("saturation: 5 W is not above the 5 W maximum input", !e.inputAboveMaximum);
    const PassiveAmpEstimate over = estimatePassiveAmpOutput(c, QStringLiteral("20m"), 6.0);
    report("input above maximum: 6 W into a 5 W input", over.inputAboveMaximum && over.saturated);
}

void bypassAndCoverage()
{
    PassiveAmpConfig c = referenceConfig();
    c.inLine = false;
    const PassiveAmpEstimate bypassed = estimatePassiveAmpOutput(c, QStringLiteral("40m"), 6.0);
    report("bypass: no estimate", !bypassed.available && bypassed.watts == 0.0
           && bypassed.unavailableReason == QStringLiteral("Bypassed"));
    report("bypass: no input warning (the amplifier is out of the path)",
           !bypassed.inputAboveMaximum);

    c = referenceConfig();
    c.uncoveredBands = {QStringLiteral("6m")};
    const PassiveAmpEstimate uncovered = estimatePassiveAmpOutput(c, QStringLiteral("6m"), 4.0);
    report("uncovered band: no estimate", !uncovered.available && uncovered.watts == 0.0);
    report("uncovered band: still warns about drive above maximum",
           estimatePassiveAmpOutput(c, QStringLiteral("6m"), 7.0).inputAboveMaximum);
    report("uncovered band: other bands still estimated",
           estimatePassiveAmpOutput(c, QStringLiteral("10m"), 4.0).available);
    report("no band (outside every window): no estimate",
           !estimatePassiveAmpOutput(c, QString(), 4.0).available);
}

void perBandOverride()
{
    PassiveAmpConfig c = referenceConfig();
    c.bandGain.insert(QStringLiteral("6m"), {10.0, PassiveAmpGainSource::Measured, QDate(2026, 12, 22)});
    const PassiveAmpEstimate six = estimatePassiveAmpOutput(c, QStringLiteral("6m"), 5.0);
    report("per-band override: 6 m uses 10 dB", near(six.gain.db, 10.0) && near(six.watts, 50.0),
           num(six.watts));
    report("per-band override: carries its provenance",
           six.gain.source == PassiveAmpGainSource::Measured && six.gain.date == QDate(2026, 12, 22));
    const PassiveAmpEstimate forty = estimatePassiveAmpOutput(c, QStringLiteral("40m"), 4.0);
    report("per-band override: other bands keep the default", near(forty.gain.db, 14.0)
           && forty.gain.source == PassiveAmpGainSource::Datasheet);
}

void perBandNominal()
{
    PassiveAmpConfig c = referenceConfig();
    c.bandNominalWatts.insert(QStringLiteral("6m"), 80.0);
    report("per-band nominal: 6 m is 80 W", near(c.nominalForBand(QStringLiteral("6m")), 80.0));
    report("per-band nominal: other bands and no band use the default",
           near(c.nominalForBand(QStringLiteral("40m")), 100.0) && near(c.nominalForBand(QString()), 100.0));
    // 3.5 W + 14 dB = 87.9 W: above 80 W on 6 m, below 100 W on 40 m.
    const PassiveAmpEstimate six = estimatePassiveAmpOutput(c, QStringLiteral("6m"), 3.5);
    report("per-band nominal: over nominal on 6 m at 88 W", six.overNominal, num(six.watts));
    const PassiveAmpEstimate forty = estimatePassiveAmpOutput(c, QStringLiteral("40m"), 3.5);
    report("per-band nominal: not over nominal on 40 m at 88 W", !forty.overNominal);
    report("per-band nominal: over nominal with a measurement on 6 m",
           estimatePassiveAmpOutput(c, QStringLiteral("6m"), 0.0, 85.0).overNominal);
    PassiveAmpConfig high = c;
    high.bandNominalWatts.insert(QStringLiteral("10m"), 130.0);
    report("per-band nominal: above the maximum output is invalid", !high.invalidReason().isEmpty());

    PassiveAmpModel model;
    model.setConfig(c);
    model.setTxFrequencyMhz(50.1);
    report("model: nominal on the current band", near(model.nominalOnBand(), 80.0));
    model.setTxFrequencyMhz(7.1);
    report("model: nominal follows the band", near(model.nominalOnBand(), 100.0));
}

void measuredWins()
{
    const PassiveAmpConfig c = referenceConfig();
    const PassiveAmpEstimate e = estimatePassiveAmpOutput(c, QStringLiteral("40m"), 4.0, 87.0);
    report("measured output wins over the estimate", e.measured && near(e.watts, 87.0));
    PassiveAmpConfig bypassed = c;
    bypassed.inLine = false;
    report("measured output does not revive a bypassed amplifier",
           !estimatePassiveAmpOutput(bypassed, QStringLiteral("40m"), 4.0, 87.0).available);

    PassiveAmpModel model;
    model.setConfig(c);
    model.setPresent(true);
    tieToHl2(model);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    report("model: estimate before a measurement", !model.estimate().measured);
    model.setMeasuredOutput(90.0, true);
    report("model: fresh measurement wins", model.estimate().measured && near(model.estimate().watts, 90.0));
    model.clearMeasuredOutput();
    report("model: cleared measurement falls back to the estimate", !model.estimate().measured);
}

void feedbackSettings()
{
    PassiveAmpConfig c = referenceConfig();
    report("feedback: measuring is off by default, figures unset",
           !c.measureFromFeedback && !c.feedbackAttenuationDb && !c.feedbackPortLossDb
           && !c.samplerCouplingDb && !c.feedbackCalibrated());
    c.measureFromFeedback = true;
    c.feedbackAttenuationDb = 20;
    c.feedbackPortLossDb = 21.5;
    report("feedback: one figure entered is not calibrated", !c.feedbackCalibrated());
    c.samplerCouplingDb = 54.2;
    report("feedback: both figures entered is calibrated", c.feedbackCalibrated());
    report("feedback: json round trip", PassiveAmpConfig::fromJson(c.toJson()) == c);
    PassiveAmpConfig unset = referenceConfig();
    unset.measureFromFeedback = true;
    const PassiveAmpConfig back = PassiveAmpConfig::fromJson(unset.toJson());
    report("feedback: unset figures stay unset through json",
           back == unset && !back.feedbackPortLossDb && !back.samplerCouplingDb
           && !back.feedbackAttenuationDb);
    c.samplerCouplingDb = 50.0;
    report("feedback: a changed figure is a changed config", c != PassiveAmpConfig::fromJson(
        [&] { PassiveAmpConfig d = c; d.samplerCouplingDb = 54.2; return d.toJson(); }()));
}

void feedbackRequest()
{
    PassiveAmpModel model;
    PassiveAmpConfig c = referenceConfig();
    model.setConfig(c);
    model.setPresent(true);
    model.setConnectedRadio({QStringLiteral("hl2"), QStringLiteral("R1"), QStringLiteral("HL2")});
    model.bindToConnectedRadio();
    QVariantMap r = model.feedbackMeasureRequest();
    report("request: off until the operator turns measuring on",
           !r.value(QStringLiteral("on")).toBool() && !r.contains(QStringLiteral("att"))
           && near(r.value(QStringLiteral("couplingDb")).toDouble(), 55.0)
           && near(r.value(QStringLiteral("portLossDb")).toDouble(), 0.0));
    c = model.config();
    c.measureFromFeedback = true;
    c.feedbackAttenuationDb = 12;
    c.feedbackPortLossDb = 20.7;
    c.samplerCouplingDb = 54.0;
    model.setConfig(c);
    r = model.feedbackMeasureRequest();
    report("request: on, with the entered figures",
           r.value(QStringLiteral("on")).toBool() && r.value(QStringLiteral("att")).toInt() == 12
           && near(r.value(QStringLiteral("portLossDb")).toDouble(), 20.7)
           && near(r.value(QStringLiteral("couplingDb")).toDouble(), 54.0));
    model.setInLine(false);
    report("request: off while bypassed", !model.feedbackMeasureRequest().value("on").toBool());
    model.setInLine(true);
    model.setConnectedRadio({QStringLiteral("hl2"), QStringLiteral("R2"), QStringLiteral("other")});
    report("request: off while another radio is connected",
           !model.feedbackMeasureRequest().value("on").toBool());
    model.setConnectedRadio({});
    report("request: off with no radio", !model.feedbackMeasureRequest().value("on").toBool());
}

// Calibrated windows at `gainDb`, `drive` watts in, as one over.
void feedOver(PassiveAmpModel& model, qint64& now, double drive, double gainDb, int windows)
{
    for (int i = 0; i < windows; ++i) {
        now += 100;
        model.setRadioForwardInstant(drive);
        model.setMeasuredOutput(drive * std::pow(10.0, gainDb / 10.0), true);
    }
}

// The feed stops: the measurement goes stale and the over's learning lands.
void endOver(PassiveAmpModel& model, qint64& now)
{
    now += PassiveAmpModel::kMeasuredFreshMs + 1;
    model.checkMeasurementFreshness();
}

// A session start: the config comes from the settings, as after a restart.
void bindModel(PassiveAmpModel& model, qint64& now, const PassiveAmpConfig& c)
{
    model.setClock([&now]() { return now; });
    PeripheralSettings::setDeviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup), c.toJson());
    model.loadFromSettings();
    model.setPresent(true);
    tieToHl2(model);
    model.setTxFrequencyMhz(7.1);
}

void measuredCalibration()
{
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    model.setPresent(true);
    tieToHl2(model);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    model.setRadioForwardInstant(6.0);
    const PassiveAmpEstimate est = model.estimate();
    model.setMeasuredOutput(1.0, false);
    PassiveAmpEstimate e = model.estimate();
    report("measured: an uncalibrated measurement leaves the estimate primary",
           !e.measured && near(e.watts, est.watts) && e.uncalibratedWatts
           && near(*e.uncalibratedWatts, 1.0)
           && passiveAmpTxPowerQualifier(e.measured) == TxPowerQualifier::Estimated,
           num(e.watts));
    report("measured: an uncalibrated measurement keeps the estimate's warnings",
           est.overNominal && est.saturated && est.inputAboveMaximum
           && e.overNominal == est.overNominal && e.saturated == est.saturated
           && e.inputAboveMaximum == est.inputAboveMaximum);
    model.setMeasuredOutput(71.0, true);
    e = model.estimate();
    report("measured: a calibrated one wins over the estimate",
           e.measured && near(e.watts, 71.0) && !e.uncalibratedWatts
           && passiveAmpTxPowerQualifier(e.measured) == TxPowerQualifier::Measured);
}

// The Measured qualifier must not outlive the feed: the freshness timer
// re-emits estimateChanged when the last sample goes stale.
void measuredLapses()
{
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    model.setPresent(true);
    tieToHl2(model);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    TxPowerQualifier qualifier = TxPowerQualifier::None;
    QObject::connect(&model, &PassiveAmpModel::estimateChanged, &model, [&]() {
        qualifier = passiveAmpTxPowerQualifier(model.estimate().measured);
    });
    model.setMeasuredOutput(90.0, true);
    report("lapse: a fresh calibrated measurement is Measured", qualifier == TxPowerQualifier::Measured);
    QSignalSpy spy(&model, &PassiveAmpModel::estimateChanged);
    const bool emitted = spy.wait(static_cast<int>(PassiveAmpModel::kMeasuredFreshMs) + 1000);
    report("lapse: the qualifier returns to Estimated once the feed stops",
           emitted && qualifier == TxPowerQualifier::Estimated && !model.estimate().measured);
}

void meterFeedsModel()
{
    MeterModel meters;
    MeterDef d;
    d.index = 16;
    d.source = QStringLiteral("TX");
    d.name = QStringLiteral("EXTFWD");
    d.unit = QStringLiteral("dBm");
    meters.defineMeter(d);
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    model.setPresent(true);
    tieToHl2(model);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    QObject::connect(&meters, &MeterModel::externalOutputMeasured, &model,
                     [&model](float w) { model.setMeasuredOutput(w, true); });
    const bool fed = meters.updateValueByName(QStringLiteral("TX"), QStringLiteral("EXTFWD"), 50.0f);
    const PassiveAmpEstimate e = model.estimate();
    report("meter: TX:EXTFWD 50 dBm reaches the model as 100 W and wins over the estimate",
           fed && e.measured && near(e.watts, 100.0, 1e-3), num(e.watts));
    meters.removeMeter(16);
    model.clearMeasuredOutput();
    meters.updateValueByName(QStringLiteral("TX"), QStringLiteral("EXTFWD"), 50.0f);
    report("meter: a withdrawn EXTFWD feeds nothing", !model.estimate().measured);
}

void gainLearner()
{
    PassiveAmpGainLearner l;
    const QString b = QStringLiteral("40m");
    for (int i = 0; i < PassiveAmpGainLearner::kMinSamples - 1; ++i) {
        report("learner: nothing before kMinSamples", !l.observe(b, 14.0, 13.0));
    }
    const std::optional<double> g = l.observe(b, 14.0, 13.0);
    report("learner: offers the band's gain after kMinSamples", g && near(*g, 13.0));
    report("learner: an implausible sample is dropped", !l.observe(b, 14.0, 25.0)
           && l.samples(b) == PassiveAmpGainLearner::kMinSamples);
    const std::optional<double> moved = l.observe(b, 14.0, 14.0);
    report("learner: moves by kAlpha per sample", moved && near(*moved, 13.2), num(moved.value_or(0)));
    report("learner: bands are separate", !l.observe(QStringLiteral("20m"), 14.0, 13.0));
}

void modelLearnsGain()
{
    qint64 now = 0;
    const auto setUp = [&now](PassiveAmpModel& model, PassiveAmpGainSource source) {
        model.setClock([&now]() { return now; });
        PassiveAmpConfig c = referenceConfig();
        c.defaultGain.source = source;
        model.setConfig(c);
        model.setPresent(true);
        tieToHl2(model);
        model.setTxFrequencyMhz(7.1);
    };
    // 4 W in, 13 dB: 79.6 W out.
    const double out = 4.0 * std::pow(10.0, 1.3);
    const auto feed = [&now, out](PassiveAmpModel& model, double drive, bool calibrated,
                                  double watts = -1.0) {
        for (int i = 0; i < PassiveAmpGainLearner::kMinSamples + 2; ++i) {
            now += 2000;
            model.setRadioForwardInstant(drive);
            model.setMeasuredOutput(watts < 0.0 ? out : watts, calibrated);
        }
    };
    {
        PassiveAmpModel model;
        setUp(model, PassiveAmpGainSource::Datasheet);
        feed(model, 4.0, true);
        endOver(model, now);
        const PassiveAmpGain g = model.config().gainForBand(QStringLiteral("40m"));
        const PassiveAmpGain stored = model.config().storedGainForBand(QStringLiteral("40m"));
        report("learn: a datasheet gain learns a measured 13.0 dB on 40m",
               model.config().learnedGain.contains(QStringLiteral("40m"))
               && g.source == PassiveAmpGainSource::Measured && near(g.db, 13.0)
               && g.date == QDate::currentDate(), num(g.db));
        report("learn: the stored datasheet figure is kept beside it",
               stored.source == PassiveAmpGainSource::Datasheet && near(stored.db, 14.0)
               && model.config().bandGain.isEmpty());
    }
    {
        PassiveAmpModel model;
        setUp(model, PassiveAmpGainSource::Datasheet);
        feed(model, 4.0, false);
        endOver(model, now);
        report("learn: nothing from an uncalibrated measurement",
               model.config().learnedGain.isEmpty());
    }
    {
        PassiveAmpModel model;
        setUp(model, PassiveAmpGainSource::Datasheet);
        model.setTxOutputMetering(false, QStringLiteral("RF1"));
        feed(model, 4.0, true);
        endOver(model, now);
        report("learn: nothing on an output the radio does not meter",
               model.config().learnedGain.isEmpty());
    }
    {
        PassiveAmpModel model;
        setUp(model, PassiveAmpGainSource::User);
        feed(model, 4.0, true);
        endOver(model, now);
        report("learn: a gain the user entered is never overwritten",
               model.config().learnedGain.isEmpty()
               && model.config().gainForBand(QStringLiteral("40m")).source
                   == PassiveAmpGainSource::User);
    }
    {
        PassiveAmpModel model;
        setUp(model, PassiveAmpGainSource::Datasheet);
        feed(model, 6.0, true, 6.0 * std::pow(10.0, 1.3));
        endOver(model, now);
        report("learn: nothing while the drive is above the maximum input",
               model.config().learnedGain.isEmpty());
    }
    {
        PassiveAmpModel model;
        setUp(model, PassiveAmpGainSource::Datasheet);
        feed(model, 4.0, true, 125.0);
        endOver(model, now);
        report("learn: nothing at the saturation ceiling",
               model.config().learnedGain.isEmpty());
    }
    {
        PassiveAmpModel model;
        setUp(model, PassiveAmpGainSource::Datasheet);
        for (int i = 0; i < PassiveAmpGainLearner::kMinSamples + 2; ++i) {
            now += 10;
            model.setRadioForwardInstant(4.0);  // the held peak
            model.setRadioForwardInstant(2.0);  // the drive now, decaying
            model.setMeasuredOutput(2.0 * std::pow(10.0, 1.3), true);
        }
        endOver(model, now);
        report("learn: nothing while the drive decays under its held peak",
               model.config().learnedGain.isEmpty());
    }
}

// One write per over, not one per window: 100 windows with 0.5 dB of spread
// change nothing until the feed stops, then the learned gain lands once.
void learnerWritesOncePerOver()
{
    qint64 now = 0;
    PassiveAmpModel model;
    bindModel(model, now, referenceConfig());
    QSignalSpy writes(&model, &PassiveAmpModel::configChanged);
    for (int i = 0; i < 100; ++i) {
        feedOver(model, now, 4.0, 13.0 + ((i % 2) ? 0.5 : -0.5), 1);
    }
    const int whileKeyed = static_cast<int>(writes.count());
    endOver(model, now);
    report("learn: no settings write while the measurement is fresh", whileKeyed == 0,
           num(whileKeyed));
    report("learn: one write when the feed stops",
           writes.count() == 1 && model.config().learnedGain.contains(QStringLiteral("40m")),
           num(static_cast<double>(writes.count())));
}

// The drive ceiling takes the larger of the stored figure and the learned
// gain, so a learned low gain cannot raise nominal / 10^(G/10).
void ceilingGain()
{
    const QString band = QStringLiteral("40m");
    PassiveAmpConfig c = referenceConfig();
    const double storedLimit = c.nominalForBand(band) / std::pow(10.0, 14.0 / 10.0);
    c.learnedGain.insert(band, {8.5, PassiveAmpGainSource::Measured, QDate()});
    report("ceiling: the estimate uses the learned gain", near(c.gainForBand(band).db, 8.5));
    report("ceiling: a learned low gain never lowers the ceiling gain below the stored figure",
           near(c.ceilingGainDb(band), 14.0)
           && c.nominalForBand(band) / std::pow(10.0, c.ceilingGainDb(band) / 10.0)
               <= storedLimit + 1e-12, num(c.ceilingGainDb(band)));
    // The premise: at the learned 8.5 dB the drive for nominal is above the stored limit.
    report("drive limit: a learned low gain does not raise it",
           c.nominalForBand(band) / std::pow(10.0, 8.5 / 10.0) > storedLimit
           && near(c.driveLimitWatts(band).value_or(-1), std::min(c.maxInputWatts, storedLimit), 1e-12),
           num(c.driveLimitWatts(band).value_or(-1)));
    c.learnedGain.insert(band, {15.0, PassiveAmpGainSource::Measured, QDate()});
    report("ceiling: a learned higher gain is the ceiling gain", near(c.ceilingGainDb(band), 15.0));
    report("drive limit: a learned higher gain lowers it",
           near(c.driveLimitWatts(band).value_or(-1),
                std::min(c.maxInputWatts, c.nominalForBand(band) / std::pow(10.0, 1.5)), 1e-12)
           && c.driveLimitWatts(band).value_or(-1) < storedLimit,
           num(c.driveLimitWatts(band).value_or(-1)));
    report("ceiling: learned gains survive json", PassiveAmpConfig::fromJson(c.toJson()) == c);
    c.bandGain.insert(band, {12.0, PassiveAmpGainSource::User, QDate()});
    report("ceiling: a user gain wins over a learned one",
           near(c.gainForBand(band).db, 12.0) && near(c.ceilingGainDb(band), 12.0));
    c.learnedGain.insert(band, {-1.0, PassiveAmpGainSource::Measured, QDate()});
    report("ceiling: a learned gain at or below 0 dB is invalid", !c.invalidReason().isEmpty());

    // A form edit carries the learned map along; a changed stored figure drops it.
    qint64 now = 0;
    PassiveAmpModel model;
    PassiveAmpConfig learned = referenceConfig();
    learned.learnedGain.insert(band, {13.0, PassiveAmpGainSource::Measured, QDate()});
    bindModel(model, now, learned);
    // setConfig directly, with the preset kept. Through the form a nominal or
    // maximum edit also leaves the preset, which drops every band's learned gain.
    PassiveAmpConfig edit = model.config();
    edit.nominalWatts = 90.0;
    model.setConfig(edit);
    report("reset: an unrelated edit keeps the learned gain",
           model.config().learnedGain.contains(band));
    edit = model.config();
    edit.defaultGain.db = 15.0;
    model.setConfig(edit);
    report("reset: a changed stored gain drops the learned one",
           model.config().learnedGain.isEmpty() && near(model.config().gainForBand(band).db, 15.0));
    edit = model.config();
    edit.learnedGain.insert(band, {14.5, PassiveAmpGainSource::Measured, QDate()});
    model.setConfig(edit);
    edit = model.config();
    edit.presetId = QStringLiteral("other-preset");
    model.setConfig(edit);
    report("reset: a changed preset drops the learned gains", model.config().learnedGain.isEmpty());
    // The path figures turn the feedback reading into watts: a corrected one
    // drops what the old one taught, on every band.
    for (const char* field : {"port loss", "sampler coupling"}) {
        edit = model.config();
        edit.learnedGain.insert(band, {13.5, PassiveAmpGainSource::Measured, QDate()});
        edit.learnedGain.insert(QStringLiteral("20m"), {13.0, PassiveAmpGainSource::Measured, QDate()});
        model.setConfig(edit);
        const bool premise = model.config().learnedGain.size() == 2;
        edit = model.config();
        if (QLatin1String(field) == QLatin1String("port loss")) {
            edit.feedbackPortLossDb = edit.feedbackPortLossDb.value_or(0.0) + 1.0;
        } else {
            edit.samplerCouplingDb = edit.samplerCouplingDb.value_or(55.0) + 1.0;
        }
        model.setConfig(edit);
        report((std::string("reset: a changed ") + field + " drops every learned gain").c_str(),
               premise && model.config().learnedGain.isEmpty(),
               num(static_cast<double>(model.config().learnedGain.size())));
    }
}

// The reviewer's case: a 4 dB stored gain (10 W nominal, 12.5 W maximum) and
// ten calibrated windows at -1 dB, inside the 6 dB window. A gain at or below
// 0 dB is invalid, so nothing is learned or written.
void learnerNeverWritesInvalidGain()
{
    const QString band = QStringLiteral("40m");
    qint64 now = 0;
    PassiveAmpConfig c = referenceConfig();
    c.defaultGain.db = 4.0;
    c.nominalWatts = 10.0;
    c.maxOutputWatts = 12.5;
    PassiveAmpModel model;
    bindModel(model, now, c);
    report("guard: premise, the 4 dB configuration is valid",
           model.config().invalidReason().isEmpty() && near(model.config().gainForBand(band).db, 4.0),
           model.config().invalidReason().toStdString());
    QSignalSpy writes(&model, &PassiveAmpModel::configChanged);
    feedOver(model, now, 4.0, -1.0, 10);
    endOver(model, now);
    report("guard: a learned gain at or below 0 dB is never written",
           writes.isEmpty() && model.config().learnedGain.isEmpty()
           && model.config().invalidReason().isEmpty(),
           num(model.config().gainForBand(band).db));
}

// The reviewer's drift: each session learns 5.5 dB under where it started, and
// the next starts from that. The window is the stored 14 dB's, so it stops.
void learnerSessionDrift()
{
    const QString band = QStringLiteral("40m");
    qint64 now = 0;
    PassiveAmpConfig carried = referenceConfig();
    bool valid = true;
    bool inWindow = true;
    std::string trail;
    for (int session = 0; session < 3; ++session) {
        PassiveAmpModel model;
        bindModel(model, now, carried);
        const double start = model.config().gainForBand(band).db;
        feedOver(model, now, 1.0, start - 5.5, PassiveAmpGainLearner::kMinSamples + 5);
        endOver(model, now);
        carried = model.config();
        const double g = carried.gainForBand(band).db;
        trail += num(g) + " ";
        valid = valid && carried.invalidReason().isEmpty();
        inWindow = inWindow && g >= 14.0 - PassiveAmpGainLearner::kPlausibleDb;
    }
    report("learn: three sessions never drift outside the stored figure's window",
           inWindow, trail);
    report("learn: three sessions never write an invalid gain", valid,
           carried.invalidReason().toStdString());
}

// The reviewer's switch: a learned 13 dB, then a 17 dB and a 21 dB amplifier
// with the radio binding kept. Neither inherits the old band's learning.
void learnerConfigSwitch()
{
    const QString band = QStringLiteral("40m");
    qint64 now = 0;
    PassiveAmpModel model;
    bindModel(model, now, referenceConfig());
    feedOver(model, now, 4.0, 13.0, 10);
    endOver(model, now);
    report("switch: premise, 13 dB learned on the 14 dB amplifier",
           near(model.config().gainForBand(band).db, 13.0), num(model.config().gainForBand(band).db));
    PassiveAmpConfig amp17 = referenceConfig();
    amp17.name = QStringLiteral("Other PA");
    amp17.defaultGain.db = 17.0;
    amp17.radio = model.config().radio;
    model.setConfig(amp17);
    feedOver(model, now, 1.0, 17.0, 1);
    endOver(model, now);
    const PassiveAmpGain g17 = model.config().gainForBand(band);
    report("switch: one 17 dB sample on a 17 dB amplifier leaves 17 dB",
           near(g17.db, 17.0) && g17.source == PassiveAmpGainSource::Datasheet, num(g17.db));
    PassiveAmpConfig amp21 = amp17;
    amp21.defaultGain.db = 21.0;
    model.setConfig(amp21);
    feedOver(model, now, 0.5, 21.0, PassiveAmpGainLearner::kMinSamples + 2);
    endOver(model, now);
    const PassiveAmpGain g21 = model.config().gainForBand(band);
    report("switch: a 21 dB amplifier is learned at 21 dB",
           near(g21.db, 21.0) && g21.source == PassiveAmpGainSource::Measured, num(g21.db));
}

void validity()
{
    PassiveAmpConfig c = referenceConfig();
    c.maxOutputWatts = 80.0;
    report("invalid: maximum below nominal gives no estimate",
           !c.invalidReason().isEmpty() && !estimatePassiveAmpOutput(c, QStringLiteral("40m"), 4.0).available);
    c = referenceConfig();
    c.defaultGain.db = 0.0;
    report("invalid: zero gain gives no estimate", !c.invalidReason().isEmpty());
}

void noGainEntered()
{
    PassiveAmpConfig c = referenceConfig();
    c.defaultGain = PassiveAmpGain{};
    report("no gain: a new configuration has no gain entered",
           !PassiveAmpConfig{}.defaultGain.entered() && !PassiveAmpConfig{}.anyGainEntered());
    report("no gain: it is not an invalid configuration", c.invalidReason().isEmpty(),
           c.invalidReason().toStdString());
    const PassiveAmpEstimate none = estimatePassiveAmpOutput(c, QStringLiteral("40m"), 4.0);
    report("no gain: no estimate, and the reason says to choose a preset or enter it",
           !none.available && none.watts == 0.0
           && none.unavailableReason == passiveAmpNoGainReason()
           && none.unavailableReason.contains(QStringLiteral("choose a preset or enter the gain")),
           none.unavailableReason.toStdString());
    report("no gain: drive above the maximum input is still flagged",
           estimatePassiveAmpOutput(c, QStringLiteral("40m"), 7.0).inputAboveMaximum);

    PassiveAmpModel model;
    model.setConfig(c);
    model.setPresent(true);
    tieToHl2(model);
    c = model.config();
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    report("no gain: the model is not estimating and gives the reason",
           !model.estimating() && model.estimate().unavailableReason == passiveAmpNoGainReason()
           && model.outputWattsForDrive(4.0) == 0.0);
    report("no gain: the shared meters keep the radio",
           selectSharedTxMeters(5, false, false, false, false, model.estimating(), 125).source
               == SharedTxMeterSource::Radio);

    PassiveAmpConfig entered = c;
    entered.defaultGain = {14.0, PassiveAmpGainSource::User, QDate(2026, 12, 27)};
    model.setConfig(entered);
    report("no gain: an entered gain estimates as before",
           model.estimating() && near(model.estimate().watts, 4.0 * std::pow(10.0, 1.4), 1e-9)
           && model.estimate().gain.source == PassiveAmpGainSource::User,
           num(model.estimate().watts));

    PassiveAmpPreset preset;
    preset.id = QStringLiteral("p");
    preset.displayName = QStringLiteral("P");
    preset.config = referenceConfig();
    model.setConfig(c);
    model.setConfig(applyPassiveAmpPreset(model.config(), preset));
    report("no gain: a chosen preset estimates as before",
           model.estimating() && model.estimate().gain.source == PassiveAmpGainSource::Datasheet
           && near(model.estimate().watts, 4.0 * std::pow(10.0, 1.4), 1e-9));

    PassiveAmpConfig bandOnly = c;
    bandOnly.bandGain.insert(QStringLiteral("20m"), {16.0, PassiveAmpGainSource::User, QDate()});
    report("no gain: a band with its own gain estimates",
           estimatePassiveAmpOutput(bandOnly, QStringLiteral("20m"), 1.0).available);
    const PassiveAmpEstimate otherBand = estimatePassiveAmpOutput(bandOnly, QStringLiteral("40m"), 1.0);
    report("no gain: a band without one does not, and says so",
           !otherBand.available && otherBand.unavailableReason.contains(QStringLiteral("40m")),
           otherBand.unavailableReason.toStdString());

    const QJsonObject stored = c.toJson();
    report("no gain: nothing is stored as a gain",
           !stored.contains(QStringLiteral("DefaultGain")));
    report("no gain: it stays not entered across the store",
           !PassiveAmpConfig::fromJson(stored).defaultGain.entered()
           && PassiveAmpConfig::fromJson(stored) == c);
    QJsonObject explicitNotEntered = stored;
    explicitNotEntered[QStringLiteral("DefaultGain")] = QJsonObject{
        {QStringLiteral("Db"), 14.0}, {QStringLiteral("Source"), QStringLiteral("notEntered")}};
    report("no gain: a stored notEntered gain is not a figure",
           !PassiveAmpConfig::fromJson(explicitNotEntered).defaultGain.entered());
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
}

void unmeteredOutput()
{
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    model.setConnectedRadio(hl2Radio());
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    report("unmetered: a metered output estimates", model.txOutputMetered() && model.estimating()
           && near(model.estimate().watts, 4.0 * std::pow(10.0, 1.4), 1e-9));
    QSignalSpy state(&model, &PassiveAmpModel::stateChanged);
    const TransmitDriveCeiling meteredCeiling = model.driveCeiling();
    QSignalSpy ceilingSpy(&model, &PassiveAmpModel::driveCeilingChanged);
    model.setTxOutputMetering(false, QStringLiteral("RF1"));
    const PassiveAmpEstimate e = model.estimate();
    // The estimate is refused on RF1 (it would read a forward power that is
    // not measured), but the drive limit comes from the configured figures and
    // only lowers drive, so it keeps holding there.
    report("unmetered: the drive limit still holds on RF1, unchanged",
           !meteredCeiling.isEmpty() && model.driveCeiling() == meteredCeiling
           && ceilingSpy.count() == 0
           && near(model.driveLimitWattsNow().value_or(-1), 100.0 / std::pow(10.0, 1.4), 1e-9));
    report("unmetered: RF1 gives no estimate, and the reason names it",
           !model.estimating() && !e.available && e.watts == 0.0
           && e.unavailableReason == passiveAmpUnmeteredReason(QStringLiteral("RF1"))
           && e.unavailableReason.contains(QStringLiteral("Not measured on RF1")),
           e.unavailableReason.toStdString());
    report("unmetered: estimating() change is signalled", state.count() >= 1);
    model.setRadioForwardInstant(9.0);
    report("unmetered: no drive flags from a forward power that is not measured",
           !model.estimate().inputAboveMaximum && !model.estimate().saturated);
    report("unmetered: no output for a raw sample", model.outputWattsForDrive(4.0) == 0.0);
    report("unmetered: the shared meters keep the radio",
           selectSharedTxMeters(5, false, false, false, false, model.estimating(), 125).source
               == SharedTxMeterSource::Radio);
    model.setTxOutputMetering(true, QString());
    report("unmetered: back on a metered output it estimates again", model.estimating()
           && model.estimate().available);
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
}

// A feedback measurement comes from the sampler, not from the radio's forward
// power, so it stands on an output the radio does not meter; the estimate and
// the drive flags, which come from that power, do not.
void unmeteredOutputKeepsMeasurement()
{
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    model.setConnectedRadio(hl2Radio());
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    model.setTxOutputMetering(false, QStringLiteral("RF1"));
    model.setRadioForwardInstant(9.0);
    model.setMeasuredOutput(83.0, true);
    const PassiveAmpEstimate e = model.estimate();
    report("unmetered + measurement: the measured watts stand",
           e.available && e.measured && near(e.watts, 83.0) && model.estimating(),
           e.unavailableReason.toStdString());
    report("unmetered + measurement: no drive flag from the unmeasured forward power",
           !e.inputAboveMaximum && !e.saturated);
    model.clearMeasuredOutput();
    const PassiveAmpEstimate none = model.estimate();
    report("unmetered, no measurement: the unmetered reason",
           !none.available && !none.measured
           && none.unavailableReason == passiveAmpUnmeteredReason(QStringLiteral("RF1")),
           none.unavailableReason.toStdString());
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
}

void bandWindows()
{
    report("band: 7.1 MHz is 40m", passiveAmpBandForMhz(7.1) == QStringLiteral("40m"));
    report("band: 5.36 MHz is 60m", passiveAmpBandForMhz(5.3585) == QStringLiteral("60m"));
    report("band: 1.85 MHz is 160m", passiveAmpBandForMhz(1.85) == QStringLiteral("160m"));
    report("band: 50.3 MHz is 6m", passiveAmpBandForMhz(50.3) == QStringLiteral("6m"));
    report("band: 9.0 MHz is none", passiveAmpBandForMhz(9.0).isEmpty());
    report("band: 144 MHz is none", passiveAmpBandForMhz(144.2).isEmpty());
    report("band: 0 (not connected) is none", passiveAmpBandForMhz(0.0).isEmpty());
}

void settingsRoundTrip()
{
    PassiveAmpConfig c = referenceConfig();
    c.presetId = QStringLiteral("x");
    c.bandGain.insert(QStringLiteral("10m"), {12.5, PassiveAmpGainSource::User, QDate(2026, 1, 2)});
    c.bandNominalWatts.insert(QStringLiteral("10m"), 90.0);
    c.uncoveredBands = {QStringLiteral("60m"), QStringLiteral("6m")};
    c.inLine = false;
    c.radio = {QStringLiteral("hl2"), QStringLiteral("00:1C:C0:A2:13:DD"), QStringLiteral("HL2")};
    report("json: config round trip", PassiveAmpConfig::fromJson(c.toJson()) == c);

    {
        PassiveAmpModel writer;
        writer.setConfig(c);
    }
    PeripheralSettings::setVisibleDeviceIds({QLatin1String(PassiveAmpModel::kPeripheralId)});
    PassiveAmpModel reader;
    reader.loadFromSettings();
    report("settings: config survives the store", reader.config() == c);
    report("settings: present follows the Peripherals list", reader.present());

    const QJsonObject stored = PeripheralSettings::deviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup));
    report("settings: nested under Peripherals.PassiveAmp", stored.value(QStringLiteral("InLine")).isBool());

    reader.clearSettings();
    report("settings: Remove clears the stored entry",
           PeripheralSettings::deviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup)).isEmpty()
           && reader.config() == PassiveAmpConfig{});
    PeripheralSettings::setVisibleDeviceIds({});
}

void modelSignals()
{
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    tieToHl2(model);
    QSignalSpy state(&model, &PassiveAmpModel::stateChanged);
    model.setPresent(true);
    model.setTxFrequencyMhz(14.2);
    report("model: estimating when present, in line and on a covered band", model.estimating());
    model.setInLine(false);
    report("model: bypass stops estimating", !model.estimating() && state.count() >= 3);
    model.setInLine(true);
    model.setTxFrequencyMhz(9.0);
    report("model: no band stops estimating", !model.estimating());
}

void presets()
{
    QFile file(QStringLiteral(":/passiveamp/presets.json"));
    report("presets: resource is bundled", file.open(QIODevice::ReadOnly));
    QString error;
    const QVector<PassiveAmpPreset> presets = parsePassiveAmpPresets(file.readAll(), &error);
    report("presets: file parses", !presets.isEmpty() && error.isEmpty(), error.toStdString());
    report("presets: ten presets ship", presets.size() == 10, std::to_string(presets.size()));
    for (const PassiveAmpPreset& p : presets) {
        const PassiveAmpConfig& c = p.config;
        bool bandsValid = true;
        for (const QString& band : c.uncoveredBands) {
            bandsValid &= passiveAmpBandKeys().contains(band);
        }
        for (auto it = c.bandGain.cbegin(); it != c.bandGain.cend(); ++it) {
            bandsValid &= c.coversBand(it.key());
        }
        const bool gainKindOk = p.gainKind == QStringLiteral("stated")
            || (p.gainKind == QStringLiteral("derived")
                && std::fabs(std::round(100.0 * std::log10(p.derivedOutputWatts / p.derivedDriveWatts)) / 10.0
                             - c.defaultGain.db) < 1e-9);
        const std::string label = "presets: consistent: " + p.id.toStdString();
        report(label.c_str(), p.consistencyError().isEmpty() && c.maxOutputWatts >= c.nominalWatts
               && c.defaultGain.db > 0.0 && c.maxInputWatts > 0.0 && bandsValid
               && c.uncoveredBands.size() < passiveAmpBandKeys().size()
               && p.sourceUrl.startsWith(QStringLiteral("https://")) && gainKindOk
               && p.provenanceKind == QStringLiteral("datasheet")
               && c.defaultGain.source == PassiveAmpGainSource::Datasheet,
               p.consistencyError().toStdString());
    }

    const PassiveAmpPreset* ref = nullptr;
    for (const PassiveAmpPreset& p : presets) {
        if (p.id == QStringLiteral("60dbm-100w-hf6m")) {
            ref = &p;
        }
    }
    report("presets: the 100 W HF/6m preset is shipped", ref != nullptr);
    if (ref) {
        const PassiveAmpConfig& c = ref->config;
        report("presets: 100 W nominal, 125 W maximum, 5 W input, 14 dB",
               near(c.nominalWatts, 100) && near(c.maxOutputWatts, 125)
               && near(c.maxInputWatts, 5) && near(c.defaultGain.db, 14));
        report("presets: covers 160 m to 6 m, no per-band gain",
               c.uncoveredBands.isEmpty() && c.bandGain.isEmpty());
        report("presets: gain is derived from the datasheet, not measured",
               ref->provenanceKind == QStringLiteral("datasheet") && ref->gainKind == QStringLiteral("derived")
               && c.defaultGain.source == PassiveAmpGainSource::Datasheet
               && ref->provenanceSource.contains(QStringLiteral("Not measured")));
        PassiveAmpConfig base;
        base.name = QStringLiteral("Mine");
        base.inLine = false;
        const PassiveAmpConfig applied = applyPassiveAmpPreset(base, *ref);
        for (const PassiveAmpPreset& x : presets) {
            if (x.id == QStringLiteral("xiegu-xpa125b")) {
                report("presets: XPA125B is 80 W nominal on 6 m, 100 W elsewhere",
                       near(x.config.nominalForBand(QStringLiteral("6m")), 80.0)
                       && near(x.config.nominalForBand(QStringLiteral("20m")), 100.0));
            }
        }
        report("presets: applying keeps name and in-line state",
               applied.name == QStringLiteral("Mine") && !applied.inLine
               && applied.presetId == ref->id);
    }

    const QByteArray good = R"({"schema":1,"presets":[{"id":"x","displayName":"X",
        "nominalWatts":100,"maxOutputWatts":125,"maxInputWatts":5,"defaultGainDb":14,
        "gainKind":"derived","derivedFrom":{"driveWatts":4,"outputWatts":100},
        "coveredBands":["40m"],"provenance":{"kind":"datasheet","source":"s"},
        "sourceUrl":"https://example.org/x.pdf"}]})";
    report("presets: a complete entry parses", parsePassiveAmpPresets(good, &error).size() == 1,
           error.toStdString());
    QByteArray noUrl = good;
    noUrl.replace("\"sourceUrl\":\"https://example.org/x.pdf\"", "\"sourceUrl\":\"\"");
    report("presets: missing sourceUrl is rejected", parsePassiveAmpPresets(noUrl, &error).isEmpty());
    QByteArray wrongDerived = good;
    wrongDerived.replace("\"defaultGainDb\":14", "\"defaultGainDb\":15");
    report("presets: a derived gain that does not follow from its figures is rejected",
           parsePassiveAmpPresets(wrongDerived, &error).isEmpty());
    QByteArray noKind = good;
    noKind.replace("\"gainKind\":\"derived\"", "\"gainKind\":\"guessed\"");
    report("presets: unknown gainKind is rejected", parsePassiveAmpPresets(noKind, &error).isEmpty());

    const QByteArray bad = R"({"schema":1,"presets":[{"id":"x","displayName":"X",
        "nominalWatts":100,"maxOutputWatts":90,"maxInputWatts":5,"defaultGainDb":14,
        "coveredBands":["40m"],"provenance":{"kind":"datasheet","source":"s"}}]})";
    report("presets: maximum below nominal is rejected", parsePassiveAmpPresets(bad, &error).isEmpty()
           && !error.isEmpty());
    const QByteArray noProvenance = R"({"schema":1,"presets":[{"id":"x","displayName":"X",
        "nominalWatts":100,"maxOutputWatts":125,"maxInputWatts":5,"defaultGainDb":14,
        "coveredBands":["40m"]}]})";
    report("presets: missing provenance is rejected",
           parsePassiveAmpPresets(noProvenance, &error).isEmpty());
    const QByteArray badBand = R"({"schema":1,"presets":[{"id":"x","displayName":"X",
        "nominalWatts":100,"maxOutputWatts":125,"maxInputWatts":5,"defaultGainDb":14,
        "coveredBands":["2m"],"provenance":{"kind":"datasheet","source":"s"}}]})";
    report("presets: unknown band is rejected", parsePassiveAmpPresets(badBand, &error).isEmpty());
}

PassiveAmpRadio hl2Radio()
{
    return {QStringLiteral("hl2"), QStringLiteral("00:1C:C0:A2:13:DD"), QStringLiteral("HL2 bench")};
}

PassiveAmpRadio flexRadio()
{
    return {QStringLiteral("flex"), QStringLiteral("1234-5678-9012-3456"), QStringLiteral("FLEX-6600")};
}

void drivePeakHold()
{
    qint64 now = 0;
    PassiveAmpModel model;
    model.setClock([&now]() { return now; });
    model.setConfig(referenceConfig());
    tieToHl2(model);
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(3.0, 1.2, true);
    report("peak: averaged drive alone raises no flag",
           !model.estimate().inputAboveMaximum && !model.estimate().saturated);
    QSignalSpy changed(&model, &PassiveAmpModel::estimateChanged);
    model.setRadioForwardInstant(6.0);
    const PassiveAmpEstimate peak = model.estimate();
    report("peak: a raw sample above the maximum input is flagged", peak.inputAboveMaximum,
           num(model.heldDrivePeakWatts()));
    report("peak: the same sample flags saturation", peak.saturated);
    report("peak: the output figure stays on the averaged drive",
           near(peak.watts, 3.0 * std::pow(10.0, 1.4), 1e-6), num(peak.watts));
    report("peak: a flag change is signalled", changed.count() >= 1);
    now = 900;
    model.setRadioForwardInstant(2.0);
    report("peak: held within the hold time", model.estimate().inputAboveMaximum
           && near(model.heldDrivePeakWatts(), 6.0));
    now = 900 + PassiveAmpModel::kDrivePeakHoldMs;
    report("peak: released after the hold time", !model.estimate().inputAboveMaximum
           && !model.estimate().saturated, num(model.heldDrivePeakWatts()));
    model.setRadioForwardInstant(2.0);
    report("peak: a later low sample is the new hold", near(model.heldDrivePeakWatts(), 2.0)
           && !model.estimate().inputAboveMaximum);
}

void rawDriveOutput()
{
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    tieToHl2(model);
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(1.0, 1.2, true);
    report("raw: output for a raw sample, not the averaged drive",
           near(model.outputWattsForDrive(4.0), 4.0 * std::pow(10.0, 1.4), 1e-6)
           && near(model.estimate().watts, std::pow(10.0, 1.4), 1e-6),
           num(model.outputWattsForDrive(4.0)));
    report("raw: capped at the maximum output", near(model.outputWattsForDrive(10.0), 125.0));
    model.setMeasuredOutput(88.0, true);
    report("raw: a fresh measurement still wins", near(model.outputWattsForDrive(4.0), 88.0));
    model.clearMeasuredOutput();
    model.setInLine(false);
    report("raw: bypassed gives 0", model.outputWattsForDrive(4.0) == 0.0);
}

void radioBinding()
{
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    model.setConnectedRadio(hl2Radio());
    report("bind: not bound while not present", model.config().radio.isEmpty());
    model.setPresent(true);
    report("bind: adding it binds to the connected radio", model.config().radio == hl2Radio());
    const QJsonObject stored = PeripheralSettings::deviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup));
    report("bind: the radio is persisted",
           stored.value(QStringLiteral("Radio")).toObject().value(QStringLiteral("RadioId")).toString()
               == hl2Radio().radioId);
    report("bind: same radio estimates", model.estimating() && model.estimate().available);

    model.setConnectedRadio(flexRadio());
    report("bind: another radio gives no passive source",
           !model.estimating() && model.otherRadioConnected()
           && selectSharedTxMeters(100, false, false, false, false, model.estimating(), 100).source
                  == SharedTxMeterSource::Radio);
    report("bind: the reason names the radio it is set up for",
           model.estimate().unavailableReason.contains(QStringLiteral("HL2 bench")),
           model.estimate().unavailableReason.toStdString());
    model.setRadioForward(9.0, 1.2, true);
    report("bind: another radio raises no flag", !model.estimate().inputAboveMaximum);
    model.setRadioForward(4.0, 1.2, true);
    report("bind: no estimate for a raw sample on another radio", model.outputWattsForDrive(4.0) == 0.0);
    report("bind: still set up for the first radio", model.config().radio == hl2Radio());

    model.setConnectedRadio({});
    report("bind: no radio connected is not another radio", !model.otherRadioConnected());
    report("bind: bound, with no radio connected there is no estimate",
           !model.estimating() && model.outputWattsForDrive(4.0) == 0.0
           && model.estimate().unavailableReason.contains(QStringLiteral("not connected")),
           model.estimate().unavailableReason.toStdString());
    model.setConnectedRadio(hl2Radio());
    report("bind: the same radio again estimates", model.estimating());

    model.setConnectedRadio(flexRadio());
    report("bind: Use with the connected radio moves it",
           model.bindToConnectedRadio() && model.config().radio == flexRadio() && model.estimating());

    PassiveAmpPreset preset;
    preset.id = QStringLiteral("p");
    preset.displayName = QStringLiteral("P");
    preset.config = referenceConfig();
    report("bind: a preset keeps the radio",
           applyPassiveAmpPreset(model.config(), preset).radio == flexRadio());
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
}

void radioBindingMigration()
{
    PassiveAmpConfig old = referenceConfig();
    QJsonObject legacy = old.toJson();
    legacy.remove(QStringLiteral("Radio"));
    PeripheralSettings::setDeviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup), legacy);
    PeripheralSettings::setVisibleDeviceIds({QLatin1String(PassiveAmpModel::kPeripheralId)});
    PassiveAmpModel model;
    model.loadFromSettings();
    report("migrate: settings without a radio load unbound",
           model.present() && model.config().radio.isEmpty());
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.2, true);
    QSignalSpy configChanged(&model, &PassiveAmpModel::configChanged);
    model.setConnectedRadio(flexRadio());
    report("migrate: connecting a radio does not tie them to it",
           model.config().radio.isEmpty() && configChanged.count() == 0
           && PeripheralSettings::deviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup))
                  .value(QStringLiteral("Radio")).toObject().isEmpty());
    report("migrate: unbound and in line, there is no estimate and the reason says so",
           model.config().inLine && !model.estimating()
           && model.estimate().unavailableReason == passiveAmpNotTiedReason()
           && model.outputWattsForDrive(4.0) == 0.0,
           model.estimate().unavailableReason.toStdString());
    report("migrate: the shared meters keep the connected radio's power",
           selectSharedTxMeters(100, false, false, false, false, model.estimating(), 125).source
               == SharedTxMeterSource::Radio);
    report("migrate: Use with the connected radio ties them",
           model.bindToConnectedRadio() && model.config().radio == flexRadio() && model.estimating());
    PassiveAmpModel reader;
    reader.loadFromSettings();
    report("migrate: the binding is persisted", reader.config().radio == flexRadio());
    reader.setConnectedRadio(hl2Radio());
    report("migrate: a later radio is another radio",
           reader.config().radio == flexRadio() && reader.otherRadioConnected());
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
    PeripheralSettings::setVisibleDeviceIds({});
}

void meterSource()
{
    using S = SharedTxMeterSource;
    const auto passive = selectSharedTxMeters(5, false, false, false, false, true, 100, 100);
    report("meters: passive amplifier source, the 120 W arc holds 100 W, red at nominal",
           passive.source == S::PassiveAmplifier && passive.maxWatts == 120
           && !passive.highPowerAmplifier && passive.fittedRedStartWatts == 100);
    const auto hundredTwentyFive = selectSharedTxMeters(5, false, false, false, false, true, 125, 100);
    report("meters: 100 W nominal, 125 W maximum lands on the 150 W arc, not 600 W",
           hundredTwentyFive.maxWatts == 150 && hundredTwentyFive.fittedRedStartWatts == 100,
           std::to_string(hundredTwentyFive.maxWatts));
    const auto big = selectSharedTxMeters(100, false, false, false, false, true, 1000, 1000);
    report("meters: 1000 W uses the 2000 W arc", big.maxWatts == 2000 && big.fittedRedStartWatts == 1000);
    report("meters: radio sources keep the radio's own arcs (no fitted red)",
           selectSharedTxMeters(100, false, false, false, false, false, 125, 100).fittedRedStartWatts == 0);
    // Every preset's maximum against the smallest arc that holds it.
    const std::pair<int, int> arcs[] = {{65, 120}, {100, 120}, {120, 120}, {121, 150}, {125, 150},
                                        {200, 200}, {250, 600}, {300, 600}, {600, 600},
                                        {800, 2000}, {1000, 2000}, {1200, 2000}, {2000, 2000},
                                        {2001, 2500}};
    for (const auto& [maxWatts, arc] : arcs) {
        const std::string label = "meters: " + std::to_string(maxWatts) + " W maximum on the "
            + std::to_string(arc) + " W arc";
        report(label.c_str(), passiveAmpArcWatts(maxWatts) == arc,
               std::to_string(passiveAmpArcWatts(maxWatts)));
    }
    report("meters: radio-integrated amplifier wins",
           selectSharedTxMeters(100, true, false, false, false, true, 100).source == S::Amplifier);
    report("meters: KPA500 wins",
           selectSharedTxMeters(100, false, true, false, false, true, 100).source == S::Amplifier);
    report("meters: KPA500 key block wins",
           selectSharedTxMeters(100, false, true, true, false, true, 100).source == S::RadioKeyBlocked);
    report("meters: KXPA100 wins",
           selectSharedTxMeters(5, false, false, false, true, true, 100).source == S::Kxpa100);
    report("meters: not estimating keeps the radio",
           selectSharedTxMeters(5, false, false, false, false, false, 100).source == S::Radio);
    report("meters: zero nominal keeps the radio",
           selectSharedTxMeters(5, false, false, false, false, true, 0).source == S::Radio);

    // 100 W nominal, 125 W maximum: a saturated estimate must stay on the arc.
    PassiveAmpModel model;
    PassiveAmpConfig c = referenceConfig();
    c.nominalWatts = 100.0;
    c.maxOutputWatts = 125.0;
    model.setConfig(c);
    model.setTxFrequencyMhz(7.1);
    report("meters: scale is the maximum output when it is above the nominal",
           model.meterScaleOnBand() == 125.0, std::to_string(model.meterScaleOnBand()));
    c.bandNominalWatts.insert(QStringLiteral("40m"), 150.0);
    model.setConfig(c);
    report("meters: scale is a band's nominal when that is above the maximum",
           model.meterScaleOnBand() == 150.0, std::to_string(model.meterScaleOnBand()));
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
}

QStringList g_warnings;

void recordWarning(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (type == QtWarningMsg && QLatin1String(context.category) == QLatin1String("aether.passiveamp")) {
        g_warnings << message;
    }
}

// A write the store refuses is reported, and the stored settings are unchanged.
void refusedWrite()
{
    const QString group = QLatin1String(PassiveAmpModel::kSettingsGroup);
    PeripheralSettings::removeDevice(group);
    PassiveAmpModel model;
    model.setConfig(referenceConfig());
    const QJsonObject before = PeripheralSettings::deviceObject(group);
    report("refused write: the store takes a normal write (control)",
           PeripheralSettings::setDeviceObject(group, before) && !before.isEmpty());

    g_warnings.clear();
    const QtMessageHandler previous = qInstallMessageHandler(recordWarning);
    qApp->setProperty("AetherSettingsResetInProgress", true);
    PassiveAmpConfig changed = referenceConfig();
    changed.name = QStringLiteral("Refused");
    const bool took = PeripheralSettings::setDeviceObject(group, changed.toJson());
    model.setConfig(changed);
    qApp->setProperty("AetherSettingsResetInProgress", false);
    qInstallMessageHandler(previous);

    report("refused write: setDeviceObject says the store refused it", !took);
    report("refused write: the model logs a warning under its category", g_warnings.size() == 1,
           std::to_string(g_warnings.size()));
    report("refused write: the stored settings are unchanged",
           PeripheralSettings::deviceObject(group) == before);
    report("refused write: the model keeps the change for this session",
           model.config().name == QStringLiteral("Refused"));
    PeripheralSettings::removeDevice(group);
}

// A Peripherals change still held in memory (as after a failed save) survives
// the passive amplifier's write, in the cache and in the file.
void pendingPeripheralsChange()
{
    const QString group = QLatin1String(PassiveAmpModel::kSettingsGroup);
    PeripheralSettings::removeDevice(group);
    QJsonObject root = QJsonDocument::fromJson(
        AppSettings::instance().value(QStringLiteral("Peripherals")).toString().toUtf8()).object();
    root[QStringLiteral("PendingDevice")] = QJsonObject{{QStringLiteral("Field"), 7}};
    AppSettings::instance().setValue(QStringLiteral("Peripherals"),
                                     QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
    const bool took = PeripheralSettings::setDeviceObject(group, referenceConfig().toJson());
    QString onDisk;
    AppSettings::instance().readAppRowFromDisk(QStringLiteral("Peripherals"), onDisk);
    const QJsonObject disk = QJsonDocument::fromJson(onDisk.toUtf8()).object();
    report("pending change: the passive amplifier write goes through", took);
    report("pending change: the held Peripherals change survives in the cache",
           PeripheralSettings::deviceInt(QStringLiteral("PendingDevice"), QStringLiteral("Field")) == 7);
    report("pending change: and in the file",
           disk.value(QStringLiteral("PendingDevice")).toObject().value(QStringLiteral("Field")).toInt() == 7
           && disk.contains(group), onDisk.toStdString());
    PeripheralSettings::removeDevice(QStringLiteral("PendingDevice"));
    PeripheralSettings::removeDevice(group);
}

}  // namespace

// P_drive,max(band) = min(P_in,max, P_nom(band) / 10^(G(band)/10)), per band.
void driveLimitFormula()
{
    PassiveAmpConfig c = referenceConfig();
    c.maxInputWatts = 50.0;  // high enough that the nominal branch decides every band
    int index = 0;
    bool allMatch = true;
    std::string detail;
    for (const QString& band : passiveAmpBandKeys()) {
        const double gain = 8.0 + index;           // 8..18 dB
        const double nominal = 60.0 + 10.0 * index;  // 60..160 W
        c.bandGain.insert(band, {gain, PassiveAmpGainSource::User, QDate()});
        c.bandNominalWatts.insert(band, nominal);
        ++index;
    }
    c.maxOutputWatts = 200.0;
    index = 0;
    for (const QString& band : passiveAmpBandKeys()) {
        const double expected = (60.0 + 10.0 * index) / std::pow(10.0, (8.0 + index) / 10.0);
        const std::optional<double> got = c.driveLimitWatts(band);
        if (!got || !near(*got, expected, 1e-9)) {
            allMatch = false;
            detail += band.toStdString() + " ";
        }
        ++index;
    }
    report("limit: every band uses its own nominal and gain", allMatch, detail);

    PassiveAmpConfig d = referenceConfig();  // 100 W, 14 dB -> 3.98 W; 5 W input
    report("limit: nominal branch when it is below the maximum input",
           near(*d.driveLimitWatts(QStringLiteral("40m")), 100.0 / std::pow(10.0, 1.4), 1e-9),
           num(*d.driveLimitWatts(QStringLiteral("40m"))));
    d.maxInputWatts = 2.0;
    report("limit: maximum-input branch when it is below the nominal drive",
           near(*d.driveLimitWatts(QStringLiteral("40m")), 2.0, 1e-12));
    d.uncoveredBands = {QStringLiteral("40m")};
    report("limit: none on an uncovered band", !d.driveLimitWatts(QStringLiteral("40m")));
    report("limit: none outside every band", !d.driveLimitWatts(QString()));
    d.uncoveredBands.clear();
    d.defaultGain.db = 0.0;
    report("limit: none with invalid limits", !d.driveLimitWatts(QStringLiteral("40m")));

    // A not-entered gain reads 0 dB; it must not make a limit of the maximum
    // input on an amplifier nobody described.
    PassiveAmpConfig g = referenceConfig();
    g.defaultGain = {};
    report("limit: none without an entered gain (not the maximum input at 0 dB)",
           g.invalidReason().isEmpty() && !g.driveLimitWatts(QStringLiteral("40m")));
    g.bandGain.insert(QStringLiteral("20m"), {17.0, PassiveAmpGainSource::User, QDate()});
    report("limit: a band with its own gain has one, a band without none",
           near(g.driveLimitWatts(QStringLiteral("20m")).value_or(-1), 100.0 / std::pow(10.0, 1.7), 1e-9)
           && !g.driveLimitWatts(QStringLiteral("40m")));
}

void driveCeilingTable()
{
    PassiveAmpConfig c = referenceConfig();
    c.bandGain.insert(QStringLiteral("20m"), {17.0, PassiveAmpGainSource::User, QDate()});
    c.uncoveredBands = {QStringLiteral("6m")};
    const TransmitDriveCeiling t = passiveAmpDriveCeiling(c);
    const double forty = 100.0 / std::pow(10.0, 1.4);
    const double twenty = 100.0 / std::pow(10.0, 1.7);
    report("ceiling: one range per band window", t.ranges.size() == passiveAmpBandKeys().size());
    report("ceiling: 7.1 MHz holds the 40 m limit", near(t.wattsAt(7.1e6).value_or(-1), forty, 1e-9));
    report("ceiling: 14.2 MHz holds the 20 m limit", near(t.wattsAt(14.2e6).value_or(-1), twenty, 1e-9));
    report("ceiling: an uncovered band holds the maximum input",
           near(t.wattsAt(50.1e6).value_or(-1), c.maxInputWatts, 1e-12));
    report("ceiling: outside every band the lowest limit holds",
           near(t.wattsAt(8.5e6).value_or(-1), twenty, 1e-9)
           && near(t.otherwiseWatts.value_or(-1), twenty, 1e-9));
    PassiveAmpConfig bad = c;
    bad.maxInputWatts = 0.0;
    report("ceiling: empty with invalid limits", passiveAmpDriveCeiling(bad).isEmpty());
    PassiveAmpConfig none = c;
    none.uncoveredBands = passiveAmpBandKeys();
    report("ceiling: no band covered still holds the maximum input everywhere",
           near(passiveAmpDriveCeiling(none).wattsAt(7.1e6).value_or(-1), c.maxInputWatts, 1e-12)
           && near(passiveAmpDriveCeiling(none).otherwiseWatts.value_or(-1), c.maxInputWatts, 1e-12));
    PassiveAmpConfig noGain = referenceConfig();
    noGain.defaultGain = {};
    report("ceiling: empty while no gain is entered (drive as before the amplifier)",
           passiveAmpDriveCeiling(noGain).isEmpty());
    noGain.bandGain.insert(QStringLiteral("20m"), {17.0, PassiveAmpGainSource::User, QDate()});
    const TransmitDriveCeiling some = passiveAmpDriveCeiling(noGain);
    report("ceiling: a gain on one band only: that band its limit, a covered band without "
           "one the maximum input",
           near(some.wattsAt(14.2e6).value_or(-1), twenty, 1e-9)
           && near(some.wattsAt(7.1e6).value_or(-1), noGain.maxInputWatts, 1e-12));
    report("ceiling: percent of a 5 W rating rounds down",
           driveCeilingPercent(forty, 5.0) == 79 && driveCeilingPercent(5.0, 5.0) == 100
           && driveCeilingPercent(9.0, 5.0) == 100 && driveCeilingPercent(0.0, 5.0) == 0
           && !driveCeilingPercent(std::nan(""), 5.0) && !driveCeilingPercent(1.0, 0.0));
}

void driveCeilingApplies()
{
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
    PassiveAmpModel model;
    QSignalSpy spy(&model, &PassiveAmpModel::driveCeilingChanged);
    model.setConfig(referenceConfig());
    report("applies: not while not listed", model.driveCeiling().isEmpty());
    model.setConnectedRadio(hl2Radio());
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    const TransmitDriveCeiling full = passiveAmpDriveCeiling(model.config());
    report("applies: listed, in line, bound radio connected", model.driveCeiling() == full
           && !full.isEmpty() && spy.count() == 1);
    report("applies: the limit on the current frequency",
           near(model.driveLimitWattsNow().value_or(-1), 100.0 / std::pow(10.0, 1.4), 1e-9));
    model.setTxFrequencyMhz(50.1);
    model.setTxFrequencyMhz(7.1);
    report("applies: a band change moves no ceiling (it is by frequency)", spy.count() == 1);
    {
        // The maximum input is the amplifier input's: only Bypass lifts it.
        PassiveAmpConfig unticked = model.config();
        unticked.uncoveredBands = {QStringLiteral("40m")};
        model.setConfig(unticked);
        report("applies: an unticked band in line holds the maximum input",
               near(model.driveLimitWattsNow().value_or(-1), unticked.maxInputWatts, 1e-12));
        unticked.uncoveredBands.clear();
        model.setConfig(unticked);
    }
    const int beforeBypass = spy.count();

    model.setInLine(false);
    report("lift: Bypass", model.driveCeiling().isEmpty() && spy.count() == beforeBypass + 1);
    model.setInLine(true);
    report("restore: In line again", model.driveCeiling() == full);

    PassiveAmpConfig off = model.config();
    off.limitDrive = false;
    model.setConfig(off);
    report("lift: Limit drive unticked", model.driveCeiling().isEmpty());
    off.limitDrive = true;
    model.setConfig(off);

    model.setConnectedRadio(flexRadio());
    report("lift: another radio connected", model.driveCeiling().isEmpty());
    model.setConnectedRadio({});
    report("held: bound, no radio connected yet (cap until it is known)", model.driveCeiling() == full);
    model.setConnectedRadio(hl2Radio());

    model.setPresent(false);
    report("lift: amplifier removed from Peripherals", model.driveCeiling().isEmpty());
    model.setPresent(true);

    {
        // Untied (#8137: connecting a radio never ties it): no cap, with no
        // radio, with a radio connected later, until the user ties it.
        PassiveAmpModel untied;
        untied.setConfig(referenceConfig());
        untied.setPresent(true);
        untied.setTxFrequencyMhz(7.1);
        report("untied: listed and in line, no radio: no cap",
               untied.config().radio.isEmpty() && untied.driveCeiling().isEmpty()
               && !untied.driveLimitApplies());
        untied.setConnectedRadio(hl2Radio());
        report("untied: a radio connected later: still untied, no cap",
               untied.config().radio.isEmpty() && untied.driveCeiling().isEmpty()
               && !untied.driveLimitWattsNow());
        untied.bindToConnectedRadio();
        report("untied: Use with the connected radio brings the cap",
               untied.driveCeiling() == full);
    }

    PassiveAmpConfig bad = model.config();
    bad.maxInputWatts = 0.0;
    model.setConfig(bad);
    report("fail safe: invalid limits hold the last valid ceiling",
           model.driveCeiling() == full && model.driveCeilingHeld());
    PassiveAmpConfig good = bad;
    good.maxInputWatts = 1.0;
    model.setConfig(good);
    report("fail safe: valid limits take over again",
           model.driveCeiling() == passiveAmpDriveCeiling(good) && !model.driveCeilingHeld()
           && near(model.driveLimitWattsNow().value_or(-1), 1.0, 1e-12));

    // No gain entered: listed, in line, tied, Limit drive on, and still no
    // cap; entering a gain brings it, clearing the gain lifts it.
    {
        PassiveAmpModel noGain;
        PassiveAmpConfig nc = referenceConfig();
        nc.defaultGain = {};
        noGain.setConfig(nc);
        noGain.setPresent(true);
        tieToHl2(noGain);
        noGain.setTxFrequencyMhz(7.1);
        report("no gain: no cap, as before the amplifier was listed",
               noGain.config().limitDrive && noGain.config().inLine && noGain.boundRadioConnected()
               && noGain.driveCeiling().isEmpty() && !noGain.driveLimitWattsNow());
        nc = noGain.config();
        nc.defaultGain = {14.0, PassiveAmpGainSource::User, QDate()};
        noGain.setConfig(nc);
        report("no gain: entering a gain brings the cap",
               near(noGain.driveLimitWattsNow().value_or(-1), 100.0 / std::pow(10.0, 1.4), 1e-9));
        nc.defaultGain = {};
        noGain.setConfig(nc);
        report("no gain: clearing the gain lifts it", noGain.driveCeiling().isEmpty());
    }

    PassiveAmpModel fresh;
    PassiveAmpConfig neverValid = referenceConfig();
    neverValid.defaultGain.db = 0.0;
    fresh.setConfig(neverValid);
    fresh.setPresent(true);
    report("fail safe: no valid figures ever, nothing to hold", fresh.driveCeiling().isEmpty());
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
}

// Invalid figures are saved as edited; the last valid limit survives a restart.
void heldCeilingSurvivesRestart()
{
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
    PeripheralSettings::setVisibleDeviceIds({QLatin1String(PassiveAmpModel::kPeripheralId)});
    PassiveAmpConfig good = referenceConfig();
    good.radio = hl2Radio();
    const TransmitDriveCeiling valid = passiveAmpDriveCeiling(good);
    {
        PassiveAmpModel session;
        session.loadFromSettings();
        session.setConnectedRadio(hl2Radio());
        session.setConfig(good);
        PassiveAmpConfig bad = good;
        bad.nominalWatts = 200.0;  // above the 125 W maximum output
        session.setConfig(bad);
        report("restart: in session, invalid figures hold the last valid ceiling",
               session.driveCeiling() == valid && session.driveCeilingHeld());
    }
    PassiveAmpModel restarted;
    restarted.loadFromSettings();
    restarted.setConnectedRadio(hl2Radio());
    report("restart: the edited (invalid) figures are what the page shows",
           restarted.config().nominalWatts == 200.0 && !restarted.config().invalidReason().isEmpty());
    report("restart: the last valid ceiling is held after a reload",
           !restarted.driveCeiling().isEmpty() && restarted.driveCeiling() == valid
           && restarted.driveCeilingHeld());
    PassiveAmpConfig fixed = restarted.config();
    fixed.nominalWatts = 100.0;
    restarted.setConfig(fixed);
    report("restart: valid figures again take over and drop the saved copy",
           !restarted.driveCeilingHeld()
           && !PeripheralSettings::deviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup))
                   .contains(QLatin1String(PassiveAmpModel::kLastValidLimitsKey)));
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
    PeripheralSettings::setVisibleDeviceIds({});
}

// Settings that name no radio, loaded at start, then a radio connects: the
// amplifier stays untied and does not cap drive.
void untiedSettingsDoNotCap()
{
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
    PeripheralSettings::setVisibleDeviceIds({QLatin1String(PassiveAmpModel::kPeripheralId)});
    PassiveAmpConfig saved = referenceConfig();
    PeripheralSettings::setDeviceObject(QLatin1String(PassiveAmpModel::kSettingsGroup),
                                        saved.toJson());
    PassiveAmpModel model;
    QSignalSpy spy(&model, &PassiveAmpModel::driveCeilingChanged);
    model.loadFromSettings();
    model.setTxFrequencyMhz(7.1);
    report("untied load: listed, in line, Limit drive on, no radio named: no cap",
           model.present() && model.config().inLine && model.config().limitDrive
           && model.config().radio.isEmpty() && model.driveCeiling().isEmpty());
    model.setConnectedRadio(hl2Radio());
    report("untied load: then a radio connects: not tied, no cap, nothing signalled",
           model.config().radio.isEmpty() && model.driveCeiling().isEmpty()
           && !model.driveLimitWattsNow() && spy.count() == 0);
    report("untied load: tying it brings the cap",
           model.bindToConnectedRadio() && !model.driveCeiling().isEmpty() && spy.count() == 1);
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
    PeripheralSettings::setVisibleDeviceIds({});
}

void limitDriveSetting()
{
    report("setting: Limit drive is off by default", !PassiveAmpConfig{}.limitDrive);
    report("setting: absent from old settings reads as off",
           !PassiveAmpConfig::fromJson(QJsonObject{{QStringLiteral("InLine"), true}}).limitDrive);
    PassiveAmpConfig c = referenceConfig();
    c.limitDrive = false;
    report("setting: off survives the JSON round trip",
           !PassiveAmpConfig::fromJson(c.toJson()).limitDrive
           && PassiveAmpConfig::fromJson(c.toJson()) == c);
    report("setting: on and off compare unequal", c != referenceConfig());
    PassiveAmpPreset preset;
    preset.id = QStringLiteral("p");
    preset.displayName = QStringLiteral("P");
    preset.config = referenceConfig();
    report("setting: a preset keeps the choice", !applyPassiveAmpPreset(c, preset).limitDrive);
    {
        PassiveAmpModel writer;
        writer.setConfig(c);
    }
    PassiveAmpModel reader;
    reader.loadFromSettings();
    report("setting: persisted", !reader.config().limitDrive);
    PeripheralSettings::removeDevice(QLatin1String(PassiveAmpModel::kSettingsGroup));
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("passive-amp-model"));
    QCoreApplication app(argc, argv);
    AppSettings::instance().load();

    estimateMath();
    saturation();
    bypassAndCoverage();
    perBandOverride();
    perBandNominal();
    measuredWins();
    feedbackSettings();
    feedbackRequest();
    measuredCalibration();
    measuredLapses();
    meterFeedsModel();
    gainLearner();
    modelLearnsGain();
    learnerNeverWritesInvalidGain();
    learnerSessionDrift();
    learnerWritesOncePerOver();
    ceilingGain();
    learnerConfigSwitch();
    validity();
    noGainEntered();
    unmeteredOutput();
    unmeteredOutputKeepsMeasurement();
    bandWindows();
    settingsRoundTrip();
    modelSignals();
    presets();
    meterSource();
    drivePeakHold();
    rawDriveOutput();
    radioBinding();
    refusedWrite();
    pendingPeripheralsChange();
    radioBindingMigration();
    driveLimitFormula();
    driveCeilingTable();
    driveCeilingApplies();
    heldCeilingSurvivesRestart();
    untiedSettingsDoNotCap();
    limitDriveSetting();

    std::printf("\n%s (%d failed)\n", g_failed == 0 ? "ALL PASSED" : "FAILED", g_failed);
    return g_failed == 0 ? 0 : 1;
}
