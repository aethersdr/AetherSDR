#pragma once

#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QMainWindow>
#include <QMargins>
#include <QStatusBar>

namespace AetherSDR {

// Qt splits a shortage among all siblings, even below their minimum
// hints. Group the other controls so the trailing clock keeps its full
// width without increasing the window floor on a narrow screen.
inline QHBoxLayout* initStatusBarRow(QHBoxLayout* row)
{
    row->setContentsMargins(6, 0, 6, 0);
    row->setSpacing(6);
    auto* controls = new QHBoxLayout;
    row->addLayout(controls, 1);
    return controls;
}

inline bool updateStationLabelMinimumWidth(QLabel* label)
{
    label->ensurePolished();
    const int minimumWidth = label->sizeHint().width() + 2;
    if (label->minimumWidth() == minimumWidth) {
        return false;
    }
    label->setMinimumWidth(minimumWidth);
    return true;
}

// The window floor below which the status row is never protected.
constexpr int kStatusBarBaseWindowMinimumWidth = 1024;

// Messages do not hide the permanent row, so its width is valid during a notice.
// The row may stop the window shrinking past where it fits, but never sets a
// floor above the window's current width: a row that already does not fit
// leaves the base floor, so the window neither grows nor stops shrinking (#7746).
inline void updateStatusBarWindowMinimum(QMainWindow* window, QWidget* row,
                                         QWidget* sizeGrip, bool minimalMode, int screenWidthCap)
{
    QStatusBar* bar = window->statusBar();
    if (minimalMode || !row || bar->isHidden()) {
        return;
    }
    if (QLayout* layout = row->layout()) {
        layout->activate();
    }
    row->updateGeometry();
    bar->updateGeometry();
    const int sizeGripAllowance = sizeGrip && sizeGrip->isVisible() ? sizeGrip->width() + 4 : 4;
    // The contents margins (the Windows 11 non-client band) come off the row's
    // width, and the grip sits inside them. 0 on every other platform.
    const QMargins margins = window->contentsMargins();
    const int statusMinWidth = row->minimumSizeHint().width() + sizeGripAllowance
        + margins.left() + margins.right();
    int minimumWidth = qBound(kStatusBarBaseWindowMinimumWidth, statusMinWidth,
                              qMax(kStatusBarBaseWindowMinimumWidth, screenWidthCap));
    if (minimumWidth > window->width()) {
        minimumWidth = kStatusBarBaseWindowMinimumWidth;
    }
    window->setMinimumSize(minimumWidth, qMax(400, window->minimumHeight()));
}

} // namespace AetherSDR
