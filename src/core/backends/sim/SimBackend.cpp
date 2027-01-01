#include "core/backends/sim/SimBackend.h"
#include "core/AppActivity.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/sim/SimSignalSource.h"

#include <QPointer>
#include <QThread>

#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace AetherSDR {

SimBackend::SimBackend(QObject* parent) : IRadioBackend(parent)
{
    // The synthetic RX engine, on its own worker (#4878). It was the only RX
    // producer in the app on the GUI thread — a 3 ms Qt::PreciseTimer pinning
    // the event dispatcher plus ~200 allocating emissions/s competing with
    // paintEvent, which on software-GL machines is the reported multi-second
    // input backlog. Signals cross back queued and are re-emitted over the
    // seam below, the same topology as FlexBackend's wire objects (#502).
    m_signalThread = new QThread(this);
    m_signalThread->setObjectName("SimSignalSource");
    m_signalSource = new SimSignalSource;   // no parent — moved to thread
    m_signalSource->moveToThread(m_signalThread);
    AetherSDR::startStreamThread(m_signalThread);   // High QoS; see AppActivity.h

    // A queued stop cannot retract frames already sent by the worker.
    connect(m_signalSource, &SimSignalSource::audioFrameReady,
            this, [this](const PcmFrame& frame) {
                if (isConnected() && m_session.sliceLive && frame.stream().session == pcmSession()) {
                    publishLegacyAudio(frame.legacyStereo24());
                }
            });
    connect(m_signalSource, &SimSignalSource::sliceAudioFrameReady,
            this, [this](int sliceId, const PcmFrame& frame) {
                if (isConnected() && m_session.sliceLive && frame.stream().session == pcmSession()) {
                    publishLegacySliceAudio(sliceId, frame.legacyStereo24());
                }
            });
    connect(m_signalSource, &SimSignalSource::spectrumFrameReady,
            this, [this](int panId, quint64 session, const QByteArray& bins, quint64 revision) {
                if (isConnected() && session == pcmSession() && revision == m_session.revision
                    && m_session.pans.value(panId)) {
                    emit spectrumFrameReady(panId, bins);
                }
            });

    // Compatibility only. Never start a UDP transport or second producer.
    m_networkThread = new QThread(this);
    m_networkThread->setObjectName("SimPanadapterStream");
    m_panStream = new PanadapterStream;   // no parent — moved to thread
    m_panStream->moveToThread(m_networkThread);
    connect(m_networkThread, &QThread::started, m_panStream, &PanadapterStream::init);
    m_networkThread->start();
}

DaxReceive* SimBackend::daxReceive() const
{
    return m_panStream;
}

SimBackend::~SimBackend()
{
    m_session.phase = Session::Phase::Closing;
    retirePcmStreams();
    if (m_signalSource && m_signalThread && m_signalThread->isRunning()) {
        QMetaObject::invokeMethod(m_signalSource, &SimSignalSource::stop,
                                  Qt::BlockingQueuedConnection);
        m_signalSource->deleteLater();
        m_signalThread->quit();
        m_signalThread->wait(3000);
    } else {
        delete m_signalSource;
    }
    m_signalSource = nullptr;

    if (m_panStream && m_networkThread && m_networkThread->isRunning()) {
        QMetaObject::invokeMethod(m_panStream, &PanadapterStream::stop,
                                  Qt::BlockingQueuedConnection);
        m_panStream->deleteLater();
        m_networkThread->quit();
        m_networkThread->wait(3000);
    } else {
        delete m_panStream;
    }
    m_panStream = nullptr;
}

void SimBackend::setDemoNoiseEnabled(const QString& channel, bool on)
{
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource, channel, on] {
        src->setNoiseEnabled(channel, on);
    }, Qt::QueuedConnection);
}

void SimBackend::setDemoNoiseLevel(const QString& channel, double levelDb)
{
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource, channel, levelDb] {
        src->setNoiseLevel(channel, levelDb);
    }, Qt::QueuedConnection);
}

void SimBackend::setDemoNoiseKnob(const QString& channel, const QString& knob,
                                  double value)
{
    // The birdie "hz" re-anchor logic lives with the mixer in the source —
    // it needs the VFO and sideband atomically with the audio it changes.
    QMetaObject::invokeMethod(m_signalSource,
                              [src = m_signalSource, channel, knob, value] {
        src->setNoiseKnob(channel, knob, value);
    }, Qt::QueuedConnection);
}

void SimBackend::loadDemoNoisePreset(const QString& presetName)
{
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource, presetName] {
        src->loadPreset(presetName);
    }, Qt::QueuedConnection);
}

void SimBackend::setDemoAnf(bool on)
{
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource, on] {
        src->setAnf(on);
    }, Qt::QueuedConnection);
}

void SimBackend::setDemoNb(bool on)
{
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource, on] {
        src->setNb(on);
    }, Qt::QueuedConnection);
}

QString SimBackend::demoModelName() { return QStringLiteral("AetherSDR Demo"); }
QString SimBackend::demoSerial()    { return DemoRadio::serial(); }
QString SimBackend::familyName()    { return QStringLiteral("sim"); }

