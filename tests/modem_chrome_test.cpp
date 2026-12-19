// The AetherModem chrome sheet (src/gui/ModemChrome.cpp) is what gives the
// AetherDSP window its look. Every rule in it is addressed by a selector that
// something else has to keep matching, and when one stops matching Qt says
// nothing at all — the control silently falls back to the generic style and
// only a screenshot shows it. Both failures this test guards against actually
// happened while the window was being built:
//
//   * the tab strip was selected by objectName, and the caller overwrote that
//     objectName with the per-method id the automation bridge needs, so every
//     tab quietly rendered as a plain push button;
//   * the sheet is assembled from 39 positional arguments, and one missing
//     .arg() leaves a literal "%17" in the middle of a declaration, which Qt
//     drops along with the rest of that rule.

#include "gui/CanonIndicators.h"
#include "gui/ModemChrome.h"
#include "core/ThemeManager.h"

#include "TestSettingsProfile.h"

#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDebug>
#include <QDoubleSpinBox>
#include <QHash>
#include <QImage>
#include <QLineEdit>
#include <QRadioButton>
#include <QPushButton>
#include <QPalette>
#include <QWidget>
#include <cmath>
#include <QStyle>
#include <QStyleOptionButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSpinBox>
#include <QString>
#include <QTableWidget>
#include <QTimeEdit>
#include <QtTest>

#include <cstdio>
#include <type_traits>

using namespace AetherSDR;

class ModemChromeTest : public QObject {
    Q_OBJECT

private slots:
    void bothScalesCarryEveryStructuralSelector();
    void tabsAreSelectedByPropertyNotObjectName();
    void everyPlaceholderIsSubstituted();
    void compactIsSmallerButNotADifferentPalette();
    void everyThemeTokenInTheSheetResolves();
    void checkedLosesToDisabled();
    void canonDisabledButtonsReadWeakerInBothThemes();
    void canonSelectionIsReadable_data();
    void canonSelectionIsReadable();
    void canonLookPaintsItsIndicators();
    void canonSheetLeavesNoRuleFragments();
    void canonIndicatorsRenderTheirImages();
};

namespace {

// First "font-size: Npx" in the sheet — the base QWidget rule, which every
// other size is derived from.
int baseFontSize(const QString& sheet)
{
    static const QRegularExpression re(QStringLiteral("font-size:\\s*(\\d+)px"));
    const auto m = re.match(sheet);
    return m.hasMatch() ? m.captured(1).toInt() : -1;
}

// The pixels of `button`'s indicator under `sheet` (theme-resolved), so two
// sheets can be compared by what they draw rather than by their text.
template <typename Button>
QImage indicatorPixels(const QString& sheet, bool checked)
{
    Button button(QStringLiteral("x"));
    button.setStyleSheet(ThemeManager::instance().resolve(sheet));
    button.setChecked(checked);
    button.ensurePolished();
    button.resize(button.sizeHint());
    QStyleOptionButton option;
    option.initFrom(&button);
    const auto element = std::is_same_v<Button, QCheckBox> ? QStyle::SE_CheckBoxIndicator
                                                           : QStyle::SE_RadioButtonIndicator;
    const QRect rect = button.style()->subElementRect(element, &option, &button);
    // Over one fixed backdrop, without the widget's own background, so only
    // what the indicator draws can differ.
    QImage pixels(rect.size(), QImage::Format_ARGB32_Premultiplied);
    pixels.fill(QColor(0x40, 0x20, 0x60));
    button.render(&pixels, QPoint(), QRegion(rect), QWidget::DrawChildren);
    return pixels;
}

} // namespace

