#include "Mfj998Applet.h"
#include "HGauge.h"
#include "core/ThemeManager.h"

#include <QAccessibilityHints>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QPushButton>
#include <QStyle>
#include <QStyleHints>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace AetherSDR {

namespace {

// The MFJ-998 is a 1500 W tuner.
constexpr int kPwrMaxWatts = 2000;
constexpr float kPwrRedWatts = 1500.0f;

// The manual's auto range: over 300 W the high scale, under 250 W the low one.
// The low one returns once every reading has been under 250 W for this long, so
// the scale does not change between the words of an SSB over.
constexpr int kPwrLowMaxWatts = 300;
constexpr double kPwrToLowWatts = 250.0;
constexpr int kPwrToLowMs = 3000;

QVector<HGauge::Tick> pwrTicks(bool high)
{
    QVector<HGauge::Tick> ticks;
    const int step = high ? 500 : 100;
    for (int v = 0; v <= (high ? kPwrMaxWatts : kPwrLowMaxWatts); v += step) {
        ticks.append({float(v), QString::number(v)});
    }
    return ticks;
}

// SWR on the same non-linear scale as the other tuner and amplifier applets:
// 1, 1.5, 2, 3, 5 and infinity at equal spacing.
constexpr float kSwrGaugeMax = 5.0f;
constexpr float kSwrGaugeYellow = 1.0f;
constexpr float kSwrGaugeRed = 2.0f;

float swrGaugePosition(double swr)
{
    if (!(swr > 1.0)) {
        return 0.0f;
    }
    if (swr <= 1.5) {
        return float((swr - 1.0) / 0.5);
    }
    if (swr <= 2.0) {
        return float(1.0 + (swr - 1.5) / 0.5);
    }
    if (swr <= 3.0) {
        return float(2.0 + (swr - 2.0));
    }
    if (swr <= 5.0) {
        return float(3.0 + (swr - 3.0) / 2.0);
    }
    return float(4.0 + (1.0 - 5.0 / swr));
}

QString buttonStyle()
{
    return QStringLiteral(
        "QPushButton { background: {{color.background.2}}; border: 1px solid {{color.background.2}}; "
        "border-radius: 3px; color: {{color.text.primary}}; font-size: 10px; font-weight: bold; "
        "padding: 3px 6px; }"
        "QPushButton:hover { background: {{color.background.1}}; }"
        "QPushButton:checked { background: {{color.accent}}; border: 1px solid {{color.accent}}; "
        "color: {{color.background.0}}; }"
        "QPushButton[lit=\"true\"] { background: {{color.accent.success}}; border: 1px solid {{color.accent.success}}; "
        "color: {{color.background.0}}; }"
        "QPushButton:disabled { background: {{color.background.0}}; border: 1px solid {{color.border.subtle}}; "
        "color: {{color.text.disabled}}; }"
        // AMP HELD: the amplifier held off, shown keyed (dimmed) or not.
        "QPushButton[held=\"true\"] { background: {{color.accent.warning}}; border: 1px solid {{color.accent.warning}}; "
        "color: {{color.background.0}}; }"
        // STORE's 3 s result flash, shown even while the key is dimmed.
        "QPushButton[flash=\"good\"] { background: {{color.accent.success}}; border: 1px solid {{color.accent.success}}; "
        "color: {{color.background.0}}; }"
        "QPushButton[flash=\"bad\"] { background: {{color.accent.danger}}; border: 1px solid {{color.accent.danger}}; "
        "color: {{color.background.0}}; }");
}

// A read-only tile: neutral, or green / orange / red by its "tone" property.
QString tileStyle()
{
    return QStringLiteral(
        "QLabel { background: {{color.background.1}}; border: 1px solid {{color.border.strong}}; "
        "border-radius: 3px; color: {{color.text.primary}}; font-size: 10px; font-weight: bold; padding: 2px 4px; }"
        "QLabel[value=\"true\"] { font-size: 12px; }"
        "QLabel[tone=\"good\"] { border: 1px solid {{color.accent.success}}; color: {{color.accent.success}}; }"
        "QLabel[tone=\"warn\"] { border: 1px solid {{color.accent.warning}}; color: {{color.accent.warning}}; }"
        "QLabel[tone=\"bad\"] { border: 1px solid {{color.accent.danger}}; color: {{color.accent.danger}}; }"
        "QLabel[tone=\"alert\"] { background: {{color.accent.warning}}; border: 1px solid {{color.accent.warning}}; "
        "color: {{color.background.0}}; }");
}

// STICKY sits among the tiles and reads like one, also while it is dimmed.
QString tileButtonStyle()
{
    return QStringLiteral(
        "QPushButton { background: {{color.background.1}}; border: 1px solid {{color.border.strong}}; "
        "border-radius: 3px; color: {{color.text.primary}}; font-size: 10px; font-weight: bold; padding: 2px 4px; }"
        "QPushButton:hover:enabled, QPushButton:focus { border: 1px solid {{color.accent}}; }");
}

// The manual's SWR beeps: 1.5 or less, up to 3.0, over 3.0. Empty: no reading.
QString swrTone(double swr)
{
    return swr <= 0 ? QString()
        : swr <= 1.55 ? QStringLiteral("good")
        : swr <= 3.05 ? QStringLiteral("warn")
                      : QStringLiteral("bad");
}

void setTone(QWidget* w, const QString& tone)
{
    if (w->property("tone").toString() == tone) {
        return;
    }
    w->setProperty("tone", tone);
    w->style()->unpolish(w);
    w->style()->polish(w);
}

QLabel* makeTile(const QString& name, QWidget* parent)
{
    auto* l = new QLabel(QStringLiteral("—"), parent);
    l->setAlignment(Qt::AlignCenter);
    l->setAccessibleName(name);
    ThemeManager::instance().applyStyleSheet(l, tileStyle());
    return l;
}

bool prefersReducedMotion()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    const auto* a11y = QGuiApplication::styleHints()->accessibility();
    return a11y && a11y->motionPreference() == Qt::MotionPreference::ReducedMotion;
#else
    return false;
#endif
}

QPushButton* makeKey(const QString& text, const QString& name, QWidget* parent)
{
    auto* b = new QPushButton(text, parent);
    b->setAccessibleName(name);
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    ThemeManager::instance().applyStyleSheet(b, buttonStyle());
    return b;
}

