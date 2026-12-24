#include "core/backends/sim/SimBackend.h"
#include "core/backends/flex/FlexLanSession.h"
#include "core/AppActivity.h"

#include <QtEndian>
#include <QThread>

#include <cmath>

#include "core/backends/flex/RadioConnection.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/sim/SimSignalSource.h"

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

    // Gated on m_connected, not plain signal-to-signal: stop() reaches the
    // worker QUEUED, so frames it emitted before stopping can deliver here
    // AFTER disconnectRadio() returned — and the seam contract is that a
    // disconnected backend emits nothing (sim_backend_test pins it; the
    // unguarded forward was a latent flake that fired on the slower build).
    connect(m_signalSource, &SimSignalSource::audioFrameReady,
            this, [this](const PcmFrame& frame) {
                if (m_connected && frame.stream().session == pcmSession()) {
                    publishLegacyAudio(frame.legacyStereo24());
                }
            });
    connect(m_signalSource, &SimSignalSource::sliceAudioFrameReady,
            this, [this](int sliceId, const PcmFrame& frame) {
                if (m_connected && frame.stream().session == pcmSession()) {
                    publishLegacySliceAudio(sliceId, frame.legacyStereo24());
                }
            });
    // m_connected drops a row arriving after disconnected(); the session drops
    // a row the previous session's worker queued that lands after a reconnect.
    connect(m_signalSource, &SimSignalSource::spectrumFrameReady,
            this, [this](int panId, quint64 session, const QByteArray& bins) {
                if (m_connected && session == pcmSession()) {
                    emit spectrumFrameReady(panId, bins);
                }
            });

    // ---- Path B (RFC #4288): own a RadioConnection + PanadapterStream in
    // synthetic-demo mode, mirroring FlexBackend's ctor (same load-bearing #502
    // order: panStream thread FIRST, then connection). RadioModel harvests these
    // via connection()/panStream() and drives them exactly as it drives Flex's.
    // The synthetic wire behaviour lives in RadioConnection
    // (startSyntheticDemoConnect on a demo target) — no new wire logic here. The
    // PanadapterStream we vend stays deliberately IDLE: this backend produces the
    // demo's audio and spectrum itself, from the one NoiseMixer below, so a single
    // scene drives both what is heard and what is displayed.
    m_networkThread = new QThread(this);
    m_networkThread->setObjectName("SimPanadapterStream");
    m_panStream = new PanadapterStream;   // no parent — moved to thread
    m_panStream->moveToThread(m_networkThread);
    connect(m_networkThread, &QThread::started, m_panStream, &PanadapterStream::init);
    m_networkThread->start();

    m_connThread = new QThread(this);
    m_connThread->setObjectName("SimRadioConnection");
    m_connection = new RadioConnection;   // no parent — moved to thread
    m_connection->moveToThread(m_connThread);
    connect(m_connThread, &QThread::started, m_connection, &RadioConnection::init);
    m_connThread->start();

    m_statusIngress.bind(m_connection);
    m_lanSession = std::make_unique<FlexLanSession>(m_connection, m_panStream, &m_statusIngress);
    connect(m_lanSession.get(), &FlexLanSession::pingMeasured, this, &IRadioBackend::connectionPingMeasured);
    connect(m_lanSession.get(), &FlexLanSession::starting, this, &IRadioBackend::connectionSessionStarting);
    connect(m_lanSession.get(), &FlexLanSession::errorOccurred, this, &IRadioBackend::connectionError);
    connect(m_lanSession.get(), &FlexLanSession::versionReceived, this, &IRadioBackend::connectionVersionReceived);

    // Route the synthetic wire's demo intents back into this backend: ANF/NB to the
    // mixer, VFO/mode to the seam slice intents (the demo SliceModel's intent path
    // targets m_flexBackend, which is null in demo mode). Queued: m_connection lives
    // on its worker thread.
    connect(m_connection, &RadioConnection::demoAnfChanged, this,
            [this](bool on) { setDemoAnf(on); }, Qt::QueuedConnection);
    connect(m_connection, &RadioConnection::demoNbChanged, this,
            [this](bool on) { setDemoNb(on); }, Qt::QueuedConnection);
    connect(m_connection, &RadioConnection::demoVfoChanged, this,
            [this](double mhz) { setSliceFrequency(0, mhz * 1.0e6); },
            Qt::QueuedConnection);
    connect(m_connection, &RadioConnection::demoModeChanged, this,
            [this](const QString& mode) { setSliceMode(0, mode); },
            Qt::QueuedConnection);

    // RadioModel decodes Flex wire status only through FlexBackend (null in demo),
    // so the initial state goes out as seam deltas (RFC #4288), 150 ms later so
    // RadioModel has created the SliceModel and claimed the pan (~50 ms). One
    // ordered handler (#6095): gate and pan list are set before connected(), so a
    // slot sees isConnected() and a pan it creates is not reset; the base class
    // bumps pcmSession() on connected(), so the startSession() capture follows it.
    connect(m_lanSession.get(), &FlexLanSession::connected, this, [this]() {
        m_connected = true;
        // The wire script claims pan 0; dynamic creates append (#4887 ph 4).
        m_wirePanIds = QStringList{wirePanIdFor(0)};
        m_pansAwaitingGeometry.clear();
        pushPanIndicesToSource();
        const QPointer<SimBackend> alive(this);
        emit connected();
        if (!alive || !m_connected || !m_lanSession->isConnected()) { return; }
        QMetaObject::invokeMethod(m_signalSource, [source = m_signalSource, session = pcmSession()] {
            source->startSession(session);
        },
                                  Qt::QueuedConnection);
        QTimer::singleShot(150, this, [this, session = pcmSession()]() {
            if (m_connected && session == pcmSession()) { emitInitialState(); }
        });
    });
    // One handler closes the forward gate and THEN announces disconnected()
    // (#6084), so no queued worker row can be delivered in between.
    connect(m_lanSession.get(), &FlexLanSession::disconnected, this, [this]() {
        m_connected = false;
        m_statusIngress.clearExtensionHandles();
        m_panStream->resetDaxChannelsForDisconnect();   // as FlexBackend (#3305)
        m_wirePanIds.clear();
        m_pansAwaitingGeometry.clear();
        QMetaObject::invokeMethod(m_signalSource, &SimSignalSource::stop,
                                  Qt::QueuedConnection);
        emit disconnected();
    });

    // Seam geometry for dynamically created pans (#4887 phase 4): each needs the
    // panCenterBandwidthChanged bridge pan 0 gets in emitInitialState(), but only
    // after RadioModel has claimed the pan or the geometry is cached by index and
    // the pane starts blank. The zero-timer hop runs after RadioModel has handled
    // the accepted line, regardless of connection order.

    m_statusIngress.setDecodeValues(false);   // the native producer owns the values
    // Identity only: a TGXL named in replayed captured status.
    connect(&m_statusIngress, &FlexStatusIngress::tunerChanged, this, &IRadioBackend::tunerChanged);
    connect(&m_statusIngress, &FlexStatusIngress::amplifierChanged, this, &IRadioBackend::amplifierChanged);
    // The native producer has no setup inventory; replayed setup status is the Demo's.
    connect(&m_statusIngress, &FlexStatusIngress::setupStatusObserved, this, &IRadioBackend::setupStatusObserved);
    // Radio-global values are the native producer's; the synthetic wire's
    // client, oscillator and static-network reports are relayed.
    connect(&m_statusIngress, &FlexStatusIngress::radioStatusObserved, this,
            [this](const RadioStatusObservation& observation) {
        if (observation.kind != RadioStatusObservation::Kind::Radio) { emit radioStatusObserved(observation); }
    });
    // Slice identity, ownership, presence and mode list: Demo publishes its
    // values through its native sliceChanged producer.
    connect(&m_statusIngress, &FlexStatusIngress::sliceObserved, this,
            [this](const SliceObservation& observation) {
        SliceObservation lifecycle = observation;
        lifecycle.values = {};
        lifecycle.values.inUse = observation.values.inUse;
        emit sliceObserved(lifecycle);
    });
    connect(&m_statusIngress, &FlexStatusIngress::displayObserved, this,
            [this](DisplayObservation observation) {
        if (!m_connected) { return; }
        // Demo geometry/rates come from its native producer. The synthetic
        // connection supplies resource identity and resize observations only.
        DisplayValues dimensions;
        dimensions.xPixels = observation.values.xPixels;
        dimensions.yPixels = observation.values.yPixels;
        observation.values = dimensions;
        emit displayObserved(observation);
    });
    connect(&m_statusIngress, &FlexStatusIngress::lineAccepted, this,
            [this](const ParsedMessage& line) {
        if (line.type != MessageType::Status || m_pansAwaitingGeometry.isEmpty()
            || !line.object.startsWith(QLatin1String("display pan ")))
            return;
        const QString panId = line.object.section(QLatin1Char(' '), 2, 2).toLower();
        if (!m_pansAwaitingGeometry.remove(panId))
            return;
        QTimer::singleShot(0, this, [this, panId, session = pcmSession()]() {
            if (!m_connected || session != pcmSession())
                return;
            emit panCenterBandwidthChanged(panId, m_sliceFreqMhz,
                                           kDemoPanBandwidthMhz);
            emit panWaterfallLineDurationChanged(panId, kWaterfallRate);
        });
    });
}

