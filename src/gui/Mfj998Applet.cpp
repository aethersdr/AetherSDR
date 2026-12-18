#include "Mfj998Applet.h"
#include "HGauge.h"
#include "core/ThemeManager.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

// The MFJ-998 is a 1500 W tuner.
constexpr int kPwrMaxWatts = 2000;
constexpr float kPwrRedWatts = 1500.0f;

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
        "QPushButton:disabled { background: {{color.background.0}}; border: 1px solid {{color.border.subtle}}; "
        "color: {{color.text.disabled}}; }");
}

// A read-only tile: neutral, or green / orange / red by its "tone" property.
QString tileStyle()
{
    return QStringLiteral(
        "QLabel { background: {{color.background.1}}; border: 1px solid {{color.border.strong}}; "
        "border-radius: 3px; color: {{color.text.label}}; font-size: 10px; font-weight: bold; padding: 2px 4px; }"
        "QLabel[tone=\"good\"] { border: 1px solid {{color.accent.success}}; color: {{color.accent.success}}; }"
        "QLabel[tone=\"warn\"] { border: 1px solid {{color.accent.warning}}; color: {{color.accent.warning}}; }"
        "QLabel[tone=\"bad\"] { border: 1px solid {{color.accent.danger}}; color: {{color.accent.danger}}; }"
        "QLabel[tone=\"busy\"] { border: 1px solid {{color.accent}}; color: {{color.accent}}; }");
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
    QVector<HGauge::Tick> pwrTicks;
    for (int v : {0, 500, 1000, 1500, 2000}) {
        pwrTicks.append({float(v), QString::number(v)});
    }
    m_pwrName = makeName(QStringLiteral("PWR"));
    m_pwrGauge = new HGauge(0.0f, float(kPwrMaxWatts), kPwrRedWatts, QString(), QStringLiteral("W"), pwrTicks, this);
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
    m_netTile->setToolTip(tr("Matching network in circuit, or bypassed (status flag bit 4)."));
    m_stickyTile = makeTile(tr("StickyTune"), this);
    m_stickyTile->setToolTip(tr("The tuner's StickyTune setting (status flag bit 2, active low)."));
    m_tuneTile = makeTile(tr("Last tune"), this);
    auto* tiles = new QHBoxLayout;
    for (QLabel* t : {m_antTile, m_netTile, m_stickyTile, m_tuneTile}) {
        tiles->addWidget(t, 1);
    }
    vbox->addLayout(tiles);

    // L and C: read-only values with step keys (02 / 03 0d 00 01, with or
    // without RF). The 998 ignores a typed set L / set C with no RF, so there
    // is no value entry.
    auto* lc = new QGridLayout;
    lc->setHorizontalSpacing(3);
    m_lDown = makeKey(QString::fromUtf8("L\xe2\x96\xbc"), tr("Inductance down one step"), this);
    m_lValue = makeTile(tr("Inductance"), this);
    m_lUp = makeKey(QString::fromUtf8("L\xe2\x96\xb2"), tr("Inductance up one step"), this);
    m_cDown = makeKey(QString::fromUtf8("C\xe2\x96\xbc"), tr("Capacitance down one step"), this);
    m_cValue = makeTile(tr("Capacitance"), this);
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
    // One key, as on the FlexWeb panel: its name follows what it will do.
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
    m_saved->setAccessibleName(tr("Saved match"));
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
    refresh();
}