void enableWithReason(QWidget* w, const QString& reason, const QString& help)
{
    w->setEnabled(reason.isEmpty());
    w->setToolTip(reason.isEmpty() ? help : help + QStringLiteral("\n") + reason);
    // The reason reaches screen readers too, not only the tooltip.
    w->setAccessibleDescription(reason.isEmpty() ? help : reason);
}

// Who started a tune, from the snapshot's tuneBy / lastTune.by.
QString tuneSourceText(const QString& by)
{
    if (by == QLatin1String("aethersdr")) {
        return QObject::tr("AetherSDR's TUNE key");
    }
    if (by == QLatin1String("auto")) {
        return QObject::tr("the tuner's AUTO mode (SWR over its threshold at key-down; 06 01 01 00)");
    }
    if (by == QLatin1String("sticky")) {
        return QObject::tr("the tuner, probably StickyTune (06 01 02 00, unconfirmed)");
    }
    if (by == QLatin1String("command")) {
        return QObject::tr("the tuner's front panel or another program (06 01 00 00)");
    }
    return QObject::tr("not known (its start was not seen)");
}

}  // namespace

Mfj998Applet::Mfj998Applet(QWidget* parent)
    : QWidget(parent)
{
    theme::setContainer(this, QStringLiteral("applet/mfj998"));
    auto& theme = ThemeManager::instance();
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(4, 2, 4, 2);
    vbox->setSpacing(3);

    // Header
    auto* name = new QLabel(QStringLiteral("MFJ-998 IntelliTuner"), this);
    theme.applyStyleSheet(name, "QLabel { color: {{color.text.label}}; font-size: 10px; font-weight: bold; }");
    m_statusPill = makeTile(tr("Tuner state"), this);
    m_statusPill->setText(tr("OFFLINE"));
    auto* header = new QHBoxLayout;
    header->addWidget(name, 1);
    header->addWidget(m_statusPill);
    vbox->addLayout(header);

    // PWR (tuner readings only) and SWR
    auto makeName = [this, &theme](const QString& text) {
        auto* l = new QLabel(text, this);
        l->setFixedWidth(40);
        theme.applyStyleSheet(l, "QLabel { color: {{color.text.primary}}; font-size: 11px; font-weight: bold; }");
        return l;
    };
    m_pwrName = makeName(QStringLiteral("PWR"));
    m_pwrGauge = new HGauge(0.0f, float(kPwrLowMaxWatts), kPwrRedWatts, QString(), QStringLiteral("W"), pwrTicks(false), this);
    m_pwrGauge->setAccessibleName(tr("Tuner forward power"));
    // The bar follows the shared MeterSmoother ballistics; the marker holds
    // the recent peak, as the TX applet's forward-power gauge does.
    m_pwrGauge->setWindowPeakEnabled(true);
    auto* pwrRow = new QHBoxLayout;
    pwrRow->addWidget(m_pwrName);
    pwrRow->addWidget(m_pwrGauge, 1);
    vbox->addLayout(pwrRow);
    m_pwrSub = new QLabel(this);
    m_pwrSub->setAlignment(Qt::AlignRight);
    theme.applyStyleSheet(m_pwrSub, "QLabel { color: {{color.text.label}}; font-size: 9px; }");
    vbox->addWidget(m_pwrSub);

    m_swrName = makeName(QStringLiteral("SWR"));
    m_swrGauge = new HGauge(0.0f, kSwrGaugeMax, kSwrGaugeRed, QString(), QString(),
                            {{0.0f, QStringLiteral("1")}, {1.0f, QStringLiteral("1.5")}, {2.0f, QStringLiteral("2")},
                             {3.0f, QStringLiteral("3")}, {4.0f, QStringLiteral("5")},
                             {5.0f, QString::fromUtf8("\xe2\x88\x9e")}},
                            this, kSwrGaugeYellow);
    m_swrGauge->setAccessibleName(tr("Tuner SWR"));
    m_swrGauge->setCautionColor(theme.color(this, QStringLiteral("color.accent.warning")));
    connect(&theme, &ThemeManager::themeChanged, this, [this]() {
        m_swrGauge->setCautionColor(ThemeManager::instance().color(this, QStringLiteral("color.accent.warning")));
    });
    auto* swrRow = new QHBoxLayout;
    swrRow->addWidget(m_swrName);
    swrRow->addWidget(m_swrGauge, 1);
    vbox->addLayout(swrRow);

    // Tiles: ANT / NET / STICKY / TUNE
    m_antTile = makeTile(tr("Antenna"), this);
    m_netTile = makeTile(tr("Matching network"), this);
    m_netTile->setToolTip(tr("Matching network engaged, or bypassed (C 0 / L 0): read with 10 43 and status flag bit 4."));
    m_sticky = new QPushButton(this);
    m_sticky->setAccessibleName(tr("StickyTune"));
    theme.applyStyleSheet(m_sticky, tileButtonStyle());
    m_tuneTile = makeTile(tr("Last tune"), this);
    auto* tiles = new QHBoxLayout;
    for (QWidget* t : std::initializer_list<QWidget*>{m_antTile, m_netTile, m_sticky, m_tuneTile}) {
        tiles->addWidget(t, 1);
    }
    vbox->addLayout(tiles);
    m_freq = new QLabel(this);
    m_freq->setAccessibleName(tr("Last measured frequency"));
    m_freq->setToolTip(tr("The frequency the tuner last measured on RF (11 80), to 1 kHz. Kept after RF stops."));
    theme.applyStyleSheet(m_freq, "QLabel { color: {{color.text.label}}; font-size: 9px; }");
    vbox->addWidget(m_freq);

    // L and C: read-only values with step keys (02 / 03 0d 00 01, with or
    // without RF). The 998 ignores a typed set L / set C with no RF, so there
    // is no value entry.
    auto* lc = new QGridLayout;
    lc->setHorizontalSpacing(3);
    m_lDown = makeKey(QString::fromUtf8("L\xe2\x96\xbc"), tr("Inductance down one step"), this);
    m_lValue = makeTile(tr("Inductance"), this);
    m_lValue->setProperty("value", true);
    m_lUp = makeKey(QString::fromUtf8("L\xe2\x96\xb2"), tr("Inductance up one step"), this);
    m_cDown = makeKey(QString::fromUtf8("C\xe2\x96\xbc"), tr("Capacitance down one step"), this);
    m_cValue = makeTile(tr("Capacitance"), this);
    m_cValue->setProperty("value", true);
    m_cUp = makeKey(QString::fromUtf8("C\xe2\x96\xb2"), tr("Capacitance up one step"), this);
    lc->addWidget(m_lDown, 0, 0);
    lc->addWidget(m_lValue, 0, 1);
    lc->addWidget(m_lUp, 0, 2);
    lc->addWidget(m_cDown, 1, 0);
    lc->addWidget(m_cValue, 1, 1);
    lc->addWidget(m_cUp, 1, 2);
    lc->setColumnStretch(1, 2);
    vbox->addLayout(lc);

    // Keys
    m_ant1 = makeKey(QStringLiteral("ANT 1"), tr("Antenna 1"), this);
    m_ant2 = makeKey(QStringLiteral("ANT 2"), tr("Antenna 2"), this);
    m_ampRelay = makeKey(QStringLiteral("AMP"), tr("Amplifier relay"), this);
    m_mode = makeKey(QStringLiteral("AUTO"), tr("Tuning mode"), this);
    for (QPushButton* b : {m_ant1, m_ant2, m_ampRelay}) {
        b->setCheckable(true);
    }
    auto* keys1 = new QHBoxLayout;
    for (QPushButton* b : {m_ant1, m_ant2, m_ampRelay, m_mode}) {
        keys1->addWidget(b);
    }
    vbox->addLayout(keys1);
    m_cSide = makeKey(QStringLiteral("C —"), tr("Capacitor side"), this);
    // One key: its name follows what it will do.
    m_bypassRestore = makeKey(QStringLiteral("BYPASS"), tr("Bypass the tuner"), this);
    m_store = makeKey(QStringLiteral("STORE"), tr("Store L and C for this frequency"), this);
    m_tune = makeKey(QStringLiteral("TUNE"), tr("Ask the tuner to tune"), this);
    auto* keys2 = new QHBoxLayout;
    for (QPushButton* b : {m_cSide, m_bypassRestore, m_store, m_tune}) {
        keys2->addWidget(b);
    }
    vbox->addLayout(keys2);
    m_saved = new QLabel(this);
    m_saved->setWordWrap(true);
    m_saved->setAccessibleName(tr("Bypass snapshot"));
    theme.applyStyleSheet(m_saved, "QLabel { color: {{color.text.label}}; font-size: 9px; }");
    vbox->addWidget(m_saved);

    m_lastCommand = new QLabel(this);
    m_lastCommand->setWordWrap(true);
    m_lastCommand->setAccessibleName(tr("Last tuner command"));
    theme.applyStyleSheet(m_lastCommand,
        "QLabel { color: {{color.text.label}}; font-size: 9px; }"
        "QLabel[tone=\"good\"] { color: {{color.accent.success}}; }"
        "QLabel[tone=\"bad\"] { color: {{color.accent.danger}}; }");
    vbox->addWidget(m_lastCommand);
    m_noPower = new QLabel(this);
    m_noPower->setWordWrap(true);
    m_noPower->setAccessibleName(tr("Tuner sees no power"));
    theme.applyStyleSheet(m_noPower, "QLabel { color: {{color.accent.warning}}; font-size: 9px; font-weight: bold; }");
    m_noPower->hide();
    vbox->addWidget(m_noPower);

    m_refusal = new QLabel(this);
    m_refusal->setWordWrap(true);
    m_refusal->setAccessibleName(tr("Why the tuner refused"));
    theme.applyStyleSheet(m_refusal, "QLabel { color: {{color.accent.warning}}; font-size: 9px; font-weight: bold; }");
    vbox->addWidget(m_refusal);

    // Commands
    connect(m_tune, &QPushButton::clicked, this, &Mfj998Applet::tuneRequested);
    connect(m_cUp, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("cUp"), 0); });
    connect(m_cDown, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("cDown"), 0); });
    connect(m_lUp, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("lUp"), 0); });
    connect(m_lDown, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("lDown"), 0); });
    connect(m_ant1, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("antenna"), 1); refresh(); });
    connect(m_ant2, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("antenna"), 2); refresh(); });
    connect(m_ampRelay, &QPushButton::clicked, this, [this]() {
        const bool on = m_snap.value("lc").toObject().value("ampRelay").toBool();
        emit controlRequested(QStringLiteral("ampRelay"), on ? 0 : 1);
        refresh();
    });
    connect(m_mode, &QPushButton::clicked, this, [this]() {
        const bool semi = m_snap.value("lc").toObject().value("mode").toString() == QLatin1String("semi");
        emit controlRequested(QStringLiteral("mode"), semi ? 0 : 1);
    });
    connect(m_sticky, &QPushButton::clicked, this, [this]() {
        emit controlRequested(QStringLiteral("sticky"), m_snap.value("stickyTune").toBool() ? 0 : 1);
    });
    connect(m_store, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("store"), 0); });
    connect(m_bypassRestore, &QPushButton::clicked, this, [this]() {
        // The connection checks the tuner again before it acts.
        emit controlRequested(m_bypassRestore->property("restore").toBool() ? QStringLiteral("restore")
                                                                            : QStringLiteral("bypass"), 0);
    });
    connect(m_cSide, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("cSide"), 0); });

    m_refusalTimer.setSingleShot(true);
    m_refusalTimer.setInterval(6000);
    connect(&m_refusalTimer, &QTimer::timeout, m_refusal, &QLabel::clear);
    m_storeFlashTimer.setSingleShot(true);
    m_storeFlashTimer.setInterval(3000);
    connect(&m_storeFlashTimer, &QTimer::timeout, this, [this]() { flashStore(QString()); });
    m_tuneHoldTimer.setSingleShot(true);
    m_tuneHoldTimer.setInterval(2000);
    connect(&m_tuneHoldTimer, &QTimer::timeout, this, &Mfj998Applet::refresh);
    m_tuneFlashTimer.setInterval(250);  // 2 flashes a second
    connect(&m_tuneFlashTimer, &QTimer::timeout, this, [this]() {
        m_tuneFlashOn = !m_tuneFlashOn || prefersReducedMotion();
        setTone(m_statusPill, m_tuneFlashOn ? QStringLiteral("alert") : QStringLiteral("warn"));
    });
    refresh();
}

