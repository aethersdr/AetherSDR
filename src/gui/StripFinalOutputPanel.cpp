#include "StripFinalOutputPanel.h"

#include "ClientCompKnob.h"
#include "EditorFramelessTitleBar.h"
#include "FramelessMoveHelper.h"
#include "MeterSmoother.h"
#include "OutputView.h"
#include "StageControls.h"
#include "Theme.h"
#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientFinalLimiter.h"
#include "core/ClientQuindarTone.h"
#include "core/ClientTxTestTone.h"

#include <QAccessible>
#include <QAccessibleWidget>
#include <QDateTime>
#include <QDialog>
#include <QEvent>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QWindow>
#include <QVBoxLayout>

#include <functional>

#include <algorithm>
#include <cmath>
#include "core/ThemeManager.h"

namespace AetherSDR {

namespace {

// Don't paint a wide-open `QWidget { background: ... }` rule — it
// lands on every descendant QWidget that has WA_StyledBackground
// (knobs, custom-paint widgets) and produces a darker patch over
// the panel's actual bg, which is the strip's group-box.  Just set
// label cascade so text colour/size is consistent.
constexpr const char* kWindowStyle =
    "QLabel { background: transparent; color: {{color.text.secondary}}; font-size: 11px; }";

constexpr float kMeterMinDb = -60.0f;
constexpr float kMeterMaxDb =   0.0f;
constexpr float kCeilingMinDb = -12.0f;
constexpr float kCeilingMaxDb =   0.0f;
constexpr float kCeilingStepDb = 0.1f;
constexpr float kCeilingCoarseStepDb = 1.0f;
// Use the project-canonical MeterSmoother poll rate so this panel's
// ballistics match every other meter in the app (ClientCompMeter,
// HGauge, etc.).
constexpr int   kMeterIntervalMs = kMeterSmootherIntervalMs;

float dbToRatio(float db)
{
    if (db <= kMeterMinDb) return 0.0f;
    if (db >= kMeterMaxDb) return 1.0f;
    return (db - kMeterMinDb) / (kMeterMaxDb - kMeterMinDb);
}

// The output level beside the picture, on the picture's scale, with the
// ceiling's handle on it.
class CeilingMeter : public QWidget {
public:
    explicit CeilingMeter(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedWidth(56);
        setMinimumHeight(84);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        setMouseTracking(true);
    }

    // Pluggable callback the panel installs so the meter can drive
    // the engine's ceiling parameter directly without CeilingMeter
    // needing Q_OBJECT (it lives in an anonymous namespace).
    using CeilingSetter = std::function<void(float dbCeiling)>;
    void setCeilingSetter(CeilingSetter fn)
    {
        m_setCeiling = std::move(fn);
        setFocusPolicy(ceilingEditable() ? Qt::StrongFocus : Qt::NoFocus);
    }

    bool ceilingEditable() const { return bool(m_setCeiling); }
    float ceilingDb() const { return m_ceilingDb; }

    void setCeilingDb(float db)
    {
        if (qFuzzyCompare(m_ceilingDb, db)) { return; }
        m_ceilingDb = db;
        update();
        QAccessibleValueChangeEvent event(this, db);
        QAccessible::updateAccessibility(&event);
    }

    void requestCeiling(float db)
    {
        if (m_setCeiling && isEnabled() && std::isfinite(db)) {
            m_setCeiling(std::clamp(db, kCeilingMinDb, kCeilingMaxDb));
        }
    }

    void stepCeiling(int steps, bool coarse = false)
    {
        const float step = coarse ? kCeilingCoarseStepDb : kCeilingStepDb;
        requestCeiling(m_ceilingDb + step * static_cast<float>(steps));
    }

    void setLevels(float outPeakDb, float rawOutPeakDb, float ceilingDb) {
        m_outPeakDb = outPeakDb;
        // Peak-hold: track the highest *raw* engine block-peak in a
        // 1.5 s window via a millisecond timestamp.  Reading the raw
        // value (not the panel's smoothed display) catches single
        // fast clamps that would otherwise get averaged out before
        // the bar renders.
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (rawOutPeakDb > m_holdDb || nowMs >= m_holdUntilMs) {
            if (rawOutPeakDb > m_holdDb) {
                m_holdDb = rawOutPeakDb;
                m_holdUntilMs = nowMs + 1500;
            } else {
                m_holdDb = rawOutPeakDb;  // expired — track current
            }
        }
        // Redrawn when it shows, and no faster than the picture beside it.
        const int px = qRound(4.0 * yOf(static_cast<double>(m_outPeakDb)))
                     + 100000 * qRound(4.0 * yOf(static_cast<double>(m_holdDb)));
        if (px != m_drawnPx && nowMs - m_drawnMs >= StageView::kFrameMs) {
            m_drawnPx = px;
            m_drawnMs = nowMs;
            update();
        }
        setCeilingDb(ceilingDb);
    }

protected:
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::ShortcutOverride && hasFocus() && ceilingEditable()
            && ceilingKey(*static_cast<QKeyEvent*>(event))) {
            event->accept();
            return true;
        }
        return QWidget::event(event);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (!ceilingEditable() || !ceilingKey(*event)) {
            QWidget::keyPressEvent(event);
            return;
        }
        const bool coarse = event->modifiers().testFlag(Qt::ControlModifier);
        switch (event->key()) {
        case Qt::Key_Up:
        case Qt::Key_Right: stepCeiling(1, coarse); break;
        case Qt::Key_Down:
        case Qt::Key_Left: stepCeiling(-1, coarse); break;
        case Qt::Key_Home: requestCeiling(kCeilingMinDb); break;
        case Qt::Key_End: requestCeiling(kCeilingMaxDb); break;
        }
        event->accept();
    }

    static bool ceilingKey(const QKeyEvent& event)
    {
        const Qt::KeyboardModifiers modifiers = event.modifiers() & ~Qt::KeypadModifier;
        if (modifiers != Qt::NoModifier && modifiers != Qt::ControlModifier) {
            return false;
        }
        switch (event.key()) {
        case Qt::Key_Up:
        case Qt::Key_Right:
        case Qt::Key_Down:
        case Qt::Key_Left:
        case Qt::Key_Home:
        case Qt::Key_End: return true;
        default: return false;
        }
    }

    double yOf(double db) const {
        const double top = OutputView::kFieldTop;
        const double bottom = std::max(top + 1.0, double(height() - OutputView::kBottomInset));
        return bottom - OutputView::heightOf(db) * (bottom - top);
    }

    float ceilingAt(double y) const {
        const double top = OutputView::kFieldTop;
        const double bottom = std::max(top + 1.0, double(height() - OutputView::kBottomInset));
        const double height = std::clamp((bottom - y) / (bottom - top), 0.01, 1.0);
        return static_cast<float>(std::clamp(OutputView::kTopDb + 40.0 * std::log10(height),
                                             double(kCeilingMinDb), double(kCeilingMaxDb)));
    }

