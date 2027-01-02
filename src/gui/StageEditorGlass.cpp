#include "StageEditorGlass.h"

#include "EditorFramelessTitleBar.h"
#include "GlassGround.h"

#include <QEvent>
#include <QTimer>

namespace AetherSDR {

namespace {
constexpr char kPlainGround[] = "#08121d";
}

StageEditorGlass::StageEditorGlass(QWidget* editor, EditorFramelessTitleBar* titleBar)
    : QObject(editor), m_editor(editor), m_titleBar(titleBar)
{
    theme::setContainer(editor, QStringLiteral("applet/editor"));
    m_ground = new GlassGround(editor, nullptr, nullptr);
    m_ground->setPlainGround(QColor(kPlainGround));
    editor->installEventFilter(this);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &StageEditorGlass::apply);
    apply();
}

void StageEditorGlass::apply()
{
    ThemeManager::instance().applyStyleSheet(m_editor, GlassGround::bodyRules(m_editor) + QStringLiteral(
        "QWidget { background: {{color.tile.clear|%1}}; color: {{color.tile.ink|#d7e7f2}}; }"
        "QLabel  { background: transparent; color: {{color.tile.inkSoft|#8aa8c0}}; font-size: 11px; }").arg(QLatin1String(kPlainGround))
        // A drop-down list is a window of its own, with no ground below it.
        + (GlassGround::active(m_editor) ? QStringLiteral(
            "QComboBoxPrivateContainer, QComboBox QAbstractItemView { background: {{color.tile.field}}; }") : QString()));
    m_titleBar->setGlass(GlassGround::active(m_editor));
    m_titleBar->setOnPanel(m_ground->showsArtwork());
    matchSurface();
}

// The editors stay alive when closed, so a theme change can find one whose
// window was made for the other kind of ground. An open one keeps its corners
// until it closes.
void StageEditorGlass::matchSurface()
{
    if (!m_editor->isVisible()) {
        GlassGround::remakeWindow(m_editor);
    }
}

bool StageEditorGlass::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_editor && event->type() == QEvent::Hide) {
        QTimer::singleShot(0, this, &StageEditorGlass::matchSurface);
    }
    return QObject::eventFilter(watched, event);
}

}  // namespace AetherSDR
