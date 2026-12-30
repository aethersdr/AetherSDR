// Focused CWX panel behavior tests.
// Run: ./build/cwx_panel_test

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/CwxPanel.h"
#include "models/CwxModel.h"
#include "models/RadioModel.h"
#include "core/backends/IRadioBackend.h"
#include "CwxControlTestFixture.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFontMetrics>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMap>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStringList>
#include <QTextEdit>
#include <QTimer>
#include <cstdio>
#include <algorithm>
#include <memory>
#include <string>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const char* name, bool ok, const std::string& detail = {})
{
    std::printf("%s %-56s %s\n",
                ok ? "[ OK ]" : "[FAIL]",
                name,
                detail.c_str());
    if (!ok) ++g_failed;
}

QPushButton* buttonByText(CwxPanel& panel, const QString& text)
{
    const auto buttons = panel.findChildren<QPushButton*>();
    for (auto* button : buttons) {
        if (button->text() == text)
            return button;
    }
    return nullptr;
}

QTextEdit* inputEdit(CwxPanel& panel)
{
    const auto edits = panel.findChildren<QTextEdit*>();
    for (auto* edit : edits) {
        if (edit->placeholderText() == QLatin1String("Type CW message..."))
            return edit;
    }
    return nullptr;
}

QTextEdit* macroEdit(CwxPanel& panel, int fKey /* 1..12 */)
{
    const QString placeholder = QString("F%1 macro...").arg(fKey);
    const auto edits = panel.findChildren<QTextEdit*>();
    for (auto* edit : edits) {
        if (edit->placeholderText() == placeholder)
            return edit;
    }
    return nullptr;
}

// The macro grid's QScrollArea specifically, walked up from a macro edit's
// own parent chain. CwxPanel has TWO QScrollAreas — m_historyScroll (send
// page, built first in the constructor) and the macro grid's (setup page,
// built second) — so an unqualified panel.findChild<QScrollArea*>() finds
// m_historyScroll first and silently passes even with the #4945 fix fully
// reverted (caught in review on #5125, credit aethersdr-agent). Anchoring
// the search at a widget actually inside the scroll area we mean is the fix.
QScrollArea* macroScrollAreaAncestor(QTextEdit* macroRow)
{
    for (QWidget* w = macroRow ? macroRow->parentWidget() : nullptr; w; w = w->parentWidget()) {
        if (auto* sa = qobject_cast<QScrollArea*>(w))
            return sa;
    }
    return nullptr;
}

struct Fixture {
    CwxModel model;
    CwxPanel panel{&model};
    QStringList commands;

    Fixture()
    {
        QObject::connect(&model, &CwxModel::controlRequested,
                         [this](const CwTextRequest& request) {
                             commands.push_back(FlexCwxControls::encode(request));
                         });
        // replyCommandReady carries the final cwx send of each macro block, and
        // every live-mode char, plus the drain-watch epoch + batch char count (#3949)
        QObject::connect(&model, &CwxModel::replyControlRequested,
                         [this](const CwTextRequest& request, int /*epoch*/, int /*nChars*/) {
                             commands.push_back(FlexCwxControls::encode(request));
                         });
    }
};

bool requireSendWidgets(Fixture& fixture, QPushButton*& send, QPushButton*& live,
                        QPushButton*& setup, QTextEdit*& input)
{
    send = buttonByText(fixture.panel, "Send");
    live = buttonByText(fixture.panel, "Live");
    setup = buttonByText(fixture.panel, "Setup");
    input = inputEdit(fixture.panel);

    const bool ok = send && live && setup && input;
    report("CWX controls are present", ok);
    return ok;
}

void testLiveButtonTogglesOff()
{
    Fixture f;
    QPushButton *send = nullptr, *live = nullptr, *setup = nullptr;
    QTextEdit* input = nullptr;
    if (!requireSendWidgets(f, send, live, setup, input))
        return;

    live->click();
    report("Live click enables live mode",
           f.model.isLive() && live->isChecked());

    live->click();
    report("second Live click disables live mode",
           !f.model.isLive() && !live->isChecked());
}

