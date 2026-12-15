#pragma once

#include <QFont>
#include <QGlyphRun>
#include <QList>
#include <QString>
#include <QTextLayout>

namespace AetherSDR {

// True when `font`, or a font Qt falls back to for it, can draw all of `text`.
// Lays the text out instead of asking QFontMetrics, so the answer comes from
// the same font selection that paints it. Glyph index 0 is the missing-glyph
// box ("tofu"). Call it on the GUI thread.
inline bool canDrawText(const QFont& font, const QString& text)
{
    QTextLayout layout(text, font);
    layout.beginLayout();
    layout.createLine();
    layout.endLayout();

    const QList<QGlyphRun> runs = layout.glyphRuns();
    if (runs.isEmpty()) {
        return false;
    }
    for (const QGlyphRun& run : runs) {
        const QList<quint32> indexes = run.glyphIndexes();
        if (indexes.isEmpty() || indexes.contains(0u)) {
            return false;
        }
    }
    return true;
}

} // namespace AetherSDR