void ModemChromeTest::bothScalesCarryEveryStructuralSelector()
{
    // The object names ModemChrome.h documents. A page built against this
    // header names its frames and labels with these; a rule that disappears
    // from the sheet takes the panel background or the heading with it.
    const QStringList required = {
        QStringLiteral("QFrame#ControlsFrame"),
        QStringLiteral("QFrame#StatusFrame"),
        QStringLiteral("QFrame#TabsFrame"),
        QStringLiteral("QFrame#ControlCell"),
        QStringLiteral("QLabel#SectionLabel"),
        QStringLiteral("QLabel#StatusValue"),
        QStringLiteral("QLabel#StatusDot"),
        QStringLiteral("QPushButton#IconButton"),
        // A checkable button with no checked rule reads as unlatched however
        // it is set -- which is how BYPASS shipped with no visual feedback.
        QStringLiteral("QPushButton:checked"),
        QStringLiteral("QRadioButton::indicator"),
        QStringLiteral("QCheckBox::indicator"),
        QStringLiteral("QSlider::groove:horizontal"),
        QStringLiteral("QSlider::sub-page:horizontal"),
        QStringLiteral("QSlider::handle:horizontal"),
    };

    for (const auto scale : {ModemChrome::Scale::Dialog, ModemChrome::Scale::Compact}) {
        const QString sheet = ModemChrome::styleSheet(scale);
        for (const QString& selector : required) {
            QVERIFY2(sheet.contains(selector),
                     qPrintable(QStringLiteral("missing %1 at scale %2")
                                    .arg(selector)
                                    .arg(static_cast<int>(scale))));
        }
    }
}

void ModemChromeTest::tabsAreSelectedByPropertyNotObjectName()
{
    for (const auto scale : {ModemChrome::Scale::Dialog, ModemChrome::Scale::Compact}) {
        const QString sheet = ModemChrome::styleSheet(scale);
        // The property selector, and all three states of it. An objectName
        // selector here is the bug: the buttons carry a per-method objectName
        // for the automation bridge, so #TabButton never matches them.
        QVERIFY(sheet.contains(QStringLiteral("QPushButton[chrome=\"tab\"] {")));
        QVERIFY(sheet.contains(QStringLiteral("QPushButton[chrome=\"tab\"]:checked {")));
        QVERIFY(sheet.contains(QStringLiteral("QPushButton[chrome=\"tab\"]:disabled {")));
        QVERIFY2(!sheet.contains(QStringLiteral("QPushButton#TabButton")),
                 "tabs must not be selected by objectName");
    }
}

void ModemChromeTest::everyPlaceholderIsSubstituted()
{
    // %N arguments, and the @name@ colour slots each look fills.
    static const QRegularExpression leftover(QStringLiteral("%\\d|@[A-Za-z]+@"));
    for (const auto look : {ModemChrome::Look::Modem, ModemChrome::Look::Canon})
    for (const auto scale : {ModemChrome::Scale::Dialog, ModemChrome::Scale::Compact}) {
        const QString sheet = ModemChrome::styleSheet(scale, look);
        const auto m = leftover.match(sheet);
        QVERIFY2(!m.hasMatch(),
                 qPrintable(QStringLiteral("unsubstituted placeholder %1 near: %2")
                                .arg(m.captured(0))
                                .arg(sheet.mid(qMax(0, m.capturedStart() - 60), 120))));
    }
}

// The canon look carries the painted canon check boxes and radio buttons (a
// tick, a dot); the modem look, which the docked applets wear, does not.
void ModemChromeTest::canonLookPaintsItsIndicators()
{
    for (const auto scale : {ModemChrome::Scale::Dialog, ModemChrome::Scale::Compact}) {
        const QString canon = ModemChrome::styleSheet(scale, ModemChrome::Look::Canon);
        QVERIFY(canon.contains(QStringLiteral("canon-indicators/check_on_")));
        QVERIFY(canon.contains(QStringLiteral("canon-indicators/radio_on_")));
        QVERIFY(!ModemChrome::styleSheet(scale).contains(QStringLiteral("canon-indicators/")));
        // Only the painted indicators style the indicators: none of the
        // sheet's own rules survive to draw a border around the image.
        QCOMPARE(canon.count(QStringLiteral("::indicator")),
                 canonIndicatorRules().count(QStringLiteral("::indicator")));
    }
}

