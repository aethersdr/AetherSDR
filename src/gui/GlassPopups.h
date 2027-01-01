#pragma once

#include <QObject>

class QApplication;
class QDialog;

namespace AetherSDR {

// Clear Obsidian for every pop-up that is not a window of its own class:
// message boxes, text prompts and the small dialogs built where they are used.
// On a theme whose `dialog` scope is glass (GlassGround::active), a plain
// QDialog is dressed once, as it is first shown: the glass ground and header,
// glass keys, and the names these dialogs already share (title, body,
// primaryButton, disconnectButton). On any other theme nothing is touched.
//
// It dresses the widget in place. A QMessageBox stays one, so its result, its
// default and Escape buttons, its modality and its screen-reader role are
// whatever the caller set up. CanonWindow and PersistentDialog bring their own
// glass and are left alone, as are the file, color and font choosers.
//
// A pop-up that is open when the theme loses its glass gets its own sheet back
// and keeps its frameless header until it closes.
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
