#include "Mfj998Applet.h"
#include "HGauge.h"
#include "core/ThemeManager.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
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

    // Tiles: ANT / NET / MATCH / TUNE
    m_antTile = makeTile(tr("Antenna"), this);
    m_netTile = makeTile(tr("Matching network"), this);
    m_matchTile = makeTile(tr("Match"), this);
    m_tuneTile = makeTile(tr("Last tune"), this);
    auto* tiles = new QHBoxLayout;
    for (QLabel* t : {m_antTile, m_netTile, m_matchTile, m_tuneTile}) {
        tiles->addWidget(t, 1);
    }
    vbox->addLayout(tiles);

    // L and C: tap the value to type one, arrows to step
    auto* lc = new QGridLayout;
    lc->setHorizontalSpacing(3);
    m_lDown = makeKey(QString::fromUtf8("L\xe2\x96\xbc"), tr("Inductance down one step"), this);
    m_lBtn = makeKey(QStringLiteral("L —"), tr("Inductance, press to type a value"), this);
    m_lUp = makeKey(QString::fromUtf8("L\xe2\x96\xb2"), tr("Inductance up one step"), this);
    m_cDown = makeKey(QString::fromUtf8("C\xe2\x96\xbc"), tr("Capacitance down one step"), this);
    m_cBtn = makeKey(QStringLiteral("C —"), tr("Capacitance, press to type a value"), this);
    m_cUp = makeKey(QString::fromUtf8("C\xe2\x96\xb2"), tr("Capacitance up one step"), this);
    lc->addWidget(m_lDown, 0, 0);
    lc->addWidget(m_lBtn, 0, 1);
    lc->addWidget(m_lUp, 0, 2);
    lc->addWidget(m_cDown, 1, 0);
    lc->addWidget(m_cBtn, 1, 1);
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
    m_store = makeKey(QStringLiteral("STORE"), tr("Store L and C for this frequency"), this);
    m_bypass = makeKey(QStringLiteral("BYPASS"), tr("Bypass or restore the matching network"), this);
    m_tune = makeKey(QStringLiteral("TUNE"), tr("Ask the tuner to tune"), this);
    auto* keys2 = new QHBoxLayout;
    for (QPushButton* b : {m_store, m_bypass, m_tune}) {
        keys2->addWidget(b);
    }
    vbox->addLayout(keys2);

    // Power telemetry and DIAG
    auto* telLabel = new QLabel(tr("TEL"), this);
    theme.applyStyleSheet(telLabel, "QLabel { color: {{color.text.label}}; font-size: 9px; font-weight: bold; }");
    m_telA = makeKey(QStringLiteral("A 200ms"), tr("Power telemetry A, 200 ms"), this);
    m_telB = makeKey(QStringLiteral("B 100ms"), tr("Power telemetry B, 100 ms"), this);
    m_telC = makeKey(QStringLiteral("C 500ms"), tr("Power telemetry C, 500 ms"), this);
    m_diag = makeKey(QStringLiteral("DIAG"), tr("Diagnostic logging of raw readings"), this);
    for (QPushButton* b : {m_telA, m_telB, m_telC, m_diag}) {
        b->setCheckable(true);
    }
    auto* keys3 = new QHBoxLayout;
    keys3->addWidget(telLabel);
    for (QPushButton* b : {m_telA, m_telB, m_telC, m_diag}) {
        keys3->addWidget(b);
    }
    vbox->addLayout(keys3);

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
    connect(m_lBtn, &QPushButton::clicked, this, [this]() { askValue(true); });
    connect(m_cBtn, &QPushButton::clicked, this, [this]() { askValue(false); });
    connect(m_cUp, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("cUp"), 0); });
    connect(m_cDown, &QPushButton::clicked, this, [this]() { emit controlRequested(QStringLiteral("cDown"), 0); });
    // L has no step command: one 0.095 uH step either way, as set L.
    auto stepL = [this](int dir) {
        const double l = m_snap.value("lc").toObject().value("lUh").toDouble(-1);
        if (l < 0) {
            showRefusal(QStringLiteral("lcunknown"));
            return;
        }
        const int steps = std::max(0, int(l * 100.0 / 9.5 + 0.5) + dir);
        emit controlRequested(QStringLiteral("setL"), int(steps * 9.5) / 100.0);
    };
    connect(m_lUp, &QPushButton::clicked, this, [stepL]() { stepL(1); });
    connect(m_lDown, &QPushButton::clicked, this, [stepL]() { stepL(-1); });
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
    connect(m_bypass, &QPushButton::clicked, this, [this]() {
        emit bypassRequested(!m_snap.contains(QStringLiteral("bypassSaved")));
    });
    connect(m_telA, &QPushButton::clicked, this, [this]() { emit telemetryRequested(0x0002); refresh(); });
    connect(m_telB, &QPushButton::clicked, this, [this]() { emit telemetryRequested(0x1001); refresh(); });
    connect(m_telC, &QPushButton::clicked, this, [this]() { emit telemetryRequested(0x3005); refresh(); });
    connect(m_diag, &QPushButton::toggled, this, &Mfj998Applet::diagnosticToggled);

    m_clock.start();
    m_meterTimer.setInterval(50);
    connect(&m_meterTimer, &QTimer::timeout, this, &Mfj998Applet::tickMeter);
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
        return tr("Power on the line is not known: turn on power telemetry (A, B or C).");
    }
    if (reason == QLatin1String("busy")) {
        return tr("Another tuner command is in progress.");
    }
    if (reason == QLatin1String("range")) {
        return tr("That value is out of range.");
    }
    if (reason == QLatin1String("lcunknown")) {
        return tr("L and C have not been read yet.");
    }
    if (reason == QLatin1String("nosaved")) {
        return tr("There is no saved L and C to restore.");
    }
    if (reason == QLatin1String("norf")) {
        return tr("TUNE needs RF on the line: key a low-power carrier first.");
    }
    if (reason == QLatin1String("untested")) {
        return tr("Only telemetry settings A, B and C are allowed.");
    }
    return reason;
}