    bool isOverHandle(const QPoint& p) const {
        return std::fabs(p.y() - yOf(double(m_ceilingDb))) < 8.0;
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton && m_setCeiling) {
            m_dragging = true;
            requestCeiling(ceilingAt(ev->position().y()));
            ev->accept();
            return;
        }
        QWidget::mousePressEvent(ev);
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        if (m_dragging && (ev->buttons() & Qt::LeftButton) && m_setCeiling) {
            requestCeiling(ceilingAt(ev->position().y()));
            ev->accept();
            return;
        }
        // Update cursor when hovering the handle area without dragging.
        setCursor(isOverHandle(ev->pos()) ? Qt::SizeVerCursor : Qt::ArrowCursor);
        QWidget::mouseMoveEvent(ev);
    }

    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton && m_dragging) {
            m_dragging = false;
            ev->accept();
            return;
        }
        QWidget::mouseReleaseEvent(ev);
    }

    void wheelEvent(QWheelEvent* ev) override {
        if (!m_setCeiling) { QWidget::wheelEvent(ev); return; }
        // 120 angleDelta units = one wheel notch.  0.1 dB per notch
        // (1 dB per ten notches) lands fine resolution.  Ctrl
        // multiplies by 10 for coarse adjustment.
        const int notches = ev->angleDelta().y() / 120;
        if (notches == 0) { QWidget::wheelEvent(ev); return; }
        stepCeiling(notches, ev->modifiers().testFlag(Qt::ControlModifier));
        ev->accept();
    }

    void paintEvent(QPaintEvent*) override {
        const stagelight::Palette c = stagelight::paletteFor(this);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        constexpr double kX = 14.0;
        QFont small = font();
        small.setPixelSize(9);
        QFont strong = small;
        strong.setWeight(QFont::DemiBold);

        p.setFont(small);
        double last = -100.0;
        for (const int db : {0, -6, -12, -24, -40}) {
            if (yOf(db) - last < 10.0) {
                continue;
            }
            last = yOf(db);
            stagelight::drawTick(p, c, yOf(db), kX + 13.0, width() - kX - 13.0, Qt::AlignLeft,
                                 QString::number(db), kX + 6.0, kX + 11.0);
        }
        const double floor = yOf(-120.0);
        p.setPen(QPen(stagelight::withAlpha(c.lineHi, 0.8), 3.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(kX, yOf(0.0)), QPointF(kX, floor));
        const double level = yOf(double(m_outPeakDb));
        if (m_outPeakDb > kMeterMinDb && floor - level > 0.5) {
            stagelight::drawLightBar(p, QPointF(kX, floor), QPointF(kX, level), c.bright, 3.0);
        }
        // The highest peak of the last 1.5 s.
        if (m_holdDb > kMeterMinDb) {
            const double y = yOf(double(m_holdDb));
            p.setPen(QPen(c.peak, 2.0, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(kX - 5.0, y), QPointF(kX + 5.0, y));
        }
        stagelight::drawHandle(p, c, kX, yOf(double(m_ceilingDb)), hasFocus());
        strong.setPixelSize(10);
        p.setFont(strong);
        p.setPen(c.accent);
        p.drawText(QRectF(0.0, height() - 15.0, width(), 14.0), Qt::AlignLeft | Qt::AlignVCenter,
                   QString::number(m_ceilingDb, 'f', 1) + " dB");
    }

private:
    float  m_outPeakDb{-120.0f};
    float  m_ceilingDb{ClientFinalLimiter::kDefaultCeilingDb};
    float  m_holdDb{-120.0f};
    qint64 m_holdUntilMs{0};
    bool   m_dragging{false};
    int    m_drawnPx{-1};
    qint64 m_drawnMs{0};
    CeilingSetter m_setCeiling;
};

class CeilingMeterAccessible final : public QAccessibleWidget, public QAccessibleValueInterface {
public:
    explicit CeilingMeterAccessible(CeilingMeter* meter)
        : QAccessibleWidget(meter, QAccessible::Slider) {}

    void* interface_cast(QAccessible::InterfaceType type) override
    {
        if (type == QAccessible::ValueInterface) {
            return static_cast<QAccessibleValueInterface*>(this);
        }
        return QAccessibleWidget::interface_cast(type);
    }

    QString text(QAccessible::Text type) const override
    {
        if (type == QAccessible::Value) {
            return QObject::tr("%1 dBFS").arg(meter()->ceilingDb(), 0, 'f', 1);
        }
        return QAccessibleWidget::text(type);
    }

    QAccessible::State state() const override
    {
        auto state = QAccessibleWidget::state();
        state.readOnly = !meter()->ceilingEditable();
        return state;
    }

    QVariant currentValue() const override { return meter()->ceilingDb(); }
    QVariant minimumValue() const override { return kCeilingMinDb; }
    QVariant maximumValue() const override { return kCeilingMaxDb; }
    QVariant minimumStepSize() const override { return kCeilingStepDb; }

    void setCurrentValue(const QVariant& value) override
    {
        bool valid = false;
        const float db = value.toFloat(&valid);
        if (valid) { meter()->requestCeiling(db); }
    }

    QStringList actionNames() const override
    {
        QStringList actions = QAccessibleWidget::actionNames();
        if (meter()->ceilingEditable() && meter()->isEnabled()) {
            actions << increaseAction() << decreaseAction();
        }
        return actions;
    }

    void doAction(const QString& action) override
    {
        if (action == increaseAction() || action == decreaseAction()) {
            meter()->stepCeiling(action == increaseAction() ? 1 : -1);
        } else {
            QAccessibleWidget::doAction(action);
        }
    }

private:
    CeilingMeter* meter() const { return static_cast<CeilingMeter*>(widget()); }
};

QAccessibleInterface* finalOutputAccessibleFactory(const QString&, QObject* object)
{
    auto* meter = dynamic_cast<CeilingMeter*>(object);
    return meter ? new CeilingMeterAccessible(meter) : nullptr;
}

// The share of time LIM is at work: fine, a lot, nearly all of it.
void styleActivity(QLabel* label, int tier)
{
    static constexpr const char* kTokens[] = {"color.canon.inkSoft", "color.meter.gainReductionText",
                                              "color.canon.danger"};
    ThemeManager::instance().applyStyleSheet(label, QStringLiteral(
        "QLabel { background: transparent; color: {{%1}}; font-size: 10px; font-weight: 600;"
        " padding: 1px; }").arg(QLatin1String(kTokens[tier])));
}

} // namespace

