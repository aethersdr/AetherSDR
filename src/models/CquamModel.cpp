#include "models/CquamModel.h"
#include "core/CquamDemodulator.h"
#include "core/LogManager.h"
#include "models/DaxIqChannelLease.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AetherSDR {

namespace {
bool isCquamMode(const QString& mode)
{
    return mode == QStringLiteral("AM") || mode == QStringLiteral("SAM");
}
} // namespace

CquamModel::CquamModel(RadioModel& radio, QObject* parent)
    : QObject(parent)
    , m_radio(radio)
{
    const TransmitModel& tx = m_radio.transmitModel();
    connect(&tx, &TransmitModel::transmittingChanged, this, &CquamModel::syncTransmitting);
    connect(&tx, &TransmitModel::tuneChanged, this, &CquamModel::syncTransmitting);
    connect(&tx, &TransmitModel::moxChanged, this, &CquamModel::syncTransmitting);
    connect(&m_radio, &RadioModel::radioTransmittingChanged, this, &CquamModel::syncTransmitting);
    connect(&m_radio, &RadioModel::infoChanged, this, &CquamModel::syncTransmitting);   // full duplex

    m_lease = std::make_unique<DaxIqChannelLease>(m_radio, CquamDemodulator::DAX_CHANNEL);
    // The radio refused the channel or another owner took it: stop decoding and
    // restore mono, leaving that owner's stream and pan binding alone.
    connect(m_lease.get(), &DaxIqChannelLease::lost, this, [this] {
        if (!m_demod || m_lease->isHeld()) {
            return;   // already stopped, or a newer session holds the lease
        }
        m_iqPan = nullptr;   // not ours to unbind
        deactivate();        // Stereo and ST show that it stopped
        emit statusMessage(tr("C-QUAM stereo stopped: DAX IQ channel 1 was refused or taken by another use."));
    }, Qt::QueuedConnection);
}

CquamModel::~CquamModel()
{
    deactivate();
}

void CquamModel::setForSlice(int sliceId, bool on)
{
    SliceModel* s = m_radio.slice(sliceId);
    if (!on) {
        if (sliceId == m_sliceId) {
            deactivate();
        } else if (s) {
            s->setCquamEnabled(false);
        }
        return;
    }
    if (!s || !isCquamMode(s->mode())) {
        if (s) {
            s->setCquamEnabled(false);
        }
        return;
    }
    if (m_sliceId == sliceId) {
        return;
    }
    deactivate();
    m_sliceId = sliceId;
    s->setCquamEnabled(true);
    if (m_external.setEnabled) {
        m_external.setEnabled(sliceId, true);
    }
    m_conns << connect(s, &SliceModel::modeChanged, this, [this](const QString& mode) {
        if (!isCquamMode(mode)) {
            deactivate();
        }
    });
    route();
}

void CquamModel::route()
{
    SliceModel* s = m_radio.slice(m_sliceId);
    if (!s) {
        return;
    }
    if (m_external.serves && m_external.serves(m_sliceId)) {
        stopFlex();
        qCInfo(lcAudio) << "C-QUAM: slice" << m_sliceId << "decoding KiwiSDR IQ";
        return;
    }
    if (!m_demod && !startFlex(s)) {
        deactivate();
    }
}