RadioCapabilities SimBackend::capabilities() const
{
    RadioCapabilities caps;
    caps.broadcastFmReceive = std::nullopt;
    // Synthetic receiver: this is the API's bounded numeric domain, not an
    // advertised hardware tuning range. Off-scene signals simply become silent.
    caps.sliceFrequencyControl = {SliceFrequencyControl::Authority::Engine,
                                  1, 1'000'000'000'000};
    caps.receiveModeControl = ReceiveModeControl{SliceFrequencyControl::Authority::Engine,
                                                {QStringLiteral("USB"), QStringLiteral("LSB")}};
    caps.receiveFilterControl = std::nullopt; // demo passband setters only echo state
    caps.receiveAudioControl = std::nullopt; // no independently controlled RX mixer yet
    caps.sliceAudioControl = std::nullopt;
    caps.receiveAudioExport = std::nullopt; // native DAX export not qualified for this backend
    caps.receiveAudioPlayout = std::nullopt; // host primary-queue timing defaults apply
    caps.dspParameterReset = std::nullopt;
    caps.transmitDriveCeiling = std::nullopt;  // no watts-to-drive mapping
    caps.dspParameters = std::nullopt;
    caps.receivePanCenterControl = std::nullopt; // no DDC: a center request only moves the display
    caps.receivePanBandwidthControl = std::nullopt; // fixed synthetic span
    caps.canReboot = false;
    caps.hasRemoteOnControl = false;
    caps.canUpgradeFirmware = false;
    caps.hasSmartLink = false;
    caps.hasLicenseInfo = false;
    caps.hasClientNetworkConfig = false;
    caps.hasFlexControlIntegration = false;
    caps.hasAudioCompression = false;
    caps.hasSharpFilters = false;
    caps.usesVita49Transport = false;
    caps.hasNetworkConfigurationReadback = false;
    caps.hasPrivateIpConnectionPolicy = false;
    caps.txPowerBands = {};
    caps.declaredBandRanges = {};
    caps.family = familyName();
    caps.cwReceiveControl = std::nullopt;
    caps.panDisplayControl = PanDisplayControl{{PanDisplayField::Geometry}, {PanGeometryComponent::Center}};
    caps.sessionControl = std::nullopt;  // no SmartSDR client session to bootstrap
    caps.panLifecycleControl = PanLifecycleControl{PanLifecycleControl::Creation::Answered,
        {PanLifecycleAction::Create, PanLifecycleAction::Remove}};
    // No Flex stream plane: receive audio is native and graphic EQ is host-side.
    caps.audioStreamControl = std::nullopt;
    caps.radioGraphicEqControl = std::nullopt;
    // The demo cannot key at all (Principle VI), let alone synthesise tones.
    caps.twoToneGenerator = std::nullopt;
    caps.boardIdentity = std::nullopt;  // no hardware board
    caps.firmwareUpdateSource = std::nullopt;  // synthetic radio; nothing to compare.
    caps.manufacturer = QStringLiteral("AetherSDR");
    caps.model  = demoModelName();
    caps.fmTonePresentation = FmTonePresentation::Legacy;
    caps.fmDtcsCodes = {};
    caps.canCreateSlices = false;
    caps.maxSlices = 1;          // Phase 1: a single slice. Phase 2 raises this.
    // Four receivers since #4887 phase 4 — enough to exercise the workspace
    // canvas's per-pan items and measure the multi-pan render budget in CI
    // and smokes without a real radio. The slice stays singular: extra demo
    // pans are extra VIEWS of the same antenna, not receivers-with-audio.
    caps.maxPanadapters = 4;
    caps.sampleRatesHz = {};     // no data plane yet
    // A simulator must never look like something that can key a transmitter
    // (Principle VI). TX stays off in the skeleton.
    caps.canTransmit = false;
    caps.txPowerMaxWatts = 0.0;
    // Explicitly absent: the RX-only simulator publishes no forward power.
    caps.forwardPowerRequiresSmoothing = false;
    // transmitDriveControl stays ABSENT (#5518): the RX-only simulator has no
    // transmitter, so there is no drive for anyone to own. Distinct from an
    // Engine-authority backend that owns a register — this one has none, and an
    // absent record is what keeps `drive_confirmed` off the wire entirely.

    // Moot on a backend that cannot key at all — canTransmit=false refuses every
    // mode already. Empty, not "all of them", because this field means "the
    // exceptions", and a simulator has none.
    caps.receiveOnlyModes = {};
    caps.hasRadioDialLock = false;
    caps.hasTuner = false;
    caps.hasTunerMemories = false;
    caps.hasAmplifier = false;
    caps.hasExtendedDsp = false;
    caps.hasLmsNoiseFilters = false;
    caps.hasAudioPeakingFilter = false;
    caps.hasManualNotch = false;
    caps.hasTransmitFrequencyCheck = false;
    caps.hasDdcPanEdgeRolloff = false;   // synthetic scene, no real receive chain
    // Logical command support does not imply band or segment zoom.
    caps.panZoomModes = std::nullopt;
    // setPanCenter() echoes whatever center is asked and a slice tune never
    // moves it, so the whole span holds.
    caps.panViewHold = RadioCapabilities::PanViewHold{1.0};
    caps.panFrameRateShaping = std::nullopt;  // demo; no client owner is declared for FFT FPS
    // The demo radio stores no display state: the client keeps the waterfall rate.
    caps.panWaterfallRateShaping =
        PanWaterfallRateShaping{/*clientPersistsWaterfallRate*/ true};
    // The synthesised stream has no impulse noise in it, and the demo has no IQ
    // path this host demodulates — there is nothing to blank.
    caps.hasHostNoiseBlanker = false;
    // Synthesised signals come out exactly where the demo says they are; there
    // is no oscillator to be wrong about.
    caps.hostFrequencyCalibration = false;
    caps.hostDroopCalibration = false;   // synthesised bins have no DDC to droop
    // The simulator has no profile store to list, load or save into.
    caps.hasProfiles = false;
    caps.hasSelectableMicInputs = false;
    caps.hasDownwardExpander = false;
    caps.hasAgcThreshold = true;
    caps.clientAgc = RadioCapabilities::ClientAgc{};  // it stands in for a FLEX
    // The demo shows Flex's SQL line and Auto SQL, as it always has.
    caps.squelchLevelScale = legacyDbmSquelchScale();

    // The demo has no transmitter and no radio to ship audio to.
    caps.takesTxAudioOverSeam = false;
    caps.hasRadioPttReadback = false;
    caps.radioPttObservation = std::nullopt;
    caps.txSliceControl = std::nullopt;
    // Continuous/unknown — the operator keeps their own width list.
    caps.rxFilterWidthsHz = {};
    caps.hasTxFilterControls = false;   // RX-only; no transmit passband exists
    // Synthetic audio only; nothing to route to a virtual device.
    caps.hasDaxStreams = false;
    caps.hasRadioSideDsp = false;        // synthetic scene; no firmware DSP
    // No radio-side display engine either — the demo's rows carry no black level.
    caps.hasRadioSideWaterfallAutoBlack = false;
    // No command plane at all: no radio-side CW text keyer, no voice keyer, and
    // a simulator that cannot key has nothing to be full duplex about.
    caps.hasRadioSideCwKeyer = false;
    caps.cwTextControl = std::nullopt;
    caps.hostCwKeyingControl = std::nullopt;
    caps.hasVoiceKeyer = false;
    caps.hasFullDuplex = false;
    caps.hasWaveforms = false;
    caps.hasMultiClientSessions = false;
    caps.alwaysUseClientSideSpots = false;
    // No manual notch. The synthetic scene has an auto-notch in its mixer, but
    // nothing implements a placed, tracking null — so the +TNF button and the
    // panadapter's add-notch entries stay hidden here rather than appearing and
    // doing nothing.
    caps.maxNotchFilters = 0;
    caps.notchHasDepth = false;
    caps.notchMinWidthHz = 0.0;
    caps.notchMaxWidthHz = 0.0;
    caps.hasGpsLocation = false;         // synthetic radio has no position source
    caps.hasGpsSatelliteTelemetry = false;
    caps.hasGpsFrequencyReference = false;
    caps.hasGpsTimeConfiguration = false;
    caps.hasGpsHardware = false;
    caps.gpsHardwareRequiresPresence = false;
    caps.hasSupplyVoltageTelemetry = false;   // synthetic scene; no PA rail
    caps.hasPaTemperatureTelemetry = false;   // synthetic scene; no PA temperature
    caps.hasPaCurrentTelemetry = false;       // synthetic scene; no PA current
    caps.speechProcessorControl = std::nullopt;
    caps.predistortionControl = std::nullopt;
    caps.voxControl = std::nullopt;
    caps.txMonitorControl = std::nullopt;
    caps.lineoutControl = std::nullopt;
    caps.networkModulationRouting = std::nullopt;
    caps.txWaterfallClientFlag = std::nullopt;  // RX-only demo; no owner declared
    caps.hasMainFanTelemetry = false;         // synthetic scene; no hardware fan
    // The demo radio regenerates its synthetic scene on every connect; there
    // is no operating state worth resurrecting across sessions.
    caps.clientSettingsDomains = {};
    // The "sim" namespace: fault injection (RFC #4288 #4) + the Demo Noise
    // scene verbs (noise.*). Declared so clients can gate the Demo Noise
    // applet on the HANDSHAKE instead of a dynamic_cast to this type — the
    // first production reader of extensionNamespaces (M0, #5263).
    caps.extensionNamespaces = {QStringLiteral("sim")};
    return caps;
}

