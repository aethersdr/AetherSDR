// HF Propagation Dashboard: the NASA SDO credit, the layout around it, the
// keyboard-reachable solar image, and readable text in both bundled themes.
// Socket-free: the dialog is built with FetchOnOpen::No and the forecast
// client is never enabled, so nothing reaches the network.

#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/PropForecastClient.h"
#include "core/ThemeManager.h"
#include "gui/PropDashboardDialog.h"
#include "gui/PropagationSeverity.h"

#include <QApplication>
#include <QGroupBox>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QNetworkReply>
#include <QPushButton>
#include <QRegularExpression>
#include <QTest>
#include <cmath>
#include <cstdio>

using namespace AetherSDR;

namespace {

int g_failures = 0;

void check(bool ok, const QString& name)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", qPrintable(name));
    g_failures += !ok;
}

class ThemeRestore {
public:
    ThemeRestore() : m_theme(ThemeManager::instance().activeTheme()) {}
    ~ThemeRestore() { ThemeManager::instance().setActiveTheme(m_theme); }
    Q_DISABLE_COPY_MOVE(ThemeRestore)
private:
    const QString m_theme;
};

const QString kCredit = QStringLiteral("Courtesy of NASA/SDO and the AIA, EVE, and HMI science teams.");

// One reading in every severity tier, and a rationale long enough to wrap.
PropForecastDetail everyTier()
{
    PropForecastDetail det;
    const double kp[] = {1.0, 3.3, 5.7, 2.0, 4.0, 6.3, 1.7, 3.0};
    for (int d = 0; d < 3; ++d) {
        for (int p = 0; p < 8; ++p)
            det.kpForecast[d][p] = kp[(p + d) % 8];
        det.maxKp[d] = kp[d * 2];
        det.dayLabels[d] = QStringLiteral("Dec %1").arg(15 + d);
        det.blackoutR1R2[d] = 5 + d * 15;
        det.blackoutR3[d] = d * 20;
        det.radiationS1[d] = 1 + d * 18;
    }
    det.geomagRationale = QStringLiteral(
        "Geomagnetic field activity is likely to reach active levels late on the second day as a "
        "coronal hole high speed stream arrives, with isolated minor storm periods possible.");
    det.blackoutRationale = QStringLiteral(
        "Minor radio blackouts are likely and a moderate event is possible from the active regions.");
    const QString bands[] = {QStringLiteral("Good"), QStringLiteral("Fair"),
                             QStringLiteral("Poor"), QStringLiteral("Good")};
    for (int i = 0; i < 4; ++i) {
        det.bandDay[i] = bands[i];
        det.bandNight[i] = bands[3 - i];
    }
    det.geomagField = QStringLiteral("UNSETTLED");
    det.signalNoise = QStringLiteral("S4-S5");
    det.solarWind = 712.4;
    det.xrayClass = QStringLiteral("M1.4");
    det.vhfAurora = QStringLiteral("Band Closed");
    det.esNorthAmerica = QStringLiteral("50MHz ES Open");
    det.esEurope = QStringLiteral("Band Closed");
    det.valid = true;
    return det;
}

double luminance(const QColor& c)
{
    auto f = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * f(c.redF()) + 0.7152 * f(c.greenF()) + 0.0722 * f(c.blueF());
}

double contrast(const QColor& a, const QColor& b)
{
    const double la = luminance(a);
    const double lb = luminance(b);
    return (qMax(la, lb) + 0.05) / (qMin(la, lb) + 0.05);
}

// The text color a stylesheet gives the widget, else its palette's.
QColor textColor(const QWidget* widget)
{
    static const QRegularExpression kColor(QStringLiteral(R"((?<![-\w])color:\s*(#[0-9a-fA-F]{6,8}))"));
    const QRegularExpressionMatch m = kColor.match(widget->styleSheet());
    return m.hasMatch() ? QColor(m.captured(1)) : widget->palette().color(QPalette::WindowText);
}

// The color the stylesheet gives a group box's title.
QColor titleColor(const QGroupBox* group)
{
    static const QRegularExpression kTitle(
        QStringLiteral(R"(QGroupBox::title\s*\{[^}]*(?<![-\w])color:\s*(#[0-9a-fA-F]{6,8}))"));
    const QRegularExpressionMatch m = kTitle.match(group->styleSheet());
    return m.hasMatch() ? QColor(m.captured(1)) : textColor(group);
}

