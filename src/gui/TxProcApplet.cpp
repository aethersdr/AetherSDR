#include "TxProcApplet.h"
#include "GuardedSlider.h"
#include "HGauge.h"
#include "Theme.h"
#include "core/AppSettings.h"
#include "core/ThemeManager.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/RadioCapabilities.h"

#include <QAccessible>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {
namespace {

using S = TxProcessingSettings;

// EqualizerModel's eight transmit bands (63 Hz .. 8 kHz).
constexpr double kEqBandHz[8] = {63.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0};

quint64 nextRequest()
{
    // GUI thread only. A range of its own, apart from other extension clients.
    static quint64 sequence = 0x5450000000000000ULL;   // "TP"
    return ++sequence;
}

QJsonObject preferences()
{
    return QJsonDocument::fromJson(AppSettings::instance()
        .value(QStringLiteral("TxProcApplet"), QString{}).toString().toUtf8()).object();
}

void secondary(QLabel* label)
{
    ThemeManager::instance().applyStyleSheet(label,
        "QLabel { color: {{color.text.secondary}}; font-size: 11px; }");
}

void announceName(QWidget* w, const QString& text)
{
    if (w->accessibleName() == text) { return; }
    w->setAccessibleName(text);
    QAccessibleEvent event(w, QAccessible::NameChanged);
    QAccessible::updateAccessibility(&event);
}

void announceDescription(QWidget* w, const QString& text)
{
    if (w->accessibleDescription() == text) { return; }
    w->setAccessibleDescription(text);
    QAccessibleEvent event(w, QAccessible::DescriptionChanged);
    QAccessible::updateAccessibility(&event);
}

// The radio's voice-stage gauges, in MeterModel::TxStageMeter order. The floor
// is also "no reading" (resetTxStageMeter()).
struct GaugeFace {
    float min, max, redStart;
    const char* label;
    const char* unit;
    const char* objectName;
    const char* accessibleName;
    const char* accessibleDescription;
};
constexpr GaugeFace kGaugeFaces[] = {
    {-40.0f, 0.0f, -1.0f, "Radio EQ", "dBFS", "txProcEqGauge", "Radio EQ level gauge",
     "Peak level after the radio's own transmit EQ, in dBFS"},
    {0.0f, 20.0f, 21.0f, "Radio Leveler", "dB", "txProcLevelerGauge", "Radio leveler gain gauge",
     "Gain the radio's own transmit leveler is applying, in dB"},
    {-20.0f, 20.0f, 0.0f, "Radio CFC", "dB", "txProcCfcGauge", "Radio CFC gauge",
     "The radio's CFC: loudest band relative to its limit, in dB; above 0 it compresses"},
};
static_assert(std::size(kGaugeFaces) == TxProcApplet::kTxStageGaugeCount,
              "one face per stage gauge");

QString formatHz(double hz)
{
    return hz >= 1000.0 ? QStringLiteral("%1 kHz").arg(hz / 1000.0, 0, 'g', 3)
                        : QStringLiteral("%1 Hz").arg(qRound(hz));
}

} // namespace

QString txFunctionOwnerWord(TxFunctionOwner owner)
{
    switch (owner) {
    case TxFunctionOwner::Radio:    return TxProcApplet::tr("Radio");
    case TxFunctionOwner::AetherTx: return TxProcApplet::tr("AetherTX");
    case TxFunctionOwner::Off:
    default:                        return TxProcApplet::tr("Off");
    }
}

// ---------------------------------------------------------------- curve

TxProcCfcCurve::TxProcCfcCurve(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("txProcCfcCurve"));
    setAccessibleName(tr("CFC compression curve"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(56);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            qOverload<>(&QWidget::update));
}

QString TxProcCfcCurve::describe(const std::vector<TxProcessingSettings::CfcPoint>& points)
{
    QStringList parts;
    for (const auto& p : points) {
        parts << tr("%1 %2 dB").arg(formatHz(p.hz)).arg(p.compressDb, 0, 'g', 3);
    }
    return parts.isEmpty() ? tr("No points") : parts.join(QStringLiteral(", "));
}

void TxProcCfcCurve::showCurve(const std::vector<TxProcessingSettings::CfcPoint>& points)
{
    m_points = points;
    announceDescription(this, describe(points));
    update();
}

void TxProcCfcCurve::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const ThemeManager& theme = ThemeManager::instance();
    const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
    p.setPen(theme.color(this, QStringLiteral("color.border.subtle")));
    p.setBrush(theme.color(this, QStringLiteral("color.background.1")));
    p.drawRoundedRect(r, 3, 3);
    if (m_points.empty()) { return; }
    // Log frequency 100 Hz .. 5 kHz, compression 0 .. 16 dB upwards.
    const double fLo = std::log10(100.0), fHi = std::log10(5000.0);
    const auto at = [&](const TxProcessingSettings::CfcPoint& pt) {
        const double fx = (std::log10(std::clamp(pt.hz, 100.0, 5000.0)) - fLo) / (fHi - fLo);
        const double fy = std::clamp(pt.compressDb, 0.0, S::kMaxCfcCompressDb) / S::kMaxCfcCompressDb;
        return QPointF(r.left() + 6 + fx * (r.width() - 12), r.bottom() - 6 - fy * (r.height() - 12));
    };
    QPainterPath path;
    path.moveTo(at(m_points.front()));
    for (std::size_t i = 1; i < m_points.size(); ++i) { path.lineTo(at(m_points[i])); }
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(theme.color(this, QStringLiteral("color.text.secondary")), 1.5));
    p.drawPath(path);
    p.setBrush(theme.color(this, QStringLiteral("color.text.secondary")));
    for (const auto& pt : m_points) { p.drawEllipse(at(pt), 2.5, 2.5); }
}