// Taking the sheet's own indicator rules out must take each whole rule. Their
// bodies hold {{token}} placeholders, and a rule cut at the first "}" leaves
// "}};" fragments that break the sheet, so the painted indicators never apply.
void ModemChromeTest::canonSheetLeavesNoRuleFragments()
{
    static const QRegularExpression token(QStringLiteral(R"(\{\{[^{}]*\}\})"));
    for (const auto scale : {ModemChrome::Scale::Dialog, ModemChrome::Scale::Compact}) {
        QString structure = ModemChrome::styleSheet(scale, ModemChrome::Look::Canon);
        structure.replace(token, QStringLiteral("token"));
        int depth = 0;
        for (const QChar ch : structure) {
            if (ch == QLatin1Char('{')) {
                QVERIFY2(++depth == 1, "a rule opens inside another rule");
            } else if (ch == QLatin1Char('}')) {
                QVERIFY2(--depth == 0, "a closing brace has no rule to close");
            }
        }
        QCOMPARE(depth, 0);
    }
}

// In the canon look a check box and a radio button draw exactly what the
// painted canon indicators draw on their own, checked and unchecked: the rest
// of the sheet neither hides the images nor draws over them.
void ModemChromeTest::canonIndicatorsRenderTheirImages()
{
    const QString indicators = canonIndicatorRules();
    QVERIFY(!indicators.isEmpty());
    const QString canon = ModemChrome::styleSheet(ModemChrome::Scale::Dialog,
                                                  ModemChrome::Look::Canon);
    for (const bool checked : {false, true}) {
        const QImage box = indicatorPixels<QCheckBox>(canon, checked);
        QVERIFY(!box.isNull());
        QCOMPARE(box, indicatorPixels<QCheckBox>(indicators, checked));
        const QImage radio = indicatorPixels<QRadioButton>(canon, checked);
        QVERIFY(!radio.isNull());
        QCOMPARE(radio, indicatorPixels<QRadioButton>(indicators, checked));
    }
}

void ModemChromeTest::compactIsSmallerButNotADifferentPalette()
{
    const QString dialog = ModemChrome::styleSheet(ModemChrome::Scale::Dialog);
    const QString compact = ModemChrome::styleSheet(ModemChrome::Scale::Compact);

    QCOMPARE(baseFontSize(dialog), 14);   // the modem's own scale
    QVERIFY(baseFontSize(compact) < baseFontSize(dialog));

    // Only sizes may differ. Two windows that are supposed to look like the
    // same product cannot have one of them drift to another green.
    for (const char* colour : {ModemChrome::Colour::Background,
                               ModemChrome::Colour::Border,
                               ModemChrome::Colour::Green,
                               ModemChrome::Colour::GreenEdge,
                               ModemChrome::Colour::GreenBright,
                               ModemChrome::Colour::Section,
                               ModemChrome::Colour::Field}) {
        const QString hex = QString::fromLatin1(colour);
        QVERIFY2(dialog.contains(hex) && compact.contains(hex), colour);
    }
}

void ModemChromeTest::everyThemeTokenInTheSheetResolves()
{
    // A {{token}} this sheet names but the theme does not define resolves to
    // transparent and paints nothing -- no error, no fallback, just an
    // invisible control. That has already happened once in this codebase
    // (color.accent.ok / color.accent.error, neither of which exists; the
    // real names are success / danger), and it was caught by eye rather than
    // by anything automatic.
    static const QRegularExpression tokenRe(QStringLiteral("\\{\\{([^}]+)\\}\\}"));
    int checked = 0;
    for (const auto scale : {ModemChrome::Scale::Dialog, ModemChrome::Scale::Compact}) {
        const QString sheet = ModemChrome::styleSheet(scale);
        auto it = tokenRe.globalMatch(sheet);
        while (it.hasNext()) {
            const QString token = it.next().captured(1).trimmed();
            const QColor c = AetherSDR::ThemeManager::instance().color(token);
            QVERIFY2(c.isValid() && c.alpha() > 0,
                     qPrintable(QStringLiteral("unresolved theme token: %1").arg(token)));
            ++checked;
        }
    }
    QVERIFY2(checked > 0, "no tokens found -- has the sheet stopped using them?");
}

