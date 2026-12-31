// Passive amplifier (no data link) on screen: the Peripherals form (a preset
// fills it, an edited figure makes it Manual configuration, an edited gain is the user's),
// the Amplifiers applet (estimate, gain provenance, warnings, in-line toggle,
// accessible names that follow the text), and the shared TX meters marking
// power as estimated and SWR as the amplifier input's. Offscreen, no radio.
//
// Run:  QT_QPA_PLATFORM=offscreen ./build/passive_amp_gui_test

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/CrossNeedleMeterGeometry.h"
#include "gui/CrossNeedleMeterWidget.h"
#include "gui/PassiveAmpApplet.h"
#include "gui/PassiveAmpMeterRouting.h"
#include "gui/PassiveAmpSettingsWidget.h"
#include "gui/SMeterGeometry.h"
#include "gui/SMeterWidget.h"
#include "gui/SharedTxMeterSelection.h"
#include "models/PassiveAmpModel.h"

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRect>
#include <QSpinBox>
#include <QTest>
#include <QTransform>
#include <QVector>
#include <QtMath>

#include <algorithm>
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

QList<QObject*> g_nameChanged;

void recordAccessibility(QAccessibleEvent* event)
{
    if (event->type() == QAccessible::NameChanged) {
        g_nameChanged.append(event->object());
    }
}

QLabel* label(QWidget* root, const char* name)
{
    return root->findChild<QLabel*>(QLatin1String(name));
}

// Connected and tied, as "Use with the connected radio" does.
void tieToHl2(PassiveAmpModel& model)
{
    model.setConnectedRadio({QStringLiteral("hl2"), QStringLiteral("00:1C:C0:A2:13:DD"),
                             QStringLiteral("HL2 bench")});
    model.bindToConnectedRadio();
}

void settingsForm()
{
    PassiveAmpModel model;
    model.setPresent(true);
    QString error;
    const QVector<PassiveAmpPreset> presets = PassiveAmpSettingsWidget::bundledPresets(&error);
    report("form: bundled presets load", !presets.isEmpty() && error.isEmpty(), error.toStdString());
    PassiveAmpSettingsWidget form(&model, presets);

    report("form: Manual configuration is the first preset entry",
           form.presetCombo()->itemText(0) == QStringLiteral("Manual configuration")
           && form.presetCombo()->count() == presets.size() + 1);

    form.presetCombo()->setCurrentIndex(form.presetCombo()->findData(QStringLiteral("60dbm-100w-hf6m")));
    const PassiveAmpConfig& c = model.config();
    report("form: selecting the preset fills the fields",
           form.nominalSpin()->value() == 100.0 && form.maxOutputSpin()->value() == 125.0
           && form.maxInputSpin()->value() == 5.0 && form.gainSpin()->value() == 14.0);
    report("form: selecting the preset writes the model",
           c.presetId == QStringLiteral("60dbm-100w-hf6m") && c.nominalWatts == 100.0
           && c.defaultGain.source == PassiveAmpGainSource::Datasheet);
    QLabel* gainNote = label(&form, "passiveAmpGainNote");
    report("form: preset gain is shown as uncalibrated",
           gainNote && gainNote->text().contains(QStringLiteral("uncalibrated")),
           gainNote ? gainNote->text().toStdString() : std::string());
    QLabel* provenance = label(&form, "passiveAmpProvenance");
    report("form: provenance of the preset is shown",
           provenance && provenance->text().contains(QStringLiteral("datasheet")));

    form.nominalSpin()->setValue(90.0);
    report("form: editing a figure switches to Manual configuration",
           form.presetCombo()->currentIndex() == 0 && model.config().presetId.isEmpty()
           && model.config().nominalWatts == 90.0);
    report("form: editing a non-gain figure leaves the gain uncalibrated",
           model.config().defaultGain.source == PassiveAmpGainSource::Datasheet);

    form.gainSpin()->setValue(13.2);
    report("form: an edited gain is the user's, dated today",
           model.config().defaultGain.source == PassiveAmpGainSource::User
           && model.config().defaultGain.date == QDate::currentDate()
           && std::fabs(model.config().defaultGain.db - 13.2) < 1e-9);
    report("form: no longer uncalibrated after the edit",
           !gainNote->text().contains(QStringLiteral("uncalibrated")));

    form.bandGainSpin(QStringLiteral("6m"))->setValue(10.0);
    report("form: per-band gain is stored with its provenance",
           model.config().bandGain.value(QStringLiteral("6m")).db == 10.0
           && model.config().bandGain.value(QStringLiteral("6m")).source == PassiveAmpGainSource::User);
    form.bandGainSpin(QStringLiteral("6m"))->setValue(0.0);
    report("form: Default removes the per-band gain",
           !model.config().bandGain.contains(QStringLiteral("6m")));

    form.bandNominalSpin(QStringLiteral("6m"))->setValue(80.0);
    report("form: per-band nominal is stored",
           model.config().bandNominalWatts.value(QStringLiteral("6m")) == 80.0
           && model.config().presetId.isEmpty());
    form.bandNominalSpin(QStringLiteral("6m"))->setValue(0.0);
    report("form: Default removes the per-band nominal",
           !model.config().bandNominalWatts.contains(QStringLiteral("6m")));

    form.bandCoveredCheck(QStringLiteral("40m"))->setChecked(false);
    report("form: unchecking a band marks it not covered",
           model.config().uncoveredBands.contains(QStringLiteral("40m"))
           && !form.bandGainSpin(QStringLiteral("40m"))->isEnabled());

    form.presetCombo()->setCurrentIndex(1);
    form.maxOutputSpin()->setValue(50.0);
    QLabel* validity = label(&form, "passiveAmpValidity");
    report("form: maximum below nominal is explained",
           validity && !validity->text().isEmpty() && !validity->isHidden());
}

void presetName()
{
    PassiveAmpModel model;
    model.setPresent(true);
    PassiveAmpSettingsWidget form(&model, PassiveAmpSettingsWidget::bundledPresets());
    QComboBox* combo = form.presetCombo();
    combo->setCurrentIndex(combo->findData(QStringLiteral("xiegu-xpa125b")));
    report("preset name: the first preset fills the name",
           model.config().name == QStringLiteral("Xiegu XPA125B"));
    combo->setCurrentIndex(combo->findData(QStringLiteral("rmitaly-hla305v")));
    report("preset name: switching presets replaces a preset-filled name",
           model.config().name == QStringLiteral("RM Italy HLA305V")
           && form.nameEdit()->text() == QStringLiteral("RM Italy HLA305V"),
           model.config().name.toStdString());
    form.nameEdit()->setText(QStringLiteral("Shack PA"));
    emit form.nameEdit()->editingFinished();
    combo->setCurrentIndex(combo->findData(QStringLiteral("xiegu-xpa125b")));
    report("preset name: a user-typed name is kept across presets",
           model.config().name == QStringLiteral("Shack PA")
           && model.config().presetId == QStringLiteral("xiegu-xpa125b"),
           model.config().name.toStdString());
}

void radioBindingForm()
{
    PassiveAmpModel model;
    PassiveAmpConfig entered;
    entered.defaultGain = {14.0, PassiveAmpGainSource::User, QDate()};
    model.setConfig(entered);
    const PassiveAmpRadio hl2{QStringLiteral("hl2"), QStringLiteral("00:1C:C0:A2:13:DD"),
                              QStringLiteral("HL2 bench")};
    const PassiveAmpRadio flex{QStringLiteral("flex"), QStringLiteral("1234"), QStringLiteral("FLEX-6600")};
    model.setConnectedRadio(hl2);
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.3, true);
    PassiveAmpSettingsWidget form(&model, {});
    report("radio: the form names the radio it is set up for",
           form.radioLabel()->text() == QStringLiteral("Set up for HL2 bench.")
           && !form.bindRadioButton()->isEnabled(), form.radioLabel()->text().toStdString());

    PassiveAmpApplet applet;
    applet.setModel(&model);
    model.setConnectedRadio(flex);
    QLabel* output = label(&applet, "passiveAmpOutput");
    report("radio: the applet says which radio it is set up for",
           output->text().contains(QStringLiteral("Set up for HL2 bench"))
           && label(&applet, "passiveAmpDrive")->isHidden(), output->text().toStdString());
    report("radio: the form offers to move it to the connected radio",
           form.radioLabel()->text().contains(QStringLiteral("FLEX-6600"))
           && form.bindRadioButton()->isEnabled());
    form.bindRadioButton()->click();
    report("radio: moving it binds the connected radio",
           model.config().radio == flex && model.estimating()
           && !form.bindRadioButton()->isEnabled());

    // Settings that name no radio, and a radio connected afterwards: no
    // silent attachment, the form and the applet say so.
    PassiveAmpModel loose;
    loose.setConfig(entered);
    loose.setPresent(true);
    loose.setTxFrequencyMhz(7.1);
    loose.setRadioForward(4.0, 1.3, true);
    PassiveAmpSettingsWidget looseForm(&loose, {});
    PassiveAmpApplet looseApplet;
    looseApplet.setModel(&loose);
    loose.setConnectedRadio(flex);
    report("radio: a radio connected later is not tied without asking",
           loose.config().radio.isEmpty() && !loose.estimating()
           && label(&looseApplet, "passiveAmpOutput")->text()
                  == QStringLiteral("No output reading: ") + passiveAmpNotTiedReason(),
           label(&looseApplet, "passiveAmpOutput")->text().toStdString());
    report("radio: the form says it is tied to no radio and offers the connected one",
           looseForm.radioLabel()->text().startsWith(QStringLiteral("Not tied to a radio"))
           && looseForm.radioLabel()->text().contains(QStringLiteral("FLEX-6600"))
           && looseForm.bindRadioButton()->isEnabled(),
           looseForm.radioLabel()->text().toStdString());
    looseForm.bindRadioButton()->click();
    report("radio: choosing it ties it and the estimate starts",
           loose.config().radio == flex && loose.estimating());
    loose.clearSettings();
}