// ---------------------------------------------------------------- applet

TxProcApplet::TxProcApplet(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("TxProcApplet"));
    setAccessibleName(tr("TX proc"));
    setAccessibleDescription(tr("The Hermes-Lite 2's own transmit voice stages, in the order "
                                "the radio runs them"));
    theme::setContainer(this, QStringLiteral("applet/txproc"));
    m_eqWriteTimer.setSingleShot(true);
    m_eqWriteTimer.setInterval(kEqWriteCoalesceMs);
    connect(&m_eqWriteTimer, &QTimer::timeout, this, [this] {
        if (!m_eqBandsPending) { return; }
        writePendingEqBands();
        if (!m_eqBandsPending) { m_eqWriteTimer.start(); }
    });

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(3);

    const auto headRow = [&](QPushButton* toggle, QLabel* chip) {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        row->addWidget(toggle);
        row->addStretch(1);
        row->addWidget(chip);
        root->addLayout(row);
    };
    const auto addGauge = [&](int i) {
        const GaugeFace& f = kGaugeFaces[i];
        QVector<HGauge::Tick> ticks;
        for (int k = 0; k <= 4; ++k) {
            const float v = f.min + (f.max - f.min) * static_cast<float>(k) / 4.0f;
            ticks.append({v, QString::number(v, 'f', 0)});
        }
        auto* g = new HGauge(f.min, f.max, f.redStart, QString::fromLatin1(f.label),
                             QString::fromLatin1(f.unit), ticks, this);
        g->setObjectName(QString::fromLatin1(f.objectName));
        g->setValueImmediate(f.min);
        g->setAccessibleName(QString::fromLatin1(f.accessibleName));
        g->setAccessibleDescription(QString::fromUtf8(f.accessibleDescription));
        const QString unit = QString::fromLatin1(f.unit);
        g->setHoverValueFormatter([unit](float v) {
            return QStringLiteral("%1 %2").arg(QString::number(v, 'f', 1), unit);
        });
        g->setHoverValuePopupEnabled(true);
        g->setVisible(false);
        root->addWidget(g);
        m_gauges[i] = g;
    };
    const auto separator = [&] {
        auto* line = new QFrame(this);
        line->setFrameShape(QFrame::HLine);
        line->setFixedHeight(1);
        ThemeManager::instance().applyStyleSheet(line,
            "QFrame { background: {{color.border.subtle}}; border: none; }");
        root->addWidget(line);
    };

    // 1. Phase rotator: first, as WDSP runs it (TXA.c xtxa).
    m_rotator = makeToggle(tr("ROT"), QStringLiteral("txProcRotatorEnable"),
                           tr("Radio phase rotator"),
                           tr("All-pass filter that makes speech peaks more symmetric"));
    headRow(m_rotator, makeChip(TxVoiceFunction::PhaseRotator,
                                QStringLiteral("txProcRotatorOwner"), tr("Phase rotator")));
    m_rotatorCorner = makeSliderRow(root, tr("Corner"), QStringLiteral("txProcRotatorCorner"),
                                    tr("Phase rotator corner frequency"),
                                    tr("50 to 2000 Hz"),
                                    static_cast<int>(S::kMinCornerHz),
                                    static_cast<int>(S::kMaxCornerHz), &m_rotatorCornerValue);
    m_rotatorStages = makeSliderRow(root, tr("Stages"), QStringLiteral("txProcRotatorStages"),
                                    tr("Phase rotator stages"), tr("1 to 16"),
                                    S::kMinRotatorStages, S::kMaxRotatorStages,
                                    &m_rotatorStagesValue);
    separator();

    // 2. EQ: the bands are the EQ applet's; this row says who runs them.
    m_eq = makeToggle(tr("EQ"), QStringLiteral("txProcEqEnable"), tr("Radio equalizer"),
                      tr("The radio's own transmit EQ, with the EQ applet's TX bands"));
    headRow(m_eq, makeChip(TxVoiceFunction::Eq, QStringLiteral("txProcEqOwner"), tr("EQ")));
    {
        auto* row = new QHBoxLayout;
        row->setSpacing(4);
        m_eqNote = new QLabel(tr("Bands: the EQ applet's TX bands."), this);
        m_eqNote->setObjectName(QStringLiteral("txProcEqNote"));
        m_eqNote->setAccessibleName(m_eqNote->text());
        m_eqNote->setWordWrap(true);
        secondary(m_eqNote);
        row->addWidget(m_eqNote, 1);
        m_eqOpen = new QPushButton(tr("Open EQ"), this);
        m_eqOpen->setObjectName(QStringLiteral("txProcEqOpen"));
        m_eqOpen->setAccessibleName(tr("Open the EQ applet"));
        m_eqOpen->setAccessibleDescription(tr("The transmit EQ bands are set there, for the "
                                              "radio and for AetherTX alike"));
        m_eqOpen->setFixedHeight(20);
        ThemeManager::instance().applyStyleSheet(m_eqOpen,
            "QPushButton { background: {{color.tile.key|color.background.1}};"
            " border: 1px solid {{color.tile.keyEdge|color.border.subtle}}; border-radius: {{sizing.key.radius|3}}px; font-weight: {{style.keyWeight|400}};"
            " color: {{color.tile.keyInk|color.text.primary}}; font-size: 10px; padding: 1px 6px; }"
            "QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }");
        connect(m_eqOpen, &QPushButton::clicked, this, &TxProcApplet::openEqAppletRequested);
        row->addWidget(m_eqOpen);
        root->addLayout(row);
    }
    addGauge(0);
    separator();

    // 3. Leveler.
    m_leveler = makeToggle(tr("LVLR"), QStringLiteral("txProcLevelerEnable"),
                           tr("Radio leveler"), tr("Slow gain riding that evens out the voice level"));
    headRow(m_leveler, makeChip(TxVoiceFunction::Leveler, QStringLiteral("txProcLevelerOwner"),
                                tr("Leveler")));
    m_levelerMaxGain = makeSliderRow(root, tr("Max gain"), QStringLiteral("txProcLevelerMaxGain"),
                                     tr("Leveler maximum gain"), tr("0 to 20 dB"),
                                     0, static_cast<int>(S::kMaxLevelerGainDb),
                                     &m_levelerMaxGainValue);
    m_levelerDecay = makeSliderRow(root, tr("Decay"), QStringLiteral("txProcLevelerDecay"),
                                   tr("Leveler decay"), tr("1 to 5000 ms"),
                                   S::kMinLevelerDecayMs, S::kMaxLevelerDecayMs,
                                   &m_levelerDecayValue);
    m_levelerDecay->setPageStep(100);
    {
        QLabel* hangValue = nullptr;
        m_levelerHang = makeSliderRow(root, tr("Hang"), QStringLiteral("txProcLevelerHang"),
                                      tr("Leveler hang"),
                                      tr("Unavailable: not available in the radio leveler"),
                                      0, 1, &hangValue);
        hangValue->setText(QStringLiteral("—"));
        m_levelerHang->setEnabled(false);
        m_levelerHangReason = new QLabel(tr("Hang: not available in the radio leveler."), this);
        m_levelerHangReason->setObjectName(QStringLiteral("txProcLevelerHangReason"));
        m_levelerHangReason->setAccessibleName(m_levelerHangReason->text());
        m_levelerHangReason->setWordWrap(true);
        secondary(m_levelerHangReason);
        root->addWidget(m_levelerHangReason);
    }
    addGauge(1);
    separator();

    // 4. CFC.
    m_cfc = makeToggle(tr("CFC"), QStringLiteral("txProcCfcEnable"),
                       tr("Radio CFC"), tr("Continuous frequency compressor: compresses each "
                                           "frequency band on its own"));
    headRow(m_cfc, makeChip(TxVoiceFunction::Cfc, QStringLiteral("txProcCfcOwner"), tr("CFC")));
    m_cfcCurve = new TxProcCfcCurve(this);
    root->addWidget(m_cfcCurve);
    m_cfcCurveText = new QLabel(this);
    m_cfcCurveText->setObjectName(QStringLiteral("txProcCfcCurveText"));
    m_cfcCurveText->setTextFormat(Qt::PlainText);
    m_cfcCurveText->setWordWrap(true);
    secondary(m_cfcCurveText);
    root->addWidget(m_cfcCurveText);
    m_cfcPrecomp = makeSliderRow(root, tr("Pre-comp"), QStringLiteral("txProcCfcPrecomp"),
                                 tr("CFC pre-compression"), tr("0 to 16 dB"),
                                 0, static_cast<int>(S::kMaxCfcPrecompDb), &m_cfcPrecompValue);
    m_cfcDelay = new QLabel(tr("Adds about 75 ms (calculated): the CFC works on a "
                               "4096-sample window at 48 kHz."), this);
    m_cfcDelay->setObjectName(QStringLiteral("txProcCfcDelay"));
    m_cfcDelay->setAccessibleName(m_cfcDelay->text());
    m_cfcDelay->setWordWrap(true);
    secondary(m_cfcDelay);
    root->addWidget(m_cfcDelay);
    addGauge(2);
    separator();

    // 5. Compressor.
    m_comp = makeToggle(tr("COMP"), QStringLiteral("txProcCompEnable"),
                        tr("Radio compressor"), tr("The radio's own speech compressor"));
    headRow(m_comp, makeChip(TxVoiceFunction::Compressor, QStringLiteral("txProcCompOwner"),
                             tr("Compressor")));
    m_compLevel = makeSliderRow(root, tr("Level"), QStringLiteral("txProcCompLevel"),
                                tr("Radio compressor level"), tr("0 to 20 dB"),
                                0, static_cast<int>(S::kMaxCompressorGainDb), &m_compLevelValue);

    // 6. CESSB: dimmed, with the reason.
    m_cessb = makeToggle(tr("CESSB"), QStringLiteral("txProcCessbEnable"), tr("CESSB"),
                         tr("Unavailable: not offered yet. With the HL2's minimum-phase SSB "
                            "filter it changes nothing measurable."));
    m_cessb->setEnabled(false);
    headRow(m_cessb, makeChip(TxVoiceFunction::Cessb, QStringLiteral("txProcCessbOwner"),
                              tr("CESSB")));
    m_cessbReason = new QLabel(tr("CESSB: not offered yet. With the HL2's minimum-phase SSB "
                                  "filter it changes nothing measurable."), this);
    m_cessbReason->setObjectName(QStringLiteral("txProcCessbReason"));
    m_cessbReason->setAccessibleName(m_cessbReason->text());
    m_cessbReason->setWordWrap(true);
    secondary(m_cessbReason);
    root->addWidget(m_cessbReason);

    // 7. Why nothing can be changed now, or that a change waits for the next over.
    m_state = new QLabel(this);
    m_state->setObjectName(QStringLiteral("txProcState"));
    m_state->setTextFormat(Qt::PlainText);
    m_state->setWordWrap(true);
    root->addWidget(m_state);

    // 8. Settings drawer: where the settings live. No Save or Copy: the
    // document is written on every change, for this radio only.
    m_settingsToggle = new QPushButton(tr("▸ Settings"), this);
    m_settingsToggle->setObjectName(QStringLiteral("txProcSettingsToggle"));
    m_settingsToggle->setCheckable(true);
    m_settingsToggle->setAccessibleName(tr("TX processing settings"));
    ThemeManager::instance().applyStyleSheet(m_settingsToggle,
        "QPushButton { background: {{color.tile.key|color.background.1}};"
        " border: 1px solid {{color.tile.keyEdge|color.border.subtle}}; border-radius: {{sizing.key.radius|3}}px;"
        " color: {{color.tile.keyInk|color.text.primary}}; font-size: 10px; font-weight: bold; padding: 2px 4px; }"
        "QPushButton:hover { background: {{color.tile.keyHover|color.background.2}}; }");
    root->addWidget(m_settingsToggle);
    m_settingsDrawer = new QFrame(this);
    m_settingsDrawer->setObjectName(QStringLiteral("txProcSettingsDrawer"));
    {
        auto* drawer = new QVBoxLayout(m_settingsDrawer);
        drawer->setContentsMargins(5, 4, 5, 5);
        drawer->setSpacing(3);
        m_radioLabel = new QLabel(m_settingsDrawer);
        m_radioLabel->setObjectName(QStringLiteral("txProcRadio"));
        m_radioLabel->setTextFormat(Qt::PlainText);
        drawer->addWidget(m_radioLabel);
        m_storedLabel = new QLabel(m_settingsDrawer);
        m_storedLabel->setObjectName(QStringLiteral("txProcStored"));
        m_storedLabel->setTextFormat(Qt::PlainText);
        m_storedLabel->setWordWrap(true);
        secondary(m_storedLabel);
        drawer->addWidget(m_storedLabel);
    }
    root->addWidget(m_settingsDrawer);
    connect(m_settingsToggle, &QPushButton::toggled, this, &TxProcApplet::setSettingsExpanded);

    // ---- writes: one request per setting, never one per drag step ----
    const auto onToggle = [this](QPushButton* b, auto apply) {
        connect(b, &QPushButton::clicked, this, [this, b, apply](bool on) {
            TxProcessingSettings next = m_settings;
            apply(next, on);
            write(next);
            // The backend's answer decides what the button shows.
            const QSignalBlocker block(b);
            refresh();
        });
    };
    onToggle(m_rotator, [](S& n, bool on) { n.phaseRotator.wanted = on; });
    onToggle(m_eq, [this](S& n, bool on) {
        n.eq.wanted = on;
        if (on && m_eqBands) { n.eq.bands = radioEqBands(*m_eqBands); }
    });
    onToggle(m_leveler, [](S& n, bool on) { n.leveler.wanted = on; });
    onToggle(m_cfc, [](S& n, bool on) { n.cfc.wanted = on; });
    onToggle(m_comp, [](S& n, bool on) { n.compressor.wanted = on; });

    const auto onSlider = [this](QSlider* s, QLabel* value, auto text, auto apply) {
        connect(s, &QSlider::sliderMoved, this, [this, s, value, text](int v) {
            showSliderValue(s, value, text(v));
        });
        connect(s, &QSlider::valueChanged, this, [this, s, value, text, apply](int v) {
            showSliderValue(s, value, text(v));
            TxProcessingSettings next = m_settings;
            apply(next, v);
            write(next);
        });
    };
    const auto hz = [](int v) { return tr("%1 Hz").arg(v); };
    const auto db = [](int v) { return tr("%1 dB").arg(v); };
    const auto ms = [](int v) { return tr("%1 ms").arg(v); };
    const auto plain = [](int v) { return QString::number(v); };
    onSlider(m_rotatorCorner, m_rotatorCornerValue, hz,
             [](S& n, int v) { n.phaseRotator.cornerHz = v; });
    onSlider(m_rotatorStages, m_rotatorStagesValue, plain,
             [](S& n, int v) { n.phaseRotator.stages = v; });
    onSlider(m_levelerMaxGain, m_levelerMaxGainValue, db,
             [](S& n, int v) { n.leveler.maxGainDb = v; });
    onSlider(m_levelerDecay, m_levelerDecayValue, ms,
             [](S& n, int v) { n.leveler.decayMs = v; });
    onSlider(m_cfcPrecomp, m_cfcPrecompValue, db,
             [](S& n, int v) { n.cfc.precompDb = v; });
    onSlider(m_compLevel, m_compLevelValue, db,
             [](S& n, int v) { n.compressor.gainDb = v; });

    setSettingsExpanded(preferences().value(QStringLiteral("settingsExpanded")).toBool(false));
    recomputeOwners();
    refresh();
}