SimBackend::~SimBackend()
{
    m_lanSession.reset();
    // Mirror FlexBackend teardown: sever our lifecycle observation first, then
    // tear down connection (BlockingQueued disconnect → deleteLater → thread
    // quit/wait), then panStream — the #502 order.
    if (m_connection)
        disconnect(m_connection, nullptr, this, nullptr);
    m_statusIngress.unbind();

    // The producer goes first: stop the tick on its own thread, then let the
    // thread drain — the same BlockingQueued-stop shape as the two below.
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

    if (m_connection && m_connThread && m_connThread->isRunning()) {
        QMetaObject::invokeMethod(m_connection, &RadioConnection::disconnectFromRadio,
                                  Qt::BlockingQueuedConnection);
        m_connection->deleteLater();
        m_connThread->quit();
        m_connThread->wait(3000);
    } else {
        delete m_connection;
    }
    m_connection = nullptr;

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
    // The demo vends a RadioConnection (RFC #4288 Route A) but understands no
    // `band_zoom=`/`segment_zoom=`, so it declares absence explicitly -- the
    // case a bare hasCommandPlane() test would have got wrong.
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
    caps.voxControl = std::nullopt;
    caps.txMonitorControl = std::nullopt;
    caps.lineoutControl = std::nullopt;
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
    if (!request.serial.isEmpty()) {
        if (m_connected || m_lanSession->active()) { return; }
        RadioConnectRequest demo = request;
        demo.serial = demoSerial();
        m_lanSession->connectRadio(demo);
        return;
    }
    if (m_connected) {
        return;   // idempotent — a second connect is a no-op, not a reset
    }
    m_connected = true;
    emit connected();
    emit capabilitiesChanged();
    emitInitialState();
    QMetaObject::invokeMethod(m_signalSource, [source = m_signalSource, session = pcmSession()] {
            source->startSession(session);
        },
                              Qt::QueuedConnection);   // synthetic RX begins
}