QString Mfj998Applet::refusalText(const QString& reason) const
{
    if (reason == QLatin1String("nocontrol")) {
        return tr("Tuner control is off. Turn it on in Radio Setup, Peripherals, MFJ-998.");
    }
    if (reason == QLatin1String("disabled")) {
        return tr("TUNE is off. Turn it on in Radio Setup, Peripherals, MFJ-998.");
    }
    if (reason == QLatin1String("offline")) {
        return tr("The tuner is not connected.");
    }
    if (reason == QLatin1String("tuning")) {
        return tr("The tuner is tuning.");
    }
    if (reason == QLatin1String("transmitting")) {
        return tr("Not while transmitting.");
    }
    if (reason == QLatin1String("rf")) {
        return tr("Not with RF on the line.");
    }
    if (reason == QLatin1String("power")) {
        return tr("20 W or more on the line in the last 1.2 s: the MFJ-998 manual allows manual tuning only under 20 W.");
    }
    if (reason == QLatin1String("tunelow")) {
        return tr("Under 5 W on the line: the tuner needs at least 5 W to tune (MFJ-998 manual).");
    }
    if (reason == QLatin1String("tuneradio")) {
        return tr("TUNE works only during the radio's own TUNE carrier, not during MOX or any other transmission.");
    }
    if (reason == QLatin1String("notsteady")) {
        return tr("TUNE needs a steady carrier: the MFJ-998 manual says to tune on a CW, FM or AM carrier, not SSB voice.");
    }
    if (reason == QLatin1String("tunehigh")) {
        return tr("Over 100 W on the line: the MFJ-998 manual allows at most 100 W while tuning. Tune at about 10-30 W with any amplifier bypassed.");
    }
    if (reason == QLatin1String("ampbypassoff")) {
        return tr("The tuner's Amplifier Bypass Control is off, so it would not take an amplifier off-line while tuning. "
                  "Turn it on at the tuner (MODE + L-UP + L-DN) or bypass the amplifier, as the MFJ-998 manual requires.");
    }
    if (reason == QLatin1String("ampoffauto")) {
        return tr("The tuner is in AUTO: the MFJ-998 manual requires the Amplifier Bypass Control for AUTO. Select SEMI first.");
    }
    if (reason == QLatin1String("autoampoff")) {
        return tr("The tuner's Amplifier Bypass Control is off: the MFJ-998 manual requires it for AUTO. Turn it on first.");
    }
    if (reason == QLatin1String("modeunknown")) {
        return tr("The tuner's AUTO / SEMI setting has not been read yet.");
    }
    if (reason == QLatin1String("stickyampoff")) {
        return tr("StickyTune starts a tune at key-down, and the MFJ-998 manual requires the Amplifier Bypass Control for that. "
                  "Turn the amplifier relay on first.");
    }
    if (reason == QLatin1String("ampunknown")) {
        return tr("The tuner's Amplifier Bypass Control has not been read yet.");
    }
    if (reason == QLatin1String("notunecarrier")) {
        return tr("On the air, L and C steps work only during the radio's TUNE carrier under 20 W: the tuner's reading is "
                  "smoothed, so on SSB, CW or other transmissions the relays could switch above the MFJ-998 manual's 20 W.");
    }
    if (reason == QLatin1String("swrhigh")) {
        return tr("STORE: this setting reads SWR over 3.0 on this carrier; the tuner will not store it (MFJ-998 manual).");
    }
    if (reason == QLatin1String("storebypass")) {
        return tr("STORE: the tuner is bypassed (or C and L both read 0), so there is no match to store. The tuner would store the "
                  "bypass as a match over the memory for this frequency.");
    }
    if (reason == QLatin1String("powerunknown")) {
        return tr("Power on the line is not known: the tuner has not reported power in the last second.");
    }
    if (reason == QLatin1String("stateunknown")) {
        return tr("The last command got no answer and the tuner could not be read back, so its state is not known. "
                  "AetherSDR is reading the tuner; the keys come back as soon as it answers. Nothing was sent again.");
    }
    if (reason == QLatin1String("busy")) {
        return tr("Another tuner command is in progress.");
    }
    if (reason == QLatin1String("range")) {
        return tr("That value is out of range.");
    }
    if (reason == QLatin1String("alreadybypassed")) {
        return tr("Already bypassed: nothing to do.");
    }
    if (reason == QLatin1String("nosnapshot")) {
        return tr("The tuner is at L 0 / C 0 (bypassed) and there is no earlier match to restore. Press TUNE on the radio's "
                  "TUNE carrier, or step L or C, to bring the network in.");
    }
    if (reason == QLatin1String("restoreinvalid")) {
        const QString why = m_snap.value("bypassSnapshot").toObject().value("blockedBy").toString();
        return why.isEmpty() ? tr("RESTORE is no longer available.") : tr("RESTORE is no longer available: %1.").arg(why);
    }
    if (reason == QLatin1String("notbypassed")) {
        return tr("RESTORE works only while the network reads bypassed.");
    }
    if (reason == QLatin1String("lcunknown")) {
        return tr("Not read from the tuner yet.");
    }
    if (reason == QLatin1String("norf")) {
        return tr("TUNE needs RF on the line: key a carrier of about 10-30 W first, with any amplifier bypassed.");
    }
    return reason;
}