TxProcApplet::~TxProcApplet() = default;
QSize TxProcApplet::sizeHint() const { return {260, heightForWidth(260)}; }
QSize TxProcApplet::minimumSizeHint() const
{
    return {220, heightForWidth(std::max(width(), 220))};
}

int TxProcApplet::heightForWidth(int width) const
{
    return std::max(layout()->totalHeightForWidth(width), layout()->minimumSize().height());
}

void TxProcApplet::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    // A wrapped reason line grows as the tile narrows: keep the tile tall
    // enough to show all of it.
    const int needed = heightForWidth(width());
    if (minimumHeight() != needed) {
        setMinimumHeight(needed);
    }
}

QPushButton* TxProcApplet::makeToggle(const QString& text, const QString& objectName,
                                      const QString& accessibleName, const QString& description)
{
    auto* b = new QPushButton(text, this);
    b->setObjectName(objectName);
    b->setCheckable(true);
    b->setFixedHeight(22);
    b->setMinimumWidth(54);
    b->setAccessibleName(accessibleName);
    b->setAccessibleDescription(description);
    b->setProperty("baseDescription", description);
    applyToggleButtonStyle(b, ToggleTribe::Success);
    return b;
}

QLabel* TxProcApplet::makeChip(TxVoiceFunction f, const QString& objectName, const QString& stage)
{
    // A status, not a selector: the owner follows from what is switched on
    // where (TxProcessingPolicy.h). The word carries it, never the colour.
    auto* chip = new QLabel(this);
    chip->setObjectName(objectName);
    chip->setTextFormat(Qt::PlainText);
    chip->setAlignment(Qt::AlignCenter);
    chip->setProperty("stage", stage);
    ThemeManager::instance().applyStyleSheet(chip,
        "QLabel { color: {{color.text.primary}}; border: 1px solid {{color.border.strong}};"
        " border-radius: 9px; padding: 1px 8px; font-size: 10px; font-weight: bold; }");
    m_chips.append({chip, f});
    return chip;
}

