#pragma once

#include <QPixmap>
#include <QString>
#include <QWidget>

class QComboBox;

// The panadapter's button strip and its panels as Clear Obsidian glass, like
// the VFO flag. Themes without `style.chrome` "2027" keep the flat look.
namespace AetherSDR::panmenu {

// `flat` and `glass` are theme templates; the theme picks one. Call again to
// restyle a control, and reskin() its root after a theme change.
void skin(QWidget* control, const QString& flat, const QString& glass);
void skinCombo(QComboBox* combo);
void skinSlider(QWidget* slider);
void reskin(QWidget* root);

enum class Lit { Blue, Green };

// The glass templates. `padding` is a QSS value.
QString keySheet(int fontPx, Lit lit = Lit::Blue, const QString& padding = QStringLiteral("0"));
// The same for a key that lies right on the waterfall: with a dark ground of its
// own, or a strong signal behind it would drown the text. Build it again when
// the theme changes.
[[nodiscard]] QString floatingKeySheet(const QWidget* scope, int fontPx);
QString bandKeySheet();
QString openKeySheet(int fontPx);          // its panel is open
QString amberKeySheet(int fontPx);         // starts something, such as a sweep
QString swatchSheet(const QString& colorHex);
QString labelSheet(int fontPx, bool bold = false);
QString valueSheet(int fontPx);
QString headingSheet(int fontPx);
QString ruleSheet();
QString checkSheet(int fontPx, bool amber = false);
QString amberLabelSheet(int fontPx);
QString amberFieldSheet(int fontPx);
QString scrollBarSheet();

// The pane itself, kept as a picture until its size or the theme changes.
class GlassCard {
public:
    // False, and nothing drawn, on a flat theme.
    bool paint(QWidget* widget);
    void reset() { m_pixmap = {}; }

private:
    QPixmap m_pixmap;
};

class GlassPanel : public QWidget {
public:
    explicit GlassPanel(QWidget* parent);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    GlassCard m_card;
};

} // namespace AetherSDR::panmenu