StripFinalOutputPanel::StripFinalOutputPanel(AudioEngine* engine, QWidget* parent)
    : QWidget(parent)
    , m_audio(engine)
{
    const QString title = QString::fromUtf8(
        "Aetherial Final Output Stage \xe2\x80\x94 TX");
    setWindowTitle(title);
    AetherSDR::ThemeManager::instance().applyStyleSheet(this, kWindowStyle);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 0, 8, 0);
    root->setSpacing(6);

    auto* titleBar = new EditorFramelessTitleBar;
    titleBar->setTitleText(title);
    // Embedded inside the strip — drop the heavy fill + trio so the
    // panel reads as a clean row of controls instead of carrying a
    // duplicate title bar over the strip's own chrome.
    titleBar->setControlsVisible(false);
    titleBar->setStyleSheet("background: transparent;");
    root->addWidget(titleBar);

    // Switches and lamps above, the picture with its meter in the middle, the
    // knobs and the readings at the foot.
    auto* switches = new QHBoxLayout;
    switches->setSpacing(4);
    auto* foot = new QHBoxLayout;
    foot->setSpacing(6);

    // LIM / DC / TONE / QUIN. The two that are heard on the air by themselves
    // light in red.
    {
        const auto chip = [&](QPushButton* button, int width, const QString& on) {
            button->setCheckable(true);
            button->setFixedSize(width, 20);
            stagelight::styleChip(button, on);
            switches->addWidget(button);
        };
        const QString cyan = QStringLiteral("color.canon.cyan");
        const QString red = QStringLiteral("color.canon.danger");

        m_enable = new QPushButton("LIM", this);
        chip(m_enable, 34, cyan);
        m_enable->setToolTip(tr("Final brickwall limiter at the tail of the "
                                "TX chain: no 48 kHz sample leaves the limiter "
                                "above the ceiling. Drag the handle on "
                                "the meter to set the ceiling."));
        connect(m_enable, &QPushButton::toggled,
                this, &StripFinalOutputPanel::applyEnable);

        m_dcBtn = new QPushButton("DC", this);
        chip(m_dcBtn, 30, cyan);
        m_dcBtn->setToolTip(tr("25 Hz high-pass filter at the chain tail "
                               "to strip any DC offset before transmit."));
        connect(m_dcBtn, &QPushButton::toggled,
                this, &StripFinalOutputPanel::applyDcBlock);

        m_toneBtn = new QPushButton("TONE", this);
        chip(m_toneBtn, 42, red);
        m_toneBtn->setToolTip(tr("1 kHz test tone injected at the head of "
                                 "the chain.  Right-click for the freq/"
                                 "level editor."));
        connect(m_toneBtn, &QPushButton::toggled,
                this, &StripFinalOutputPanel::applyTestToneEnabled);
        m_toneBtn->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(m_toneBtn, &QPushButton::customContextMenuRequested,
                this, [this](const QPoint&) { showToneEditor(); });

        // Quindar tones (#2262) — Apollo-era K / BK or 2525/2475 Hz
        // sine on PTT engage/disengage.  Same red-checked styling as
        // TONE since both make audible sound.  Right-click opens the
        // style/freq/WPM editor.
        m_quinBtn = new QPushButton("QUIN", this);
        chip(m_quinBtn, 42, red);
        m_quinBtn->setToolTip(tr("Quindar tones on PTT engage/disengage. "
                                 "Right-click for the style/freq/WPM "
                                 "editor."));
        connect(m_quinBtn, &QPushButton::toggled,
                this, &StripFinalOutputPanel::applyQuindarEnabled);
        m_quinBtn->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(m_quinBtn, &QPushButton::customContextMenuRequested,
                this, [this](const QPoint&) { showQuindarEditor(); });

        switches->addStretch(1);
    }

    // The ceiling is the handle on the meter, and the line in the picture.

    // Trim — master output gain post-limiter.  Caps at +12 / −12 dB
    // so users can boost average loudness above what the ceiling
    // alone would allow without giving them enough rope to dig into
    // distortion territory.
    m_trim = new LightKnob(QStringLiteral("Trim"));
    m_trim->setRange(-12.0f, 12.0f);
    m_trim->setDefault(0.0f);
    m_trim->setLabelFormat([](float v) {
        return (v >= 0.0f ? "+" : "") + QString::number(v, 'f', 1) + " dB";
    });
    m_trim->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(m_trim, &ClientCompKnob::valueChanged,
            this, &StripFinalOutputPanel::applyTrim);
    foot->addWidget(m_trim);

    // Look-ahead — how far ahead the limiter sees a peak coming, so it can
    // ramp down in time instead of clamping. It is also the delay LIM adds.
    m_lookahead = new LightKnob(QStringLiteral("Look-ahead"));
    m_lookahead->setObjectName("aetherTxFinalLookahead");
    m_lookahead->setRange(0.0f, ClientFinalLimiter::kMaxLookaheadMs);
    m_lookahead->setDefault(ClientFinalLimiter::kDefaultLookaheadMs);
    m_lookahead->setLabelFormat([](float v) {
        return QString::number(v, 'f', 1) + " ms";
    });
    m_lookahead->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_lookahead->setAccessibleName(tr("Limiter look-ahead"));
    m_lookahead->setToolTip(tr("How far ahead LIM sees a peak coming, 0 to "
                               "5 ms, so it ramps down in time instead of "
                               "clamping. This is also the delay LIM adds "
                               "while it is on. 0 ms is an instant hard "
                               "limit."));
    connect(m_lookahead, &ClientCompKnob::valueChanged,
            this, &StripFinalOutputPanel::applyLookahead);
    foot->addWidget(m_lookahead);

    static const bool accessibleFactoryInstalled = [] {
        QAccessible::installFactory(finalOutputAccessibleFactory);
        return true;
    }();
    Q_UNUSED(accessibleFactoryInstalled);
    auto* meter = new CeilingMeter(this);
    meter->setAccessibleName(tr("Limiter ceiling"));
    meter->setAccessibleDescription(tr("Use the arrow keys to adjust the ceiling. "
                                        "Home sets the minimum and End sets the maximum."));
    if (m_audio) {
        meter->setCeilingSetter([this](float db) { applyCeiling(db); });
    }
    m_meter = meter;
    m_view = new OutputView(this);
    m_view->setAccessibleName(tr("Peaks under the ceiling"));
    if (m_audio) {
        m_view->setLimiter(m_audio->clientFinalLimiterTx());
    }
    connect(m_view, &OutputView::ceilingChanged, this, &StripFinalOutputPanel::applyCeiling);
    auto* middle = new QHBoxLayout;
    middle->setSpacing(8);
    middle->addWidget(m_view, 1);
    middle->addWidget(meter);

    // PK, RMS, GR and CRST, each number over its name.
    {
        auto* readWrap = new QWidget(this);
        readWrap->setAttribute(Qt::WA_StyledBackground, false);
        readWrap->setStyleSheet("background: transparent;");
        auto* grid = new QGridLayout(readWrap);
        grid->setContentsMargins(0, 16, 0, 0);
        grid->setHorizontalSpacing(2);
        grid->setVerticalSpacing(1);
        grid->setRowStretch(2, 1);
        const auto addReading = [&](int col, const QString& tag, const QString& tip,
                                    const QString& token, QLabel*& value) {
            auto* name = new QLabel(tag, this);
            ThemeManager::instance().applyStyleSheet(name,
                "QLabel { color: {{color.canon.inkSoft}}; font-size: 10px; font-weight: 600; }");
            name->setAlignment(Qt::AlignCenter);
            name->setToolTip(tip);
            value = new QLabel("--", this);
            ThemeManager::instance().applyStyleSheet(value,
                QStringLiteral("QLabel { color: {{%1}}; font-size: 15px; font-weight: 600; }").arg(token));
            value->setAlignment(Qt::AlignCenter);
            value->setMinimumWidth(48);
            value->setToolTip(tip);
            grid->addWidget(value, 0, col);
            grid->addWidget(name, 1, col);
            grid->setColumnStretch(col, 1);
        };
        addReading(0, "PK", tr("Peak level on its way to the radio, in dBFS"),
                   QStringLiteral("color.canon.aqua"), m_pkValue);
        addReading(1, "RMS", tr("Average level over the last third of a second, in dBFS"),
                   QStringLiteral("color.canon.aqua"), m_rmsValue);
        addReading(2, "GR", tr("Gain reduction: how far LIM turns the peaks down, in dB"),
                   QStringLiteral("color.meter.gainReductionText"), m_grValue);
        addReading(3, "CRST", tr("Crest: how far the peaks stand over the average, in dB"),
                   QStringLiteral("color.canon.ink"), m_crestValue);
        foot->addWidget(readWrap, 1);
    }

    // Lamps: OVR, LIMIT and the share of the last seconds LIM was at work;
    // then HOLD.
    {
        // OVR latches red on a pre-limiter clip and self-clears
        // after 1.5 s; the panel can be clicked at any time to clear
        // immediately.  QPushButton over QLabel for the free clicked()
        // signal — the styling matches the LIMIT label below.
        auto* ovrBtn = new QPushButton("OVR", this);
        ovrBtn->setFixedSize(38, 20);
        ovrBtn->setCursor(Qt::PointingHandCursor);
        ovrBtn->setFlat(true);
        stagelight::styleLamp(ovrBtn, false, QStringLiteral("color.canon.danger"));
        ovrBtn->setToolTip(tr("Latches red on any sample that hits "
                              "0 dBFS BEFORE the limiter — i.e. the "
                              "limiter is the only thing that saved "
                              "you.  Click to clear."));
        connect(ovrBtn, &QPushButton::clicked, this, [this]() {
            m_ovrLatchUntilMs = 0;
            // Reset baseline so subsequent clip count delta doesn't
            // immediately re-trigger from old samples.
            if (m_audio) {
                if (auto* lim = m_audio->clientFinalLimiterTx())
                    m_lastClipCount = lim->clipPreLimiterCount();
            }
        });
        m_ovrLed = ovrBtn;
        switches->addWidget(ovrBtn);

        m_limitLed = new QLabel("LIMIT", this);
        m_limitLed->setAlignment(Qt::AlignCenter);
        m_limitLed->setFixedSize(44, 20);
        stagelight::styleLamp(m_limitLed, false, QStringLiteral("color.meter.gainReductionText"));
        switches->addWidget(m_limitLed);

        m_activityLbl = new QLabel("Lim: 0%", this);
        m_activityLbl->setAlignment(Qt::AlignCenter);
        m_activityLbl->setFixedSize(60, 20);
        styleActivity(m_activityLbl, 0);
        m_activityLbl->setToolTip(tr(
            "Limiter activity — what percentage of the trailing 3 s of "
            "audio the brickwall limiter was actively clamping peaks.\n\n"
            "Greys at <50% (limiter mostly idle), ambers at 50–90% "
            "(working hard), reds above 90% (clamping nearly all the "
            "time — back off upstream gain)."));
        switches->addWidget(m_activityLbl);

        // Peak-hold toggle (#2887). When lit, the PK/RMS/GR/CRST
        // numeric readouts track the worst-case value seen since hold
        // engaged so the operator can read off the max over a TX
        // burst without having to watch the live meter the whole time.
        // Click again to release; the held maxima reset on engage.
        m_holdBtn = new QPushButton("HOLD", this);
        m_holdBtn->setCheckable(true);
        m_holdBtn->setFixedSize(44, 20);
        m_holdBtn->setCursor(Qt::PointingHandCursor);
        m_holdBtn->setFlat(true);
        stagelight::styleChip(m_holdBtn);
        m_holdBtn->setToolTip(tr(
            "Peak-hold. When engaged (lit), the PK / RMS / GR / CRST "
            "readouts latch their worst-case value since this button was "
            "clicked. Click again to release and reset.\n\n"
            "Use it to capture the peaks of a TX burst without staring "
            "at the live meter."));
        connect(m_holdBtn, &QPushButton::toggled, this, [this](bool on) {
            m_holdEnabled = on;
            updateMeterTimer();
            // Engaging hold resets the latches to the current live
            // values; releasing leaves them at whatever they reached.
            if (on) {
                m_holdPkDb    = m_outPeakDb;
                m_holdRmsDb   = m_outRmsDb;
                m_holdGrDb    = m_grDb;
                m_holdCrestDb = m_outPeakDb - m_outRmsDb;
            }
        });
        switches->addWidget(m_holdBtn);
    }

    root->addLayout(switches);
    root->addLayout(middle, 1);
    root->addLayout(foot);

    // Initial values from engine.
    syncControlsFromEngine();

    // 120 Hz MeterSmoother polling (project-canonical rate).
    m_meterTimer = new QTimer(this);
    m_meterTimer->setInterval(kMeterIntervalMs);
    connect(m_meterTimer, &QTimer::timeout,
            this, &StripFinalOutputPanel::tickMeters);
    m_animClock.start();
    updateMeterTimer();
}