void ModemChromeTest::checkedLosesToDisabled()
{
    // QPushButton:checked and QPushButton:disabled tie on specificity -- one
    // pseudo-class each on the same type -- so which one paints a button that
    // is both comes down to source order, and the later rule wins. A disabled
    // control must not render as "on and doing something", so :checked has to
    // stay above :disabled. Nothing about that ordering is self-evident when
    // reading the sheet, which is why it is asserted rather than commented.
    for (const auto scale : {ModemChrome::Scale::Dialog, ModemChrome::Scale::Compact}) {
        const QString sheet = ModemChrome::styleSheet(scale);
        const int checkedAt = sheet.indexOf(QStringLiteral("QPushButton:checked {"));
        const int disabledAt = sheet.indexOf(QStringLiteral("QPushButton:disabled {"));
        QVERIFY2(checkedAt >= 0, "QPushButton:checked rule is gone");
        QVERIFY2(disabledAt >= 0, "QPushButton:disabled rule is gone");
        QVERIFY2(checkedAt < disabledAt,
                 "QPushButton:checked must precede :disabled, or a disabled "
                 "checked button paints as latched");
    }
}

void ModemChromeTest::canonDisabledButtonsReadWeakerInBothThemes()
{
    auto& tm = ThemeManager::instance();
    const QString before = tm.activeTheme();
    const auto luminance = [](const QColor& color) {
        const auto channel = [](double value) {
            return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF())
             + 0.0722 * channel(color.blueF());
    };
    const auto contrast = [&](const QColor& first, const QColor& second) {
        const double a = luminance(first);
        const double b = luminance(second);
        return (qMax(a, b) + 0.05) / (qMin(a, b) + 0.05);
    };
    for (const char* themeName : {"Default Dark", "Default Light"}) {
        QVERIFY(tm.setActiveTheme(QLatin1String(themeName)));
        for (const auto scale : {ModemChrome::Scale::Dialog, ModemChrome::Scale::Compact}) {
            QWidget surface;
            theme::setContainer(&surface, QStringLiteral("canon/disabledButtonTest"));
            tm.applyStyleSheet(&surface, ModemChrome::styleSheet(scale, ModemChrome::Look::Canon));
            QPushButton enabled(QStringLiteral("Action"), &surface);
            QPushButton disabled(QStringLiteral("Action"), &surface);
            disabled.setEnabled(false);
            enabled.resize(160, 40);
            disabled.resize(160, 40);
            enabled.ensurePolished();
            disabled.ensurePolished();
            const QImage enabledImage = enabled.grab().toImage();
            const QImage disabledImage = disabled.grab().toImage();
            const int x = qRound(8 * enabledImage.devicePixelRatio());
            const QColor enabledFill = enabledImage.pixelColor(x, enabledImage.height() / 2);
            const QColor disabledFill = disabledImage.pixelColor(x, disabledImage.height() / 2);
            QCOMPARE(disabledFill, enabledFill);
            const QColor enabledInk = enabled.palette().color(QPalette::Active, QPalette::ButtonText);
            const QColor disabledInk = disabled.palette().color(QPalette::Disabled, QPalette::ButtonText);
            QVERIFY2(contrast(disabledInk, disabledFill) < contrast(enabledInk, enabledFill),
                     "disabled canon buttons must have weaker ink than enabled buttons");
        }
    }
    tm.setActiveTheme(before);
}

void ModemChromeTest::canonSelectionIsReadable_data()
{
    QTest::addColumn<QString>("themeName");
    QTest::addColumn<bool>("compact");
    QTest::addColumn<QString>("control");
    for (const char* name : {"Default Light", "Default Dark"}) {
        for (bool compact : {false, true}) {
            for (const char* control : {"line-edit", "table", "editable-combo",
                                        "spin", "double-spin", "time"}) {
                const QByteArray row = QStringLiteral("%1-%2-%3")
                    .arg(QLatin1String(name), compact ? "compact" : "dialog",
                         QLatin1String(control)).toUtf8();
                QTest::newRow(row.constData()) << QString::fromLatin1(name)
                                              << compact << QString::fromLatin1(control);
            }
        }
    }
}