void testDisplayNameCanFollowTheRadioFamily()
{
    RadioModel radio;
    CwxPanel panel(radio);
    report("shared keyer panel defaults to the Flex CWX name",
           panel.displayName() == QLatin1String("CWX"));
    panel.setDisplayName(QStringLiteral("CWK"));
    report("Icom can relabel the shared keyer panel as CWK",
           panel.displayName() == QLatin1String("CWK"));

    QPushButton* live = buttonByText(panel, "Live");
    QPushButton* setup = buttonByText(panel, "Setup");
    QSpinBox* speed = panel.findChild<QSpinBox*>(QStringLiteral("cwxSpeedSpin"));
    panel.configureTextKeyer(QStringLiteral("CWK"), 6, 48, false, false);
    RadioCapabilities simple;
    simple.cwTextSupportsLive = false;
    simple.cwTextHasStoredMacros = false;
    emit radio.capabilitiesChanged(true, simple);
    report("unsupported Live and Setup stay visible with reasons",
           live && setup && !live->isHidden() && !setup->isHidden()
               && !live->isEnabled() && !setup->isEnabled()
               && !live->accessibleDescription().isEmpty() && !setup->accessibleDescription().isEmpty());
    report("Icom CWK exposes the radio's honest 6..48 WPM range",
           speed && speed->minimum() == 6 && speed->maximum() == 48);

    emit radio.capabilitiesChanged(true, RadioCapabilities{});
    panel.configureTextKeyer(QStringLiteral("CWX"), 5, 100, true, true);
    report("Flex CWX restores Live, Setup and the 5..100 WPM range",
           live && setup && !live->isHidden() && !setup->isHidden()
               && live->isEnabled() && setup->isEnabled()
               && speed && speed->minimum() == 5 && speed->maximum() == 100);
}