StripFinalOutputPanel::~StripFinalOutputPanel() = default;

// The meters rest while the page is hidden, except under HOLD, which catches
// the peaks of an over also from behind another tab.
void StripFinalOutputPanel::updateMeterTimer()
{
    if (!m_meterTimer) return;
    if (isVisible() || m_holdEnabled) {
        if (!m_meterTimer->isActive()) {
            m_animClock.restart();
            m_meterTimer->start();
        }
    } else {
        m_meterTimer->stop();
    }
}

void StripFinalOutputPanel::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // A clip from before the page was hidden is not news.
    if (m_meterTimer && !m_meterTimer->isActive() && m_audio) {
        if (auto* lim = m_audio->clientFinalLimiterTx()) {
            m_lastClipCount = lim->clipPreLimiterCount();
        }
    }
    updateMeterTimer();
}

void StripFinalOutputPanel::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    updateMeterTimer();
}

void StripFinalOutputPanel::showForTx()
{
    show();
    raise();
    activateWindow();
}

void StripFinalOutputPanel::syncControlsFromEngine()
{
    if (!m_audio) return;
    auto* lim = m_audio->clientFinalLimiterTx();
    if (!lim) return;
    if (m_enable) {
        QSignalBlocker b(m_enable);
        m_enable->setChecked(lim->isEnabled());
    }
    if (m_trim) {
        QSignalBlocker b(m_trim);
        m_trim->setValue(lim->outputTrimDb());
    }
    if (m_lookahead) {
        QSignalBlocker b(m_lookahead);
        m_lookahead->setValue(lim->lookaheadMs());
    }
    if (auto* meter = dynamic_cast<CeilingMeter*>(m_meter)) {
        meter->setCeilingDb(lim->ceilingDb());
    }
    showEnabled(lim->isEnabled());
    if (m_dcBtn) {
        QSignalBlocker b(m_dcBtn);
        m_dcBtn->setChecked(lim->dcBlockEnabled());
    }
    if (m_toneBtn) {
        if (auto* tone = m_audio->clientTxTestTone()) {
            QSignalBlocker b(m_toneBtn);
            m_toneBtn->setChecked(tone->isEnabled());
        }
    }
    if (m_quinBtn) {
        if (auto* q = m_audio->clientQuindarTone()) {
            QSignalBlocker b(m_quinBtn);
            m_quinBtn->setChecked(q->isEnabled());
        }
    }
    // Seed the clip-count baseline so we don't latch OVR from
    // historical clips on startup or after preset reload.
    m_lastClipCount = lim->clipPreLimiterCount();
    m_ovrLatchUntilMs = 0;
}