void SimBackend::connectRadio(const RadioConnectRequest& request)
{
    if (m_session.phase != Session::Phase::Idle) { return; }
    const quint64 epoch = ++m_session.epoch;
    m_session.phase = Session::Phase::Starting;
    m_session.direct = request.serial.isEmpty();
    const QPointer<SimBackend> alive(this);
    emit connectionSessionStarting(epoch);
    if (!alive || epoch != m_session.epoch || m_session.phase != Session::Phase::Starting) { return; }
    if (m_session.direct) {
        completeConnection(epoch);
    } else {
        QMetaObject::invokeMethod(this, [this, epoch] { completeConnection(epoch); }, Qt::QueuedConnection);
    }
}

void SimBackend::completeConnection(quint64 epoch)
{
    const QPointer<SimBackend> alive(this);
    const auto starting = [alive, epoch] {
        return alive && alive->m_session.epoch == epoch && alive->m_session.phase == Session::Phase::Starting;
    };
    if (!starting()) { return; }
    emit connectionVersionReceived(QStringLiteral("1.4.0.0"));
    if (!starting()) { return; }

    RadioDelta radio;
    radio.model = demoModelName();
    radio.nickname = QStringLiteral("Demo Simulator");
    radio.slicesAvailable = capabilities().maxSlices;
    emit radioChanged(radio);
    if (!starting()) { return; }

    m_session.pans.insert(kPanId, ++m_session.revision);
    m_session.sliceLive = true;
    m_session.primaryReady = false;
    m_centerMhz = m_sliceFreqMhz;
    m_session.phase = Session::Phase::Live;
    const auto current = [alive, epoch] { return alive && alive->m_session.current(epoch); };
    emit connected();
    if (!current()) { return; }
    emit capabilitiesChanged();
    if (!current()) { return; }

    RadioStatusObservation reference;
    reference.kind = RadioStatusObservation::Kind::Oscillator;
    reference.statusEpoch = epoch;
    reference.oscillator.state = QStringLiteral("tcxo");
    reference.oscillator.setting = QStringLiteral("tcxo");
    reference.oscillator.locked = true;
    reference.oscillator.tcxoPresent = true;
    reference.oscillator.externalPresent = false;
    reference.oscillator.gpsPresent = false;
    emit radioStatusObserved(reference);
    if (!current()) { return; }

    // A connected observer can reserve additional displays. Publish the
    // primary first because the model assigns spectrum indices in order.
    pushPanCenterToSource(m_centerMhz);
    publishPan(kPanId, false);
    if (!current()) { return; }
    m_session.primaryReady = true;
    const auto reserved = m_session.pans;
    for (auto it = reserved.cbegin(); it != reserved.cend(); ++it) {
        if (it.key() != kPanId && m_session.pans.value(it.key()) == it.value()) {
            publishPan(it.key(), false);
            if (!current()) { return; }
        }
    }
    if (m_session.sliceLive) {
        SliceDelta slice;
        slice.letter = QStringLiteral("A");
        slice.panId = wirePanIdFor(kPanId);
        slice.frequency = m_sliceFreqMhz;
        slice.mode = m_sliceMode;
        slice.filterLow = m_filterLowHz;
        slice.filterHigh = m_filterHighHz;
        slice.active = true;
        slice.inUse = true;
        publishSlice(slice);
        if (!current()) { return; }
    }

    // connected() advances the base producer. Queue the topology first so
    // even the first frame has the live session and display revision.
    pushPanIndicesToSource();
    QMetaObject::invokeMethod(m_signalSource, [source = m_signalSource, session = pcmSession()] {
        source->startSession(session);
    }, Qt::QueuedConnection);
}