// Supply normalized capabilities to the actual registry without a transport.
class MemoryKeyerBackend final : public IRadioBackend {
public:
    RadioCapabilities capabilities() const override
    {
        RadioCapabilities caps;
        caps.cwTextSupportsLive = false;
        caps.cwTextSupportsSpeedModifiers = false;
        caps.cwStoredMacrosControl = CwStoredMacrosControl{
            8, 30, true, false, false, false, QStringLiteral("M"),
            QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ")};
        return caps;
    }
    bool isConnected() const override { return true; }
    void connectRadio(const RadioConnectRequest&) override {}
    void disconnectRadio() override {}
    void setSliceFrequency(int, double) override {}
    void setSliceMode(int, const QString&) override {}
    void setSliceFilter(int, int, int) override {}
    void setSliceAgc(int, const QString&, int) override {}
    void setPanCenter(const QString&, double, PanCenterIntent) override {}
    void setKeying(bool, const TxCoordinator::Operation&, const TxCoordinator::Completion&) override {}
    void invokeExtension(const QString&, const QString&, quint64, const QVariant&) override {}
};

void testIcomEightSlotStoredMacrosAndCap()
{
    QList<CwTextRequest> requests;
    QString rejected;
    QString saved;
    MessageSeverity severity = MessageSeverity::Warning;
    int admissions = 0;
    RadioModel radio;
    radio.setBackendForTest(std::make_unique<MemoryKeyerBackend>(), QStringLiteral("test"));
    CwxModel& model = radio.cwxModel();
    model.setSendAvailability([] { return true; });
    model.setTransmissionAdmission([&admissions] {
        ++admissions;
        return [] { return false; };
    });
    model.setMacroTemplateStore({[&saved](int) { return saved; },
                                 [&saved](int, const QString& text) { saved = text; }});
    model.setRequestSender([&requests](const CwTextRequest& req, int, int, CwxModel::TransmissionPermit) {
        requests.push_back(req);
        return req.text == QStringLiteral("BUSY") ? ReceiveDispatch::Unsupported : ReceiveDispatch::Dispatched;
    });
    QObject::connect(&radio, &RadioModel::radioMessageReceived,
                     [&](const QString& reason, MessageSeverity level) {
                         rejected = reason;
                         severity = level;
                     });
    const auto receive = [&model](int idx, const QString& text) {
        CwxStatusDelta delta;
        delta.macros.insert(QStringLiteral("macro%1").arg(idx + 1), {idx, text});
        model.applyStatusDelta(delta);
    };

    CwxPanel panel(radio);
    const auto configure = [&panel] {
        panel.configureTextKeyer(QStringLiteral("CWK"), 6, 48, false, true, 8, 30, false);
    };
    configure();
    panel.show();
    panel.activateWindow();
    QPushButton* setup = buttonByText(panel, "Setup");
    QTextEdit* f1 = macroEdit(panel, 1);
    QTextEdit* f8 = macroEdit(panel, 8);
    if (!setup || !f1 || !f8) { report("CWK memory controls present", false); return; }
    setup->click();
    QCoreApplication::processEvents();
    report("opening Setup on a lazy-load keyer dispatches RefreshMacros",
           requests.size() == 1 && requests.front().field == CwTextRequest::Field::RefreshMacros);
    const auto dimmed = [](QWidget* control) {
        return control && control->isVisible() && !control->isEnabled()
            && !control->toolTip().isEmpty() && control->accessibleDescription() == control->toolTip();
    };
    QSpinBox* delay = nullptr;
    for (QSpinBox* spin : panel.findChildren<QSpinBox*>()) {
        if (spin->maximum() == 2000) { delay = spin; }
    }
    report("unsupported keyer settings and F9 to F12 are dimmed with accessible reasons",
           dimmed(buttonByText(panel, "Live")) && dimmed(delay) && dimmed(buttonByText(panel, "QSK"))
               && dimmed(panel.findChild<QSpinBox*>(QStringLiteral("cwxSpeedStepSpin")))
               && dimmed(macroEdit(panel, 9)) && dimmed(buttonByText(panel, "F12")));
    requests.clear();
    receive(0, QString());
    report("an empty slot is editable while unread slots stay disabled",
           f1->isEnabled() && dimmed(f8) && requests.isEmpty());
    const QString longText(70, QLatin1Char('E'));
    const QString editableStyle = f1->styleSheet();
    receive(7, longText);
    report("an over-limit memory stays scrollable, dimmed and read-only with playback disabled",
           f8->isEnabled() && f8->isReadOnly() && f8->toPlainText() == longText
               && f8->styleSheet() != editableStyle && dimmed(buttonByText(panel, "F8"))
               && f8->accessibleDescription().contains(QStringLiteral("M8")));
    model.sendMacro(8);
    report("an overlong memory cannot reach TX admission", !rejected.isEmpty() && admissions == 0);
    receive(7, QStringLiteral("E"));
    report("a shorter readback enables editing and playback again",
           !f8->isReadOnly() && f8->styleSheet() == editableStyle && buttonByText(panel, "F8")->isEnabled());

    receive(0, QStringLiteral("CQ"));
    f1->setFocus();
    QCoreApplication::processEvents();
    rejected.clear();
    const QString oversized(31, QLatin1Char('E'));
    f1->setPlainText(oversized);
    QCoreApplication::processEvents();
    report("the 31st character keeps the draft and reports the limit without a warning dialog",
           severity == MessageSeverity::Info && rejected.contains(QStringLiteral("30"))
               && rejected.contains(QStringLiteral("M1")) && f1->hasFocus()
               && f1->toPlainText() == oversized && requests.isEmpty()
               && model.macro(0) == QStringLiteral("CQ"));

    const QString typed = QStringLiteral("{CALL} TU");
    f1->setPlainText(typed);
    report("a template is held until readback", saved.isEmpty() && model.macro(0) == QStringLiteral("CQ")
               && requests.size() == 1 && requests.last().text == QStringLiteral("TU"));
    rejected.clear();
    buttonByText(panel, "F1")->click();
    report("a pending save blocks playback of the prior non-empty memory before TX admission",
           rejected.contains(QStringLiteral("confirm")) && admissions == 0
               && requests.size() == 2 && requests.last().field == CwTextRequest::Field::RefreshMacros);
    admissions = 0;
    receive(0, QStringLiteral("TU"));
    rejected.clear();
    requests.clear();
    f1->setPlainText(QStringLiteral("TU +"));
    QCoreApplication::processEvents();
    report("an unsupported character gives a local nonmodal explanation and keeps the draft",
           severity == MessageSeverity::Info && rejected.contains(QStringLiteral("M1"))
               && rejected.contains(QStringLiteral("character")) && !rejected.contains(QStringLiteral("refused"))
               && f1->hasFocus() && f1->toPlainText() == QStringLiteral("TU +") && requests.isEmpty()
               && model.macro(0) == typed && saved == typed);
    f8->setFocus();
    QCoreApplication::processEvents();
    report("leaving the refused edit shows the confirmed template again",
           f1->toPlainText() == typed && requests.isEmpty());
    rejected.clear();
    model.saveMacro(0, QStringLiteral("BUSY"));
    report("a declined dispatch reports the unsent edit without replacing the confirmed template",
           severity == MessageSeverity::Info && rejected.contains(QStringLiteral("could not be sent"))
               && requests.size() == 1 && model.macro(0) == typed && saved == typed);
    model.setDxCall(QStringLiteral("K3ABC"));
    const QString suffix(27, QLatin1Char('E'));
    model.saveMacro(0, QStringLiteral("{CALL} ") + suffix);
    receive(0, suffix);
    rejected.clear();
    buttonByText(panel, "F1")->click();
    report("an expanded call over the limit is explained before TX admission",
           rejected.contains(QStringLiteral("30")) && admissions == 0);

    f1->setFocus();
    QCoreApplication::processEvents();
    const bool hadFocus = f1->hasFocus();
    requests.clear();
    model.clearMacros();
    configure();
    report("reconnect clears a focused editor and reloads a visible panel without saving",
           hadFocus && f1->toPlainText().isEmpty() && dimmed(f1) && requests.size() == 1
               && requests.front().field == CwTextRequest::Field::RefreshMacros);
    const TxController::Input input;
    report("the final supported F-key is recognized and F9 refused",
           panel.fireMacro(7, input) && !panel.fireMacro(8, input));
}

void testSimpleKeyerDoesNotExpandSpeedModifiers()
{
    CwxModel model;
    QVector<CwxModel::SpeedSegment> sends;
    QObject::connect(&model, &CwxModel::transmissionRequested,
                     [&sends](const QString& text, int wpm) {
        sends.push_back({text, wpm});
    });
    model.setSpeedModifiersEnabled(false);
    model.send(QStringLiteral("+CQ TEST"));
    report("a keyer without progress receives one bounded unmodified message",
           sends == QVector<CwxModel::SpeedSegment>{{QStringLiteral("+CQ TEST"), 20}});
}

void testSendButtonSendsWhenLiveOff()
{
    Fixture f;
    QPushButton *send = nullptr, *live = nullptr, *setup = nullptr;
    QTextEdit* input = nullptr;
    if (!requireSendWidgets(f, send, live, setup, input))
        return;

    input->setPlainText("CQ \"DX\"");
    send->click();

    report("Send button sends current input",
           f.commands == QStringList{QString::fromLatin1(QByteArray::fromHex(
               "6377782073656e64202243517f1e44581e222031"))});
    report("Send button clears input after send",
           input->toPlainText().isEmpty());
}

void testLiveQuotePreservesEditorText()
{
    Fixture f;
    QPushButton *send = nullptr, *live = nullptr, *setup = nullptr;
    QTextEdit* input = nullptr;
    if (!requireSendWidgets(f, send, live, setup, input)) {
        return;
    }
    live->click();
    QKeyEvent quote(QEvent::KeyPress, Qt::Key_QuoteDbl, Qt::NoModifier, "\"");
    QCoreApplication::sendEvent(input, &quote);
    report("Live quote uses the protocol stand-in",
           f.commands == QStringList{QString::fromLatin1(QByteArray::fromHex(
               "6377782073656e6420221e222031"))});
    report("Live editor preserves the literal quotation mark",
           input->toPlainText() == QLatin1String("\""));
}

void testEnterStillSendsWhenLiveOff()
{
    Fixture f;
    QPushButton *send = nullptr, *live = nullptr, *setup = nullptr;
    QTextEdit* input = nullptr;
    if (!requireSendWidgets(f, send, live, setup, input))
        return;

    input->setPlainText("73");
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r");
    QCoreApplication::sendEvent(input, &enter);

    report("Enter key still sends current input",
           f.commands == QStringList{QStringLiteral("cwx send \"73\" 1")});
}

void testSendButtonTurnsLiveOffWithoutDuplicateSend()
{
    Fixture f;
    QPushButton *send = nullptr, *live = nullptr, *setup = nullptr;
    QTextEdit* input = nullptr;
    if (!requireSendWidgets(f, send, live, setup, input))
        return;

    live->click();
    input->setPlainText("ALREADY KEYED");
    f.commands.clear();

    send->click();

    report("Send button exits live mode",
           !f.model.isLive() && !live->isChecked());
    report("Send button does not duplicate-send live text",
           f.commands.isEmpty());
    report("Send button keeps live text visible when exiting live",
           input->toPlainText() == QLatin1String("ALREADY KEYED"));
}

void testSetupTurnsLiveOff()
{
    Fixture f;
    QPushButton *send = nullptr, *live = nullptr, *setup = nullptr;
    QTextEdit* input = nullptr;
    if (!requireSendWidgets(f, send, live, setup, input))
        return;

    live->click();
    setup->click();

    report("Setup exits live mode",
           !f.model.isLive() && !live->isChecked() && setup->isChecked());
}

} // namespace

