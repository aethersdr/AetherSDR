#pragma once

#include <QByteArray>
#include <QString>

namespace AetherSDR {

// Makes SVG from a downloaded theme safe to hand to Qt (RFC #8394).
//
// Qt SVG opens the file behind an <image> link, including a Windows network
// path, so nothing from a download reaches it unchecked. The document is
// rebuilt from a list of allowed elements. What survives can only refer to its
// own elements ("#id") or to embedded PNG and JPEG data whose bytes really are
// PNG or JPEG. Entities are expanded with a limit, and the DOCTYPE, scripts,
// animation, filters, patterns and processing instructions are dropped.
//
// Returns an empty array, with the reason in `error`, when the document isn't
// well-formed or is too large, too deep or too expensive to draw.
QByteArray sanitizePlasmaSvg(const QByteArray& svg, QString* error);

} // namespace AetherSDR
