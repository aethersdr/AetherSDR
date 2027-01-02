#include "core/ThemeManager.h"
#include "DemoApplet.h"

#include "FlowLayout.h"
#include "Theme.h"
#include "core/backends/sim/NoiseMixer.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSlider>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {
// The channels shown, in display order, with an optional knob {name, label,
// min, max, default}. Kept in sync with NoiseMixer's channels. defaultOn +
// defaultLevel define the STARTUP scene — the applet is the single source of
// truth for it and pushes this state to the engine on show, so controls and
// audio can never drift. (Pink floor + a 1200 Hz birdie: shows off NR + notch.)
struct RowSpec {
    const char* channel;
    const char* label;
    const char* knob;     // "" = no knob
    const char* knobLabel;
    int knobMin, knobMax, knobDefault;
    bool   defaultOn;
    int    defaultLevel;  // dB
    const char* tip;      // hover one-liner: what causes this on a real HF rig
};
// The tips teach a newcomer what each sound IS on a real band — cause first,
// then what to do about it — so playing with the demo doubles as an HF primer.
const RowSpec kRows[] = {
    {"cw",         "CW tone",        "hz",   "Hz",  300, 1200, 700,  false, -16,
     "A Morse code signal — a wanted signal. Your filters and notch should spare this one."},
    {"voice",      "Voice (speech)", "",     "",    0, 0, 0,          false, -10,
     "An SSB voice signal — the wanted audio that noise reduction must preserve, not scrub."},
    {"rtty",       "RTTY normal",    "",     "",    0, 0, 0,          false, -16,
     "A test RTTY station sending the usual way: mark on the higher RF frequency, space 170 Hz below it. Switched on, it is placed on the dial, and heard in RTTY mode."},
    {"rtty-rev",   "RTTY reversed",  "",     "",    0, 0, 0,          false, -16,
     "The same station sending mark and space the other way round, as some stations do: mark on the lower RF frequency, space 170 Hz above it."},
    {"white",      "White / AWGN",   "",     "",    0, 0, 0,         false, -26,
     "Flat thermal noise from the receiver itself — the baseline hiss that sets how weak a signal you can hear."},
    {"pink",       "Pink / hiss",    "",     "",    0, 0, 0,         true,  -22,
     "Atmospheric band noise, strongest on the low bands — the ever-present hiss behind every HF signal."},
    {"qrn",        "QRN crackle",    "rate", "i/s", 1, 60, 12,       false, -18,
     "Lightning static from distant thunderstorms — worse in summer and on 160/80/40 m. A noise blanker helps."},
    {"powerline",  "Power-line",     "freq", "Hz",  50, 60, 60,      false, -22,
     "Mains buzz (50/60 Hz plus harmonics) — typically caused by proximity to power lines or arcing insulators."},
    {"crashes",    "Static crash",   "rate", "c/s", 1, 30, 4,       false, -16,  // rate stored val/10
     "Loud crashes from a nearby storm front — the bursts that ride over everything when weather is close."},
    {"birdie",     "Birdie carrier", "hz",   "Hz",  300, 3000, 1200, true, -18,
     "A steady unwanted carrier (heterodyne), often a spur from nearby electronics — the classic notch-filter target."},
    {"hash",       "SMPS hash",      "prf",  "Hz",  30, 400, 120,    false, -24,
     "Broadband hash from switch-mode power supplies — phone chargers, LED lamps, solar inverters near the antenna."},
    {"woodpecker", "Woodpecker",     "prf",  "pps", 2, 50, 10,       false, -22,
     "A pulsed rasp from over-the-horizon radar — named for the Cold-War Russian 'Woodpecker' heard worldwide."},
};
}  // namespace

DemoApplet::DemoApplet(QWidget* parent) : QWidget(parent)
{
    buildUI();
}

