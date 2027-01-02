#pragma once

#include <QObject>

class QWidget;

namespace AetherSDR {

class EditorFramelessTitleBar;
class GlassGround;

// The look of the stage editor windows (EQ, Gate, Compressor, Tube, PooDoo):
// the docked applets' Clear Obsidian glass where the theme's `applet` scope has
// it, and the flat navy window elsewhere. Create it first in the constructor.
class StageEditorGlass : public QObject {
public:
    StageEditorGlass(QWidget* editor, EditorFramelessTitleBar* titleBar);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void apply();
    void matchSurface();

    QWidget*                 m_editor;
    EditorFramelessTitleBar* m_titleBar;
    GlassGround*             m_ground;
};

}  // namespace AetherSDR