void SimBackend::disconnectRadio()
{
    disconnectRadio({});
}

void SimBackend::disconnectRadio(const RadioDisconnectRequest& request)
{
    retirePcmStreams();
    const bool lanActive = m_lanSession->active();
    m_lanSession->disconnectRadio(request);
    if (lanActive) { return; }
    if (!m_connected) { return; }
    QMetaObject::invokeMethod(m_signalSource, &SimSignalSource::stop, Qt::QueuedConnection);
    m_connected = false;
    m_panStream->resetDaxChannelsForDisconnect();
    emit sliceRemoved(kSliceId);
    emit disconnected();
}

std::optional<ConnectionSession> SimBackend::connectionSession() const
{
    return m_lanSession->snapshot();
}

ReceiveTransportResult SimBackend::startReceiveTransport(bool rebind)
{
    return m_lanSession->startReceiveTransport(rebind);
}

bool SimBackend::isConnected() const { return m_connected; }

void SimBackend::emitInitialState()
{
    // Radio-global snapshot: identity + free-slot count. Present-only fields.
    RadioDelta radio;
    radio.model = demoModelName();
    radio.nickname = QStringLiteral("Demo Simulator");
    radio.slicesAvailable = capabilities().maxSlices;
    emit radioChanged(radio);

    // Native Demo values accompany the synthetic resource lifecycle; synthetic
    // display observations carry only identity and dimensions.
    emit panCenterBandwidthChanged(QStringLiteral("0x40000000"),
                                   m_sliceFreqMhz, kDemoPanBandwidthMhz);
    pushPanCenterToSource(m_sliceFreqMhz);

    emit panWaterfallLineDurationChanged(QStringLiteral("0x40000000"),
                                         kWaterfallRate);

    // SimBackend owns the canonical receiver values. Its synthetic transport
    // contributes lifecycle/ownership only, so native state is published once.
    SliceDelta slice;
    slice.letter = QStringLiteral("A");
    slice.panId = QStringLiteral("0x40000000");
    slice.frequency = m_sliceFreqMhz;
    slice.mode = m_sliceMode;
    slice.filterLow = m_filterLowHz;
    slice.filterHigh = m_filterHighHz;
    slice.active = true;
    slice.inUse = true;
    emit sliceChanged(kSliceId, slice);
}