void SimBackend::disconnectRadio()
{
    disconnectRadio({});
}

void SimBackend::disconnectRadio(const RadioDisconnectRequest&)
{
    if (m_session.phase == Session::Phase::Idle || m_session.phase == Session::Phase::Closing) { return; }
    const bool removeDirectSlice = m_session.direct && m_session.sliceLive;
    m_session.phase = Session::Phase::Closing;
    m_session.pans.clear();
    m_session.sliceLive = false;
    retirePcmStreams();
    QMetaObject::invokeMethod(m_signalSource, &SimSignalSource::stop, Qt::QueuedConnection);
    const QPointer<SimBackend> alive(this);
    m_panStream->resetDaxChannelsForDisconnect();
    if (!alive) { return; }
    // Direct clients have no model staging area. RadioModel withdraws its
    // own live inventory on disconnect and may reclaim it on a fresh report.
    if (removeDirectSlice) {
        emit sliceRemoved(kSliceId);
        if (!alive) { return; }
    }
    m_session.phase = Session::Phase::Idle;
    emit disconnected();
}

std::optional<ConnectionSession> SimBackend::connectionSession() const
{
    if (!isConnected()) { return std::nullopt; }
    return ConnectionSession{m_session.epoch, kClientHandle, {}, {}, 0, ConnectionSession::Transport::Synthetic};
}

ReceiveTransportResult SimBackend::startReceiveTransport(bool)
{
    return {isConnected(), 0, ReceiveTransportResult::Transport::Synthetic};
}

bool SimBackend::isConnected() const
{
    return m_session.phase == Session::Phase::Live;
}

bool SimBackend::publishSlice(const SliceDelta& values)
{
    if (!isConnected() || !m_session.sliceLive || !values.frequency
        || !std::isfinite(*values.frequency) || *values.frequency <= 0.0
        || !values.mode || values.mode->isEmpty() || !values.filterLow || !values.filterHigh
        || *values.filterLow >= *values.filterHigh) {
        return false;
    }
    SliceObservation slice;
    slice.sliceId = kSliceId;
    slice.ownerHandle = kClientHandle;
    slice.statusEpoch = m_session.epoch;
    slice.values = values;
    emit sliceObserved(slice);
    return true;
}

