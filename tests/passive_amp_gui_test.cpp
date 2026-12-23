// Passive amplifier (no data link) on screen: the Peripherals form (a preset
// fills it, an edited figure makes it Manual configuration, an edited gain is the user's),
// the Amplifiers applet (estimate, gain provenance, warnings, in-line toggle,
// accessible names that follow the text), and the shared TX meters marking
// power as estimated and SWR as the amplifier input's. Offscreen, no radio.
//
// Run:  QT_QPA_PLATFORM=offscreen ./build/passive_amp_gui_test

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/CrossNeedleMeterWidget.h"
#include "gui/PassiveAmpApplet.h"
#include "gui/PassiveAmpSettingsWidget.h"
#include "gui/SMeterWidget.h"
#include "models/PassiveAmpModel.h"

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QImage>
#include <QLabel>
#include <QPushButton>

#include <cmath>
#include <cstdio>
#include <string>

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

void applet()
{
    PassiveAmpModel model;
    PassiveAmpConfig c;
    c.name = QStringLiteral("Test PA");
    c.defaultGain = {14.0, PassiveAmpGainSource::Datasheet, QDate()};
    model.setConfig(c);
    model.setPresent(true);
    model.setTxFrequencyMhz(7.1);
    model.setRadioForward(4.0, 1.3, true);

    PassiveAmpApplet applet;
    applet.setModel(&model);
    QLabel* output = label(&applet, "passiveAmpOutput");
    report("applet: output is a plain number",
           output->text() == QStringLiteral("Output 100 W"), output->text().toStdString());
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
    report("applet: SWR is plain, the amplifier input in the tooltip",
           swr->text() == QStringLiteral("SWR 1.30")
           && swr->toolTip().contains(QStringLiteral("amplifier input"))
           && swr->accessibleDescription() == swr->toolTip(), swr->text().toStdString());

    g_nameChanged.clear();
    model.setRadioForward(6.0, 1.3, true);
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

    model.setMeasuredOutput(88.0);
    report("applet: a fresh measurement reads plain, measured in the tooltip",
           output->text() == QStringLiteral("Output 88 W")
           && output->toolTip().startsWith(QStringLiteral("Measured"))
           && output->accessibleDescription() == output->toolTip(), output->text().toStdString());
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
    report("S-meter: power marked as estimated, off the face",
           sMeter.accessibleValueText().contains(QStringLiteral("estimated amplifier output"))
           && sMeter.toolTip().contains(QStringLiteral("not measured"))
           && sMeter.accessibleDescription() == sMeter.toolTip());
    report("S-meter: the painted reading is unchanged by the mark",
           sMeter.grab().toImage() == plain);
    sMeter.setTxMode(QStringLiteral("SWR"));
    const QImage swrMarked = sMeter.grab().toImage();
    sMeter.setTxPowerQualifier(TxPowerQualifier::None);
    const bool swrPlain = sMeter.grab().toImage() == swrMarked;
    sMeter.setTxPowerQualifier(TxPowerQualifier::Estimated);
    sMeter.setTxMode(QStringLiteral("Power"));
    report("S-meter: the painted SWR reading is unchanged by the mark", swrPlain);
    sMeter.setTxMode(QStringLiteral("SWR"));
    report("S-meter: SWR marked as amplifier input",
           sMeter.accessibleValueText().contains(QStringLiteral("SWR at amplifier input")));
    sMeter.setTxMode(QStringLiteral("Power"));
    sMeter.setTxPowerQualifier(TxPowerQualifier::Measured);
    report("S-meter: power marked as measured",
           sMeter.accessibleValueText().contains(QStringLiteral("measured amplifier output")));
    sMeter.setTxPowerQualifier(TxPowerQualifier::None);
    report("S-meter: mark cleared with the source",
           sMeter.accessibleValueText() == QStringLiteral("Transmit power, 100 watts")
           && sMeter.toolTip().isEmpty() && sMeter.accessibleDescription().isEmpty());

    CrossNeedleMeterWidget cross;
    cross.setTransmitting(true);
    cross.setTxPowerQualifier(TxPowerQualifier::Estimated);
    report("cross-needle: forward marked as estimated output, SWR at input",
           cross.accessibleValueText().contains(QStringLiteral("estimated amplifier output"))
           && cross.accessibleValueText().contains(QStringLiteral("SWR at amplifier input"))
           && cross.toolTip().contains(QStringLiteral("not measured"))
           && cross.accessibleDescription() == cross.toolTip());
    cross.setTxPowerQualifier(TxPowerQualifier::None);
    report("cross-needle: mark cleared",
           !cross.accessibleValueText().contains(QStringLiteral("amplifier")) && cross.toolTip().isEmpty());
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("passive-amp-gui"));
    if (!profile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    QAccessible::installUpdateHandler(recordAccessibility);

    settingsForm();
    applet();
    meters();

    std::printf("\n%s (%d failed)\n", g_failed == 0 ? "ALL PASSED" : "FAILED", g_failed);
    return g_failed == 0 ? 0 : 1;
}