void noGainForm()
{
    PassiveAmpModel model;
    model.clearSettings();
    model.setConnectedRadio({QStringLiteral("hl2"), QStringLiteral("00:1C:C0:A2:13:DD"),
                             QStringLiteral("HL2 bench")});
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.3, true);
    PassiveAmpSettingsWidget form(&model, PassiveAmpSettingsWidget::bundledPresets());
    PassiveAmpApplet applet;
    applet.setModel(&model);
    QLabel* output = label(&applet, "passiveAmpOutput");
    QLabel* provenance = label(&form, "passiveAmpProvenance");
    QLabel* gainNote = label(&form, "passiveAmpGainNote");
    report("no gain: the gain field reads Not entered",
           form.gainSpin()->value() == 0.0 && form.gainSpin()->text() == QStringLiteral("Not entered"),
           form.gainSpin()->text().toStdString());
    report("no gain: the form does not say every figure is yours",
           !provenance->text().contains(QStringLiteral("every figure is yours"))
           && provenance->text().contains(QStringLiteral("no gain entered")),
           provenance->text().toStdString());
    report("no gain: the gain note says what to do",
           gainNote->text().contains(QStringLiteral("choose a preset or enter the gain"))
           && !gainNote->text().contains(QStringLiteral("entered.")) && !gainNote->isHidden(),
           gainNote->text().toStdString());
    report("no gain: the applet shows no estimate and says why",
           !model.estimating()
           && output->text() == QStringLiteral("No output reading: ") + passiveAmpNoGainReason()
           && label(&applet, "passiveAmpGain")->isHidden(),
           output->text().toStdString());

    form.gainSpin()->setValue(14.0);
    report("no gain: entering a gain estimates, from the user's figure",
           model.estimating() && output->text() == QStringLiteral("Estimated output 100 W")
           && output->toolTip().contains(QStringLiteral("gain source: entered")),
           output->text().toStdString());
    report("no gain: then every figure is the user's",
           provenance->text().contains(QStringLiteral("every figure is yours")));
    form.gainSpin()->setValue(0.0);
    report("no gain: clearing the gain stops the estimate", !model.estimating()
           && !model.config().defaultGain.entered());
    form.presetCombo()->setCurrentIndex(form.presetCombo()->findData(QStringLiteral("60dbm-100w-hf6m")));
    report("no gain: choosing a preset estimates from its datasheet gain",
           model.estimating() && output->toolTip().contains(QStringLiteral("datasheet")),
           output->toolTip().toStdString());
    model.clearSettings();
}

void formText()
{
    PassiveAmpModel model;
    model.setPresent(true);
    PassiveAmpSettingsWidget form(&model, {});
    QLabel* intro = label(&form, "passiveAmpIntro");
    const QString text = intro ? intro->text() : QString();
    report("form: the intro names the EST label and warns it cannot detect a fault",
           text.contains(QStringLiteral("cannot detect a faulty, bypassed, standby or tripped amplifier"))
           && text.contains(QStringLiteral("wrong band filter"))
           && text.contains(QStringLiteral("failed antenna"))
           && text.contains(QStringLiteral("inline meter after the amplifier"))
           && text.contains(QStringLiteral("TX meters labeled EST")),
           text.toStdString());
    report("form: the intro no longer says the reading looks like any other",
           !text.contains(QStringLiteral("looks like any other")));
    QLabel* band = label(&form, "passiveAmpBandHeader_0");
    QLabel* gain = label(&form, "passiveAmpBandHeader_1");
    QLabel* nominal = label(&form, "passiveAmpBandHeader_2");
    report("form: the band grid has visible column headers",
           band && gain && nominal && band->text() == QStringLiteral("Band covered")
           && gain->text() == QStringLiteral("Gain") && nominal->text() == QStringLiteral("Nominal output"));
}

void meterScale()
{
    PassiveAmpModel model;
    PassiveAmpConfig c;
    c.nominalWatts = 100.0;
    c.maxOutputWatts = 125.0;
    model.setConfig(c);
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    const SharedTxMeterSelection selection = selectSharedTxMeters(
        5, false, false, false, false, true, static_cast<int>(std::ceil(model.meterScaleOnBand())),
        static_cast<int>(std::ceil(model.nominalOnBand())));
    SMeterWidget arc;
    arc.setPowerScale(selection.maxWatts, selection.highPowerAmplifier, selection.fittedRedStartWatts);
    const float arcEnd = arc.property("txPowerScaleMaxWatts").toFloat();
    report("S-meter: the arc holds the amplifier's maximum output, not only its nominal",
           arcEnd >= 125.0f, std::to_string(arcEnd));
    report("S-meter: 100 W nominal, 125 W maximum: the 150 W arc, not the 600 W one",
           arcEnd == 150.0f, std::to_string(arcEnd));
    report("S-meter: red from the amplifier's nominal output",
           arc.property("txPowerRedStartWatts").toFloat() == 100.0f,
           std::to_string(arc.property("txPowerRedStartWatts").toFloat()));
    SMeterWidget radioArc;
    radioArc.setPowerScale(100, false);
    const float radio100 = radioArc.property("txPowerScaleMaxWatts").toFloat();
    radioArc.setPowerScale(500, false);
    const float radio500 = radioArc.property("txPowerScaleMaxWatts").toFloat();
    radioArc.setPowerScale(100, true);
    const float amplifier = radioArc.property("txPowerScaleMaxWatts").toFloat();
    report("S-meter: the radio's own arcs are unchanged (120, 600, 2000 W)",
           radio100 == 120.0f && radio500 == 600.0f && amplifier == 2000.0f);
    model.clearSettings();
}

void routing()
{
    PassiveAmpModel model;
    PassiveAmpConfig c;
    c.defaultGain = {14.0, PassiveAmpGainSource::Datasheet, QDate()};
    model.setConfig(c);
    tieToHl2(model);
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(0.002, 1.5, true);

    const PassiveAmpTxReadings tx = passiveAmpTxReadings(model, 0.002f, 0.002f);
    report("routing: S-Meter shows the amplifier output",
           std::fabs(tx.displayWatts - 0.002f * std::pow(10.0f, 1.4f)) < 1e-6f);
    report("routing: S-Meter SWR is qualified on the radio's own power",
           tx.swrQualifyingWatts == 0.002f, std::to_string(tx.swrQualifyingWatts));
    model.setRadioForward(4.0, 1.5, true);
    const PassiveAmpTxReadings driven = passiveAmpTxReadings(model, 4.0f, 4.5f);
    report("routing: TMate 2 shows the radio's measured forward power, not the estimate",
           driven.tmate2Watts == 4.0f && driven.displayWatts > 50.0f,
           std::to_string(driven.tmate2Watts) + " vs estimate " + std::to_string(driven.displayWatts));
    model.setRadioForward(0.002, 1.5, true);
    SMeterWidget sMeter;
    sMeter.setTransmitting(true);
    sMeter.setRadioTxMeters(tx.displayWatts, tx.swrQualifyingWatts, 3.0f);
    report("routing: 2 mW from the radio does not qualify the SWR",
           sMeter.property("txSwrForwardWatts").toFloat() == 0.002f
           && sMeter.property("txSwr").toFloat() == 1.0f,
           std::to_string(sMeter.property("txSwr").toFloat()));

    model.setRadioForward(1.0, 1.5, true);
    report("routing: cross-needle takes the raw sample through the estimate",
           std::fabs(passiveAmpCrossNeedleWatts(model, 4.0f) - 4.0f * std::pow(10.0f, 1.4f)) < 1e-3f,
           std::to_string(passiveAmpCrossNeedleWatts(model, 4.0f)));
}