bool CquamModel::startFlex(SliceModel* s)
{
    if (!m_radio.hasDaxStreams()) {
        emit statusMessage(tr("C-QUAM stereo needs DAX IQ, which this radio does not provide."));
        return false;
    }
    const QString blocked = m_blocker ? m_blocker() : QString();
    if (!blocked.isEmpty()) {
        emit statusMessage(blocked);
        return false;
    }

    const QString panId = s->panId();
    const RadioControlSession iqSession = m_radio.controlSession();
    auto makeBinder = [this, iqSession](PanadapterModel* pan) {
        const QPointer<PanadapterModel> iqPan(pan);
        return [this, iqSession, iqPan](const QString& id, int channel) {
            return iqPan && iqPan->panId() == id && m_radio.controlSessionCurrent(iqSession)
                && m_radio.panadapter(id) == iqPan
                && m_radio.requestPanIqBinding(iqPan, channel) != ReceiveDispatch::Unsupported;
        };
    };

    auto demod = std::make_unique<CquamDemodulator>();
    m_iqPan = m_radio.panadapter(panId);
    demod->setVolume(s->audioGain());
    demod->setPan(s->audioPan());
    demod->setAudioBandwidthHz(static_cast<float>(std::max(std::abs(s->filterLow()), std::abs(s->filterHigh()))));

    connect(m_lease.get(), &DaxIqChannelLease::iqSamples, demod.get(), &CquamDemodulator::feedIq);
    if (!m_lease->acquire(panId, makeBinder(m_iqPan))) {
        emit statusMessage(tr("C-QUAM stereo needs DAX IQ channel 1 to be free."));
        m_iqPan = nullptr;
        return false;
    }
    demod->start();
    demod->setOutputAvailable(m_outputAvailable);
    demod->setTransmitting(transmitting());
    m_demod = std::move(demod);
    CquamDemodulator* d = m_demod.get();

    // Offset of the slice inside the pan-centred IQ window. A retune may
    // recentre the pan (same policy as WFM). A pan or filter change must not,
    // or it would fight the operator's drag: mono takes over instead.
    auto applyOffset = [this, s](bool mayRecenter) {
        if (!m_demod) {
            return;
        }
        auto* pan = m_radio.panadapter(s->panId());
        if (!pan) {
            return;
        }
        const double freq = s->frequency();
        float offsetHz = static_cast<float>((freq - pan->centerMhz()) * 1e6);
        bool inWindow = std::abs(offsetHz) <= m_demod->maxFreqOffsetHz();
        if (!inWindow && mayRecenter
            && !qFuzzyCompare(m_radio.effectivePanCenterMhz(s->panId()), freq)
            && m_radio.requestPanCenter(s->panId(), freq)) {
            offsetHz = 0.0f;
            inWindow = true;
        }
        if (inWindow) {
            m_demod->setFreqOffsetHz(offsetHz);
        }
        m_demod->setSuspended(!inWindow);
    };
    auto followPan = [this, s, applyOffset]() {
        disconnect(m_panConn);
        if (auto* pan = m_radio.panadapter(s->panId())) {
            m_panConn = connect(pan, &PanadapterModel::infoChanged, this,
                                     [applyOffset]() { applyOffset(false); });
        }
    };

    connect(d, &CquamDemodulator::audioReady, this, &CquamModel::audioReady);
    connect(d, &CquamDemodulator::flowingChanged, this, [this](bool flowing) {
        setSliceReplaced(flowing);
    });
    connect(d, &CquamDemodulator::pilotLockChanged, this, [this](bool locked) {
        if (SliceModel* slice = m_radio.slice(m_sliceId)) {
            slice->setCquamPilotLocked(locked);
        }
    });
    connect(d, &CquamDemodulator::iqRateChanged, this, [applyOffset]() { applyOffset(true); });
    // Dropped in stopFlex(), so reroutes don't stack handlers.
    m_flexConns << connect(s, &SliceModel::audioGainChanged, d, [d](float g) { d->setVolume(g); });
    m_flexConns << connect(s, &SliceModel::audioPanChanged, d, [d](int pan) { d->setPan(pan); });
    m_flexConns << connect(s, &SliceModel::filterChanged, this, [d, applyOffset](int lo, int hi) {
        d->setAudioBandwidthHz(static_cast<float>(std::max(std::abs(lo), std::abs(hi))));
        applyOffset(false);
    });
    m_flexConns << connect(s, &SliceModel::frequencyChanged, this,
                                [applyOffset]() { applyOffset(true); });
    m_flexConns << connect(s, &SliceModel::panIdChanged, this,
        [this, makeBinder, followPan, applyOffset](const QString& id) {
            if (m_iqPan) {
                m_radio.requestPanIqBinding(m_iqPan, 0);
            }
            m_iqPan = m_radio.panadapter(id);
            m_lease->rebindPan(id, makeBinder(m_iqPan));
            followPan();
            applyOffset(true);
        });
    // The slice's mute button and Mute All act on the decoded audio.
    m_flexConns << connect(s, &SliceModel::audioMuteChanged, d,
                                [d](bool muted) { d->setMuted(muted); });
    followPan();
    applyOffset(true);
    if (!m_outputAvailable) {
        reportNoOutput();
    }
    qCInfo(lcAudio) << "C-QUAM: slice" << s->sliceId() << "decoding Flex DAX IQ on pan" << panId;
    return true;
}