// The most common color in `rect` of `image`: the background behind the text.
QColor dominantColor(const QImage& image, const QRect& rect)
{
    QHash<QRgb, int> counts;
    const QRect r = rect.intersected(image.rect());
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x)
            ++counts[image.pixel(x, y) | 0xff000000u];
    }
    QRgb best = 0;
    int bestCount = -1;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (it.value() > bestCount) {
            best = it.key();
            bestCount = it.value();
        }
    }
    return QColor::fromRgb(best);
}

bool isLargeText(const QFont& font)
{
    const int px = font.pixelSize() > 0 ? font.pixelSize() : qRound(font.pointSizeF() * 96.0 / 72.0);
    return px >= 24 || (px >= 19 && font.bold());
}

void showDialog(PropDashboardDialog& dialog, const QSize& size)
{
    dialog.show();
    if (!QTest::qWaitForWindowExposed(&dialog))
        check(false, "the dialog is exposed");
    dialog.resize(size);
    QTest::qWait(150);
}

void creditReadsNasasLine()
{
    PropForecastClient client;
    PropDashboardDialog dialog(&client, nullptr, PropDashboardDialog::FetchOnOpen::No);
    showDialog(dialog, QSize(1180, 820));
    auto* credit = dialog.findChild<QLabel*>(QStringLiteral("solarCredit"));
    check(credit && credit->text() == kCredit, "the solar column carries NASA SDO's credit line verbatim");
    check(credit && !credit->font().bold(), "the credit is not bold");
    auto* type = dialog.findChild<QLabel*>(QStringLiteral("solarTypeLabel"));
    auto* image = dialog.findChild<QPushButton*>(QStringLiteral("solarImage"));
    check(credit && type && image
              && credit->mapTo(&dialog, QPoint(0, 0)).y() > type->mapTo(&dialog, QPoint(0, 0)).y()
              && type->mapTo(&dialog, QPoint(0, 0)).y() > image->mapTo(&dialog, QPoint(0, 0)).y(),
          "the credit sits under the solar image's wavelength label");
}

void staysOffTheNetwork()
{
    // A request's reply is the dialog's child until the event loop deletes it,
    // so each check runs before control returns to the loop.
    PropForecastClient client;
    PropDashboardDialog dialog(&client, nullptr, PropDashboardDialog::FetchOnOpen::No);
    check(dialog.findChildren<QNetworkReply*>().isEmpty(), "building the dialog issues no request");
    showDialog(dialog, QSize(1180, 820));
    auto* image = dialog.findChild<QPushButton*>(QStringLiteral("solarImage"));
    if (image)
        image->click();
    check(image && dialog.findChildren<QNetworkReply*>().isEmpty(),
          "cycling the solar image issues no request");
}

void solarImageIsAKeyboardButton()
{
    PropForecastClient client;
    PropDashboardDialog dialog(&client, nullptr, PropDashboardDialog::FetchOnOpen::No);
    showDialog(dialog, QSize(1180, 820));
    auto* image = dialog.findChild<QPushButton*>(QStringLiteral("solarImage"));
    auto* type = dialog.findChild<QLabel*>(QStringLiteral("solarTypeLabel"));
    check(image != nullptr, "the solar image is a button");
    if (!image || !type)
        return;
    check(image->focusPolicy() & Qt::TabFocus, "the solar image takes keyboard focus");
    check(image->accessibleName().contains(QStringLiteral("Corona")),
          "its accessible name names the current view");
    check(!image->text().isEmpty() && image->accessibleName().contains(image->text()),
          "its accessible name carries the status it shows instead of a picture");
    auto* moon = dialog.findChild<QLabel*>(QStringLiteral("lunarImage"));
    check(moon && !moon->text().isEmpty() && moon->accessibleName().contains(moon->text()),
          "the moon image's accessible name carries its status");
    image->setFocus();
    QTest::keyClick(image, Qt::Key_Space);
    check(type->text().startsWith(QStringLiteral("Chromosphere")), "Space shows the next view");
    check(image->accessibleName().contains(QStringLiteral("Chromosphere")),
          "the accessible name follows the view");
}

