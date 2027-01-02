#include "gui/AgcCalibrationDialog.h"

#include "gui/CanonIndicators.h"
#include "core/AudioEngine.h"
#include "core/ThemeManager.h"
#include "core/TciServer.h"
#include "models/MeterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"

#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include "ScopedChildWidget.h"
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

// The style guide's canon vocabulary (RFC #6226), as the RX and TX Settings
// dialogs and AetherGPS use it: transparent over CanonWindow's ground, the
// mode line in ink, the hint muted, buttons and the target field on control.
constexpr const char* kAgcCalibrationStyle = R"(
QWidget {
    color: {{color.canon.inkSoft}};
    background: transparent;
}
QLabel {
    background: transparent;
}
QLabel[agcRole='mode'] {
    color: {{color.canon.ink}};
    font-weight: 600;
}
QLabel[agcRole='result'] {
    color: {{color.canon.cyan}};
    font-weight: 600;
}
QLabel[agcRole='hint'],
QLabel[agcRole='source'] {
    color: {{color.canon.muted}};
}
QPushButton {
    color: {{color.canon.keyInk|color.canon.cyan}};
    background: {{color.canon.key|color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: {{sizing.key.radius|4}}px;
    padding: 5px 12px;
    font-weight: 600;
}
QPushButton:hover {
    background: {{color.canon.key|color.canon.nested}};
    color: {{color.canon.aqua}};
}
QPushButton:focus {
    border-color: {{color.canon.aqua}};
}
QPushButton:disabled {
    color: {{color.canon.muted}};
    border-color: {{color.canon.line}};
    background: transparent;
}
QAbstractSpinBox {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 3px 6px;
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
QAbstractSpinBox:focus {
    border-color: {{color.canon.aqua}};
}
QComboBox {
    color: {{color.canon.ink}};
    background: {{color.canon.control}};
    border: 1px solid {{color.canon.lineHi}};
    border-radius: 4px;
    padding: 4px 8px;
}
QComboBox:hover, QComboBox:focus {
    border-color: {{color.canon.aqua}};
}
QComboBox::drop-down {
    border: 0;
    width: 18px;
}
QComboBox QAbstractItemView {
    color: {{color.canon.inkSoft}};
    background: {{color.canon.nested}};
    border: 1px solid {{color.canon.lineHi}};
    selection-background-color: {{color.canon.cyan}};
    selection-color: {{color.canon.onAccent}};
}
)";

} // namespace

// ===========================================================================
// AgcCurveWidget
// ===========================================================================

AgcCurveWidget::AgcCurveWidget(QWidget* parent)
    : QWidget(parent)
{
    setMinimumSize(360, 200);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
            this, qOverload<>(&QWidget::update));
}

void AgcCurveWidget::setCurve(const QVector<AgcTCalibrator::Point>& pts)
{
    m_pts = pts;
    update();
}

void AgcCurveWidget::setCurrentValue(int value)
{
    if (m_current != value) {
        m_current = value;
        update();
    }
}

void AgcCurveWidget::setRecommended(int value, bool isKnee)
{
    m_recommended = value;
    m_recIsKnee = isKnee;
    update();
}

void AgcCurveWidget::setStrategy(AgcTCalibrator::Strategy s)
{
    if (m_strategy != s) {
        m_strategy = s;
        update();
    }
}

void AgcCurveWidget::setTargetDb(float db)
{
    m_targetDb = db;
    update();
}

void AgcCurveWidget::clear()
{
    m_pts.clear();
    m_current = -1;
    m_recommended = -1;
    update();
}

void AgcCurveWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const ThemeManager& tm = ThemeManager::instance();
    const auto canon = [&](const char* name) {
        return tm.color(this, QStringLiteral("color.canon.") + QLatin1String(name));
    };

    const QRectF full = rect();
    const qreal padL = 8.0, padR = 8.0, padT = 8.0, padB = 18.0;
    const QRectF plot(full.left() + padL, full.top() + padT,
                      full.width() - padL - padR, full.height() - padT - padB);

    p.setPen(QPen(canon("line"), 1.0));
    p.setBrush(canon("nested"));
    p.drawRoundedRect(full.adjusted(0.5, 0.5, -0.5, -0.5), 7.0, 7.0);
    p.setPen(QPen(canon("grid"), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRect(plot);

    auto xForValue = [&](int v) {
        return plot.left() + (v / 100.0) * plot.width();
    };

    // Y range from data (audio-noise dB), with padding; fall back to a default.
    float yMin = -90.0f, yMax = 0.0f;
    if (!m_pts.isEmpty()) {
        yMin = yMax = m_pts.first().rmsDb;
        for (const auto& pt : m_pts) {
            yMin = std::min(yMin, pt.rmsDb);
            yMax = std::max(yMax, pt.rmsDb);
        }
        const float span = std::max(6.0f, yMax - yMin);
        yMin -= span * 0.12f;
        yMax += span * 0.12f;
    }
    auto yForDb = [&](float db) {
        const float t = (db - yMin) / std::max(1e-3f, (yMax - yMin));
        return plot.bottom() - t * plot.height();
    };

    // AGC-off target line.
    if (m_strategy == AgcTCalibrator::Strategy::TargetLevel
        && m_targetDb >= yMin && m_targetDb <= yMax) {
        p.setPen(QPen(canon("aqua"), 1.0, Qt::DashLine));
        const qreal y = yForDb(m_targetDb);
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
    }

    // Curve.
    if (m_pts.size() >= 2) {
        QPainterPath path;
        path.moveTo(xForValue(m_pts.first().value), yForDb(m_pts.first().rmsDb));
        for (int i = 1; i < m_pts.size(); ++i) {
            path.lineTo(xForValue(m_pts[i].value), yForDb(m_pts[i].rmsDb));
        }
        p.setPen(QPen(canon("cyan"), 2.0));
        p.drawPath(path);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(canon("aqua"));
    for (const auto& pt : m_pts) {
        p.drawEllipse(QPointF(xForValue(pt.value), yForDb(pt.rmsDb)), 2.0, 2.0);
    }

    // Recommended / knee marker.
    if (m_recommended >= 0) {
        const qreal x = xForValue(m_recommended);
        const QColor knee = canon("sparkGold");
        p.setPen(QPen(knee, 2.0));
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        p.setPen(knee);
        p.drawText(QPointF(std::min(x + 4, plot.right() - 70), plot.top() + 12),
                   m_recIsKnee ? QStringLiteral("knee %1").arg(m_recommended)
                               : QStringLiteral("target %1").arg(m_recommended));
    }

    // Current value marker.
    if (m_current >= 0) {
        const qreal x = xForValue(m_current);
        p.setPen(QPen(canon("ink"), 1.0, Qt::DotLine));
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
    }

    // X axis labels.
    p.setPen(canon("muted"));
    p.drawText(QPointF(plot.left(), plot.bottom() + 14), QStringLiteral("0"));
    p.drawText(QPointF(plot.right() - 24, plot.bottom() + 14), QStringLiteral("100"));
    p.drawText(QPointF(plot.center().x() - 30, plot.bottom() + 14),
               QStringLiteral("AGC-T"));
}

// ===========================================================================
// AgcCalibrationDialog
// ===========================================================================

AgcCalibrationDialog::AgcCalibrationDialog(RadioModel* radio,
                                           AudioEngine* audio,
                                           TciServer* tci,
                                           NoiseFloorFn noiseFloorFn,
                                           QWidget* parent)
    : CanonWindow(QStringLiteral("AGC-T Calibration"), parent),
      m_radio(radio), m_audio(audio), m_tci(tci), m_noiseFloorFn(std::move(noiseFloorFn))
{
    setObjectName(QStringLiteral("agcCalibrationDialog"));
    theme::setContainer(this, QStringLiteral("canon/agcCalibration"));
    // The canon header adds about 40 px to the old 460x420.
    setMinimumSize(420, 400);
    resize(460, 460);
    applyCanonSheet(bodyWidget(), [] {
        return QString::fromLatin1(kAgcCalibrationStyle);
    });

    auto* body = new QVBoxLayout(bodyWidget());
    body->setContentsMargins(14, 12, 14, 14);
    body->setSpacing(8);
    body->addWidget(makeCanonHeader(QStringLiteral("AGC-T Calibration")));

    // Slice selector — visible only when more than one receiver is open.
    // Lets the operator switch calibration target without leaving the dialog.
    m_sliceCombo = new QComboBox(this);
    m_sliceCombo->setToolTip(tr("Select which receiver to calibrate"));
    m_sliceCombo->setAccessibleName(tr("Calibration receiver"));
    body->addWidget(m_sliceCombo);
    connect(m_sliceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
        if (index < 0) return;
        const int sliceId = m_sliceCombo->itemData(index).toInt();
        if (SliceModel* s = m_radio->slice(sliceId); s && s != m_slice) {
            setSlice(s);
        }
    });
    // While the radio can still be told: puts the value back.
    connect(m_radio, &RadioModel::aboutToDisconnect, this, [this] {
        if (m_engine.isRunning()) { m_engine.stop(); }
    });
    connect(m_radio, &RadioModel::sliceAdded,
            this, [this](SliceModel*) { refreshSliceCombo(); });
    connect(m_radio, &RadioModel::sliceRemoved,
            this, [this](int sliceId) {
        // sliceRemoved fires before deleteLater(), so QPointer is still live here.
        // Match on the id — don't wait for the pointer to null.
        if (!m_slice || m_slice->sliceId() == sliceId) {
            // m_slices has already been updated, so remaining excludes the removed slice.
            const QList<SliceModel*> remaining = m_radio->slices();
            setSlice(remaining.isEmpty() ? nullptr : remaining.first());
        }
        refreshSliceCombo();
    });
    // slotOccupancyChanged fires on reconnect reclaim paths where RadioModel
    // re-acquires existing slots without emitting sliceAdded.  Without this
    // connection the combo would be stale after a radio reconnect cycle.
    connect(m_radio, &RadioModel::slotOccupancyChanged,
            this, [this](int) { refreshSliceCombo(); });
    refreshSliceCombo();

    m_modeLabel = new QLabel(this);
    m_modeLabel->setProperty("agcRole", QStringLiteral("mode"));
    m_modeLabel->setWordWrap(true);
    m_sourceLabel = new QLabel(this);
    m_sourceLabel->setProperty("agcRole", QStringLiteral("source"));
    m_sourceLabel->setWordWrap(true);
    m_quietLabel = new QLabel(this);
    m_quietLabel->setWordWrap(true);
    body->addWidget(m_modeLabel);
    body->addWidget(m_sourceLabel);
    body->addWidget(m_quietLabel);

    m_curve = new AgcCurveWidget(this);
    body->addWidget(m_curve, 1);

    m_recLabel = new QLabel(this);
    m_recLabel->setProperty("agcRole", QStringLiteral("result"));
    body->addWidget(m_recLabel);

    // AGC-off advanced: comfortable-noise target.
    m_targetRow = new QWidget(this);
    auto* targetLayout = new QHBoxLayout(m_targetRow);
    targetLayout->setContentsMargins(0, 0, 0, 0);
    targetLayout->addWidget(new QLabel(QStringLiteral("Target audio noise (dB):"), m_targetRow));
    m_targetSpin = new QDoubleSpinBox(m_targetRow);
    m_targetSpin->setRange(-80.0, 0.0);
    m_targetSpin->setSingleStep(1.0);
    m_targetSpin->setValue(m_engine.targetLevelDb());
    targetLayout->addWidget(m_targetSpin);
    targetLayout->addStretch(1);
    body->addWidget(m_targetRow);
    connect(m_targetSpin, &QDoubleSpinBox::valueChanged, this, [this](double v) {
        m_engine.setTargetLevelDb(static_cast<float>(v));
        m_curve->setTargetDb(static_cast<float>(v));
    });

    auto* buttons = new QHBoxLayout;
    m_startStopBtn = new QPushButton(QStringLiteral("Auto Sweep"), this);
    m_applyBtn = new QPushButton(QStringLiteral("Apply"), this);
    m_applyBtn->setEnabled(false);
    buttons->addWidget(m_startStopBtn);
    buttons->addStretch(1);
    buttons->addWidget(m_applyBtn);
    body->addLayout(buttons);

    m_hintLabel = new QLabel(
        QStringLiteral("Tune to a clear spot, then Auto Sweep — or move the AGC-T "
                       "slider and watch where the noise bends."), this);
    m_hintLabel->setProperty("agcRole", QStringLiteral("hint"));
    m_hintLabel->setWordWrap(true);
    body->addWidget(m_hintLabel);

    connect(m_startStopBtn, &QPushButton::clicked, this, &AgcCalibrationDialog::onStartStop);
    connect(m_applyBtn, &QPushButton::clicked, this, &AgcCalibrationDialog::onApply);

    // Engine wiring.
    connect(&m_engine, &AgcTCalibrator::started, this, &AgcCalibrationDialog::onStarted);
    connect(&m_engine, &AgcTCalibrator::progress, this, &AgcCalibrationDialog::onProgress);
    connect(&m_engine, &AgcTCalibrator::pointAdded, this, &AgcCalibrationDialog::onPointAdded);
    connect(&m_engine, &AgcTCalibrator::recommendation, this, &AgcCalibrationDialog::onRecommendation);
    connect(&m_engine, &AgcTCalibrator::quietSpotStatus, this, &AgcCalibrationDialog::onQuietSpot);
    connect(&m_engine, &AgcTCalibrator::finished, this, &AgcCalibrationDialog::onFinished);
    connect(&m_engine, &AgcTCalibrator::noAudio, this, [this] {
        // After onFinished(), which set "Calibration stopped." and re-latched
        // m_tciActive from the live mode. Name the source the sweep used.
        m_recShowsRecommendation = false;
        if (m_sweepTciActive) {
            m_recLabel->setText(tr("Stopped: no TCI audio. Is your TCI client receiving on this slice?"));
        } else {
            m_recLabel->setText(tr("Stopped: no audio on this computer. Is PC Audio on?"));
        }
    });
    connect(&m_engine, &AgcTCalibrator::noKnee, this, [this] {
        m_recShowsRecommendation = false;
        m_recLabel->setText(tr("No knee found, AGC-T unchanged. Is the slice muted?"));
    });
    connect(&m_engine, &AgcTCalibrator::manualNoAudio, this, [this] {
        // A manual move recorded nothing. Nothing stopped, and the point it
        // skipped leaves any recommendation on show still valid.
        if (m_recShowsRecommendation && m_engine.hasRecommendation()) {
            return;
        }
        if (m_tciActive) {
            m_recLabel->setText(tr("No TCI audio yet. Is your TCI client receiving on this slice?"));
        } else {
            m_recLabel->setText(tr("No audio on this computer yet. Is PC Audio on?"));
        }
    });

    // A subscription or DAX route change can affect this slice's source.
    // updateModeUi() rewires only while idle so a sweep keeps its source.
    if (m_tci) {
        connect(m_tci, &TciServer::clientsChanged, this, &AgcCalibrationDialog::updateModeUi);
        connect(m_tci, &TciServer::rxBindingsChanged, this, &AgcCalibrationDialog::updateModeUi);
    }

    // S-meter feed is always from the radio model regardless of audio source.
    if (m_radio) {
        connect(&m_radio->meterModel(), &MeterModel::sLevelChanged,
                &m_engine, &AgcTCalibrator::onSLevel);
    }

    // Periodically feed the measured RF noise floor for the quiet-spot guard.
    m_floorTimer = new QTimer(this);
    m_floorTimer->setInterval(500);
    connect(m_floorTimer, &QTimer::timeout, this, &AgcCalibrationDialog::pollNoiseFloor);
    m_floorTimer->start();

    updateModeUi();
}

AgcCalibrationDialog::~AgcCalibrationDialog()
{
    // Destroyed without a close (the app quitting): put the AGC-T back too.
    // stop() reaches onFinished(), which rewires the audio source, so this
    // runs before the disconnect below.
    if (m_engine.isRunning()) {
        m_engine.stop();
    }
    // Sever the audio source connection before m_engine is destroyed as a
    // member. Without this, the AudioEngine audio thread can emit levelChanged
    // concurrently with m_engine's destructor, causing a race on m_engine's
    // QObject state (manifests as a crash in QTimer::~QTimer).
    disconnect(m_audioConn);
    m_audioConn = {};
}

void AgcCalibrationDialog::done(int result)
{
    if (m_engine.isRunning()) {
        m_engine.stop(); // restores the original value
    }
    CanonWindow::done(result);
}

void AgcCalibrationDialog::setSlice(SliceModel* slice)
{
    if (m_slice == slice) {
        // Reconnect can reclaim the same object with a new session generation.
        m_engine.setSlice(slice);
        updateModeUi();
        refreshFromSlice();
        return;
    }
    if (m_slice) {
        disconnectSlice(m_slice);
    }
    m_slice = slice;
    // Keep the combo in sync when the active pan changes externally
    // (e.g. Tools menu re-invoked while the dialog is already open).
    if (m_sliceCombo && m_slice) {
        const QSignalBlocker blocker(m_sliceCombo);
        const int idx = m_sliceCombo->findData(m_slice->sliceId());
        if (idx >= 0) m_sliceCombo->setCurrentIndex(idx);
    }
    m_engine.setSlice(slice);
    if (m_slice) {
        connectSlice(m_slice);
    }
    m_curve->clear();
    m_applyBtn->setEnabled(false);
    updateModeUi();
    refreshFromSlice();
}

void AgcCalibrationDialog::refreshSliceCombo()
{
    if (!m_sliceCombo) return;
    const QSignalBlocker blocker(m_sliceCombo);
    m_sliceCombo->clear();
    const QList<SliceModel*> slices = m_radio->slices();
    for (SliceModel* s : slices) {
        m_sliceCombo->addItem(tr("Slice %1").arg(QChar('A' + s->sliceId())),
                              s->sliceId());
    }
    if (m_slice) {
        const int idx = m_sliceCombo->findData(m_slice->sliceId());
        if (idx >= 0) m_sliceCombo->setCurrentIndex(idx);
    }
    // Hide when there is only one receiver — no choice to present.
    m_sliceCombo->setVisible(slices.size() > 1);
}

void AgcCalibrationDialog::connectSlice(SliceModel* slice)
{
    connect(slice, &SliceModel::agcThresholdModeChanged,
            this, &AgcCalibrationDialog::updateModeUi);
    connect(slice, &SliceModel::externalReceiveReplacementChanged,
            this, &AgcCalibrationDialog::updateModeUi);
    connect(slice, &SliceModel::agcModeChanged, this, &AgcCalibrationDialog::stopIfAgcChanged);
    connect(slice, &SliceModel::agcModeChanged, this, &AgcCalibrationDialog::updateModeUi);
    connect(slice, &SliceModel::externalReceiveAgcModeChanged,
            this, &AgcCalibrationDialog::updateModeUi);
    // Source label (TCI vs PC Audio) depends on the slice mode and DAX channel.
    connect(slice, &SliceModel::modeChanged,
            this, &AgcCalibrationDialog::updateModeUi);
    connect(slice, &SliceModel::daxChannelChanged,
            this, &AgcCalibrationDialog::updateModeUi);
    connect(slice, &SliceModel::agcThresholdChanged, &m_engine, &AgcTCalibrator::onValueChanged);
    connect(slice, &SliceModel::agcOffLevelChanged, &m_engine, &AgcTCalibrator::onValueChanged);
    connect(slice, &SliceModel::agcThresholdChanged, this, &AgcCalibrationDialog::refreshFromSlice);
    connect(slice, &SliceModel::agcOffLevelChanged, this, &AgcCalibrationDialog::refreshFromSlice);
}

void AgcCalibrationDialog::disconnectSlice(SliceModel* slice)
{
    disconnect(slice, nullptr, &m_engine, nullptr);
    disconnect(slice, nullptr, this, nullptr);
}

int AgcCalibrationDialog::liveValue() const
{
    if (!m_slice) {
        return -1;
    }
    if (m_slice->externalReceiveReplacementActive()) {
        return m_slice->receiveAgcMode() == QStringLiteral("off")
                   ? m_slice->receiveAgcOffLevel()
                   : m_slice->receiveAgcThreshold();
    }
    return m_slice->agcMode() == QStringLiteral("off")
               ? m_slice->agcOffLevel()
               : m_slice->agcThreshold();
}

bool AgcCalibrationDialog::isTciMode() const
{
    // daxChannel() >= 1 required: host-demodulating backends (HL2, etc.) and
    // Flex slices with no DAX channel assigned leave m_daxChannel at 0, so the
    // rxLevel channel-match can never fire. Fall back to PC Audio for them.
    // AGC Off (TargetLevel strategy) always uses PC Audio regardless of mode:
    // the target-level solve runs against a fixed −28 dB reference calibrated
    // on the PC Audio path.
    if (!m_tci || !m_slice || m_slice->daxChannel() < 1
            || m_slice->agcMode() == QStringLiteral("off")) {
        return false;
    }
    const QString& m = m_slice->mode();
    return (m == QStringLiteral("DIGU") || m == QStringLiteral("DIGL"))
        && tciAudioAvailable();
}

bool AgcCalibrationDialog::tciDeliversAudio(bool running,
                                            const QVector<TciClientInfo>& clients, int receiver)
{
    return running && receiver >= 0
        && std::any_of(clients.cbegin(), clients.cend(),
                       [receiver](const TciClientInfo& client) {
                           return client.audio && (client.audioReceiver < 0 || client.audioReceiver == receiver);
                       });
}

void AgcCalibrationDialog::setTciAudioProbe(TciAudioProbe probe)
{
    m_tciAudioProbe = std::move(probe);
    updateModeUi();
}

bool AgcCalibrationDialog::tciAudioAvailable() const
{
    if (m_tciAudioProbe) {
        return m_tciAudioProbe();
    }
    return m_tci && tciDeliversAudio(m_tci->isRunning(), m_tci->connectedClients(),
                                     m_tci->daxAudioReceiverForSlice(m_slice));
}

void AgcCalibrationDialog::rewireAudioSource()
{
    // Connect (or re-connect) the appropriate audio source. Called whenever the
    // source might have changed: construction and mode change (both via
    // updateModeUi), sweep start, and sweep finish. Keeping audio connected at
    // all times means the manual slider path always has fresh RMS data, not
    // just during sweeps.
    // m_tciActive latches the result so labels name the wired source, not the
    // live mode (which can change mid-sweep without rewiring). (#7263)
    const bool wasTci = m_tciActive;
    m_tciActive = isTciMode();
    if (m_tciActive != wasTci) {
        // PC Audio is post-volume and TCI is pre-AF-gain: do not let the old
        // source's average carry into the new source's first points.
        m_engine.resetLevel();
    }
    disconnect(m_audioConn);
    m_audioConn = {};
    if (m_tciActive) {
        const int daxCh = m_slice->daxChannel(); // >= 1 guaranteed by isTciMode()
        m_audioConn = connect(m_tci, &TciServer::rxLevel,
                              this, [this, daxCh](int ch, float rms) {
            if (ch == daxCh) {
                m_engine.onAudioLevel(rms);
            }
        });
    } else if (m_audio) {
        m_audioConn = connect(m_audio, &AudioEngine::levelChanged,
                              this, [this](float rms) {
            m_engine.onAudioLevel(rms);
        });
    }
}

bool AgcCalibrationDialog::nrSuppressesCalibration() const
{
    if (m_tciActive) {
        // TCI audio never passes through AudioEngine, so client-side NR stages
        // (NR2/RN2/NR4/DFNR/MNR/BNR/NNR) do not affect the calibration tap.
        // Only radio-side NR (slice nr flag) matters here.
        return m_slice && m_slice->nrOn();
    }
    // PC Audio path: all NR stages post-NR levelChanged matter.
    if (m_audio && (m_audio->nr2Enabled() || m_audio->rn2Enabled()
                  || m_audio->nr4Enabled() || m_audio->dfnrEnabled()
                  || m_audio->mnrEnabled() || m_audio->nvAfxEnabled()
                  || m_audio->nnrEnabled())) {
        return true;
    }
    if (m_slice && m_slice->nrOn()) {
        return true;
    }
    return false;
}

void AgcCalibrationDialog::updateModeUi()
{
    // Rewire the audio source first so m_tciActive is current before any label
    // below reads it. Don't rewire mid-sweep; the sweep latched its source in
    // onStartStop() and must not switch sources until it finishes.
    if (!m_engine.isRunning()) {
        rewireAudioSource();
    }

    const bool externalReceive =
        m_slice && m_slice->externalReceiveReplacementActive();
    const QString mode = m_slice
        ? (externalReceive ? m_slice->receiveAgcMode() : m_slice->agcMode())
        : QString();
    const bool off = mode == QStringLiteral("off");
    const AgcTCalibrator::Strategy s =
        off ? AgcTCalibrator::Strategy::TargetLevel : AgcTCalibrator::Strategy::Knee;
    m_curve->setStrategy(s);
    m_targetRow->setVisible(off);

    // If NR is active (client or radio), the levelChanged tap reads post-NR
    // audio and the AGC knee is masked. Warn in the hint label; the auto-sweep
    // start path also refuses to begin until NR is off.
    if (nrSuppressesCalibration() && m_hintLabel) {
        m_hintLabel->setText(m_tciActive
            ? tr("⚠ Disable radio-side Noise Reduction (NR) for accurate "
                 "calibration — NR crushes the noise floor the knee detector is "
                 "looking for.")
            : tr("⚠ Disable Noise Reduction (NR/NR2/RN2/NR4/DFNR/MNR/BNR/NNR) for accurate "
                 "calibration — NR crushes the noise floor the knee detector is "
                 "looking for."));
    } else if (m_hintLabel) {
        m_hintLabel->setText(QStringLiteral(
            "Tune to a clear spot, then Auto Sweep — or move the AGC-T "
            "slider and watch where the noise bends."));
    }

    // Update the audio source label regardless of slice state.
    if (m_sourceLabel) {
        if (m_tciActive) {
            m_sourceLabel->setText(tr("Audio source: TCI (DIGU/DIGL)"));
        } else if (m_tci && m_slice
                   && m_slice->agcMode() == QStringLiteral("off")
                   && (m_slice->mode() == QStringLiteral("DIGU")
                       || m_slice->mode() == QStringLiteral("DIGL"))) {
            // AGC Off (TargetLevel) always uses PC Audio regardless of mode or DAX channel.
            // Show this before the daxChannel < 1 branch so the user is not told to assign
            // a DAX channel when doing so would still not enable TCI.
            m_sourceLabel->setText(tr("Audio source: PC Audio (AGC Off always uses PC Audio)"));
        } else if (m_tci && m_slice && m_slice->daxChannel() < 1
                   && (m_slice->mode() == QStringLiteral("DIGU")
                       || m_slice->mode() == QStringLiteral("DIGL"))) {
            // Already in DIGU/DIGL but no DAX channel assigned — TCI can't fire.
            m_sourceLabel->setText(tr("Audio source: PC Audio (TCI needs a DAX channel in DIGU/DIGL)"));
        } else if (m_tci && m_slice
                   && (m_slice->mode() == QStringLiteral("DIGU")
                       || m_slice->mode() == QStringLiteral("DIGL"))) {
            m_sourceLabel->setText(tr("Audio source: PC Audio (no TCI client is receiving this slice's audio)"));
        } else if (m_tci) {
            m_sourceLabel->setText(tr("Audio source: PC Audio (switch to DIGU/DIGL with a DAX channel for TCI)"));
        } else {
            m_sourceLabel->setText(tr("Audio source: PC Audio"));
        }
    }

    if (!m_slice) {
        m_modeLabel->setText(QStringLiteral("No active slice."));
        m_startStopBtn->setEnabled(false);
        return;
    }
    if (externalReceive) {
        m_modeLabel->setText(QStringLiteral(
            "AGC-T calibration is available for Flex receive only."));
        m_startStopBtn->setEnabled(false);
        return;
    }
    if (!m_slice->agcCalibrationAllowed()) {
        const QString reason = tr("Select manual AGC-T on a current connected slice before calibrating.");
        m_modeLabel->setText(reason);
        m_startStopBtn->setEnabled(false);
        m_startStopBtn->setToolTip(reason);
        m_startStopBtn->setAccessibleDescription(reason);
        m_applyBtn->setEnabled(false);
        m_applyBtn->setToolTip(reason);
        m_applyBtn->setAccessibleDescription(reason);
        return;
    }
    m_startStopBtn->setEnabled(true);
    m_startStopBtn->setToolTip(QString());
    m_startStopBtn->setAccessibleDescription(QString());
    m_applyBtn->setToolTip(QString());
    m_applyBtn->setAccessibleDescription(QString());
    m_applyBtn->setEnabled(!m_engine.isRunning() && m_engine.hasRecommendation());
    if (off) {
        // isTciMode() returns false when agcMode == "off" (TargetLevel always
        // uses PC Audio), so there is no TCI branch here.
        m_modeLabel->setText(tr(
            "Calibrating radio AGC-T (agc_off_level) via PC Audio — "
            "finding a comfortable fixed gain. AGC is off; no knee in this mode."));
    } else {
        if (m_tciActive) {
            m_modeLabel->setText(tr(
                "Calibrating radio AGC-T (agc_threshold) via TCI audio (%1) — "
                "finding the knee just above the noise floor.")
                .arg(m_slice->mode()));
        } else {
            m_modeLabel->setText(tr(
                "Calibrating radio AGC-T (agc_threshold) via PC Audio (%1) — "
                "finding the knee just above the noise floor.")
                .arg(m_slice->mode()));
        }
    }

}

void AgcCalibrationDialog::refreshFromSlice()
{
    m_curve->setCurrentValue(liveValue());
}

void AgcCalibrationDialog::stopIfAgcChanged()
{
    if (!m_engine.isRunning() || !m_slice) {
        return;
    }
    // A sweep holds for one AGC: not with the radio's switched on or off under
    // it, and not once AetherAGC levels the audio it measures.
    const bool sweepsOffLevel = m_engine.strategy() == AgcTCalibrator::Strategy::TargetLevel;
    if (sweepsOffLevel != (m_slice->agcMode() == QStringLiteral("off"))
        || (m_audio && !m_sweepTciActive && m_audio->aetherAgcEnabled())) {
        m_engine.stop();  // puts the original value back
        m_recLabel->setText(tr("Calibration stopped: the AGC was changed."));
    }
}

void AgcCalibrationDialog::pollNoiseFloor()
{
    stopIfAgcChanged();
    if (!m_slice || !m_noiseFloorFn) {
        return;
    }
    const float floorDb = m_noiseFloorFn(m_slice);
    if (std::isfinite(floorDb)) {
        m_engine.setNoiseFloorDb(floorDb);
    }
}

void AgcCalibrationDialog::onStartStop()
{
    if (m_engine.isRunning()) {
        m_engine.stop(); // restores original value
        return;
    }
    if (!m_slice || !m_slice->agcCalibrationAllowed()) {
        updateModeUi();
        return;
    }
    // Latch the audio source for this sweep. rewireAudioSource() chooses TCI or
    // PC Audio from the current mode; calling it here, before the NR check and
    // startAutoSweep(), fixes the source for the entire sweep. DAX (TCI) is
    // pre-AF-gain and PC Audio is post-volume — they must not mix in one sweep.
    rewireAudioSource();

    // AetherAGC levels the audio this measures, and has the radio's AGC off.
    if (m_audio && !m_tciActive && m_audio->aetherAgcEnabled()) {
        ScopedChildWidget<QMessageBox> boxOwner(
            QMessageBox::Warning, tr("AetherAGC is on"),
            tr("Choose Radio AGC on AetherRX's AGC page, then try Auto Sweep again."),
            QMessageBox::Ok, this);
        boxOwner.get()->exec();
        return;
    }

    // Refuse to start while any NR stage is suppressing the calibration tap.
    // The user can disable NR and try again. Mirrors the quiet-spot guard
    // pattern in the engine and matches the in-hint warning text.
    if (nrSuppressesCalibration()) {
        const QString nrMsg = m_tciActive
            ? tr("Radio-side Noise Reduction (NR) is active and is crushing the "
                 "audio noise floor that the AGC knee detector measures. "
                 "Turn off NR on this slice, then try Auto Sweep again.")
            : tr("Noise Reduction is active and is crushing the audio noise "
                 "floor that the AGC knee detector measures. Turn off any of "
                 "NR / NR2 / RN2 / NR4 / DFNR / MNR / BNR / NNR, then try Auto Sweep "
                 "again.");
        ScopedChildWidget<QMessageBox> boxOwner(
            QMessageBox::Warning, QStringLiteral("Disable NR for AGC-T calibration"),
            nrMsg, QMessageBox::Ok, this);
        boxOwner.get()->exec();
        return;
    }
    m_sweepTciActive = m_tciActive;
    m_curve->clear();
    m_applyBtn->setEnabled(false);
    m_engine.startAutoSweep();
}

void AgcCalibrationDialog::onApply()
{
    m_engine.applyRecommendation();
}

void AgcCalibrationDialog::onStarted(AgcTCalibrator::Strategy strategy, int originalValue)
{
    Q_UNUSED(originalValue);
    m_curve->setStrategy(strategy);
    m_startStopBtn->setText(QStringLiteral("Stop"));
    m_applyBtn->setEnabled(false);
    m_recShowsRecommendation = false;
    m_recLabel->setText(QStringLiteral("Sweeping…"));
}

void AgcCalibrationDialog::onProgress(int currentValue, int percent)
{
    m_curve->setCurrentValue(currentValue);
    m_recShowsRecommendation = false;
    m_recLabel->setText(QStringLiteral("Sweeping… %1%").arg(percent));
}

void AgcCalibrationDialog::onPointAdded(int value, float rmsDb)
{
    Q_UNUSED(value);
    Q_UNUSED(rmsDb);
    m_curve->setCurve(m_engine.curve());
}

void AgcCalibrationDialog::onRecommendation(int value, bool isKnee)
{
    m_curve->setRecommended(value, isKnee);
    m_recShowsRecommendation = true;
    m_recLabel->setText(isKnee
        ? QStringLiteral("Recommended AGC-T (knee): %1").arg(value)
        : QStringLiteral("Recommended AGC-T (target): %1").arg(value));
    if (!m_engine.isRunning()) {
        m_applyBtn->setEnabled(true);
    }
}

void AgcCalibrationDialog::onQuietSpot(bool quiet, float marginDb)
{
    if (quiet) {
        m_quietLabel->setText(QStringLiteral("✓ Quiet spot (signal %1 dB over floor).")
                                  .arg(marginDb, 0, 'f', 1));
    } else {
        m_quietLabel->setText(QStringLiteral("⚠ Signal in passband (%1 dB over floor) "
                                             "— tune to a clear spot for best results.")
                                  .arg(marginDb, 0, 'f', 1));
    }
}

void AgcCalibrationDialog::onFinished(bool applied)
{
    // Sweep finished — rewire so the manual slider path keeps receiving audio.
    rewireAudioSource();

    m_startStopBtn->setText(QStringLiteral("Auto Sweep"));
    if (applied) {
        m_applyBtn->setEnabled(false);
        m_recShowsRecommendation = false;
        m_recLabel->setText(m_engine.hasRecommendation()
            ? QStringLiteral("Applied AGC-T = %1.").arg(m_engine.recommendedValue())
            : QStringLiteral("Applied."));
    } else if (m_engine.hasRecommendation()) {
        // Sweep done; recommendation applied to the radio but not yet confirmed.
        m_applyBtn->setEnabled(true);
    } else {
        m_applyBtn->setEnabled(false);
        m_curve->clear();
        m_recShowsRecommendation = false;
        m_recLabel->setText(tr("Calibration stopped."));
    }
    updateModeUi();
    refreshFromSlice();
}

} // namespace AetherSDR
