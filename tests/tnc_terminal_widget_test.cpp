#include <QInputMethodEvent>
#include "gui/TncTerminalWidget.h"

#include "TestSettingsProfile.h"

#include <QAccessible>
#include <QAccessibleTextInterface>
#include <QApplication>
#include <QClipboard>
#include <QKeyEvent>
#include <QSignalSpy>
#include <QtTest>

using namespace AetherSDR;

namespace {

struct CapturedA11yEvent {
    QAccessible::Event type{QAccessible::InvalidEvent};
    QString text;
    int position{-1};
};

QList<CapturedA11yEvent>* g_a11yLog = nullptr;
QAccessible::UpdateHandler g_prevA11yHandler = nullptr;

void captureA11yHandler(QAccessibleEvent* ev)
{
    if (g_a11yLog && ev) {
        CapturedA11yEvent item;
        item.type = ev->type();
        if (ev->type() == QAccessible::TextInserted) {
            const auto* ins = static_cast<const QAccessibleTextInsertEvent*>(ev);
            item.text = ins->textInserted();
            item.position = ins->changePosition();
        }
        g_a11yLog->append(item);
    }
    if (g_prevA11yHandler) {
        g_prevA11yHandler(ev);
    }
}

} // namespace

class TncTerminalWidgetTest : public QObject {
    Q_OBJECT

private slots:
    void leavingConverseDropsStagedText();
    void inputMethodStagesLatinText();
    void keyboardLayoutCharactersAreText();
    void commandModePasteDoesNotSubmitWithoutEnter();
    void converseModePasteRequiresEnterAndConfirmsLargeSend();
    void converseModePasteStopsLoopOnEscapeLine();
    void ctrlCEscapesConverseWithoutSubmittingStagedPaste();
    void accessibilityTextInterfaceAndAnnouncements();
    void ctrlWDeletesWordAcrossPlatforms();
    void fixedEightyColumnWrapOnWideViewport();
};

void TncTerminalWidgetTest::commandModePasteDoesNotSubmitWithoutEnter()
{
    TncTerminalWidget widget;
    widget.resize(800, 480);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    QSignalSpy submitted(&widget, &TncTerminalWidget::lineSubmitted);
    QApplication::clipboard()->setText(QStringLiteral("DISP\nC N0CALL\nMH"));

    widget.pasteClipboard();
    QCOMPARE(submitted.count(), 0);
    QCOMPARE(widget.inputText(), QStringLiteral("DISP C N0CALL MH"));

    QTest::keyClick(&widget, Qt::Key_Return);
    QCOMPARE(submitted.count(), 1);
    QCOMPARE(submitted.at(0).at(0).toString(), QStringLiteral("DISP C N0CALL MH"));
}

void TncTerminalWidgetTest::converseModePasteRequiresEnterAndConfirmsLargeSend()
{
    TncTerminalWidget widget;
    widget.resize(800, 480);
    widget.setMode(TncTerminal::Mode::Converse);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    TncTerminal::AirtimeEstimate lastEstimate;
    int confirmCalls = 0;
    bool confirmAnswer = false;
    widget.setAirtimeEstimator([](const QString& text) {
        TncTerminal::AirtimeEstimate est;
        const QStringList lines = text.split(QLatin1Char('\n'));
        est.lines = lines.size();
        for (const QString& l : lines) {
            const int len = static_cast<int>(l.size());
            est.bytes += len + 1;
            est.frames += std::max(1, (len + 1 + 63) / 64);
        }
        est.estimatedMs = est.frames * 8000;
        return est;
    });
    widget.setLargeSendConfirmer([&](const TncTerminal::AirtimeEstimate& est) {
        ++confirmCalls;
        lastEstimate = est;
        return confirmAnswer;
    });

    QSignalSpy submitted(&widget, &TncTerminalWidget::lineSubmitted);

    // Small 2-line paste: no submit on paste, submits on Enter without prompting.
    QApplication::clipboard()->setText(QStringLiteral("Line one\nLine two\r\n"));
    widget.pasteClipboard();
    QCOMPARE(submitted.count(), 0);
    QCOMPARE(confirmCalls, 0);

    QTest::keyClick(&widget, Qt::Key_Return);
    QCOMPARE(confirmCalls, 0);
    QCOMPARE(submitted.count(), 2);
    QCOMPARE(submitted.at(0).at(0).toString(), QStringLiteral("Line one"));
    QCOMPARE(submitted.at(1).at(0).toString(), QStringLiteral("Line two"));
    submitted.clear();

    // Large 10-line paste: no submit on paste, prompts on Enter with airtime estimate.
    QStringList tenLines;
    for (int i = 1; i <= 10; ++i) {
        tenLines.append(QStringLiteral("Converse line number %1 with enough text").arg(i));
    }
    QApplication::clipboard()->setText(tenLines.join(QLatin1Char('\n')));
    widget.pasteClipboard();
    QCOMPARE(submitted.count(), 0);
    QCOMPARE(confirmCalls, 0);

    // Declining confirmation sends nothing and preserves the staged edit text.
    confirmAnswer = false;
    QTest::keyClick(&widget, Qt::Key_Return);
    QCOMPARE(confirmCalls, 1);
    QCOMPARE(lastEstimate.lines, 10);
    QVERIFY(lastEstimate.frames >= 10);
    QVERIFY(lastEstimate.estimatedMs >= 80000);
    QCOMPARE(submitted.count(), 0);
    QVERIFY(!widget.inputText().isEmpty());

    // Confirming transmits all 10 staged lines.
    confirmAnswer = true;
    QTest::keyClick(&widget, Qt::Key_Return);
    QCOMPARE(confirmCalls, 2);
    QCOMPARE(submitted.count(), 10);
    QCOMPARE(submitted.at(0).at(0).toString(), tenLines.first());
    QCOMPARE(submitted.at(9).at(0).toString(), tenLines.last());
    QVERIFY(widget.inputText().isEmpty());
}