QSlider* TxProcApplet::makeSliderRow(QVBoxLayout* into, const QString& label,
                                     const QString& objectName, const QString& accessibleName,
                                     const QString& description, int min, int max,
                                     QLabel** valueOut)
{
    auto* row = new QHBoxLayout;
    row->setSpacing(5);
    auto* name = new QLabel(label, this);
    name->setFixedWidth(58);
    secondary(name);
    row->addWidget(name);
    auto* slider = new GuardedSlider(Qt::Horizontal, this);
    slider->setObjectName(objectName);
    slider->setAccessibleName(accessibleName);
    slider->setAccessibleDescription(description);
    slider->setProperty("baseDescription", description);
    slider->setRange(min, max);
    slider->setSingleStep(1);
    slider->setPageStep(std::max(1, (max - min) / 10));
    slider->setTracking(false);
    applyPrimarySliderStyle(slider);
    name->setBuddy(slider);
    row->addWidget(slider, 1);
    auto* value = new QLabel(this);
    value->setMinimumWidth(52);
    value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    secondary(value);
    row->addWidget(value);
    into->addLayout(row);
    *valueOut = value;
    return slider;
}

void TxProcApplet::showSliderValue(QSlider* slider, QLabel* value, const QString& text)
{
    value->setText(text);
    QAccessibleValueChangeEvent event(slider, slider->value());
    QAccessible::updateAccessibility(&event);
}