void Mfj998Applet::showRefusal(const QString& reason)
{
    m_refusal->setText(refusalText(reason));
    m_refusalTimer.start();
}

void Mfj998Applet::flashStore(const QString& flash)
{
    m_storeFlash = flash;
    m_store->setText(flash == QLatin1String("good") ? tr("ACK'D") : flash == QLatin1String("bad") ? tr("NO REPLY") : tr("STORE"));
    m_store->setProperty("flash", flash);
    m_store->style()->unpolish(m_store);
    m_store->style()->polish(m_store);
    if (flash.isEmpty()) {
        m_storeFlashTimer.stop();
    } else {
        m_storeFlashTimer.start();
    }
    refresh();
}

void Mfj998Applet::setSnapshot(const QJsonObject& snapshot)
{
    // STORE: "sending", then its result. Flash the result on the key.
    const QJsonObject cmd = snapshot.value("lastCommand").toObject();
    const bool isStore = cmd.value("what").toString() == QLatin1String("store memory");
    const QString result = cmd.value("result").toString();
    QString flash;
    if (isStore && result == QLatin1String("sending")) {
        m_storePending = true;
    } else if (m_storePending && isStore) {
        m_storePending = false;
        if (cmd.value("ok").toBool()) {
            flash = QStringLiteral("good");
        } else if (result.startsWith(QLatin1String("sent, no reply"))) {
            flash = QStringLiteral("bad");
        }
    } else if (m_storePending && !isStore) {
        m_storePending = false;  // another command replaced it
    }
    // A short tune can start and end between two snapshots: only the count shows it.
    const bool tuneStarted = snapshot.value("tuning").toBool() && !m_snap.value("tuning").toBool();
    const bool tuneMissed = !m_snap.value("tuning").toBool() && m_snap.value("connected").toBool()
        && snapshot.value("tunesCompleted").toInt() > m_snap.value("tunesCompleted").toInt();
    if (!snapshot.value("connected").toBool()) {
        m_tuneHoldTimer.stop();
    } else if (tuneStarted || tuneMissed) {
        m_tuneHoldTimer.start();
    }
    m_snap = snapshot;
    updatePower();
    if (!flash.isEmpty()) {
        flashStore(flash);  // refreshes
    } else {
        refresh();
    }
}

