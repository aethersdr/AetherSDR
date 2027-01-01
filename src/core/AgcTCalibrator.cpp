#include "core/AgcTCalibrator.h"

#include "models/SliceModel.h"

#include <QLoggingCategory>

#include <algorithm>
#include <cmath>

Q_LOGGING_CATEGORY(lcAgcCal, "aether.agccal", QtWarningMsg)

namespace AetherSDR {

AgcTCalibrator::AgcTCalibrator(QObject* parent)
    : QObject(parent)
{
    m_stepTimer.setSingleShot(true);
    connect(&m_stepTimer, &QTimer::timeout, this, &AgcTCalibrator::onSweepStep);

    m_manualTimer.setSingleShot(true);
    connect(&m_manualTimer, &QTimer::timeout, this, &AgcTCalibrator::onManualSettle);
}

SliceModel* AgcTCalibrator::slice() const
{
    return m_slice.data();
}

void AgcTCalibrator::setSlice(SliceModel* slice)
{
    if (m_slice == slice
        && (!slice || m_sliceGeneration == slice->receiveSessionGeneration())) {
        return;
    }
    // Changing slices invalidates any in-flight calibration.
    if (m_running) {
        stop();
    }
    if (m_slice) {
        disconnect(m_slice, &SliceModel::agcThresholdModeChanged, this, nullptr);
        disconnect(m_slice, &SliceModel::externalReceiveReplacementChanged, this, nullptr);
    }
    m_slice = slice;
    m_sliceGeneration = slice ? slice->receiveSessionGeneration() : 0;
    if (slice) {
        const auto cancelIfUnavailable = [this] {
            if (!canWrite()) {
                cancelWithoutRestore();
            }
        };
        connect(slice, &SliceModel::agcThresholdModeChanged, this, cancelIfUnavailable);
        connect(slice, &SliceModel::externalReceiveReplacementChanged, this, cancelIfUnavailable);
    }
    m_originalValue = -1;
    clear();
}

AgcTCalibrator::Strategy AgcTCalibrator::strategy() const
{
    return useOffLevel() ? Strategy::TargetLevel : Strategy::Knee;
}

bool AgcTCalibrator::useOffLevel() const
{
    // A sweep stays on the property it started on: a mode change under it must
    // not send the threshold's original value to the off level.
    return m_sweptOffLevel.value_or(m_slice && m_slice->agcMode() == QStringLiteral("off"));
}

int AgcTCalibrator::currentValue() const
{
    if (!m_slice) {
        return 0;
    }
    return useOffLevel() ? m_slice->agcOffLevel() : m_slice->agcThreshold();
}

bool AgcTCalibrator::canWrite() const
{
    return m_slice && m_sliceGeneration == m_slice->receiveSessionGeneration()
        && m_slice->agcCalibrationAllowed();
}

void AgcTCalibrator::cancelWithoutRestore()
{
    const bool hadCalibration = m_running || m_auto || m_originalValue >= 0
        || m_recommended >= 0 || m_pendingManualValue >= 0 || !m_curve.isEmpty();
    m_stepTimer.stop();
    m_manualTimer.stop();
    m_running = false;
    m_auto = false;
    m_sweptOffLevel.reset();
    m_originalValue = -1;
    m_recommended = -1;
    m_pendingManualValue = -1;
    m_curve.clear();
    m_curveSwept = false;
    if (hadCalibration) {
        emit finished(false);
    }
}

void AgcTCalibrator::applyValue(int value)
{
    if (!canWrite()) {
        return;
    }
    value = std::clamp(value, 0, 100);
    // Before the write: an immediate echo re-enters onValueChanged from it.
    m_ownWriteValue = m_auto ? -1 : value;
    if (useOffLevel()) {
        m_slice->setAgcOffLevel(value);
    } else {
        m_slice->setAgcThresholdFromCalibration(value);
    }
}

float AgcTCalibrator::currentRmsDb() const
{
    const float rms = std::max(m_rmsEma, kRmsFloor);
    return 20.0f * std::log10(rms);
}

void AgcTCalibrator::resetLevel()
{
    m_rmsEma = 0.0f;
    m_haveRms = false;
}

// ---- live inputs ----------------------------------------------------------

void AgcTCalibrator::onAudioLevel(float rms)
{
    if (!std::isfinite(rms)) {
        return;
    }
    ++m_levelCount;
    rms = std::max(0.0f, rms);
    if (!m_haveRms) {
        m_rmsEma = rms;
        m_haveRms = true;
    } else {
        m_rmsEma = (1.0f - kRmsAlpha) * m_rmsEma + kRmsAlpha * rms;
    }
}

void AgcTCalibrator::onSLevel(int sliceIndex, float dbm)
{
    if (m_slice && sliceIndex != m_slice->sliceId()) {
        return;
    }
    if (!std::isfinite(dbm)) {
        return;
    }
    m_sLevelDbm = dbm;
    m_haveSLevel = true;
    evaluateQuietSpot();
}

void AgcTCalibrator::setNoiseFloorDb(float dbm)
{
    if (!std::isfinite(dbm)) {
        return;
    }
    m_noiseFloorDbm = dbm;
    m_haveFloor = true;
    evaluateQuietSpot();
}

void AgcTCalibrator::evaluateQuietSpot()
{
    if (!m_haveSLevel || !m_haveFloor) {
        return;
    }
    const float margin = m_sLevelDbm - m_noiseFloorDbm;
    emit quietSpotStatus(margin <= kQuietMarginDb, margin);
}

// ---- manual recording -----------------------------------------------------

void AgcTCalibrator::onValueChanged(int value)
{
    if (!canWrite()) {
        return;
    }
    if (m_auto) {
        return; // the sweep drives the value itself
    }
    // Debounce: record once the value has settled. Snapshot the level count
    // so onManualSettle can detect a silent audio source (same guard as sweep).
    // A value other than our own last write means that echo is not coming.
    m_pendingIsOwnEcho = m_ownWriteValue >= 0 && value == m_ownWriteValue;
    m_ownWriteValue = -1;
    m_pendingManualValue = std::clamp(value, 0, 100);
    m_levelCountAtManual = m_levelCount;
    m_manualTimer.start(std::max(120, m_settleMs));
}

void AgcTCalibrator::onManualSettle()
{
    if (!canWrite() || m_auto || m_pendingManualValue < 0) {
        return;
    }
    // Ours, not a move by the operator: the sweep's result stands.
    if (m_pendingIsOwnEcho) {
        m_pendingManualValue = -1;
        return;
    }
    // No audio level since the slider settled: recording would use a stale RMS
    // (silent TCI source or PC Audio off). Skip the point and signal the dialog.
    if (m_levelCount == m_levelCountAtManual) {
        m_pendingManualValue = -1;
        emit manualNoAudio();
        return;
    }
    recordPoint(m_pendingManualValue);
    m_pendingManualValue = -1;
    recompute();
}

// ---- auto sweep -----------------------------------------------------------

void AgcTCalibrator::startAutoSweep()
{
    if (!m_slice) {
        qCWarning(lcAgcCal) << "startAutoSweep with no slice";
        return;
    }
    if (!m_slice->agcCalibrationAllowed()) {
        qCWarning(lcAgcCal)
            << "startAutoSweep skipped: threshold calibration is unavailable";
        return;
    }
    if (m_running) {
        return;
    }
    m_sliceGeneration = m_slice->receiveSessionGeneration();
    m_originalValue = currentValue();
    m_recommended = -1;
    m_curve.clear();
    m_curveSwept = false;
    m_running = true;
    m_auto = true;
    m_sweptOffLevel = useOffLevel();
    // AGC off: the off level is a fixed gain, and the top of the range can clip
    // band noise on its own (ANAN's is 120 dB), so sweep up from 0 and stop at
    // the target. AGC on: the AGC holds the level, so sweep the whole range down.
    m_sweepUp = strategy() == Strategy::TargetLevel;
    m_sweepValue = m_sweepUp ? 0 : 100;

    m_levelCountAtApply = m_levelCount;
    applyValue(m_sweepValue);
    if (!m_running || !canWrite()) {
        cancelWithoutRestore();
        return;
    }
    emit started(strategy(), m_originalValue);
    emit progress(m_sweepValue, 0);
    if (!m_running || !canWrite()) {
        cancelWithoutRestore();
        return;
    }
    // Wait for the AGC to settle before sampling this first point.
    m_stepTimer.start(m_settleMs);
}

void AgcTCalibrator::onSweepStep()
{
    if (!m_running || !m_auto) {
        return;
    }
    if (!canWrite()) {
        cancelWithoutRestore();
        return;
    }
    // No level since this value was applied: AudioEngine is not playing (PC
    // Audio off), so every point would record the same stale RMS, the AGC-off
    // pass would never reach its target and would climb to 100, and the target
    // solve would then apply the first point.
    if (m_levelCount == m_levelCountAtApply) {
        qCWarning(lcAgcCal) << "auto sweep stopped: no audio level at" << m_sweepValue;
        stop(); // restores the original value, emits finished(false)
        // stop() clears m_auto before it restores, so the restore re-enters
        // onValueChanged as a manual edit and would record the stale reading
        // this guard just rejected. Drop it, and the part curve with it. Drop
        // the pending value too, or a later cancel counts it as a calibration
        // and emits a second finished(false).
        // This assumes the restore echoes at once, as it does on every backend
        // but RTL-SDR (ReceiveControlPolicy::Confirmed). There the echo comes
        // later and starts a manual settle. With no audio it records nothing,
        // and as the calibrator's own write it raises no notice. If audio has
        // returned it records one point, which cannot reach a recommendation:
        // recompute() needs three.
        m_manualTimer.stop();
        m_pendingManualValue = -1;
        m_curve.clear();
        m_curveSwept = false;
        // After finished(false), which stop() has already emitted.
        emit noAudio();
        return;
    }
    // Sample the value currently applied (already settled).
    recordPoint(m_sweepValue);

    // The range is 0..100, so the distance swept is the percentage done.
    emit progress(m_sweepValue, m_sweepUp ? m_sweepValue : 100 - m_sweepValue);

    if (!m_running || !canWrite()) {
        cancelWithoutRestore();
        return;
    }
    // recompute() needs three points.
    const bool reachedTarget = m_sweepUp && m_curve.size() >= 3
        && currentRmsDb() >= m_targetDb;
    if (reachedTarget || m_sweepValue == (m_sweepUp ? 100 : 0)) {
        finishSweep();
        return;
    }
    m_sweepValue = m_sweepUp ? std::min(100, m_sweepValue + kSweepStep)
                             : std::max(0, m_sweepValue - kSweepStep);
    m_levelCountAtApply = m_levelCount;
    applyValue(m_sweepValue);
    m_stepTimer.start(m_settleMs);
}

void AgcTCalibrator::finishSweep()
{
    m_stepTimer.stop();
    m_running = false;
    m_auto = false;
    m_curveSwept = true;
    recompute();
    // Apply the recommendation so the operator immediately hears the result.
    // They still confirm with Apply (keep) or Stop (restore original).
    // Without one, the sweep must not leave its last step behind.
    const bool found = m_recommended >= 0;
    applyValue(found ? m_recommended : m_originalValue);
    m_sweptOffLevel.reset();
    if (!found) {
        m_originalValue = -1;
    }
    emit finished(false); // not yet *confirmed*; UI decides keep vs restore
    if (!found) {
        emit noKnee();
    }
}

// ---- recording + detection ------------------------------------------------

void AgcTCalibrator::recordPoint(int value)
{
    const float db = currentRmsDb();
    // Replace an existing sample at the same value (manual re-visits).
    for (Point& p : m_curve) {
        if (p.value == value) {
            p.rmsDb = db;
            emit pointAdded(value, db);
            return;
        }
    }
    m_curve.push_back({value, db});
    std::sort(m_curve.begin(), m_curve.end(),
              [](const Point& a, const Point& b) { return a.value < b.value; });
    emit pointAdded(value, db);
}

void AgcTCalibrator::recompute()
{
    if (!canWrite() || m_curve.size() < 3) {
        return;
    }

    QVector<Point> pts = m_curve; // already sorted by value ascending

    if (strategy() == Strategy::TargetLevel) {
        // AGC off: monotonic rms vs value. Solve for the value whose audio-noise
        // level crosses the comfortable target, via linear interpolation.
        int best = pts.first().value;
        float bestErr = std::abs(pts.first().rmsDb - m_targetDb);
        for (int i = 1; i < pts.size(); ++i) {
            const Point& a = pts[i - 1];
            const Point& b = pts[i];
            // crossing between a and b?
            const bool brackets = (a.rmsDb - m_targetDb) * (b.rmsDb - m_targetDb) <= 0.0f;
            if (brackets && std::abs(b.rmsDb - a.rmsDb) > 1e-3f) {
                const float t = (m_targetDb - a.rmsDb) / (b.rmsDb - a.rmsDb);
                best = std::clamp(static_cast<int>(std::lround(a.value + t * (b.value - a.value))), 0, 100);
                m_recommended = best;
                emit recommendation(best, /*isKnee=*/false);
                return;
            }
            const float err = std::abs(b.rmsDb - m_targetDb);
            if (err < bestErr) {
                bestErr = err;
                best = b.value;
            }
        }
        m_recommended = best;
        emit recommendation(best, /*isKnee=*/false);
        return;
    }

    // AGC on: find the knee (elbow) via maximum perpendicular distance from the
    // chord joining the first and last points. On a curve of audio-RMS vs
    // threshold, the noise stays high/flat at high thresholds then bends down as
    // the threshold drops below the noise level — the bend is the knee.
    //
    // A sweep's result is applied unasked, so there the knee must be plain: the
    // curve rises, and the bend lies clearly above the chord. The one below it,
    // where the audio falls silent, is not a knee. That also holds with a point
    // added by hand. Of a curve set by hand alone the operator is the judge.
    const Point& first = pts.first();
    const Point& last = pts.last();
    const float dx = static_cast<float>(last.value - first.value);
    const float dy = last.rmsDb - first.rmsDb;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-6f || (m_curveSwept && dy < kLeastRiseDb)) {
        return;
    }

