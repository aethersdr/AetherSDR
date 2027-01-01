#include "Lp500MeterApplet.h"

#include "AmpAppletStyles.h"
#include "HGauge.h"
#include "core/ThemeManager.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

constexpr const char* kValueStyle =
    "QLabel { color: {{color.text.primary}}; font-size: 11px; font-weight: bold; }";
constexpr const char* kValueDimStyle =
    "QLabel { color: {{color.text.disabled}}; font-size: 11px; font-weight: bold; }";
constexpr const char* kValueWarnStyle =
    "QLabel { color: {{color.accent.warning}}; font-size: 11px; font-weight: bold; }";
constexpr const char* kInfoStyle =
    "QLabel { color: {{color.text.secondary}}; font-size: 10px; }";
constexpr const char* kInfoDimStyle =
    "QLabel { color: {{color.text.disabled}}; font-size: 10px; }";

// The pills carry 9 px text, so each needs 4.5:1 in both bundled themes. LIVE
// and NO DATA draw the toggle tokens (#7939). OFFLINE is the link state, not a
// disabled control, so it draws the primary text colour (#7955).
constexpr const char* kPillFlowing =
    "QLabel { background: {{color.tile.good|color.toggle.success.background.checked}}; "
    "color: {{color.tile.goodInk|color.toggle.success.foreground.checked}}; "
    "border: 1px solid {{color.tile.goodEdge|color.toggle.success.border.checked}}; border-radius: 3px; font-size: 9px; "
    "font-weight: bold; padding: 2px 6px; }";
constexpr const char* kPillStalled =
    "QLabel { background: {{color.tile.warn|color.toggle.warning.background.checked}}; "
    "color: {{color.tile.warnInk|color.toggle.warning.foreground.checked}}; "
    "border: 1px solid {{color.tile.warnEdge|color.toggle.warning.border.checked}}; border-radius: 3px; font-size: 9px; "
    "font-weight: bold; padding: 2px 6px; }";
constexpr const char* kPillOffline =
    "QLabel { background: {{color.tile.key|color.background.2}}; color: {{color.tile.keyInk|color.text.primary}}; "
    "border: 1px solid {{color.tile.keyEdge|color.border.subtle}}; border-radius: 3px; font-size: 9px; "
    "font-weight: bold; padding: 2px 6px; }";

// Same SWR axis as LpMeterApplet: amber from 2.0, red from 3.0.
constexpr float kSwrMin = 1.0f;
constexpr float kSwrMax = 3.0f;
constexpr float kSwrAmber = 2.0f;
constexpr float kSwrRed = 3.0f;

// The power axis is the range the meter itself is using, before any reading.
constexpr int kInitialFullScaleW = 100;

QVector<HGauge::Tick> powerTicks(int fullScaleW)
{
    const bool kw = fullScaleW >= 1000;
    QVector<HGauge::Tick> ticks;
    for (const float frac : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        const float v = static_cast<float>(fullScaleW) * frac;
        ticks.append({v, kw ? QString::number(v / 1000.0f, 'g', 3) : QString::number(v, 'g', 4)});
    }
    return ticks;
}

QVector<HGauge::Tick> swrTicks()
{
    return {{1.0f, QStringLiteral("1")}, {1.5f, QStringLiteral("1.5")},
            {2.0f, QStringLiteral("2")}, {2.5f, QStringLiteral("2.5")},
            {3.0f, QStringLiteral("3")}};
}

QString wattsText(double w)
{
    if (w >= 1000.0) {
        return QStringLiteral("%1 kW").arg(w / 1000.0, 0, 'f', 2);
    }
    return QStringLiteral("%1 W").arg(w, 0, 'f', w >= 100.0 ? 0 : 1);
}

bool isPeakHold(const Lp500::Reading& r)
{
    return r.mode == static_cast<int>(Lp500::DisplayMode::PeakHold);
}

// In Peak Hold the marker shows the meter's latched peak, so the applet reads
// what the meter's own display holds; in the other modes it shows live peak.
double markerWatts(const Lp500::Reading& r)
{
    return isPeakHold(r) ? std::max(r.heldW, r.peakW) : r.peakW;
}