bool TxProcApplet::supports(const RadioCapabilities& caps)
{
    return caps.extensionNamespaces.contains(QStringLiteral("hl2"))
        && caps.extensions.value(QStringLiteral("hl2")).toMap()
               .value(QStringLiteral("txprocessing")).toInt() == 1;
}

void TxProcApplet::setBackend(IRadioBackend* backend)
{
    if (backend && !supports(backend->capabilities())) { backend = nullptr; }
    if (backend == m_backend.data()) { return; }
    const bool was = isAvailable();
    unbind();
    m_backend = backend;
    if (backend) {
        const QPointer<IRadioBackend> source = backend;
        m_connections.append(connect(backend, &IRadioBackend::extensionStatus, this,
            [this, source](const QString& ns, const QString& kind, const QVariantMap& fields) {
                if (source && source == m_backend && ns == QLatin1String("hl2")
                    && kind == QLatin1String("txprocessing")) {
                    onFields(fields);
                }
            }));
        m_connections.append(connect(backend, &IRadioBackend::extensionResult, this,
            [this, source](quint64 id, const QVariant& value) {
                if (!source || source != m_backend || !m_pending.remove(id)) { return; }
                onFields(value.toMap());
            }));
        m_connections.append(connect(backend, &IRadioBackend::extensionError, this,
            [this, source](quint64 id, const QString& reason) {
                if (!source || source != m_backend || !m_pending.remove(id)) { return; }
                m_error = reason;
                refresh();
            }));
        // A family switch destroys the backend without unbinding it first.
        m_connections.append(connect(backend, &QObject::destroyed, this, [this] {
            unbind();
            emit availabilityChanged(false);
        }));
        send(QStringLiteral("get"));
    }
    refresh();
    if (was != isAvailable()) { emit availabilityChanged(isAvailable()); }
}