void applet()
{
    PassiveAmpModel model;
    PassiveAmpConfig c;
    c.name = QStringLiteral("Test PA");
    c.defaultGain = {14.0, PassiveAmpGainSource::Datasheet, QDate()};
    model.setConfig(c);
    tieToHl2(model);
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.3, true);

    PassiveAmpApplet applet;
    applet.setModel(&model);
    QLabel* output = label(&applet, "passiveAmpOutput");
    report("applet: the visible text says the output is estimated",
           output->text() == QStringLiteral("Estimated output 100 W"), output->text().toStdString());
    report("applet: tooltip and description say it is calculated, with the gain's source",
           output->toolTip() == output->accessibleDescription()
           && output->toolTip().contains(QStringLiteral("not measured"))
           && output->toolTip().contains(QStringLiteral("datasheet")),
           output->toolTip().toStdString());
    report("applet: output's accessible name follows its text",
           output->accessibleName() == output->text());
    QLabel* gain = label(&applet, "passiveAmpGain");
    report("applet: gain on the band, provenance in the tooltip",
           gain->text() == QStringLiteral("Gain on 40m: 14.0 dB")
           && gain->toolTip().contains(QStringLiteral("datasheet, not measured"))
           && gain->accessibleDescription() == gain->toolTip(),
           gain->text().toStdString());
    QLabel* swr = label(&applet, "passiveAmpSwr");
    report("applet: SWR is labeled as the radio's input SWR",
           swr->text() == QStringLiteral("Radio input SWR 1.30")
           && swr->toolTip().contains(QStringLiteral("amplifier input"))
           && swr->accessibleDescription() == swr->toolTip(), swr->text().toStdString());

    // A burst of meter samples inside one 100 ms window: the text follows each
    // one, the accessible name changes at most once per label.
    QLabel* drive = label(&applet, "passiveAmpDrive");
    QTest::qWait(3 * PassiveAmpApplet::kLiveNameIntervalMs);
    g_nameChanged.clear();
    for (int i = 0; i < 20; ++i) {
        model.setRadioForward(1.0 + 0.1 * i, 1.2 + 0.01 * i, true);
    }
    const bool textLive = output->text() == QStringLiteral("Estimated output %1 W")
                                               .arg(2.9 * std::pow(10.0, 1.4), 0, 'f', 0)
        && swr->text() == QStringLiteral("Radio input SWR 1.39");
    const auto announced = [](QObject* object) {
        return static_cast<int>(std::count(g_nameChanged.cbegin(), g_nameChanged.cend(), object));
    };
    const bool noneYet = announced(output) == 0 && announced(drive) == 0 && announced(swr) == 0;
    QTest::qWait(3 * PassiveAmpApplet::kLiveNameIntervalMs);
    report("applet: the text follows every sample in a burst", textLive, output->text().toStdString());
    report("applet: a burst announces nothing before the interval", noneYet);
    report("applet: a burst of 20 samples in 100 ms announces each live label once",
           announced(output) == 1 && announced(drive) == 1 && announced(swr) == 1,
           std::to_string(announced(output)) + " " + std::to_string(announced(drive)) + " "
               + std::to_string(announced(swr)));
    report("applet: the names settle on the last sample",
           output->accessibleName() == output->text() && drive->accessibleName() == drive->text()
           && swr->accessibleName() == swr->text());

    g_nameChanged.clear();
    model.setRadioForward(6.0, 1.3, true);
    QTest::qWait(3 * PassiveAmpApplet::kLiveNameIntervalMs);
    QLabel* warning = label(&applet, "passiveAmpWarning");
    report("applet: drive above the maximum input is warned",
           warning->text().contains(QStringLiteral("maximum input")));
    report("applet: saturation is warned",
           warning->text().contains(QStringLiteral("Saturated")));
    report("applet: a changed value is announced", g_nameChanged.contains(output)
           && g_nameChanged.contains(warning));

    auto* inLine = applet.findChild<QPushButton*>(QStringLiteral("passiveAmpInLine"));
    report("applet: in-line toggle has an accessible name",
           inLine && !inLine->accessibleName().isEmpty() && inLine->isChecked());
    inLine->setChecked(false);
    report("applet: Bypass reaches the model", !model.config().inLine && !model.estimating());
    report("applet: bypassed shows no estimate",
           output->text() == QStringLiteral("No output reading: Bypassed")
           && output->toolTip().isEmpty() && inLine->text() == QStringLiteral("Bypass"));
    model.setInLine(true);
    report("applet: model state drives the toggle", inLine->isChecked());

    model.setTxOutputMetering(false, QStringLiteral("RF1"));
    report("applet: on an output the radio cannot meter, no estimate and why",
           output->text() == QStringLiteral("No output reading: ")
                                 + passiveAmpUnmeteredReason(QStringLiteral("RF1"))
           && label(&applet, "passiveAmpGain")->isHidden(), output->text().toStdString());
    model.setTxOutputMetering(true, QString());
    report("applet: back on a metered output the estimate returns",
           output->text().startsWith(QStringLiteral("Estimated output")), output->text().toStdString());

    model.setMeasuredOutput(88.0, true);
    report("applet: a fresh measurement reads plain, measured in the tooltip",
           output->text() == QStringLiteral("Output 88 W")
           && output->toolTip().startsWith(QStringLiteral("Measured"))
           && output->accessibleDescription() == output->toolTip(), output->text().toStdString());
    report("applet: a calibrated measurement does not say uncalibrated",
           !output->toolTip().contains(QStringLiteral("uncalibrated")));
    model.setMeasuredOutput(87.0, false);
    report("applet: an uncalibrated measurement leaves the estimate primary, reading in the detail",
           output->text().startsWith(QStringLiteral("Estimated output"))
           && output->toolTip().startsWith(QStringLiteral("Calculated"))
           && output->toolTip().contains(QStringLiteral("uncalibrated measurement"))
           && output->toolTip().contains(QStringLiteral("87 W"))
           && output->accessibleDescription() == output->toolTip(), output->text().toStdString());
}

// Bounding box of the pixels that differ; empty when the images match.
QRect differingPixels(const QImage& a, const QImage& b)
{
    if (a.size() != b.size()) {
        return QRect(QPoint(0, 0), a.size());
    }
    QRect box;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            if (a.pixel(x, y) != b.pixel(x, y)) {
                box |= QRect(x, y, 1, 1);
            }
        }
    }
    return box;
}

// Points (widget coordinates) where `a` and `b` differ, each checked with its
// one-pixel neighbourhood on the images' pixel grid.
int differingNear(const QImage& a, const QImage& b, const QVector<QPointF>& points)
{
    const qreal dpr = a.devicePixelRatio();
    int count = 0;
    for (const QPointF& point : points) {
        const int cx = qRound(point.x() * dpr);
        const int cy = qRound(point.y() * dpr);
        bool differs = false;
        for (int y = cy - 1; y <= cy + 1 && !differs; ++y) {
            for (int x = cx - 1; x <= cx + 1 && !differs; ++x) {
                differs = a.valid(x, y) && b.valid(x, y) && a.pixel(x, y) != b.pixel(x, y);
            }
        }
        count += differs ? 1 : 0;
    }
    return count;
}

// Points on the segment from `from` to `to`, between fractions 0.5 and 0.95.
QVector<QPointF> pointsAlong(const QPointF& from, const QPointF& to)
{
    QVector<QPointF> points;
    for (double t = 0.5; t <= 0.951; t += 0.05) {
        points.append(from + t * (to - from));
    }
    return points;
}

// Differing pixels of `a` and `b` outside `excluded` (image pixels).
int differingOutside(const QImage& a, const QImage& b, const QRect& excluded)
{
    int count = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            if (!excluded.contains(x, y) && a.pixel(x, y) != b.pixel(x, y)) {
                ++count;
            }
        }
    }
    return count;
}