void SimBackend::setSliceFrequency(int sliceId, double hz)
{
    if (!isConnected() || !m_session.sliceLive || sliceId != kSliceId || !std::isfinite(hz) || hz <= 0.0) {
        return;
    }
    m_sliceFreqMhz = hz / 1.0e6;
    // Tuning must move the audio we actually hear — queued to the source.
    QMetaObject::invokeMethod(m_signalSource,
                              [src = m_signalSource, mhz = m_sliceFreqMhz] {
        src->setVfoMhz(mhz);
    }, Qt::QueuedConnection);
    SliceDelta d;
    d.frequency = m_sliceFreqMhz;
    emit sliceChanged(kSliceId, d);   // radio is authoritative: echo the change back (Principle II)
}

void SimBackend::setSliceMode(int sliceId, const QString& mode)
{
    if (!isConnected() || !m_session.sliceLive || sliceId != kSliceId || mode.isEmpty()) {
        return;
    }
    const bool wasRtty = m_sliceMode.toUpper() == QLatin1String("RTTY");
    m_sliceMode = mode;
    // Lower-sideband family: LSB, DIGL, CWL, and RTTY, which a FLEX-8400
    // demodulates lower sideband with the dial at the 2125 Hz mark (#7420).
    // Everything else demodulates USB-style. Drives which side of the VFO the
    // birdie and the RTTY station are audible on.
    const QString up = mode.toUpper();
    const bool rtty = up == QLatin1String("RTTY");
    const bool lsb = (up == QLatin1String("LSB") || up == QLatin1String("DIGL")
                      || up == QLatin1String("CWL") || rtty);
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource, lsb, rtty] {
        src->setLowerSideband(lsb);
        src->setRttyMode(rtty);
    }, Qt::QueuedConnection);
    SliceDelta d;
    d.mode = m_sliceMode;
    // The RTTY passband a FLEX-8400 reports (filter_lo=-285 filter_hi=115):
    // around M and S, as ModeFilterPresets centers it. The previous passband
    // comes back when RTTY is left.
    if (rtty && !wasRtty) {
        m_preRttyFilter = {m_filterLowHz, m_filterHighHz};
        m_filterLowHz = -285;
        m_filterHighHz = 115;
    } else if (!rtty && wasRtty) {
        m_filterLowHz = m_preRttyFilter.first;
        m_filterHighHz = m_preRttyFilter.second;
    }
    if (rtty != wasRtty) {
        d.filterLow = m_filterLowHz;
        d.filterHigh = m_filterHighHz;
    }
    emit sliceChanged(kSliceId, d);
}

void SimBackend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
    if (!isConnected() || !m_session.sliceLive || sliceId != kSliceId || lowHz >= highHz) {
        return;
    }
    m_filterLowHz = lowHz;
    m_filterHighHz = highHz;
    SliceDelta d;
    d.filterLow = m_filterLowHz;
    d.filterHigh = m_filterHighHz;
    emit sliceChanged(kSliceId, d);
}

ReceiveDispatch SimBackend::requestSliceDsp(int sliceId, const SliceDspRequest& request)
{
    if (!isConnected() || !m_session.sliceLive || sliceId != kSliceId || !request.valid()
        || request.field != SliceDspRequest::Field::Enabled) {
        return ReceiveDispatch::Unsupported;
    }
    // These two controls already affect Demo's signal generator. Retiring the
    // synthetic wire route must not retire those audible effects with it.
    SliceDelta delta;
    if (request.feature == SliceDspRequest::Feature::Nb) {
        setDemoNb(request.enabled);
        delta.nb = request.enabled;
    } else if (request.feature == SliceDspRequest::Feature::Anf) {
        setDemoAnf(request.enabled);
        delta.anf = request.enabled;
    } else {
        return ReceiveDispatch::Unsupported;
    }
    emit sliceChanged(sliceId, delta);
    return ReceiveDispatch::Dispatched;
}

void SimBackend::setSliceAgc(int sliceId, const QString& mode, int thresholdDb)
{
    // The demo has no hardware AGC and no engine-side DSP chain to configure, so
    // there is nothing to translate the intent onto — but dropping it silently
    // would leave the UI showing a setting the "radio" never acknowledged. Record
    // it and echo it back, so the demo behaves like a radio that accepted the
    // change (Principle II: the radio is authoritative about its own state).
    if (!isConnected() || !m_session.sliceLive || sliceId != kSliceId) {
        return;
    }
    m_agcMode = mode;
    m_agcThresholdDb = thresholdDb;
    SliceDelta d;
    d.agcMode = m_agcMode;
    d.agcThreshold = m_agcThresholdDb;
    emit sliceChanged(kSliceId, d);
}

void SimBackend::setPanCenter(const QString& panId, double hz, PanCenterIntent)
{
    if (!isConnected() || publishedPanFrameIndex(panId) < 0 || !std::isfinite(hz) || hz <= 0.0) {
        return;
    }
    const double center = hz / 1.0e6;
    m_centerMhz = center;
    if (!m_session.primaryReady) { return; }
    pushPanCenterToSource(center);

    // Every view displays the same RF scene. A geometry callback may retune
    // it, replace a view, or end this session before the next report.
    const QPointer<SimBackend> alive(this);
    const quint64 epoch = m_session.epoch;
    const auto views = m_session.pans;
    for (auto it = views.cbegin(); it != views.cend(); ++it) {
        if (!alive || !m_session.current(epoch) || m_centerMhz != center) { return; }
        if (it.value() && m_session.pans.value(it.key()) == it.value()) {
            emit panCenterBandwidthChanged(wirePanIdFor(it.key()), center, kDemoPanBandwidthMhz);
        }
    }
}