void TxProcApplet::unbind()
{
    for (const QMetaObject::Connection& c : std::as_const(m_connections)) { disconnect(c); }
    m_connections.clear();
    m_pending.clear();
    m_error.clear();
    m_backend.clear();
    // Nothing of the departing radio's survives: the next one has its own row.
    m_settings = {};
    m_radioId.clear();
    m_stored.clear();
    m_eqBandsPending = false;
    m_eqBandsPendingRadio.clear();
    resetTxStageMeters();
    recomputeOwners();
    refresh();
}

void TxProcApplet::send(const QString& verb, const QVariant& arg)
{
    if (!m_backend) { return; }
    m_error.clear();
    const quint64 id = nextRequest();
    m_pending.insert(id);
    m_backend->invokeExtension(QStringLiteral("hl2"), QStringLiteral("txprocessing.") + verb, id, arg);
}

void TxProcApplet::write(const TxProcessingSettings& next)
{
    if (!m_backend || next == m_settings) {
        refresh();
        return;
    }
    if (m_transmitting) {
        // The backend refuses as well; this says why without asking it.
        m_error = tr("On the air. Unkey to change.");
        refresh();
        return;
    }
    QJsonObject doc;
    TxProcessingSettings::mergeInto(doc, next);
    send(QStringLiteral("set"), doc.toVariantMap());
}

void TxProcApplet::onFields(const QVariantMap& fields)
{
    if (fields.isEmpty()) { return; }
    if (fields.contains(QStringLiteral("settings"))) {
        m_settings = TxProcessingSettings::fromJson(
            QJsonObject::fromVariantMap(fields.value(QStringLiteral("settings")).toMap()));
    }
    if (fields.contains(QStringLiteral("radioId"))) {
        m_radioId = fields.value(QStringLiteral("radioId")).toString();
    }
    if (fields.contains(QStringLiteral("stored"))) {
        m_stored = fields.value(QStringLiteral("stored")).toString();
    }
    recomputeOwners();
    refresh();
    // Read-only: a reply or a status loads this radio's row and never writes
    // it. Only an operator's band edit that waited for this reply is written,
    // and only to the radio it was made for.
    writePendingEqBands();
}

void TxProcApplet::writePendingEqBands()
{
    if (!m_eqBandsPending || m_transmitting || !m_pending.isEmpty()) { return; }
    m_eqBandsPending = false;
    const bool sameRadio = m_eqBandsPendingRadio.isEmpty() || m_eqBandsPendingRadio == m_radioId;
    m_eqBandsPendingRadio.clear();
    if (sameRadio && m_eqBands) {
        writeEqBands(*m_eqBands);
    }
}

void TxProcApplet::setTransmitting(bool on)
{
    if (m_transmitting == on) { return; }
    m_transmitting = on;
    m_error.clear();
    refresh();
    if (!on) {
        writePendingEqBands();
    }
}

void TxProcApplet::setAetherTxRunning(quint8 mask)
{
    if (m_aetherTxRunning == mask) { return; }
    m_aetherTxRunning = mask;
    recomputeOwners();
    refresh();
}