// Resend must re-send the raw (modifier-bearing) text, not the flattened
// display text, so per-word speed variation survives a Resend. (#272)
void testResendPreservesSpeedModifiers()
{
    Fixture f;
    QPushButton *send = nullptr, *live = nullptr, *setup = nullptr;
    QTextEdit* input = nullptr;
    if (!requireSendWidgets(f, send, live, setup, input))
        return;

    input->setPlainText("+CQ");
    send->click();

    auto* bubble = f.panel.pendingBubble();
    const bool haveBubble = bubble != nullptr;
    report("modifier send creates an in-flight history bubble", haveBubble);
    if (!haveBubble)
        return;

    report("bubble retains raw modifier text for Resend",
           bubble->rawText() == QLatin1String("+CQ"));
    report("bubble paints modifier-stripped display text",
           bubble->text() == QLatin1String("CQ"));

    auto emitsWpmChange = [](const QStringList& cmds) {
        return std::any_of(cmds.begin(), cmds.end(), [](const QString& c) {
            return c.startsWith(QLatin1String("cwx wpm"));
        });
    };

    report("modifier send emits a per-word cwx wpm speed change",
           emitsWpmChange(f.commands));

    // Re-sending the stripped display text (the pre-fix Resend bug) drops the
    // speed change — which is exactly why the raw text is kept on the bubble.
    f.commands.clear();
    f.model.send(bubble->text());
    report("resending stripped text loses the speed change",
           !emitsWpmChange(f.commands));

    // Re-sending the raw text reproduces the speed change, so Resend is faithful.
    f.commands.clear();
    f.model.send(bubble->rawText());
    report("resending raw text preserves the speed change",
           emitsWpmChange(f.commands));
}

