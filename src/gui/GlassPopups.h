#pragma once

#include <QObject>

class QApplication;
class QDialog;

namespace AetherSDR {

// Clear Obsidian for every pop-up that is not a window of its own class:
// message boxes, text prompts and the small dialogs built where they are used.
// A plain QDialog uses the glass ground, header and keys when its dialog
// scope has glass. On a flat theme it keeps its own style and button icons.
//
// It dresses the widget in place. A QMessageBox stays one, so its result, its
// default and Escape buttons, its modality and its screen-reader role are
// whatever the caller set up. CanonWindow and PersistentDialog bring their own
// glass and are left alone, as are the file and font choosers. Menus that bring
// no look of their own go to GlassMenus.h, and every drop-down, check box and
// radio button of the app goes to GlassControls.h.
//
// An open pop-up changes colors and icons with the theme. It keeps its current
// frame until it closes so a theme change cannot replace a live modal handle.
class GlassPopups : public QObject {
    Q_OBJECT

public:
    static void install(QApplication* app);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    explicit GlassPopups(QObject* parent) : QObject(parent) {}
    static void dress(QDialog* dialog);
};

}  // namespace AetherSDR