void StripFinalOutputPanel::applyEnable(bool on)
{
    if (!m_audio) return;
    if (auto* lim = m_audio->clientFinalLimiterTx()) {
        lim->setEnabled(on);
        m_audio->saveClientFinalLimiterSettings();
        showEnabled(on);
    }
}

// With LIM off there is no ceiling to press against and no look-ahead; Trim,
// DC and the meters go on.
void StripFinalOutputPanel::showEnabled(bool on)
{
    if (m_view) m_view->setRunning(on);
    if (m_lookahead) static_cast<LightKnob*>(m_lookahead)->setLit(on);
}

void StripFinalOutputPanel::applyCeiling(float db)
{
    if (!m_audio) return;
    if (auto* lim = m_audio->clientFinalLimiterTx()) {
        lim->setCeilingDb(db);
        m_audio->saveClientFinalLimiterSettings();
        if (auto* meter = dynamic_cast<CeilingMeter*>(m_meter)) {
            meter->setCeilingDb(lim->ceilingDb());
        }
    }
}

void StripFinalOutputPanel::applyTrim(float db)
{
    if (!m_audio) return;
    if (auto* lim = m_audio->clientFinalLimiterTx()) {
        lim->setOutputTrimDb(db);
        m_audio->saveClientFinalLimiterSettings();
    }
}

void StripFinalOutputPanel::applyLookahead(float ms)
{
    if (!m_audio) return;
    if (auto* lim = m_audio->clientFinalLimiterTx()) {
        lim->setLookaheadMs(ms);
        m_audio->saveClientFinalLimiterSettings();
    }
}

void StripFinalOutputPanel::applyDcBlock(bool on)
{
    if (!m_audio) return;
    if (auto* lim = m_audio->clientFinalLimiterTx()) {
        lim->setDcBlockEnabled(on);
        m_audio->saveClientFinalLimiterSettings();
    }
}

void StripFinalOutputPanel::applyTestToneEnabled(bool on)
{
    if (!m_audio) return;
    if (auto* tone = m_audio->clientTxTestTone()) {
        tone->setEnabled(on);
    }
}

void StripFinalOutputPanel::applyTestToneFreq(float hz)
{
    if (!m_audio) return;
    if (auto* tone = m_audio->clientTxTestTone()) tone->setFrequencyHz(hz);
}

void StripFinalOutputPanel::applyTestToneLevel(float db)
{
    if (!m_audio) return;
    if (auto* tone = m_audio->clientTxTestTone()) tone->setLevelDb(db);
}

