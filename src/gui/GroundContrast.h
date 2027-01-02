#pragma once

#include <QColor>
#include <QList>
#include <QMargins>

class QPixmap;

namespace AetherSDR {

// Checks every pixel of `ground`, lying on each of the opaque colors `behind`,
// against each of `inks`. Where one of them would have less than `floor` to 1,
// just enough of `window` is laid over that pixel. So one thin bright line in a
// theme's artwork dims where text may cross it, and the rest stays as drawn.
// `margins`, in logical pixels, is the border no text reaches.
void keepReadable(QPixmap* ground, const QMargins& margins, const QList<QColor>& behind,
                  const QColor& window, const QList<QColor>& inks, double floor);

// The darkest and the lightest color then seen; empty when nothing is left
// inside `margins`.
[[nodiscard]] QList<QColor> seenColors(const QPixmap& ground, const QMargins& margins,
                                       const QList<QColor>& behind);

} // namespace AetherSDR