QLabel* makeValueLabel(const QString& text, QWidget* parent)
{
    auto* lbl = new QLabel(text, parent);
    lbl->setFixedWidth(52);
    lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    ThemeManager::instance().applyStyleSheet(lbl, kValueStyle);
    return lbl;
}

QLabel* makeInfoLabel(QWidget* parent)
{
    auto* lbl = new QLabel(parent);
    ThemeManager::instance().applyStyleSheet(lbl, kInfoStyle);
    return lbl;
}

// Caption, number, bar: the AVG, PK and SWR rows share one shape. The caption
// is returned so refreshLabels() can dim it with the rest of the row.
QHBoxLayout* makeGaugeRow(const QString& caption, QLabel* value, HGauge* gauge, QLabel** capOut)
{
    auto* cap = new QLabel(caption, value->parentWidget());
    cap->setFixedWidth(24);
    ThemeManager::instance().applyStyleSheet(cap, kInfoStyle);
    *capOut = cap;
    auto* row = new QHBoxLayout;
    row->setSpacing(4);
    row->addWidget(cap);
    row->addWidget(value);
    row->addWidget(gauge, 1);
    return row;
}

QPushButton* makeStepButton(const QString& text, QWidget* parent)
{
    auto* btn = new QPushButton(text, parent);
    btn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    ThemeManager::instance().applyStyleSheet(btn,
        ampNeutralBtnStyle() + QStringLiteral("QPushButton:disabled { background: {{color.tile.clear|color.background.2}}; "
                                               "border-color: {{color.tile.line|color.background.2}}; color: {{color.tile.off|color.text.disabled}}; }"));
    return btn;
}

}  // namespace

Lp500MeterApplet::Lp500MeterApplet(QWidget* parent)
    : QWidget(parent)
{
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(6, 4, 6, 6);
    vbox->setSpacing(4);

    auto* header = new QHBoxLayout;
    header->setSpacing(6);
    m_statusPill = new QLabel(tr("OFFLINE"), this);
    header->addWidget(m_statusPill);
    m_sourceLabel = new QLabel(QStringLiteral("—"), this);
    m_sourceLabel->setTextFormat(Qt::PlainText);
    ThemeManager::instance().applyStyleSheet(m_sourceLabel, kInfoStyle);
    header->addWidget(m_sourceLabel);
    header->addStretch(1);
    vbox->addLayout(header);

    m_fullScaleW = kInitialFullScaleW;

    m_pwrValue = makeValueLabel(QStringLiteral("—"), this);
    m_pwrGauge = new HGauge(0.0f, kInitialFullScaleW, kInitialFullScaleW, "", "",
                            powerTicks(kInitialFullScaleW), this);
    m_pwrGauge->setAccessibleName(tr("Average power"));
    vbox->addLayout(makeGaugeRow(tr("AVG"), m_pwrValue, m_pwrGauge, &m_avgCaption));

    m_peakValue = makeValueLabel(QStringLiteral("—"), this);
    m_peakGauge = new HGauge(0.0f, kInitialFullScaleW, kInitialFullScaleW, "", "",
                             powerTicks(kInitialFullScaleW), this);
    m_peakGauge->setAccessibleName(tr("Peak power"));
    vbox->addLayout(makeGaugeRow(tr("PK"), m_peakValue, m_peakGauge, &m_peakCaption));

    m_swrValue = makeValueLabel(QStringLiteral("—"), this);
    m_swrGauge = new HGauge(kSwrMin, kSwrMax, kSwrRed, "", "", swrTicks(), this, kSwrAmber);
    m_swrGauge->setAccessibleName(tr("Standing wave ratio"));
    vbox->addLayout(makeGaugeRow(tr("SWR"), m_swrValue, m_swrGauge, &m_swrCaption));

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(2);
    m_modeLabel = makeInfoLabel(this);
    m_peakLabel = makeInfoLabel(this);
    m_rangeLabel = makeInfoLabel(this);
    m_channelLabel = makeInfoLabel(this);
    grid->addWidget(m_modeLabel, 0, 0);
    grid->addWidget(m_peakLabel, 0, 1);
    grid->addWidget(m_rangeLabel, 1, 0);
    grid->addWidget(m_channelLabel, 1, 1);
    for (int c = 0; c < 2; ++c) {
        grid->setColumnStretch(c, 1);
    }
    vbox->addLayout(grid);

    // Each press sends one step to the meter; the labels follow its next report.
    auto* btnRow = new QHBoxLayout;
    btnRow->setSpacing(6);
    btnRow->addStretch();
    m_channelBtn = makeStepButton(tr("CH ▸"), this);
    m_channelBtn->setAccessibleName(tr("Next coupler channel"));
    connect(m_channelBtn, &QPushButton::clicked, this, &Lp500MeterApplet::stepChannelRequested);
    btnRow->addWidget(m_channelBtn);
    m_rangeBtn = makeStepButton(tr("RANGE ▸"), this);
    m_rangeBtn->setAccessibleName(tr("Next power range"));
    connect(m_rangeBtn, &QPushButton::clicked, this, &Lp500MeterApplet::stepRangeRequested);
    btnRow->addWidget(m_rangeBtn);
    vbox->addLayout(btnRow);

    m_labelTimer = new QTimer(this);
    m_labelTimer->setInterval(100);
    connect(m_labelTimer, &QTimer::timeout, this, [this]() {
        if (!m_labelsDirty) {
            return;
        }
        m_labelsDirty = false;
        refreshLabels();
    });
    m_labelTimer->start();

    refreshStatusPill();
    refreshControls();
    refreshLabels();
}

