#include "TestEventLoop.h"
#include "TestSettingsProfile.h"
#include "core/ThemeManager.h"
#include "core/AppSettings.h"
#include "gui/GuardedSlider.h"
#include "gui/LogSyntaxHighlighter.h"
#include "gui/Theme.h"

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QGradient>
#include <QHeaderView>
#include <QHoverEvent>
#include <QImage>
#include <QLabel>
#include <QRegularExpression>
#include <QSlider>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace AetherSDR;

static int g_failures = 0;

#define EXPECT_TRUE(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d  expected (%s) to be true\n", \
                     __FILE__, __LINE__, #cond); \
        ++g_failures; \
    } \
} while (0)

#define EXPECT_EQ(actual, expected) do { \
    auto a_ = (actual); auto e_ = (expected); \
    if (!(a_ == e_)) { \
        std::fprintf(stderr, "FAIL %s:%d\n", __FILE__, __LINE__); \
        ++g_failures; \
    } \
} while (0)

namespace {

// Counts hover events that reach the slider's own event() dispatch --
// i.e., that were NOT intercepted by an installed SliderHoverSuppressor
// filter first. Proves the suppression is a delivery-level interception,
// which (unlike the original attribute-clearing approach) doesn't care
// how or when Qt::WA_Hover itself got set (#4869 review, NF0T).
class HoverCountingSlider : public QSlider {
public:
    using QSlider::QSlider;
    int hoverEventsSeen = 0;
    bool event(QEvent* ev) override {
        switch (ev->type()) {
        case QEvent::HoverEnter:
        case QEvent::HoverMove:
        case QEvent::HoverLeave:
            ++hoverEventsSeen;
            break;
        default:
            break;
        }
        return QSlider::event(ev);
    }
};

class HoverCountingGuardedSlider : public GuardedSlider {
public:
    using GuardedSlider::GuardedSlider;
    int hoverEventsSeen = 0;
    bool event(QEvent* ev) override {
        switch (ev->type()) {
        case QEvent::HoverEnter:
        case QEvent::HoverMove:
        case QEvent::HoverLeave:
            ++hoverEventsSeen;
            break;
        default:
            break;
        }
        return GuardedSlider::event(ev);
    }
};

void sendHoverEnter(QWidget* w) {
    QHoverEvent ev(QEvent::HoverEnter, QPointF(5, 5), QPointF(5, 5), QPointF(-1, -1));
    QCoreApplication::sendEvent(w, &ev);
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("aether-theme-manager-test"));
    if (!settingsProfile.isValid()) {
        std::fprintf(stderr, "FAIL could not create isolated settings profile\n");
        return 1;
    }
    // Route every QStandardPaths writable location into Qt's test-mode
    // sandbox (~/.qttest/...).  XDG_CONFIG_HOME alone isn't enough:
    // macOS ignores it and resolves GenericConfigLocation to
    // ~/Library/Preferences, so importThemeFromFile() would persist the
    // probe themes into the developer's real themes dir — the leftover
    // files then collide on the next run and the import de-duplicates
    // the name to "... (2)", failing the EXPECT_EQ assertions below.
    // The sandbox itself persists across runs, so clear any probe
    // themes a previous (possibly crashed) run left behind before the
    // ThemeManager singleton scans the dir.
    {
        const QString sandboxAppDir =
            QStandardPaths::writableLocation(
                QStandardPaths::GenericConfigLocation)
            + QStringLiteral("/AetherSDR");
        QDir(sandboxAppDir).removeRecursively();
        // Older builds ignored a user theme with a built-in's name. "Default
        // Dark" was one, so a leftover file must not take over after an upgrade.
        QDir().mkpath(sandboxAppDir + QStringLiteral("/themes"));
        QFile stale(sandboxAppDir + QStringLiteral("/themes/stale.json"));
        if (stale.open(QIODevice::WriteOnly)) {
            stale.write(R"({"name":"Default Dark","schemaVersion":1,"tokens":{}})");
        }
    }

    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("AetherSDR-test");
    QCoreApplication::setApplicationName("AetherSDR-test");

    AppSettings::instance().load();

    // ── Compiled-in defaults are usable before any theme is loaded ──
    // The built-in resource path :/themes/default-dark.json is the
    // expected first-load target, but if it's missing the manager still
    // returns sane values from seedBuiltinDefaults().
    auto& tm = ThemeManager::instance();
    EXPECT_TRUE(tm.color("color.accent").isValid());

    // NOTE on testing the SEED itself: not from THIS target. This binary links
    // resources.qrc, so the constructor loads Default Dark immediately after
    // seeding and the JSON overwrites every token the seed set — a wrong seed is
    // invisible here. That invisibility is what let the seed drift unnoticed for
    // months (#3184).
    //
    // It is NOT invisible everywhere. tests/theme_seed_test.cpp links
    // ThemeManager + ThemeSeedGenerated WITHOUT the theme resource, which is the
    // resource-missing fallback path #3184 named, and asserts the seeded values
    // through the ordinary public API. Those assertions fail against the old
    // hand-written table. Put seed assertions there, not here.
    //
    // Two other layers back it up: tools/gen_theme_seed.py --check asserts the
    // generated table matches the bundled JSON token-for-token, and the
    // theme-seed CI gate runs it on every PR touching either side.

    // ── Bundled themes: AetherSDR 2027 (default for new users), AetherSDR 2026
    //    (preserved former Default Dark), and Default Light ──
    // A fresh install with no saved ActiveTheme starts on AetherSDR 2027.
    EXPECT_EQ(tm.activeTheme(), QString("AetherSDR 2027"));
    EXPECT_EQ(tm.value("style.chrome"), QString("2027"));

    const QStringList themes = tm.availableThemes();
    EXPECT_TRUE(themes.contains("AetherSDR 2027"));
    EXPECT_TRUE(themes.contains("AetherSDR 2026"));
    EXPECT_TRUE(themes.contains("Default Light"));

    // Legacy "Default Dark" alias maps cleanly to "AetherSDR 2026".
    EXPECT_TRUE(!tm.availableThemes().contains(QStringLiteral("Default Dark")));
    EXPECT_TRUE(tm.isBuiltInTheme(QStringLiteral("Default Dark")));
    EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
    EXPECT_EQ(tm.activeTheme(), QString("AetherSDR 2026"));
    EXPECT_EQ(tm.value("style.chrome"), QString("2026"));
    EXPECT_EQ(tm.color("color.accent").name().toLower(), QString("#00b4d8"));
    EXPECT_EQ(tm.color("color.background.0").name().toLower(), QString("#0f0f1a"));
    EXPECT_EQ(tm.color("color.text.primary").name().toLower(), QString("#c8d8e8"));
    EXPECT_EQ(tm.sizing("font.size.normal"), 12);
    EXPECT_EQ(tm.sizing("sizing.panel.padding"), 4);

    // ── Phase 2 canonical taxonomy expansion ──
    // Representative slice of the 51-token set proves the JSON loader
    // handles the larger nested structure and the seed/JSON stays in sync.
    EXPECT_EQ(tm.color("color.background.1").name().toLower(),        QString("#1a2a3a"));
    EXPECT_EQ(tm.color("color.background.tx").name().toLower(),       QString("#3a2a0e"));
    EXPECT_EQ(tm.color("color.background.spectrum").name().toLower(), QString("#000000"));
    EXPECT_EQ(tm.color("color.accent.bright").name().toLower(),       QString("#00c8f0"));
    EXPECT_EQ(tm.color("color.text.disabled").name().toLower(),       QString("#3a4a5a"));
    EXPECT_EQ(tm.color("color.border.accent").name().toLower(),       QString("#00b4d8"));
    EXPECT_EQ(tm.color("color.meter.crst").name().toLower(),          QString("#ff4d4d"));
    EXPECT_EQ(tm.color("color.spectrum.trace").name().toLower(),      QString("#00b4d8"));
    EXPECT_EQ(tm.color("color.slice.a").name().toLower(),             QString("#00d4ff"));
    EXPECT_EQ(tm.color("color.slice.h").name().toLower(),             QString("#b080ff"));
    EXPECT_EQ(tm.color("color.slice.tx").name().toLower(),            QString("#ff4d4d"));

    // ── Missing token returns transparent + logs (no crash) ──
    EXPECT_EQ(tm.color("color.nonexistent.token").alpha(), 0);
    EXPECT_EQ(tm.sizing("sizing.nonexistent"), 0);

    // ── Stylesheet template resolution ──
    // background.1 changed from v1.0 (#0d1119) to v1.1 (#1a2a3a) as part
    // of the Phase 2 canonicalisation; this test asserts the new value.
    const QString tpl =
        "QPushButton { background: {{color.background.1}}; "
        "color: {{color.accent}}; "
        "padding: {{sizing.panel.padding}}px; }";
    const QString out = tm.resolve(tpl);
    EXPECT_TRUE(out.contains("background: #1a2a3a"));
    EXPECT_TRUE(out.contains("color: #00b4d8"));
    EXPECT_TRUE(out.contains("padding: 4px"));
    EXPECT_TRUE(!out.contains("{{"));

    // ── Unknown placeholder substitutes empty string (no crash) ──
    const QString badTpl = "{{color.does.not.exist}}";
    const QString badOut = tm.resolve(badTpl);
    EXPECT_TRUE(!badOut.contains("{{"));

    // ── Phase 2 gradient token support ──
    // The waterfall.colormap tokens are now a nested family of seven named
    // presets (default / grayscale / blueGreen / fire / plasma / purple /
    // glacier), each a linear gradient covering the RF visualisation range.  Verifies the
    // full gradient parsing + brush construction + cssFragment emission +
    // resolve() routing path end-to-end against the canonical
    // .default preset (7 stops, black → navy → … → red) and asserts the
    // white end-stop via the .grayscale preset.
    {
        // color() on a gradient token returns the first stop as a
        // graceful fallback for callers that don't know about gradients.
        EXPECT_EQ(tm.color("color.waterfall.colormap.default").name().toLower(),
                  QString("#000000"));

        // value() on a gradient token returns empty — the structured
        // form has no meaningful raw scalar.
        EXPECT_TRUE(tm.value("color.waterfall.colormap.default").isEmpty());

        // brush() on a gradient token returns a non-Solid brush.
        QBrush b = tm.brush("color.waterfall.colormap.default", QRect(0, 0, 100, 50));
        EXPECT_TRUE(b.style() == Qt::LinearGradientPattern);
        const QGradient* grad = b.gradient();
        EXPECT_TRUE(grad != nullptr);
        // Guard the dereference — if a future token rename makes brush()
        // fall back to the transparent solid brush, the harness logs the
        // failure but does not abort, so an unguarded grad->stops() here
        // would SEGV instead of producing a clean diagnostic.
        if (grad) EXPECT_EQ(grad->stops().size(), 7);

        // cssFragment() emits Qt's qlineargradient(...) syntax with the
        // angle properly mapped to (x1,y1,x2,y2) endpoints + every stop
        // present.
        const QString css = tm.cssFragment("color.waterfall.colormap.default");
        EXPECT_TRUE(css.startsWith("qlineargradient("));
        EXPECT_TRUE(css.contains("stop:0.0000 #000000"));
        EXPECT_TRUE(css.contains("stop:1.0000 #ff0000"));

        // The grayscale preset is the canonical black→white ramp; use it
        // to assert the #ffffff end-stop path.
        const QString grayCss = tm.cssFragment("color.waterfall.colormap.grayscale");
        EXPECT_TRUE(grayCss.contains("stop:1.0000 #ffffff"));

        // resolve() routes gradient tokens through cssFragment(), so an
        // existing {{token}} stylesheet template substitutes the
        // qlineargradient(...) string seamlessly.
        const QString gradTpl =
            "QWidget { background: {{color.waterfall.colormap.default}}; }";
        const QString gradOut = tm.resolve(gradTpl);
        EXPECT_TRUE(gradOut.contains("background: qlineargradient("));
        EXPECT_TRUE(gradOut.contains("stop:1.0000 #ff0000"));
        EXPECT_TRUE(!gradOut.contains("{{"));
    }

    // ── themeChanged signal fires on setActiveTheme ──
    QSignalSpy spy(&tm, &ThemeManager::themeChanged);
    // Setting the same theme is a no-op (already active) — no signal expected
    EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
    EXPECT_EQ(spy.count(), 0);
    // Setting an unknown theme returns false and does NOT fire the signal
    EXPECT_TRUE(!tm.setActiveTheme("Nonexistent Theme"));
    EXPECT_EQ(spy.count(), 0);