void SimBackend::pushPanCenterToSource(double mhz)
{
    // RF-anchored signals follow the shared center, independently of the dial.
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource, mhz] {
        src->setPanCenterMhz(mhz);
    }, Qt::QueuedConnection);
}

void SimBackend::setKeying(bool key, const AetherSDR::TxCoordinator::Operation& operation, const AetherSDR::TxCoordinator::Completion& completion)
{
    Q_UNUSED(operation);
    Q_UNUSED(completion);
    // RX-only (capabilities().canTransmit == false): the engine TX guard above
    // the seam already denies keying. We DON'T transmit — but we do forward the
    // intent so the source mutes the synthetic RX while "keyed": the demo never
    // plays receive audio over a (would-be) transmit (Principle VI).
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource, key] {
        src->setKeyed(key);
    }, Qt::QueuedConnection);
}

void SimBackend::invokeExtension(const QString& ns, const QString& verb,
                                 quint64 requestId, const QVariant& arg)
{
    // The demo's only vendor namespace is "sim" — the fault-injection harness
    // (RFC #4288 #4). Everything else is unknown. A requestId of 0 means "no reply
    // expected"; anything else gets a correlated result/error so a caller waiting
    // on a reply is never left hanging.
    if (ns != QLatin1String("sim")) {
        if (requestId != 0)
            emit extensionError(requestId,
                                QStringLiteral("sim backend: unknown namespace '%1'").arg(ns));
        return;
    }
    if (!isConnected()) {
        if (requestId != 0)
            emit extensionError(requestId,
                                QStringLiteral("sim: not connected — connect the demo first"));
        return;
    }
    // Demo Noise scene verbs (M0, #5263) — the DemoApplet's controls, routed
    // through the seam instead of a dynamic_cast to this type. Compound args
    // ride a QVariantMap; a preset is its bare name.
    const auto rejectNoiseRequest = [this, requestId](const QString& reason) {
        if (requestId != 0) {
            emit extensionError(requestId, reason);
        }
    };
    const auto readNoiseChannel = [&rejectNoiseRequest](const QVariantMap& values,
                                                        QString* channel) {
        if (!values.contains(QStringLiteral("ch"))) {
            rejectNoiseRequest(QStringLiteral("sim: noise request is missing 'ch'"));
            return false;
        }
        *channel = values.value(QStringLiteral("ch")).toString();
        bool knownChannel = false;
        NoiseMixer::fromName(*channel, &knownChannel);
        if (!knownChannel) {
            rejectNoiseRequest(
                QStringLiteral("sim: unknown noise channel '%1'").arg(*channel));
        }
        return knownChannel;
    };
    const auto readFiniteNumber = [&rejectNoiseRequest](const QVariantMap& values,
                                                        const QString& key,
                                                        double* value) {
        bool converted = false;
        *value = values.value(key).toDouble(&converted);
        if (!values.contains(key) || !converted || !std::isfinite(*value)) {
            rejectNoiseRequest(
                QStringLiteral("sim: noise request has invalid '%1'").arg(key));
            return false;
        }
        return true;
    };
    if (verb == QLatin1String("noise.enable")) {
        if (arg.metaType().id() != QMetaType::QVariantMap) {
            rejectNoiseRequest(QStringLiteral("sim: noise.enable expects a map"));
            return;
        }
        const QVariantMap m = arg.toMap();
        QString channel;
        if (!readNoiseChannel(m, &channel)) {
            return;
        }
        if (!m.contains(QStringLiteral("on"))
            || m.value(QStringLiteral("on")).metaType().id() != QMetaType::Bool) {
            rejectNoiseRequest(QStringLiteral("sim: noise.enable has invalid 'on'"));
            return;
        }
        setDemoNoiseEnabled(channel, m.value(QStringLiteral("on")).toBool());
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{{QStringLiteral("applied"), true}});
        }
        return;
    }
    if (verb == QLatin1String("noise.level")) {
        if (arg.metaType().id() != QMetaType::QVariantMap) {
            rejectNoiseRequest(QStringLiteral("sim: noise.level expects a map"));
            return;
        }
        const QVariantMap m = arg.toMap();
        QString channel;
        double levelDb = 0.0;
        if (!readNoiseChannel(m, &channel)
            || !readFiniteNumber(m, QStringLiteral("db"), &levelDb)) {
            return;
        }
        setDemoNoiseLevel(channel, levelDb);
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{{QStringLiteral("applied"), true}});
        }
        return;
    }
    if (verb == QLatin1String("noise.knob")) {
        if (arg.metaType().id() != QMetaType::QVariantMap) {
            rejectNoiseRequest(QStringLiteral("sim: noise.knob expects a map"));
            return;
        }
        const QVariantMap m = arg.toMap();
        QString channel;
        const QString knob = m.value(QStringLiteral("knob")).toString();
        static const QSet<QString> kNoiseKnobs{
            QStringLiteral("hz"), QStringLiteral("rate"),
            QStringLiteral("freq"), QStringLiteral("prf")};
        double value = 0.0;
        if (!readNoiseChannel(m, &channel)) {
            return;
        }
        if (!m.contains(QStringLiteral("knob")) || !kNoiseKnobs.contains(knob)) {
            rejectNoiseRequest(
                QStringLiteral("sim: unknown noise knob '%1'").arg(knob));
            return;
        }
        if (!readFiniteNumber(m, QStringLiteral("v"), &value)) {
            return;
        }
        setDemoNoiseKnob(channel, knob, value);
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{{QStringLiteral("applied"), true}});
        }
        return;
    }
    if (verb == QLatin1String("noise.preset")) {
        const QString preset = arg.toString();
        if (arg.metaType().id() != QMetaType::QString
            || !NoiseMixer::allPresetNames().contains(preset)) {
            rejectNoiseRequest(
                QStringLiteral("sim: unknown noise preset '%1'").arg(preset));
            return;
        }
        loadDemoNoisePreset(preset);
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{{QStringLiteral("applied"), true}});
        }
        return;
    }
    const QPointer<SimBackend> alive(this);
    const quint64 epoch = m_session.epoch;
    const bool handled = applyFault(verb, arg);
    if (!alive || !m_session.current(epoch)) { return; }
    if (requestId != 0) {
        if (handled)
            emit extensionResult(requestId,
                                 QVariantMap{{QStringLiteral("fault"), verb},
                                             {QStringLiteral("applied"), true}});
        else
            emit extensionError(requestId,
                                QStringLiteral("sim: unknown fault '%1'").arg(verb));
    }
}