void Lp500MeterApplet::setReading(const Lp500::Reading& reading)
{
    m_reading = reading;
    m_hasReading = true;
    applyFullScale(reading.fullScaleW);
    m_pwrGauge->setValue(static_cast<float>(reading.avgW));
    m_pwrGauge->setExternalPeak(static_cast<float>(markerWatts(reading)));
    m_peakGauge->setValue(static_cast<float>(markerWatts(reading)));
    // The gauge clamps; the readout keeps the true value.
    m_swrGauge->setValue(static_cast<float>(std::clamp<double>(reading.swr, kSwrMin, kSwrMax)));
    m_labelsDirty = true;
}

void Lp500MeterApplet::applyFullScale(int watts)
{
    if (watts <= 0 || watts == m_fullScaleW) {
        return;
    }
    m_fullScaleW = watts;
    const float fs = static_cast<float>(watts);
    m_pwrGauge->setRange(0.0f, fs, fs, powerTicks(watts));
    m_peakGauge->setRange(0.0f, fs, fs, powerTicks(watts));
}

void Lp500MeterApplet::setSource(const QString& text)
{
    m_sourceLabel->setText(text);
}

void Lp500MeterApplet::setConnected(bool connected)
{
    if (m_connected == connected) {
        return;
    }
    m_connected = connected;
    if (!connected) {
        m_reading = Lp500::Reading{};
        m_hasReading = false;
        m_dataFlowing = false;
        m_pwrGauge->setValueImmediate(0.0f);
        m_pwrGauge->setExternalPeak(0.0f);
        m_peakGauge->setValueImmediate(0.0f);
        m_swrGauge->setValueImmediate(kSwrMin);
    }
    refreshStatusPill();
    refreshControls();
    refreshLabels();
}

void Lp500MeterApplet::setDataFlowing(bool flowing)
{
    if (m_dataFlowing == flowing) {
        return;
    }
    m_dataFlowing = flowing;
    refreshStatusPill();
    refreshControls();
    refreshLabels();
}

