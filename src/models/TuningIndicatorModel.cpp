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
    m_retuneHold.setInterval(kGapHoldMs + m_tracks[0].steadiness.params().holdFrames * 50);
    connect(&m_retuneHold, &QTimer::timeout, this, [this] {
        clearShown();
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
        m_sliceConnections.append(connect(slice, &SliceModel::rttyMarkChanged, this, &TuningIndicatorModel::refresh));
        m_sliceConnections.append(connect(slice, &SliceModel::rttyShiftChanged, this, &TuningIndicatorModel::refresh));
        m_sliceConnections.append(connect(slice, &SliceModel::rttyPassbandChanged, this, &TuningIndicatorModel::refresh));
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
    // Carrier-relative edges cannot establish the mark and space tones.
    const bool rtty = m_slice && m_slice->mode() == QLatin1String("RTTY") && m_slice->rttyMarkRelative();
    const bool active = rtty || (m_slice && isCwMode(m_slice->mode()));
    const int pitch = active && !rtty ? m_radio.transmitModel().cwPitch() : 0;
    const int sign = rtty ? kRttySign
        : active ? cwReceiveSidebandSign(m_slice->mode(), m_radio.hasCommandPlane(),
                                         m_radio.transmitModel().cwlEnabled())
                 : 1;
    const int filterLow = active ? m_slice->filterLow() : 0;
    const int filterHigh = active ? m_slice->filterHigh() : 0;
    const int mark = rtty ? m_slice->rttyMark() : 0;
    const int shift = rtty ? m_slice->rttyShift() : 0;
    if (active != m_active || rtty != m_rtty || pitch != m_pitchHz || sign != m_sign
        || filterLow != m_filterLow || filterHigh != m_filterHigh || mark != m_markHz || shift != m_shiftHz) {
        m_active = active;
        m_rtty = rtty;
        m_pitchHz = pitch;
        m_sign = sign;
        m_filterLow = filterLow;
        m_filterHigh = filterHigh;
        m_markHz = mark;
        m_shiftHz = shift;
        if (rtty) {
            // The lower RF tone sounds Shift above the mark, and the filter
            // sits at the mark less its edges. The noise reference is the part
            // of each window inside the filter: a narrow preset leaves part of
            // a window outside it. A tone's keying sidebands are not a
            // competing station.
            m_tracks[0].window = TuningEstimator::rttySearchWindow(mark + shift, shift);
            m_tracks[1].window = TuningEstimator::rttySearchWindow(mark, shift);
            TuningSteadiness::Params params;
            params.thinNoiseDb = 0.0;
            for (Track& track : m_tracks) {
                track.noiseBand = {mark - filterHigh, mark - filterLow};
                track.competingSkipBins = TuningEstimator::kRttyCompetingSkipBins;
                track.steadiness.setParams(params);
            }
        } else {
            Track& track = m_tracks[0];
            track.window = active ? TuningEstimator::cwSearchWindow(filterLow, filterHigh, pitch, kRateHz)
                                  : TuningEstimator::Window{0, 0};
            track.noiseBand = TuningEstimator::cwNoiseBand(filterLow, filterHigh, pitch);
            track.competingSkipBins = TuningEstimator::kCompetingSkipBins;
            // Narrow CW filters need closer agreement and a stronger
            // signal while the noise reference fills after a reset.
            const TuningEstimator::Window noise = track.noiseBand.highHz > track.noiseBand.lowHz
                ? track.noiseBand : track.window;
            const double noiseWidthHz = noise.highHz - noise.lowHz;
            TuningSteadiness::Params params;
            params.toleranceHz = std::clamp(noiseWidthHz / 6.0, 4.0, 20.0);
            if (noiseWidthHz >= 120.0) {
                params.thinNoiseDb = 0.0;
            }
            track.steadiness.setParams(params);
        }
        clearHold();
        m_skipSamples = std::max(m_skipSamples, kRetuneSkipSamples);
    }
    m_audio->setEnabled(m_active);
    publish();
}

void TuningIndicatorModel::clearShown()
{
    for (Track& track : m_tracks) {
        track.shown = {};
        track.shownSource = {};
        track.untrustedFrames = 0;
    }
}

void TuningIndicatorModel::clearHold()
{
    clearShown();
    m_retuneHold.stop();
    clearAnalysis();
}

void TuningIndicatorModel::clearAnalysis()
{
    for (Track& track : m_tracks) {
        track.steadiness.reset();
    }
    m_buffer.clear();
    m_sinceFrame = 0;
}

void TuningIndicatorModel::onRetuned(double mhz)
{
    const double deltaHz = (mhz - std::exchange(m_frequencyMhz, mhz)) * 1.0e6;
    // A combined status report can also have changed the mode or passband.
    refresh();
    // The trusted RF tones stay put as the dial moves. Their old PCM and FFT
    // history represent a different dial value. Never renew the hold from them.
    bool held = false;
    for (int i = 0; i < trackCount(); ++i) {
        Track& track = m_tracks[static_cast<std::size_t>(i)];
        const double toneHz = track.shown.toneHz - m_sign * deltaHz;
        if (track.shown.confident && track.shownSource.current()
            && toneHz >= track.window.lowHz && toneHz <= track.window.highHz) {
            track.shown.toneHz = toneHz;
            held = true;
        } else {
            track.shown = {};
            track.shownSource = {};
            track.untrustedFrames = 0;
        }
    }
    if (held) {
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
        next = m_rtty ? mapRttyReading(m_tracks[0].shown, m_tracks[1].shown, m_markHz, m_shiftHz)
                      : mapReading(m_tracks[0].shown, m_pitchHz, m_tracks[0].window, m_sign);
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
    const bool staleShown = std::any_of(m_tracks.begin(), m_tracks.end(), [](const Track& track) {
        return track.shown.confident && !track.shownSource.current();
    });
    if (staleShown) {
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
            for (int i = 0; i < trackCount(); ++i) {
                Track& track = m_tracks[static_cast<std::size_t>(i)];
                const TuningSteadiness::Reading steady =
                    track.steadiness.push(m_estimator.analyze(m_buffer, track.window, track.noiseBand,
                                                              track.competingSkipBins));
                if (steady.confident) {
                    track.shown = steady;
                    track.shownSource = block.source;
                    track.untrustedFrames = 0;
                    m_retuneHold.stop();
                } else if (track.shown.confident && !m_retuneHold.isActive()
                           && ++track.untrustedFrames > kGapHoldFrames) {
                    track.shown = {};
                    track.shownSource = {};
                }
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

TuningIndicatorModel::Reading TuningIndicatorModel::mapRttyReading(const TuningSteadiness::Reading& lower,
                                                                   const TuningSteadiness::Reading& upper,
                                                                   int markHz, int shiftHz)
{
    const int lowerHz = markHz + shiftHz;
    const Reading lo = mapReading(lower, lowerHz, TuningEstimator::rttySearchWindow(lowerHz, shiftHz), kRttySign);
    const Reading up = mapReading(upper, markHz, TuningEstimator::rttySearchWindow(markHz, shiftHz), kRttySign);
    Reading r;
    r.rtty = true;
    r.segmentsPerSide = up.segmentsPerSide;
    r.lower = {lo.state, lo.offsetHz, lo.segment};
    r.upper = {up.state, up.offsetHz, up.segment};
    if (lower.confident && upper.confident) {
        // Centered only when both tones are (#1494, the RTTY ruling).
        r.state = lo.state == State::Centered && up.state == State::Centered ? State::Centered : State::Off;
        r.offsetHz = static_cast<int>(std::lround((lo.offsetHz + up.offsetHz) / 2.0));
    } else {
        r.state = lower.confident || upper.confident ? State::Off : State::NoSignal;
    }
    return r;
}

} // namespace AetherSDR
