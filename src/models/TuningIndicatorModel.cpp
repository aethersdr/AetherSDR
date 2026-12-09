#include "TuningIndicatorModel.h"

#include "DecoderAudioModel.h"
#include "ModeVocabulary.h"
#include "RadioModel.h"
#include "SliceModel.h"
#include "TransmitModel.h"
#include "core/DecoderPcmAdapter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <utility>

namespace AetherSDR {

namespace {

constexpr int kRateHz = DecoderPcmBlock::kSampleRateHz;
constexpr int kHopSamples = kRateHz / 20; // one reading every 50 ms, as measured
constexpr int kGapHoldFrames = TuningIndicatorModel::kGapHoldMs / 50;
constexpr int kRetuneSkipSamples = kRateHz * TuningIndicatorModel::kRetuneSkipMs / 1000;

} // namespace

TuningIndicatorModel::TuningIndicatorModel(RadioModel& radio, QObject* parent)
    : QObject(parent)
    , m_radio(radio)
    , m_audio(std::make_unique<DecoderAudioModel>(radio, DecoderAudioModel::Consumer::TuningIndicator))
    , m_estimator(4096, kRateHz)
{
    m_stale.setSingleShot(true);
    m_stale.setInterval(kStaleMs);
    connect(&m_stale, &QTimer::timeout, this, [this] {
        clearHold();
        publish();
    });
    connect(m_audio.get(), &DecoderAudioModel::pcmReady, this, &TuningIndicatorModel::onPcm);
    m_retuneHold.setSingleShot(true);
    m_retuneHold.setInterval(kGapHoldMs + m_steadiness.params().holdFrames * 50);
    connect(&m_retuneHold, &QTimer::timeout, this, [this] {
        m_shown = {};
        m_shownSource = {};
        publish();
    });
    connect(m_audio.get(), &DecoderAudioModel::sourceReset, this, [this] {
        clearHold();
        m_skipSamples = std::max(m_skipSamples, kRetuneSkipSamples);
        publish();
    });
    connect(m_audio.get(), &DecoderAudioModel::frequencyRetuned, this, &TuningIndicatorModel::onRetuned);
    connect(m_audio.get(), &DecoderAudioModel::routeStatusChanged, this, [this] {
        clearHold();
        m_skipSamples = std::max(m_skipSamples, kRetuneSkipSamples);
        publish();
    });
    TransmitModel& tx = m_radio.transmitModel();
    connect(&tx, &TransmitModel::transmittingChanged, this, &TuningIndicatorModel::onTransmitting);
    connect(&tx, &TransmitModel::cwPitchChanged, this, &TuningIndicatorModel::refresh);
    connect(&tx, &TransmitModel::phoneStateChanged, this, &TuningIndicatorModel::refresh); // CWL flag
    m_transmitting = tx.isTransmitting();
    // As the route does: a removed slice is dropped at once, not at its
    // deferred deletion.
    connect(&m_radio, &RadioModel::sliceRemoved, this, [this](int id) {
        if (m_slice && m_slice->sliceId() == id) {
            setSlice(nullptr);
        }
    });
    // Reclaim republishes occupancy without creating a new SliceModel or VFO.
    connect(&m_radio, &RadioModel::slotOccupancyChanged, this, [this](int id) {
        if (m_slice && m_slice->sliceId() == id && m_radio.slice(id) == m_slice) {
            m_audio->setSlice(m_slice);
        }
    });
}

TuningIndicatorModel::~TuningIndicatorModel() = default;

void TuningIndicatorModel::setSlice(SliceModel* slice)
{
    if (m_slice == slice) {
        // The route drops its slice on a disconnect and a reconnect brings the
        // same object back, so the route is given it again (a no-op when it
        // already has it).
        m_audio->setSlice(slice);
        return;
    }
    for (const QMetaObject::Connection& connection : std::as_const(m_sliceConnections)) {
        disconnect(connection);
    }
    m_sliceConnections.clear();
    m_slice = slice;
    m_frequencyMhz = slice ? slice->frequency() : 0.0;
    if (slice) {
        m_sliceConnections.append(connect(slice, &SliceModel::modeChanged, this, &TuningIndicatorModel::refresh));
        m_sliceConnections.append(connect(slice, &SliceModel::filterChanged, this, &TuningIndicatorModel::refresh));
    }
    // A new slice rebinds the route, whose sourceReset clears the hold.
    m_audio->setSlice(slice);
    refresh();
}

int TuningIndicatorModel::sliceId() const
{
    return m_slice ? m_slice->sliceId() : -1;
}

void TuningIndicatorModel::refresh()
{
    const bool active = m_slice && isCwMode(m_slice->mode());
    const int pitch = m_radio.transmitModel().cwPitch();
    const int sign = active ? cwReceiveSidebandSign(m_slice->mode(), m_radio.hasCommandPlane(),
                                                    m_radio.transmitModel().cwlEnabled())
                            : 1;
    const int filterLow = active ? m_slice->filterLow() : 0;
    const int filterHigh = active ? m_slice->filterHigh() : 0;
    if (active != m_active || pitch != m_pitchHz || sign != m_sign
        || filterLow != m_filterLow || filterHigh != m_filterHigh) {
        m_active = active;
        m_pitchHz = pitch;
        m_sign = sign;
        m_filterLow = filterLow;
        m_filterHigh = filterHigh;
        m_window = active ? TuningEstimator::cwSearchWindow(filterLow, filterHigh, pitch, kRateHz)
                          : TuningEstimator::Window{0, 0};
        m_noiseBand = TuningEstimator::cwNoiseBand(filterLow, filterHigh, pitch);
        // A noise band under 120 Hz gives the noise reference few bins and its
        // peaks little room to disagree. There the keyed frames must agree to a
        // sixth of the band (a tone agrees to a hertz or two), and a thin
        // reference just after a reset must be cleared by more. From 120 Hz up:
        // 20 Hz agreement and no extra margin.
        const TuningEstimator::Window noise = m_noiseBand.highHz > m_noiseBand.lowHz ? m_noiseBand : m_window;
        const double noiseWidthHz = noise.highHz - noise.lowHz;
        TuningSteadiness::Params params = m_steadiness.params();
        params.toleranceHz = std::clamp(noiseWidthHz / 6.0, 4.0, 20.0);
        params.thinNoiseDb = noiseWidthHz < 120.0 ? TuningSteadiness::Params{}.thinNoiseDb : 0.0;
        m_steadiness.setParams(params);
        clearHold();
        m_skipSamples = std::max(m_skipSamples, kRetuneSkipSamples);
    }
    m_audio->setEnabled(m_active);
    publish();
}

void TuningIndicatorModel::clearHold()
{
    m_shown = {};
    m_shownSource = {};
    m_untrustedFrames = 0;
    m_retuneHold.stop();
    clearAnalysis();
}

void TuningIndicatorModel::clearAnalysis()
{
    m_steadiness.reset();
    m_buffer.clear();
    m_sinceFrame = 0;
}

void TuningIndicatorModel::onRetuned(double mhz)
{
    const double deltaHz = (mhz - std::exchange(m_frequencyMhz, mhz)) * 1.0e6;
    // A combined status report can also have changed the mode or passband.
    refresh();
    const double toneHz = m_shown.toneHz - m_sign * deltaHz;
    if (m_shown.confident && m_shownSource.current()
        && toneHz >= m_window.lowHz && toneHz <= m_window.highHz) {
        // The trusted RF tone stays put as the dial moves. Its old PCM and FFT
        // history represent a different dial value. Never renew the hold from them.
        m_shown.toneHz = toneHz;
        if (!m_retuneHold.isActive()) {
            m_retuneHold.start();
        }
        clearAnalysis();
    } else {
        clearHold();
    }
    m_skipSamples = std::max(m_skipSamples, kRetuneSkipSamples);
    publish();
}

void TuningIndicatorModel::publish()
{
    Reading next;
    if (m_active) {
        next = mapReading(m_shown, m_pitchHz, m_window, m_sign);
        next.routeStatus = m_audio->routeStatus();
    }
    if (next == m_reading) {
        return;
    }
    m_reading = next;
    emit readingChanged();
}

void TuningIndicatorModel::onTransmitting(bool transmitting)
{
    if (m_transmitting == transmitting) {
        return;
    }
    m_transmitting = transmitting;
    clearHold();
    m_skipSamples = transmitting ? 0 : kRateHz * kTxTailMs / 1000;
    publish();
}

void TuningIndicatorModel::onPcm(const DecoderPcmBlock& block)
{
    if (!m_active || m_transmitting) {
        return;
    }
    if (m_shown.confident && !m_shownSource.current()) {
        clearHold();
        publish();
    }
    m_stale.start();
    std::span<const float> samples(block.samples.constData(),
                                   static_cast<std::size_t>(block.samples.size()));
    const std::size_t skip = std::min(samples.size(), static_cast<std::size_t>(m_skipSamples));
    m_skipSamples -= static_cast<int>(skip);
    samples = samples.subspan(skip);
    const std::size_t keep = static_cast<std::size_t>(m_estimator.fftSize());
    bool changed = false;
    while (!samples.empty()) {
        const auto take = std::min(samples.size(), static_cast<std::size_t>(kHopSamples - m_sinceFrame));
        m_buffer.insert(m_buffer.end(), samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(take));
        samples = samples.subspan(take);
        m_sinceFrame += static_cast<int>(take);
        if (m_buffer.size() > 2 * keep) {
            m_buffer.erase(m_buffer.begin(), m_buffer.end() - static_cast<std::ptrdiff_t>(keep));
        }
        if (m_sinceFrame == kHopSamples) {
            m_sinceFrame = 0;
            const TuningSteadiness::Reading steady =
                m_steadiness.push(m_estimator.analyze(m_buffer, m_window, m_noiseBand));
            if (steady.confident) {
                m_shown = steady;
                m_shownSource = block.source;
                m_untrustedFrames = 0;
                m_retuneHold.stop();
            } else if (m_shown.confident && !m_retuneHold.isActive()
                       && ++m_untrustedFrames > kGapHoldFrames) {
                m_shown = {};
                m_shownSource = {};
            }
            changed = true;
        }
    }
    if (changed) {
        publish();
    }
}

TuningIndicatorModel::Reading TuningIndicatorModel::mapReading(const TuningSteadiness::Reading& steady,
                                                               int pitchHz, TuningEstimator::Window window,
                                                               int sign)
{
    Reading r;
    r.state = State::NoSignal;
    const int half = (window.highHz - window.lowHz) / 2;
    r.segmentsPerSide = std::max(1, (half - kCenteredHz) / kSegmentHz);
    if (!steady.confident) {
        return r;
    }
    r.offsetHz = static_cast<int>(std::lround(sign * (pitchHz - steady.toneHz)));
    const int magnitude = std::abs(r.offsetHz);
    if (magnitude <= kCenteredHz) {
        r.state = State::Centered;
        return r;
    }
    r.state = State::Off;
    const int step = std::min(r.segmentsPerSide, 1 + (magnitude - kCenteredHz - 1) / kSegmentHz);
    r.segment = r.offsetHz > 0 ? step : -step;
    return r;
}

} // namespace AetherSDR