bool SimBackend::applyFault(const QString& fault, const QVariant& arg)
{
    // Fault-injection harness (RFC #4288 #4). Each verb drives AE down a
    // fail-closed path so the regression suite can assert safe degradation.
    // RX-only is preserved — nothing here keys TX.
    const QString f = fault.trimmed().toLower();
    if (f == QLatin1String("swr")) {
        bool ok = false;
        const double ratio = arg.toDouble(&ok);
        injectHighSwr(ok && ratio > 0 ? ratio : 3.0);   // default a protective 3.0:1
        return true;
    }
    if (f == QLatin1String("dropslice")) {
        injectDropSlice();
        return true;
    }
    if (f == QLatin1String("stallscope")) {
        QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource] {
            src->setScopeStalled(true);   // spectrum freezes; audio keeps flowing
        }, Qt::QueuedConnection);
        return true;
    }
    if (f == QLatin1String("disconnect")) {
        // Mid-operation disconnect through disconnectRadio(), as a user's would be.
        // Queued, so the caller's extensionResult precedes disconnected() on the
        // bare path too (rule 6). Until it lands isConnected() stays true: a sim
        // verb in the same turn passes the gate, a same-turn connectRadio() no-ops.
        QMetaObject::invokeMethod(this, [this, epoch = m_session.epoch] {
            if (m_session.current(epoch)) { disconnectRadio(); }
        }, Qt::QueuedConnection);
        return true;
    }
    if (f == QLatin1String("malformed")) {
        return injectMalformedStatus();
    }
    if (f == QLatin1String("clear")) {
        clearFaults();
        return true;
    }
    return false;   // unknown verb
}

MeterDef SimBackend::swrMeterDef()
{
    MeterDef def;
    def.index = kSwrMeterIndex;
    def.source = QStringLiteral("TX");
    def.name = QStringLiteral("SWR");
    def.unit = QStringLiteral("SWR");
    def.low = 1.0;
    def.high = 10.0;
    def.description = QStringLiteral("Demo fault-injected SWR");
    return def;
}

void SimBackend::injectHighSwr(double ratio)
{
    // The model may retire this session while it adds the meter.
    const QPointer<SimBackend> alive(this);
    const quint64 epoch = m_session.epoch;
    const MeterDef def = swrMeterDef();
    emit meterDefined(def);
    if (!alive || !m_session.current(epoch)) { return; }
    m_lastSwr = ratio;
    emit meterUpdate(def.source + QLatin1Char(':') + def.name, ratio);
}

void SimBackend::injectDropSlice()
{
    if (!m_session.sliceLive) { return; }
    m_session.sliceLive = false;
    SliceObservation slice;
    slice.sliceId = kSliceId;
    slice.ownerHandle = kClientHandle;
    slice.statusEpoch = m_session.epoch;
    slice.values.inUse = false;
    emit sliceObserved(slice);
}

bool SimBackend::injectMalformedStatus()
{
    // Only the fault bypasses publishSlice so the model sees an invalid
    // report without changing the signal source or the authoritative VFO.
    if (!isConnected() || !m_session.sliceLive) { return false; }
    SliceObservation slice;
    slice.sliceId = kSliceId;
    slice.ownerHandle = kClientHandle;
    slice.statusEpoch = m_session.epoch;
    slice.values.frequency = std::numeric_limits<double>::quiet_NaN();
    emit sliceObserved(slice);
    return true;
}

std::optional<ReceiveStreamDiagnostics> SimBackend::receiveStreamDiagnostics() const
{
    // Preserve the automation inventory without registering synthetic displays on UDP.
    ReceiveStreamDiagnostics result;
    for (auto it = m_session.pans.cbegin(); it != m_session.pans.cend(); ++it) {
        if (!it.value()) { continue; }
        result.registered.pans.insert(wirePanIdFor(it.key()).toUInt(nullptr, 0));
        result.registered.waterfalls.insert(wireWfIdFor(it.key()).toUInt(nullptr, 0));
    }
    return result;
}