std::string rectText(const QRect& r)
{
    return std::to_string(r.x()) + "," + std::to_string(r.y()) + " " + std::to_string(r.width()) + "x"
        + std::to_string(r.height());
}

// Ink box of `text` drawn in `font` at `scale` (design to widget) on a `dpr`
// image, the way the meters paint text.
QRect inkInFont(const QFont& font, qreal scale, qreal dpr, const QString& text)
{
    QImage blank(qCeil(200 * dpr), qCeil(200 * dpr), QImage::Format_ARGB32_Premultiplied);
    blank.setDevicePixelRatio(dpr);
    blank.fill(Qt::black);
    QImage drawn = blank;
    {
        QPainter painter(&drawn);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::TextAntialiasing, true);
        painter.scale(scale, scale);
        painter.setFont(font);
        painter.setPen(Qt::white);
        painter.drawText(QPointF(20.0 / scale, 150.0 / scale), text);
    }
    return differingPixels(blank, drawn);
}

// Distance between the mean colours of `a` and `b` over `box`, in 0-255 levels.
double meanColourDistance(const QImage& a, const QImage& b, const QRect& box)
{
    double dr = 0.0, dg = 0.0, db = 0.0;
    for (int y = box.top(); y <= box.bottom(); ++y) {
        for (int x = box.left(); x <= box.right(); ++x) {
            const QRgb pa = a.pixel(x, y);
            const QRgb pb = b.pixel(x, y);
            dr += qRed(pa) - qRed(pb);
            dg += qGreen(pa) - qGreen(pb);
            db += qBlue(pa) - qBlue(pb);
        }
    }
    const double n = std::max(1, box.width() * box.height());
    return std::sqrt(dr * dr + dg * dg + db * db) / n;
}

// The label must read at a glance: the old grey mark measured about 10 levels,
// the EST label 72 to 152 on every face theme at docked size. 40 rejects a faint one.
constexpr double kLabelContrast = 40.0;

// The label (image pixels where the estimated face differs from the plain one)
// against the text it qualifies: it ends where the text starts, lies in the
// text's line (it may rise half a line above it), its ink is at least as tall
// as a capital W in the text's font, and its box differs from the plain face by
// kLabelContrast in mean colour.
template <typename PaintedText>
bool labelBeforeText(const QRect& label, const PaintedText& text, qreal scale, const QImage& plain,
                     const QImage& marked, std::string* detail)
{
    const qreal dpr = plain.devicePixelRatio();
    const QRect box(qFloor(text.box.left() * dpr), qFloor(text.box.top() * dpr),
                    qCeil(text.box.width() * dpr), qCeil(text.box.height() * dpr));
    const QRect capital = inkInFont(text.font, scale, dpr, QStringLiteral("W"));
    const int slack = qCeil(dpr);  // antialiasing reaches a pixel past the glyph box
    const double contrast = label.isEmpty() ? 0.0 : meanColourDistance(plain, marked, label);
    *detail = "label " + rectText(label) + " text " + rectText(box) + " capital W height "
        + std::to_string(capital.height()) + " contrast " + std::to_string(qRound(contrast))
        + " face " + std::to_string(plain.width()) + "x" + std::to_string(plain.height());
    return !label.isEmpty() && !box.isEmpty() && !capital.isEmpty()
        && label.right() <= box.left() + slack && label.left() >= box.left() - 4 * box.height()
        && label.top() >= box.top() - box.height() / 2 && label.bottom() <= box.bottom() + slack
        && label.height() + slack >= capital.height() && contrast >= kLabelContrast;
}

// Pixels that differ between `plain` and `marked` in the window a label
// before `text` (widget coordinates) may take: up to six text heights to its
// left and half a line above it. Other changes on the face fall outside it.
QRect markPixels(const QImage& plain, const QImage& marked, const QRect& text)
{
    const qreal dpr = plain.devicePixelRatio();
    const QRect box(qFloor(text.left() * dpr), qFloor(text.top() * dpr),
                    qCeil(text.width() * dpr), qCeil(text.height() * dpr));
    const int slack = qCeil(dpr);
    const QRect window = QRect(QPoint(box.left() - 6 * box.height(), box.top() - box.height() / 2),
                               QPoint(box.left() + slack, box.bottom() + slack))
                             .intersected(plain.rect());
    if (text.isEmpty() || window.isEmpty()) {
        return QRect();
    }
    const QRect found = differingPixels(plain.copy(window), marked.copy(window));
    return found.isEmpty() ? QRect() : found.translated(window.topLeft());
}

// The multi-scale face marks an estimate wherever the power needle is up.
void multiScaleMeters()
{
    struct Case {
        const char* name;
        bool allNeedles;
        const char* readout;
        int width;
    };
    for (const Case& c : {Case{"single needle, Power", false, "Power", 252},
                          Case{"all needles, Power", true, "Power", 252},
                          Case{"all needles, readout on SWR", true, "SWR", 252},
                          Case{"all needles, readout on ALC", true, "ALC", 252},
                          Case{"all needles, readout on Compression", true, "Compression", 252},
                          Case{"all needles, readout on SWR, wide", true, "SWR", 400}}) {
        for (const auto& [theme, themeName] :
             {std::pair{AnalogMeterFaceTheme::AetherDefault, "AetherDefault"},
              std::pair{AnalogMeterFaceTheme::ClassicWarm, "ClassicWarm"},
              std::pair{AnalogMeterFaceTheme::DarkRoomUplight, "DarkRoomUplight"}}) {
            SMeterWidget meter;
            meter.setFaceTheme(theme);
            meter.setMultiScale(true, c.allNeedles);
            meter.setPowerScale(150, true, 125);
            meter.setTransmitting(true);
            meter.setTxMode(QString::fromLatin1(c.readout));
            meter.setTxMeters(100.0f, 1.3f);
            meter.setAlc(0.3f, QStringLiteral("30%"));
            meter.resize(c.width, meter.sizeHint().height());
            meter.ensurePolished();
            QTest::qWait(1500);  // the needles settle
            const QImage plain = meter.grab().toImage();
            meter.setTxPowerQualifier(TxPowerQualifier::Estimated);
            QTest::qWait(1500);
            const QImage marked = meter.grab().toImage();
            const SMeterWidget::PaintedTextForTest text = meter.multiScaleMarkedTextForTest();
            std::string detail;
            const bool placed = labelBeforeText(markPixels(plain, marked, text.box), text, text.scale,
                                                plain, marked, &detail);
            report((std::string("multi-scale, ") + c.name + ", " + themeName
                    + ": an EST label reads before the power reading").c_str(),
                   placed, detail);
            meter.setTxPowerQualifier(TxPowerQualifier::Measured);
            QTest::qWait(1500);
            const QImage measured = meter.grab().toImage();
            report((std::string("multi-scale, ") + c.name + ", " + themeName
                    + ": a measured reading is not marked").c_str(),
                   meter.multiScaleMarkedTextForTest().box.isEmpty() && measured != marked
                   && (c.allNeedles || std::string(c.readout) != "Power" || measured == plain));
        }
    }
    // Control: with the power needle down (single needle on SWR) nothing is marked.
    SMeterWidget meter;
    meter.setMultiScale(true, false);
    meter.setTransmitting(true);
    meter.setTxMode(QStringLiteral("SWR"));
    meter.setTxMeters(100.0f, 1.3f);
    meter.resize(252, meter.sizeHint().height());
    meter.setTxPowerQualifier(TxPowerQualifier::Estimated);
    meter.grab();
    report("multi-scale, single needle on SWR: no power needle, no mark (control)",
           meter.multiScaleMarkedTextForTest().box.isEmpty());
}

