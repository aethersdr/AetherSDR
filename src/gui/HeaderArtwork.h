#pragma once

#include <QSize>
#include <Qt>

#include <functional>

class QPainter;
class QWidget;

namespace AetherSDR {

// Lets a Plasma Style draw the main window's bars and the strips behind titles
// (RFC #8394). The bars ask through this, so they need nothing else of the artwork.
struct HeaderArtwork {
    // `onPanel`: the bar lies on the style's panel. Otherwise nothing lies below
    // it and the whole bar must be filled. False: the style has no such artwork.
    using Painter = std::function<bool(QPainter&, const QWidget* bar, bool onPanel)>;

    static Painter& painter()
    {
        static Painter installed;
        return installed;
    }
    static bool paint(QPainter& p, const QWidget* bar, bool onPanel)
    {
        return painter() && painter()(p, bar, onPanel);
    }

    // The whole ground of the title bar (top edge) or status bar (bottom edge).
    using BarPainter =
        std::function<bool(QPainter&, const QWidget* scope, const QSize&, Qt::Edge)>;

    static BarPainter& barPainter()
    {
        static BarPainter installed;
        return installed;
    }
    static bool paintBar(QPainter& p, const QWidget* scope, const QSize& size, Qt::Edge edge)
    {
        return barPainter() && barPainter()(p, scope, size, edge);
    }
};

} // namespace AetherSDR