std::vector<TxProcessingSettings::EqBand> TxProcApplet::radioEqBands(const std::array<int, 8>& bandsDb)
{
    // Flat below 63 Hz and above 8 kHz, with points at 0 and fs/2 so WDSP's
    // ctfmode 0 never rolls off (TxProcessingSettings::Eq).
    std::vector<TxProcessingSettings::EqBand> out;
    out.reserve(10);
    out.push_back({0.0, static_cast<double>(bandsDb[0])});
    for (int i = 0; i < 8; ++i) {
        out.push_back({kEqBandHz[i], static_cast<double>(bandsDb[i])});
    }
    out.push_back({S::kDspRateHz / 2.0, static_cast<double>(bandsDb[7])});
    return out;
}

void TxProcApplet::showEqBands(const std::array<int, 8>& bandsDb)
{
    m_eqBands = bandsDb;
}

void TxProcApplet::setEqBands(const std::array<int, 8>& bandsDb)
{
    m_eqBands = bandsDb;
    if (!m_backend || !m_settings.eq.wanted) { return; }
    const auto bands = radioEqBands(bandsDb);
    if (bands == m_settings.eq.bands) { return; }
    // Written now, or at unkey / after the reply / when the coalescing window
    // closes, to this radio only.
    m_eqBandsPending = true;
    m_eqBandsPendingRadio = m_radioId;
    if (m_eqWriteTimer.isActive()) { return; }
    writePendingEqBands();
    if (!m_eqBandsPending) { m_eqWriteTimer.start(); }
}

void TxProcApplet::writeEqBands(const std::array<int, 8>& bandsDb)
{
    if (!m_backend || !m_settings.eq.wanted) { return; }
    const auto bands = radioEqBands(bandsDb);
    if (bands == m_settings.eq.bands) { return; }
    TxProcessingSettings next = m_settings;
    next.eq.bands = bands;
    write(next);
}

void TxProcApplet::recomputeOwners()
{
    const TxProcessingOwnerView view = txProcessingOwnerView(m_settings, m_aetherTxRunning);
    if (view == m_owners) { return; }
    m_owners = view;
    emit ownersChanged();
}

QString TxProcApplet::statusText() const
{
    return m_state ? m_state->text() : QString{};
}

void TxProcApplet::refresh()
{
    const bool bound = !m_backend.isNull();
    const bool editable = bound && !m_transmitting;
    const QString why = !bound ? tr("Hermes-Lite 2 only") : tr("On the air. Unkey to change.");

    // Toggles: follow the document; dimmed with the reason, never hidden.
    const auto toggle = [&](QPushButton* b, bool on) {
        {
            const QSignalBlocker block(b);
            b->setChecked(on);
        }
        b->setEnabled(editable);
        const QString base = b->property("baseDescription").toString();
        announceDescription(b, editable ? base : why);
    };
    toggle(m_rotator, m_settings.phaseRotator.wanted);
    toggle(m_eq, m_settings.eq.wanted);
    toggle(m_leveler, m_settings.leveler.wanted);
    toggle(m_cfc, m_settings.cfc.wanted);
    toggle(m_comp, m_settings.compressor.wanted);

    const auto slider = [&](QSlider* s, QLabel* value, int v, const QString& text) {
        if (!s->isSliderDown() && s->value() != v) {
            const QSignalBlocker block(s);
            s->setValue(v);
        }
        if (!s->isSliderDown()) { value->setText(text); }
        s->setEnabled(editable);
        const QString base = s->property("baseDescription").toString();
        announceDescription(s, editable ? base : why);
    };
    const S& st = m_settings;
    slider(m_rotatorCorner, m_rotatorCornerValue, qRound(st.phaseRotator.cornerHz),
           tr("%1 Hz").arg(qRound(st.phaseRotator.cornerHz)));
    slider(m_rotatorStages, m_rotatorStagesValue, st.phaseRotator.stages,
           QString::number(st.phaseRotator.stages));
    slider(m_levelerMaxGain, m_levelerMaxGainValue, qRound(st.leveler.maxGainDb),
           tr("%1 dB").arg(qRound(st.leveler.maxGainDb)));
    slider(m_levelerDecay, m_levelerDecayValue, st.leveler.decayMs,
           tr("%1 ms").arg(st.leveler.decayMs));
    slider(m_cfcPrecomp, m_cfcPrecompValue, qRound(st.cfc.precompDb),
           tr("%1 dB").arg(qRound(st.cfc.precompDb)));
    slider(m_compLevel, m_compLevelValue, qRound(st.compressor.gainDb),
           tr("%1 dB").arg(qRound(st.compressor.gainDb)));
    m_eqOpen->setEnabled(true);

    m_cfcCurve->showCurve(st.cfc.points);
    const QString curveText = tr("Curve: %1").arg(TxProcCfcCurve::describe(st.cfc.points));
    if (m_cfcCurveText->text() != curveText) {
        m_cfcCurveText->setText(curveText);
        announceName(m_cfcCurveText, curveText);
    }

    // Owner chips: the microphone's owner, and TCI voice's where it differs
    // (ownership is per source: TCI joins after the strip).
    for (const OwnerChip& c : std::as_const(m_chips)) {
        const TxFunctionOwner mic = m_owners.mic(c.function);
        const TxFunctionOwner tci = m_owners.tciVoice(c.function);
        const QString word = !bound ? tr("Off") : txFunctionOwnerWord(mic);
        const QString text = !bound || mic == tci
            ? word
            : tr("%1 · TCI %2").arg(word, txFunctionOwnerWord(tci));
        if (c.label->text() != text) { c.label->setText(text); }
        const QString stage = c.label->property("stage").toString();
        announceName(c.label, tr("%1 owner").arg(stage));
        announceDescription(c.label, !bound || mic == tci
            ? tr("Owner: %1").arg(word)
            : tr("Owner: %1 for the microphone, %2 for TCI voice")
                  .arg(word, txFunctionOwnerWord(tci)));
    }

    QString text;
    QString token = QStringLiteral("color.text.secondary");
    if (!bound) {
        text = tr("Hermes-Lite 2 only");
    } else if (m_transmitting) {
        text = tr("On the air. Unkey to change.");
        token = QStringLiteral("color.accent.warning");
    } else if (!m_error.isEmpty()) {
        text = m_error;
        token = QStringLiteral("color.accent.danger");
    } else {
        text = tr("Ready. Changes apply from the next over.");
        token = QStringLiteral("color.accent.success");
    }
    if (m_state->text() != text || m_state->property("token").toString() != token) {
        m_state->setProperty("token", token);
        ThemeManager::instance().applyStyleSheet(m_state,
            QStringLiteral("QLabel { color: {{%1}}; font-size: 11px; font-weight: bold; }").arg(token));
        m_state->setText(text);
        announceName(m_state, text);
    }

    const QString radio = m_radioId.isEmpty() ? tr("Hermes-Lite 2")
                                              : tr("Hermes-Lite 2 · %1").arg(m_radioId);
    if (m_radioLabel->text() != radio) {
        m_radioLabel->setText(radio);
        announceName(m_radioLabel, radio);
    }
    QString stored = tr("Stored for this radio. Other radios keep their own.");
    if (m_stored == QLatin1String("missing")) {
        stored += QLatin1Char(' ') + tr("Nothing stored yet: every stage is off.");
    } else if (m_stored == QLatin1String("newerSchema")) {
        stored += QLatin1Char(' ') + tr("Stored by a newer version: every stage is off here.");
    } else if (m_stored == QLatin1String("unreadable")) {
        stored += QLatin1Char(' ') + tr("The stored settings cannot be read: every stage is off.");
    }
    if (m_storedLabel->text() != stored) {
        m_storedLabel->setText(stored);
        announceName(m_storedLabel, stored);
    }
}