void meters()
{
    SMeterWidget sMeter;
    sMeter.setTransmitting(true);
    sMeter.setTxMode(QStringLiteral("Power"));
    sMeter.setTxMeters(100.0f, 1.3f);
    report("S-meter: plain power without a passive amplifier",
           sMeter.accessibleValueText() == QStringLiteral("Transmit power, 100 watts"));
    sMeter.resize(300, 120);
    sMeter.ensurePolished();
    const QImage plain = sMeter.grab().toImage();
    sMeter.setTxPowerQualifier(TxPowerQualifier::Estimated);
    report("S-meter: power marked as estimated in tooltip and description",
           sMeter.accessibleValueText().contains(QStringLiteral("estimated amplifier output"))
           && sMeter.toolTip().contains(QStringLiteral("not measured"))
           && sMeter.accessibleDescription() == sMeter.toolTip());
    const QImage estimated = sMeter.grab().toImage();
    const QRect sMark = differingPixels(plain, estimated);
    report("S-meter: an estimate is marked on the face", !sMark.isEmpty());
    std::string sMarkDetail;
    const bool sMarkPlaced =
        labelBeforeText(sMark, sMeter.txValueTextForTest(), 1.0, plain, estimated, &sMarkDetail);
    report("S-meter: an EST label as tall as the readout, before the watts", sMarkPlaced, sMarkDetail);
    // Docked width, every face theme: the label reads on each.
    {
        SMeterWidget docked;
        docked.setTransmitting(true);
        docked.setTxMode(QStringLiteral("Power"));
        docked.setTxMeters(100.0f, 1.3f);
        docked.resize(252, docked.sizeHint().height());
        docked.ensurePolished();
        for (const auto& [theme, name] :
             {std::pair{AnalogMeterFaceTheme::AetherDefault, "AetherDefault"},
              std::pair{AnalogMeterFaceTheme::ClassicWarm, "ClassicWarm"},
              std::pair{AnalogMeterFaceTheme::DarkRoomUplight, "DarkRoomUplight"},
              std::pair{AnalogMeterFaceTheme::GraphiteDark, "GraphiteDark"}}) {
            docked.setFaceTheme(theme);
            docked.setTxPowerQualifier(TxPowerQualifier::None);
            const QImage themePlain = docked.grab().toImage();
            const QRect plainValue = docked.txValueTextForTest().box;
            docked.setTxPowerQualifier(TxPowerQualifier::Estimated);
            const QImage themeEstimated = docked.grab().toImage();
            // At docked width the readout steps down under EST, so the watts
            // differ too: the label is what differs left of both value texts.
            const qreal themeDpr = themePlain.devicePixelRatio();
            const int valueLeft = qFloor(std::min(plainValue.left(),
                                                  docked.txValueTextForTest().box.left()) * themeDpr);
            const QRect left(0, 0, valueLeft, themePlain.height());
            const QRect labelPixels = differingPixels(themePlain.copy(left), themeEstimated.copy(left));
            std::string detail;
            const bool placed = labelBeforeText(labelPixels, docked.txValueTextForTest(), 1.0,
                                                themePlain, themeEstimated, &detail);
            report((std::string("S-meter, docked, ") + name + ": the EST label reads").c_str(), placed,
                   detail);
            const QRectF est = docked.estLabelBoxForTest();
            const QVector<QRectF> scaleLabels = docked.outsideLabelInkForTest();
            const bool clear = !est.isEmpty() && !scaleLabels.isEmpty()
                && std::none_of(scaleLabels.cbegin(), scaleLabels.cend(),
                                [&est](const QRectF& ink) {
                                    return ink.intersects(est.adjusted(-2.0, 0.0, 0.0, 2.0));
                                });
            report((std::string("S-meter, docked, ") + name
                    + ": EST keeps 2 px clear of every S scale label").c_str(),
                   clear, "EST " + rectText(est.toAlignedRect()));
        }
        // The readout steps down at docked width only because EST would reach the "9".
        docked.setFaceTheme(AnalogMeterFaceTheme::AetherDefault);
        docked.setTxPowerQualifier(TxPowerQualifier::None);
        docked.grab();
        const int plainPixels = docked.txValueTextForTest().font.pixelSize();
        docked.setTxPowerQualifier(TxPowerQualifier::Estimated);
        docked.grab();
        const int dockedPixels = docked.txValueTextForTest().font.pixelSize();
        report("S-meter, docked: the readout steps down to clear the S scale (control)",
               dockedPixels < plainPixels && dockedPixels >= qCeil(plainPixels * 0.6),
               std::to_string(dockedPixels) + " of " + std::to_string(plainPixels));
        SMeterWidget wide;
        wide.setTransmitting(true);
        wide.setTxMode(QStringLiteral("Power"));
        wide.setTxMeters(100.0f, 1.3f);
        wide.resize(400, wide.sizeHint().height());
        wide.ensurePolished();
        wide.grab();
        const int widePlain = wide.txValueTextForTest().font.pixelSize();
        wide.setTxPowerQualifier(TxPowerQualifier::Estimated);
        wide.grab();
        report("S-meter, wide: with room, the readout keeps its size under EST",
               wide.txValueTextForTest().font.pixelSize() == widePlain,
               std::to_string(wide.txValueTextForTest().font.pixelSize()) + " of "
                   + std::to_string(widePlain));
    }
    sMeter.setTxPowerQualifier(TxPowerQualifier::Measured);
    report("S-meter: a measured reading paints exactly as a plain one",
           sMeter.grab().toImage() == plain);
    sMeter.setTxPowerQualifier(TxPowerQualifier::None);
    report("S-meter: clearing the qualifier paints exactly as before",
           sMeter.grab().toImage() == plain);
    sMeter.setTxPowerQualifier(TxPowerQualifier::Estimated);
    sMeter.setTxMode(QStringLiteral("SWR"));
    report("S-meter: no SWR is announced under the qualifier",
           sMeter.accessibleValueText().contains(QStringLiteral("SWR not shown"))
           && !sMeter.accessibleValueText().contains(QStringLiteral("1.3")),
           sMeter.accessibleValueText().toStdString());
    // Input SWR 1.0 against 2.5: with the qualifier the face must not tell
    // them apart; without it (the control) the needle and number must.
    // 2 s is eleven release time constants: the needle has snapped to its target.
    const auto swrFace = [&sMeter](float swr) {
        sMeter.setTxMeters(100.0f, swr);
        QTest::qWait(2000);
        return sMeter.grab().toImage();
    };
    const bool swrHiddenWhenQualified = swrFace(1.0f) == swrFace(2.5f);
    sMeter.setTxPowerQualifier(TxPowerQualifier::None);
    const bool swrShownWhenPlain = swrFace(1.0f) != swrFace(2.5f);
    sMeter.setTxPowerQualifier(TxPowerQualifier::Estimated);
    report("S-meter: the face shows no SWR under the qualifier", swrHiddenWhenQualified);
    report("S-meter: the face shows the SWR without it (control)", swrShownWhenPlain);
    // An SWR that is not shown must not read 1:1: no needle on the printed "1".
    // The needle is at rest before each grab, so a settling needle cannot pass.
    sMeter.setTxPowerQualifier(TxPowerQualifier::None);
    const QImage swrOneToOne = swrFace(1.0f);
    sMeter.setTxPowerQualifier(TxPowerQualifier::Estimated);
    const QImage swrUnknown = swrFace(1.0f);
    sMeter.setTxPowerQualifier(TxPowerQualifier::None);
    const QImage swrHigh = swrFace(2.5f);
    sMeter.setTxPowerQualifier(TxPowerQualifier::Estimated);
    const SMeterGeometry& sGeometry = sMeter.geometry();
    const QSizeF sSize(sMeter.size());
    const SMeterGeometry::Layout sLayout = sGeometry.layoutFor(sSize);
    const QVector<QPointF> restNeedle = pointsAlong(
        QPointF(sLayout.centerX, sLayout.needlePivotY),
        sGeometry.needleTip(sSize, sGeometry.scaleFraction(sGeometry.swrScale,
                                                          sGeometry.swrScale.minimum)));
    const int restNeedleControl = differingNear(swrOneToOne, swrHigh, restNeedle);
    report("S-meter: the 1:1 needle lies on the sampled points (control)", restNeedleControl >= 3,
           std::to_string(restNeedleControl));
    const int restNeedleGone = differingNear(swrOneToOne, swrUnknown, restNeedle);
    report("S-meter: under the qualifier no needle rests on the SWR scale's 1",
           restNeedleGone >= restNeedleControl - 1, std::to_string(restNeedleGone));
    sMeter.setTxMeters(100.0f, 1.3f);
    sMeter.setTxMode(QStringLiteral("Power"));
    sMeter.setTxPowerQualifier(TxPowerQualifier::Measured);
    report("S-meter: power marked as measured",
           sMeter.accessibleValueText().contains(QStringLiteral("measured amplifier output")));
    report("S-meter: a measurement's description says measured, from the one builder",
           sMeter.accessibleDescription().startsWith(QStringLiteral("Transmit power is measured"))
           && sMeter.toolTip() == sMeter.accessibleDescription(),
           sMeter.accessibleDescription().toStdString());
    sMeter.setTxPowerQualifier(TxPowerQualifier::None);
    report("S-meter: mark cleared with the source",
           sMeter.accessibleValueText() == QStringLiteral("Transmit power, 100 watts")
           && sMeter.toolTip().isEmpty()
           && sMeter.accessibleDescription()
                  == QStringLiteral("Signal strength meter, shows S-units or TX power"));
    // On a dBFS radio the relative level arrives every 100 ms; the qualifier's
    // description must survive it, and clearing the qualifier must give the
    // relative level's own description, not a stale one.
    {
        SMeterWidget relative;
        relative.setTxPowerQualifier(TxPowerQualifier::Estimated);
        relative.setRelativeLevel(-60.0f, 1);
        relative.setRelativeLevel(-58.0f, 1);
        report("S-meter, dBFS radio: the estimate's description survives the relative level",
               relative.accessibleDescription().contains(QStringLiteral("not measured"))
               && relative.toolTip() == relative.accessibleDescription(),
               relative.accessibleDescription().toStdString());
        relative.setTxPowerQualifier(TxPowerQualifier::None);
        report("S-meter, dBFS radio: clearing the qualifier gives the relative description",
               relative.accessibleDescription().contains(QStringLiteral("dBFS"))
               && relative.toolTip().isEmpty(), relative.accessibleDescription().toStdString());
        relative.setTxPowerQualifier(TxPowerQualifier::Estimated);
        relative.setLevel(-80.0f);
        report("S-meter: the estimate's description survives a calibrated level too",
               relative.accessibleDescription().contains(QStringLiteral("not measured")));
        relative.setTxPowerQualifier(TxPowerQualifier::None);
        report("S-meter: clearing it then gives the calibrated meter's description",
               relative.accessibleDescription()
                   == QStringLiteral("Signal strength meter, shows S-units or TX power"),
               relative.accessibleDescription().toStdString());
    }

    // The S-Meter Settings previews mirror the live meter: they carry its qualifier too.
    {
        SMeterWidget live;
        live.setTransmitting(true);
        live.setTxMeters(100.0f, 2.5f);
        live.setTxPowerQualifier(TxPowerQualifier::Estimated);
        SMeterWidget preview;
        preview.setTxMode(QStringLiteral("SWR"));
        preview.mirrorReadings(live, true);
        report("preview: the mirrored meter carries the live meter's qualifier",
               preview.txPowerQualifier() == TxPowerQualifier::Estimated);
        report("preview: no SWR is shown under the mirrored qualifier",
               preview.accessibleValueText()
                   == QStringLiteral("Transmit SWR not shown: the radio measures it at the amplifier input"),
               preview.accessibleValueText().toStdString());
        preview.setTxMode(QStringLiteral("Power"));
        preview.resize(300, 120);
        preview.grab();
        report("preview: Power marks the mirrored estimate",
               preview.accessibleValueText().contains(QStringLiteral("estimated amplifier output"))
               && preview.toolTip().contains(QStringLiteral("not measured"))
               && !preview.estLabelBoxForTest().isEmpty(),
               preview.accessibleValueText().toStdString());
        live.setTxPowerQualifier(TxPowerQualifier::None);
        preview.mirrorReadings(live, true);
        report("preview: clearing the live qualifier clears the preview's (control)",
               preview.txPowerQualifier() == TxPowerQualifier::None
               && preview.accessibleValueText() == QStringLiteral("Transmit power, 100 watts")
               && preview.toolTip().isEmpty(),
               preview.accessibleValueText().toStdString());
    }

    CrossNeedleMeterWidget cross;
    cross.setTransmitting(true);
    cross.setTxPowerQualifier(TxPowerQualifier::Estimated);
    report("cross-needle: forward marked as estimated output, no reflected or SWR",
           cross.accessibleValueText().contains(QStringLiteral("estimated amplifier output"))
           && cross.accessibleValueText().contains(QStringLiteral("reflected power and SWR not shown"))
           && cross.toolTip().contains(QStringLiteral("not measured"))
           && cross.accessibleDescription() == cross.toolTip());
    // An input SWR of 3 must not raise the reflected needle on the
    // amplifier's scale; without the qualifier (the control) it must.
    cross.resize(400, 240);
    cross.ensurePolished();
    cross.setDownRangeHoldMs(1);  // the range settles inside each wait
    const auto crossFace = [&cross](float swr) {
        cross.setTxMeters(80.0f, swr);
        QTest::qWait(1000);
        return cross.grab().toImage();
    };
    const QImage qualifiedFace = crossFace(1.0f);
    const bool reflectedHiddenWhenQualified = qualifiedFace == crossFace(3.0f);
    cross.setTxPowerQualifier(TxPowerQualifier::None);
    const bool reflectedShownWhenPlain = crossFace(1.0f) != crossFace(3.0f);
    report("cross-needle: no reflected needle from the input SWR", reflectedHiddenWhenQualified);
    report("cross-needle: reflected needle follows SWR without it (control)",
           reflectedShownWhenPlain);
    cross.setTxPowerQualifier(TxPowerQualifier::Estimated);
    QTest::qWait(1000);
    report("cross-needle: the qualifier parks a reflected needle already up",
           cross.grab().toImage() == qualifiedFace);
    // The reflected needle is at rest before each 1:1 grab, so a settling needle cannot pass.
    cross.setTxPowerQualifier(TxPowerQualifier::None);
    const QImage crossPlain = crossFace(1.0f);
    cross.setTxPowerQualifier(TxPowerQualifier::Measured);
    const QImage crossMeasured = crossFace(1.0f);
    cross.setTxPowerQualifier(TxPowerQualifier::Estimated);
    const QImage crossEstimated = crossFace(1.0f);
    cross.setTxPowerQualifier(TxPowerQualifier::None);
    const QImage crossPlainHigh = crossFace(3.0f);
    cross.setTxPowerQualifier(TxPowerQualifier::Estimated);
    const CrossNeedleMeterWidget::PaintedTextForTest crossUnit = cross.forwardUnitTextForTest();
    const QRect crossMark = markPixels(crossPlain, crossEstimated, crossUnit.box);
    report("cross-needle: an estimate is marked on the face", !crossMark.isEmpty());
    // Measured and estimated both show no reflected power; only the mark differs.
    report("cross-needle: a measured reading carries no EST mark",
           !markPixels(crossMeasured, crossEstimated, crossUnit.box).isEmpty()
           && differingOutside(crossMeasured, crossEstimated, crossMark) == 0);
    report("cross-needle: the estimate differs from a 1:1 plain face outside the mark",
           differingOutside(crossPlain, crossEstimated, crossMark) > 0);
    const QTransform design = cross.designToWidgetForTest();
    const CrossNeedleMeterGeometry& crossGeometry = cross.geometry();
    const QVector<QPointF> reflectedRest = pointsAlong(
        design.map(crossGeometry.reflectedScale.center),
        design.map(crossGeometry.reflectedTip(0.0, 1.0)));
    const int reflectedControl = differingNear(crossPlain, crossPlainHigh, reflectedRest);
    report("cross-needle: the reflected needle at rest lies on the sampled points (control)",
           reflectedControl >= 3, std::to_string(reflectedControl));
    const int reflectedGone = differingNear(crossPlain, crossEstimated, reflectedRest);
    report("cross-needle: under the qualifier no reflected needle is drawn at rest",
           reflectedGone >= reflectedControl - 1, std::to_string(reflectedGone));
    const QPointF labelCenter = crossGeometry.mask.labelCenter;
    const QRect labelBox = design.mapRect(QRectF(labelCenter.x() - 250.0, labelCenter.y() - 40.0,
                                                 500.0, 80.0)).toAlignedRect();
    const qreal crossDpr = crossPlain.devicePixelRatio();
    const QRect labelPixels(qFloor(labelBox.left() * crossDpr), qFloor(labelBox.top() * crossDpr),
                            qCeil(labelBox.width() * crossDpr), qCeil(labelBox.height() * crossDpr));
    report("cross-needle: the SWR label reads otherwise under the qualifier",
           !differingPixels(crossPlain.copy(labelPixels), crossEstimated.copy(labelPixels)).isEmpty(),
           rectText(labelPixels));
    std::string crossMarkDetail;
    const bool crossMarkPlaced = labelBeforeText(crossMark, crossUnit, crossUnit.scale, crossPlain,
                                                 crossEstimated, &crossMarkDetail);
    report("cross-needle: an EST label as tall as the unit, before the forward unit", crossMarkPlaced,
           crossMarkDetail);
    {
        CrossNeedleMeterWidget docked;
        docked.setTransmitting(true);
        docked.resize(252, docked.heightForWidth(252));
        docked.ensurePolished();
        for (const auto& [theme, name] :
             {std::pair{CrossNeedleMeterWidget::FaceTheme::ClassicWarm, "ClassicWarm"},
              std::pair{CrossNeedleMeterWidget::FaceTheme::DarkRoomUplight, "DarkRoomUplight"},
              std::pair{CrossNeedleMeterWidget::FaceTheme::GraphiteDark, "GraphiteDark"}}) {
            docked.setFaceTheme(theme);
            docked.setTxPowerQualifier(TxPowerQualifier::None);
            const QImage themePlain = docked.grab().toImage();
            docked.setTxPowerQualifier(TxPowerQualifier::Estimated);
            const QImage themeEstimated = docked.grab().toImage();
            const CrossNeedleMeterWidget::PaintedTextForTest unit = docked.forwardUnitTextForTest();
            std::string detail;
            const bool placed = labelBeforeText(markPixels(themePlain, themeEstimated, unit.box), unit,
                                                unit.scale, themePlain, themeEstimated, &detail);
            report((std::string("cross-needle, docked, ") + name + ": the EST label reads").c_str(),
                   placed, detail);
        }
    }
    const QString crossDescription = QStringLiteral(
        "Transmit meter with separate forward and reflected power needles; "
        "their crossing indicates standing wave ratio");
    cross.setTxPowerQualifier(TxPowerQualifier::None);
    report("cross-needle: mark cleared",
           !cross.accessibleValueText().contains(QStringLiteral("amplifier")) && cross.toolTip().isEmpty());
    report("cross-needle: clearing restores the meter's own description",
           cross.accessibleDescription() == crossDescription,
           cross.accessibleDescription().toStdString());
    cross.setTxPowerQualifier(TxPowerQualifier::Estimated);
    cross.setTxPowerQualifier(TxPowerQualifier::None);
    report("cross-needle: restored again after a second mark",
           cross.accessibleDescription() == crossDescription);
    cross.setTxPowerQualifier(TxPowerQualifier::Measured);
    report("cross-needle: power marked as measured",
           cross.accessibleValueText().contains(QStringLiteral("measured amplifier output"))
           && cross.toolTip().contains(QStringLiteral("measured at the amplifier output")));
    cross.setTxPowerQualifier(TxPowerQualifier::None);
    report("cross-needle: restored after a measured mark",
           cross.accessibleDescription() == crossDescription);
}