void TncTerminalWidgetTest::converseModePasteStopsLoopOnEscapeLine()
{
    TncTerminalWidget widget;
    widget.resize(800, 480);
    widget.setMode(TncTerminal::Mode::Converse);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    // Mirror TncTerminal::submitLine -> enterCommandMode -> refreshTerminalStatus
    // synchronously switching the widget out of Converse on a lone '~' line.
    QStringList seen;
    QObject::connect(&widget, &TncTerminalWidget::lineSubmitted, [&](const QString& line) {
        seen.append(line);
        if (line == QLatin1String("~")) {
            widget.setMode(TncTerminal::Mode::Command);
        }
    });

    QApplication::clipboard()->setText(QStringLiteral("a\n~\nCONOK ON"));
    widget.pasteClipboard();
    QCOMPARE(seen.count(), 0);

    QTest::keyClick(&widget, Qt::Key_Return);
    QCOMPARE(seen, QStringList({QStringLiteral("a"), QStringLiteral("~")}));
    QCOMPARE(widget.mode(), TncTerminal::Mode::Command);

    // Same guard for a confirmed 4-line paste with a trailing CONNECT/BYE.
    seen.clear();
    widget.setMode(TncTerminal::Mode::Converse);
    widget.setLargeSendConfirmer([](const TncTerminal::AirtimeEstimate&) { return true; });
    QApplication::clipboard()->setText(QStringLiteral("hello\n~\nC N0CALL\nBYE"));
    widget.pasteClipboard();
    QTest::keyClick(&widget, Qt::Key_Return);
    QCOMPARE(seen, QStringList({QStringLiteral("hello"), QStringLiteral("~")}));
    QCOMPARE(widget.mode(), TncTerminal::Mode::Command);
}

void TncTerminalWidgetTest::ctrlCEscapesConverseWithoutSubmittingStagedPaste()
{
    TncTerminalWidget widget;
    widget.resize(800, 480);
    widget.setMode(TncTerminal::Mode::Converse);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    QSignalSpy submitted(&widget, &TncTerminalWidget::lineSubmitted);
    QSignalSpy escaped(&widget, &TncTerminalWidget::escapeRequested);

    QApplication::clipboard()->setText(QStringLiteral("A\nB\nC\nD\nE"));
    widget.pasteClipboard();
    QCOMPARE(submitted.count(), 0);

#ifdef Q_OS_MACOS
    const Qt::KeyboardModifier ctrlMod = Qt::MetaModifier;
#else
    const Qt::KeyboardModifier ctrlMod = Qt::ControlModifier;
#endif
    QTest::keyClick(&widget, Qt::Key_C, ctrlMod);
    QCOMPARE(escaped.count(), 1);
    QCOMPARE(submitted.count(), 0);
    QVERIFY(widget.inputText().isEmpty());
}

void TncTerminalWidgetTest::accessibilityTextInterfaceAndAnnouncements()
{
    TncTerminalWidget widget;
    widget.resize(800, 480);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(&widget);
    QVERIFY(iface != nullptr);
    QCOMPARE(iface->role(), QAccessible::EditableText);
    QAccessibleTextInterface* textIface = iface->textInterface();
    QVERIFY(textIface != nullptr);

    QList<CapturedA11yEvent> events;
    g_a11yLog = &events;
    g_prevA11yHandler = QAccessible::installUpdateHandler(captureA11yHandler);
    auto restore = qScopeGuard([] {
        QAccessible::installUpdateHandler(g_prevA11yHandler);
        g_prevA11yHandler = nullptr;
        g_a11yLog = nullptr;
    });

    widget.appendPeerBytes(QByteArray("Welcome to W7XYZ BBS\r\n"));
    QTest::qWait(200);

    const QString propText = widget.property("plainText").toString();
    QVERIFY(propText.contains(QLatin1String("Welcome to W7XYZ BBS")));
    const QString a11yText = textIface->text(0, textIface->characterCount());
    QCOMPARE(a11yText, propText);

    bool sawInsert = false;
    for (const auto& ev : events) {
        if (ev.type == QAccessible::TextInserted
            && ev.text.contains(QLatin1String("Welcome to W7XYZ BBS"))) {
            sawInsert = true;
            break;
        }
    }
    QVERIFY(sawInsert);
}