// #4945 fix: confirms the new QScrollArea parent between CwxPanel and the
// macro rows doesn't break the F-key edit/save/send wiring. Signal/slot
// connections aren't parent-chain-dependent in Qt, so this isn't expected
// to catch anything the layout checks above wouldn't -- but it's the one
// path this fix touches that isn't pure geometry, so it earns a direct check.
void testMacroEditAndFKeyClickStillWorkThroughScrollArea()
{
    Fixture f;
    QPushButton* setup = buttonByText(f.panel, "Setup");
    if (setup) setup->click();

    QTextEdit* f1 = macroEdit(f.panel, 1);
    QPushButton* f1Button = buttonByText(f.panel, "F1");
    const bool ok = f1 && f1Button;
    report("F1 macro row and its F-key button are both reachable through the scroll area", ok);
    if (!ok) return;

    f1->setPlainText("CQ \"DX\"");
    QCoreApplication::processEvents();
    report("typing into the macro row preserves literal quotes in the model",
           f.model.macro(0) == QLatin1String("CQ \"DX\""));
    report("macro edit saves the quote-encoded wire text",
           f.commands == QStringList{QString::fromLatin1(QByteArray::fromHex(
               "637778206d6163726f20736176652031202243517f1e44581e22"))});

    f.commands.clear();
    f1Button->click();
    report("clicking F1 sends the saved quoted macro text",
           f.commands == QStringList{QString::fromLatin1(QByteArray::fromHex(
               "6377782073656e64202243517f1e44581e222031"))});
}

// #4945 fix, zero-visual-change check: the QScrollArea wrap must not
// introduce a scrollbar or otherwise change the Setup page's look when the
// panel actually has room, which is the common case away from the app's
// minimum window height. Uses the same embedding as the minimized-height
// repro below but at a generous height.
void testSetupPageUnaffectedAtNormalWindowHeight()
{
    Fixture f;
    auto* host = new QWidget;
    auto* splitter = new QSplitter(Qt::Horizontal, host);
    splitter->addWidget(&f.panel);
    auto* filler = new QWidget;
    splitter->addWidget(filler);
    splitter->setParent(host);
    host->resize(1024, 900); // a generously tall window, not the 400px minimum
    splitter->setGeometry(host->rect());
    host->show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    QPushButton* setup = buttonByText(f.panel, "Setup");
    if (setup) setup->click();
    QCoreApplication::processEvents();

    QTextEdit* f1 = macroEdit(f.panel, 1);
    QScrollArea* macroScroll = macroScrollAreaAncestor(f1);
    report("a QScrollArea exists for the macro grid", macroScroll != nullptr);
    if (macroScroll) {
        const bool scrollbarNeeded = macroScroll->verticalScrollBar()
            && macroScroll->verticalScrollBar()->isVisible();
        report("no scrollbar appears when the panel has plenty of room",
               !scrollbarNeeded);
    }

    if (f1) {
        // Calls the SAME function buildSetupView() calls, not a copy of its
        // formula — a hardcoded `34` here is exactly how this and the
        // production constant drifted apart the first time (#5125 review,
        // credit NF0T): production moved to font metrics and this test
        // kept its own old number.
        const int floor = CwxPanel::macroRowMinimumHeight(f1->font());
        std::printf("(normal height) F1 macro row height()=%d  floor=%d\n",
                    f1->height(), floor);
        report("rows are NOT capped at the #4945 minimum-height floor when "
               "there's room to be taller",
               f1->height() > floor);
    }

    f.panel.setParent(nullptr);
    delete host;
}