void Mfj998Applet::showRefusal(const QString& reason)
{
    m_refusal->setText(refusalText(reason));
    m_refusalTimer.start();
}

void Mfj998Applet::askValue(bool inductance)
{
    const QJsonObject lc = m_snap.value("lc").toObject();
    bool ok = false;
    double v = 0;
    if (inductance) {
        v = QInputDialog::getDouble(this, tr("MFJ-998 inductance"), tr("L in uH (0.095 uH steps):"),
                                    lc.value("lUh").toDouble(0), 0.0, 24.22, 2, &ok);
    } else {
        v = QInputDialog::getInt(this, tr("MFJ-998 capacitance"), tr("C in pF:"),
                                 lc.value("cPf").toInt(0), 0, 3999, 1, &ok);
    }
    if (ok) {
        emit controlRequested(inductance ? QStringLiteral("setL") : QStringLiteral("setC"), v);
    }
}

void Mfj998Applet::setSnapshot(const QJsonObject& snapshot)
{
    m_snap = snapshot;
    const bool keyed = snapshot.value("awake").toBool() || snapshot.value("rfHeld").toBool();
    if (keyed && !m_meterTimer.isActive()) {
        m_peakW = 0;
        m_holdUntilMs = 0;
        m_lastTickMs = m_clock.elapsed();
        m_meterTimer.start();
    }
    tickMeter();
    refresh();
}

