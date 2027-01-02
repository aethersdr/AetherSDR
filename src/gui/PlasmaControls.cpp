#include "PlasmaControls.h"

#include "CanonWindow.h"
#include "HeaderArtwork.h"
#include "PlasmaArtwork.h"
#include "PlasmaPanel.h"
#include "PlasmaSheet.h"
#include "PlasmaStyle.h"
#include "SliceColorManager.h"
#include "core/LogManager.h"
#include "core/ThemeManager.h"

#include <QApplication>
#include <QCache>
#include <QPointer>
#include <QScopedValueRollback>
#include <QWidget>

#include <memory>
#include <optional>

namespace AetherSDR {
namespace {

// Widgets ask for their sheet again each time they are shown.
constexpr int kKeptSheets = 4096;

struct State {
    QString path;                  // the style in use, or empty
    QPointer<PlasmaStyle> style;   // owned by the application
    QCache<QString, QString> sheets{kKeptSheets};
    bool filtering{false};
};

State& state()
{
    static State s;
    return s;
}

void followTheme()
{
    State& s = state();
    ThemeManager& themes = ThemeManager::instance();
    s.sheets.clear();
    PlasmaPanel::forgetHeadings();
    const QString path =
        themes.isArtworkTheme(themes.activeTheme()) ? themes.activeThemePath() : QString();
    if (path == s.path || !s.style) {
        return;
    }
    s.path = path;
    std::optional<PlasmaThemePackage> theme;
    if (!path.isEmpty()) {
        QString error;
        theme = PlasmaThemePackage::load(path, &error);
        if (!theme) {
            qCWarning(lcGui) << "Theme artwork could not be opened:" << error;
        }
    }
    if (!theme || !theme->hasArtwork()) {
        s.style->setArtwork(nullptr);
        return;
    }
    if (!theme->colors().isValid()) {
        theme->setColors(PlasmaColorScheme::fromTokens([&themes](const QString& token) {
            return themes.color(token);
        }));
    }
    auto artwork = std::make_shared<PlasmaArtwork>(std::move(*theme));
    const QList<QColor> backdrop =
        artwork->hasPanel() || artwork->hasBar(Qt::TopEdge) || artwork->hasBar(Qt::BottomEdge)
            ? PlasmaPanel::backdropColors() : QList<QColor>();
    s.style->setArtwork(std::move(artwork), backdrop);
}

QString filterSheet(const QWidget* widget, const QString& sheet)
{
    State& s = state();
    // The filter resolves single values through the same path. A widget with a
    // style of its own would not draw the artwork.
    if (!s.style || !s.style->artwork() || !widget || s.filtering
        || widget->testAttribute(Qt::WA_SetStyle)) {
        return sheet;
    }
    const QScopedValueRollback<bool> busy(s.filtering, true);
    ThemeManager& themes = ThemeManager::instance();
    const QString key = QStringLiteral("%1|%2|%3%4|")
        .arg(themes.containerPathFor(widget), QLatin1String(widget->metaObject()->className()))
        .arg(isOverSpectrum(widget)).arg(widget->isWindow()) + sheet;
    if (const QString* known = s.sheets.object(key)) {
        return *known;
    }
    PlasmaStyle* style = s.style;
    const QString result = plasmaSheet(widget, sheet, {
        [style](PlasmaControl control) { return style->hasArtwork(control); },
        [style](const QColor& ink) { return style->fieldInk(ink); },
        [](const QColor& color) {
            const SliceColorManager& slices = SliceColorManager::instance();
            for (int id = 0; id < kSliceColorCount; ++id) {
                if (slices.activeColor(id).rgb() == color.rgb()) {
                    return true;
                }
            }
            return false;
        },
        [&themes](const QWidget* w, const QString& value) { return themes.resolveFor(w, value); }});
    s.sheets.insert(key, new QString(result));
    return result;
}

} // namespace

PlasmaArtwork* PlasmaControls::artwork()
{
    return state().style ? state().style->artwork() : nullptr;
}

void PlasmaControls::install()
{
    auto* style = new PlasmaStyle;
    state().style = style;
    QApplication::setStyle(style);
    ThemeManager::instance().setArtworkHooks(followTheme, filterSheet);
    CanonGround::instance().setArtwork(&PlasmaPanel::active, &PlasmaPanel::paintGround);
    HeaderArtwork::painter() = &PlasmaPanel::paintHeading;
    HeaderArtwork::barPainter() = &PlasmaPanel::paintBar;
    followTheme();
}

} // namespace AetherSDR