void moonCaptionSitsUnderTheMoon()
{
    PropForecastClient client;
    PropDashboardDialog dialog(&client, nullptr, PropDashboardDialog::FetchOnOpen::No);
    showDialog(dialog, QSize(1180, 820));
    auto* moon = dialog.findChild<QLabel*>(QStringLiteral("lunarImage"));
    auto* caption = dialog.findChild<QLabel*>(QStringLiteral("lunarPhaseLabel"));
    if (!moon || !caption) {
        check(false, "the moon image and its caption exist");
        return;
    }
    caption->setText(QStringLiteral("Waxing Gibbous\n87% illuminated"));
    QTest::qWait(50);
    // Where QLabel draws the text inside its contents rect.
    const QRect text = caption->fontMetrics().boundingRect(
        caption->contentsRect(), int(caption->alignment()) | Qt::TextWordWrap, caption->text());
    const int textTop = caption->mapTo(&dialog, text.topLeft()).y();
    const int moonBottom = moon->mapTo(&dialog, QPoint(0, moon->height())).y();
    check(textTop - moonBottom <= 10,
          QStringLiteral("the moon caption starts right under the moon (gap %1 px)").arg(textTop - moonBottom));
}

void wrappedTextNeverClips()
{
    PropForecastClient client;
    PropDashboardDialog dialog(&client, nullptr, PropDashboardDialog::FetchOnOpen::No);
    dialog.show();
    if (!QTest::qWaitForWindowExposed(&dialog))
        check(false, "the dialog is exposed");
    emit client.detailUpdated(everyTier());
    for (const QSize size : {dialog.minimumSize(), QSize(920, 700), QSize(1180, 820)}) {
        dialog.resize(size);
        QTest::qWait(150);
        QStringList clipped;
        for (QLabel* label : dialog.findChildren<QLabel*>()) {
            if (!label->wordWrap() || !label->isVisible() || label->text().isEmpty())
                continue;
            const int need = label->heightForWidth(label->width());
            if (label->height() < need)
                clipped << QStringLiteral("'%1…' %2/%3 px")
                               .arg(label->text().left(24)).arg(label->height()).arg(need);
        }
        check(clipped.isEmpty(), QStringLiteral("no wrapped text clips at %1x%2 %3")
                                     .arg(size.width()).arg(size.height()).arg(clipped.join(QStringLiteral("; "))));
    }
}

void textIsReadableInBothThemes()
{
    auto& tm = ThemeManager::instance();
    const ThemeRestore restore;
    for (const char* theme : {"Default Dark", "Default Light"}) {
        check(tm.setActiveTheme(QLatin1String(theme)), QStringLiteral("%1 loads").arg(QLatin1String(theme)));
        PropForecastClient client;
        PropDashboardDialog dialog(&client, nullptr, PropDashboardDialog::FetchOnOpen::No);
        showDialog(dialog, QSize(1180, 820));
        emit client.detailUpdated(everyTier());
        QTest::qWait(100);
        QStringList failures;
        int checked = 0;
        for (QGroupBox* group : dialog.findChildren<QGroupBox*>()) {
            const QImage image = group->grab().toImage();
            const QColor groupBg = dominantColor(image, image.rect());
            if (contrast(titleColor(group), groupBg) < 4.5)
                failures << QStringLiteral("title '%1' %2:1").arg(group->title())
                                .arg(contrast(titleColor(group), groupBg), 0, 'f', 2);
            // A reading's border carries its state: 3:1 against the panel. A
            // no-data mark (border.strong) carries none.
            for (QWidget* mark : group->findChildren<QWidget*>()) {
                const QString token = mark->property("propMarkToken").toString();
                if (token.isEmpty() || token == QLatin1String("color.border.strong") || !mark->isVisible())
                    continue;
                const double edge = contrast(tm.color(mark, token), groupBg);
                ++checked;
                if (edge < 3.0)
                    failures << QStringLiteral("%1 border %2:1").arg(token).arg(edge, 0, 'f', 2);
            }
            for (QLabel* label : group->findChildren<QLabel*>()) {
                if (label->text().isEmpty() || !label->isVisible())
                    continue;
                const QRect rect(label->mapTo(group, QPoint(0, 0)), label->size());
                const QColor bg = dominantColor(image, rect);
                const double ratio = contrast(textColor(label), bg);
                const double floor = isLargeText(label->font()) ? 3.0 : 4.5;
                ++checked;
                if (ratio < floor)
                    failures << QStringLiteral("'%1' %2:1").arg(label->text().left(20)).arg(ratio, 0, 'f', 2);
            }
        }
        failures.removeDuplicates();
        check(checked > 60 && failures.isEmpty(),
              QStringLiteral("%1: %2 texts and marks meet the a11y floor %3")
                  .arg(QLatin1String(theme)).arg(checked).arg(failures.join(QStringLiteral("; "))));
    }
}