// #4945 reproduction — NOT yet a fix verification. Mirrors the real embedding
// (MainWindow.cpp:4766: CwxPanel added straight into the main horizontal
// QSplitter) and squeezes it to the app's actual minimum window height
// (MainWindow.cpp:1126: setMinimumSize(1024, 400)), minus a rough allowance
// for the title bar and status bar the splitter doesn't own.
//
// The reporter's actual screenshot (fetched directly from the issue, which
// the bot's triage said it couldn't do) shows the SETUP page — F1/F2 macro
// row TEXT with the tops of glyphs clipped off — not the send-page input
// box the bot's item 3 focused on. That distinction matters mechanically:
// m_textEdit (the send box) is setFixedHeight(60), which Qt's layout engine
// protects; m_macroEdits[i] are QSizePolicy::Expanding, which is what
// actually absorbs a squeeze. First pass of this repro (measuring the send
// page) found m_textEdit stayed at its full 60px under this same squeeze —
// consistent with that distinction, and a real gap in the bot's diagnosis.
void reproduceIssue4945MinimizedHeight()
{
    std::printf("\n--- #4945 repro: CWX Setup page at the app's minimum window height ---\n");

    Fixture f;
    auto* host = new QWidget;
    auto* splitter = new QSplitter(Qt::Horizontal, host);
    splitter->addWidget(&f.panel);
    auto* filler = new QWidget; // stands in for the panadapter stack + RX applet column
    splitter->addWidget(filler);
    splitter->setParent(host);
    // 400px app minimum height minus the title/status bar. NF0T measured
    // the real panel at 322px against a live FLEX-8400 at the app's actual
    // minimum (review on #5125) -- 330 was an estimate off by ~8px; using
    // the measured figure instead of guessing again.
    host->resize(1024, 322);
    splitter->setGeometry(host->rect());
    host->show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    QPushButton* setup = buttonByText(f.panel, "Setup");
    QTextEdit* f1 = macroEdit(f.panel, 1);
    if (f1)
        f1->setPlainText("KN7K"); // match the reporter's screenshot content
    if (setup)
        setup->click();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    std::printf("panel height()=%d\n", f.panel.height());

    // Structural check, not just a height reading: a mutation pass on this
    // fix found that setMinimumHeight() alone can report a passing height()
    // on ONE queried row while the panel still renders visibly squeezed —
    // the QScrollArea is what actually does the work (verified by removing
    // each half independently: scroll-area-alone passed both this check and
    // a visual grab; setMinimumHeight-alone passed a single row's height()
    // reading but still looked squeezed in the saved screenshot). So this
    // pins the wiring directly: an ancestor of the macro edits must be a
    // QScrollArea, not just "some row happens to measure tall enough".
    QScrollArea* macroScroll = macroScrollAreaAncestor(f1);
    report("the macro grid is wrapped in a QScrollArea", macroScroll != nullptr);

    // PITCH, not height() alone (review on #5125, credit NF0T). Checking
    // every row's height() instead of just F1's was still not enough:
    // setMinimumHeight() clamps QWidget::height() to the floor even when
    // the LAYOUT doesn't actually give the widget that much room, so under
    // a squeeze the rows overlap -- each painting over the one above --
    // while every individual height() keeps reporting the floor value.
    // Verified directly: reverting to the pre-#5125 code (scroll area
    // removed, floor kept) still reports every row's height() at the
    // floor, while the actual pitch -- the real vertical distance between
    // consecutive rows -- collapses from ~36px to ~14px, a 20px overlap
    // per row. Pitch is what actually reveals that; height() cannot.
    const int oneLine = CwxPanel::macroRowMinimumHeight(f1 ? f1->font() : f.panel.font());
    int shortRows = 0;
    int previousTop = -1;
    for (int i = 1; i <= 12; ++i) {
        QTextEdit* row = macroEdit(f.panel, i);
        if (!row) { ++shortRows; continue; }
        const int top = row->mapTo(&f.panel, QPoint(0, 0)).y();
        if (previousTop >= 0 && (top - previousTop) < oneLine)
            ++shortRows;
        previousTop = top;
    }
    std::printf("rows whose pitch to the next row is below one readable "
               "line (%dpx): %d/11 gaps checked\n", oneLine, shortRows);
    report("every macro row's pitch to the next stays clear of one "
           "readable line at min window height (no overlap)",
           shortRows == 0);

    // Visual side-by-side: render the live Setup page next to the
    // reporter's actual screenshot so a human can eyeball the match rather
    // than trust the height arithmetic alone.
    const QPixmap grabbed = f.panel.grab();
    const QString outPath = QDir(QDir::tempPath()).filePath("cwx_4945_repro_setup_page.png");
    if (grabbed.save(outPath))
        std::printf("saved repro screenshot to %s (%dx%d)\n",
                    qPrintable(outPath), grabbed.width(), grabbed.height());
    else
        std::printf("failed to save repro screenshot to %s\n", qPrintable(outPath));

    // f.panel is a stack member of Fixture, not heap-owned — detach it from
    // the splitter before host's children get destroyed, or Qt tries to
    // `delete` a non-heap pointer when the splitter is torn down.
    f.panel.setParent(nullptr);
    delete host;
}