void TncTerminalWidgetTest::ctrlWDeletesWordAcrossPlatforms()
{
    TncTerminalWidget widget;
    widget.resize(800, 480);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    QTest::keyClicks(&widget, QStringLiteral("abc def"));
    QCOMPARE(widget.inputText(), QStringLiteral("abc def"));

#ifdef Q_OS_MACOS
    const Qt::KeyboardModifier ctrlMod = Qt::MetaModifier;
#else
    const Qt::KeyboardModifier ctrlMod = Qt::ControlModifier;
#endif
    QKeyEvent overrideEv(QEvent::ShortcutOverride, Qt::Key_W, ctrlMod);
    QApplication::sendEvent(&widget, &overrideEv);
    QVERIFY(overrideEv.isAccepted());

    QTest::keyClick(&widget, Qt::Key_W, ctrlMod);
    QCOMPARE(widget.inputText(), QStringLiteral("abc "));
}

void TncTerminalWidgetTest::fixedEightyColumnWrapOnWideViewport()
{
    TncTerminalWidget widget;
    widget.resize(1400, 600);
    widget.setMode(TncTerminal::Mode::Converse);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    widget.appendPeerBytes(QByteArray(160, 'A'));
    const QStringList lines = widget.plainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(lines.size(), 2);
    QCOMPARE(lines.at(0).size(), 80);
    QCOMPARE(lines.at(1).size(), 80);
}

void TncTerminalWidgetTest::leavingConverseDropsStagedText()
{
    TncTerminalWidget widget;
    widget.resize(800, 480);
    widget.setMode(TncTerminal::Mode::Converse);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));

    QSignalSpy submitted(&widget, &TncTerminalWidget::lineSubmitted);
    QApplication::clipboard()->setText(QStringLiteral("C N0CALL\nsee you"));
    widget.pasteClipboard();
    widget.setMode(TncTerminal::Mode::Command); // the link dropped
    QVERIFY(widget.inputText().isEmpty());

    QTest::keyClick(&widget, Qt::Key_Return);
    for (const QList<QVariant>& args : submitted) {
        QVERIFY(args.at(0).toString().isEmpty());
    }
}

void TncTerminalWidgetTest::keyboardLayoutCharactersAreText()
{
    for (auto mode : {TncTerminal::Mode::Command, TncTerminal::Mode::Converse}) {
        TncTerminalWidget widget;
        widget.setMode(mode);
        QSignalSpy submitted(&widget, &TncTerminalWidget::lineSubmitted);
        QSignalSpy escaped(&widget, &TncTerminalWidget::escapeRequested);
        QSignalSpy cleared(&widget, &TncTerminalWidget::clearRequested);
        const auto type = [&](int key, Qt::KeyboardModifiers mods, const QString& text) {
            QKeyEvent event(QEvent::KeyPress, key, mods, text);
            QApplication::sendEvent(&widget, &event);
        };
#ifdef Q_OS_MACOS
        constexpr auto layout = Qt::AltModifier; // Option
        type(Qt::Key_L, layout, QStringLiteral("@"));
#else
        constexpr auto layout = Qt::ControlModifier | Qt::AltModifier; // AltGr
        type(Qt::Key_Q, layout, QStringLiteral("@"));
#endif
        QCOMPARE(widget.inputText(), QStringLiteral("@"));
        type(Qt::Key_Backslash, layout, QStringLiteral("\\"));
        // These keys have separate terminal shortcuts with physical Ctrl.
        type(Qt::Key_L, layout, QStringLiteral("ł"));
        type(Qt::Key_C, layout, QStringLiteral("ć"));
        type(Qt::Key_C, layout | Qt::ShiftModifier, QStringLiteral("Ć"));
        type(Qt::Key_Q, Qt::GroupSwitchModifier, QStringLiteral("@"));
        QCOMPARE(widget.inputText(), QStringLiteral("@\\łćĆ@"));
        QCOMPARE(cleared.count(), 0);
        QCOMPARE(escaped.count(), 0);
        QCOMPARE(submitted.count(), 0);
    }
}

void TncTerminalWidgetTest::inputMethodStagesLatinText()
{
    TncTerminalWidget widget;
    QSignalSpy submitted(&widget, &TncTerminalWidget::lineSubmitted);
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("été\r\nLOG ON"));
    QApplication::sendEvent(&widget, &commit);
    QCOMPARE(widget.inputText(), QStringLiteral("été LOG ON"));
    QCOMPARE(submitted.count(), 0);
    QInputMethodQueryEvent query(Qt::ImCursorRectangle | Qt::ImCursorPosition);
    QApplication::sendEvent(&widget, &query);
    QCOMPARE(query.value(Qt::ImCursorPosition).toInt(), widget.inputText().size());
    QVERIFY(query.value(Qt::ImCursorRectangle).toRect().isValid());
}

int main(int argc, char** argv)
{
    const TestSettingsProfile settingsProfile(
        QStringLiteral("tnc_terminal_widget_test"));
    QApplication app(argc, argv);
    TncTerminalWidgetTest tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "tnc_terminal_widget_test.moc"