QString Mfj998Applet::refusalText(const QString& reason)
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
        return tr("Over 20 W on the line: L and C change on the air only at 20 W or less.");
    }
    if (reason == QLatin1String("powerunknown")) {
        return tr("Power on the line is not known: the tuner has not reported power in the last second.");
    }
    if (reason == QLatin1String("busy")) {
        return tr("Another tuner command is in progress.");
    }
    if (reason == QLatin1String("range")) {
        return tr("That value is out of range.");
    }
    if (reason == QLatin1String("nothingtosave")) {
        return tr("Already bypassed: C and L read 0, so there is nothing to save.");
    }
    if (reason == QLatin1String("nosaved")) {
        return tr("No saved match: BYPASS saves the match in use.");
    }
    if (reason == QLatin1String("notbypassed")) {
        return tr("RESTORE works only from bypass (C 0 and L 0).");
    }
    if (reason == QLatin1String("lcunknown")) {
        return tr("Not read from the tuner yet.");
    }
    if (reason == QLatin1String("norf")) {
        return tr("TUNE needs RF on the line: key a low-power carrier first.");
    }
    return reason;
}

void Mfj998Applet::showRefusal(const QString& reason)
{
    m_refusal->setText(refusalText(reason));
    m_refusalTimer.start();
}

void Mfj998Applet::setSnapshot(const QJsonObject& snapshot)
{
    m_snap = snapshot;
    updatePower();
    refresh();
}