void StripFinalOutputPanel::showToneEditor()
{
    if (!m_audio) return;
    auto* tone = m_audio->clientTxTestTone();
    if (!tone) return;

    // Lightweight modal dialog — two sliders, live-updating.  Closed
    // by hitting Escape or clicking outside.  Tone state stays where
    // the user left it; the dialog is purely a setter UI.
    auto* dlg = new QDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(tr("Test Tone"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(dlg, "QDialog { background: {{color.background.0}}; }"
        "QLabel  { color: {{color.text.primary}}; font-size: 11px; }");

    auto* form = new QFormLayout(dlg);
    form->setContentsMargins(12, 12, 12, 12);
    form->setSpacing(10);

    // Frequency: log mapping 50 Hz → 5 kHz across slider 0..1000.
    auto* freqSlider = new QSlider(Qt::Horizontal, dlg);
    applyPrimarySliderStyle(freqSlider, QStringLiteral("color.accent.warning"));
    freqSlider->setRange(0, 1000);
    auto freqToSlider = [](float hz) {
        const float n = std::log(std::clamp(hz, 50.0f, 5000.0f) / 50.0f)
                      / std::log(100.0f);
        return static_cast<int>(std::round(n * 1000.0f));
    };
    auto sliderToFreq = [](int v) {
        const float n = static_cast<float>(v) / 1000.0f;
        return 50.0f * std::pow(100.0f, n);
    };
    freqSlider->setValue(freqToSlider(tone->frequencyHz()));

    auto* freqLbl = new QLabel(dlg);
    freqLbl->setMinimumWidth(72);
    freqLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto fmtFreq = [](float hz) {
        return hz >= 1000.0f
            ? QString::number(hz / 1000.0f, 'f', 2) + " kHz"
            : QString::number(hz, 'f', 0) + " Hz";
    };
    freqLbl->setText(fmtFreq(tone->frequencyHz()));
    connect(freqSlider, &QSlider::valueChanged, dlg,
            [this, freqLbl, sliderToFreq, fmtFreq](int v) {
        const float hz = sliderToFreq(v);
        applyTestToneFreq(hz);
        freqLbl->setText(fmtFreq(hz));
    });
    auto* freqRow = new QHBoxLayout;
    freqRow->addWidget(freqSlider, 1);
    freqRow->addWidget(freqLbl);
    form->addRow(tr("Freq"), freqRow);

    // Level: linear -60..0 dBFS.
    auto* lvlSlider = new QSlider(Qt::Horizontal, dlg);
    applyPrimarySliderStyle(lvlSlider, QStringLiteral("color.accent.warning"));
    lvlSlider->setRange(-60, 0);
    lvlSlider->setValue(static_cast<int>(std::round(tone->levelDb())));
    auto* lvlLbl = new QLabel(dlg);
    lvlLbl->setMinimumWidth(72);
    lvlLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    lvlLbl->setText(QString::number(tone->levelDb(), 'f', 0) + " dBFS");
    connect(lvlSlider, &QSlider::valueChanged, dlg,
            [this, lvlLbl](int v) {
        applyTestToneLevel(static_cast<float>(v));
        lvlLbl->setText(QString::number(v) + " dBFS");
    });
    auto* lvlRow = new QHBoxLayout;
    lvlRow->addWidget(lvlSlider, 1);
    lvlRow->addWidget(lvlLbl);
    form->addRow(tr("Level"), lvlRow);

    dlg->resize(360, 120);
    dlg->show();
}

void StripFinalOutputPanel::applyQuindarEnabled(bool on)
{
    if (!m_audio) return;
    if (auto* q = m_audio->clientQuindarTone()) {
        q->setEnabled(on);
        m_audio->saveClientQuindarSettings();
    }
}

void StripFinalOutputPanel::showQuindarEditor()
{
    if (!m_audio) return;
    auto* q = m_audio->clientQuindarTone();
    if (!q) return;

    auto* dlg = new QDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setObjectName("quindarToneEditor");
    const bool frameless = AppSettings::instance()
                               .value("FramelessWindow", "True")
                               .toString()
                           == "True";
    // Custom chrome uses the same draggable title bar as the rest of
    // the strip's editors when frameless windows are enabled.
    if (frameless) {
        dlg->setWindowFlags(dlg->windowFlags() | Qt::FramelessWindowHint);
    }
    dlg->setWindowTitle(tr("Quindar Tones"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(dlg, "QDialog { background: {{color.background.0}}; }"
        "QLabel  { color: {{color.text.primary}}; font-size: 11px; }"
        "QPushButton { background: {{color.background.1}}; color: {{color.text.primary}};"
        " border: 1px solid {{color.background.1}}; border-radius: 3px;"
        " padding: 4px 12px; font-size: 11px; }"
        "QPushButton:hover { background: {{color.background.2}}; color: {{color.accent.warning}}; }"
        "QPushButton:checked { background: {{color.background.tx}}; color: {{color.accent.warning}};"
        " border: 1px solid {{color.accent.warning}}; }"
        "QSpinBox { background: {{color.background.1}}; color: {{color.text.primary}};"
        " border: 1px solid {{color.background.1}}; border-radius: 2px;"
        " padding: 1px 4px; font-size: 11px; }");

    auto* dlgRoot = new QVBoxLayout(dlg);
    dlgRoot->setContentsMargins(0, 0, 0, 0);
    dlgRoot->setSpacing(0);

    // Title bar — matches the AppletPanel ContainerTitleBar look used
    // by TX Controls / RX Controls / etc. so the strip's editors
    // visually align with the rest of the docked applet stack.
    // Inline rather than reusing ContainerTitleBar directly because
    // ContainerTitleBar has float/close signals tied to
    // ContainerWidget lifecycle that don't apply to a modal dialog.
    auto* titleBar = new QWidget(dlg);
    titleBar->setObjectName("editorFramelessTitleBar");
    titleBar->setFixedHeight(18);
    titleBar->setVisible(frameless);
    titleBar->setAttribute(Qt::WA_StyledBackground, true);
    AetherSDR::ThemeManager::instance().applyStyleSheet(titleBar, "QWidget { background: qlineargradient(x1:0,y1:0,x2:0,y2:1,"
        "stop:0 {{color.background.3}}, stop:0.5 {{color.background.2}}, stop:1 {{color.background.1}}); "
        "border-bottom: 1px solid {{color.border.subtle}}; }");
    titleBar->setCursor(Qt::OpenHandCursor);
    auto* tbLayout = new QHBoxLayout(titleBar);
    tbLayout->setContentsMargins(6, 0, 2, 0);
    tbLayout->setSpacing(4);
    auto* tbTitle = new QLabel(tr("Quindar Tones"), titleBar);
    AetherSDR::ThemeManager::instance().applyStyleSheet(tbTitle,
        "QLabel { background: transparent; color: {{color.text.primary}};"
        " font-size: 10px; font-weight: bold; }");
    tbLayout->addWidget(tbTitle);
    tbLayout->addStretch();
    auto* tbCloseBtn = new QPushButton(QString::fromUtf8("\xc3\x97"), titleBar);
    tbCloseBtn->setFixedSize(16, 16);
    AetherSDR::ThemeManager::instance().applyStyleSheet(tbCloseBtn, "QPushButton { background: transparent; border: none;"
        " color: {{color.text.primary}}; font-size: 11px; font-weight: bold;"
        " padding: 0px 4px; }"
        "QPushButton:hover { color: {{color.text.primary}}; }");
    tbCloseBtn->setCursor(Qt::ArrowCursor);
    tbCloseBtn->setToolTip(tr("Close"));
    connect(tbCloseBtn, &QPushButton::clicked, dlg, &QDialog::accept);
    tbLayout->addWidget(tbCloseBtn);

    // Drag-to-move via the shared frameless move helper.  Single inline
    // event filter installed on the bar + label so a left-press anywhere
    // on the title (not the close button) moves the dialog.
    struct MoveFilter : public QObject {
        QWidget* host;
        explicit MoveFilter(QWidget* h) : QObject(h), host(h) {}
        bool eventFilter(QObject* /*o*/, QEvent* ev) override {
            if (ev->type() == QEvent::MouseMove) {
                return FramelessMoveHelper::move(host, static_cast<QMouseEvent*>(ev));
            }
            if (ev->type() == QEvent::MouseButtonRelease) {
                return FramelessMoveHelper::finish(host, static_cast<QMouseEvent*>(ev));
            }
            if (ev->type() == QEvent::MouseButtonPress) {
                auto* me = static_cast<QMouseEvent*>(ev);
                return FramelessMoveHelper::start(host, me);
            }
            return false;
        }
    };
    auto* mf = new MoveFilter(titleBar);
    titleBar->installEventFilter(mf);
    tbTitle->installEventFilter(mf);

    dlgRoot->addWidget(titleBar);

    // Body host — all the editor controls below use `outer` so the
    // existing layout code keeps working unchanged once this widget
    // owns the QVBoxLayout that was previously on the dialog itself.
    auto* bodyHost = new QWidget(dlg);
    auto* outer = new QVBoxLayout(bodyHost);
    outer->setContentsMargins(12, 12, 12, 12);
    outer->setSpacing(10);
    dlgRoot->addWidget(bodyHost);

    // ── Style segmented control ──
    auto* styleRow = new QHBoxLayout;
    styleRow->setSpacing(0);
    auto* styleLbl = new QLabel(tr("Style"), dlg);
    styleLbl->setMinimumWidth(48);
    auto* toneStyleBtn  = new QPushButton(tr("Tone"),  dlg);
    auto* morseStyleBtn = new QPushButton(tr("Morse"), dlg);
    toneStyleBtn->setCheckable(true);
    morseStyleBtn->setCheckable(true);
    const bool startMorse = (q->style() == ClientQuindarTone::Style::Morse);
    toneStyleBtn->setChecked(!startMorse);
    morseStyleBtn->setChecked(startMorse);
    styleRow->addWidget(styleLbl);
    styleRow->addWidget(toneStyleBtn);
    styleRow->addWidget(morseStyleBtn);
    styleRow->addStretch();
    outer->addLayout(styleRow);

    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(8);

    // Level
    auto* lvlSlider = new QSlider(Qt::Horizontal, dlg);
    applyPrimarySliderStyle(lvlSlider, QStringLiteral("color.accent.warning"));
    lvlSlider->setRange(-20, 0);
    lvlSlider->setValue(static_cast<int>(std::round(q->levelDb())));
    auto* lvlLbl = new QLabel(dlg);
    lvlLbl->setMinimumWidth(72);
    lvlLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    lvlLbl->setText(QString::number(q->levelDb(), 'f', 0) + " dBFS");
    connect(lvlSlider, &QSlider::valueChanged, dlg,
            [this, lvlLbl](int v) {
        if (auto* qt = m_audio->clientQuindarTone()) {
            qt->setLevelDb(static_cast<float>(v));
            m_audio->saveClientQuindarSettings();
        }
        lvlLbl->setText(QString::number(v) + " dBFS");
    });
    auto* lvlRow = new QHBoxLayout;
    lvlRow->addWidget(lvlSlider, 1);
    lvlRow->addWidget(lvlLbl);
    form->addRow(tr("Level"), lvlRow);

    // ── Tone fields ──
    auto* toneIntroSpin  = new QSpinBox(dlg);
    toneIntroSpin->setRange(2400, 2700);
    toneIntroSpin->setSuffix(" Hz");
    toneIntroSpin->setValue(static_cast<int>(std::round(q->introFreqHz())));
    auto* toneOutroSpin  = new QSpinBox(dlg);
    toneOutroSpin->setRange(2400, 2700);
    toneOutroSpin->setSuffix(" Hz");
    toneOutroSpin->setValue(static_cast<int>(std::round(q->outroFreqHz())));
    auto* toneDurSpin    = new QSpinBox(dlg);
    toneDurSpin->setRange(100, 500);
    toneDurSpin->setSuffix(" ms");
    toneDurSpin->setValue(q->durationMs());
    form->addRow(tr("Intro"),    toneIntroSpin);
    form->addRow(tr("Outro"),    toneOutroSpin);
    form->addRow(tr("Duration"), toneDurSpin);

    // ── Morse fields ──
    auto* morseWpmSpin = new QSpinBox(dlg);
    morseWpmSpin->setRange(20, 60);
    morseWpmSpin->setSuffix(" WPM");
    morseWpmSpin->setValue(q->morseWpm());
    auto* morsePitchSlider = new QSlider(Qt::Horizontal, dlg);
    applyPrimarySliderStyle(morsePitchSlider, QStringLiteral("color.accent.warning"));
    morsePitchSlider->setRange(400, 1200);
    morsePitchSlider->setValue(static_cast<int>(std::round(q->morsePitchHz())));
    auto* morsePitchLbl = new QLabel(dlg);
    morsePitchLbl->setMinimumWidth(72);
    morsePitchLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    morsePitchLbl->setText(QString::number(q->morsePitchHz(), 'f', 0) + " Hz");
    auto* morsePitchRow = new QHBoxLayout;
    morsePitchRow->addWidget(morsePitchSlider, 1);
    morsePitchRow->addWidget(morsePitchLbl);
    form->addRow(tr("WPM"),   morseWpmSpin);
    form->addRow(tr("Pitch"), morsePitchRow);

    outer->addLayout(form);

    // ── Test + Done row ──
    auto* testRow = new QHBoxLayout;
    auto* testIntroBtn = new QPushButton(tr("▶ Test intro"), dlg);
    auto* testOutroBtn = new QPushButton(tr("▶ Test outro"), dlg);
    auto* doneBtn      = new QPushButton(tr("Done"),         dlg);
    doneBtn->setDefault(true);
    testRow->addWidget(testIntroBtn);
    testRow->addWidget(testOutroBtn);
    testRow->addStretch();
    testRow->addWidget(doneBtn);
    outer->addLayout(testRow);


    auto refreshFieldsForStyle = [=]() {
        const bool morse = morseStyleBtn->isChecked();
        toneIntroSpin->setEnabled(!morse);
        toneOutroSpin->setEnabled(!morse);
        toneDurSpin->setEnabled(!morse);
        morseWpmSpin->setEnabled(morse);
        morsePitchSlider->setEnabled(morse);
        morsePitchLbl->setEnabled(morse);
    };
    refreshFieldsForStyle();

    auto setStyle = [=, this](bool morse) {
        toneStyleBtn->setChecked(!morse);
        morseStyleBtn->setChecked(morse);
        if (auto* qt = m_audio->clientQuindarTone()) {
            qt->setStyle(morse ? ClientQuindarTone::Style::Morse
                               : ClientQuindarTone::Style::Tone);
            m_audio->saveClientQuindarSettings();
        }
        refreshFieldsForStyle();
    };
    connect(toneStyleBtn,  &QPushButton::clicked, dlg, [=]() { setStyle(false); });
    connect(morseStyleBtn, &QPushButton::clicked, dlg, [=]() { setStyle(true);  });

    connect(toneIntroSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            dlg, [this](int v) {
        if (auto* qt = m_audio->clientQuindarTone()) {
            qt->setIntroFreqHz(static_cast<float>(v));
            m_audio->saveClientQuindarSettings();
        }
    });
    connect(toneOutroSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            dlg, [this](int v) {
        if (auto* qt = m_audio->clientQuindarTone()) {
            qt->setOutroFreqHz(static_cast<float>(v));
            m_audio->saveClientQuindarSettings();
        }
    });
    connect(toneDurSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            dlg, [this](int v) {
        if (auto* qt = m_audio->clientQuindarTone()) {
            qt->setDurationMs(v);
            m_audio->saveClientQuindarSettings();
        }
    });
    connect(morseWpmSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            dlg, [this](int v) {
        if (auto* qt = m_audio->clientQuindarTone()) {
            qt->setMorseWpm(v);
            m_audio->saveClientQuindarSettings();
        }
    });
    connect(morsePitchSlider, &QSlider::valueChanged, dlg,
            [this, morsePitchLbl](int v) {
        if (auto* qt = m_audio->clientQuindarTone()) {
            qt->setMorsePitchHz(static_cast<float>(v));
            m_audio->saveClientQuindarSettings();
        }
        morsePitchLbl->setText(QString::number(v) + " Hz");
    });

    // Test buttons drive the DSP module directly without flipping
    // MOX, so the user can audition the configured tone.  The
    // dedicated QuindarLocalSink runs on the operator's audio output
    // device whenever the engine has an RX stream open, so the
    // audition is audible immediately regardless of TX state.
    connect(testIntroBtn, &QPushButton::clicked, dlg, [this]() {
        if (auto* qt = m_audio->clientQuindarTone()) { qt->audition(true); }
    });
    connect(testOutroBtn, &QPushButton::clicked, dlg, [this]() {
        if (auto* qt = m_audio->clientQuindarTone()) { qt->audition(false); }
    });

    connect(doneBtn, &QPushButton::clicked, dlg, &QDialog::accept);

    dlg->resize(380, 280);
    dlg->show();
}

void StripFinalOutputPanel::tickMeters()
{
    if (!m_audio) return;
    auto* lim = m_audio->clientFinalLimiterTx();
    if (!lim) return;

    const float outPeak  = lim->outputPeakDb();
    const float outRms   = lim->outputRmsDb();
    const float gr       = lim->gainReductionDb();
    const bool  active   = lim->active();
    const float activity = lim->limiterActivityPct();
    const quint64 clipCount = lim->clipPreLimiterCount();

    // Feed the smoothers in normalised [0, 1] space — setTarget every
    // tick with the latest accessor value, no "only rise" guard.  The
    // smoother's asymmetric attack/release does the right thing on
    // its own (matches ClientCompMeter, ClientCompApplet, etc.).
    // GR is mapped via -gr/30 so a 30 dB cut reads as a full bar
    // (matches the existing red-fill overlay scale in CeilingMeter).
    auto dbRatio = [](float db) {
        if (db <= kMeterMinDb) return 0.0f;
        if (db >= kMeterMaxDb) return 1.0f;
        return (db - kMeterMinDb) / (kMeterMaxDb - kMeterMinDb);
    };
    m_outPeakSmooth.setTarget(dbRatio(outPeak));
    m_outRmsSmooth.setTarget(dbRatio(outRms));
    m_grSmooth.setTarget(std::clamp(-gr / 30.0f, 0.0f, 1.0f));

    const qint64 dt = m_animClock.restart();
    m_outPeakSmooth.tick(dt);
    m_outRmsSmooth.tick(dt);
    m_grSmooth.tick(dt);

    constexpr float kRange = kMeterMaxDb - kMeterMinDb;
    m_outPeakDb = kMeterMinDb + m_outPeakSmooth.value() * kRange;
    m_outRmsDb  = kMeterMinDb + m_outRmsSmooth.value()  * kRange;
    m_grDb      = -m_grSmooth.value() * 30.0f;

    m_active = active;

    // OVR latch — clip count is monotonic; any increase since last
    // tick lights the LED for ~1.5 s.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (clipCount > m_lastClipCount) {
        m_ovrLatchUntilMs = nowMs + 1500;
        m_lastClipCount = clipCount;
    }
    const bool ovrActive = nowMs < m_ovrLatchUntilMs;

    auto fmtDb = [](float v) {
        if (v <= -100.0f) return QString("-∞");
        return QString::number(v, 'f', 1);
    };
    // Peak-hold latches worst-case-since-engaged (#2887). PK / RMS
    // hold the MAX; GR holds the most-negative (largest reduction).
    // CRST always tracks live so the operator can see adjustments
    // land in real time — latching a single-transient worst-instant
    // value clamps CRST at an unrepresentative number that never
    // updates while the user is tuning. The held PK/RMS/GR remain
    // useful as reference points for the burst.
    const float liveCrest = m_outPeakDb - m_outRmsDb;
    if (m_holdEnabled) {
        if (m_outPeakDb > m_holdPkDb)  m_holdPkDb  = m_outPeakDb;
        if (m_outRmsDb  > m_holdRmsDb) m_holdRmsDb = m_outRmsDb;
        if (m_grDb      < m_holdGrDb)  m_holdGrDb  = m_grDb;
    }
    const float showPk    = m_holdEnabled ? m_holdPkDb  : m_outPeakDb;
    const float showRms   = m_holdEnabled ? m_holdRmsDb : m_outRmsDb;
    const float showGr    = m_holdEnabled ? m_holdGrDb  : m_grDb;

    // Throttle text updates to the project-canonical 10 Hz readout
    // cadence (kMeterReadoutUpdateMs) so digits are readable while
    // the bars below them animate smoothly at the underlying 125 Hz
    // smoother rate.
    if (nowMs - m_lastReadoutUpdateMs >= kMeterReadoutUpdateMs) {
        m_lastReadoutUpdateMs = nowMs;
        if (m_pkValue)    m_pkValue->setText(fmtDb(showPk));
        if (m_rmsValue)   m_rmsValue->setText(fmtDb(showRms));
        if (m_grValue)    m_grValue->setText(fmtDb(showGr > -0.05f ? 0.0f : showGr));
        if (m_crestValue) m_crestValue->setText(QString::number(liveCrest, 'f', 1));
    }

    // The lamps, restyled when they change.
    if (m_ovrLed && ovrActive != m_ovrLit) {
        m_ovrLit = ovrActive;
        stagelight::styleLamp(m_ovrLed, ovrActive, QStringLiteral("color.canon.danger"));
    }
    if (m_activityLbl) {
        const int pct = static_cast<int>(std::clamp(activity, 0.0f, 1.0f) * 100.0f);
        const QString text = QString("Lim: %1%").arg(pct);
        if (m_activityLbl->text() != text) m_activityLbl->setText(text);
        const int tier = pct > 90 ? 2 : pct > 50 ? 1 : 0;
        if (tier != m_activityTier) {
            m_activityTier = tier;
            styleActivity(m_activityLbl, tier);
        }
    }
    if (auto* meter = dynamic_cast<CeilingMeter*>(m_meter)) {
        // The raw peak feeds the hold mark, so that one block's clamp shows.
        meter->setLevels(m_outPeakDb, outPeak, lim->ceilingDb());
    }
    if (m_view) {
        m_view->syncSettings();
    }
    if (m_limitLed && m_active != m_limitLit) {
        m_limitLit = m_active;
        stagelight::styleLamp(m_limitLed, m_active, QStringLiteral("color.meter.gainReductionText"));
    }
}

void StripFinalOutputPanel::setQuindarActive(bool active)
{
    if (m_quinActive == active) return;
    m_quinActive = active;
    if (!m_quinBtn) return;

    // Filled while a Quindar tone sounds. Only on a change, twice per PTT.
    if (active) {
        ThemeManager::instance().applyStyleSheet(m_quinBtn,
            "QPushButton { background: {{color.canon.danger}}; color: {{color.canon.ground}};"
            " border: 1px solid {{color.canon.danger}}; border-radius: 6px; font-size: 10px;"
            " font-weight: 600; padding: 1px 3px; }"
            "QPushButton:focus { border: 2px solid {{color.canon.ink}}; padding: 0px 2px; }");
    } else {
        stagelight::styleChip(m_quinBtn, QStringLiteral("color.canon.danger"));
    }
}

} // namespace AetherSDR