void Mfj998Applet::showTuneAlert(bool on)
{
    if (!on) {
        m_tuneFlashTimer.stop();
    } else if (!m_tuneFlashTimer.isActive()) {
        m_tuneFlashOn = true;
        setTone(m_statusPill, QStringLiteral("alert"));
        m_tuneFlashTimer.start();
    }
}

void Mfj998Applet::setPower(double watts)
{
    if (watts >= kPwrToLowWatts) {
        m_pwrHighAt.start();
    }
    const bool high = m_pwrHighRange ? !m_pwrHighAt.hasExpired(kPwrToLowMs) : watts > kPwrLowMaxWatts;
    if (high != m_pwrHighRange) {
        m_pwrHighRange = high;
        m_pwrGauge->setRange(0.0f, float(high ? kPwrMaxWatts : kPwrLowMaxWatts), kPwrRedWatts, pwrTicks(high));
    }
    m_pwrGauge->setValue(float(watts));
}

void Mfj998Applet::updatePower()
{
    const bool keyed = m_snap.value("awake").toBool() || m_snap.value("rfHeld").toBool();
    if (keyed) {
        const QJsonObject live = m_snap.value("live").toObject();
        const double w = live.value("noValue").toBool() ? 0.0 : std::max(0.0, live.value("watts").toDouble(0));
        m_pwrName->setText(QStringLiteral("PWR"));
        setPower(w);
        const QJsonObject over = m_snap.value("over").toObject();
        m_pwrSub->setText(over.isEmpty() ? QString()
            : tr("sampled peak %1 W  avg %2 W").arg(over.value("max").toDouble(), 0, 'f', 0)
                                               .arg(over.value("avg").toDouble(), 0, 'f', 0));
        return;
    }
    // After unkey: the over's highest reading (S.PK), with its average.
    const QJsonObject done = m_snap.value("overDone").toObject();
    m_pwrName->setText(done.isEmpty() ? QStringLiteral("PWR") : QStringLiteral("S.PK"));
    setPower(done.value("max").toDouble(0));
    m_pwrSub->setText(done.isEmpty() ? QString()
        : tr("last over: sampled peak %1 W  avg %2 W").arg(done.value("max").toDouble(), 0, 'f', 0)
                                                       .arg(done.value("avg").toDouble(), 0, 'f', 0));
}

