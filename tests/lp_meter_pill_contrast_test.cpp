// Socket-free widget test pinning status-pill text and border contrast across
// both bundled themes for LpMeterApplet and Lp500MeterApplet (#7955, #7941).
// No serial port, network peer, HID port or radio is involved.

#include "TestSettingsProfile.h"
#include "core/ThemeManager.h"
#include "gui/Lp500MeterApplet.h"
#include "gui/LpMeterApplet.h"

#include <QApplication>
#include <QColor>
#include <QLabel>
#include <QRegularExpression>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failed = 0;

void report(const QString& name, bool ok, const QString& detail = QString())
{
    std::printf("%s %-66s %s\n", ok ? "[ OK ]" : "[FAIL]",
                qPrintable(name), qPrintable(detail));
    if (!ok) {
        ++g_failed;
    }
}

double relativeLuminance(const QColor& color)
{
    const auto linear = [](double value) {
        return value <= 0.04045 ? value / 12.92
            : std::pow((value + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF())
        + 0.0722 * linear(color.blueF());
}

double contrastRatio(const QColor& a, const QColor& b)
{
    const double la = relativeLuminance(a);
    const double lb = relativeLuminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

QLabel* findLabelWithText(const QWidget& root, const QString& text)
{
    for (QLabel* label : root.findChildren<QLabel*>()) {
        if (label->text() == text) {
            return label;
        }
    }
    return nullptr;
}

QColor extractColor(const QString& sheet, const QString& pattern)
{
    const QRegularExpression re(pattern);
    const QRegularExpressionMatch match = re.match(sheet);
    if (!match.hasMatch()) {
        return {};
    }
    return QColor(match.captured(1));
}

void checkPill(const QString& context, const QWidget& applet,
               const QString& expectedText, bool checkBorder)
{
    QLabel* pill = findLabelWithText(applet, expectedText);
    report(context + QStringLiteral(" label exists"), pill != nullptr, expectedText);
    if (!pill) {
        return;
    }

    const QString sheet = pill->styleSheet();
    const QColor bg = extractColor(
        sheet, QStringLiteral(R"(background:\s*(#[0-9a-fA-F]{6}))"));
    const QColor fg = extractColor(
        sheet, QStringLiteral(R"((?:^|[\s{;])color:\s*(#[0-9a-fA-F]{6}))"));
    const QColor border = extractColor(
        sheet, QStringLiteral(R"(border:\s*1px\s+solid\s+(#[0-9a-fA-F]{6}))"));

    report(context + QStringLiteral(" bg/fg parsed"),
           bg.isValid() && bg.alpha() == 255 && fg.isValid() && fg.alpha() == 255,
           sheet);
    if (bg.isValid() && fg.isValid()) {
        const double textRatio = contrastRatio(fg, bg);
        report(context + QStringLiteral(" text >= 4.5:1"),
               textRatio >= 4.5,
               QStringLiteral("%1 on %2 = %3:1")
                   .arg(fg.name(), bg.name())
                   .arg(textRatio, 0, 'f', 2));
    }

    if (checkBorder) {
        report(context + QStringLiteral(" border parsed"),
               border.isValid() && border.alpha() == 255,
               sheet);
        if (border.isValid() && bg.isValid()) {
            const double borderRatio = contrastRatio(border, bg);
            report(context + QStringLiteral(" border >= 3.0:1"),
                   borderRatio >= 3.0,
                   QStringLiteral("%1 on %2 = %3:1")
                       .arg(border.name(), bg.name())
                       .arg(borderRatio, 0, 'f', 2));
        }
    }
}

void run()
{
    auto& theme = ThemeManager::instance();
    const QString originalTheme = theme.activeTheme();

    LpMeterApplet lp100;
    Lp500MeterApplet lp500;

    for (const QString& themeName : {QStringLiteral("Default Dark"),
                                     QStringLiteral("Default Light")}) {
        report(QStringLiteral("activate ") + themeName,
               theme.setActiveTheme(themeName), themeName);

        // Initial OFFLINE state (re-themed live when switching themes).
        lp100.setConnected(false);
        lp500.setConnected(false);
        checkPill(themeName + QStringLiteral(" LP-100A OFFLINE"),
                  lp100, QStringLiteral("OFFLINE"), false);
        checkPill(themeName + QStringLiteral(" LP-500 OFFLINE"),
                  lp500, QStringLiteral("OFFLINE"), false);

        // Connected, no data yet -> NO DATA (draws Warning toggle tokens).
        lp100.setConnected(true);
        lp500.setConnected(true);
        checkPill(themeName + QStringLiteral(" LP-100A NO DATA"),
                  lp100, QStringLiteral("NO DATA"), true);
        checkPill(themeName + QStringLiteral(" LP-500 NO DATA"),
                  lp500, QStringLiteral("NO DATA"), true);

        // Flowing -> LIVE (and SHARED on LP-100A).
        lp100.setDataFlowing(true);
        lp500.setDataFlowing(true);
        checkPill(themeName + QStringLiteral(" LP-100A LIVE"),
                  lp100, QStringLiteral("LIVE"), true);
        checkPill(themeName + QStringLiteral(" LP-500 LIVE"),
                  lp500, QStringLiteral("LIVE"), true);

        lp100.setRidingAlong(true, 100);
        checkPill(themeName + QStringLiteral(" LP-100A SHARED"),
                  lp100, QStringLiteral("SHARED"), true);

        // Disconnect returns cleanly to readable OFFLINE.
        lp100.setConnected(false);
        lp500.setConnected(false);
        checkPill(themeName + QStringLiteral(" LP-100A OFFLINE after disconnect"),
                  lp100, QStringLiteral("OFFLINE"), false);
        checkPill(themeName + QStringLiteral(" LP-500 OFFLINE after disconnect"),
                  lp500, QStringLiteral("OFFLINE"), false);
    }

    report(QStringLiteral("restore original theme"),
           theme.setActiveTheme(originalTheme), originalTheme);
}

}  // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile settingsProfile(QStringLiteral("aether-lp-pill-contrast-test"));
    if (!settingsProfile.isValid()) {
        std::printf("[FAIL] create temporary home\n");
        return 1;
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }

    QApplication app(argc, argv);
    run();

    std::printf("\n%d LP meter pill contrast test(s) failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
