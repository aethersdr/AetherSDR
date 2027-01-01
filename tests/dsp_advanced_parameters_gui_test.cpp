#include "FlexStatusTestSupport.h"
#include "FlexSliceStatusTestSupport.h"
// Production widgets, bridge dispatcher and Flex command sink; no firmware peer.
#include "TestSettingsProfile.h"
#include "core/AutomationServer.h"
#include "core/backends/SessionCommandGuard.h"
#include "core/backends/flex/FlexBackend.h"
#include "core/backends/flex/FlexCommandSession.h"
#include "gui/VfoWidget.h"
#include "gui/DspAdvancedControls.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QApplication>
#include <QComboBox>
#include <QJsonDocument>
#include <QLabel>
#include <QMetaObject>
#include <QMap>
#include <QStringList>
#include <QPushButton>
#include <QPointer>
#include <QSignalBlocker>
#include <QSignalSpy>
#include <QSlider>
#include <QPoint>
#include <QSpinBox>
#include <QTabBar>
#include <QTimer>
#include <QLayout>
#include <QTest>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace AetherSDR {
class AutomationServerTestAccess {
public:
    static QJsonObject request(AutomationServer& server, const QJsonObject& request)
    { return server.handleLine(QJsonDocument(request).toJson(QJsonDocument::Compact), nullptr); }
};
class RadioModelSliceLifecycleTestAccess {
public:
    static void startCommands(RadioModel& radio)
    {
        radio.m_sessionCommands = SessionCommandGuard::create();
    }
    static void identity(RadioModel& radio, const QString& model, const QString& version)
    { radio.m_model = model; radio.m_version = version; emit radio.infoChanged(); }
    static void own(RadioModel& radio, bool owned)
    {
        if (owned) { radio.m_ownedSliceIds.insert(0); } else { radio.m_ownedSliceIds.remove(0); }
        emit radio.slotOccupancyChanged(0);
    }
    static void license(RadioModel& radio, const QString& enabled)
    {
        FlexSetupStatusTestPeer::deliver(radio, QStringLiteral("license feature"), {{"name", "noise_reduction"},
            {"enabled", enabled}, {"reason", "LICENSE_FILE"}});
    }
    static void forgetLicense(RadioModel& radio)
    { radio.clearLicenseState(); emit radio.infoChanged(); }
    static void retire(RadioModel& radio)
    { radio.m_intentionalDisconnect = true; radio.onDisconnected(); }
    static void reclaim(RadioModel& radio)
    {
        radio.stageSessionModelsForReconnect();
        FlexStatusTestPeer::beginSession(radio);
        startCommands(radio);
        identity(radio, "FLEX-8600", "4.3.16.42034");
        own(radio, true);
        FlexBackend* previous = radio.m_flexBackend;
        radio.m_flexBackend = qobject_cast<FlexBackend*>(radio.backend());
        applyFlexSliceStatus(radio, 0, {{"in_use", "1"}, {"RF_frequency", "14.2"}, {"mode", "USB"}}, false);
        radio.m_flexBackend = previous;
    }
};
}
using namespace AetherSDR;
namespace {
int failures = 0;
void check(bool ok, const char* message)
{ std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", message); failures += !ok; }
class ConnectedFlex final : public FlexBackend {
public:
    mutable int capabilityQueries{0};
    // Flex declares no receive DSP record; a test adds one to restrict a level.
    std::optional<ReceiveDspControl> receiveDsp;
    RadioCapabilities capabilities() const override
    {
        ++capabilityQueries;
        RadioCapabilities caps = FlexBackend::capabilities();
        if (receiveDsp) {
            caps.receiveDspControl = receiveDsp;
        }
        if (!declaresNoiseFilters) { caps.radioNoiseFilterControl.reset(); }
        return caps;
    }
    bool connected{true};
    bool declaresNoiseFilters{true};
    bool isConnected() const override { return connected; }
};
const QMap<QString, QString> kStatus = {
    {"nr_delay", "25"}, {"nr_wlen", "256"}, {"nr_isdft_mode", "half"}, {"nr_adapt_mode", "auto"},
    {"anf_delay", "25"}, {"anf_wlen", "256"}, {"anf_isdft_mode", "half"}, {"anf_adapt_mode", "auto"},
    {"nrl_delay", "16"}, {"nrl_filter_size", "128"}, {"nrl_leakage_level", "50"},
    {"anfl_delay", "16"}, {"anfl_filter_size", "128"}, {"anfl_leakage_level", "0"},
    {"anft_min_db", "-110"}, {"anft_tone_db_diff", "12"}, {"nrf_wlen", "2048"}};
struct Fixture {
    RadioModel radio;
    ConnectedFlex* backend;
    QStringList commands;
    QStringList readbacks;
    QStringList traffic;
    std::vector<FlexBackend::CommandReply> replies;
    VfoWidget vfo;
    AutomationServer bridge;
    explicit Fixture(bool openPanel = true)
    {
        auto owned = std::make_unique<ConnectedFlex>(); backend = owned.get();
        radio.setBackendForTest(std::move(owned), "flex");
        RadioModelSliceLifecycleTestAccess::startCommands(radio);
        backend->setModelProvider([this] { return radio.model(); });
        backend->setFirmwareVersionProvider([this] { return radio.softwareVersion(); });
        backend->setDspResetLicenseProvider([this]() -> std::optional<bool> {
            const LicenseFeatureState feature = radio.licenseFeature("noise_reduction");
            return feature.seen ? std::optional(feature.enabled) : std::nullopt;
        });
        backend->setSliceCommandSinkForTest([this](const QString& command) { commands.append(command); traffic.append(command); });
        backend->setSetupCommandSinkForTest([this](const QString& command, const RadioSetupCompletion&) {
            traffic.append(command);
            (command == QStringLiteral("sub slice all") ? readbacks : commands).append(command);
            return true;
        });
        installAnsweredWriter();
        RadioModelSliceLifecycleTestAccess::identity(radio, "FLEX-8600", "4.3.16.42034");
        publishFlexSliceStatus(*backend, 0, {{"pan", "0x40000000"}, {"mode", "USB"}, {"in_use", "1"}});
        RadioModelSliceLifecycleTestAccess::own(radio, true);
        RadioModelSliceLifecycleTestAccess::license(radio, "1");
        publishFlexSliceStatus(*backend, 0, kStatus);
        vfo.setRadioModel(&radio); vfo.setSlice(slice());
        bridge.setRadioModel(&radio);
        commands.clear(); readbacks.clear(); traffic.clear();
        if (openPanel) {
            launcher()->click();
        }
    }
    void installAnsweredWriter(const std::function<void()>& changed = {})
    {
        backend->setCommandSinkForTest(std::function<bool(const QString&, FlexBackend::CommandReply)>(
            [this, changed](const QString& command, FlexBackend::CommandReply reply) {
                traffic.append(command);
                if (command == QStringLiteral("sub slice all")) { readbacks.append(command); }
                else { commands.append(command); if (reply) { replies.push_back(std::move(reply)); } }
                if (changed) { changed(); }
                return true;
            }));
    }
    void acknowledge(int code = 0)
    {
        if (replies.empty()) { return; }
        FlexBackend::CommandReply reply = std::move(replies.front());
        replies.erase(replies.begin());
        reply(code, {});
        QApplication::processEvents();
    }
    SliceModel* slice() { return radio.slice(0); }
    QPushButton* launcher() { return vfo.findChild<QPushButton*>("advancedDspButton"); }
    DspAdvancedControls* panel() { return vfo.findChild<DspAdvancedControls*>(); }
    QTabBar* algorithm() { return vfo.findChild<QTabBar*>("advancedDspAlgorithm"); }
    QWidget* editor(DspParameter parameter)
    { return vfo.findChild<QWidget*>(QString::fromLatin1(dspParameterSpec(parameter)->id) + "Editor"); }
    QPushButton* apply(DspParameter parameter)
    { return vfo.findChild<QPushButton*>(QString::fromLatin1(dspParameterSpec(parameter)->id) + "Apply"); }
    void choose(DspParameter parameter)
    {
        for (int i = 0; i < algorithm()->count(); ++i) {
            if (algorithm()->tabData(i).toInt() == static_cast<int>(dspParameterSpec(parameter)->algorithm)) {
                algorithm()->setCurrentIndex(i);
                return;
            }
        }
    }
    void edit(DspParameter parameter, int value)
    {
        choose(parameter);
        if (auto* spin = qobject_cast<QSpinBox*>(editor(parameter))) { spin->setValue(value); }
        else if (auto* combo = qobject_cast<QComboBox*>(editor(parameter))) {
            combo->setCurrentIndex(combo->findData(value));
        }
    }
    QJsonObject invoke(const QString& target, const QString& action, const QJsonValue& value = {})
    {
        const QJsonObject result = AutomationServerTestAccess::request(bridge,
            {{"cmd", "invoke"}, {"target", target}, {"action", action}, {"value", value}});
        if (result.value("deferred").toBool()) { QTest::qWait(1); }
        return result;
    }
    QJsonObject snapshot()
    { return AutomationServerTestAccess::request(bridge, {{"cmd", "get"}, {"model", "slice"}, {"selector", "0"}}); }
};
void deliberateOneFieldAndReadback()
{
    Fixture f;
    check(f.commands.isEmpty(), "constructing and binding advanced controls sends nothing");
    check(f.slice()->dspParameters().size() == 17, "all 17 published advanced observations reach the model");
    f.vfo.show();
    for (QPushButton* button : f.vfo.findChildren<QPushButton*>()) {
        if (button->text() == "DSP") { button->click(); break; }
    }
    const QJsonObject before = f.snapshot();
    check(before.value("ok").toBool() && before.value("slice").toObject().value("advancedDsp").toObject().value("nrDelay").toInt() == 25,
        "production bridge reads confirmed advanced parameters");
    check(f.invoke("nrDelayEditor", "setValue", 26).value("ok").toBool() && f.commands.isEmpty(),
        "bridge edit alone sends no command");
    check(f.invoke("nrDelayApply", "click").value("ok").toBool()
        && f.commands == QStringList{"slice set 0 nr_delay=26"}, "Apply requests only the selected field once");
    check(f.slice()->dspParameter(DspParameter::NrDelay) == 25
        && f.panel()->findChild<QLabel*>("nrDelayConfirmed")->text() == "25"
        && qobject_cast<QSpinBox*>(f.editor(DspParameter::NrDelay))->value() == 26
        && !f.apply(DspParameter::NrDelay)->isEnabled(),
        "pending requested value is separate from the confirmed value and cannot be sent twice");
    f.acknowledge();
    check(f.readbacks == QStringList{"sub slice all"} && f.commands.size() == 1
        && f.slice()->dspParameter(DspParameter::NrDelay) == 25,
        "successful reply requests one readback without claiming a confirmed value");
    publishFlexSliceStatus(*f.backend, 0, {{"nr_delay", "26"}});
    check(f.slice()->dspParameter(DspParameter::NrDelay) == 26
        && qobject_cast<QSpinBox*>(f.editor(DspParameter::NrDelay))->value() == 26
        && f.commands.size() == 1, "separate status converges model and editor without feedback");
    f.commands.clear();
    for (const DspParameterSpec& spec : dspParameterSpecs()) {
        f.choose(spec.parameter);
        const int current = *f.slice()->dspParameter(spec.parameter);
        const int next = !spec.choices.isEmpty() ? (current + 1) % spec.choices.size()
            : spec.powerOfTwo ? (current == spec.minimum ? spec.minimum * 2 : spec.minimum)
            : current == spec.maximum ? spec.minimum : current + 1;
        f.edit(spec.parameter, next);
        check(f.apply(spec.parameter)->isEnabled() && f.commands.isEmpty(), "every algorithm offers an explicit one-field Apply");
        f.apply(spec.parameter)->click();
        check(f.commands.size() == 1 && f.slice()->dspParameter(spec.parameter) == current,
            "all parameter editors preserve confirmed observations while requesting");
        f.commands.clear();
    }
}
void profileResetAndStaleEdits()
{
    Fixture f;
    using P = DspParameter;
    f.edit(P::NrDelay, 26);
    QTest::mousePress(f.apply(P::NrDelay), Qt::LeftButton);
    publishFlexSliceStatus(*f.backend, 0, {{"nr_delay", "25"}});
    QTest::mouseRelease(f.apply(P::NrDelay), Qt::LeftButton);
    check(f.commands.isEmpty() && f.apply(P::NrDelay)->isEnabled()
        && qobject_cast<QSpinBox*>(f.editor(P::NrDelay))->value() == 26,
        "a same-value report during a held Apply cancels the click and keeps the draft");
    {
        Fixture held;
        held.edit(P::NrWindow, 128);
        QTest::mousePress(held.apply(P::NrWindow), Qt::LeftButton);
        publishFlexSliceStatus(*held.backend, 0, kStatus);
        QTest::mouseRelease(held.apply(P::NrWindow), Qt::LeftButton);
        check(held.commands.isEmpty(), "the held click a full replay lands on sends nothing");
        held.apply(P::NrWindow)->click();
        check(held.commands == QStringList{"slice set 0 nr_wlen=128"}, "a second press sends the kept draft");
    }
    f.edit(P::NrDelay, 25);
    f.edit(P::NrDelay, 26);
    QMetaObject::invokeMethod(f.apply(P::NrDelay), "pressed", Qt::DirectConnection);
    RadioModelSliceLifecycleTestAccess::license(f.radio, "0");
    QMetaObject::invokeMethod(f.apply(P::NrDelay), "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    check(f.commands.isEmpty() && !f.editor(P::NrDelay)->isEnabled()
        && !f.editor(P::NrDelay)->accessibleDescription().isEmpty(), "license denial clears drafts and states an accessible reason");
    RadioModelSliceLifecycleTestAccess::license(f.radio, "1");
    f.apply(P::NrDelay)->click();
    check(f.commands.isEmpty(), "renewed entitlement does not replay a discarded edit");
    f.edit(P::NrDelay, 26);
    QMetaObject::invokeMethod(f.apply(P::NrDelay), "pressed", Qt::DirectConnection);
    f.vfo.setSlice(nullptr); f.vfo.setSlice(f.slice());
    QMetaObject::invokeMethod(f.apply(P::NrDelay), "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    check(f.commands.isEmpty(), "slice rebind discards a pressed intent even for the same object");
    f.edit(P::NrDelay, 26);
    QMetaObject::invokeMethod(f.apply(P::NrDelay), "pressed", Qt::DirectConnection);
    f.vfo.setRadioModel(nullptr); f.vfo.setRadioModel(&f.radio);
    QMetaObject::invokeMethod(f.apply(P::NrDelay), "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    check(f.commands.isEmpty(), "radio context rebind discards a pressed intent");
    f.edit(P::NrDelay, 26);
    QMetaObject::invokeMethod(f.apply(P::NrDelay), "pressed", Qt::DirectConnection);
    RadioModelSliceLifecycleTestAccess::retire(f.radio);
    RadioModelSliceLifecycleTestAccess::reclaim(f.radio);
    RadioModelSliceLifecycleTestAccess::license(f.radio, "1");
    publishFlexSliceStatus(*f.backend, 0, kStatus);
    QMetaObject::invokeMethod(f.apply(P::NrDelay), "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    check(f.commands.isEmpty(), "session reclaim cannot revive an old press");
    f.edit(P::NrDelay, 27); f.apply(P::NrDelay)->click();
    check(f.commands == QStringList{"slice set 0 nr_delay=27"}, "fresh deliberate edit works after session reclaim");
    f.commands.clear();
    publishFlexSliceStatus(*f.backend, 0, {{"nr_delay", "41"}, {"anft_min_db", "-120"}, {"anft_tone_db_diff", "14"}});
    check(f.slice()->dspParameter(P::NrDelay) == 41 && f.slice()->dspParameter(P::AnftMinDb) == -120
        && f.commands.isEmpty(), "profile/reset reported values update independently without commands");
}
void visibilityMalformedSelectionAndKeyboard()
{
    Fixture f;
    using P = DspParameter;
    f.edit(P::NrWindow, 128);
    auto* combo = qobject_cast<QComboBox*>(f.editor(P::NrWindow));
    combo->setCurrentIndex(-1);
    f.apply(P::NrWindow)->click();
    check(f.commands.isEmpty(), "clearing a parameter choice cancels the pending edit");
    RadioModelSliceLifecycleTestAccess::identity(f.radio, "FLEX-6700", "4.3.16.42034");
    check(f.algorithm()->tabText(2) == "NRF" && !f.algorithm()->isTabEnabled(2)
        && f.algorithm()->accessibleTabName(2).contains("model", Qt::CaseInsensitive)
        && !f.editor(P::NrfWindow)->isEnabled()
        && f.editor(P::NrfWindow)->accessibleDescription().contains("model", Qt::CaseInsensitive),
        "6700 shows the unavailable NRF tab with an accessible hardware reason");
    f.choose(P::NrDelay);
    check(f.editor(P::NrDelay)->isEnabled(), "6700 retains entitled advanced NR controls");
    f.vfo.resize(260, 700); f.vfo.show();
    for (QPushButton* button : f.vfo.findChildren<QPushButton*>()) {
        if (button->text() == "DSP") { button->click(); break; }
    }
    auto* spin = qobject_cast<QSpinBox*>(f.editor(P::NrDelay));
    spin->setFocus();
    QTest::keyClick(spin, Qt::Key_Up);
    check(f.commands.isEmpty() && f.apply(P::NrDelay)->isEnabled(), "keyboard adjustment also waits for Apply");
    QTest::keyClick(f.apply(P::NrDelay), Qt::Key_Space);
    check(f.commands.size() == 1, "keyboard activation applies one explicit edit");
    f.commands.clear();
    RadioModelSliceLifecycleTestAccess::identity(f.radio, "FLEX-6700", "4.2.20.41343");
    check(!f.editor(P::NrDelay)->isEnabled() && !f.apply(P::NrDelay)->isEnabled(),
        "legacy firmware advanced editing stays disabled; no numeric enum mapping is invented");
    f.vfo.hide();
}
void lifetimeAndDynamicLayout()
{
    DspAdvancedControls surviving;
    auto radio = std::make_unique<RadioModel>();
    surviving.setContext(radio.get(), nullptr);
    radio.reset();
    check(!surviving.findChild<QSpinBox*>("nrDelayEditor")->isEnabled(),
        "parameter editor survives radio destruction with a retired availability registry");
    surviving.setContext(nullptr, nullptr);
    Fixture f(false);
    f.vfo.show();
    for (QPushButton* button : f.vfo.findChildren<QPushButton*>()) {
        if (button->text() == "DSP") {
            button->click();
            break;
        }
    }
    QApplication::processEvents();
    const QSize compact = f.vfo.size();
    check(f.launcher()->isVisible() && !f.panel(), "the VFO creates the panel only when requested");
    f.launcher()->click();
    QPointer<DspAdvancedControls> panel = f.panel();
    f.launcher()->click();
    check(panel && panel->isWindow() && panel->isVisible() && !panel->isModal()
        && f.vfo.findChildren<DspAdvancedControls*>().size() == 1
        && f.algorithm()->currentIndex() == 0 && f.algorithm()->count() == 6 && f.traffic.isEmpty(),
        "the launcher reuses one non-modal window, initially on NR, without radio traffic");
    publishFlexSliceStatus(*f.backend, 0, {{"RF_frequency", "14.225000"}, {"index_letter", "A"}});
    auto* heading = panel->findChild<QLabel*>("advancedDspSlice");
    check(heading->text().contains("Slice A") && heading->text().contains("14.225.000 MHz")
        && heading->text().contains("USB") && panel->windowTitle().contains(heading->text()),
        "the heading and window title group MHz, kHz and Hz like the VFO");
    publishFlexSliceStatus(*f.backend, 0, {{"RF_frequency", "7.003007"}});
    check(heading->text().contains("7.003.007 MHz") && panel->windowTitle().contains(heading->text()),
        "retuning keeps the leading zeroes in both three-digit groups");
    RadioModelSliceLifecycleTestAccess::license(f.radio, "0");
    QApplication::processEvents();
    check(!f.launcher()->isEnabled() && f.launcher()->accessibleDescription().contains("entitlement")
        && f.launcher()->isVisible() && !f.editor(DspParameter::NrDelay)->isEnabled()
        && f.vfo.size() == compact, "loss of entitlement dims the launcher without resizing the VFO");
    RadioModelSliceLifecycleTestAccess::license(f.radio, "1");
    check(f.launcher()->isEnabled() && f.editor(DspParameter::NrDelay)->isEnabled()
        && f.vfo.size() == compact, "eligibility restores the editor without resizing the VFO");
    f.edit(DspParameter::NrDelay, 30);
    QTest::keyClick(panel, Qt::Key_Escape);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(!panel && f.traffic.isEmpty(), "Escape closes and releases the window without applying a draft");
    f.launcher()->click();
    check(f.panel() && !f.apply(DspParameter::NrDelay)->isEnabled(), "reopening starts from radio observations");
}

void independentDraftsAndKeyboard()
{
    using P = DspParameter;
    Fixture f;
    auto* spin = qobject_cast<QSpinBox*>(f.editor(P::NrDelay));
    auto* window = qobject_cast<QComboBox*>(f.editor(P::NrWindow));
    auto* apply = f.apply(P::NrDelay);
    check(window->accessibleDescription().contains("powers of two", Qt::CaseInsensitive)
        && f.editor(P::NrIsdft)->accessibleDescription().contains("One, Half, Zero"),
        "refresh retains the real choices and power-of-two rule");
    f.edit(P::NrWindow, 128);
    spin->setFocus();
    spin->selectAll();
    QTest::keyClicks(spin, "26");
    check(spin->value() == 26 && apply->isEnabled() && f.traffic.isEmpty(),
        "valid typing enables Apply without Enter, focus loss or radio writes");
    auto* notice = f.panel()->findChild<QLabel*>("advancedDspNotice");
    check(spin->property("unsent").toBool() && window->property("unsent").toBool()
        && !f.editor(P::NrIsdft)->property("unsent").toBool() && notice->text() == "2 unsent edits",
        "the status strip counts only highlighted unsent values");
    QTest::mouseClick(apply, Qt::LeftButton);
    check(!spin->property("unsent").toBool() && window->property("unsent").toBool()
        && notice->text() == "1 unsent edit", "a pending request is no longer marked as an unsent edit");
    check(f.commands == QStringList{"slice set 0 nr_delay=26"} && f.apply(P::NrWindow)->isEnabled()
        && window->currentData().toInt() == 128, "clicking Apply commits only the typed field");
    f.acknowledge();
    auto echo = kStatus;
    echo["nr_delay"] = "26";
    publishFlexSliceStatus(*f.backend, 0, echo);
    check(window->currentData().toInt() == 128 && f.apply(P::NrWindow)->isEnabled()
        && f.panel()->findChild<QLabel*>("nrWindowConfirmed")->text() == "256"
        && f.panel()->findChild<QLabel*>("nrDelayConfirmed")->text() == "26",
        "full readback confirms Delay and preserves a Window draft whose base is unchanged");
    f.edit(P::AnfDelay, 29);
    auto* discard = f.panel()->findChild<QPushButton*>("advancedDspDiscard");
    discard->click();
    check(!f.apply(P::AnfDelay)->isEnabled() && f.commands.size() == 1,
        "Discard clears only the current tab and never sends a command");
    f.choose(P::NrWindow);
    check(f.apply(P::NrWindow)->isEnabled(), "tab changes preserve unsent work on the other tab");
    publishFlexSliceStatus(*f.backend, 0, {{"nr_wlen", "64"}});
    check(!window->property("unsent").toBool() && notice->text() == "No unsent edits",
        "a new radio value clears the last unsent highlight and count");
    check(!f.apply(P::NrWindow)->isEnabled() && window->currentData().toInt() == 64,
        "a changed radio value invalidates the matching draft");
    f.edit(P::NrDelay, 28);
    auto* reset = f.panel()->findChild<QPushButton*>("advancedDspReset");
    QMetaObject::invokeMethod(reset, "pressed", Qt::DirectConnection);
    f.choose(P::NrlDelay);
    QMetaObject::invokeMethod(reset, "clicked", Qt::DirectConnection, Q_ARG(bool, false));
    check(f.commands.size() == 1 && reset->text() == "Reset NRL", "a tab switch cancels an armed reset");
    reset->click();
    f.acknowledge();
    check(f.commands.size() == 2 && f.commands.last() == "slice reset 0 dsp_param=lms_nr"
        && f.apply(P::NrDelay)->isEnabled(), "reset targets only the selected tab and preserves other drafts");
}

void incompleteNumbersAndCancelledPress()
{
    using P = DspParameter;
    for (const P field : {P::NrDelay, P::AnftMinDb}) {
        Fixture f;
        f.choose(field);
        auto* spin = qobject_cast<QSpinBox*>(f.editor(field));
        auto* apply = f.apply(field);
        spin->setFocus();
        spin->selectAll();
        const QString value = field == P::NrDelay ? "26" : "-120";
        QTest::keyClicks(spin, value);
        check(apply->isEnabled(), "valid numeric input creates a draft");
        spin->selectAll();
        QTest::keyClick(spin, Qt::Key_Backspace);
        if (field == P::AnftMinDb) {
            QTest::keyClicks(spin, "-1");
        }
        check(!spin->hasAcceptableInput() && !apply->isEnabled(),
              "blank or partial input disables Apply before focus loss");
        QTest::mouseClick(apply, Qt::LeftButton);
        check(f.traffic.isEmpty(), "invalid text never sends the last valid number");
        spin->selectAll();
        QTest::keyClicks(spin, value);
        check(spin->hasAcceptableInput() && apply->isEnabled(), "retyping restores a valid draft");
    }

    Fixture f;
    auto* apply = f.apply(P::NrDelay);
    f.edit(P::NrDelay, 26);
    QTest::mousePress(apply, Qt::LeftButton);
    QTest::mouseRelease(apply, Qt::LeftButton, {}, QPoint(-20, -20));
    publishFlexSliceStatus(*f.backend, 0, {{"nr_delay", "25"}});
    check(f.traffic.isEmpty() && apply->isEnabled()
        && qobject_cast<QSpinBox*>(f.editor(P::NrDelay))->value() == 26,
        "releasing outside Apply preserves the draft through an unchanged report");

    QTest::mousePress(apply, Qt::LeftButton);
    {
        // Advance the observation before the editor receives its refresh.
        const QSignalBlocker hold(f.slice());
        publishFlexSliceStatus(*f.backend, 0, {{"nr_delay", "41"}});
    }
    QTest::mouseRelease(apply, Qt::LeftButton);
    check(f.slice()->dspParameter(P::NrDelay) == 41 && f.traffic.isEmpty(),
          "Apply rechecks the press even without a presentation refresh");
}

void resetOutcomes()
{
    using Session = FlexCommandSession;
    using P = DspParameter;
    enum class Outcome { QueueRefused, NotWritten, Rejected, Accepted };
    for (const Outcome outcome : {Outcome::QueueRefused, Outcome::NotWritten, Outcome::Rejected, Outcome::Accepted}) {
        Session session;
        session.begin(1);
        Fixture f;
        f.backend->setCommandSessionForTest(&session);
        std::optional<Session::Write> queued;
        session.setWriter([&](const Session::Write& write) {
            queued = write;
            return outcome != Outcome::QueueRefused;
        });
        f.edit(P::NrDelay, 26);
        auto* reset = f.panel()->findChild<QPushButton*>("advancedDspReset");
        auto* reason = f.panel()->findChild<QLabel*>("advancedDspReason");
        reset->click();
        check(queued && queued->options.guarded, "window reset uses the guarded production writer");
        if (queued && outcome != Outcome::QueueRefused) {
            check(!reset->isEnabled() && !f.apply(P::NrDelay)->isEnabled()
                && !f.editor(P::NrDelay)->isEnabled(), "a pending reset blocks competing edits");
            const Session::WriteResult result = queued->run([&] {
                return outcome == Outcome::NotWritten ? Session::WriteResult::NotWritten : Session::WriteResult::Written;
            });
            session.writeFinished(queued->epoch, queued->sequence, result);
            session.answer(queued->epoch, queued->sequence, outcome == Outcome::Rejected ? 1 : 0, {});
        }
        QApplication::processEvents();
        const bool accepted = outcome == Outcome::Accepted;
        check(reset->isEnabled() && f.apply(P::NrDelay)->isEnabled() != accepted
            && qobject_cast<QSpinBox*>(f.editor(P::NrDelay))->value() == (accepted ? 25 : 26)
            && reason->isVisible() != accepted && f.slice()->dspParameter(P::NrDelay) == 25,
            "only an accepted reset clears drafts and every failure is visible");
    }
}

void refreshCostAndFilterHelp()
{
    Fixture f;
    f.backend->capabilityQueries = 0;
    publishFlexSliceStatus(*f.backend, 0, {{"audio_level", "42"}});
    check(f.backend->capabilityQueries <= 2, "VFO and editor each use at most one capability snapshot per refresh");
    auto* slider = f.vfo.findChild<QWidget*>("dspLevelSlider");
    publishFlexSliceStatus(*f.backend, 0, {{"nrf", "1"}});
    publishFlexSliceStatus(*f.backend, 0, {{"mode", "LSB"}});
    check(!slider->isEnabled() && slider->accessibleDescription().contains("NRF → Window")
        && slider->toolTip() == slider->accessibleDescription(), "an availability refresh retains NRF window guidance");
    RadioModelSliceLifecycleTestAccess::license(f.radio, "0");
    check(!slider->isEnabled() && !f.launcher()->isEnabled()
        && slider->accessibleDescription() == f.launcher()->accessibleDescription()
        && slider->toolTip() == slider->accessibleDescription(),
        "without entitlement the NRF level gives the editor's reason, not a pointer to a disabled button");
    RadioModelSliceLifecycleTestAccess::license(f.radio, "1");
    check(slider->accessibleDescription().contains("NRF → Window"), "restored entitlement restores the NRF window hint");
    RadioModelSliceLifecycleTestAccess::own(f.radio, false);
    check(!f.launcher()->isEnabled() && slider->accessibleDescription() == f.launcher()->accessibleDescription(),
        "losing the slice updates the NRF level's reason with the launcher's");
    RadioModelSliceLifecycleTestAccess::own(f.radio, true);
    check(f.launcher()->isEnabled() && slider->accessibleDescription().contains("NRF → Window"),
        "regaining the slice restores the NRF window hint");
    f.slice()->setExternalReceiveAudioReplacementMute(true, false);
    check(!f.launcher()->isEnabled() && slider->accessibleDescription() == f.launcher()->accessibleDescription(),
        "an external receiver on the slice updates the NRF level's reason with the launcher's");
    f.slice()->setExternalReceiveAudioReplacementMute(false, false);
    check(f.launcher()->isEnabled() && slider->accessibleDescription().contains("NRF → Window"),
        "ending the external receiver restores the NRF window hint");
    publishFlexSliceStatus(*f.backend, 0, {{"nr", "1"}});
    check(slider->isEnabled() && !slider->accessibleDescription().contains("NRF"), "NRF help stays on NRF");
    using Feature = ReceiveDspControl::Feature;
    f.backend->receiveDsp = ReceiveDspControl{{"USB", "LSB", "FM"}, {Feature::Nb}, {{Feature::Nb, {"USB", "LSB"}}}};
    publishFlexSliceStatus(*f.backend, 0, {{"nb", "1"}, {"mode", "FM"}});
    check(!slider->isEnabled()
        && slider->accessibleDescription() == "This DSP level is unavailable for the current radio or receive mode",
        "a restricted non-NRF level keeps its own reason while advanced parameters exist");
    f.backend->receiveDsp.reset();
    publishFlexSliceStatus(*f.backend, 0, {{"nb", "0"}, {"nr", "0"}, {"nrf", "0"}, {"mode", "USB"}});
    RadioModelSliceLifecycleTestAccess::identity(f.radio, "FLEX-6300", "4.3.16.42034");
    for (const DspParameter field : {DspParameter::NrWindow, DspParameter::AnfWindow}) {
        f.edit(field, 512);
        f.apply(field)->click();
        f.acknowledge(1);
        check(f.editor(field)->accessibleDescription().contains("256") && f.apply(field)->isEnabled()
            && f.slice()->dspParameter(field) == 256, "a rejected 512-sample window suggests a smaller value");
    }
}

void noiseFiltersFollowRadioAndLicense()
{
    using Filter = RadioCapabilities::RadioNoiseFilterControl::Filter;
    const QStringList extended{"NRS", "RNN", "NRF"};
    const QStringList licensed{"NRS", "RNN", "NRF", "ANFT"};
    const QStringList unlicensed{"NRL", "ANFL"};
    const QStringList basic{"NR", "NB", "ANF"};
    const QStringList filters = unlicensed + licensed;
    const QMap<QString, QString> setters{{"NRL", "lms_nr"}, {"NRS", "speex_nr"}, {"RNN", "rnnoise"},
        {"NRF", "nrf"}, {"ANFL", "lms_anf"}, {"ANFT", "anft"}};
    Fixture f(false);
    const auto radioIs = [&f](const QString& model) {
        RadioModelSliceLifecycleTestAccess::identity(f.radio, model, "4.2.18.41174");
        f.vfo.setHasExtendedDsp(f.radio.hasExtendedDspFilters());
    };
    radioIs("FLEX-8600");
    f.vfo.show();
    QMap<QString, QPushButton*> buttons;
    for (QPushButton* button : f.vfo.findChildren<QPushButton*>()) {
        if (button->text() == "DSP") { button->click(); }
        if (filters.contains(button->text()) || basic.contains(button->text())) {
            buttons.insert(button->text(), button);
        }
    }
    check(buttons.size() == filters.size() + basic.size(), "the DSP tab has every radio-side filter button");
    if (buttons.size() != filters.size() + basic.size()) { return; }
    const auto every = [&buttons](const QStringList& names, const std::function<bool(QPushButton*)>& test) {
        return std::ranges::all_of(names, [&](const QString& name) { return test(buttons.value(name)); });
    };
    const auto live = [](QPushButton* b) {
        return b->isEnabled() && !b->isHidden() && !b->toolTip().contains("on this radio");
    };
    const auto requirement = [&](QPushButton* b) {
        return extended.contains(b->text())
            ? QStringLiteral("\nAvailable on FLEX-8000 (BigBend) and Aurora series only, with SmartSDR+.")
            : unlicensed.contains(b->text()) ? QStringLiteral("\nAvailable on all Flex Radios.")
                                             : QStringLiteral("\nAvailable on all Flex Radios with SmartSDR+.");
    };
    const auto dimmed = [&](const QString& reason) {
        return [&requirement, reason](QPushButton* b) {
            return !b->isEnabled() && !b->isHidden() && b->toolTip() == b->accessibleDescription()
                && b->toolTip() == b->text() + QStringLiteral(" — ") + reason + "." + requirement(b);
        };
    };
    // Clicking a live filter sends its own command and leaves it off again.
    const auto sends = [&](const QStringList& names) {
        return every(names, [&](QPushButton* b) {
            f.commands.clear();
            b->click();
            const bool sent = f.commands.contains("slice set 0 " + setters.value(b->text()) + "=1");
            b->click();
            return sent;
        });
    };
    const auto refuses = [&](const QStringList& names) {
        f.commands.clear();
        return every(names, [&](QPushButton* b) {
            b->click();
            return !f.invoke(b->objectName(), "toggle").value("ok").toBool();
        }) && f.commands.isEmpty();
    };
    check(every(filters, [&](QPushButton* b) { return b->toolTip().endsWith(requirement(b)); })
        && every(basic, [](QPushButton* b) { return !b->toolTip().contains("SmartSDR+"); }),
        "each filter's help names the radios and license it needs");
    const QString nrsTip = buttons.value("NRS")->toolTip();

    RadioModelSliceLifecycleTestAccess::forgetLicense(f.radio);
    check(!f.radio.licenseFeatureSeen("noise_reduction") && every(filters, live),
        "an entitlement the radio has not reported leaves the filters available");

    RadioModelSliceLifecycleTestAccess::license(f.radio, "0");
    check(every(licensed, dimmed("not licensed on this radio")),
        "without entitlement the licensed filters stay visible, dimmed, with an accessible reason");
    check(refuses(licensed), "clicks and bridge requests on an unlicensed filter send nothing");
    check(every(unlicensed + basic, live), "NRL, ANFL, NR, NB and ANF ignore the entitlement");
    check(sends(unlicensed), "NRL and ANFL send their commands without the entitlement");
    check(f.radio.radioNoiseFilterUnavailableReason(Filter::Nrl).isEmpty()
        && !f.radio.radioNoiseFilterUnavailableReason(Filter::Nrs).isEmpty(),
        "the shortcut gate leaves NRL available and refuses NRS");

    auto* slider = f.vfo.findChild<QSlider*>("dspLevelSlider");
    publishFlexSliceStatus(*f.backend, 0, {{"nrl", "1"}});
    f.commands.clear();
    check(slider->isEnabled() && f.invoke("dspLevelSlider", "setValue", 70).value("ok").toBool()
        && f.commands.contains("slice set 0 lms_nr_level=70"), "the NRL level works without the entitlement");
    publishFlexSliceStatus(*f.backend, 0, {{"nrl", "0"}, {"nrs", "1"}});
    f.commands.clear();
    check(!slider->isEnabled() && slider->accessibleDescription()
            == "NRS — not licensed on this radio." + requirement(buttons.value("NRS"))
        && slider->toolTip() == slider->accessibleDescription()
        && !f.invoke("dspLevelSlider", "setValue", 30).value("ok").toBool() && f.commands.isEmpty(),
        "the level slider is dimmed with NRS's reason while it is on NRS");
    check(buttons.value("NRS")->isEnabled() && buttons.value("NRS")->isChecked(),
        "an unlicensed filter the radio reports on can still be turned off");
    buttons.value("NRS")->click();
    check(f.commands == QStringList{"slice set 0 speex_nr=0"}
        && every({"NRS"}, dimmed("not licensed on this radio")), "turning it off sends the command and dims it");
    publishFlexSliceStatus(*f.backend, 0, {{"nrs", "1"}});

    RadioModelSliceLifecycleTestAccess::license(f.radio, "1");
    check(every(filters, live) && buttons.value("NRS")->toolTip() == nrsTip && slider->isEnabled(),
        "an entitlement that arrives mid-session restores the filters and their own help");
    publishFlexSliceStatus(*f.backend, 0, {{"nrs", "0"}});
    check(sends(filters), "an entitled radio receives each filter's own command");

    radioIs("FLEX-6500");
    check(every(extended, dimmed("not supported on this radio")) && refuses(extended),
        "a licensed 6000-series radio shows the 8000-series filters dimmed as unsupported");
    check(every(unlicensed + QStringList{"ANFT"}, live), "a licensed 6000-series radio keeps NRL, ANFL and ANFT");
    RadioModelSliceLifecycleTestAccess::license(f.radio, "0");
    check(every({"ANFT"}, dimmed("not licensed on this radio"))
        && every(extended, dimmed("not supported on this radio")) && every(unlicensed, live) && sends(unlicensed),
        "an unlicensed 6000-series radio loses only ANFT");
    publishFlexSliceStatus(*f.backend, 0, {{"mode", "CW"}});
    check(buttons.value("RNN")->isHidden() && !buttons.value("NRS")->isHidden(), "RNN stays hidden in CW");
    publishFlexSliceStatus(*f.backend, 0, {{"mode", "USB"}});
    const auto hidden = [](QPushButton* b) { return b->isHidden(); };
    f.backend->connected = false;
    emit f.radio.capabilitiesChanged(false, f.radio.backendCapabilities());
    check(every(extended, hidden), "a disconnected 6000-series radio offers no live 8000-series filters");
    f.backend->connected = true;
    emit f.radio.capabilitiesChanged(true, f.radio.backendCapabilities());
    check(every(extended, dimmed("not supported on this radio")), "reconnecting dims them again");
    f.backend->declaresNoiseFilters = false;
    emit f.radio.capabilitiesChanged(true, f.radio.backendCapabilities());
    check(every(extended, hidden), "a radio that declares no noise filters shows none of the three");
    f.backend->declaresNoiseFilters = true;
    radioIs("FLEX-8600");
    RadioModelSliceLifecycleTestAccess::license(f.radio, "1");
    check(every(filters, live), "an 8000-series radio has all six");
    f.vfo.hide();
}

void rejectionAndTimeout()
{
    using P = DspParameter;
    Fixture f;
    auto* apply = f.apply(P::NrDelay);
    auto* error = f.panel()->findChild<QLabel*>("nrDelayError");
    auto* timer = f.panel()->findChild<QTimer*>("nrDelayTimeout");
    f.edit(P::NrDelay, 26);
    apply->click();
    f.acknowledge(1);
    check(error->isVisible() && error->text().contains("rejected") && apply->isEnabled()
        && !timer->isActive() && f.readbacks.isEmpty() && f.slice()->dspParameter(P::NrDelay) == 25,
        "a rejected request ends waiting, exposes the failure and preserves the confirmed value");
    apply->click();
    f.acknowledge();
    check(!error->isVisible() && !apply->isEnabled() && timer->isActive(), "acknowledgement alone waits for status");
    timer->start(1);
    const bool expired = QTest::qWaitFor([timer] { return !timer->isActive(); });
    check(expired && error->isVisible() && error->text().contains("Timed out") && apply->isEnabled()
        && f.commands.size() == 2 && f.readbacks.size() == 1, "lost status times out without a retry");
    timer->setInterval(30000);
    apply->click();
    f.vfo.setSlice(nullptr);
    f.vfo.setSlice(f.slice());
    f.edit(P::NrDelay, 29);
    apply->click();
    f.acknowledge(1);
    check(!error->isVisible() && timer->isActive(), "an old failure cannot overwrite a rebound request");
    f.acknowledge(1);
    check(error->isVisible() && !timer->isActive(), "the current failure reaches its matching row");
    apply->click();
    f.panel()->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    f.acknowledge();
    check(!f.panel(), "a late response cannot reopen a closed panel");
}

void acceptedWithoutChange()
{
    using P = DspParameter;
    Fixture f;
    auto* apply = f.apply(P::NrDelay);
    auto* error = f.panel()->findChild<QLabel*>("nrDelayError");
    auto* timer = f.panel()->findChild<QTimer*>("nrDelayTimeout");
    f.edit(P::NrDelay, 26);
    apply->click();
    f.acknowledge();
    check(timer->isActive() && f.readbacks == QStringList{"sub slice all"}, "an accepted edit waits for its readback");
    publishFlexSliceStatus(*f.backend, 0, kStatus);
    check(error->isVisible() && error->text() == "The radio still reports the original value."
        && !timer->isActive() && apply->text() == "Apply" && apply->isEnabled()
        && qobject_cast<QSpinBox*>(f.editor(P::NrDelay))->value() == 26
        && f.slice()->dspParameter(P::NrDelay) == 25 && f.commands.size() == 1,
        "a readback that still shows the original value ends waiting, says so and keeps the draft");
}

void acceptedAfterAdmissionLapse()
{
    using P = DspParameter;
    Fixture f;
    f.edit(P::NrDelay, 26);
    f.apply(P::NrDelay)->click();
    RadioModelSliceLifecycleTestAccess::license(f.radio, "0");
    RadioModelSliceLifecycleTestAccess::license(f.radio, "1");
    f.acknowledge();
    check(f.commands == QStringList{"slice set 0 nr_delay=26"} && f.readbacks == QStringList{"sub slice all"}
        && f.panel()->findChild<QLabel*>("nrDelayError")->text().isEmpty(),
        "an edit accepted after a brief loss of entitlement still asks for the radio's value, with no error");
    publishFlexSliceStatus(*f.backend, 0, {{"nr_delay", "26"}});
    check(f.panel()->findChild<QLabel*>("nrDelayConfirmed")->text() == "26" && !f.apply(P::NrDelay)->isEnabled()
        && f.commands.size() == 1, "the readback shows the accepted value under On radio without a retry");
}

void reentrantPresentationObservers()
{
    Fixture f;
    QPointer<DspAdvancedControls> controls = new DspAdvancedControls;
    controls->setContext(&f.radio, f.slice());
    auto* spin = controls->findChild<QSpinBox*>("nrDelayEditor");
    auto* button = controls->findChild<QPushButton*>("nrDelayApply");
    spin->setValue(26);
    const QPointer<DspAdvancedControls> first = controls;
    QObject::connect(controls, &DspAdvancedControls::contentChanged, controls, [first] { delete first.data(); });
    button->click();
    check(!controls && f.commands.size() == 1,
        "synchronous presentation observer can delete controls after a deliberate request");
    delete controls.data();
    controls = new DspAdvancedControls;
    controls->setContext(&f.radio, f.slice());
    spin = controls->findChild<QSpinBox*>("nrDelayEditor");
    button = controls->findChild<QPushButton*>("nrDelayApply");
    spin->setValue(28);
    bool rebound = false;
    QObject::connect(controls, &DspAdvancedControls::contentChanged, controls, [&] {
        if (!rebound) { rebound = true; controls->setContext(nullptr, nullptr); }
    });
    button->click();
    check(rebound && controls->findChild<QLabel*>("advancedDspNotice")->text() == "No unsent edits",
        "a reentrant rebind cannot receive the previous binding's request notice");
    delete controls.data();
    controls = new DspAdvancedControls;
    controls->setContext(&f.radio, f.slice());
    spin = controls->findChild<QSpinBox*>("nrDelayEditor");
    button = controls->findChild<QPushButton*>("nrDelayApply");
    spin->setValue(29);
    f.backend->setCommandSinkForTest(std::function<bool(const QString&, FlexBackend::CommandReply)>(
        [&](const QString& command, FlexBackend::CommandReply) {
            f.commands.append(command); delete controls.data(); return true;
        }));
    button->click();
    check(!controls, "dispatch-side destruction cannot reach presentation updates afterward");
    delete controls.data();
    f.backend->setCommandSinkForTest(std::function<bool(const QString&, FlexBackend::CommandReply)>{});
}
int bridgeFixture(QApplication& app)
{
    Fixture f(false);
    QWidget window;
    window.setObjectName("advancedDspFixture");
    window.setWindowTitle("Advanced DSP — injected client proof (no radio)");
    auto* layout = new QVBoxLayout(&window);
    auto* title = new QLabel("Injected radio status · real VFO/model/Flex encoder · no radio or RF");
    title->setWordWrap(true); layout->addWidget(title); layout->addWidget(&f.vfo);
    auto* log = new QLabel("[]"); log->setObjectName("fixtureCommandLog"); log->setWordWrap(true); layout->addWidget(log);
    f.installAnsweredWriter([&] { log->setText(f.traffic.join("\n")); });
    f.backend->setSliceCommandSinkForTest([&](const QString& command) {
        f.commands.append(command); f.traffic.append(command); log->setText(f.traffic.join("\n"));
    });
    auto add = [&](const QString& id, const QString& text, const std::function<void()>& action) {
        auto* button = new QPushButton(text); button->setObjectName(id); layout->addWidget(button);
        QObject::connect(button, &QPushButton::clicked, &window, action);
    };
    add("fixtureAcknowledge", "Fixture: acknowledge parameter request", [&] { f.acknowledge(); });
    add("fixtureConfirm", "Fixture: report NR delay 26", [&] { publishFlexSliceStatus(*f.backend, 0, {{"nr_delay", "26"}}); });
    add("fixtureProfile", "Fixture: recall DSP profile", [&] {
        publishFlexSliceStatus(*f.backend, 0, {{"nr_delay", "41"}, {"nr_wlen", "128"}, {"nr_adapt_mode", "slow"}});
    });
    add("fixtureResetEcho", "Fixture: report reset values", [&] { publishFlexSliceStatus(*f.backend, 0, kStatus); });
    add("fixtureDenyLicense", "Fixture: deny entitlement", [&] { RadioModelSliceLifecycleTestAccess::license(f.radio, "0"); });
    add("fixtureAllowLicense", "Fixture: confirm entitlement", [&] { RadioModelSliceLifecycleTestAccess::license(f.radio, "1"); });
    add("fixture6700", "Fixture: FLEX-6700", [&] { RadioModelSliceLifecycleTestAccess::identity(f.radio, "FLEX-6700", "4.3.16.42034"); });
    add("fixtureDisconnect", "Fixture: disconnect", [&] { f.backend->connected = false; emit f.radio.connectionStateChanged(false); });
    window.show();
    for (QPushButton* button : f.vfo.findChildren<QPushButton*>()) {
        if (button->text() == "DSP") { button->click(); break; }
    }
    if (!f.bridge.start("aethersdr-advanced-dsp-fixture")) { f.vfo.setParent(nullptr); return 77; }
    std::printf("ADVANCED_DSP_FIXTURE_SOCKET=%s\n", qPrintable(f.bridge.fullServerName())); std::fflush(stdout);
    const int result = app.exec(); f.vfo.setParent(nullptr); return result;
}
}
int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestSettingsProfile profile("dsp-advanced-parameters");
    QApplication app(argc, argv);
    if (app.arguments().contains("--bridge-fixture")) { return bridgeFixture(app); }
    deliberateOneFieldAndReadback();
    profileResetAndStaleEdits();
    visibilityMalformedSelectionAndKeyboard();
    lifetimeAndDynamicLayout();
    independentDraftsAndKeyboard();
    incompleteNumbersAndCancelledPress();
    resetOutcomes();
    refreshCostAndFilterHelp();
    noiseFiltersFollowRadioAndLicense();
    rejectionAndTimeout();
    acceptedWithoutChange();
    acceptedAfterAdmissionLapse();
    reentrantPresentationObservers();
    return failures ? 1 : 0;
}