void Mfj998Applet::updatePower()
{
    const bool keyed = m_snap.value("awake").toBool() || m_snap.value("rfHeld").toBool();
    if (keyed) {
        const QJsonObject live = m_snap.value("live").toObject();
        const double w = live.value("noValue").toBool() ? 0.0 : std::max(0.0, live.value("watts").toDouble(0));
        m_pwrName->setText(QStringLiteral("PWR"));
        m_pwrGauge->setValue(float(w));
        const QJsonObject over = m_snap.value("over").toObject();
        m_pwrSub->setText(over.isEmpty() ? QString()
            : tr("sampled peak %1 W  avg %2 W").arg(over.value("max").toDouble(), 0, 'f', 0)
                                               .arg(over.value("avg").toDouble(), 0, 'f', 0));
        return;
    }
    // After unkey: the over's highest reading (S.PK), with its average.
    const QJsonObject done = m_snap.value("overDone").toObject();
    m_pwrName->setText(done.isEmpty() ? QStringLiteral("PWR") : QStringLiteral("S.PK"));
    m_pwrGauge->setValue(float(done.value("max").toDouble(0)));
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
    if (!connected) {
        m_statusPill->setText(tr("OFFLINE"));
        setTone(m_statusPill, QStringLiteral("bad"));
    } else if (tuning) {
        m_statusPill->setText(tr("TUNING %1 s").arg(s.value("tuneElapsedMs").toDouble() / 1000.0, 0, 'f', 0));
        setTone(m_statusPill, QStringLiteral("busy"));
    } else if (awake || held) {
        m_statusPill->setText(tr("RF"));
        setTone(m_statusPill, QStringLiteral("warn"));
    } else {
        m_statusPill->setText(tr("IDLE"));
        setTone(m_statusPill, QString());
    }

    // SWR: the live reading while keyed, else the last over's
    const QJsonObject swrFrom = (awake || held) ? live : s.value("lastOver").toObject();
    const double swr = swrFrom.value("swr").toDouble(0);
    m_swrGauge->setValue(swrGaugePosition(swr));
    m_swrGauge->setAccessibleReadout(swr > 0 ? QStringLiteral("%1:1").arg(swr, 0, 'f', 2) : QStringLiteral("—"));

    // Tiles
    const int ant = s.value("antenna").toInt(0);
    m_antTile->setText(ant ? QStringLiteral("ANT %1").arg(ant) : QStringLiteral("ANT —"));
    const QString net = s.value("network").toString();
    m_netTile->setText(net == QLatin1String("in") ? tr("NET IN") : net == QLatin1String("bypass") ? tr("NET BYP") : tr("NET —"));
    setTone(m_netTile, net == QLatin1String("bypass") ? QStringLiteral("warn") : QString());
    m_stickyTile->setText(!s.contains("stickyTune") ? tr("STICKY —")
        : s.value("stickyTune").toBool()               ? tr("STICKY ON")
                                                       : tr("STICKY OFF"));
    const QJsonObject lastTune = s.value("lastTune").toObject();
    if (tuning) {
        m_tuneTile->setText(tr("TUNING"));
        setTone(m_tuneTile, QStringLiteral("busy"));
    } else if (lastTune.isEmpty()) {
        m_tuneTile->setText(tr("TUNE —"));
        setTone(m_tuneTile, QString());
    } else {
        const QString result = lastTune.value("result").toString();
        const bool finished = result == QLatin1String("finished");
        m_tuneTile->setText(finished && lastTune.contains("swr")
            ? tr("TUNE %1").arg(lastTune.value("swr").toDouble(), 0, 'f', 1)
            : finished ? tr("TUNE OK") : result.startsWith(QLatin1String("failed")) ? tr("TUNE FAIL") : tr("TUNE INT"));
        m_tuneTile->setToolTip(tr("Last tune: %1, %2 s").arg(result).arg(lastTune.value("durationMs").toDouble() / 1000.0, 0, 'f', 1));
        setTone(m_tuneTile, finished ? QStringLiteral("good") : QStringLiteral("bad"));
    }

    // L / C values, with the step counts in the tooltips
    m_lValue->setText(lc.contains("lUh") ? QString::fromUtf8("L %1 \xc2\xb5H").arg(lc.value("lUh").toDouble(), 0, 'f', 2)
                                         : QStringLiteral("L —"));
    m_cValue->setText(lc.contains("cPf") ? QStringLiteral("C %1 pF").arg(lc.value("cPf").toInt()) : QStringLiteral("C —"));
    m_lValue->setToolTip(lc.contains("lSteps") ? tr("L: %1 steps of 0.095 uH").arg(lc.value("lSteps").toInt()) : QString());
    m_cValue->setToolTip(lc.contains("cSteps") ? tr("C: %1 steps of 15.5 pF").arg(lc.value("cSteps").toInt()) : QString());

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

    enableWithReason(m_lDown, ctl, tr("L down one step (0.095 uH), with or without RF; on the air only at 20 W or less."));
    enableWithReason(m_lUp, ctl, tr("L up one step (0.095 uH), with or without RF; on the air only at 20 W or less."));
    enableWithReason(m_cDown, ctl, tr("C down one step (15.5 pF), with or without RF; on the air only at 20 W or less."));
    enableWithReason(m_cUp, ctl, tr("C up one step (15.5 pF), with or without RF; on the air only at 20 W or less."));
    enableWithReason(m_ant1, rx, tr("Select antenna 1. Receive only."));
    enableWithReason(m_ant2, rx, tr("Select antenna 2. Receive only."));
    m_ant1->setChecked(ant == 1);
    m_ant2->setChecked(ant == 2);
    const bool relayKnown = lc.contains("ampRelay");
    m_ampRelay->setChecked(relayKnown && lc.value("ampRelay").toBool());
    m_ampRelay->setText(relayKnown ? (lc.value("ampRelay").toBool() ? tr("AMP ON") : tr("AMP OFF")) : tr("AMP —"));
    enableWithReason(m_ampRelay, rx, tr("The tuner's amplifier relay. Receive only."));
    const QString mode = lc.value("mode").toString();
    m_mode->setText(mode == QLatin1String("semi") ? tr("SEMI") : mode == QLatin1String("auto") ? tr("AUTO") : tr("MODE —"));
    enableWithReason(m_mode, rx, tr("Switch between AUTO and SEMI tuning. Receive only."));
    enableWithReason(m_store, ctl, tr("Store L and C in the tuner's memory for this frequency."));

    // Capacitor side: shown on its key; a press toggles it (04 00). Receive only.
    const QString side = lc.value("cSide").toString();
    m_cSide->setText(side == QLatin1String("antenna") ? tr("C ANT") : side == QLatin1String("transmitter") ? tr("C TX") : tr("C —"));
    enableWithReason(m_cSide, !rx.isEmpty() ? rx : side.isEmpty() ? refusalText(QStringLiteral("lcunknown")) : QString(),
        tr("The capacitor bank's side: transmitter (C TX) or antenna (C ANT). Press to switch. Receive only."));

    // BYPASS / RESTORE: one key, receive only. Bypassed = C and L both read 0.
    const bool lcKnown = lc.contains("cPf") && lc.contains("lUh");
    const bool bypassed = lcKnown && lc.value("cPf").toInt() == 0 && lc.value("lUh").toDouble() == 0.0;
    const QJsonObject saved = s.value("saved").toObject();
    const QString savedText = saved.isEmpty() ? QString()
        : QString::fromUtf8("C %1 pF (%2 steps) \xc2\xb7 L %3 \xc2\xb5H (%4 steps) \xc2\xb7 %5 side")
              .arg(saved.value("cPf").toInt()).arg(saved.value("cSteps").toInt())
              .arg(saved.value("lUh").toDouble(), 0, 'f', 2).arg(saved.value("lSteps").toInt())
              .arg(saved.value("cSide").toString() == QLatin1String("antenna") ? tr("antenna") : tr("transmitter"));
    m_bypassRestore->setProperty("restore", bypassed);
    m_bypassRestore->setText(bypassed ? QStringLiteral("RESTORE") : QStringLiteral("BYPASS"));
    m_bypassRestore->setAccessibleName(bypassed ? tr("Restore the saved match") : tr("Bypass the tuner"));
    if (bypassed) {
        enableWithReason(m_bypassRestore, !rx.isEmpty() ? rx : saved.isEmpty() ? refusalText(QStringLiteral("nosaved")) : QString(),
            tr("Put the saved match back from bypass: C and L stepped up from 0, and the capacitor side. Receive only.")
                + (savedText.isEmpty() ? QString() : QStringLiteral("\n") + tr("Saved: %1").arg(savedText)));
    } else {
        enableWithReason(m_bypassRestore, !rx.isEmpty() ? rx : !lcKnown ? refusalText(QStringLiteral("lcunknown")) : QString(),
            tr("Save the match in use (C, L and capacitor side), then bypass the tuner (C 0, L 0). Receive only."));
    }
    if (saved.isEmpty()) {
        m_saved->setText(tr("Saved match: none"));
    } else {
        m_saved->setText(QString::fromUtf8("Saved match: C %1 pF \xc2\xb7 L %2 \xc2\xb5H \xc2\xb7 %3 side")
                             .arg(saved.value("cPf").toInt())
                             .arg(saved.value("lUh").toDouble(), 0, 'f', 2)
                             .arg(saved.value("cSide").toString() == QLatin1String("antenna") ? tr("ANT") : tr("TX")));
    }
    QString tuneWhy = common;
    if (tuneWhy.isEmpty() && !s.value("tuneAllowed").toBool()) {
        tuneWhy = refusalText(QStringLiteral("disabled"));
    } else if (tuneWhy.isEmpty() && !awake) {
        tuneWhy = refusalText(QStringLiteral("norf"));
    }
    enableWithReason(m_tune, tuneWhy, tr("Ask the tuner to tune. Needs RF on the line; nothing here keys the radio."));

    const QJsonObject cmd = s.value("lastCommand").toObject();
    if (cmd.isEmpty()) {
        m_lastCommand->setText(s.contains("error") ? s.value("error").toString() : QString());
        setTone(m_lastCommand, s.contains("error") ? QStringLiteral("bad") : QString());
    } else {
        m_lastCommand->setText(QStringLiteral("%1: %2").arg(cmd.value("what").toString(), cmd.value("result").toString()));
        setTone(m_lastCommand, cmd.value("ok").toBool() ? QStringLiteral("good") : QStringLiteral("bad"));
    }
}

}  // namespace AetherSDR