    // ── User-dir theme loading + override of compiled-in defaults ──
    // Write a JSON theme into the temp user-themes dir and verify it
    // gets picked up and overrides the compiled accent colour.  Demands
    // a fresh manager instance because availableThemes is scanned in
    // the constructor and Phase 1 doesn't implement a rescan API yet —
    // that's Phase 5 work.  The check below verifies the loadThemeFromPath
    // logic via the *file* layer though by writing the theme and re-reading
    // it through setActiveTheme's load path on a separate construction.
    const QString userThemesDir =
        settingsProfile.path() + "/AetherSDR-test/themes";
    QDir().mkpath(userThemesDir);
    QFile f(userThemesDir + "/test-theme.json");
    if (f.open(QIODevice::WriteOnly)) {
        f.write(R"({
            "schemaVersion": 1,
            "name": "Test Theme",
            "tokens": {
                "color": { "accent": "#ff00ff" }
            }
        })");
        f.close();
    }
    // Phase 1 doesn't expose rescan publicly — verifying the user-dir
    // file scan happens only on construction.  The Phase 5 editor will
    // add a rescan trigger; for now this exercises the file-write path
    // that the editor will eventually use.
    EXPECT_TRUE(QFile::exists(userThemesDir + "/test-theme.json"));

    // ── Phase 2 widget→tokens reverse-map ──
    // applyStyleSheet must:
    //   1. set the widget's stylesheet to the resolved template
    //   2. record the (widget → tokens) reverse-map
    //   3. re-apply the template when themeChanged fires (live re-theme)
    //   4. drop its entry when the widget is destroyed
    {
        const QString tpl =
            "QLabel { color: {{color.accent}}; "
            "background: {{color.background.1}}; "
            "padding: {{sizing.panel.padding}}px; }";

        QLabel* lbl = new QLabel;
        tm.applyStyleSheet(lbl, tpl);

        // Stylesheet was resolved + applied
        const QString applied = lbl->styleSheet();
        EXPECT_TRUE(applied.contains("color: #00b4d8"));
        EXPECT_TRUE(applied.contains("background: #1a2a3a"));
        EXPECT_TRUE(!applied.contains("{{"));

        // Reverse-map recorded — three unique tokens
        const QStringList recorded = tm.tokensForWidget(lbl);
        EXPECT_EQ(recorded.size(), 3);
        EXPECT_TRUE(recorded.contains("color.accent"));
        EXPECT_TRUE(recorded.contains("color.background.1"));
        EXPECT_TRUE(recorded.contains("sizing.panel.padding"));

        // clearWidgetTracking detaches the widget — subsequent
        // themeChanged events should NOT re-apply.
        tm.clearWidgetTracking(lbl);
        EXPECT_TRUE(tm.tokensForWidget(lbl).isEmpty());

        // Re-register, then verify destroyed() cleanup by destroying
        // the widget and re-querying.  The lookup must not crash and
        // must return an empty list.
        tm.applyStyleSheet(lbl, tpl);
        EXPECT_EQ(tm.tokensForWidget(lbl).size(), 3);
        delete lbl;
        QApplication::processEvents();  // let destroyed() fire
        // After destruction, the pointer is dangling — we can't legally
        // call tokensForWidget(lbl) anymore, but the internal hash
        // entry must be gone.  Exercise this by registering a fresh
        // widget and confirming the map size hasn't leaked.
        QLabel* fresh = new QLabel;
        tm.applyStyleSheet(fresh, tpl);
        EXPECT_EQ(tm.tokensForWidget(fresh).size(), 3);
        delete fresh;
        QApplication::processEvents();
    }

    // ── Slider + knob token namespaces seeded from compiled defaults ──
    // Older user themes (forked before the namespace existed) have no
    // slider/knob entries in their on-disk JSON.  seedBuiltinDefaults()
    // is responsible for ensuring those tokens still resolve to the
    // canonical Wave-blue look instead of empty / Qt-default rendering.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");
        EXPECT_TRUE(tm.color("color.slider.foreground").isValid());
        EXPECT_TRUE(tm.color("color.slider.background").isValid());
        EXPECT_TRUE(tm.color("color.slider.handle").isValid());
        EXPECT_TRUE(tm.color("color.knob.foreground").isValid());
        EXPECT_EQ(tm.color("color.slider.foreground").name().toLower(),
                  QString("#00b4d8"));
    }

    // ── Per-applet scope cascade ──
    // The bundled themes ship nested-scope overrides under
    // scopes.applet.scopes.{tx,rx,comp}.  A widget walking via
    // applet/tx should resolve the foreground to red, not the root
    // scope's blue.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");
        EXPECT_EQ(tm.colorAt("applet/tx",   "color.slider.foreground").name().toLower(),
                  QString("#ff4d4d"));
        EXPECT_EQ(tm.colorAt("applet/rx",   "color.slider.foreground").name().toLower(),
                  QString("#4dd87a"));
        EXPECT_EQ(tm.colorAt("applet/comp", "color.slider.foreground").name().toLower(),
                  QString("#ffb84d"));
        EXPECT_EQ(tm.colorAt("applet/tx",   "color.knob.foreground").name().toLower(),
                  QString("#ff4d4d"));
        // Unrelated applet inherits root scope.
        EXPECT_EQ(tm.colorAt("applet/dax",  "color.slider.foreground").name().toLower(),
                  QString("#00b4d8"));
        // isOverriddenAt distinguishes "set here" from "inherited".
        EXPECT_TRUE(tm.isOverriddenAt("applet/tx", "color.slider.foreground"));
        EXPECT_TRUE(!tm.isOverriddenAt("applet/tx", "color.text.primary"));
    }

    // ── Toggle button tribes — base + per-tribe checked tokens ──
    // The toggle namespace splits checked-state colours across three
    // tribes (accent / success / warning); shared base + disabled
    // tokens apply regardless of tribe.  seedBuiltinDefaults() and the
    // bundled themes both must provide all 16 tokens so older user
    // themes don't regress to empty QSS values.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");
        // Shared base tokens
        EXPECT_TRUE(tm.color("color.toggle.background").isValid());
        EXPECT_TRUE(tm.color("color.toggle.foreground").isValid());
        EXPECT_TRUE(tm.color("color.toggle.border").isValid());
        EXPECT_TRUE(tm.color("color.toggle.background.disabled").isValid());
        // Per-tribe checked-state tokens — bundled theme aliases resolve.
        EXPECT_EQ(tm.color("color.toggle.accent.background.checked").name().toLower(),
                  QString("#0070c0"));   // {color.blue.700}
        EXPECT_EQ(tm.color("color.toggle.success.background.checked").name().toLower(),
                  QString("#004a33"));   // literal, deeper than color.background.success (#7322)
        EXPECT_EQ(tm.color("color.toggle.warning.background.checked").name().toLower(),
                  QString("#5a3a0a"));   // color.background.warning (new primitive)
    }

    // ── Toggle button — Accent tribe per-applet cascade ──
    // Only the Accent tribe carries per-applet overrides (TX red, RX
    // green, comp amber).  Success + Warning tribes are semantic and
    // must resolve to the same value inside any applet as at root.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");
        // Accent tribe — surface-tinted by applet.
        EXPECT_EQ(tm.colorAt("applet/tx",   "color.toggle.accent.background.checked").name().toLower(),
                  QString("#ff4d4d"));
        EXPECT_EQ(tm.colorAt("applet/rx",   "color.toggle.accent.background.checked").name().toLower(),
                  QString("#4dd87a"));
        EXPECT_EQ(tm.colorAt("applet/comp", "color.toggle.accent.background.checked").name().toLower(),
                  QString("#ffb84d"));
        // Unrelated applet inherits root scope (blue).
        EXPECT_EQ(tm.colorAt("applet/dax",  "color.toggle.accent.background.checked").name().toLower(),
                  QString("#0070c0"));
        // isOverriddenAt confirms the override is set at applet/tx itself,
        // not inherited through the parent chain.
        EXPECT_TRUE(tm.isOverriddenAt("applet/tx",   "color.toggle.accent.background.checked"));
        EXPECT_TRUE(tm.isOverriddenAt("applet/rx",   "color.toggle.accent.background.checked"));
        EXPECT_TRUE(tm.isOverriddenAt("applet/comp", "color.toggle.accent.background.checked"));
        // Success + Warning tribes — semantic, no per-applet shift.
        EXPECT_EQ(tm.colorAt("applet/tx",  "color.toggle.success.background.checked").name().toLower(),
                  QString("#004a33"));
        EXPECT_EQ(tm.colorAt("applet/tx",  "color.toggle.warning.background.checked").name().toLower(),
                  QString("#5a3a0a"));
        EXPECT_TRUE(!tm.isOverriddenAt("applet/tx", "color.toggle.success.background.checked"));
        EXPECT_TRUE(!tm.isOverriddenAt("applet/tx", "color.toggle.warning.background.checked"));
    }

    // ── Factory-snapshot v2 schema awareness ──
    // ensureFactoryLoaded() reads :/themes/default-dark.json to build
    // m_factoryTokens, which Reset-to-default reads at root scope.  The
    // pre-PR loader only knew the v1 shape (top-level "tokens") and
    // therefore landed an empty map for any v2-schema theme — silently
    // disabling Reset at root scope across the editor since #3176.  This
    // test locks in the v2-aware factory path so a future schema bump
    // doesn't regress it.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");
        EXPECT_TRUE(tm.hasFactoryValue("color.accent"));
        EXPECT_EQ(tm.factoryColor("color.accent").name().toLower(),
                  QString("#00b4d8"));  // alias {color.blue.500} resolved
        EXPECT_TRUE(tm.hasFactoryValue("color.background.0"));
        // Gradient tokens land in m_factoryTokens as QVariant<ThemeGradient>
        // rather than QString.  The alias-resolution loop must skip those
        // (userType() != QMetaType::QString) — and factoryColor() must take
        // the first-stop-fallback branch at ThemeManager.cpp:849-851 to
        // return a valid colour.  Lock both in: color.meter.bar.fillGradient
        // is bundled as a v2 gradient with first stop #2f9e6a.
        EXPECT_TRUE(tm.hasFactoryValue("color.meter.bar.fillGradient"));
        EXPECT_EQ(tm.factoryColor("color.meter.bar.fillGradient").name().toLower(),
                  QString("#2f9e6a"));
        // Tokens that don't exist in the bundled theme should still
        // report no factory value (sanity check the lookup isn't
        // unconditionally returning true).
        EXPECT_TRUE(!tm.hasFactoryValue("color.totally.fictional.token"));
    }

    // ── ParentChange re-resolution ──
    // applyStyleSheet on a widget with no parent locks the resolved
    // stylesheet to root scope.  After the widget is reparented to a
    // container marked themeContainer = "applet/tx", the
    // QEvent::ParentChange filter should kick in and re-resolve
    // against the new chain.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");

        QWidget txHost;
        theme::setContainer(&txHost, "applet/tx");

        QLabel* probe = new QLabel;  // no parent yet
        tm.applyStyleSheet(probe,
            "QLabel { color: {{color.slider.foreground}}; }");
        // At apply time probe has no parent → resolves to root blue.
        EXPECT_TRUE(probe->styleSheet().contains("#00b4d8"));

        probe->setParent(&txHost);
        QApplication::processEvents();
        // After reparent the filter re-resolves through applet/tx → red.
        EXPECT_TRUE(probe->styleSheet().contains("#ff4d4d"));

        delete probe;
        QApplication::processEvents();
    }

    // ── #4520: a tracked widget re-resolves when an ANCESTOR is reparented ──
    //
    // The case above works because `probe` itself is reparented, and the
    // ParentChange filter watches `probe`. The reported bug is the indirect
    // shape, which is what real construction code produces:
    //
    //     stack = new QStackedWidget;        // NO parent
    //     label = new QLabel;                // NO parent
    //     applyStyleSheet(label, ...);       // resolves at ROOT — wrong scope
    //     stack->addWidget(label);           // ParentChange on the LABEL, but
    //                                        // the stack is still unparented
    //     host->layout()->addWidget(stack);  // ParentChange on the STACK —
    //                                        // which is not tracked, so the
    //                                        // label never re-resolves
    //
    // The label is then stuck with root-scope values until the next
    // themeChanged(). On the VFO flag that means a band change (which destroys
    // and rebuilds the flag) reverts the operator's chosen frequency font,
    // while touching anything in the Theme Editor appears to "fix" it.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");

        QWidget host;
        theme::setContainer(&host, "applet/tx");
        auto* hostLayout = new QVBoxLayout(&host);

        auto* stack = new QStackedWidget;      // unparented, as VfoWidget did
        auto* label = new QLabel;              // unparented
        tm.applyStyleSheet(label,
            "QLabel { color: {{color.slider.foreground}}; }");
        EXPECT_TRUE(label->styleSheet().contains("#00b4d8"));   // root, expected

        stack->addWidget(label);               // label reparented onto an
                                               // orphan → still root
        hostLayout->addWidget(stack);          // stack joins the scoped host
        // show() is what catches this: Show / ShowToParent arrive with the
        // widget unavoidably in its final chain, however it got there. Polish
        // alone does NOT rescue this shape — restrict the filter to
        // ParentChange|Polish and the assertion below goes red, because the
        // label's single Polish is spent before the stack joins `host`. The
        // real VfoWidget is shown too, so this matches the app.
        host.show();
        QApplication::processEvents();

        // The label must now carry applet/tx's red, not root's blue. Before the
        // fix this stayed #00b4d8 — the ParentChange landed on the untracked
        // stack and nothing re-resolved the label.
        EXPECT_TRUE(label->styleSheet().contains("#ff4d4d"));

        QApplication::processEvents();
    }

    // ── #4520 follow-up: a re-resolve must not clobber a directly-set sheet ──
    //
    // Re-resolving on Show means the filter now runs on a widget that has been
    // alive and visible for a while — and registration through applyStyleSheet()
    // does NOT imply the widget is still wearing what we gave it. The house
    // pattern "register a generic themed look, then overwrite it directly with
    // per-state colour" is all over the GUI:
    //
    //     applyStyleSheet(m_sliceBadge, "... {{color.background.2}} ...");  // generic
    //     m_sliceBadge->setStyleSheet("... " + sliceColour + " ...");        // per-slice
    //
    // RxApplet.cpp:388/2046 and VfoWidget.cpp:885/4812 (per-slice badge colour),
    // VfoWidget.cpp:4715 (ghosted split badge), VfoWidget.cpp:6207 (SNR-coloured
    // RADE label), TitleBar.cpp:131/1198 (discovery heartbeat), and
    // MainWindow_Session.cpp:1103/1106 — where the TRACKED template is the
    // TX-ON red one and the direct sheet is the TX-OFF dim one, so an
    // unguarded re-resolve repaints a red TX indicator while receiving.
    //
    // Reached by ordinary operation: VfoWidget::setCollapsed bulk-toggles
    // visibility across every direct child, and RxApplet::updateSliceTabs
    // toggles m_sliceBadge outright.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");

        QWidget host;
        theme::setContainer(&host, "applet/tx");
        auto* hostLayout = new QVBoxLayout(&host);

        // The badge is styled BEFORE it is parented, exactly as the production
        // sites do — that is what makes the guard load-bearing rather than
        // incidental. The recorded sheet is root-scoped; the show-time
        // re-resolve would produce the applet/tx one, so a bare
        // "did the resolved QSS change?" test would NOT protect it.
        auto* stack = new QStackedWidget;      // untracked ancestor
        auto* badge = new QLabel("A");

        // 1. Registered with the generic themed template — resolves at root.
        tm.applyStyleSheet(badge, "QLabel { color: {{color.slider.foreground}}; }");
        EXPECT_TRUE(badge->styleSheet().contains("#00b4d8"));    // root Dark
        // 2. Overwritten directly with per-state colour, as connectSlice() does.
        badge->setStyleSheet("QLabel { color: #ff8800; }");

        // 3. The widget reaches its final (scoped) chain and is shown. The
        //    filter fires, resolves applet/tx red — and must NOT apply it.
        stack->addWidget(badge);
        hostLayout->addWidget(stack);
        host.show();
        QApplication::processEvents();
        EXPECT_TRUE(badge->styleSheet().contains("#ff8800"));
        EXPECT_TRUE(!badge->styleSheet().contains("#ff4d4d"));

        // 4. And again across a hide/show cycle (the collapse/expand shape).
        badge->setVisible(false);
        QApplication::processEvents();
        badge->setVisible(true);
        QApplication::processEvents();
        EXPECT_TRUE(badge->styleSheet().contains("#ff8800"));

        // 5. A theme switch still repaints unconditionally — that is a
        //    deliberate, user-initiated repaint and predates this filter.
        tm.setActiveTheme("Default Light");
        QApplication::processEvents();
        EXPECT_TRUE(!badge->styleSheet().contains("#ff8800"));
        EXPECT_TRUE(badge->styleSheet().contains("#c02020"));    // applet/tx Light

        // 6. …and the guard is live again afterwards — it protects the next
        //    direct sheet too, rather than latching off once the theme switch
        //    has re-claimed the widget.
        badge->setStyleSheet("QLabel { color: #00ff00; }");
        badge->setVisible(false);
        QApplication::processEvents();
        badge->setVisible(true);
        QApplication::processEvents();
        EXPECT_TRUE(badge->styleSheet().contains("#00ff00"));

        tm.setActiveTheme("Default Dark");
        host.hide();
        QApplication::processEvents();
    }

    // ── the "still ours" record must survive a theme switch ──
    //
    // reapplyAllTrackedStyleSheets() re-applies unconditionally, so it has to
    // refresh what we recorded as ours. If it doesn't, every tracked widget
    // looks permanently overridden after the first theme change and the #4520
    // scope re-resolution above silently stops working for the rest of the
    // session — the worst kind of regression, since the fix would still pass
    // its own test on a freshly-started app.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Light");

        QWidget host;
        theme::setContainer(&host, "applet/tx");
        auto* hostLayout = new QVBoxLayout(&host);

        auto* stack = new QStackedWidget;      // untracked, as VfoWidget's is
        auto* label = new QLabel;
        tm.applyStyleSheet(label, "QLabel { color: {{color.slider.foreground}}; }");
        EXPECT_TRUE(label->styleSheet().contains("#0088b0"));   // root Light

        // A theme switch happens before the widget reaches its final chain.
        // Note the switch is one-way: a Light→Dark→Light round trip would
        // land back on the stale recorded value by accident and prove nothing.
        tm.setActiveTheme("Default Dark");
        QApplication::processEvents();
        EXPECT_TRUE(label->styleSheet().contains("#00b4d8"));   // root Dark

        // Now the #4520 shape: the untracked ancestor joins the scoped host.
        // This only re-resolves if the theme switch refreshed the record.
        stack->addWidget(label);
        hostLayout->addWidget(stack);
        host.show();
        QApplication::processEvents();
        EXPECT_TRUE(label->styleSheet().contains("#ff4d4d"));   // applet/tx Dark

        host.hide();
        QApplication::processEvents();
    }

    // ── a re-resolve that changes nothing must not repolish ──
    //
    // Show and ShowToParent BOTH fire on every show transition, so without a
    // no-op guard each visibility toggle costs two full setStyleSheet() calls
    // per tracked widget — and setStyleSheet drives a QStyleSheetStyle
    // repolish of the widget and its children, not just the regex substitution.
    // VfoWidget::setCollapsed bulk-toggles visibility across the whole flag
    // subtree, so that would be a repolish burst per collapse/expand, times
    // slice count. QEvent::StyleChange is the observable proxy for the
    // repolish: 0 with the guard, 20 without it over the loop below.
    {
        auto& tm = ThemeManager::instance();
        tm.setActiveTheme("Default Dark");

        struct StyleChangeCounter : QObject {
            int count = 0;
            bool eventFilter(QObject*, QEvent* e) override {
                if (e->type() == QEvent::StyleChange) ++count;
                return false;
            }
        } counter;

        QWidget host;
        theme::setContainer(&host, "applet/tx");
        auto* hostLayout = new QVBoxLayout(&host);
        auto* lbl = new QLabel("x");
        hostLayout->addWidget(lbl);
        tm.applyStyleSheet(lbl, "QLabel { color: {{color.slider.foreground}}; }");

        // Settle first: the initial show legitimately re-resolves once, from
        // root scope to applet/tx.  Only steady-state toggles are counted.
        host.show();
        QApplication::processEvents();
        EXPECT_TRUE(lbl->styleSheet().contains("#ff4d4d"));
        lbl->installEventFilter(&counter);

        for (int i = 0; i < 10; ++i) {
            lbl->setVisible(false);
            QApplication::processEvents();
            lbl->setVisible(true);
            QApplication::processEvents();
        }
        EXPECT_EQ(counter.count, 0);

        lbl->removeEventFilter(&counter);
        host.hide();
        QApplication::processEvents();
    }

    // ── extractReferencedTokens static helper ──
    // Order-preserving deduplication; empty placeholders ignored.
    {
        const QStringList tokens = ThemeManager::extractReferencedTokens(
            "{{color.accent}} {{color.background.1}} {{color.accent}} "
            "{{ font.size.normal }} {{}}");
        EXPECT_EQ(tokens.size(), 3);
        EXPECT_EQ(tokens[0], QString("color.accent"));
        EXPECT_EQ(tokens[1], QString("color.background.1"));
        EXPECT_EQ(tokens[2], QString("font.size.normal"));
    }

    // ── {{token|fallback}} and the Clear Obsidian glass ──
    // RX and TX share the glass keys in 2027 and Default Light, and the applets have
    // them in 2027. A widget outside those scopes and flat themes keep their own colors.
    {
        const QString sheet = QStringLiteral("{{color.canon.key|color.canon.nested}}");
        EXPECT_EQ(ThemeManager::extractReferencedTokens(sheet),
                  QStringList({"color.canon.key", "color.canon.nested"}));
        QWidget outside;
        AetherSDR::theme::setContainer(&outside, QStringLiteral("spectrum/pan"));
        QWidget window;
        AetherSDR::theme::setContainer(&window, QStringLiteral("canon/aetherTx"));
        QWidget rxWindow;
        AetherSDR::theme::setContainer(&rxWindow, QStringLiteral("canon/aetherRx"));
        const auto contrast = [](const QColor& a, const QColor& b) {
            const auto lum = [](const QColor& c) {
                const auto lin = [](double v) {
                    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
            };
            const double la = lum(a), lb = lum(b);
            return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
        };
        const auto over = [](const QColor& ground, const QColor& c) {
            const float a = c.alphaF();
            return QColor::fromRgbF(ground.redF() + (c.redF() - ground.redF()) * a,
                                    ground.greenF() + (c.greenF() - ground.greenF()) * a,
                                    ground.blueF() + (c.blueF() - ground.blueF()) * a);
        };
        for (const QString theme : {QStringLiteral("AetherSDR 2027"), QStringLiteral("AetherSDR 2026"),
                                    QStringLiteral("Default Light")}) {
            EXPECT_TRUE(tm.setActiveTheme(theme));
            const bool glass = theme != QLatin1String("AetherSDR 2026");
            const QString nested = tm.cssFragment(&window, "color.canon.nested");
            EXPECT_EQ(tm.resolveFor(&outside, sheet), tm.cssFragment(&outside, "color.canon.nested"));
            EXPECT_EQ(tm.resolveFor(&window, sheet) == nested, !glass);
            EXPECT_EQ(tm.resolveFor(&window, QStringLiteral("{{ color.canon.key | color.canon.nested }}")),
                      tm.resolveFor(&window, sheet));
            EXPECT_EQ(tm.value(&window, "color.canon.glass.top").isEmpty(), !glass);
            EXPECT_EQ(tm.value(&rxWindow, "color.canon.glass.top").isEmpty(), !glass);
            if (glass) {
                for (const char* key : {"color.canon.key", "color.canon.keyOn", "color.canon.keyLit"}) {
                    EXPECT_EQ(tm.cssFragment(&rxWindow, key), tm.cssFragment(&window, key));
                }
            }
            EXPECT_TRUE(tm.value(&outside, "color.canon.glass.top").isEmpty());
            if (!glass) {
                continue;
            }
            if (theme == QLatin1String("AetherSDR 2027")) {
                for (const QString& scope : {QStringLiteral("dialog/panLayout"), QStringLiteral("canon/radioSetup"),
                                             QStringLiteral("applet/tx")}) {
                    QWidget dialog;
                    AetherSDR::theme::setContainer(&dialog, scope);
                    QWidget child(&dialog);
                    for (const char* key : {"color.canon.key", "color.canon.keyOn"}) {
                        const QBrush brush = tm.brush(&child, key, QRect(0, 0, 40, 30));
                        EXPECT_TRUE(brush.gradient() != nullptr);
                    }
                    for (const char* ink : {"color.control.unavailable", "color.text.disabled"}) {
                        EXPECT_TRUE(tm.color(&child, ink) != tm.color(&child, "color.canon.muted"));
                        // Disabled keys are transparent, exposing the pane under them.
                        for (const char* ground : {"color.canon.glass.top", "color.canon.glass.mid", "color.canon.glass.bottom",
                                                   "color.canon.nested", "color.canon.control"}) {
                            EXPECT_TRUE(contrast(tm.color(&child, ink), tm.color(&child, ground)) >= 4.5);
                        }
                    }
                }
            }
            // Text at 4.5:1 on every part of the glass, and on each key's gradient.
            const auto readable = [&](const char* ink, const QColor& ground, const QString& where) {
                const double r = contrast(tm.color(&window, ink), ground);
                if (r < 4.5) {
                    std::fprintf(stderr, "  %s: %s on %s is %.2f:1, floor 4.5:1\n",
                                 qPrintable(theme), ink, qPrintable(where), r);
                }
                EXPECT_TRUE(r >= 4.5);
            };
            for (const char* pane : {"color.canon.glass.top", "color.canon.glass.mid",
                                     "color.canon.glass.bottom"}) {
                const QColor ground = tm.color(&window, pane);
                for (const char* ink : {"color.canon.ink", "color.canon.inkSoft",
                                        "color.canon.muted", "color.canon.cyan"}) {
                    readable(ink, ground, QLatin1String(pane));
                }
            }
            // The pairs AetherTX draws: a label can sit anywhere on its key, and a
            // key anywhere on the pane.
            const auto onKey = [&](const char* key, std::initializer_list<const char*> inks) {
                EXPECT_TRUE(!tm.gradient(&window, key).stops.isEmpty());
                for (const char* pane : {"color.canon.glass.top", "color.canon.glass.mid",
                                         "color.canon.glass.bottom"}) {
                    for (const auto& stop : tm.gradient(&window, key).stops) {
                        for (const char* ink : inks) {
                            readable(ink, over(tm.color(&window, pane), stop.color),
                                     QStringLiteral("%1 at %2 over %3").arg(key).arg(stop.at).arg(pane));
                        }
                    }
                }
            };
            const bool own = !tm.value(&window, "color.canon.keyOnInk").isEmpty();
            onKey("color.canon.key", {"color.canon.ink", "color.canon.inkSoft"});
            if (theme == QLatin1String("AetherSDR 2027")) {
                onKey("color.canon.key", {"color.canon.keyInk"});
            }
            onKey("color.canon.keyOn", {"color.canon.ink", own ? "color.canon.keyOnInk" : "color.canon.cyan"});
            onKey("color.canon.keyOnDark", {"color.canon.danger", "color.meter.gainReductionText"});
            onKey("color.canon.tabOn", {"color.canon.aqua"});
            onKey("color.canon.keyLit", {"color.background.0"});
            for (const char* end : {"color.canon.keyTop", "color.canon.keyBottom"}) {
                readable("color.canon.cyan", tm.color(&window, end), QLatin1String(end));
            }
        }
    }

    // ── v2 schema: primitives + {alias} resolution end-to-end ──
    // Default Dark is a v2 file whose semantic tokens (e.g. color.accent)
    // reference primitives (e.g. {color.blue.500}).  Pin that the loader
    // resolves through the primitives map rather than returning the literal
    // alias string — the cssFragment-empty-for-ThemeFont bug fixed mid-PR
    // sat right next to this code path, so the assertion guards both.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        // color() must produce the resolved hex, not the "{color.blue.500}"
        // literal that would emerge if resolveAlias() ever short-circuited.
        EXPECT_EQ(tm.color("color.accent").name().toLower(),
                  QString("#00b4d8"));
        // cssFragment routes through the same alias-aware lookup; an
        // unresolved alias would emit the literal "{color.blue.500}"
        // string into the QSS, which Qt would silently render as nothing.
        EXPECT_EQ(tm.cssFragment("color.accent"), QString("#00b4d8"));
        // resolve() shells templates through cssFragment, so a {{token}}
        // referencing an aliased token must inline the primitive's value.
        const QString sheet = tm.resolve(
            "QPushButton { background: {{color.accent}}; }");
        EXPECT_TRUE(sheet.contains("background: #00b4d8"));
        EXPECT_TRUE(!sheet.contains("{color.blue.500}"));
    }

    // ── flattenTokens discriminator: gradient vs ThemeFont vs nested ──
    // Write a v1 theme that exercises all three object shapes in the same
    // tokens block, import it, and assert each leaf type-resolves correctly.
    // The order of the discriminator checks in flattenTokens() matters
    // (a font compound has no "type" field; a gradient has no "family"
    // field; a plain nested object has neither and must recurse).
    {
        const QString discriminatorDir =
            settingsProfile.path() + "/_discriminator_src";
        QDir().mkpath(discriminatorDir);
        const QString discriminatorPath =
            discriminatorDir + "/discriminator.json";
        QFile df(discriminatorPath);
        EXPECT_TRUE(df.open(QIODevice::WriteOnly));
        df.write(R"({
            "schemaVersion": 1,
            "name": "Discriminator Probe",
            "tokens": {
                "color": {
                    "accent": "#abcdef",
                    "waterfall": {
                        "colormap": {
                            "type": "linear-gradient",
                            "angle": 90,
                            "stops": [
                                { "at": 0.0, "color": "#000000" },
                                { "at": 1.0, "color": "#ffffff" }
                            ]
                        }
                    }
                },
                "font": {
                    "family": {
                        "freq": {
                            "family": "DSEG7 Modern",
                            "size":   30,
                            "color":  "#c8d8e8"
                        }
                    }
                }
            }
        })");
        df.close();

        QString impErr;
        const QString imported = tm.importThemeFromFile(
            discriminatorPath, &impErr);
        EXPECT_EQ(imported, QString("Discriminator Probe"));
        EXPECT_TRUE(impErr.isEmpty());
        EXPECT_EQ(tm.activeTheme(), QString("Discriminator Probe"));

        // Plain scalar — recursed-into nested object, leaf string.
        EXPECT_EQ(tm.color("color.accent").name().toLower(),
                  QString("#abcdef"));
        // Object with "type" → routed to parseGradient.
        const ThemeGradient g = tm.gradient("color.waterfall.colormap");
        EXPECT_EQ(g.stops.size(), 2);
        EXPECT_TRUE(g.stops.size() == 2 &&
                    g.stops.first().color.name().toLower() ==
                        QString("#000000"));
        // Object with "family" (no "type") → routed to parseFont.
        const ThemeFont compound = tm.fontToken("font.family.freq");
        EXPECT_EQ(compound.family, QString("DSEG7 Modern"));
        EXPECT_EQ(compound.size,   30);
        EXPECT_EQ(compound.color.name().toLower(), QString("#c8d8e8"));
    }

    // ── Scope tree: setColor at nested scope leaves root untouched ──
    // setColor on a built-in keeps the mutation in memory only
    // (saveActiveTheme silently fails for built-ins), which is exactly
    // what we want for an in-memory scope-tree assertion.  Each scope-
    // tree test uses a unique container path so state from one block
    // doesn't bleed into the next.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        const QColor rootBefore = tm.color("color.accent");
        const QColor scopedColor = QColor("#ff00aa");

        tm.setColor("scopeA/leaf", "color.accent", scopedColor);

        // Nested scope sees the override.
        EXPECT_EQ(tm.colorAt("scopeA/leaf", "color.accent").name().toLower(),
                  scopedColor.name().toLower());
        // Root scope is unaffected — color() always reads from root.
        EXPECT_EQ(tm.color("color.accent").name().toLower(),
                  rootBefore.name().toLower());
        // isOverriddenAt distinguishes own-override from inherited value.
        EXPECT_TRUE(tm.isOverriddenAt("scopeA/leaf", "color.accent"));
    }

    // ── Scope tree: inheritance walk picks up parent's override ──
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        const QColor parentColor = QColor("#11aa33");

        tm.setColor("scopeB", "color.accent", parentColor);
        // Materialise scopeB/leaf BEFORE the inheritance query.  lookupRaw
        // falls back to root scope when scopeForPath returns nullptr (no
        // scope object exists at the queried path), so a "scopeB/leaf"
        // query without a scope object jumps over scopeB straight to root
        // and returns the root colour.  Production editor code always
        // creates the leaf via setColor / setSizing before querying it,
        // so this matches real usage — an unmaterialised-leaf query is a
        // separate concern (would need a path-walk fallback in lookupRaw).
        tm.setSizing("scopeB/leaf", "sizing.panel.padding", 7);

        // scopeB/leaf has no own override — inheritance must walk up to
        // scopeB and return its value.
        EXPECT_EQ(tm.colorAt("scopeB/leaf", "color.accent").name().toLower(),
                  parentColor.name().toLower());
        // scopeB itself is the source of the override.
        EXPECT_TRUE(tm.isOverriddenAt("scopeB", "color.accent"));
        // scopeB/leaf inherits — must NOT report own-override.
        EXPECT_TRUE(!tm.isOverriddenAt("scopeB/leaf", "color.accent"));
    }

    // ── Scope tree: removeOverride at nested scope falls back to parent ──
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        const QColor parentColor = QColor("#557799");
        const QColor leafOverride = QColor("#aabbcc");

        tm.setColor("scopeC", "color.accent", parentColor);
        tm.setColor("scopeC/leaf", "color.accent", leafOverride);
        EXPECT_EQ(tm.colorAt("scopeC/leaf", "color.accent").name().toLower(),
                  leafOverride.name().toLower());

        tm.removeOverride("scopeC/leaf", "color.accent");

        // Own override gone — inheritance walk falls back to scopeC.
        EXPECT_TRUE(!tm.isOverriddenAt("scopeC/leaf", "color.accent"));
        EXPECT_EQ(tm.colorAt("scopeC/leaf", "color.accent").name().toLower(),
                  parentColor.name().toLower());
    }

    // ── Scope tree: removeOverride at root scope is a defensive no-op ──
    // The root scope is the BASE — dropping a token there would delete
    // it tree-wide rather than restore inheritance.  Guarded explicitly
    // in ThemeManager.cpp; this test pins the warning + no-op behaviour
    // so a future "cleanup" doesn't accidentally re-enable the delete.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        const QColor before = tm.color("color.accent");
        EXPECT_TRUE(before.isValid());

        tm.removeOverride("", "color.accent");  // root scope

        // Root token must still be present after the refused removal.
        EXPECT_EQ(tm.color("color.accent").name().toLower(),
                  before.name().toLower());
    }

    // ── Scope tree: scopeOrCreate("a/b/c") wires up the full chain ──
    // scopeOrCreate is private; exercise it indirectly via the scope-aware
    // setter, then verify every intermediate path is registered in the
    // tree-walk that drives the editor's container picker.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        tm.setColor("deep/middle/leaf", "color.accent", QColor("#123456"));

        const QStringList paths = tm.containerPaths();
        EXPECT_TRUE(paths.contains(QString()));            // root sentinel
        EXPECT_TRUE(paths.contains("deep"));
        EXPECT_TRUE(paths.contains("deep/middle"));
        EXPECT_TRUE(paths.contains("deep/middle/leaf"));
        // Only the leaf carries the override; intermediates exist but are
        // empty (they got created on the walk down from root).
        EXPECT_TRUE(!tm.isOverriddenAt("deep", "color.accent"));
        EXPECT_TRUE(!tm.isOverriddenAt("deep/middle", "color.accent"));
        EXPECT_TRUE(tm.isOverriddenAt("deep/middle/leaf", "color.accent"));
    }

    // ── Scope tree: theme JSON merges into pre-seeded applet scopes ──
    // seedBuiltinDefaults() creates applet/{tx,rx,comp} before every
    // load.  Saved user overrides under those paths must merge into the
    // existing nodes rather than being read into discarded duplicates.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        const QString themeName = QString("Scope Merge Probe");
        EXPECT_TRUE(tm.saveCurrentThemeAs(themeName));
        EXPECT_EQ(tm.activeTheme(), themeName);

        const int rxFreqSize = 41;
        const int vfoFreqSize = 37;
        const QColor compColor("#123abc");
        tm.setSizing("applet/rx", "font.size.freq", rxFreqSize);
        tm.setSizing("spectrum/vfo", "font.size.freq", vfoFreqSize);
        tm.setColor("applet/comp", "color.slider.foreground", compColor);

        EXPECT_EQ(tm.sizingAt("applet/rx", "font.size.freq"), rxFreqSize);
        EXPECT_EQ(tm.sizingAt("spectrum/vfo", "font.size.freq"), vfoFreqSize);
        EXPECT_EQ(tm.colorAt("applet/comp", "color.slider.foreground").name().toLower(),
                  compColor.name().toLower());

        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_TRUE(tm.setActiveTheme(themeName));

        EXPECT_EQ(tm.sizingAt("applet/rx", "font.size.freq"), rxFreqSize);
        EXPECT_EQ(tm.sizingAt("spectrum/vfo", "font.size.freq"), vfoFreqSize);
        EXPECT_EQ(tm.colorAt("applet/comp", "color.slider.foreground").name().toLower(),
                  compColor.name().toLower());
    }

    // ── Scope tree: themes with no applet overrides keep seeded defaults ──
    // A sparse user theme that does not mention applet/* should still
    // inherit the built-in per-applet differentiation after load.
    {
        const QString sparseDir = settingsProfile.path() + "/_sparse_theme_src";
        QDir().mkpath(sparseDir);
        const QString sparsePath = sparseDir + "/sparse-theme.json";
        QFile sf(sparsePath);
        EXPECT_TRUE(sf.open(QIODevice::WriteOnly));
        sf.write(R"({
            "schemaVersion": 2,
            "name": "Sparse Scope Probe",
            "scopes": {
                "root": {
                    "tokens": {
                        "color.accent": "#102030"
                    }
                }
            }
        })");
        sf.close();

        QString sparseErr;
        const QString importedSparse = tm.importThemeFromFile(
            sparsePath, &sparseErr);
        EXPECT_EQ(importedSparse, QString("Sparse Scope Probe"));
        EXPECT_TRUE(sparseErr.isEmpty());
        EXPECT_EQ(tm.color("color.accent").name().toLower(),
                  QString("#102030"));
        EXPECT_EQ(tm.colorAt("applet/rx", "color.slider.foreground").name().toLower(),
                  QString("#4dd87a"));
        EXPECT_EQ(tm.colorAt("applet/comp", "color.slider.foreground").name().toLower(),
                  QString("#ffb84d"));
    }

    // ── Compound font tokens: setFontToken round-trip ──
    // setFontToken stores a ThemeFont; fontTokenAt reads it back via the
    // same scope-walk used by every other accessor.  Pins the per-field
    // round-trip (family + size + color) so a future field add doesn't
    // accidentally drop a field at write or read.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        ThemeFont in;
        in.family = QString("Inter Display");
        in.size   = 18;
        in.color  = QColor("#deadbe");

        tm.setFontToken("font.family.ui", in);
        const ThemeFont out = tm.fontToken("font.family.ui");
        EXPECT_EQ(out.family, in.family);
        EXPECT_EQ(out.size,   in.size);
        EXPECT_EQ(out.color.name().toLower(), in.color.name().toLower());

        // value() on a ThemeFont must downgrade to the family string —
        // the ~35 legacy callers that read `tm.value("font.family.ui")`
        // for the bare typeface name rely on this transparent shim.
        EXPECT_EQ(tm.value("font.family.ui"), in.family);

        // cssFragment("font.size.<role>") virtual lookup: when no scalar
        // font.size.freq exists but font.family.freq is a ThemeFont with
        // a non-zero size, cssFragment must return that embedded size.
        // This is the bug we fixed mid-PR.
        ThemeFont freq;
        freq.family = QString("DSEG7 Modern");
        freq.size   = 34;
        tm.setFontToken("font.family.freq", freq);
        EXPECT_EQ(tm.cssFragment("font.size.freq"), QString("34"));
        // The corresponding sizing() virtual lookup must also pick it up
        // so paint code that composes a QFont sized off the compound's
        // embedded size reads the same number QSS templates do.
        EXPECT_EQ(tm.sizing("font.size.freq"), 34);
    }

    // ── Compound font + JSON persistence: v1 → v2 migration round-trip ──
    // Drive importThemeFromFile with a v1 file that contains both a
    // primitives-eligible alias and a compound font, then mutate via
    // setColor (which auto-saves) and assert:
    //   1. the file on disk is now v2 schema (migrated cleanly),
    //   2. the compound font persisted in {family, size, color} shape,
    //   3. unloading + reloading the theme produces identical values.
    {
        const QString v1Dir = settingsProfile.path() + "/_v1_src";
        QDir().mkpath(v1Dir);
        const QString v1Path = v1Dir + "/v1-source.json";
        QFile v1(v1Path);
        EXPECT_TRUE(v1.open(QIODevice::WriteOnly));
        v1.write(R"({
            "schemaVersion": 1,
            "name": "V1 Migrate Probe",
            "tokens": {
                "color": { "accent": "#cafe42" },
                "font": {
                    "family": {
                        "ui": {
                            "family": "Inter",
                            "size":   13,
                            "color":  "#aabbcc"
                        }
                    }
                }
            }
        })");
        v1.close();

        QString impErr;
        const QString imported = tm.importThemeFromFile(v1Path, &impErr);
        EXPECT_EQ(imported, QString("V1 Migrate Probe"));
        EXPECT_TRUE(impErr.isEmpty());
        EXPECT_EQ(tm.color("color.accent").name().toLower(),
                  QString("#cafe42"));
        EXPECT_EQ(tm.fontToken("font.family.ui").size, 13);

        // Mutate a token at root — this calls saveActiveTheme(), which
        // writes the file in v2 schema regardless of how it was loaded.
        const QColor mutated = QColor("#abcdef");
        tm.setColor("color.accent", mutated);

        // Locate the on-disk file via the user-dir convention used by
        // importThemeFromFile().
        const QString userDir =
            QStandardPaths::writableLocation(
                QStandardPaths::GenericConfigLocation)
            + "/AetherSDR/themes";
        const QString savedPath = userDir + "/V1 Migrate Probe.json";
        EXPECT_TRUE(QFile::exists(savedPath));

        QFile saved(savedPath);
        EXPECT_TRUE(saved.open(QIODevice::ReadOnly));
        const QByteArray bytes = saved.readAll();
        saved.close();
        const QJsonDocument savedDoc = QJsonDocument::fromJson(bytes);
        EXPECT_TRUE(savedDoc.isObject());
        const QJsonObject savedRoot = savedDoc.object();
        // Migrated v1 → v2: schemaVersion bumped, scopes wrapper present.
        EXPECT_EQ(savedRoot.value("schemaVersion").toInt(), 2);
        EXPECT_TRUE(savedRoot.contains("scopes"));
        const QJsonObject scopes = savedRoot.value("scopes").toObject();
        EXPECT_TRUE(scopes.contains("root"));
        const QJsonObject rootScope =
            scopes.value("root").toObject().value("tokens").toObject();
        EXPECT_TRUE(rootScope.contains("color.accent"));
        EXPECT_EQ(rootScope.value("color.accent").toString().toLower(),
                  QString("#abcdef"));
        // Compound font persisted as a JSON object with the documented
        // {family, size, color} shape — NOT as a nested scope.  A
        // future loader change that re-routes compound fonts through
        // flattenTokens()'s recurse path would break this assertion.
        EXPECT_TRUE(rootScope.contains("font.family.ui"));
        const QJsonValue compoundVal = rootScope.value("font.family.ui");
        EXPECT_TRUE(compoundVal.isObject());
        const QJsonObject compoundObj = compoundVal.toObject();
        EXPECT_EQ(compoundObj.value("family").toString(), QString("Inter"));
        EXPECT_EQ(compoundObj.value("size").toInt(), 13);
        EXPECT_EQ(compoundObj.value("color").toString().toLower(),
                  QString("#aabbcc"));

        // Reload from disk through a full theme switch and verify the
        // values survive the v2 path.
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_TRUE(tm.setActiveTheme("V1 Migrate Probe"));
        EXPECT_EQ(tm.color("color.accent").name().toLower(),
                  mutated.name().toLower());
        const ThemeFont rt = tm.fontToken("font.family.ui");
        EXPECT_EQ(rt.family, QString("Inter"));
        EXPECT_EQ(rt.size,   13);
        EXPECT_EQ(rt.color.name().toLower(), QString("#aabbcc"));
    }

    // ---- round-trip correctness (#3184) ----
    //
    // Three independent losses, each silent: the file still loads, so nothing
    // announces that something went missing.
    {
        // (1) A radial gradient must keep its CENTRE across save + reload.
        //
        // The writer emitted centerX/centerY as two scalars; the reader only
        // looked for a "center" ARRAY, so the centre silently reverted to the
        // {0.5, 0.5} default. `radius` used the same key on both sides and DID
        // survive, which made the loss look like a half-working feature.
        ThemeGradient g;
        g.type   = ThemeGradient::Radial;
        g.center = QPointF(0.2, 0.8);      // deliberately not the 0.5,0.5 default
        g.radius = 0.7;
        g.stops  = { {0.0, QColor("#000000")}, {1.0, QColor("#ffffff")} };
        tm.setGradient("color.test.radial", g);

        EXPECT_TRUE(tm.saveCurrentThemeAs("Radial Round Trip"));
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_TRUE(tm.setActiveTheme("Radial Round Trip"));

        const ThemeGradient rt = tm.gradient("color.test.radial");
        EXPECT_EQ(rt.type, ThemeGradient::Radial);
        EXPECT_TRUE(qFuzzyCompare(rt.center.x(), 0.2));   // was 0.5 before the fix
        EXPECT_TRUE(qFuzzyCompare(rt.center.y(), 0.8));   // was 0.5 before the fix
        EXPECT_TRUE(qFuzzyCompare(rt.radius,     0.7));
    }

    {
        // (2) The reader still accepts the OLD centerX/centerY shape, so a
        // theme written by a pre-fix build keeps its gradient instead of being
        // stranded at the default.
        QTemporaryDir legacyDir;
        EXPECT_TRUE(legacyDir.isValid());
        const QString path = legacyDir.filePath(QStringLiteral("legacy.json"));
        QFile f(path);
        EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(R"({
          "schemaVersion": 2, "name": "Legacy Centre",
          "scopes": { "root": { "tokens": {
            "color.test.legacy": { "type": "radial-gradient", "angle": 180,
              "centerX": 0.25, "centerY": 0.75, "radius": 0.6,
              "stops": [ {"at":0.0,"color":"#000000"}, {"at":1.0,"color":"#ffffff"} ] }
          } } } })");
        f.close();

        QString impErr;
        const QString name = tm.importThemeFromFile(path, &impErr);
        EXPECT_EQ(name, QString("Legacy Centre"));
        EXPECT_TRUE(impErr.isEmpty());

        const ThemeGradient lg = tm.gradient("color.test.legacy");
        EXPECT_TRUE(qFuzzyCompare(lg.center.x(), 0.25));
        EXPECT_TRUE(qFuzzyCompare(lg.center.y(), 0.75));
    }

    {
        // (3) Exporting the ACTIVE theme must not drop scoped tokens.
        //
        // The old export walked m_tokens, which is a reference into the ROOT
        // SCOPE ONLY — every child scope lives in the scope tree and was simply
        // absent. It wrote a flat top-level "tokens" object, which the reader's
        // legacy fallback still accepts, so the file loaded cleanly and had
        // quietly lost its per-applet overrides.
        // Fork first: a built-in can't be re-imported by name (importThemeFromFile
        // refuses to shadow one), and the re-import below is the assertion that
        // actually matters.
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_TRUE(tm.saveCurrentThemeAs("Export Round Trip"));
        tm.setColor(QStringLiteral("applet/tx"),
                    QStringLiteral("color.slider.foreground"),
                    QColor("#123456"));

        QTemporaryDir tmp;
        EXPECT_TRUE(tmp.isValid());
        const QString out = tmp.filePath(QStringLiteral("exported.json"));
        QString err;
        EXPECT_TRUE(tm.exportThemeToFile(tm.activeTheme(), out, &err));

        QFile ef(out);
        EXPECT_TRUE(ef.open(QIODevice::ReadOnly));
        const QJsonObject doc = QJsonDocument::fromJson(ef.readAll()).object();
        ef.close();

        // Schema-2 shape, not the flat legacy dump.
        EXPECT_TRUE(doc.contains("scopes"));
        const QJsonObject root = doc.value("scopes").toObject()
                                    .value("root").toObject();
        // The scoped override survived the export.
        const QJsonObject applet = root.value("scopes").toObject()
                                       .value("applet").toObject();
        const QJsonObject tx = applet.value("scopes").toObject()
                                     .value("tx").toObject();
        EXPECT_EQ(tx.value("tokens").toObject()
                    .value("color.slider.foreground").toString().toLower(),
                  QString("#123456"));

        // applet/rx was NOT overwritten above, so it still carries the bundled
        // theme's ALIAS — the shape every scoped token actually ships in. An
        // exported document that has scopes but no `primitives` is WORSE than
        // one that has neither: the alias survives into the file, finds no
        // palette on import, and resolveAlias() hands QColor the literal
        // "{color.green.500}". Pin both halves.
        const QJsonObject rx = applet.value("scopes").toObject()
                                     .value("rx").toObject();
        EXPECT_EQ(rx.value("tokens").toObject()
                    .value("color.slider.foreground").toString(),
                  QString("{color.green.500}"));
        EXPECT_TRUE(doc.contains("primitives"));

        // The assertion that inspecting JSON can't make: import the file back
        // and read through the resolving API. Fails with an invalid QColor if
        // `primitives` ever goes missing again, whatever the JSON looks like.
        QString impErr;
        const QString reimported = tm.importThemeFromFile(out, &impErr);
        EXPECT_TRUE(!reimported.isEmpty());
        EXPECT_TRUE(impErr.isEmpty());
        const QColor rxSlider = tm.colorAt(QStringLiteral("applet/rx"),
                                           QStringLiteral("color.slider.foreground"));
        EXPECT_TRUE(rxSlider.isValid());
        EXPECT_EQ(rxSlider.name().toLower(), QString("#4dd87a"));  // {color.green.500}
        EXPECT_EQ(tm.colorAt(QStringLiteral("applet/tx"),
                             QStringLiteral("color.slider.foreground"))
                    .name().toLower(),
                  QString("#123456"));
    }

    {
        // (4) A radial gradient stored as a PRIMITIVE keeps its centre and
        // radius too.
        //
        // The primitives palette had its own hand-rolled gradient writer that
        // emitted type/angle/stops only — no centre, no radius, for either
        // gradient type. Same loss as the scope-level one a tier down, and one
        // the reader cannot recover from: there is no centerX in the file to
        // fall back to either. Both tiers now share gradientToJson().
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        QTemporaryDir pdir;
        EXPECT_TRUE(pdir.isValid());
        const QString ppath = pdir.filePath(QStringLiteral("prim-radial.json"));
        QFile pf(ppath);
        EXPECT_TRUE(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        pf.write(R"({
          "schemaVersion": 2, "name": "Primitive Radial",
          "primitives": {
            "gradient.spot": { "type": "radial-gradient", "angle": 0,
              "center": [0.3, 0.7], "radius": 0.9,
              "stops": [ {"at":0.0,"color":"#112233"}, {"at":1.0,"color":"#445566"} ] }
          },
          "scopes": { "root": { "tokens": {
            "color.test.spot": "{gradient.spot}"
          } } } })");
        pf.close();

        QString pErr;
        EXPECT_EQ(tm.importThemeFromFile(ppath, &pErr), QString("Primitive Radial"));
        EXPECT_TRUE(qFuzzyCompare(tm.gradient("color.test.spot").center.x(), 0.3));

        // Re-save through the writer and reload: centre and radius must still
        // be there. Before the shared writer both reverted to the {0.5, 0.5}
        // / 0.5 defaults on exactly this hop.
        EXPECT_TRUE(tm.saveCurrentThemeAs("Primitive Radial Saved"));
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_TRUE(tm.setActiveTheme("Primitive Radial Saved"));

        const ThemeGradient rt = tm.gradient("color.test.spot");
        EXPECT_EQ(rt.type, ThemeGradient::Radial);
        EXPECT_TRUE(qFuzzyCompare(rt.center.x(), 0.3));   // was 0.5 before the fix
        EXPECT_TRUE(qFuzzyCompare(rt.center.y(), 0.7));   // was 0.5 before the fix
        EXPECT_TRUE(qFuzzyCompare(rt.radius,     0.9));   // was 0.5 before the fix
    }

    {
        // (5) cssFragment() warns for an unknown token — once per theme.
        //
        // The warning IS the fix, so the warning is what has to be pinned.
        // LogManager installs a message handler, so it never reaches stderr;
        // capture it directly.
        static QStringList s_captured;
        static QtMessageHandler s_prev = nullptr;
        s_captured.clear();
        s_prev = qInstallMessageHandler(
            [](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
                // Match the probe token itself, not merely "unknown token": a
                // theme switch reapplies every tracked stylesheet, so a
                // pre-existing template typo would otherwise inflate the count.
                if (type == QtWarningMsg
                    && msg.contains("color.definitely.not.a.token"))
                    s_captured << msg;
                if (s_prev) s_prev(type, ctx, msg);
            });

        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_TRUE(tm.cssFragment("color.definitely.not.a.token").isEmpty());
        EXPECT_EQ(s_captured.size(), 1);

        // Warned once — resolveFor() runs on every tracked-stylesheet reapply,
        // so an unguarded warning would flood the log.
        for (int i = 0; i < 5; ++i) tm.cssFragment("color.definitely.not.a.token");
        EXPECT_EQ(s_captured.size(), 1);

        // ...but once per THEME, not once per process: switching themes must
        // re-arm it, or a token only the incoming theme is missing goes
        // unreported because some earlier theme already burned the one warning.
        EXPECT_TRUE(tm.setActiveTheme("Default Light"));
        tm.cssFragment("color.definitely.not.a.token");
        EXPECT_EQ(s_captured.size(), 2);

        qInstallMessageHandler(s_prev);
    }

    {
        // (6) Importing a file this build just wrote must not warn that the
        // file comes from a newer build. The guard tested schemaVersion > 1
        // while both write paths emit 2, so every ordinary save/export round
        // trip tripped it — and a warning that fires on the common case
        // trains operators to ignore the real one.
        static QStringList s_verWarnings;
        static QtMessageHandler s_verPrev = nullptr;
        s_verWarnings.clear();
        s_verPrev = qInstallMessageHandler(
            [](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
                if (type == QtWarningMsg && msg.contains("newer than this build"))
                    s_verWarnings << msg;
                if (s_verPrev) s_verPrev(type, ctx, msg);
            });

        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_TRUE(tm.saveCurrentThemeAs("Version Guard Fork"));
        QTemporaryDir vdir;
        EXPECT_TRUE(vdir.isValid());
        const QString vout = vdir.filePath(QStringLiteral("version-guard.json"));
        QString vErr;
        EXPECT_TRUE(tm.exportThemeToFile(tm.activeTheme(), vout, &vErr));

        QString vImpErr;
        EXPECT_TRUE(!tm.importThemeFromFile(vout, &vImpErr).isEmpty());
        EXPECT_EQ(s_verWarnings.size(), 0);

        qInstallMessageHandler(s_verPrev);
    }

    {
        QTemporaryDir source;
        EXPECT_TRUE(source.isValid());
        const QString path = source.filePath(QStringLiteral("stylesheet-tokens.json"));
        QFile f(path);
        EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(R"({
          "schemaVersion": 2,
          "name": "Stylesheet Tokens",
          "baseTheme": "Default Light",
          "primitives": { "incorrect": "unknown-color", "valid": "#80112233" },
          "scopes": { "root": {
            "tokens": {
              "color.accent": "{incorrect}",
              "color.test.named": "steelblue",
              "color.test.alpha": "{valid}",
              "color.test.missing": "unknown-color",
              "color.test.gradient": { "type": "linear-gradient", "angle": 45,
                "stops": [ {"at": 0, "color": "#123456"}, {"at": 1, "color": "#abcdef"} ] },
              "font.family.ui": { "family": "DejaVu Sans", "size": 13 },
              "font.family.mono": "Noto Sans Mono",
              "font.size.test": "14.5"
            },
            "scopes": {
              "fixture": { "tokens": {
                "color.accent": "#112244",
                "font.family.ui": "Noto Sans"
              }, "scopes": {
                "child": { "tokens": {
                  "color.accent": "unknown-color",
                  "color.test.gradient": { "type": "linear-gradient", "stops": [] },
                  "font.family.ui": { "family": "", "size": 13 }
                } }
              } }
            }
          } }
        })");
        f.close();

        QString error;
        EXPECT_EQ(tm.importThemeFromFile(path, &error), QString("Stylesheet Tokens"));
        EXPECT_TRUE(error.isEmpty());
        EXPECT_EQ(tm.cssFragment("color.accent"), QString("#0088b0"));
        EXPECT_EQ(tm.cssFragment("color.test.named"), QString("#4682b4"));
        EXPECT_EQ(tm.cssFragment("color.test.alpha"), QString("rgba(17, 34, 51, 0.502)"));
        EXPECT_TRUE(tm.cssFragment("color.test.missing").isEmpty());
        EXPECT_TRUE(tm.cssFragment("color.test.gradient").startsWith("qlineargradient("));
        EXPECT_EQ(tm.cssFragment("font.family.ui"), QString("\"DejaVu Sans\""));
        EXPECT_EQ(tm.cssFragment("font.family.mono"), QString("\"Noto Sans Mono\""));
        EXPECT_EQ(tm.cssFragment("font.size.test"), QString("14.5"));

        QWidget applet;
        applet.setProperty("themeContainer", QStringLiteral("fixture/child"));
        QLabel label(&applet);
        tm.applyStyleSheet(&label, QStringLiteral(
            "color: {{color.accent}}; font-family: {{font.family.ui}};"));
        label.ensurePolished();
        EXPECT_EQ(label.palette().color(label.foregroundRole()), QColor("#112244"));
        EXPECT_EQ(label.font().family(), QString("Noto Sans"));

        // A gradient without stops is invalid: the parent scope's gradient is
        // used and the token is logged.
        static int s_gradientWarnings = 0;
        static QtMessageHandler s_gradientPrev = nullptr;
        s_gradientWarnings = 0;
        s_gradientPrev = qInstallMessageHandler(
            [](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
                if (type == QtWarningMsg && msg.contains("ignoring invalid stylesheet token")
                    && msg.contains("color.test.gradient")) {
                    ++s_gradientWarnings;
                }
                if (s_gradientPrev) {
                    s_gradientPrev(type, ctx, msg);
                }
            });
        EXPECT_EQ(tm.cssFragment(&applet, "color.test.gradient"),
                  tm.cssFragment("color.test.gradient"));
        EXPECT_EQ(s_gradientWarnings, 1);
        qInstallMessageHandler(s_gradientPrev);
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
    }

    // ---- reset-to-factory follows the ACTIVE theme's base (#3184) ----
    //
    // The factory snapshot was hardcoded to default-dark.json, so pressing
    // "Reset to default" while editing Default Light restored the DARK value.
    // That is wrong for most of the root tokens the two bundled themes
    // share — including color.background.0, which flipped a near-white
    // background to near-black.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        const QColor darkBg     = tm.factoryColor("color.background.0");
        const QColor darkAccent = tm.factoryColor("color.accent");
        EXPECT_EQ(darkBg.name().toLower(),     QString("#0f0f1a"));
        EXPECT_EQ(darkAccent.name().toLower(), QString("#00b4d8"));

        // Switching base must RE-snapshot, not serve the previous one.
        EXPECT_TRUE(tm.setActiveTheme("Default Light"));
        const QColor lightBg     = tm.factoryColor("color.background.0");
        const QColor lightAccent = tm.factoryColor("color.accent");
        EXPECT_EQ(lightBg.name().toLower(),     QString("#f5f5f8"));
        EXPECT_EQ(lightAccent.name().toLower(), QString("#0088b0"));

        // And back again — proves the snapshot isn't a one-shot latch.
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_EQ(tm.factoryColor("color.background.0").name().toLower(),
                  QString("#0f0f1a"));
    }

    // ---- the color.canon.* group (RFC #6226) resolves in BOTH bundled
    //      themes, and its text and focus pairs meet docs/a11y.md ----
    //
    // The theme seed covers default-dark.json only, so a typo'd alias in
    // default-light.json would otherwise ship unnoticed. The pairs are the
    // ones the About window draws: link text on the ground, the Logbook
    // button's text on its fill and hover fill, card keys on the nested card,
    // and the gold focus ring on the button fill.
    {
        const QStringList canonTokens = {
            "ground", "raised", "nested", "control", "ink", "inkSoft", "muted",
            "line", "lineHi", "cyan", "aqua", "onAccent", "sparkHot", "sparkGold",
            "sparkGoldHot", "danger", "bloom.blue", "bloom.teal", "grid",
            "category.cyan", "category.aqua", "category.blue", "category.amber",
            "category.violet", "category.rose", "category.teal",
        };
        auto contrast = [](const QColor& a, const QColor& b) {
            auto lum = [](const QColor& c) {
                auto lin = [](double v) {
                    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
            };
            const double la = lum(a), lb = lum(b);
            return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
        };
        for (const QString theme : {QStringLiteral("AetherSDR 2027"),
                                    QStringLiteral("AetherSDR 2026"),
                                    QStringLiteral("Default Light")}) {
            EXPECT_TRUE(tm.setActiveTheme(theme));
            for (const QString& t : canonTokens) {
                const QColor c = tm.factoryColor("color.canon." + t);
                if (!c.isValid()) {
                    std::fprintf(stderr, "  %s: color.canon.%s does not resolve\n",
                                 qPrintable(theme), qPrintable(t));
                }
                EXPECT_TRUE(c.isValid());
            }
            auto canon = [&](const char* t) { return tm.factoryColor(QStringLiteral("color.canon.") + t); };
            EXPECT_TRUE(canon("ink") != canon("inkSoft"));
            const struct { const char* fg; const char* bg; double floor; } pairs[] = {
                {"cyan", "ground", 4.5},      // footer links; close button focus ring
                {"cyan", "control", 4.5},     // Logbook button text
                {"aqua", "nested", 4.5},      // Logbook button text, hovered
                {"muted", "nested", 4.5},     // build-card keys
                {"inkSoft", "nested", 4.5},   // build-card values
                {"muted", "ground", 4.5},     // version line, close button
                {"sparkGold", "control", 3.0},  // Logbook button focus ring
                // A destructive button's text on the button fill, and on the
                // hover fill some canon sheets use (#7120).
                {"danger", "control", 4.5}, {"danger", "nested", 4.5},
                // Updates window: chapter dots and highlight-card edges are
                // non-text marks on the ground and the raised card (3:1).
                {"category.cyan", "ground", 3.0},   {"category.cyan", "raised", 3.0},
                {"category.aqua", "ground", 3.0},   {"category.aqua", "raised", 3.0},
                {"category.blue", "ground", 3.0},   {"category.blue", "raised", 3.0},
                {"category.amber", "ground", 3.0},  {"category.amber", "raised", 3.0},
                {"category.violet", "ground", 3.0}, {"category.violet", "raised", 3.0},
                {"category.rose", "ground", 3.0},   {"category.rose", "raised", 3.0},
                {"category.teal", "ground", 3.0},   {"category.teal", "raised", 3.0},
            };
            for (const auto& pr : pairs) {
                const double r = contrast(canon(pr.fg), canon(pr.bg));
                if (r < pr.floor) {
                    std::fprintf(stderr, "  %s: canon.%s on canon.%s is %.2f:1, floor %.1f:1\n",
                                 qPrintable(theme), pr.fg, pr.bg, r, pr.floor);
                }
                EXPECT_TRUE(r >= pr.floor);
            }

            // The primary action: onAccent text on every brand-gradient
            // stop. Dark clears the 4.5:1 text floor. Light does not (white
            // measures 3.7 and 3.3:1 on the middle and teal stops), which
            // RFC #6226 accepts for About's OK pending a brand-gradient
            // ruling (#6239); 3.0:1 records that, so neither side drifts
            // without this test noticing.
            const QBrush gradient = tm.brush(QStringLiteral("color.brand.gradient"),
                                             QRect(0, 0, 100, 10));
            EXPECT_TRUE(gradient.gradient() != nullptr);
            if (const QGradient* g = gradient.gradient()) {
                const double floor = theme != QStringLiteral("Default Light") ? 4.5 : 3.0;
                EXPECT_TRUE(g->stops().size() >= 2);
                for (const QGradientStop& stop : g->stops()) {
                    const double r = contrast(canon("onAccent"), stop.second);
                    if (r < floor) {
                        std::fprintf(stderr, "  %s: canon.onAccent on gradient stop %s is %.2f:1, floor %.1f:1\n",
                                     qPrintable(theme), qPrintable(stop.second.name()), r, floor);
                    }
                    EXPECT_TRUE(r >= floor);
                }
            }
        }
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
    }

    // ---- Default Light's status accents against the grounds they are drawn
    //      on: warning is also text, so it takes 4.5:1 except on the two
    //      control grounds; success and danger are held to 3:1, marks only.
    //      Known text shortfalls, to be fixed separately: success on nested
    //      (3.92) and control (3.26), danger on control (3.95) ----
    {
        auto contrast = [](const QColor& a, const QColor& b) {
            auto lum = [](const QColor& c) {
                auto lin = [](double v) {
                    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
            };
            const double la = lum(a), lb = lum(b);
            return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
        };
        EXPECT_TRUE(tm.setActiveTheme("Default Light"));
        const struct { const char* ground; double warningFloor; } grounds[] = {
            {"color.background.0", 4.5}, {"color.background.1", 4.5},
            {"color.background.2", 3.0}, {"color.canon.ground", 4.5},
            {"color.canon.raised", 4.5}, {"color.canon.nested", 4.5},
            {"color.canon.control", 3.0},
        };
        for (const auto& g : grounds) {
            const QColor ground = tm.factoryColor(g.ground);
            const struct { const char* token; double floor; } accents[] = {
                {"color.accent.warning", g.warningFloor},
                {"color.accent.success", 3.0},
                {"color.accent.danger", 3.0},
            };
            for (const auto& a : accents) {
                const QColor accent = tm.factoryColor(a.token);
                EXPECT_TRUE(accent.isValid() && ground.isValid());
                const double r = contrast(accent, ground);
                if (r < a.floor) {
                    std::fprintf(stderr, "  Default Light: %s on %s is %.2f:1, floor %.1f:1\n",
                                 a.token, g.ground, r, a.floor);
                }
                EXPECT_TRUE(r >= a.floor);
            }
        }
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
    }

    // ---- the color.log.* group (#7037): every log text color resolves in
    //      BOTH bundled themes and clears 4.5:1 on color.canon.nested, the
    //      ground both log panes draw on; the shared highlighter repaints
    //      lines already in the document when the theme switches ----
    {
        auto contrast = [](const QColor& a, const QColor& b) {
            auto lum = [](const QColor& c) {
                auto lin = [](double v) {
                    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
            };
            const double la = lum(a), lb = lum(b);
            return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
        };
        const QStringList logTokens = {
            "time", "category", "info", "protocol", "warning", "critical", "number",
        };
        for (const QString theme : {QStringLiteral("AetherSDR 2027"),
                                    QStringLiteral("AetherSDR 2026"),
                                    QStringLiteral("Default Light")}) {
            EXPECT_TRUE(tm.setActiveTheme(theme));
            const QColor ground = tm.factoryColor(QStringLiteral("color.canon.nested"));
            for (const QString& t : logTokens) {
                const QColor c = tm.factoryColor("color.log." + t);
                EXPECT_TRUE(c.isValid());
                const double r = contrast(c, ground);
                if (r < 4.5) {
                    std::fprintf(stderr, "  %s: color.log.%s on canon.nested is %.2f:1, floor 4.5:1\n",
                                 qPrintable(theme), qPrintable(t), r);
                }
                EXPECT_TRUE(r >= 4.5);
            }
        }

        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        QTextDocument doc;
        doc.setPlainText(QStringLiteral("[09:40:00.001] WRN aether.audio: underrun 12 on RX"));
        auto* highlighter = new LogSyntaxHighlighter(&doc, nullptr);
        Q_UNUSED(highlighter);
        // The level token "WRN" sits at column 15.
        auto foregroundAt = [&doc](int column) {
            const QTextBlock block = doc.firstBlock();
            for (const QTextLayout::FormatRange& range : block.layout()->formats()) {
                if (column >= range.start && column < range.start + range.length) {
                    return range.format.foreground().color();
                }
            }
            return QColor();
        };
        EXPECT_EQ(foregroundAt(15).name(), tm.color("color.log.warning").name());
        const QString darkWarning = foregroundAt(15).name();
        EXPECT_TRUE(tm.setActiveTheme("Default Light"));
        EXPECT_EQ(foregroundAt(15).name(), tm.color("color.log.warning").name());
        EXPECT_TRUE(foregroundAt(15).name() != darkWarning);
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_EQ(foregroundAt(15).name(), darkWarning);
    }

    // ---- the canon scope maps the base tokens onto color.canon.* in BOTH
    //      bundled themes, for the windows under it (AetherRX, AetherTX) ----
    //
    // A scope value can alias only a primitive, so default-dark.json repeats
    // the canon hex values there: this is what notices if one side moves.
    {
        const struct { const char* token; const char* canon; } mapped[] = {
            {"color.background.0", "raised"},  {"color.background.1", "nested"},
            {"color.background.2", "control"}, {"color.background.3", "lineHi"},
            {"color.text.primary", "ink"},     {"color.text.secondary", "inkSoft"},
            {"color.text.label", "muted"},     {"color.border.subtle", "line"},
            {"color.border.strong", "lineHi"}, {"color.accent", "cyan"},
            {"color.accent.bright", "aqua"},   {"color.knob.background", "control"},
            {"color.knob.foreground", "cyan"}, {"color.slider.background", "control"},
            {"color.slider.foreground", "cyan"},
        };
        for (const QString theme : {QStringLiteral("AetherSDR 2027"),
                                    QStringLiteral("AetherSDR 2026"),
                                    QStringLiteral("Default Light")}) {
            EXPECT_TRUE(tm.setActiveTheme(theme));
            // The windows declare child containers; they inherit the scope.
            tm.registerDeclaredContainer(QStringLiteral("canon/aetherRx"));
            for (const auto& m : mapped) {
                // 2027's slider fill is the deeper blue of AetherTX's traces.
                const bool slider = theme == QLatin1String("AetherSDR 2027")
                    && QLatin1String(m.token) == QLatin1String("color.slider.foreground");
                const QString canon = QStringLiteral("color.canon.") + QLatin1String(slider ? "wave" : m.canon);
                const QColor want = tm.colorAt(QStringLiteral("canon/aetherRx"), canon);
                const QColor got = tm.colorAt(QStringLiteral("canon/aetherRx"), m.token);
                if (got.rgba() != want.rgba()) {
                    std::fprintf(stderr, "  %s: %s under canon/aetherRx is %s, %s is %s\n",
                                 qPrintable(theme), m.token, qPrintable(got.name(QColor::HexArgb)),
                                 qPrintable(canon), qPrintable(want.name(QColor::HexArgb)));
                }
                EXPECT_TRUE(got.rgba() == want.rgba());
            }
            // Outside the scope nothing moves.
            EXPECT_TRUE(tm.colorAt(QString(), "color.background.0").rgba()
                        == tm.color("color.background.0").rgba());
        }
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
    }

    // ---- a USER theme resets to the base it descends from, and keeps
    //      doing so after the operator edits the discriminating token ----
    //
    // This is the branch that carries the risk: the two built-ins are exact
    // name matches, a fork is not. The base is decided once at load — from
    // recorded parentage where we have it, from background luminance where we
    // don't — because the thing that reads it is the Reset button, and the
    // operator presses Reset exactly when a value is already wrong. Deriving
    // it live meant a fork of Light whose background had been dragged dark
    // reclassified as dark, and then Reset handed back DARK values for that
    // token and every other one for the rest of the session.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Light"));
        EXPECT_TRUE(tm.saveCurrentThemeAs("My Light Fork"));
        EXPECT_EQ(tm.activeTheme(), QString("My Light Fork"));

        // A pristine fork of Light resets to LIGHT.
        EXPECT_EQ(tm.factoryColor("color.background.0").name().toLower(),
                  QString("#f5f5f8"));
        EXPECT_EQ(tm.factoryColor("color.accent").name().toLower(),
                  QString("#0088b0"));

        // Now break the very token the fallback discriminator reads. The
        // baseline must NOT move: this is the state someone is in when they
        // reach for Reset.
        tm.setColor(QStringLiteral("color.background.0"), QColor("#101018"));
        EXPECT_EQ(tm.factoryColor("color.background.0").name().toLower(),
                  QString("#f5f5f8"));   // was #0f0f1a before this fix
        EXPECT_EQ(tm.factoryColor("color.accent").name().toLower(),
                  QString("#0088b0"));   // was #00b4d8 before this fix

        // Parentage is recorded on disk, so it survives a reload rather than
        // being re-guessed from the (now dark) background.
        EXPECT_TRUE(tm.saveActiveTheme());
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        EXPECT_TRUE(tm.setActiveTheme("My Light Fork"));
        EXPECT_EQ(tm.factoryColor("color.background.0").name().toLower(),
                  QString("#f5f5f8"));

        // A theme with no recorded parentage — the shape of every user theme
        // written before the field existed — still classifies by luminance,
        // which is right for a pristine file.
        QTemporaryDir legacyFork;
        EXPECT_TRUE(legacyFork.isValid());
        const QString lfPath = legacyFork.filePath(QStringLiteral("lf.json"));
        QFile lf(lfPath);
        EXPECT_TRUE(lf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        lf.write(R"({
          "schemaVersion": 2, "name": "Legacy Light Fork",
          "scopes": { "root": { "tokens": {
            "color": { "background": { "0": "#f0f0f4" } }
          } } } })");
        lf.close();
        QString lfErr;
        const QString lfName = tm.importThemeFromFile(lfPath, &lfErr);
        EXPECT_EQ(lfName, QString("Legacy Light Fork"));
        EXPECT_EQ(tm.factoryColor("color.accent").name().toLower(),
                  QString("#0088b0"));   // light base, inferred
    }

    // ---- a theme name that becomes a filename can't carry path structure ----
    //
    // importThemeFromFile() already refused separators; the two entry points
    // where the OPERATOR types the name did not, so the name went straight into
    // a path and could write outside the themes directory.
    {
        EXPECT_TRUE(tm.setActiveTheme("Default Dark"));
        const QString before = tm.activeTheme();

        EXPECT_TRUE(!tm.saveCurrentThemeAs(QStringLiteral("../escape")));
        EXPECT_TRUE(!tm.saveCurrentThemeAs(QStringLiteral("sub/dir")));
        EXPECT_TRUE(!tm.saveCurrentThemeAs(QStringLiteral("back\\slash")));
        // A refused save must not have switched the active theme.
        EXPECT_EQ(tm.activeTheme(), before);
        // Not in the theme list either.
        EXPECT_TRUE(!tm.availableThemes().contains(QStringLiteral("../escape")));

        // A legitimate name still works — the guard rejects separators, not
        // ordinary punctuation.
        EXPECT_TRUE(tm.saveCurrentThemeAs(QStringLiteral("Nigel's Theme (v2)")));
        EXPECT_TRUE(tm.availableThemes().contains(QStringLiteral("Nigel's Theme (v2)")));

        // Rename is the other filename-building entry point.
        EXPECT_TRUE(!tm.renameTheme(QStringLiteral("Nigel's Theme (v2)"),
                                    QStringLiteral("../escaped")));
        EXPECT_TRUE(tm.availableThemes().contains(QStringLiteral("Nigel's Theme (v2)")));

        // Built-in names, the old "Default Dark" included, are reserved in both.
        for (const char* reserved : {"Default Dark", "AetherSDR 2026"}) {
            EXPECT_TRUE(!tm.saveCurrentThemeAs(QString::fromLatin1(reserved)));
            EXPECT_TRUE(!tm.renameTheme(QStringLiteral("Nigel's Theme (v2)"),
                                        QString::fromLatin1(reserved)));
        }

        // The rest of the "typed name becomes a filename" class, rejected on
        // every platform because a theme file is portable — the name is typed
        // on one OS and the file gets opened on another.
        QString why;
        EXPECT_TRUE(!ThemeManager::isValidThemeName(QStringLiteral("C:tricky"), &why));
        EXPECT_TRUE(!why.isEmpty());          // every refusal explains itself
        EXPECT_TRUE(!ThemeManager::isValidThemeName(QStringLiteral("CON")));
        EXPECT_TRUE(!ThemeManager::isValidThemeName(QStringLiteral("com1")));
        EXPECT_TRUE(!ThemeManager::isValidThemeName(QStringLiteral("NUL.backup")));
        EXPECT_TRUE(!ThemeManager::isValidThemeName(QStringLiteral("trailing.")));
        EXPECT_TRUE(!ThemeManager::isValidThemeName(QStringLiteral("new\nline")));
        EXPECT_TRUE(!ThemeManager::isValidThemeName(QStringLiteral("   ")));
        // ...and the ordinary names that must keep working.
        EXPECT_TRUE(ThemeManager::isValidThemeName(QStringLiteral("Nigel's Theme (v2)")));
        EXPECT_TRUE(ThemeManager::isValidThemeName(QStringLiteral("Contest — 40m")));
        EXPECT_TRUE(ThemeManager::isValidThemeName(QStringLiteral("v1.2 draft")));
        EXPECT_TRUE(ThemeManager::isValidThemeName(QStringLiteral("CONTEST")));  // not CON

        // A name is trimmed ONCE and the trimmed form is what reaches disk and
        // the theme list — no key with a trailing space that Win32 would strip
        // off the filename.
        EXPECT_TRUE(tm.saveCurrentThemeAs(QStringLiteral("  Padded Name  ")));
        EXPECT_TRUE(tm.availableThemes().contains(QStringLiteral("Padded Name")));
        EXPECT_EQ(tm.activeTheme(), QString("Padded Name"));
    }

    // Restore Default Dark for any future test additions below.
    tm.setActiveTheme("Default Dark");

    // #4869: a themed slider must not repaint on hover — the canonical
    // slider theme (Theme.h) declares no :hover rule, so the partial-rect
    // update() a hover fires changes no pixels, and at a fractional
    // effective device pixel ratio (a non-100%, non-200% AetherSDR UI
    // scale on a Retina display) that leaves stale pixels behind.
    //
    // The original fix here tried to clear Qt::WA_Hover instead, on the
    // theory that our stylesheet's absence of a :hover rule was why Qt set
    // it. Wrong (review on #4923, credit NF0T): AetherSDR forces the
    // Fusion style app-wide, and QFusionStyle::polish() sets WA_Hover on
    // every QAbstractSlider by widget type regardless of stylesheet — so
    // the attribute can't be reliably cleared, only raced. This version
    // swallows the hover events themselves (SliderHoverSuppressor in
    // Theme.h), which doesn't care how or when the attribute got set.
    // Pins the three cases the #4923 review found the old approach missed:
    {
        QWidget host;
        auto* layout = new QVBoxLayout(&host);

        // A plain QSlider styled via applyPrimarySliderStyle() — the
        // helper's own direct contract.
        auto* styled = new HoverCountingSlider(Qt::Horizontal);
        applyPrimarySliderStyle(styled);
        layout->addWidget(styled);

        // A GuardedSlider styled via ThemeManager::applyStyleSheet()
        // directly, the way EqApplet's band sliders and TitleBar's
        // master/headphone sliders actually do it — NEVER routed through
        // applyPrimarySliderStyle() at all. Only GuardedSlider's own
        // constructor filter can cover this one (Blocker 2 on #4923).
        auto* guarded = new HoverCountingGuardedSlider(Qt::Horizontal);
        AetherSDR::ThemeManager::instance().applyStyleSheet(
            guarded, QStringLiteral("QSlider::groove:horizontal { height: 4px; }"));
        layout->addWidget(guarded);

        host.show();
        EXPECT_TRUE(AetherTest::waitFor([&] { return host.isVisible(); }));

        sendHoverEnter(styled);
        EXPECT_TRUE(styled->hoverEventsSeen == 0);

        sendHoverEnter(guarded);
        EXPECT_TRUE(guarded->hoverEventsSeen == 0);

        // Blocker 1 on #4923: RxApplet's/VfoWidget's squelch-mode redraw
        // re-polishes the slider with a DIRECT style()->polish() call,
        // which emits neither QEvent::Polish nor QEvent::StyleChange — the
        // exact case the original StyleChange/Polish-watching filter could
        // never see. This approach doesn't watch those events at all, so
        // the cycle must not reopen the gap.
        guarded->style()->unpolish(guarded);
        guarded->style()->polish(guarded);
        sendHoverEnter(guarded);
        EXPECT_TRUE(guarded->hoverEventsSeen == 0);

        // And a theme switch — the case the original fix already handled —
        // must still not regress.
        tm.setActiveTheme("Default Light");
        sendHoverEnter(styled);
        EXPECT_TRUE(styled->hoverEventsSeen == 0);
        tm.setActiveTheme("Default Dark");
    }

    // ── App stylesheet: tree-view rows use the theme's backgrounds (#5934) ──
    // Without alternate-background-color, every other row kept the native
    // AlternateBase (near-white) under the theme's light text.
    {
        auto& tm = ThemeManager::instance();
        QWidget host;
        applyAppTheme(&host);
        auto* tree = new QTreeWidget(&host);
        tree->setAlternatingRowColors(true);
        tree->setHeaderHidden(true);
        for (int i = 0; i < 4; ++i) {
            new QTreeWidgetItem(tree, {QStringLiteral("row %1").arg(i)});
        }
        tree->setGeometry(0, 0, 240, 140);
        host.resize(240, 140);
        host.show();
        QApplication::processEvents();

        const QImage rows = tree->viewport()->grab().toImage();
        // Rows 2 and 3, not 0 and 1: row 0 is the current item and carries
        // the style's focus tint. Sample the right end, clear of the text.
        const QRect row2 = tree->visualItemRect(tree->topLevelItem(2));
        const QRect row3 = tree->visualItemRect(tree->topLevelItem(3));
        const QColor base = rows.pixelColor(row2.right() - 4, row2.center().y());
        const QColor alternate = rows.pixelColor(row3.right() - 4, row3.center().y());
        EXPECT_TRUE(base.rgb() == tm.color(QStringLiteral("color.background.0")).rgb());
        EXPECT_TRUE(alternate.rgb() == tm.color(QStringLiteral("color.background.1")).rgb());
        // Selection stays with the palette: a fixed text colour on the accent
        // is unreadable when a custom theme's accent is dark.
        EXPECT_TRUE(!appStylesheetTemplate().contains(QRegularExpression(
            QStringLiteral(R"((QTreeView|QTreeWidget|QListView|QListWidget)[^{]*::item[^{]*:selected)"))));
    }

    // ── Theme drops: only local .aethertheme / .json files are importable ──
    // dropEvent re-checks this, since a drop need not follow an accepted
    // dragEnter.
    {
        const QString dir = QDir::tempPath();
        EXPECT_TRUE(ThemeManager::isImportableThemeFile(QUrl::fromLocalFile(dir + "/a.aethertheme")));
        EXPECT_TRUE(ThemeManager::isImportableThemeFile(QUrl::fromLocalFile(dir + "/a.JSON")));
        EXPECT_TRUE(!ThemeManager::isImportableThemeFile(QUrl::fromLocalFile(dir + "/a.png")));
        EXPECT_TRUE(!ThemeManager::isImportableThemeFile(QUrl::fromLocalFile(dir + "/aethertheme")));
        EXPECT_TRUE(!ThemeManager::isImportableThemeFile(QUrl(QStringLiteral("https://example.com/a.aethertheme"))));
    }

    // ── App stylesheet: tree-view header sections keep their separators ──
    // The header shares color.background.1 with the alternate rows, so the
    // right and bottom section borders are what set it apart.
    {
        auto& tm = ThemeManager::instance();
        QWidget host;
        applyAppTheme(&host);
        auto* tree = new QTreeWidget(&host);
        tree->setColumnCount(2);
        tree->setHeaderLabels({QStringLiteral("Object"), QStringLiteral("Value")});
        tree->header()->setStretchLastSection(false);
        tree->header()->resizeSection(0, 100);
        tree->header()->resizeSection(1, 100);
        tree->setGeometry(0, 0, 240, 140);
        host.resize(240, 140);
        host.show();
        QApplication::processEvents();

        const QImage header = tree->header()->grab().toImage();
        const QRgb border = tm.color(QStringLiteral("color.border.strong")).rgb();
        const int midY = header.height() / 2;
        const int sectionRight = tree->header()->sectionViewportPosition(0)
                               + tree->header()->sectionSize(0) - 1;
        EXPECT_TRUE(header.pixelColor(sectionRight, midY).rgb() == border);
        EXPECT_TRUE(header.pixelColor(50, header.height() - 1).rgb() == border);
        EXPECT_TRUE(header.pixelColor(sectionRight - 3, 1).rgb()
                    == tm.color(QStringLiteral("color.background.1")).rgb());
    }

    // Quality dots and capped chip borders are data-bearing UI components.
    {
        auto& theme = ThemeManager::instance();
        const QString originalTheme = theme.activeTheme();
        const auto composite = [](const QColor& foreground, const QColor& background) {
            const double a = foreground.alphaF();
            return QColor::fromRgbF(
                a * foreground.redF() + (1.0 - a) * background.redF(),
                a * foreground.greenF() + (1.0 - a) * background.greenF(),
                a * foreground.blueF() + (1.0 - a) * background.blueF());
        };
        const auto luminance = [](const QColor& color) {
            const auto linear = [](double value) {
                return value <= 0.04045 ? value / 12.92
                    : std::pow((value + 0.055) / 1.055, 2.4);
            };
            return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF())
                + 0.0722 * linear(color.blueF());
        };
        const auto contrast = [&](const QColor& a, const QColor& b) {
            const double first = luminance(a);
            const double second = luminance(b);
            return (std::max(first, second) + 0.05) / (std::min(first, second) + 0.05);
        };
        for (const QString& name : {QStringLiteral("Default Dark"), QStringLiteral("Default Light")}) {
            EXPECT_TRUE(theme.setActiveTheme(name));
            const QColor bar = composite(theme.color(QStringLiteral("color.titlebar.background")),
                                        theme.color(QStringLiteral("color.background.app")));
            const QColor background = composite(
                theme.color(QStringLiteral("color.titlebar.tab.active.background")), bar);
            for (const QString& grade : {QStringLiteral("excellent"), QStringLiteral("good"),
                                         QStringLiteral("fair"), QStringLiteral("poor")}) {
                const QColor ink = theme.color(QStringLiteral("color.networkQuality.") + grade);
                EXPECT_TRUE(ink.isValid() && ink.alpha() == 255);
                EXPECT_TRUE(contrast(ink, background) >= 3.0);
                if (grade != QStringLiteral("excellent")) {
                    QColor tint = ink;
                    tint.setAlphaF(0.22);
                    const QColor fill = composite(tint, background);
                    EXPECT_TRUE(contrast(theme.color(QStringLiteral("color.text.primary")), fill) >= 4.5);
                }
            }
        }
        EXPECT_TRUE(theme.setActiveTheme(originalTheme));
    }

    // Checked Success toggles (WNB, CAT enable, KiwiDX, ...) carry text, so
    // their label must meet WCAG AA 4.5:1 against the checked fill in both
    // bundled themes (#7322). The border is non-text and needs only 3:1.
    {
        auto& theme = ThemeManager::instance();
        const QString originalTheme = theme.activeTheme();
        const auto luminance = [](const QColor& color) {
            const auto linear = [](double value) {
                return value <= 0.04045 ? value / 12.92
                    : std::pow((value + 0.055) / 1.055, 2.4);
            };
            return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF())
                + 0.0722 * linear(color.blueF());
        };
        const auto contrast = [&](const QColor& a, const QColor& b) {
            const double first = luminance(a);
            const double second = luminance(b);
            return (std::max(first, second) + 0.05) / (std::min(first, second) + 0.05);
        };
        for (const QString& name : {QStringLiteral("Default Dark"), QStringLiteral("Default Light")}) {
            EXPECT_TRUE(theme.setActiveTheme(name));
            const QColor fill = theme.color(QStringLiteral("color.toggle.success.background.checked"));
            const QColor text = theme.color(QStringLiteral("color.toggle.success.foreground.checked"));
            const QColor border = theme.color(QStringLiteral("color.toggle.success.border.checked"));
            EXPECT_TRUE(fill.isValid() && fill.alpha() == 255);
            EXPECT_TRUE(text.isValid() && text.alpha() == 255);
            EXPECT_TRUE(contrast(text, fill) >= 4.5);
            EXPECT_TRUE(contrast(border, fill) >= 3.0);
            // Some dialogs draw canon ink on the same fill.
            EXPECT_TRUE(contrast(theme.color(QStringLiteral("color.canon.ink")), fill) >= 4.5);
            // Checked Warning toggles and the LP meter's NO DATA pill draw
            // text on the Warning pair (#7939).
            const QColor warnFill = theme.color(QStringLiteral("color.toggle.warning.background.checked"));
            const QColor warnText = theme.color(QStringLiteral("color.toggle.warning.foreground.checked"));
            EXPECT_TRUE(warnFill.isValid() && warnFill.alpha() == 255);
            EXPECT_TRUE(warnText.isValid() && warnText.alpha() == 255);
            EXPECT_TRUE(contrast(warnText, warnFill) >= 4.5);
            const QColor warnBorder = theme.color(QStringLiteral("color.toggle.warning.border.checked"));
            EXPECT_TRUE(warnBorder.isValid() && warnBorder.alpha() == 255);
            EXPECT_TRUE(contrast(warnBorder, warnFill) >= 3.0);   // #7941
            // The LP meter's OFFLINE pill (#7955).
            const QColor offFill = theme.color(QStringLiteral("color.background.2"));
            const QColor offText = theme.color(QStringLiteral("color.text.primary"));
            EXPECT_TRUE(offFill.isValid() && offFill.alpha() == 255);
            EXPECT_TRUE(offText.isValid() && offText.alpha() == 255);
            EXPECT_TRUE(contrast(offText, offFill) >= 4.5);
        }
        EXPECT_TRUE(theme.setActiveTheme(originalTheme));
    }

    if (g_failures == 0) {
        std::fprintf(stderr, "PASS theme_manager_test\n");
        return 0;
    }
    std::fprintf(stderr, "%d failures\n", g_failures);
    return 1;
}