void Mfj998Applet::refresh()
{
    const QJsonObject& s = m_snap;
    const bool connected = s.value("connected").toBool();
    const bool awake = s.value("awake").toBool();
    const bool held = s.value("rfHeld").toBool();
    const bool tuning = s.value("tuning").toBool();
    const bool control = s.value("controlAllowed").toBool();
    const QJsonObject lc = s.value("lc").toObject();
    const QJsonObject live = s.value("live").toObject();

    // Status pill
    m_statusPill->setToolTip(QString());
    m_statusPill->setAccessibleDescription(QString());
    const bool tuneAlert = connected && (tuning || m_tuneHoldTimer.isActive());
    showTuneAlert(tuneAlert);
    if (!connected) {
        m_statusPill->setText(tr("OFFLINE"));
        setTone(m_statusPill, QStringLiteral("bad"));
    } else if (tuneAlert) {
        // AUTO is named on the pill: the tuner started by itself at key-down.
        const QJsonObject ended = s.value("lastTune").toObject();
        const QString by = tuning ? s.value("tuneBy").toString() : ended.value("by").toString();
        const QString secs = tuning ? QString::number(s.value("tuneElapsedMs").toDouble() / 1000.0, 'f', 0)
                                    : QString::number(ended.value("durationMs").toDouble() / 1000.0, 'f', 1);
        m_statusPill->setText(by == QLatin1String("auto") ? tr("AUTO TUNING %1 s").arg(secs) : tr("TUNING %1 s").arg(secs));
        m_statusPill->setToolTip((tuning ? tr("The tuner is tuning, started by %1.") : tr("The tuner has just tuned, started by %1."))
                                     .arg(tuneSourceText(by)));
        m_statusPill->setAccessibleDescription(m_statusPill->toolTip());
    } else if (awake || held) {
        m_statusPill->setText(tr("RF"));  // coloured by the SWR below
    } else {
        m_statusPill->setText(tr("IDLE"));
        setTone(m_statusPill, QString());
    }

    // SWR: the tuner's own reading (10 40, read once a second on the air)
    // when there is one for this over; otherwise worked out from forward and
    // reflected power, and labelled as such.
    double swr = 0;
    bool measured = false;
    if (awake || held) {
        const QJsonObject rd = s.value("swrRead").toObject();
        if (!rd.isEmpty() && rd.value("agoMs").toDouble(1e9) <= 2500) {
            swr = rd.value("swr").toDouble(0);
            measured = true;
        } else {
            swr = live.value("swr").toDouble(0);
        }
    } else if (s.value("overDone").toObject().contains("swrRead")) {
        swr = s.value("overDone").toObject().value("swrRead").toDouble(0);
        measured = true;
    } else {
        swr = s.value("lastOver").toObject().value("swr").toDouble(0);
    }
    m_swrGauge->setValue(swrGaugePosition(swr));
    if (connected && !tuneAlert && (awake || held)) {
        setTone(m_statusPill, swrTone(swr));
        m_statusPill->setToolTip(tr("RF on the line. Green: SWR 1.5 or less; amber: up to 3.0; red: over 3.0; plain: no reading."));
        m_statusPill->setAccessibleDescription(m_statusPill->toolTip());
    }
    m_swrGauge->setAccessibleReadout(swr > 0 ? QStringLiteral("%1:1").arg(swr, 0, 'f', measured ? 1 : 2) : QStringLiteral("—"));
    const QString swrSource = measured ? tr("SWR read from the tuner (10 40).")
                                       : tr("SWR calculated from the tuner's forward and reflected power.");
    m_swrGauge->setToolTip(swrSource);
    m_swrGauge->setAccessibleDescription(swrSource);
    m_swrName->setText(measured || swr <= 0 ? QStringLiteral("SWR") : QStringLiteral("SWR*"));

    // Tiles
    const int ant = s.value("antenna").toInt(0);
    m_antTile->setText(ant ? QStringLiteral("ANT %1").arg(ant) : QStringLiteral("ANT —"));
    const QString net = s.value("network").toString();
    m_netTile->setText(net == QLatin1String("in") ? tr("NET IN") : net == QLatin1String("bypass") ? tr("NET BYP") : tr("NET —"));
    setTone(m_netTile, net == QLatin1String("bypass") ? QStringLiteral("warn") : QString());
    m_sticky->setText(!s.contains("stickyTune") ? tr("STICKY —")
        : s.value("stickyTune").toBool()           ? tr("STICKY ON")
                                                   : tr("STICKY OFF"));
    const QJsonObject lastTune = s.value("lastTune").toObject();
    if (tuning) {
        m_tuneTile->setText(tr("TUNING"));
        m_tuneTile->setToolTip(tr("Tuning now, started by %1.").arg(tuneSourceText(s.value("tuneBy").toString())));
        setTone(m_tuneTile, QStringLiteral("warn"));
    } else if (lastTune.isEmpty()) {
        m_tuneTile->setText(tr("TUNE —"));
        m_tuneTile->setToolTip(tr("No tune seen this session."));
        setTone(m_tuneTile, QString());
    } else if (lastTune.value("matchChanged").toBool()) {
        m_tuneTile->setText(tr("TUNE —"));
        m_tuneTile->setToolTip(tr("The tuner is no longer on the match its last tune found: a stored match, an L / C change or a bypass."));
        setTone(m_tuneTile, QString());
        m_tuneTile->setAccessibleDescription(m_tuneTile->toolTip());
    } else {
        const QString result = lastTune.value("result").toString();
        const bool finished = result == QLatin1String("finished");
        const double swr = lastTune.value("swr").toDouble();  // 0: not readable
        const QString band = swrTone(swr);
        const bool high = band == QLatin1String("bad");
        const bool over = band == QLatin1String("warn");
        const bool earlier = lastTune.value("earlier").toBool();
        m_tuneTile->setText(finished ? (high ? tr("HIGH SWR") : swr > 0 ? tr("TUNED %1").arg(swr, 0, 'f', 1) : tr("TUNE DONE"))
            : result.startsWith(QLatin1String("failed")) ? tr("TUNE FAIL") : tr("TUNE INT"));
        // The bands are the manual's SWR beeps: one for 1.5 or less (the
        // default target), four up to 3.0, "SWR" in Morse above (not stored).
        const QString raw = lastTune.value("raw").toString();
        m_tuneTile->setToolTip(tr("Last tune: %1, %2 s").arg(result).arg(lastTune.value("durationMs").toDouble() / 1000.0, 0, 'f', 1)
            + QStringLiteral("\n") + tr("Started by %1.").arg(tuneSourceText(lastTune.value("by").toString()))
            + (swr <= 0 ? QString() : QStringLiteral("\n") + tr("It ended at SWR %1, by the tuner's result bytes (observed, not documented by MFJ).").arg(swr, 0, 'f', 1))
            + (high ? QStringLiteral("\n") + tr("Over 3.0: the tuner does not store this setting (MFJ-998 manual).")
               : over ? QStringLiteral("\n") + tr("Over 1.5, the tuner's default target. AetherSDR does not read the target set on the tuner.")
                      : QString())
            + (raw.isEmpty() ? QString() : QStringLiteral("\n") + tr("Tuner result bytes: %1 (raw)").arg(raw)));
        // Coloured until the next over: this one may be on another match.
        setTone(m_tuneTile, earlier ? QString() : finished ? band : QStringLiteral("bad"));
        m_tuneTile->setAccessibleDescription(m_tuneTile->toolTip());
    }

    // L / C values, with the step counts in the tooltips
    m_lValue->setText(lc.contains("lUh") ? QString::fromUtf8("L %1 \xc2\xb5H").arg(lc.value("lUh").toDouble(), 0, 'f', 2)
                                         : QStringLiteral("L —"));
    m_cValue->setText(lc.contains("cPf") ? QStringLiteral("C %1 pF").arg(lc.value("cPf").toInt()) : QStringLiteral("C —"));
    m_lValue->setToolTip(lc.contains("lSteps") ? tr("L relay steps: %1 (10 42 gives the value)").arg(lc.value("lSteps").toInt()) : QString());
    m_cValue->setToolTip(lc.contains("cSteps") ? tr("C relay steps: %1 (10 41 gives the value)").arg(lc.value("cSteps").toInt()) : QString());

    // Last measured frequency
    const QJsonObject freq = s.value("frequency").toObject();
    const int khz = freq.value("kHz").toInt(-1);
    m_freq->setText(khz > 0 ? tr("Last measured %1 MHz").arg(khz / 1000.0, 0, 'f', 3)
        : khz == 0          ? tr("Last measured: none yet")
                            : QString());

    // Why a key cannot be used now. The connection still decides; this only
    // dims what it would refuse anyway.
    QString common;
    if (!connected) {
        common = refusalText(QStringLiteral("offline"));
    } else if (tuning) {
        common = refusalText(QStringLiteral("tuning"));
    }
    const QString ctl = !common.isEmpty() ? common : !control ? refusalText(QStringLiteral("nocontrol")) : QString();
    const QString rx = !ctl.isEmpty() ? ctl : (awake || held) ? refusalText(QStringLiteral("rf")) : QString();

    // On the air the steps wait for the radio's TUNE carrier (RFC #8030
    // condition 1); the connection checks the 20 W limit when one is pressed.
    const QString step = !ctl.isEmpty() ? ctl
        : ((awake || held) && !s.value("radioTune").toBool()) ? refusalText(QStringLiteral("notunecarrier"))
                                                              : QString();
    enableWithReason(m_lDown, step, tr("L down one relay step, with or without RF; on the air only during the radio's TUNE carrier under 20 W (MFJ-998 manual)."));
    enableWithReason(m_lUp, step, tr("L up one relay step, with or without RF; on the air only during the radio's TUNE carrier under 20 W (MFJ-998 manual)."));
    enableWithReason(m_cDown, step, tr("C down one relay step, with or without RF; on the air only during the radio's TUNE carrier under 20 W (MFJ-998 manual)."));
    enableWithReason(m_cUp, step, tr("C up one relay step, with or without RF; on the air only during the radio's TUNE carrier under 20 W (MFJ-998 manual)."));
    enableWithReason(m_ant1, rx, tr("Select antenna 1. Receive only."));
    enableWithReason(m_ant2, rx, tr("Select antenna 2. Receive only."));
    m_ant1->setChecked(ant == 1);
    m_ant2->setChecked(ant == 2);
    const bool relayKnown = lc.contains("ampRelay");
    m_ampRelay->setChecked(relayKnown && lc.value("ampRelay").toBool());
    // Flag bit 2 is provisional and shown only; bit 3 follows the relay setting.
    const QJsonObject ampFlags = s.value("ampFlags").toObject();
    // Setting on, permission bit clear: the tuner is holding the amplifier off.
    const bool ampHeld = relayKnown && lc.value("ampRelay").toBool() && ampFlags.value("bit3").toBool()
        && !ampFlags.value("bit2").toBool();
    m_ampRelay->setText(!relayKnown ? tr("AMP —") : ampHeld ? tr("AMP HELD")
                            : lc.value("ampRelay").toBool() ? tr("AMP ON") : tr("AMP OFF"));
    if (m_ampRelay->property("held").toBool() != ampHeld) {
        m_ampRelay->setProperty("held", ampHeld);
        m_ampRelay->style()->unpolish(m_ampRelay);
        m_ampRelay->style()->polish(m_ampRelay);
    }
    const QString ampBits = ampFlags.isEmpty() ? QString()
        : QStringLiteral("\n") + tr("Status flags: bit 2 %1 (probably the amplifier permission; provisional, not an interlock), "
                                    "bit 3 %2 (follows the amplifier relay setting; TUNE and AUTO are refused while it is clear).")
                                     .arg(ampFlags.value("bit2").toBool() ? tr("set") : tr("clear"),
                                          ampFlags.value("bit3").toBool() ? tr("set") : tr("clear"));
    // What the connection refuses anyway (AUTO never with the relay off).
    const QString modeNow = lc.value("mode").toString();
    const bool relayOn = relayKnown && lc.value("ampRelay").toBool();
    enableWithReason(m_ampRelay, !rx.isEmpty() ? rx
            : !relayOn ? QString()
            : modeNow.isEmpty() ? refusalText(QStringLiteral("modeunknown"))
            : modeNow != QLatin1String("semi") ? refusalText(QStringLiteral("ampoffauto"))
                                               : QString(),
        tr("The tuner's amplifier relay. Receive only."));
    if (ampHeld) {
        m_ampRelay->setToolTip(tr("The relay setting is on, but the tuner reports the amplifier held off. It does this while "
                                  "tuning and when the SWR is over its Amp Bypass SWR setting (MFJ-998 manual; default 2.0). "
                                  "Shown by a status bit seen in use, not documented by MFJ.")
            + QStringLiteral("\n") + m_ampRelay->toolTip());
    }
    m_ampRelay->setToolTip(m_ampRelay->toolTip() + ampBits);
    m_ampRelay->setAccessibleDescription(m_ampRelay->toolTip());
    const QString mode = lc.value("mode").toString();
    m_mode->setText(mode == QLatin1String("semi") ? tr("SEMI") : mode == QLatin1String("auto") ? tr("AUTO") : tr("MODE —"));
    enableWithReason(m_mode, !rx.isEmpty() ? rx
            : mode != QLatin1String("semi") ? QString()
            : !relayKnown ? refusalText(QStringLiteral("ampunknown"))
            : !relayOn ? refusalText(QStringLiteral("autoampoff"))
                       : QString(),
        tr("Switch between AUTO and SEMI tuning. Receive only."));
    const bool stickyKnown = s.contains("stickyTune");
    const bool stickyOffer = stickyKnown && !s.value("stickyTune").toBool();  // a press would turn it on
    enableWithReason(m_sticky, !rx.isEmpty() ? rx
            : !stickyKnown || (stickyOffer && !relayKnown) ? refusalText(QStringLiteral("lcunknown"))
            : stickyOffer && !lc.value("ampRelay").toBool() ? refusalText(QStringLiteral("stickyampoff"))
                                                            : QString(),
        tr("Switch the tuner's StickyTune (read with 11 05). While it is on, tuning starts by itself when the transmitter is keyed "
           "with at least 5 W, whatever the SWR, in AUTO and SEMI (MFJ-998 manual). Receive only."));
    const QString storeBlocked = s.value("storeBlocked").toString();
    enableWithReason(m_store, !ctl.isEmpty() || storeBlocked.isEmpty() ? ctl : refusalText(storeBlocked),
        tr("Store L and C in the tuner's memory for this frequency. The tuner does not store a setting over SWR 3.0."));
    if (m_storeFlash == QLatin1String("good")) {
        m_store->setToolTip(tr("ACK'D: the tuner acknowledged STORE. Its memory cannot be read back, and it does not store a "
                               "setting over SWR 3.0: one beep from the tuner means the memory was overwritten."));
        m_store->setAccessibleDescription(m_store->toolTip());
    } else if (m_storeFlash == QLatin1String("bad")) {
        m_store->setToolTip(tr("NO REPLY: the tuner did not answer STORE. It was not sent again; the setting may or may not "
                               "have been stored."));
        m_store->setAccessibleDescription(m_store->toolTip());
    }

    // Capacitor side: shown on its key; a press toggles it (04 00). Receive only.
    const QString side = lc.value("cSide").toString();
    m_cSide->setText(side == QLatin1String("antenna") ? tr("C ANT") : side == QLatin1String("transmitter") ? tr("C TX") : tr("C —"));
    enableWithReason(m_cSide, !rx.isEmpty() ? rx : side.isEmpty() ? refusalText(QStringLiteral("lcunknown")) : QString(),
        tr("The capacitor bank's side: transmitter (C TX) or antenna (C ANT). Press to switch. Receive only."));

    // BYPASS / RESTORE: one key, receive only, one 05 01 toggle a press. Its
    // name follows the network state (10 43 / flag bit 4).
    const QString netState = s.value("network").toString();
    const bool bypassed = netState == QLatin1String("bypass");
    const QJsonObject snap = s.value("bypassSnapshot").toObject();
    const bool restoreOk = snap.value("restoreAvailable").toBool();
    const QString snapText = snap.isEmpty() ? QString()
        : QString::fromUtf8("C %1 pF \xc2\xb7 L %2 \xc2\xb5H \xc2\xb7 %3 side \xc2\xb7 ANT %4")
              .arg(snap.value("cPf").toInt())
              .arg(snap.value("lUh").toDouble(), 0, 'f', 2)
              .arg(snap.value("cSide").toString() == QLatin1String("antenna") ? tr("ANT") : tr("TX"))
              .arg(snap.value("antenna").toInt());
    m_bypassRestore->setProperty("restore", bypassed);
    // RESTORE is named only with a snapshot to restore.
    const bool nothingSaved = bypassed && snap.isEmpty();
    m_bypassRestore->setText(nothingSaved ? QStringLiteral("BYPASSED") : bypassed ? QStringLiteral("RESTORE") : QStringLiteral("BYPASS"));
    m_bypassRestore->setAccessibleName(nothingSaved ? tr("The tuner is bypassed") : bypassed ? tr("Restore the match from before BYPASS")
                                                                                      : tr("Bypass the tuner"));
    if (bypassed) {
        QString why = rx;
        if (snap.isEmpty()) {
            why = refusalText(QStringLiteral("nosnapshot"));
        } else if (why.isEmpty() && !restoreOk) {
            why = refusalText(QStringLiteral("restoreinvalid"));
        }
        enableWithReason(m_bypassRestore, why,
            tr("Engage the network again with the tuner's own toggle, then check the network, C, L and side against "
               "the snapshot BYPASS took. Receive only.")
                + (snapText.isEmpty() ? QString() : QStringLiteral("\n") + tr("Snapshot: %1").arg(snapText)));
    } else {
        enableWithReason(m_bypassRestore, !rx.isEmpty() ? rx : netState.isEmpty() ? refusalText(QStringLiteral("lcunknown")) : QString(),
            tr("Read the network, C, L, capacitor side and antenna (the snapshot), then bypass with the tuner's own "
               "toggle and check it. Receive only."));
    }
    if (snap.isEmpty()) {
        m_saved->setText(tr("Bypass snapshot: none"));
    } else if (restoreOk) {
        m_saved->setText(tr("Bypass snapshot: %1 \xe2\x80\x94 RESTORE available").arg(snapText));
    } else {
        m_saved->setText(tr("Bypass snapshot: %1 \xe2\x80\x94 RESTORE not available: %2")
                             .arg(snapText, snap.value("blockedBy").toString()));
    }
    // TUNE is lit (green) and usable only while the MFJ-998 manual's
    // conditions hold: the radio's TUNE carrier at 5 - 100 W and the tuner's Amplifier Bypass
    // Control on. Otherwise it is dimmed with the reason.
    QString noPower;
    if (s.value("connected").toBool() && s.value("noPower").toBool()) {
        noPower = s.value("controlAllowed").toBool()
            ? tr("Tuner sees no power. Unkey, press BYPASS, then tune.")
            : tr("Tuner sees no power. Unkey, bypass it at the tuner, then tune.");
    }
    m_noPower->setText(noPower);
    m_noPower->setVisible(!noPower.isEmpty());
    QString tuneWhy = common;
    if (tuneWhy.isEmpty() && !s.value("tuneAllowed").toBool()) {
        tuneWhy = refusalText(QStringLiteral("disabled"));
    } else if (tuneWhy.isEmpty() && !awake) {
        tuneWhy = noPower.isEmpty() ? refusalText(QStringLiteral("norf")) : noPower;
    } else if (tuneWhy.isEmpty()) {
        const QString ready = s.contains("tuneReady") ? s.value("tuneReady").toString() : QStringLiteral("powerunknown");
        if (!ready.isEmpty()) {
            tuneWhy = refusalText(ready);
        }
    }
    const bool lit = tuneWhy.isEmpty();
    if (m_tune->property("lit").toBool() != lit) {
        m_tune->setProperty("lit", lit);
        m_tune->style()->unpolish(m_tune);
        m_tune->style()->polish(m_tune);
    }
    enableWithReason(m_tune, tuneWhy,
        lit ? tr("Ready to tune: the radio's TUNE carrier at 5 - 100 W and the tuner's Amplifier Bypass Control on (MFJ-998 manual). "
                 "Press to ask the tuner to tune; nothing here keys the radio.")
            : tr("Ask the tuner to tune. Lights green when the radio's TUNE carrier is at 5 - 100 W and the tuner's Amplifier Bypass "
                 "Control is on (MFJ-998 manual); nothing here keys the radio."));

    const QJsonObject cmd = s.value("lastCommand").toObject();
    if (cmd.isEmpty()) {
        m_lastCommand->setText(s.contains("error") ? s.value("error").toString() : QString());
        setTone(m_lastCommand, s.contains("error") ? QStringLiteral("bad") : QString());
    } else {
        QString line = QStringLiteral("%1: %2").arg(cmd.value("what").toString(), cmd.value("result").toString());
        line[0] = line.at(0).toUpper();
        m_lastCommand->setText(line);
        setTone(m_lastCommand, cmd.value("ok").toBool() ? QStringLiteral("good") : QStringLiteral("bad"));
    }
}

}  // namespace AetherSDR