// CONSTRUCTED callsigns and macro text: they exercise the DX call box and
// the placeholder path through the panel only.
void testDxCallBoxFillsCallPlaceholder()
{
    Fixture f;
    QPushButton *send = nullptr, *live = nullptr, *setup = nullptr;
    QTextEdit* input = nullptr;
    if (!requireSendWidgets(f, send, live, setup, input))
        return;
    auto* dxCall = f.panel.findChild<QLineEdit*>(QStringLiteral("cwxDxCallEdit"));
    auto* dxClear = f.panel.findChild<QPushButton*>(QStringLiteral("cwxDxCallClear"));
    const bool present = dxCall && dxClear && !dxCall->accessibleName().isEmpty()
        && !dxClear->accessibleName().isEmpty();
    report("DX call box and its clear button are present and named", present);
    if (!present) return;

    const QString sendCall5nn = QStringLiteral("cwx send \"K1ABC/P") + QChar(0x7f) + QStringLiteral("5NN\" ");
    const QString sendCallTu = QStringLiteral("cwx send \"K1ABC/P") + QChar(0x7f) + QStringLiteral("TU\" ");

    setup->click();
    QTextEdit* f1 = macroEdit(f.panel, 1);
    QPushButton* f1Button = buttonByText(f.panel, "F1");
    if (!f1 || !f1Button) { report("F1 macro row is reachable", false); return; }
    f1->setPlainText("{CALL} 5NN");
    QCoreApplication::processEvents();

    f.commands.clear();
    f1Button->click();
    report("a {CALL} macro with an empty DX call box sends nothing and paints no bubble",
           f.commands.isEmpty() && f.panel.historyBubbleCount() == 0);

    dxCall->insert(QStringLiteral("k1abc/p"));
    report("typing in the box uppercases the model's DX call and its display",
           f.model.dxCall() == QLatin1String("K1ABC/P") && dxCall->text() == QLatin1String("K1ABC/P"));
    dxCall->setCursorPosition(2);
    dxCall->insert(QStringLiteral("-"));
    report("invalid input leaves the DX call and caret in place",
           dxCall->text() == QLatin1String("K1ABC/P") && dxCall->cursorPosition() == 2);

    f1Button->click();
    const CwxBubble* bubble = f.panel.pendingBubble();
    report("the F1 macro is sent with the DX call in place of {CALL}",
           f.commands.size() == 1 && f.commands.first().startsWith(sendCall5nn));
    report("the bubble shows the text as keyed",
           bubble && bubble->text() == QLatin1String("K1ABC/P 5NN") && f.panel.historyBubbleCount() == 1);

    f.commands.clear();
    send->click();   // back to the Send view; the editor is empty, nothing is sent
    input->setPlainText("{CALL} TU");
    send->click();
    report("typed text is sent with the DX call in place of {CALL}, and the editor clears",
           f.commands.size() == 1 && f.commands.first().startsWith(sendCallTu)
               && input->toPlainText().isEmpty());

    dxClear->click();
    report("the clear button empties the box and the model's DX call",
           f.model.dxCall().isEmpty() && dxCall->text().isEmpty());

    f.commands.clear();
    input->setPlainText("{CALL} TU");
    send->click();
    report("typed {CALL} text with no DX call is not sent and stays in the editor",
           f.commands.isEmpty() && input->toPlainText() == QLatin1String("{CALL} TU")
               && f.panel.historyBubbleCount() == 2);

    const QString portableCall = QStringLiteral("ABCD/KH6ABCD/QRPP");
    f.model.setDxCall(portableCall);
    report("the longest decoded callsign fits in the DX call field",
           dxCall->text() == portableCall && dxCall->toolTip() == portableCall);
    dxCall->setText(QStringLiteral("w1aw"));
    report("a programmatic edit updates the model and display",
           f.model.dxCall() == QLatin1String("W1AW") && dxCall->text() == QLatin1String("W1AW"));
}

// A keyboard or MIDI "CWX Macro" follows the panel's F-key rules: refused
// while the TX slice is not in a CW mode or the keyer cannot send.
void testFireMacroFollowsFKeyRules()
{
    Fixture fixture;
    QString mode = QStringLiteral("USB");
    bool sendable = true;
    fixture.panel.setTxModeProvider([&mode] { return mode; });
    fixture.model.setSendAvailability([&sendable] { return sendable; });
    const TxController::Input input;
    report("macro refused while the TX slice is in USB", !fixture.panel.fireMacro(0, input));
    mode = QStringLiteral("CW");
    report("macro accepted while the TX slice is in CW", fixture.panel.fireMacro(0, input));
    sendable = false;
    report("macro refused while the keyer cannot send", !fixture.panel.fireMacro(0, input));
    sendable = true;
    report("an out-of-range macro index is refused", !fixture.panel.fireMacro(12, input));
}