void Lp500MeterApplet::refreshStatusPill()
{
    auto& tm = ThemeManager::instance();
    QString tip;
    if (!m_connected) {
        m_statusPill->setText(tr("OFFLINE"));
        tm.applyStyleSheet(m_statusPill, kPillOffline);
        tip = tr("Not connected.");
    } else if (!m_dataFlowing) {
        m_statusPill->setText(tr("NO DATA"));
        tm.applyStyleSheet(m_statusPill, kPillStalled);
        tip = tr("The meter is open on USB but is not returning readings.");
    } else {
        m_statusPill->setText(tr("LIVE"));
        tm.applyStyleSheet(m_statusPill, kPillFlowing);
        tip = tr("Reading the meter over USB.");
    }
    m_statusPill->setToolTip(tip);
    m_statusPill->setAccessibleName(m_statusPill->text());
    m_statusPill->setAccessibleDescription(tip);
}

void Lp500MeterApplet::refreshControls()
{
    const bool live = m_connected && m_dataFlowing;
    const QString why = live ? QString() : tr("Available while the meter is sending readings.");
    for (QPushButton* btn : {m_channelBtn, m_rangeBtn}) {
        btn->setEnabled(live);
        btn->setAccessibleDescription(why);
    }
    m_channelBtn->setToolTip(live ? tr("Step the meter to its next coupler channel.") : why);
    m_rangeBtn->setToolTip(live ? tr("Step the meter to its next power range.") : why);
}

void Lp500MeterApplet::refreshLabels()
{
    const Lp500::Reading& r = m_reading;
    const bool live = m_connected && m_dataFlowing;
    auto& tm = ThemeManager::instance();

    m_pwrValue->setText(wattsText(r.avgW));
    m_pwrGauge->setAccessibleDescription(tr("%1 average, %2 peak, of %3 full scale")
        .arg(wattsText(r.avgW), wattsText(markerWatts(r)), Lp500::wattsLabel(m_fullScaleW)));
    m_peakValue->setText(wattsText(markerWatts(r)));
    // A default Reading has mode 0 (Peak Hold), so "held" waits for a real one.
    m_peakGauge->setAccessibleDescription(m_hasReading && isPeakHold(r)
        ? tr("%1 held peak, of %2 full scale")
              .arg(wattsText(markerWatts(r)), Lp500::wattsLabel(m_fullScaleW))
        : tr("%1 peak, of %2 full scale")
              .arg(wattsText(markerWatts(r)), Lp500::wattsLabel(m_fullScaleW)));
    m_swrValue->setText(QStringLiteral("%1").arg(r.swr, 0, 'f', 2));
    m_swrGauge->setAccessibleDescription(tr("SWR %1 to 1").arg(r.swr, 0, 'f', 2));

    m_modeLabel->setText(tr("Mode %1").arg(Lp500::modeName(r.mode)));
    m_peakLabel->setText(isPeakHold(r)
        ? tr("Hold %1").arg(wattsText(markerWatts(r)))
        : tr("Peak %1").arg(wattsText(r.peakW)));
    m_rangeLabel->setText(r.range == Lp500::kRangeAuto
        ? tr("Range Auto (%1)").arg(Lp500::wattsLabel(m_fullScaleW))
        : tr("Range %1").arg(Lp500::rangeName(r.range)));
    m_channelLabel->setText(tr("Ch %1").arg(Lp500::channelName(r.channel)));

    for (QLabel* l : {m_modeLabel, m_peakLabel, m_rangeLabel, m_channelLabel}) {
        l->setAccessibleName(l->text());
        tm.applyStyleSheet(l, live ? kInfoStyle : kInfoDimStyle);
    }
    for (QLabel* l : {m_avgCaption, m_peakCaption, m_swrCaption}) {
        tm.applyStyleSheet(l, live ? kInfoStyle : kInfoDimStyle);
    }
    // Over full scale: the bar is pinned, so the number carries the warning.
    const bool over = live && r.avgW > m_fullScaleW;
    const bool peakOver = live && markerWatts(r) > m_fullScaleW;
    tm.applyStyleSheet(m_pwrValue, over ? kValueWarnStyle : (live ? kValueStyle : kValueDimStyle));
    tm.applyStyleSheet(m_peakValue, peakOver ? kValueWarnStyle : (live ? kValueStyle : kValueDimStyle));
    tm.applyStyleSheet(m_swrValue, live ? kValueStyle : kValueDimStyle);
}

}  // namespace AetherSDR