void themeSwitchRetintsTheMarks()
{
    auto& tm = ThemeManager::instance();
    const ThemeRestore restore;
    tm.setActiveTheme(QStringLiteral("Default Dark"));
    PropForecastClient client;
    PropDashboardDialog dialog(&client, nullptr, PropDashboardDialog::FetchOnOpen::No);
    showDialog(dialog, QSize(1180, 820));
    emit client.detailUpdated(everyTier());
    QLabel* good = nullptr;
    for (QLabel* label : dialog.findChildren<QLabel*>()) {
        if (label->text() == QLatin1String("Good") && label->property("propMarkToken").isValid()) {
            good = label;
            break;
        }
    }
    if (!good) {
        check(false, "a Good band pill exists");
        return;
    }
    const QString mark = propagationMarkToken(PropagationSeverity::Good);
    const QString darkTint = theme::withAlpha(good, mark, kPropagationTintAlpha).name(QColor::HexArgb);
    tm.setActiveTheme(QStringLiteral("Default Light"));
    QCoreApplication::processEvents();
    const QString lightTint = theme::withAlpha(good, mark, kPropagationTintAlpha).name(QColor::HexArgb);
    check(darkTint != lightTint, "the two themes tint a Good pill differently");
    check(good->styleSheet().contains(lightTint) && !good->styleSheet().contains(darkTint),
          "a theme switch re-tints the open dialog's pills");
    emit client.detailUpdated(PropForecastDetail{});
    check(good->text() == QStringLiteral("\u2014")
              && good->property("propMarkToken").toString() == propagationMarkToken(PropagationSeverity::Unknown)
              && good->property("propTextToken").toString() == propagationTextToken(PropagationSeverity::Unknown),
          "an omitted band reading clears its old text and severity");
}

// AetherMap's band pills share these marks inside the canon scope; each status
// border clears 3:1 against the surfaces the pills sit on.
void aetherMapMarksClearTheirPanel()
{
    auto& tm = ThemeManager::instance();
    const ThemeRestore restore;
    for (const char* theme : {"Default Dark", "Default Light"}) {
        tm.setActiveTheme(QLatin1String(theme));
        QWidget box;
        theme::setContainer(&box, QStringLiteral("canon/aetherMap/bandConditions"));
        QStringList failures;
        for (PropagationSeverity severity : {PropagationSeverity::Good, PropagationSeverity::Fair,
                                             PropagationSeverity::Poor}) {
            const QString mark = propagationMarkToken(severity);
            for (const char* surface : {"color.canon.raised", "color.canon.nested"}) {
                const double edge = contrast(tm.color(&box, mark), tm.color(&box, QLatin1String(surface)));
                if (edge < 3.0)
                    failures << QStringLiteral("%1 on %2 %3:1").arg(mark, QLatin1String(surface)).arg(edge, 0, 'f', 2);
            }
        }
        check(failures.isEmpty(), QStringLiteral("%1: AetherMap band marks clear 3:1 %2")
                                      .arg(QLatin1String(theme), failures.join(QStringLiteral("; "))));
    }
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile("prop-dashboard-dialog");
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    AppSettings::instance().load();

    creditReadsNasasLine();
    staysOffTheNetwork();
    solarImageIsAKeyboardButton();
    moonCaptionSitsUnderTheMoon();
    wrappedTextNeverClips();
    textIsReadableInBothThemes();
    themeSwitchRetintsTheMarks();
    aetherMapMarksClearTheirPanel();

    return g_failures ? 1 : 0;
}