void DemoApplet::buildUI()
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    auto* title = new QLabel(QStringLiteral("Demo Noise"), this);
    const QString accent = QStringLiteral("color:{{color.tile.accent|#5cf}};");
    ThemeManager::instance().applyStyleSheet(title, accent + QStringLiteral("font-weight:bold;"));
    root->addWidget(title);

    // ── scene presets ──────────────────────────────────────────────────────
    // FlowLayout, not QHBoxLayout: six labeled buttons need ~450 px but the
    // docked applet rail hands us ~246 with no horizontal overflow allowed,
    // so a box layout compresses the buttons past their hint and clips the
    // centred labels at both ends (#4518). Wrapping keeps every label whole
    // at any width.
    auto* presetRow = new FlowLayout(0, 4, 4);
    for (const QString& p : NoiseMixer::allPresetNames()) {
        auto* b = new QPushButton(p, this);
        ThemeManager::instance().applyStyleSheet(b, QStringLiteral(
            "QPushButton{background:{{color.tile.key|#234}};color:{{color.tile.keyInk|#bdf}};border:1px solid {{color.tile.keyEdge|#456}};"
            "border-radius:{{sizing.key.radius|4}}px; font-weight: {{style.keyWeight|400}};padding:3px 7px;font-size:11px;}"
            "QPushButton:hover{background:{{color.tile.keyHover|#2a4a6a}};}"));
        connect(b, &QPushButton::clicked, this, [this, p]() {
            emit demoPresetRequested(p);
            applyPresetToControls(p);
        });
        presetRow->addWidget(b);
    }
    root->addLayout(presetRow);

    // ── per-channel rows: toggle | level slider | optional knob ────────────
    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(4);
    int r = 0;
    for (const RowSpec& spec : kRows) {
        ChannelRow row;
        row.name = QString::fromLatin1(spec.channel);
        row.knob = QString::fromLatin1(spec.knob);

        row.toggle = new QPushButton(QString::fromLatin1(spec.label), this);
        row.toggle->setCheckable(true);
        row.toggle->setChecked(spec.defaultOn);
        row.toggle->setToolTip(QString::fromUtf8(spec.tip));
        ThemeManager::instance().applyStyleSheet(row.toggle, QStringLiteral(
            "QPushButton{text-align:left;padding:2px 6px;border:1px solid {{color.tile.keyEdge|#345}};"
            "border-radius:{{sizing.key.radius|3}}px; font-weight: {{style.keyWeight|400}};background:{{color.tile.key|#1a2332}};color:{{color.tile.keyInk|#bcd}};font-size:12px;}"
            "QPushButton:checked{background:{{color.tile.good|#1a5}};color:{{color.tile.goodInk|#fff}};}"));
        connect(row.toggle, &QPushButton::toggled, this,
                [this, name = row.name](bool on) { emit demoNoiseToggled(name, on); });
        grid->addWidget(row.toggle, r, 0);

        row.level = new QSlider(Qt::Horizontal, this);
        applyPrimarySliderStyle(row.level);
        row.level->setRange(-60, 0);
        row.level->setValue(spec.defaultLevel);
        row.level->setToolTip(QString::fromUtf8(spec.tip));
        row.levelLabel = new QLabel(QString::number(spec.defaultLevel), this);
        ThemeManager::instance().applyStyleSheet(row.levelLabel, accent + QStringLiteral("font-family:monospace;"));
        row.levelLabel->setMinimumWidth(28);
        connect(row.level, &QSlider::valueChanged, this,
                [this, name = row.name, lbl = row.levelLabel](int v) {
                    lbl->setText(QString::number(v));
                    emit demoNoiseLevelChanged(name, v);
                });
        grid->addWidget(row.level, r, 1);
        grid->addWidget(row.levelLabel, r, 2);

        if (!row.knob.isEmpty()) {
            row.knobSlider = new QSlider(Qt::Horizontal, this);
            applyPrimarySliderStyle(row.knobSlider);
            row.knobSlider->setRange(spec.knobMin, spec.knobMax);
            row.knobSlider->setValue(spec.knobDefault);
            row.knobSlider->setMaximumWidth(64);
            row.knobLabel = new QLabel(QString::number(spec.knobDefault), this);
            ThemeManager::instance().applyStyleSheet(row.knobLabel, QStringLiteral("color:{{color.tile.accent|#8cf}};font-family:monospace;"));
            row.knobLabel->setMinimumWidth(30);
            connect(row.knobSlider, &QSlider::valueChanged, this,
                    [this, name = row.name, knob = row.knob, lbl = row.knobLabel](int v) {
                        lbl->setText(QString::number(v));
                        // crashes' rate is 0.1..3 c/s → slider 1..30 maps /10.
                        const double val = (knob == QLatin1String("rate") &&
                                            name == QLatin1String("crashes"))
                                               ? v / 10.0 : double(v);
                        emit demoNoiseKnobChanged(name, knob, val);
                    });
            grid->addWidget(row.knobSlider, r, 3);
            grid->addWidget(row.knobLabel, r, 4);
        }
        m_rows.push_back(row);
        ++r;
    }
    root->addLayout(grid);

    // ── fault injection (RFC #4288 #4) ──────────────────────────────────────
    // Manual/live trigger for the same faults the `sim` automation verb drives.
    // Each button emits demoFaultRequested(<fault>); MainWindow forwards it to
    // backend->invokeExtension("sim", …). Lets the demo show AE degrading safely
    // (frozen scope, dropped slice, forced disconnect) on a click.
    auto* faultTitle = new QLabel(QStringLiteral("Fault Injection"), this);
    ThemeManager::instance().applyStyleSheet(faultTitle, QStringLiteral("color:{{color.status.warning|#f96}};font-weight:bold;"));
    root->addWidget(faultTitle);

    // {label, fault-verb, optional arg}. Distinct amber styling from the noise
    // controls so faults read as "danger", not routine.
    struct FaultBtn { const char* label; const char* fault; const char* arg; };
    static const FaultBtn kFaultBtns[] = {
        {"High SWR",    "swr",        "3.5"},
        {"Drop Slice",  "dropslice",  ""},
        {"Stall Scope", "stallscope", ""},
        {"Disconnect",  "disconnect", ""},
        {"Malformed",   "malformed",  ""},
        {"Clear",       "clear",      ""},
    };
    // Same wrap-instead-of-compress treatment as the preset strip (#4518).
    auto* faultRow = new FlowLayout(0, 4, 4);
    for (const FaultBtn& fb : kFaultBtns) {
        auto* b = new QPushButton(QString::fromLatin1(fb.label), this);
        const bool isClear = QLatin1String(fb.fault) == QLatin1String("clear");
        ThemeManager::instance().applyStyleSheet(b, isClear
            ? QStringLiteral("QPushButton{background:{{color.tile.key|#243}};color:{{color.tile.ink|#bfb}};border:1px solid {{color.tile.keyEdge|#465}};"
                             "border-radius:{{sizing.key.radius|4}}px; font-weight: {{style.keyWeight|400}};padding:3px 7px;font-size:11px;}"
                             "QPushButton:hover{background:{{color.tile.keyHover|#2a5a2a}};}")
            : QStringLiteral("QPushButton{background:{{color.tile.key|#432}};color:{{color.tile.warnInk|#fdb}};border:1px solid {{color.tile.keyEdge|#654}};"
                             "border-radius:{{sizing.key.radius|4}}px; font-weight: {{style.keyWeight|400}};padding:3px 7px;font-size:11px;}"
                             "QPushButton:hover{background:{{color.tile.keyHover|#6a4a2a}};}"));
        const QString fault = QString::fromLatin1(fb.fault);
        const QString arg = QString::fromLatin1(fb.arg);
        connect(b, &QPushButton::clicked, this, [this, fault, arg]() {
            // swr carries its ratio as "swr 3.5"; the rest are bare verbs. The
            // receiver splits on the first space.
            emit demoFaultRequested(arg.isEmpty() ? fault
                                                  : fault + QLatin1Char(' ') + arg);
        });
        faultRow->addWidget(b);
    }
    root->addLayout(faultRow);

    root->addStretch();
}