void ModemChromeTest::canonSelectionIsReadable()
{
    QFETCH(QString, themeName);
    QFETCH(bool, compact);
    QFETCH(QString, control);
    auto& tm = ThemeManager::instance();
    // Put the theme back however the row ends: a failed check returns early,
    // and the tests after this one expect main()'s Default Dark.
    const auto restoreTheme = qScopeGuard([&tm, before = tm.activeTheme()] {
        tm.setActiveTheme(before);
    });
    QVERIFY(tm.setActiveTheme(themeName));
    QWidget surface;
    theme::setContainer(&surface, QStringLiteral("canon/selectionTest"));
    applyCanonSheet(&surface, [compact] {
        return ModemChrome::styleSheet(
            compact ? ModemChrome::Scale::Compact : ModemChrome::Scale::Dialog,
            ModemChrome::Look::Canon);
    });
    QLineEdit edit(QStringLiteral("Selected host"), &surface);
    QTableWidget view(1, 1, &surface);
    view.setItem(0, 0, new QTableWidgetItem(QStringLiteral("Selected net")));
    view.selectRow(0);
    QComboBox combo(&surface);
    combo.setEditable(true);
    combo.addItem(QStringLiteral("Selected zone"));
    QSpinBox spin(&surface);
    spin.setValue(12);
    QDoubleSpinBox doubleSpin(&surface);
    doubleSpin.setValue(12.5);
    QTimeEdit time(&surface);

    const QHash<QString, QWidget*> widgets{
        {QStringLiteral("line-edit"), &edit},
        {QStringLiteral("table"), &view},
        {QStringLiteral("editable-combo"), combo.lineEdit()},
        {QStringLiteral("spin"), spin.findChild<QLineEdit*>()},
        {QStringLiteral("double-spin"), doubleSpin.findChild<QLineEdit*>()},
        {QStringLiteral("time"), time.findChild<QLineEdit*>()},
    };
    QWidget* widget = widgets.value(control);
    QVERIFY(widget);
    surface.ensurePolished();
    if (auto* line = qobject_cast<QLineEdit*>(widget)) {
        line->selectAll();
        QVERIFY(line->hasSelectedText());
    }
    const auto luminance = [](const QColor& color) {
        const auto channel = [](double value) {
            return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF())
             + 0.0722 * channel(color.blueF());
    };
    for (const auto group : {QPalette::Active, QPalette::Inactive}) {
        const QColor ink = widget->palette().color(group, QPalette::HighlightedText);
        const QColor fill = widget->palette().color(group, QPalette::Highlight);
        const double a = luminance(ink);
        const double b = luminance(fill);
        const double ratio = (qMax(a, b) + 0.05) / (qMin(a, b) + 0.05);
        qInfo().noquote() << themeName << widget->metaObject()->className() << group
                         << ink.name() << "on" << fill.name() << "contrast" << ratio;
        QVERIFY2(ratio >= 4.5, "selected text must meet the normal-text contrast floor");
        QCOMPARE(ink, tm.color(&surface, QStringLiteral("color.canon.ink")));
        QCOMPARE(fill, tm.color(&surface, QStringLiteral("color.canon.nested")));
    }
}

// Not QTEST_MAIN: ThemeManager is a singleton that reads ActiveTheme from
// AppSettings on construction and writes it back (ThemeManager.cpp:367 and
// :669-670). Without an isolated profile the run would mutate the real
// settings database of whoever executes it, and -- the part that breaks the
// assertions -- everyThemeTokenInTheSheetResolves would resolve tokens
// against whatever theme that store happens to name. A user theme missing
// color.meter.gainReduction would fail the test for reasons unrelated to the
// sheet, and one defining a token the shipped themes lack would mask exactly
// the class of bug the test exists to catch. The profile therefore has to
// exist before the first instance() call, which means before qExec.
int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("aether-modem-chrome-test"));
    if (!settingsProfile.isValid()) {
        std::fprintf(stderr, "FAIL could not create isolated settings profile\n");
        return 1;
    }
    QApplication app(argc, argv);
    app.setStyle(QStringLiteral("Fusion"));
    // Pin the baseline explicitly rather than relying on the empty profile
    // falling back to it, so the tokens are checked against a theme this test
    // names.
    ThemeManager::instance().setActiveTheme(QStringLiteral("Default Dark"));
    ModemChromeTest tc;
    return QTest::qExec(&tc, argc, argv);
}
#include "modem_chrome_test.moc"