void TxProcApplet::setHasTxStageMeter(int stage, bool has)
{
    if (stage < 0 || stage >= kTxStageGaugeCount || m_hasGauge[stage] == has) { return; }
    m_hasGauge[stage] = has;
    // The departing radio's reading must not come back as the next one's.
    if (!has) { resetTxStageMeter(stage); }
    m_gauges[stage]->setVisible(has);
}

void TxProcApplet::updateTxStageMeter(int stage, float value)
{
    if (stage < 0 || stage >= kTxStageGaugeCount) { return; }
    m_gauges[stage]->setValue(value);   // HGauge clamps to its face
}

void TxProcApplet::resetTxStageMeter(int stage)
{
    if (stage < 0 || stage >= kTxStageGaugeCount || !m_gauges[stage]) { return; }
    m_gauges[stage]->setValueImmediate(kGaugeFaces[stage].min);
    m_gauges[stage]->clearPeak();
}

void TxProcApplet::resetTxStageMeters()
{
    for (int i = 0; i < kTxStageGaugeCount; ++i) { resetTxStageMeter(i); }
}

void TxProcApplet::setSettingsExpanded(bool expanded)
{
    m_settingsDrawer->setVisible(expanded);
    {
        const QSignalBlocker block(m_settingsToggle);
        m_settingsToggle->setChecked(expanded);
    }
    m_settingsToggle->setText(expanded ? tr("▾ Settings") : tr("▸ Settings"));
    m_settingsToggle->setAccessibleDescription(expanded ? tr("Expanded") : tr("Collapsed"));
    setMinimumHeight(minimumSizeHint().height());
    updateGeometry();
    if (QWidget* parent = parentWidget()) { parent->updateGeometry(); }
    savePreferences();
}

void TxProcApplet::savePreferences()
{
    if (!m_settingsDrawer) { return; }
    // GUI chrome only; the radio's settings live in its TxProcessing document.
    QJsonObject document;
    document.insert(QStringLiteral("settingsExpanded"), !m_settingsDrawer->isHidden());
    const QString text = QString::fromUtf8(QJsonDocument(document).toJson(QJsonDocument::Compact));
    if (AppSettings::instance().value(QStringLiteral("TxProcApplet"), QString{}).toString() == text) {
        return;
    }
    AppSettings::instance().setValue(QStringLiteral("TxProcApplet"), text);
    AppSettings::instance().save();
}

} // namespace AetherSDR