void SimBackend::setSliceFrequency(int sliceId, double hz)
{
    if (!m_connected || sliceId != kSliceId) {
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
    if (!m_connected || sliceId != kSliceId) {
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
    if (!m_connected || sliceId != kSliceId) {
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
    if (!m_connected || sliceId != kSliceId || !request.valid()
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
    if (!m_connected || sliceId != kSliceId) {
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
    // The demo's panadapter centre is driven by its owned PanadapterStream (Route
    // A), which paints a fixed synthetic window around the slice, so there is no
    // DDC/NCO to move here. Accept the intent and re-assert the pan state so the
    // display and the model stay in agreement rather than drifting apart.
    Q_UNUSED(panId);
    if (!m_connected) {
        return;
    }
    emit panCenterBandwidthChanged(QStringLiteral("0x40000000"),
                                   hz / 1.0e6, kDemoPanBandwidthMhz);
    pushPanCenterToSource(hz / 1.0e6);
}

void SimBackend::pushPanCenterToSource(double mhz)
{
    // The spectrum rows are drawn around pan 0's center, which does not
    // follow the dial; RF-anchored signals are placed relative to it (#7420).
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
    if (!m_connected) {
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
    const bool handled = applyFault(verb, arg);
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
        QMetaObject::invokeMethod(this, [this] { disconnectRadio(); }, Qt::QueuedConnection);
        return true;
    }
    if (f == QLatin1String("malformed")) {
        injectMalformedStatus();
        return true;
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
    // Define an SWR meter and report a high reading, exercising the meter decode
    // and display path — the meaningful RX-safe slice of SWR handling (the demo is
    // RX-only, so no real TX foldback fires).
    //
    // Scope note: this shows up in MeterModel and in automation `get meters`, but
    // NOT in the HLTH applet. That applet only credits SWR while forward power
    // qualifies (>= 0.75 W) and forces 1.0 otherwise, and the demo defines no
    // FWDPWR meter — so do not read a quiet HLTH panel as this verb failing.
    const MeterDef def = swrMeterDef();
    emit meterDefined(def);
    // Meter values ride the data plane as raw quint16 (fixed-point ×256 on Flex).
    // MeterModel::updateValues(ids, vals) applies them; hand it our meter id with
    // the scaled reading so the HealthApplet sees a live high-SWR value.
    // ⚠ The meter id MUST be "SOURCE:NAME". RadioModel's meterUpdate handler
    // splits on the colon and returns early when there is none, so the bare
    // "SWR" this used to emit was silently dropped: `sim swr 3.5` returned
    // ok:true while nothing ever reached MeterModel or the HealthApplet — a
    // no-op that read as a working verb. Source and name here must match the
    // MeterDef above (source "TX", name "SWR").
    emit meterUpdate(def.source + QLatin1Char(':') + def.name, ratio);
    m_lastSwr = ratio;
}

void SimBackend::injectDropSlice()
{
    // Exercise the same typed retirement path as a radio's in_use=0 report.
    // Reconnect restores the canonical receiver via emitInitialState().
    pushFaultStatus(QStringLiteral(
        "SDE300001|slice 0 client_handle=0xDE300001 in_use=0"));
}

void SimBackend::injectMalformedStatus()
{
    // Push a deliberately garbled slice status so AE's decoder must fail closed
    // (present-only + ok-guarded carry — the slice decoder drops malformed present
    // fields rather than applying them). A real radio never sends this; AE must
    // NOT retune/reset the VFO to 0 or crash. Assertion: VFO/slice unaffected.
    // RF_frequency is non-numeric garbage; the ok-guarded toDouble drops it.
    pushFaultStatus(QStringLiteral(
        "SDE300001|slice 0 client_handle=0xDE300001 "
        "RF_frequency=NOT_A_NUMBER mode=ZZ filter_lo=abc filter_hi=xyz"));
}

void SimBackend::pushFaultStatus(const QString& line)
{
    // Route a synthetic wire status line through the owned RadioConnection's
    // receive path (queued onto its worker thread), so AE decodes it exactly as a
    // radio-sent status. Used by the wire-format faults (dropslice, malformed).
    if (m_connection)
        QMetaObject::invokeMethod(m_connection, "injectFaultStatus",
                                  Qt::QueuedConnection, Q_ARG(QString, line));
}

// ---- Multi-pan demo (#4887 phase 4) ----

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
    QList<int> indices;
    for (const QString& id : m_wirePanIds) {
        const int idx = wirePanIndexOf(id);
        if (idx >= 0)
            indices.append(idx);
    }
    QMetaObject::invokeMethod(m_signalSource,
                              [src = m_signalSource, indices]() {
        src->setPanIndices(indices);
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
    // The seam branch of RadioModel::createPanadapter() lands here (the demo
    // has no m_flexBackend). Mint the pan the way pan 0 was minted: inject
    // the SAME "display pan"/"display waterfall" status shape the synthetic
    // connect script uses (RadioConnection::startSyntheticDemoConnect), so
    // RadioModel claims it over the wire and ONE path creates a demo pane.
    // The normalized geometry bridge is emitted by the ctor's status-ingress
    // listener once the claim has landed.
    if (!m_connected)
        return false;
    if (m_wirePanIds.size() >= capabilities().maxPanadapters)
        return false;   // RadioModel announces panadapterLimitReached

    // Lowest free index, so remove-then-create reuses the slot — mirroring
    // RadioModel::neutralPanIndexFor(), which keeps the two sides' index
    // spaces agreeing across arbitrary create/remove sequences.
    int index = 0;
    while (m_wirePanIds.contains(wirePanIdFor(index)))
        ++index;
    const QString panId = wirePanIdFor(index);
    const QString wfId  = wireWfIdFor(index);
    if (createdId) { *createdId = panId; }

    // Centered on the current VFO: the demo's spectrum row IS the ±4 kHz
    // audio scene, so every pan views the same antenna and the same span
    // lockstep applies (see kDemoPanBandwidthMhz).
    pushFaultStatus(QStringLiteral(
        "SDE300001|display pan %1 client_handle=0xDE300001 "
        "waterfall=%2 center=%3 bandwidth=%4 "
        "min_dbm=-140 max_dbm=-20 x_pixels=1024 y_pixels=700 fps=25 "
        "ant_list=ANT1")
        .arg(panId, wfId,
             QString::number(m_sliceFreqMhz, 'f', 6),
             QString::number(kDemoPanBandwidthMhz, 'f', 6)));
    pushFaultStatus(QStringLiteral(
        "SDE300001|display waterfall %1 client_handle=0xDE300001 "
        "panadapter=%2 line_duration=%3 auto_black=1 "
        "black_level=15 color_gain=50")
        .arg(wfId, panId, QString::number(kWaterfallRate)));

    m_wirePanIds.append(panId);
    m_pansAwaitingGeometry.insert(panId);
    pushPanIndicesToSource();
    return true;
}

bool SimBackend::removePanadapter(const QString& panId)
{
    if (!m_connected)
        return false;
    const QString normalized = panId.toLower();
    if (!m_wirePanIds.contains(normalized))
        return false;
    // Pan 0 hosts the demo slice. A real radio tears a pan's slices down
    // with it, and a demo that silently orphaned its only slice would be
    // exercising a state no radio produces — refuse instead, the same
    // "declined" a backend gives for its last receiver.
    if (wirePanIndexOf(normalized) == 0)
        return false;

    // Teardown pair, mirroring the real Flex wire (#3843): the pan AND its
    // waterfall, or the waterfall inventory keeps the orphan forever.
    const int index = wirePanIndexOf(normalized);
    pushFaultStatus(QStringLiteral("SDE300001|display pan %1 removed")
                        .arg(normalized));
    pushFaultStatus(QStringLiteral("SDE300001|display waterfall %1 removed")
                        .arg(wireWfIdFor(index)));

    m_wirePanIds.removeAll(normalized);
    m_pansAwaitingGeometry.remove(normalized);
    pushPanIndicesToSource();
    return true;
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
        // Re-assert the DEFINITION before the value. A disconnect in between runs
        // RadioModel::onDisconnected -> MeterModel::clear(), which drops the def;
        // updateValueByName() then finds no such meter and the clear is silently
        // discarded. Defining is idempotent, so this is safe when it survived.
        emit meterDefined(swrMeterDef());
        // "SOURCE:NAME" — same requirement as injectHighSwr(); a bare "SWR" is
        // dropped by RadioModel's handler, so the meter would have stayed pinned
        // at the fault value even after a clear.
        emit meterUpdate(QStringLiteral("TX:SWR"), 1.1);   // nominal
        m_lastSwr = 1.1;
    }
}

}  // namespace AetherSDR