    int kneeValue = -1;
    float maxDist = m_curveSwept ? kLeastBendDb : -1.0f;
    for (const Point& p : pts) {
        // Distance from point p to the chord, positive above it.
        const float above = (dx * (p.rmsDb - first.rmsDb) - dy * (p.value - first.value)) / len;
        const float dist = m_curveSwept ? above : std::abs(above);
        if (dist > maxDist) {
            maxDist = dist;
            kneeValue = p.value;
        }
    }
    if (kneeValue < 0) {
        return;
    }

    m_recommended = std::clamp(kneeValue, 0, 100);
    emit recommendation(m_recommended, /*isKnee=*/true);
}

// ---- control ---------------------------------------------------------------

void AgcTCalibrator::stop()
{
    if (!canWrite()) {
        cancelWithoutRestore();
        return;
    }
    const bool wasRunning = m_running || m_auto;
    m_stepTimer.stop();
    m_manualTimer.stop();
    m_running = false;
    m_auto = false;
    if (m_originalValue >= 0) {
        applyValue(m_originalValue); // restore what we found
        m_originalValue = -1;
    }
    m_sweptOffLevel.reset();
    if (wasRunning) {
        emit finished(false);
    }
}

void AgcTCalibrator::applyRecommendation()
{
    if (!canWrite()) {
        cancelWithoutRestore();
        return;
    }
    m_stepTimer.stop();
    m_manualTimer.stop();
    m_running = false;
    m_auto = false;
    m_sweptOffLevel.reset();
    if (m_recommended >= 0) {
        applyValue(m_recommended);
    }
    emit finished(true);
}

void AgcTCalibrator::clear()
{
    if (m_running) {
        return;
    }
    m_curve.clear();
    m_curveSwept = false;
    m_recommended = -1;
    m_pendingManualValue = -1;
    m_manualTimer.stop();
}

} // namespace AetherSDR