void measureForm()
{
    PassiveAmpModel model;
    model.setConfig(PassiveAmpConfig{});
    model.setPresent(true);
    PassiveAmpSettingsWidget form(&model, {});
    report("measure: off by default", !form.measureCheck()->isChecked());
    report("measure: dimmed with a stated reason without a feedback input",
           !form.measureCheck()->isEnabled() && !form.portLossSpin()->isEnabled()
           && form.measureCheck()->accessibleDescription().contains(QStringLiteral("Connect a radio"))
           && form.measureNote()->isVisibleTo(&form));
    model.setConnectedRadio({QStringLiteral("flex"), QStringLiteral("F1"), QStringLiteral("Flex")});
    report("measure: another radio says it has no feedback input",
           form.measureCheck()->accessibleDescription().contains(QStringLiteral("no PureSignal")));
    model.setFeedbackMeasure({true, false, QString(), -28, 31});
    report("measure: enabled when the radio offers it",
           form.measureCheck()->isEnabled() && form.feedbackAttSpin()->isEnabled()
           && form.feedbackAttSpin()->minimum() == -29 && form.feedbackAttSpin()->maximum() == 31
           && form.feedbackAttSpin()->value() == -29);
    form.measureCheck()->setChecked(true);
    report("measure: the switch reaches the config", model.config().measureFromFeedback);
    report("measure: uncalibrated until both figures are entered",
           form.measureNote()->text().contains(QStringLiteral("uncalibrated")));
    form.feedbackAttSpin()->setValue(18);
    form.portLossSpin()->setValue(20.7);
    report("measure: one figure is not enough",
           model.config().feedbackPortLossDb && !model.config().feedbackCalibrated()
           && model.config().feedbackAttenuationDb == 18);
    form.couplingSpin()->setValue(54.0);
    report("measure: both figures entered, the note clears",
           model.config().feedbackCalibrated() && !form.measureNote()->isVisibleTo(&form));
    form.portLossSpin()->setValue(form.portLossSpin()->minimum());
    report("measure: the special value unsets a figure", !model.config().feedbackPortLossDb);
    model.setFeedbackMeasure({true, false, QStringLiteral("Close receivers down to two"), -28, 31});
    report("measure: the radio's refusal is shown",
           form.measureNote()->text().contains(QStringLiteral("Close receivers down to two")));
}