void CquamModel::setSliceReplaced(bool replaced)
{
    SliceModel* s = m_radio.slice(m_sliceId);
    if (!s) {
        return;
    }
    s->setDecodedAudioReplacement(replaced);
    if (replaced && m_demod) {
        m_demod->setMuted(s->audioMute());
    }
}

void CquamModel::stopFlex()
{
    if (!m_demod) {
        return;
    }
    for (const QMetaObject::Connection& c : std::as_const(m_flexConns)) {
        disconnect(c);
    }
    m_flexConns.clear();
    disconnect(m_panConn);
    disconnect(m_demod.get(), nullptr, this, nullptr);
    // Don't leave the pan's IQ Ch set to a channel the operator never chose.
    if (m_iqPan) {
        m_radio.requestPanIqBinding(m_iqPan, 0);
        m_iqPan = nullptr;
    }
    m_lease->release();   // before the demodulator: stops the IQ first
    m_demod.reset();
    setSliceReplaced(false);
    if (SliceModel* s = m_radio.slice(m_sliceId)) {
        s->setCquamPilotLocked(false);
    }
}

void CquamModel::deactivate()
{
    if (m_sliceId < 0) {
        return;
    }
    for (const QMetaObject::Connection& c : std::as_const(m_conns)) {
        disconnect(c);
    }
    m_conns.clear();
    stopFlex();
    if (m_external.setEnabled) {
        m_external.setEnabled(m_sliceId, false);
    }
    if (SliceModel* s = m_radio.slice(m_sliceId)) {
        s->setCquamPilotLocked(false);
        s->setCquamEnabled(false);
    }
    qCInfo(lcAudio) << "C-QUAM: off for slice" << m_sliceId;
    m_sliceId = -1;
}

void CquamModel::setOutputAvailable(bool available)
{
    if (available == m_outputAvailable) {
        return;
    }
    m_outputAvailable = available;
    if (m_demod) {
        m_demod->setOutputAvailable(available);
        if (!available) {
            reportNoOutput();
        }
    }
}

void CquamModel::reportNoOutput()
{
    emit statusMessage(tr("C-QUAM stereo needs PC Audio. Playing the radio's mono until it is on."));
}

// Same terms as the KiwiSDR transmit mute: our own keying, plus the interlock,
// which also covers hardware PTT and other clients. An unkey still in progress
// counts, so the unkey hold starts once the radio has settled. In full duplex the radio
// keeps receiving while keyed, so the stereo keeps playing.
bool CquamModel::transmitting() const
{
    if (m_radio.fullDuplexEnabled()) {
        return false;
    }
    const TransmitModel& tx = m_radio.transmitModel();
    return tx.isTransmitting() || tx.isTuning() || tx.isMox() || m_radio.isRadioTransmitting()
           || m_radio.isRadioUnkeying();
}

void CquamModel::syncTransmitting()
{
    if (m_demod) {
        m_demod->setTransmitting(transmitting());
    }
}

void CquamModel::reroute(int sliceId)
{
    if (sliceId == m_sliceId) {
        route();
    }
}

void CquamModel::releaseFlex(int sliceId)
{
    if (sliceId == m_sliceId) {
        stopFlex();
    }
}

void CquamModel::setExternalPilotLocked(int sliceId, bool locked)
{
    if (sliceId != m_sliceId) {
        return;
    }
    if (SliceModel* slice = m_radio.slice(sliceId)) {
        slice->setCquamPilotLocked(locked);
    }
}

void CquamModel::endForBandRecall(const QString& panId)
{
    if (!m_demod) {
        return;
    }
    const SliceModel* s = m_radio.slice(m_sliceId);
    if (s && s->panId() == panId) {
        deactivate();
    }
}

} // namespace AetherSDR