QString SimBackend::wirePanIdFor(int index)
{
    return QStringLiteral("0x%1").arg(0x40000000u + static_cast<quint32>(index),
                                      8, 16, QLatin1Char('0'));
}

QString SimBackend::wireWfIdFor(int index)
{
    return QStringLiteral("0x%1").arg(0x42000000u + static_cast<quint32>(index),
                                      8, 16, QLatin1Char('0'));
}

int SimBackend::wirePanIndexOf(const QString& panId)
{
    bool ok = false;
    const quint32 raw = panId.mid(2).toUInt(&ok, 16);
    if (!ok || raw < 0x40000000u || raw >= 0x40000000u + 64u)
        return -1;
    return static_cast<int>(raw - 0x40000000u);
}

void SimBackend::pushPanIndicesToSource()
{
    const QList<int> indices = m_session.pans.keys();
    QMetaObject::invokeMethod(m_signalSource,
                              [src = m_signalSource, indices, revision = m_session.revision] {
        src->setPanIndices(indices, revision);
    }, Qt::QueuedConnection);
}

bool SimBackend::createPanadapter()
{
    return createPanadapterWithId(nullptr);
}

ReceiveDispatch SimBackend::requestPanLifecycle(const PanLifecycleRequest& request,
    const PanLifecycleCompletion& completion, const RadioControlFence& current)
{
    if (request.action != PanLifecycleAction::Create) {
        return IRadioBackend::requestPanLifecycle(request, completion, current);
    }
    if (current && !current()) { return ReceiveDispatch::Unsupported; }
    QString id;
    const bool accepted = createPanadapterWithId(&id);
    if (completion) {
        completion({{accepted ? RadioControlReply::Kind::Accepted : RadioControlReply::Kind::Refused,
                     accepted ? 0 : -1, {}}, id, {}});
    }
    return accepted ? ReceiveDispatch::Dispatched : ReceiveDispatch::Unsupported;
}

bool SimBackend::createPanadapterWithId(QString* createdId)
{
    if (!isConnected() || m_session.pans.size() >= capabilities().maxPanadapters) { return false; }
    int index = 0;
    while (m_session.pans.contains(index)) { ++index; }
    if (createdId) { *createdId = wirePanIdFor(index); }
    m_session.pans.insert(index, ++m_session.revision);
    if (m_session.primaryReady) {
        pushPanIndicesToSource();
        publishPan(index, false);
    }
    return true;
}

bool SimBackend::removePanadapter(const QString& panId)
{
    const int index = wirePanIndexOf(panId);
    if (!isConnected() || index <= kPanId || panId.toLower() != wirePanIdFor(index)
        || !m_session.pans.contains(index)) {
        return false;
    }
    // Reserve the slot through both retirement callbacks to prevent a
    // replacement waterfall from being retired by the old pan's removal.
    if (!m_session.pans.value(index)) { return false; }
    const QPointer<SimBackend> alive(this);
    const quint64 epoch = m_session.epoch;
    m_session.pans[index] = 0;
    ++m_session.revision;
    if (m_session.primaryReady) { publishPan(index, true); }
    if (alive && m_session.current(epoch)) {
        m_session.pans.remove(index);
        pushPanIndicesToSource();
    }
    return true;
}

void SimBackend::publishPan(int index, bool removed)
{
    const quint64 epoch = m_session.epoch;
    const quint64 lease = m_session.pans.value(index);
    const auto current = [self = QPointer<SimBackend>(this), epoch, index, lease] {
        return self && self->m_session.current(epoch) && self->m_session.pans.contains(index)
            && self->m_session.pans.value(index) == lease;
    };
    DisplayObservation display;
    display.statusEpoch = epoch;
    display.id = wirePanIdFor(index);
    display.pairedId = wireWfIdFor(index);
    display.sourceHandle = kClientHandle;
    display.ownerHandle = kClientHandle;
    display.removed = removed;
    if (!removed) {
        display.values.xPixels = 1024;
        display.values.yPixels = 700;
    }
    emit displayObserved(display);
    if (!current()) { return; }
    display.kind = DisplayObservation::Kind::Waterfall;
    display.values = {};
    std::swap(display.id, *display.pairedId);
    emit displayObserved(display);
    if (!current() || removed) { return; }
    emit panCenterBandwidthChanged(wirePanIdFor(index), m_centerMhz, kDemoPanBandwidthMhz);
    if (!current()) { return; }
    emit panWaterfallLineDurationChanged(wirePanIdFor(index), kWaterfallRate);
}

void SimBackend::clearFaults()
{
    // Resume normal operation: un-stall the scope and drop SWR back to nominal.
    // (dropslice/disconnect are one-shot state changes recovered by reconnect,
    // not by clear — clear only reverses the *sustained* faults.)
    QMetaObject::invokeMethod(m_signalSource, [src = m_signalSource] {
        src->setScopeStalled(false);
    }, Qt::QueuedConnection);
    if (m_lastSwr > 1.0) {
        injectHighSwr(1.1);
    }
}

}  // namespace AetherSDR
