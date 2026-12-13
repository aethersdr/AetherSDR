#pragma once

#include <QString>
#include <QTextCursor>
#include <QTextEdit>

// One colored run of decoded CW in the decoder pane, header-only so a
// socket-free widget test can drive it (#7302).
//
// RX and TX-side decodes (#2417) share the pane. When the direction changes,
// a separator space goes in first so the two runs do not merge. It must be
// inserted as plain text: insertHtml() of a lone space is parsed as an HTML
// fragment whose whitespace collapses, so nothing would be inserted (#7302).
// An empty pane (None) gets no leading space.
namespace AetherSDR::CwDecodeText {

enum class Source { None, Rx, Tx };

inline void appendHtmlRun(QTextEdit* edit, Source& last, Source run, const QString& html)
{
    edit->moveCursor(QTextCursor::End);
    if (last != Source::None && last != run) {
        edit->insertPlainText(QStringLiteral(" "));
    }
    last = run;
    edit->insertHtml(html);
    edit->moveCursor(QTextCursor::End);
}

} // namespace AetherSDR::CwDecodeText