// 5 W maximum input, 14 dB, 100 W nominal: about 3.98 W.
const double kLimit40m = 100.0 / std::pow(10.0, 1.4);

// What the HL2 reports: its 5 W rating, about 5.6 W at full drive, 0.2 W steps.
PassiveAmpRadioDrive hl2Drive(int percent, double heldWatts)
{
    PassiveAmpRadioDrive d;
    d.supported = true;
    d.heldPercent = percent;
    d.heldWatts = heldWatts;
    d.fullDriveWatts = 5.0;
    d.fullDriveOutputWatts = 5.6;
    d.lowestStepWatts = 0.2;
    return d;
}

}  // namespace

void driveLimitUi()
{
    PassiveAmpModel model;
    PassiveAmpConfig c;
    c.name = QStringLiteral("Test PA");
    c.defaultGain = {14.0, PassiveAmpGainSource::Datasheet, QDate()};
    c.limitDrive = true;
    model.setConfig(c);
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);

    {
        PassiveAmpApplet untiedApplet;
        untiedApplet.setModel(&model);
        QLabel* untiedLine = label(&untiedApplet, "passiveAmpDriveLimit");
        report("applet: untied: drive not limited, and why",
               model.driveCeiling().isEmpty() && untiedLine
               && untiedLine->text() == QStringLiteral("Drive not limited: not tied to a radio"),
               untiedLine ? untiedLine->text().toStdString() : std::string());
    }
    // Tied to the HL2, which then disconnects: "no radio yet" below.
    model.setConnectedRadio({QStringLiteral("hl2"), QStringLiteral("00:1C:C0:00:00:01"),
                             QStringLiteral("HL2")});
    model.bindToConnectedRadio();
    model.setConnectedRadio({});

    {
        PassiveAmpModel fresh;
        PassiveAmpSettingsWidget freshForm(&fresh, {});
        report("form: Limit drive is unticked by default",
               freshForm.limitDriveCheck() && !freshForm.limitDriveCheck()->isChecked()
               && !fresh.config().limitDrive);
    }
    PassiveAmpSettingsWidget form(&model, {});
    QCheckBox* limit = form.limitDriveCheck();
    report("form: Limit drive ticked shows ticked",
           limit && limit->isChecked()
           && limit->text() == QStringLiteral("Limit drive to protect the amplifier input")
           && !limit->accessibleDescription().isEmpty());
    limit->setChecked(false);
    report("form: unticking it reaches the model", !model.config().limitDrive);

    PassiveAmpApplet applet;
    applet.setModel(&model);
    QLabel* line = label(&applet, "passiveAmpDriveLimit");
    report("applet: limit off says so", line && line->text() == QStringLiteral("Drive not limited"),
           line ? line->text().toStdString() : std::string());
    limit->setChecked(true);
    report("applet: limit on, no radio yet: the limit in watts, not yet held",
           line->text() == QStringLiteral("Drive limit about 3.98 W, held once a radio is connected"),
           line->text().toStdString());
    report("applet: the tooltip gives the figures it comes from",
           line->toolTip().contains(QStringLiteral("maximum input (5 W)"))
           && line->toolTip().contains(QStringLiteral("14.0 dB"))
           && line->accessibleDescription() == line->toolTip(), line->toolTip().toStdString());

    model.setConnectedRadio({QStringLiteral("hl2"), QStringLiteral("00:1C:C0:00:00:01"),
                             QStringLiteral("HL2")});
    model.setRadioDriveCeiling(hl2Drive(79, kLimit40m));
    report("applet: a radio that holds it: the percent, the watts as nominal against its rating",
           line->text() == QStringLiteral("Drive held to 79 % (about 3.98 W at the radio's 5 W rating)"),
           line->text().toStdString());
    report("applet: the step caveat is in the tooltip and the accessible description",
           line->toolTip().contains(QStringLiteral("not a measurement"))
           && line->toolTip().contains(QStringLiteral("5.6 W"))
           && line->toolTip().contains(QStringLiteral("0.2 W"))
           && line->accessibleDescription() == line->toolTip(), line->toolTip().toStdString());
    model.setRadioDriveCeiling(hl2Drive(20, 1.0));
    report("applet: the watts are the ones the radio holds, with its percent (a raise owed mid-over)",
           line->text() == QStringLiteral("Drive held to 20 % (about 1.00 W at the radio's 5 W rating)"),
           line->text().toStdString());
    {
        PassiveAmpRadioDrive plain = hl2Drive(79, kLimit40m);
        plain.fullDriveOutputWatts = 0.0;
        plain.lowestStepWatts = 0.0;
        model.setRadioDriveCeiling(plain);
        report("applet: a radio that declares no output or step figures gets no such text",
               line->toolTip().contains(QStringLiteral("not a measurement"))
               && !line->toolTip().contains(QStringLiteral("full drive makes"))
               && !line->toolTip().contains(QStringLiteral("drive step")),
               line->toolTip().toStdString());
    }
    model.setRadioDriveCeiling(PassiveAmpRadioDrive{});
    report("applet: a radio with no mapping is not limited, and it says so",
           line->text() == QStringLiteral("Drive not limited: this radio cannot be limited")
           && line->toolTip().contains(QStringLiteral("3.98 W yourself")), line->text().toStdString());
    model.setRadioDriveCeiling(hl2Drive(79, kLimit40m));

    PassiveAmpConfig uncovered = model.config();
    uncovered.uncoveredBands = {QStringLiteral("40m")};
    model.setConfig(uncovered);
    model.setRadioDriveCeiling(hl2Drive(100, 5.0));
    report("applet: an uncovered band holds the maximum input; at the radio's full drive it says "
           "the drive is not limited",
           line->text() == QStringLiteral("Drive not limited by this radio: the limit is at or above "
                                          "the radio's full drive")
           && line->toolTip().contains(QStringLiteral("does not cover"))
           && line->toolTip().contains(QStringLiteral("5.00 W")),
           line->text().toStdString() + " | " + line->toolTip().toStdString());
    uncovered.uncoveredBands.clear();
    model.setConfig(uncovered);
    model.setRadioDriveCeiling(hl2Drive(79, kLimit40m));

    PassiveAmpConfig bad = model.config();
    bad.maxInputWatts = 0.0;
    model.setConfig(bad);
    report("applet: invalid figures hold the last valid limit, and say so",
           line->text().startsWith(QStringLiteral("Drive held to 79 %"))
           && line->toolTip().contains(QStringLiteral("last valid limit")), line->toolTip().toStdString());
    bad.maxInputWatts = 5.0;
    model.setConfig(bad);

    // Xiegu XPA125B figures: 5 W maximum input, 13 dB, 100 W: 5.00 W, all of the
    // HL2's 5 W rating, which the radio writes as 100 %.
    PassiveAmpConfig xpa = model.config();
    xpa.maxInputWatts = 5.0;
    xpa.defaultGain = {13.0, PassiveAmpGainSource::Datasheet, QDate()};
    xpa.nominalWatts = 100.0;
    model.setConfig(xpa);
    model.setRadioDriveCeiling(hl2Drive(100, 5.0));
    report("applet: XPA125B figures: 100 % is not called a limit",
           std::fabs(model.driveLimitWattsNow().value_or(-1) - 5.0) < 1e-9
           && line->text().startsWith(QStringLiteral("Drive not limited by this radio"))
           && !line->text().contains(QStringLiteral("limited to"))
           && !line->text().contains(QStringLiteral("held to")),
           line->text().toStdString());
    xpa.defaultGain = c.defaultGain;
    model.setConfig(xpa);
    model.setRadioDriveCeiling(hl2Drive(79, kLimit40m));

    model.setConnectedRadio({QStringLiteral("flex"), QStringLiteral("1234-5678"),
                             QStringLiteral("FLEX-6600")});
    report("applet: another radio connected: not limited, and why",
           line->text() == QStringLiteral("Drive not limited: set up for HL2, not the connected radio")
           && !line->toolTip().isEmpty(), line->text().toStdString());
    model.setConnectedRadio({QStringLiteral("hl2"), QStringLiteral("00:1C:C0:00:00:01"),
                             QStringLiteral("HL2")});

    model.setInLine(false);
    report("applet: bypassed shows no limit line", line->isHidden() || line->text().isEmpty());

    PassiveAmpModel noGain;
    PassiveAmpConfig nc;
    nc.name = QStringLiteral("Test PA");
    nc.limitDrive = true;
    noGain.setConfig(nc);
    noGain.setPresent(true);
    tieToHl2(noGain);
    noGain.setTxFrequencyMhz(7.1);
    PassiveAmpApplet noGainApplet;
    noGainApplet.setModel(&noGain);
    QLabel* noGainLine = label(&noGainApplet, "passiveAmpDriveLimit");
    report("applet: no gain entered: drive not limited, and why",
           noGain.driveCeiling().isEmpty() && noGainLine
           && noGainLine->text() == QStringLiteral("Drive not limited: no gain entered")
           && noGainLine->toolTip().contains(QStringLiteral("enter the gain")),
           noGainLine ? noGainLine->text().toStdString() : std::string());
    noGain.clearSettings();
}