void Mfj998Applet::tickMeter()
{
    const qint64 now = m_clock.elapsed();
    const bool keyed = m_snap.value("awake").toBool() || m_snap.value("rfHeld").toBool();
    const QJsonObject live = m_snap.value("live").toObject();
    if (keyed) {
        const double w = live.value("noValue").toBool() ? 0.0 : std::max(0.0, live.value("watts").toDouble(0));
        if (w >= m_peakW) {
            m_peakW = w;
            m_holdUntilMs = now + kHoldMs;
        } else if (now > m_holdUntilMs) {
            const double dt = double(now - m_lastTickMs);
            m_peakW = std::max(w, m_peakW * std::exp(-dt / kFallMs));
        }
        m_lastTickMs = now;
        m_pwrName->setText(QStringLiteral("PWR"));
        m_pwrGauge->setValueImmediate(float(m_peakW));
        const QJsonObject over = m_snap.value("over").toObject();
        m_pwrSub->setText(over.isEmpty() ? QString()
            : tr("sampled peak %1 W  avg %2 W").arg(over.value("max").toDouble(), 0, 'f', 0)
                                               .arg(over.value("avg").toDouble(), 0, 'f', 0));
        return;
    }
    m_meterTimer.stop();
    // After unkey: the over's highest reading (S.PK), with its average.
    const QJsonObject done = m_snap.value("overDone").toObject();
    m_pwrName->setText(done.isEmpty() ? QStringLiteral("PWR") : QStringLiteral("S.PK"));
    m_pwrGauge->setValueImmediate(float(done.value("max").toDouble(0)));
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
    m_swrGauge->setValueImmediate(swrGaugePosition(swr));
    m_swrGauge->setAccessibleReadout(swr > 0 ? QStringLiteral("%1:1").arg(swr, 0, 'f', 2) : QStringLiteral("—"));

    // Tiles
    const int ant = s.value("antenna").toInt(0);
    m_antTile->setText(ant ? QStringLiteral("ANT %1").arg(ant) : QStringLiteral("ANT —"));
    const QString net = s.value("network").toString();
    m_netTile->setText(net == QLatin1String("in") ? tr("NET IN") : net == QLatin1String("bypass") ? tr("NET BYP") : tr("NET —"));
    setTone(m_netTile, net == QLatin1String("bypass") ? QStringLiteral("warn") : QString());
    if (s.contains("swrOk")) {
        const bool ok = s.value("swrOk").toBool();
        m_matchTile->setText(ok ? tr("MATCH OK") : tr("MATCH HIGH"));
        setTone(m_matchTile, ok ? QStringLiteral("good") : QStringLiteral("bad"));
    } else {
        m_matchTile->setText(tr("MATCH —"));
        setTone(m_matchTile, QString());
    }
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

    // L / C values
    m_lBtn->setText(lc.contains("lUh") ? QString::fromUtf8("L %1 \xc2\xb5H").arg(lc.value("lUh").toDouble(), 0, 'f', 2)
                                       : QStringLiteral("L —"));
    m_cBtn->setText(lc.contains("cPf") ? QStringLiteral("C %1 pF").arg(lc.value("cPf").toInt()) : QStringLiteral("C —"));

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
    const QString lcKnown = lc.contains("lUh") && lc.contains("cPf") ? QString() : refusalText(QStringLiteral("lcunknown"));

    enableWithReason(m_lBtn, ctl, tr("Press to type a value. On the air only at 20 W or less."));
    enableWithReason(m_cBtn, ctl, tr("Press to type a value. On the air only at 20 W or less."));
    enableWithReason(m_lDown, !ctl.isEmpty() ? ctl : lcKnown, tr("L down one step (0.095 uH)."));
    enableWithReason(m_lUp, !ctl.isEmpty() ? ctl : lcKnown, tr("L up one step (0.095 uH)."));
    enableWithReason(m_cDown, ctl, tr("C down one step."));
    enableWithReason(m_cUp, ctl, tr("C up one step."));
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
    const bool saved = s.contains("bypassSaved");
    m_bypass->setText(saved ? tr("RESTORE") : tr("BYPASS"));
    enableWithReason(m_bypass, !rx.isEmpty() ? rx : (!saved ? lcKnown : QString()),
                     saved ? tr("Put the saved L and C back. Receive only.")
                           : tr("Set L 0 and C 0 (bypass), keeping L and C for RESTORE. Receive only. In AUTO the tuner may retune at the next key-down."));
    QString tuneWhy = common;
    if (tuneWhy.isEmpty() && !s.value("tuneAllowed").toBool()) {
        tuneWhy = refusalText(QStringLiteral("disabled"));
    } else if (tuneWhy.isEmpty() && !awake) {
        tuneWhy = refusalText(QStringLiteral("norf"));
    }
    enableWithReason(m_tune, tuneWhy, tr("Ask the tuner to tune. Needs RF on the line; nothing here keys the radio."));

    const QString target = s.value("telemetryTarget").toString();
    m_telA->setChecked(target == QLatin1String("0002"));
    m_telB->setChecked(target == QLatin1String("1001"));
    m_telC->setChecked(target == QLatin1String("3005"));
    for (QPushButton* b : {m_telA, m_telB, m_telC}) {
        enableWithReason(b, rx, tr("Power readings while keyed. Receive only."));
    }
    {
        const QSignalBlocker block(m_diag);
        m_diag->setChecked(s.value("diag").toBool());
    }
    enableWithReason(m_diag, connected ? QString() : refusalText(QStringLiteral("offline")),
                     tr("Log every raw power record (aether.mfj998)."));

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