void testSpeedStepPersistence()
{
    auto& settings = AppSettings::instance();
    const QString settingsKey = QStringLiteral("CwxPanel");
    settings.setValue(settingsKey, QStringLiteral("{\"speedStep\":3,\"fixtureField\":true}"));
    settings.save();
    const auto savedStep = [&] {
        settings.load();
        const auto stored = QJsonDocument::fromJson(settings.value(settingsKey).toByteArray()).object();
        report("saving the step preserves other CWX settings",
               stored.value(QStringLiteral("fixtureField")).toBool());
        return stored.value(QStringLiteral("speedStep")).toInt();
    };
    const auto stepSpin = [](CwxPanel& panel) {
        return panel.findChild<QSpinBox*>(QStringLiteral("cwxSpeedStepSpin"));
    };
    {
        int finished = 0;
        Fixture fixture;
        QSpinBox* step = stepSpin(fixture.panel);
        report("CWX setup exposes the speed-step editor", step != nullptr);
        if (!step) {
            return;
        }
        QObject::connect(step, &QSpinBox::editingFinished, step, [&finished] { ++finished; });
        step->setValue(5);
        step->setValue(8);
        report("speed-step edits take effect in the active model", fixture.model.speedStep() == 8);
        report("pending speed-step edits leave the previous persisted value until the batch flushes",
               savedStep() == 3);
        QEventLoop wait;
        QTimer::singleShot(500, &wait, &QEventLoop::quit);
        wait.exec();
        report("the last speed step is saved without a focus-out or Enter",
               finished == 0 && savedStep() == 8);
        step->setValue(9);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r");
        QCoreApplication::sendEvent(step, &enter);
        report("pressing Enter saves the pending step at once", finished == 1 && savedStep() == 9);
    }
    {
        Fixture fixture;
        QSpinBox* step = stepSpin(fixture.panel);
        report("reopened CWX reads the most recently saved step", step && step->value() == 9);
        if (!step) {
            return;
        }
        step->setValue(11);
    }
    report("destroying the panel saves a pending speed step immediately", savedStep() == 11);
}

void testPracticeButtonTogglesModelAndTint()
{
    Fixture f;
    f.panel.resize(420, 640);
    f.panel.show();
    QPushButton* practice = f.panel.findChild<QPushButton*>(QStringLiteral("cwxPracticeBtn"));
    QTextEdit* input = inputEdit(f.panel);
    report("practice button exists and starts unchecked",
           practice && practice->isCheckable() && !practice->isChecked() && !f.model.practiceMode());
    if (!practice || !input) { return; }
    const QString offPlaceholder = input->placeholderText();
    const QString shotDir = qEnvironmentVariable("AETHER_CWX_SHOT_DIR");
    if (!shotDir.isEmpty()) { f.panel.grab().save(QDir(shotDir).filePath("cwx_practice_off.png")); }

    practice->click();
    report("clicking Practice turns the model's practice mode on", f.model.practiceMode());
    report("practice changes the input's placeholder and tint",
           input->placeholderText() != offPlaceholder
           && input->styleSheet().contains(QStringLiteral("2px solid")));
    if (!shotDir.isEmpty()) { f.panel.grab().save(QDir(shotDir).filePath("cwx_practice_on.png")); }

    f.model.setPracticeMode(false);
    report("a model-side change unchecks the button and clears the tint",
           !practice->isChecked() && input->placeholderText() == offPlaceholder
           && !input->styleSheet().contains(QStringLiteral("2px solid")));
}

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("aether-cwx-panel-test"));
    if (!settingsProfile.isValid()) {
        return 1;
    }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    std::printf("CWX panel behavior test harness\n\n");

    testLiveButtonTogglesOff();
    testPracticeButtonTogglesModelAndTint();
    testDisplayNameCanFollowTheRadioFamily();
    testIcomEightSlotStoredMacrosAndCap();
    testSimpleKeyerDoesNotExpandSpeedModifiers();
    testSendButtonSendsWhenLiveOff();
    testLiveQuotePreservesEditorText();
    testEnterStillSendsWhenLiveOff();
    testSendButtonTurnsLiveOffWithoutDuplicateSend();
    testSetupTurnsLiveOff();
    testResendPreservesSpeedModifiers();
    testSetupPageUnaffectedAtNormalWindowHeight();
    testMacroEditAndFKeyClickStillWorkThroughScrollArea();
    testDxCallBoxFillsCallPlaceholder();
    reproduceIssue4945MinimizedHeight();
    testFireMacroFollowsFKeyRules();
    testSpeedStepPersistence();

    std::printf("\n%s\n",
                g_failed == 0
                    ? "All tests passed."
                    : (std::to_string(g_failed) + " test(s) failed.").c_str());
    return g_failed == 0 ? 0 : 1;
}
