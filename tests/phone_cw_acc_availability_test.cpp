// +ACC is Unavailable -- dimmed, with its reason announced -- on a radio whose
// transmit inputs this client cannot select.
//
// +ACC mixes a Flex rear ACCESSORY connector in with the selected input, and
// sends `mic acc`, Flex wire text a radio without a command plane drops. On a
// Hermes-Lite 2 the source combo beside it already collapses to PC
// (hasSelectableMicInputs=false), but +ACC stayed live: it toggled, lit green
// and stayed lit while nothing reached the radio.
//
// The three-state doctrine (theme-style-guide.md "Three-state controls"): an
// unavailable control is dimmed and its reason reaches a screen reader through
// accessibleDescription, not a tooltip alone. Pinned here:
//   * selectable=false: disabled, unchecked, reason in accessibleDescription
//     and tooltip, and no `mic acc` command on the way;
//   * a model refresh reporting mic_acc=1 does not re-light it while dimmed;
//   * selectable=true: live again with its original description.
//
// Not yet mutation-checked. The mutation to run before a PR: removing
// setEnabled(selectable) fails "dimmed"; removing the accessibleDescription
// write fails "reason is announced".

#include "TestSettingsProfile.h"
#include "gui/PhoneCwApplet.h"
#include "models/TransmitModel.h"
#include "core/backends/TransmitDelta.h"

#include <QApplication>
#include <QComboBox>
#include <QPushButton>
#include <QSignalSpy>

#include <cstdio>

using namespace AetherSDR;

static int g_failures = 0;
static void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
    if (!ok) ++g_failures;
}

static QPushButton* accButton(PhoneCwApplet& applet)
{
    for (QPushButton* b : applet.findChildren<QPushButton*>()) {
        if (b->accessibleName() == QLatin1String("Accessory mic input"))
            return b;
    }
    return nullptr;
}

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("phone-cw-acc-availability-test"));
    QApplication app(argc, argv);

    TransmitModel model;
    PhoneCwApplet applet;
    applet.setTransmitModel(&model);
    QPushButton* acc = accButton(applet);
    check(acc != nullptr, "+ACC is discoverable by accessibleName");
    if (!acc) return 1;

    const QString liveDescription = acc->accessibleDescription();
    check(acc->isEnabled(), "precondition: +ACC is live before any radio says otherwise");

    // Light it first, as an operator on a Flex would have, then connect a
    // radio that cannot select inputs.
    acc->setChecked(true);
    QSignalSpy commands(&model, &TransmitModel::controlRequested);
    applet.setSelectableMicInputs(false);

    check(!acc->isEnabled(), "no selectable inputs -> +ACC is dimmed");
    check(!acc->isChecked(), "and not left lit");
    check(acc->accessibleDescription().startsWith(QLatin1String("Unavailable:")),
          "the reason is announced through accessibleDescription");
    check(acc->toolTip() == acc->accessibleDescription(),
          "tooltip and accessibleDescription carry the same reason");
    check(commands.count() == 0,
          "dimming sends nothing -- no `mic acc 0` on a radio that drops it");

    // The invariant is HELD, not only asserted at the gate: a model refresh
    // carrying mic_acc=1 must not re-light the dimmed button.
    {
        TransmitDelta d;
        d.micAcc = true;
        model.applyChanges(d);
    }
    check(model.micAcc(), "precondition: the model now reports +ACC on");
    check(!acc->isChecked(), "a model refresh does not re-light the dimmed +ACC");
    check(commands.count() == 0, "and the refresh sends nothing either");

    applet.setSelectableMicInputs(true);
    check(acc->isEnabled(), "selectable inputs -> +ACC is live again");
    check(acc->accessibleDescription() == liveDescription,
          "and its own description is restored");

    // A host-modulated radio with its own declared inputs (an HL2 with the
    // AK4951 codec, #7869): exactly PC and MIC, live, and +ACC still dimmed.
    QComboBox* source = nullptr;
    for (QComboBox* c : applet.findChildren<QComboBox*>()) {
        if (c->accessibleName() == QLatin1String("Microphone source"))
            source = c;
    }
    check(source != nullptr, "the source combo is discoverable by accessibleName");
    if (!source) return 1;
    model.setHostModulation(true);
    applet.setSelectableMicInputs(true, {QStringLiteral("PC"), QStringLiteral("MIC")});
    QStringList items;
    for (int i = 0; i < source->count(); ++i)
        items << source->itemText(i);
    check(items == (QStringList{QStringLiteral("PC"), QStringLiteral("MIC")}),
          "declared inputs: exactly PC and MIC, no Flex connectors");
    check(source->isEnabled() && source->currentText() == QLatin1String("PC"),
          "declared inputs: the combo is live and shows the model's PC");
    check(!acc->isEnabled()
              && acc->accessibleDescription().startsWith(QLatin1String("Unavailable:")),
          "declared inputs: +ACC stays dimmed with its reason");
    commands.clear();
    source->setCurrentIndex(source->findText(QStringLiteral("MIC")));
    check(model.micSelection() == QLatin1String("MIC") && commands.count() == 1,
          "choosing MIC is an operator intent that reaches the model");
    emit model.hostModulationChanged(true);
    check(source->count() == 2 && source->isEnabled()
              && source->currentText() == QLatin1String("MIC"),
          "a host-modulation edge does not collapse declared inputs to PC");
    applet.setSelectableMicInputs(false);
    check(source->count() == 1 && !source->isEnabled()
              && model.micSelection() == QLatin1String("PC"),
          "inputs withdrawn: PC only, dimmed, and the model is told PC");

    std::printf("phone_cw_acc_availability_test: %s\n", g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}