void DemoApplet::pushSceneToEngine()
{
    // Send every row's current state so the engine mixer == the controls. Levels
    // and knobs first, then the enable toggle last (so a channel turns on already
    // at its shown level, no audible level jump).
    for (const ChannelRow& row : m_rows) {
        emit demoNoiseLevelChanged(row.name, row.level->value());
        if (row.knobSlider) {
            const int v = row.knobSlider->value();
            const double val = (row.knob == QLatin1String("rate") &&
                                row.name == QLatin1String("crashes"))
                                   ? v / 10.0 : double(v);
            emit demoNoiseKnobChanged(row.name, row.knob, val);
        }
        emit demoNoiseToggled(row.name, row.toggle->isChecked());
    }
}

void DemoApplet::applyPresetToControls(const QString& presetName)
{
    // A preset is absolute: everything off, then the named channels on. We can't
    // read the mixer's post-preset levels back cheaply, so reflect enabled-state
    // by clearing all toggles then re-checking those the preset turns on. The
    // engine already applied the authoritative levels; the toggles just track it.
    NoiseMixer probe;
    probe.loadPreset(presetName);
    for (ChannelRow& row : m_rows) {
        bool ok = false;
        const auto c = NoiseMixer::fromName(row.name, &ok);
        const bool on = ok && probe.channel(c).enabled;
        // block signals so reflecting state doesn't re-emit intents to the engine
        // (the preset request already set the engine authoritatively).
        const QSignalBlocker bt(row.toggle);
        row.toggle->setChecked(on);
        if (on) {
            const QSignalBlocker bl(row.level);
            const int lvl = int(probe.channel(c).levelDb);
            row.level->setValue(lvl);
            row.levelLabel->setText(QString::number(lvl));
        }
    }
}

}  // namespace AetherSDR
