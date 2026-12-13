// CW decoder pane: the RX/TX separator space (#2417) is really inserted (#7302).
// Run: QT_QPA_PLATFORM=offscreen ./build/cw_decode_text_run_test
//
// PanadapterApplet's ggmorse RX path (appendCwText) and TX path
// (appendCwTextTx) both append through CwDecodeText::appendHtmlRun. Before
// #7213 they inserted the separator with insertHtml(" "), which a QTextEdit
// collapses as HTML whitespace, so the two runs merged.

#include "gui/CwDecodeTextRun.h"

#include <QApplication>
#include <QString>
#include <QTextEdit>

#include <cstdio>
#include <string>

using AetherSDR::CwDecodeText::Source;
using AetherSDR::CwDecodeText::appendHtmlRun;

namespace {

int g_failed = 0;

void expectEq(const char* name, const QString& actual, const QString& expected)
{
    if (actual == expected) {
        std::printf("[PASS] %s\n", name);
        return;
    }
    ++g_failed;
    std::printf("[FAIL] %s: got \"%s\", expected \"%s\"\n", name,
                actual.toUtf8().constData(), expected.toUtf8().constData());
}

// The same span shape PanadapterApplet builds.
QString span(const char* color, const QString& text)
{
    return QStringLiteral("<span style=\"color:%1\">%2</span>")
        .arg(QLatin1String(color), text.toHtmlEscaped());
}

void rx(QTextEdit& edit, Source& last, const QString& text)
{
    appendHtmlRun(&edit, last, Source::Rx, span("#00ff00", text));
}

void tx(QTextEdit& edit, Source& last, const QString& text)
{
    appendHtmlRun(&edit, last, Source::Tx, span("#5fc8ff", text));
}

void txThenRx()
{
    QTextEdit edit;
    Source last = Source::None;
    tx(edit, last, QStringLiteral("CQ"));
    rx(edit, last, QStringLiteral("DE"));
    expectEq("TX then RX is separated by a space", edit.toPlainText(), QStringLiteral("CQ DE"));
}

void rxThenTx()
{
    QTextEdit edit;
    Source last = Source::None;
    rx(edit, last, QStringLiteral("K1ABC"));
    tx(edit, last, QStringLiteral("TU"));
    expectEq("RX then TX is separated by a space", edit.toPlainText(), QStringLiteral("K1ABC TU"));
}

void emptyPaneHasNoLeadingSpace()
{
    QTextEdit edit;
    Source last = Source::None;
    tx(edit, last, QStringLiteral("CQ"));
    expectEq("TX into an empty pane has no leading space", edit.toPlainText(), QStringLiteral("CQ"));

    QTextEdit rxEdit;
    Source rxLast = Source::None;
    rx(rxEdit, rxLast, QStringLiteral("CQ"));
    expectEq("RX into an empty pane has no leading space", rxEdit.toPlainText(), QStringLiteral("CQ"));
}

void sameDirectionRunsJoin()
{
    QTextEdit edit;
    Source last = Source::None;
    rx(edit, last, QStringLiteral("CQ"));
    rx(edit, last, QStringLiteral("CQ"));
    tx(edit, last, QStringLiteral("DE"));
    tx(edit, last, QStringLiteral("W1AW"));
    rx(edit, last, QStringLiteral("R"));
    expectEq("only a direction change adds a space", edit.toPlainText(),
             QStringLiteral("CQCQ DEW1AW R"));
}

} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    txThenRx();
    rxThenTx();
    emptyPaneHasNoLeadingSpace();
    sameDirectionRunsJoin();

    std::printf("%s\n",
                g_failed == 0
                    ? "All tests passed."
                    : (std::to_string(g_failed) + " test(s) failed.").c_str());
    return g_failed == 0 ? 0 : 1;
}