// A radio's name and the amplifier's name come from outside the form; the
// labels that show them render them as typed, never as markup.
void markupNamesArePlain()
{
    PassiveAmpModel model;
    PassiveAmpConfig c;
    c.name = QStringLiteral("<i>Test PA</i>");
    c.defaultGain = {14.0, PassiveAmpGainSource::User, QDate()};
    c.limitDrive = true;
    model.setConfig(c);
    const PassiveAmpRadio marked{QStringLiteral("hl2"), QStringLiteral("00:1C:C0:A2:13:DD"),
                                 QStringLiteral("<b>HL2</b> bench")};
    model.setConnectedRadio(marked);
    model.bindToConnectedRadio();
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    PassiveAmpSettingsWidget form(&model, {});
    QLabel* radio = form.radioLabel();
    report("markup: the name would be taken for rich text (control)",
           Qt::mightBeRichText(radio->text()), radio->text().toStdString());
    report("markup: the form shows the radio's name as plain text",
           radio->textFormat() == Qt::PlainText
           && radio->text().contains(QStringLiteral("<b>HL2</b> bench")),
           radio->text().toStdString());

    PassiveAmpApplet applet;
    applet.setModel(&model);
    model.setConnectedRadio({QStringLiteral("flex"), QStringLiteral("1234"), QStringLiteral("FLEX-6600")});
    bool allPlain = true;
    std::string notPlain;
    for (const char* name : {"passiveAmpName", "passiveAmpOutput", "passiveAmpGain", "passiveAmpDrive",
                             "passiveAmpDriveLimit", "passiveAmpSwr", "passiveAmpWarning"}) {
        QLabel* line = label(&applet, name);
        if (!line || line->textFormat() != Qt::PlainText) {
            allPlain = false;
            notPlain += std::string(name) + " ";
        }
    }
    report("markup: every applet line is plain text", allPlain, notPlain);
    report("markup: the applet shows both names as typed",
           label(&applet, "passiveAmpName")->text().contains(QStringLiteral("<i>Test PA</i>"))
           && label(&applet, "passiveAmpOutput")->text().contains(QStringLiteral("<b>HL2</b> bench")),
           label(&applet, "passiveAmpOutput")->text().toStdString());
    model.clearSettings();
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("passive-amp-gui"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    // Standalone widget tests bypass main.cpp's bundled-font registration.
    // Without an installed font every glyph is an empty box, and the EST
    // label's size and contrast checks measure boxes, not text.
    for (const char* font : {":/fonts/Inter-Regular.ttf", ":/fonts/Inter-Bold.ttf"}) {
        report((std::string("setup: bundled font loads: ") + font).c_str(),
               QFontDatabase::addApplicationFont(QString::fromLatin1(font)) >= 0);
    }
    report("setup: the application font has glyphs",
           QFontMetrics(QApplication::font()).inFontUcs4(U'A'));
    AppSettings::instance().load();
    QAccessible::installUpdateHandler(recordAccessibility);

    settingsForm();
    presetName();
    radioBindingForm();
    noGainForm();
    formText();
    meterScale();
    routing();
    applet();
    meters();
    measureForm();
    driveLimitUi();
    markupNamesArePlain();
    multiScaleMeters();

    std::printf("\n%s (%d failed)\n", g_failed == 0 ? "ALL PASSED" : "FAILED", g_failed);
    return g_failed == 0 ? 0 : 1;
}
