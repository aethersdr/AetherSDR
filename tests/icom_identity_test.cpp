// Socket-free: real backend/session objects, but no session.start(), sockets,
// peer firmware, capture device, or live radio. Feed literal CI-V replies.
#include "core/backends/icom/IcomCivBackend.h"
#include "core/backends/icom/IcomSession.h"
#include "core/AudioEngine.h"
#include "models/RadioModel.h"
#include "models/CwxModel.h"
#include "core/backends/icom/IcomSettings.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QTemporaryDir>
#include <algorithm>
#include <cstdio>
#include <optional>

using namespace AetherSDR;
using namespace AetherSDR::icom;

namespace AetherSDR::icom {
struct IcomCivBackendTestAccess {
    static void connect(IcomCivBackend& b, const QString& name,
                        std::uint8_t seed = 0xA4, bool pinned = false)
    {
        b.disconnectRadio();
        b.m_civTrace.clear();
        b.m_session = std::make_unique<IcomSession>();
        b.m_session->setCivAddress(seed);
        b.m_civSeedAddress = seed;
        b.m_civAddressPinned = pinned;
        b.onSessionConnected(name);
    }
    static void inject(IcomCivBackend& b, const QByteArray& bytes,
                       std::uint64_t generation)
    {
        const auto frame = parseFrame({
            reinterpret_cast<const std::uint8_t*>(bytes.constData()),
            static_cast<std::size_t>(bytes.size())});
        if (frame) {
            b.onCivFrame(*frame, generation);
        }
    }
    static void inject(IcomCivBackend& b, const char* hex)
    {
        inject(b, QByteArray::fromHex(hex), b.m_sessionGeneration);
    }
    static std::uint8_t address(const IcomCivBackend& b) { return b.m_session->civAddress(); }
    static std::uint64_t generation(const IcomCivBackend& b) { return b.m_sessionGeneration; }
    static bool ambiguous(const IcomCivBackend& b) { return b.m_civAmbiguous; }
    static void markKeyed(IcomCivBackend& b) { b.m_keyed = true; }
    static bool keyed(const IcomCivBackend& b) { return b.m_keyed; }
    // #5311 made m_keyed RADIO state, moved only by a decoded 1C 00 readback.
    // What the client controls — and what the ambiguity branch has to get
    // right — is the unkey INTENT and the address it was sent to.
    static bool unkeyIntended(const IcomCivBackend& b)
    { return b.m_pendingPttIntent && !*b.m_pendingPttIntent; }
    static void dispatchReady(IcomCivBackend& b)
    {
        // A command's enqueue time can cross the millisecond sampled by its
        // immediate pump. Advance the existing socket-free dispatch seam,
        // without assuming the whole identity callback fits in one tick.
        b.pumpCiv(b.nowMs());
    }
    static void advertise(IcomCivBackend& b, std::uint8_t address)
    { b.m_session->m_advertisedCivAddress = address; }
    static void enableWake(IcomCivBackend& b, uint modelId)
    { b.m_wakeOnConnect = true; b.m_wakeModelId = modelId; }
    static void awaitWake(IcomCivBackend& b) { b.m_waitingForWake = true; }
    static void timeout(IcomCivBackend& b) { b.requestCivIdentity(b.m_sessionGeneration); }
    static void expireAndTimeout(IcomCivBackend& b, qint64& virtualNowMs)
    {
        virtualNowMs += IcomCivBackend::kCivDetectIntervalMs;
        b.pumpCiv(virtualNowMs);
        b.requestCivIdentity(b.m_sessionGeneration);
        b.pumpCiv(virtualNowMs);
    }
    static qint64 now(const IcomCivBackend& b) { return b.nowMs(); }
    static void staleRetry(IcomCivBackend& b, std::uint64_t generation)
    { b.requestCivIdentity(generation); }
    static int attempts(const IcomCivBackend& b) { return b.m_civDetectAttempts; }
    static constexpr int detectMaxAttempts() { return IcomCivBackend::kCivDetectMaxAttempts; }
    static constexpr int wakeDetectMaxAttempts() { return IcomCivBackend::kCivDetectWakeMaxAttempts; }
    static constexpr int detectIntervalMs() { return IcomCivBackend::kCivDetectIntervalMs; }
    static bool retrying(const IcomCivBackend& b)
    { return b.m_civDetectTimer && b.m_civDetectTimer->isActive(); }
    static QStringList outbound(const IcomCivBackend& b)
    {
        QStringList frames;
        for (const auto& e : b.m_civTrace) {
            if (e.outbound) { frames << e.hex; }
        }
        return frames;
    }
};
}

namespace AetherSDR {
struct RadioModelWakeTestAccess {
    static IcomCivBackend& prepare(RadioModel& model)
    {
        model.teardownBackend();
        model.setupBackend(QStringLiteral("icom"));
        model.m_lastInfo.address = QHostAddress(QStringLiteral("127.0.0.1"));
        model.m_lastInfo.family = QStringLiteral("icom");
        return *static_cast<IcomCivBackend*>(model.m_backend.get());
    }
    static bool retrying(const RadioModel& model) { return model.m_reconnectTimer.isActive(); }
    static quint64 generation(const RadioModel& model) { return model.m_radioWakeGeneration; }
    static void fail(RadioModel& model) { model.onConnectionError(QStringLiteral("injected wake failure")); }
};
}

namespace {
int failures = 0;
void waitMs(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}
void check(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir settings;
    qputenv("AETHER_SETTINGS_DIR", settings.path().toUtf8());
    IcomSettings::reset();
    check(!IcomSettings::wakeOnConnect(), "wake-on-connect defaults off");
    IcomSettings::setWakeOnConnect(true);
    check(IcomSettings::wakeOnConnect(), "wake policy round-trips through the Icom document");
    IcomSettings::setWakeOnConnect(false);
    AudioEngine audio;
    TxCoordinator coordinator([](const auto&, auto) {});
    const auto operation = coordinator.acquire(coordinator.registerActor({true, 0}), TxCoordinator::monotonicMs()).operation;
    const auto context = coordinator.mediaContext(coordinator.registerProducer(), operation);
    IcomCivBackend backend;
    QString nickname;
    QStringList antennas;
    QStringList preamps;
    int publications = 0;
    int audioFrames = 0;
    QObject::connect(&backend, &IRadioBackend::radioChanged,
                     [&](const RadioDelta& d) {
        if (d.nickname) { nickname = *d.nickname; }
    });
    QObject::connect(&backend, &IRadioBackend::sliceChanged,
                     [&](int, const SliceDelta& d) {
        if (d.rxAntennaList) { antennas = *d.rxAntennaList; }
    });
    QObject::connect(&backend, &IRadioBackend::panPreampInfoChanged,
                     [&](const QString&, const QStringList& labels) { preamps = labels; });
    QObject::connect(&backend, &IRadioBackend::capabilitiesChanged, [&] {
        ++publications;
        // Exercise the production lifecycle with capture off: TCI PCM does not
        // require a microphone. No QAudioSource or network TX stream is opened.
        audio.applyBackendAudioCapabilities(backend.isConnected(), backend.capabilities(),
                                            false, {});
    });
    // The source of the last frame that reached the seam, so each entry point's
    // tag is asserted BEHAVIOURALLY rather than by reading the source file.
    // AGENTS.md prefers this to a grep, and the cost here is one variable:
    // AudioEngine.cpp is in CORE_SOURCES and therefore inside aethercore, which
    // this target already links, and it is standing up a real AudioEngine with
    // hostModulation() true a few lines above.
    std::optional<TxAudioSource> lastSource;
    QObject::connect(&audio, &AudioEngine::txFinalMonitorPcmReady,
                     [&](const QByteArray& pcm, TxAudioSource source) {
        check(pcm.size() == 1920, "TCI stereo PCM reaches the backend seam intact");
        lastSource = source;
        ++audioFrames;
        // The real Icom submission gate must drop this while unkeyed.
        backend.submitTxAudio(pcm, 24000, source, context);
    });
    const QByteArray pcm(960 * sizeof(float), '\0');
    for (const QString& name : {QStringLiteral("Shack portable"), QStringLiteral("IC-7300MK2"),
                                QStringLiteral("IC-705"), QString{}}) {
        IcomCivBackendTestAccess::connect(backend, name);
        check(!backend.capabilities().canTransmit && !audio.hostModulation(),
              "every name starts unidentified with TX audio disabled");
        check(nickname == (name.isEmpty() ? QStringLiteral("Unknown Icom") : name),
              "the network name remains presentation text");
        const int before = audioFrames;
        audio.feedTciTxAudio(pcm, context);
        check(audioFrames == before, "unidentified backend cannot receive TCI PCM");
        // IC-705 model ID A4 at customized bus address 94 (IC-7300's default).
        IcomCivBackendTestAccess::inject(backend, "fefee0941900a4fd");
        check(backend.capabilities().model == QStringLiteral("IC-705")
                  && backend.capabilities().canTransmit && audio.hostModulation(),
              "payload A4 selects IC-705 regardless of nickname or address 94");
        check(IcomCivBackendTestAccess::address(backend) == 0x94,
              "commands use the envelope source, never the model ID");
        check(nickname == (name.isEmpty() ? QStringLiteral("IC-705") : name),
              "identification preserves the nickname or supplies the empty-name fallback");
        check(!preamps.isEmpty(), "late identity publishes the front-end controls");
        audio.feedTciTxAudio(pcm, context);
        check(audioFrames == before + 1, "late identification enables actual TCI PCM delivery");
        // #4796: the client owns its level, so the seam must say ClientLeveled.
        check(lastSource == TxAudioSource::ClientLeveled,
              "feedTciTxAudio tags TCI audio ClientLeveled");
        const int published = publications;
        IcomCivBackendTestAccess::inject(backend, "fefee0941900a4fd");
        check(publications == published, "duplicate ID confirmation is inert");
        check(!audio.isTxStreaming(), "TCI-only operation does not open microphone capture");
    }
    // ---- WHICH ENTRY POINT TAGS AUDIO AS WHAT, checked by running it ----
    //
    // The tag decides whether Hl2TxDsp applies the mic slider, and a mis-tag is
    // silent on the air. feedTciTxAudio's ClientLeveled is asserted in the loop
    // above; this is the other reachable one.
    //
    // sendModemTxAudio is the AX.25 modem's path. It must be Microphone, NOT
    // EngineGenerated: the AFSK amplitude is a compile-time constant
    // (kTxAfskAmplitude = 0.35) and the packet dialog has no level control, so
    // the mic slider is the only thing in the product that can move a packet
    // frame. Tagging it EngineGenerated bypasses that slider and pins HF packet
    // 8.67 dB under the HL2's ALC target with nothing able to raise it.
    {
        const int before = audioFrames;
        lastSource.reset();
        audio.sendModemTxAudio(pcm, context);
        check(audioFrames == before + 1,
              "sendModemTxAudio reaches the seam on a host-modulating backend");
        check(lastSource == TxAudioSource::Microphone,
              "sendModemTxAudio tags modem audio Microphone, so the mic slider"
              " still reaches an AX.25 frame");
    }
    // EngineGenerated has one producer, AudioEngine::startWsprPump(), and
    // reaching it here would need a prepared beacon and a timer tick for a
    // 111.6 s frame, so that tag has no behavioural test yet.

    // Synthetic A7894-4J identity replies: BA names the IC-7110 even when
    // the station nickname and the configured bus address suggest a 9700.
    for (const char* reply : {"fefee0ba1900bafd", "fefee0a21900bafd"}) {
        IcomCivBackendTestAccess::connect(backend, "IC-9700");
        IcomCivBackendTestAccess::inject(backend, reply);
        const auto caps = backend.capabilities();
        const auto address = static_cast<std::uint8_t>(QByteArray::fromHex(reply).at(3));
        check(caps.model == QStringLiteral("IC-7110")
                  && IcomCivBackendTestAccess::address(backend) == address,
              "IC-7110 identity selects its profile and retains the actual CI-V destination");
        check(caps.maxSlices == 1 && caps.maxPanadapters == 1 && !caps.canTransmit
                  && caps.txPowerBands.empty() && !audio.hostModulation(),
              "IC-7110 publishes one receive slice and one pan without enabling TX audio");
    }
    const IcomModel* ic7110 = modelForId(0xBA);
    check(ic7110 && ic7110 == modelForName("IC-7110") && ic7110->hasWifi
              && ic7110->receivers == 2 && ic7110->scopePoints == 475
              && ic7110->scopeMaxAmplitude == 160
              && preferredRxChannelsForModelHint(0xBA) == 1,
          "IC-7110 identifies its two physical receivers and Wi-Fi waveform; audio requests mono");

    IcomCivBackendTestAccess::connect(backend, "IC-7851 Remote", 0x8E);
    IcomCivBackendTestAccess::inject(backend, "fefee08e19008efd");
    check(backend.capabilities().model == QStringLiteral("IC-7851")
              && backend.capabilities().canTransmit
              && backend.healthSnapshot().values.value(QStringLiteral("verified"))
                     == QStringLiteral("capabilities unverified")
              && backend.capabilities().hasSupplyVoltageTelemetry
              && backend.capabilities().hasPaCurrentTelemetry
              && backend.capabilities().hasRadioDialLock
              && preamps == QStringList({QStringLiteral("OFF"), QStringLiteral("P.AMP1"),
                                         QStringLiteral("P.AMP2")}),
          "IC-7851 19 00 identity publishes experimental profile, Vd/Id telemetry, dial lock, and preamp labels");

    IcomCivBackendTestAccess::connect(backend, "Desktop");
    IcomCivBackendTestAccess::timeout(backend);
    IcomCivBackendTestAccess::inject(backend, "fefee0501900b6fd");
    check(backend.capabilities().model == QStringLiteral("IC-7300MK2")
              && IcomCivBackendTestAccess::address(backend) == 0x50,
          "IC-7300MK2 resolves after timeout at a customized address");
    check(antennas.contains(QStringLiteral("RX-ANT")),
          "late IC-7300MK2 identity publishes its antenna choices");

    int foreignWarnings = 0;
    const QMetaObject::Connection foreignWarning = QObject::connect(
        &backend, &IRadioBackend::configurationWarning, [&](const QString& message) {
            if (message.contains("A4") && message.contains("50")) { ++foreignWarnings; }
        });
    IcomCivBackendTestAccess::connect(backend, "IC-705", 0x50, true);
    IcomCivBackendTestAccess::inject(backend, "fefee0a41900a4fd");
    IcomCivBackendTestAccess::inject(backend, "fefee0a41900a4fd");
    check(foreignWarnings == 1, "unidentified pinned address names the other responder once");
    QObject::disconnect(foreignWarning);
    check(!backend.capabilities().canTransmit, "pinned selection ignores another responder");
    IcomCivBackendTestAccess::inject(backend, "fefee0501900b6fd");
    check(backend.capabilities().model == QStringLiteral("IC-7300MK2"),
          "pinned address identifies from its own payload");

    IcomCivBackendTestAccess::connect(backend, "IC-705");
    for (const char* bad : {"fefee0a41900fd", "fefee0a41900a400fd", "fefee0a41901a4fd",
                            "fefe00e01900a4fd", "fefee0001900a4fd", "fefee1a41900a4fd"}) {
        IcomCivBackendTestAccess::inject(backend, bad);
        check(!backend.capabilities().canTransmit, "malformed or foreign ID cannot enable TX");
    }
    IcomCivBackendTestAccess::inject(backend, "fefee0a419007ffd");
    check(!backend.capabilities().canTransmit && !audio.hostModulation(),
          "unknown ID cannot inherit the familiar nickname or source-address profile");

    IcomCivBackendTestAccess::connect(backend, "IC-705");
    IcomCivBackendTestAccess::inject(backend, "fefee0501900a4fd");
    IcomCivBackendTestAccess::markKeyed(backend);
    IcomCivBackendTestAccess::inject(backend, "fefee0511900a4fd");
    IcomCivBackendTestAccess::dispatchReady(backend);
    // The unkey must LEAVE, and it must leave for the destination this session
    // already selected — not the conflicting responder that just arrived.
    // m_keyed itself stays radio-authoritative until the 1C 00 readback (#5311).
    check(IcomCivBackendTestAccess::unkeyIntended(backend)
              && IcomCivBackendTestAccess::address(backend) == 0x50
              && IcomCivBackendTestAccess::outbound(backend).contains(
                     QStringLiteral("fe fe 50 e0 1c 00 00 fd")),
          "ambiguity releases the previously selected destination without retargeting unkey");
    check(IcomCivBackendTestAccess::ambiguous(backend)
              && !backend.capabilities().canTransmit && !audio.hostModulation(),
          "two responders with the SAME model ID revoke identity and the audio route");
    const int before = audioFrames;
    audio.feedTciTxAudio(pcm, context);
    check(audioFrames == before, "capability withdrawal stops TCI PCM delivery");
    IcomCivBackendTestAccess::inject(backend, "fefee0501900a4fd");
    check(!backend.capabilities().canTransmit, "late duplicate cannot undo ambiguous-bus rejection");
    const auto oldGeneration = IcomCivBackendTestAccess::generation(backend);
    IcomCivBackendTestAccess::connect(backend, "Renamed desktop");
    IcomCivBackendTestAccess::inject(backend, QByteArray::fromHex("fefee0501900a4fd"), oldGeneration);
    check(!backend.capabilities().canTransmit, "old-session identity cannot leak across reconnect");
    IcomCivBackendTestAccess::inject(backend, "fefee0b61900b6fd");
    check(backend.capabilities().model == QStringLiteral("IC-7300MK2"),
          "reconnect clears ambiguity and resolves the newly selected radio");
    audio.applyBackendAudioCapabilities(false, backend.capabilities(), false, {});
    check(!audio.hostModulation(), "disconnect clears the seam route");
    for (const QString& family : {QStringLiteral("flex"), QStringLiteral("sim"),
                                  QStringLiteral("anan"), QStringLiteral("rtl")}) {
        RadioCapabilities caps;
        caps.family = family;
        caps.takesTxAudioOverSeam = false;
        audio.applyBackendAudioCapabilities(true, caps, false, {});
        check(!audio.hostModulation() && !audio.isTxStreaming(),
              "non-seam families do not acquire seam capture");
    }
    RadioCapabilities rxOnly;
    rxOnly.takesTxAudioOverSeam = true;
    rxOnly.canTransmit = false;
    audio.applyBackendAudioCapabilities(true, rxOnly, false, {});
    check(!audio.hostModulation(), "RX-only seam backend remains disabled");
    // Real timer/scheduler lifecycle with a silent injected transport. The
    // initial broadcast may time out or receive only FB/FA during pipe startup.
    const QString broadcast = QStringLiteral("fe fe 00 e0 19 00 fd");
    // Silent startup runs its whole real window on a second backend, alongside
    // the early-reply and pinned windows on `backend`.
    IcomCivBackend silent;
    IcomCivBackendTestAccess::connect(silent, "Pinned radio", 0x50, true);
    const auto previousGeneration = IcomCivBackendTestAccess::generation(silent);
    IcomCivBackendTestAccess::connect(silent, "New session");
    IcomCivBackendTestAccess::staleRetry(silent, previousGeneration);
    check(IcomCivBackendTestAccess::attempts(silent) == 1,
          "queued retry from an old session cannot advance new discovery");
    int warnings = 0;
    QObject::connect(&silent, &IRadioBackend::configurationWarning,
                     [&](const QString&) { ++warnings; });
    for (const char* earlyReply : {"", "fefee0b6fbfd", "fefee0b6fafd"}) {
        IcomCivBackendTestAccess::connect(backend, "Renamed radio");
        if (*earlyReply) {
            IcomCivBackendTestAccess::inject(backend, earlyReply);
        }
        waitMs(1250);
        check(IcomCivBackendTestAccess::outbound(backend)
                  == QStringList{broadcast, broadcast},
              "missed identity or generic ACK retries broadcast without polling seed A4");
        check(!backend.capabilities().canTransmit && !audio.hostModulation(),
              "a generic ACK cannot finish model identification");
        IcomCivBackendTestAccess::inject(backend, "fefee0b61900b6fd");
        check(backend.capabilities().model == QStringLiteral("IC-7300MK2")
                  && IcomCivBackendTestAccess::address(backend) == 0xB6
                  && audio.hostModulation(),
              "a later B6 reply completes startup and enables the audio route");
        check(!IcomCivBackendTestAccess::retrying(backend),
              "valid model reply stops identification retries");
    }
    IcomCivBackendTestAccess::connect(backend, "Pinned radio", 0x50, true);
    waitMs(1250);
    check(IcomCivBackendTestAccess::outbound(backend)
              == QStringList{QStringLiteral("fe fe 50 e0 19 00 fd"),
                             QStringLiteral("fe fe 50 e0 19 00 fd")},
          "a pinned selection retries only its selected destination");
    check(IcomCivBackendTestAccess::retrying(backend), "pinned discovery is still retrying");
    backend.disconnectRadio();
    check(!IcomCivBackendTestAccess::retrying(backend),
          "disconnect cancels pending discovery");
    constexpr int detectMaxAttempts = IcomCivBackendTestAccess::detectMaxAttempts();
    constexpr int wakeDetectMaxAttempts = IcomCivBackendTestAccess::wakeDetectMaxAttempts();
    check(detectMaxAttempts * IcomCivBackendTestAccess::detectIntervalMs() >= 12000
              && detectMaxAttempts < wakeDetectMaxAttempts,
          "normal CI-V discovery budget covers at least 12 s while remaining shorter than wake");
    qint64 virtualNowMs = IcomCivBackendTestAccess::now(silent);
    for (int i = IcomCivBackendTestAccess::attempts(silent); i < detectMaxAttempts; ++i) {
        IcomCivBackendTestAccess::expireAndTimeout(silent, virtualNowMs);
    }
    check(warnings == 0 && IcomCivBackendTestAccess::retrying(silent)
              && IcomCivBackendTestAccess::attempts(silent) == detectMaxAttempts,
          "discovery stays active through the full readiness probe budget");
    IcomCivBackendTestAccess::expireAndTimeout(silent, virtualNowMs);
    check(IcomCivBackendTestAccess::outbound(silent)
              == QStringList(detectMaxAttempts, broadcast),
          "silent startup sends exactly the bounded identity queries and no seed-address reads");
    check(warnings == 1 && !IcomCivBackendTestAccess::retrying(silent)
              && !silent.capabilities().canTransmit,
          "retry exhaustion reports one actionable error and stays conservative");
    silent.disconnectRadio();
    check(!IcomCivBackendTestAccess::retrying(silent),
          "disconnect cancels pending discovery");
    IcomCivBackendTestAccess::connect(backend, "IC-7851 Remote", 0x8E);
    for (int i = 0; i < 7; ++i) { IcomCivBackendTestAccess::timeout(backend); }
    check(IcomCivBackendTestAccess::retrying(backend)
              && IcomCivBackendTestAccess::attempts(backend) == 8,
          "normal discovery continues past 5 s for fast WAN reconnect CI-V readiness");
    IcomCivBackendTestAccess::inject(backend, "fefee08e19008efd");
    check(backend.capabilities().model == QStringLiteral("IC-7851")
              && backend.capabilities().canTransmit
              && backend.healthSnapshot().values.value(QStringLiteral("verified"))
                     == QStringLiteral("capabilities unverified")
              && !IcomCivBackendTestAccess::retrying(backend),
          "late IC-7851 identity at attempt 8 completes startup and stops retries");
    backend.disconnectRadio();
    int wakeRequests = 0;
    QObject::connect(&backend, &IRadioBackend::extensionStatus,
        [&](const QString& ns, const QString& kind, const QVariantMap&) {
            if (ns == "icom" && kind == "power.wakeNeeded") { ++wakeRequests; }
        });
    IcomCivBackendTestAccess::connect(backend, "IC-9700");
    for (int i = 0; i < detectMaxAttempts; ++i) { IcomCivBackendTestAccess::timeout(backend); }
    check(wakeRequests == 0, "ordinary connect never requests power despite its nickname");
    IcomCivBackendTestAccess::connect(backend, "Renamed radio", 0xA2);
    IcomCivBackendTestAccess::advertise(backend, 0xA2);
    IcomCivBackendTestAccess::enableWake(backend, 0xA2);
    for (int i = 0; i < detectMaxAttempts; ++i) { IcomCivBackendTestAccess::timeout(backend); }
    check(wakeRequests == 1, "opt-in plus explicit model requests wake after bounded discovery");
    IcomCivBackendTestAccess::timeout(backend);
    check(wakeRequests == 1, "the same failed discovery cannot request a second wake");
    backend.disconnectRadio();
    IcomCivBackendTestAccess::connect(backend, "Booting MK2", 0xB6, true);
    IcomCivBackendTestAccess::awaitWake(backend);
    for (int i = 0; i < detectMaxAttempts + 2; ++i) { IcomCivBackendTestAccess::timeout(backend); }
    check(IcomCivBackendTestAccess::retrying(backend)
              && IcomCivBackendTestAccess::attempts(backend) == detectMaxAttempts + 3,
          "post-wake identity probes continue beyond the normal discovery window");
    IcomCivBackendTestAccess::inject(backend, "fefee0b61900b6fd");
    check(!IcomCivBackendTestAccess::retrying(backend),
          "post-wake probing stops immediately when the radio answers identity");
    backend.disconnectRadio();
    // Native CW must be cancelled before capability withdrawal, even without
    // a keyed readback. Observe before disconnect (which sends its own abort).
    for (const bool conflict : {false, true}) {
        RadioModel radio;
        IcomCivBackend& cwBackend = RadioModelWakeTestAccess::prepare(radio);
        IcomCivBackendTestAccess::connect(cwBackend, "CW radio");
        IcomCivBackendTestAccess::inject(cwBackend, "fefee0501900a4fd");
        radio.cwxModel().send(QStringLiteral("TEST"));
        waitMs(450);
        check(IcomCivBackendTestAccess::outbound(cwBackend).contains(
                  QStringLiteral("fe fe 50 e0 17 54 45 53 54 fd")),
              "CW fixture dispatches native text before testing cancellation");
        IcomCivBackendTestAccess::inject(cwBackend, "fefee050fbfd");
        if (conflict) {
            IcomCivBackendTestAccess::inject(cwBackend, "fefee0511900a4fd");
            check(IcomCivBackendTestAccess::outbound(cwBackend).contains(
                      QStringLiteral("fe fe 50 e0 17 ff fd")),
                  "identity withdrawal immediately aborts CW at the selected destination");
        }
        radio.cwxModel().clearBuffer();
        check(IcomCivBackendTestAccess::outbound(cwBackend).contains(
                  QStringLiteral("fe fe 50 e0 17 ff fd")),
              "native CW abort survives identity withdrawal or subsequent Clear");
        check(!IcomCivBackendTestAccess::outbound(cwBackend).contains(
                  QStringLiteral("fe fe 51 e0 17 ff fd")),
              "CW abort never targets the conflicting responder");
        radio.disconnectFromRadio();
    }
    // The real model and backend, with an UNSTARTED session: neither wake
    // nor teardown opens a socket. Cancel every reconnect before its delay.
    {
        RadioModel radio;
        IcomCivBackend& wakeBackend = RadioModelWakeTestAccess::prepare(radio);
        IcomCivBackendTestAccess::connect(wakeBackend, "IC-9700");
        QString error;
        // Reported failure: default Auto + an arbitrary network name must wake
        // the advertised MK2 destination, not the IC-705 seed from settings.
        IcomCivBackendTestAccess::advertise(wakeBackend, 0xB6);
        IcomCivBackendTestAccess::enableWake(wakeBackend, 0);
        for (int i = 0; i < detectMaxAttempts; ++i) { IcomCivBackendTestAccess::timeout(wakeBackend); }
        waitMs(20); // deliver the real backend -> RadioModel automatic wake path
        check(radio.radioWakeActive()
                  && IcomCivBackendTestAccess::outbound(wakeBackend).contains(
                      QStringLiteral("fe fe b6 e0 18 01 fd")),
              "Auto plus wake-on-connect sends power-on to the network-advertised MK2");
        IcomCivBackendTestAccess::connect(wakeBackend, "Pat", 0xB6, true);
        IcomCivBackendTestAccess::inject(wakeBackend, "fefee0b61900b6fd");
        check(!radio.radioWakeActive() && radio.model() == "IC-7300MK2",
              "Auto wake learns MK2 identity from the reply, never the name or seed");
        radio.disconnectFromRadio();
        IcomCivBackendTestAccess::connect(wakeBackend, "IC-9700");
        check(!radio.wakeIcomRadio(0x94, 0x94, &error)
                  && !radio.wakeIcomRadio(0x98, 0x98, &error),
              "IC-7300 and IC-7610 profiles do not inherit network wake");
        check(!radio.wakeIcomRadio(0xA2, 0, &error)
                  && !radio.wakeIcomRadio(0xA2, 0xE0, &error)
                  && !radio.wakeIcomRadio(0x1A2, 0xA2, &error),
              "broadcast, controller and out-of-range model selections refuse wake");
        IcomCivBackendTestAccess::advertise(wakeBackend, 0xB0);
        const QStringList beforeUnknownWake = IcomCivBackendTestAccess::outbound(wakeBackend);
        check(!radio.wakeIcomRadio(0, 0xB0, &error)
                  && error.contains("Select the Icom model")
                  && IcomCivBackendTestAccess::outbound(wakeBackend) == beforeUnknownWake,
              "unidentified custom-address wake refuses visibly instead of sending standard framing");
        check(radio.wakeIcomRadio(0xA2, 0x50, &error),
              "explicit IC-9700 wake accepts an independently chosen address");
        QStringList frames = IcomCivBackendTestAccess::outbound(wakeBackend);
        int wakeWrites = 0;
        for (const QString& frame : frames) {
            if (frame.endsWith(QStringLiteral("50 e1 18 01 fd"))) { ++wakeWrites; }
        }
        check(wakeWrites == 1 && radio.radioWakeActive()
                  && !RadioModelWakeTestAccess::retrying(radio),
              "one explicit wake has no repeating reconnect timer");
        check(!radio.wakeIcomRadio(0xA2, 0x50, &error),
              "an active wake cannot send another power command");
        const quint64 wakeGeneration = RadioModelWakeTestAccess::generation(radio);
        radio.disconnectFromRadio();
        check(!radio.radioWakeActive()
                  && RadioModelWakeTestAccess::generation(radio) != wakeGeneration
                  && !RadioModelWakeTestAccess::retrying(radio),
              "operator disconnect invalidates delayed wake callbacks");
        IcomCivBackendTestAccess::connect(wakeBackend, "IC-9700");
        IcomCivBackendTestAccess::inject(wakeBackend, "fefee0b61900b6fd");
        check(!radio.wakeIcomRadio(0xA2, 0xB6, &error),
              "a misleading nickname cannot override wire identity for wake");
        IcomCivBackendTestAccess::connect(wakeBackend, "Custom name", 0x50, true);
        check(!radio.wakeIcomRadio(0xA2, 0xA2, &error),
              "wake cannot redirect a pinned session");
        IcomCivBackendTestAccess::markKeyed(wakeBackend);
        check(!radio.wakeIcomRadio(0xA2, 0x50, &error),
              "wake refuses an active transmitter");
        IcomCivBackendTestAccess::inject(wakeBackend, "fefee0501c0000fd");
        IcomCivBackendTestAccess::connect(wakeBackend, "Custom name");
        check(radio.wakeIcomRadio(0xA2, 0xA2, &error), "second explicit operation starts");
        RadioModelWakeTestAccess::fail(radio);
        waitMs(20);
        check(!radio.radioWakeActive() && !radio.isConnected()
                  && !RadioModelWakeTestAccess::retrying(radio),
              "terminal wake failure disconnects without scheduling another attempt");
        IcomCivBackendTestAccess::connect(wakeBackend, "Custom name");
        check(radio.wakeIcomRadio(0xA2, 0xA2, &error), "readiness operation starts");
        // Inject the post-wake session and its identity, without running start().
        IcomCivBackendTestAccess::connect(wakeBackend, "Renamed IC-9700", 0xA2, true);
        IcomCivBackendTestAccess::inject(wakeBackend, "fefee0a21900a2fd");
        check(!radio.radioWakeActive() && radio.isConnected(),
              "matching wire identity completes wake and invalidates its deadline");
        radio.disconnectFromRadio();
        IcomCivBackendTestAccess::connect(wakeBackend, "Custom name");
        check(radio.wakeIcomRadio(0xA2, 0x50, &error), "mismatch fixture starts an explicit wake");
        IcomCivBackendTestAccess::connect(wakeBackend, "Custom name", 0x50, true);
        IcomCivBackendTestAccess::inject(wakeBackend, "fefee0501900a4fd");
        waitMs(20);
        check(!radio.radioWakeActive() && !radio.isConnected()
                  && !RadioModelWakeTestAccess::retrying(radio),
              "a mismatched post-wake identity terminates without automatic retry");
        // Independent literal fixtures for the two standard-frame profiles.
        // These exercise model selection, encoding, and post-wake identity;
        // the injected session never starts a socket or contacts firmware.
        for (const int modelId : {0xA4, 0xB6}) {
            const IcomModel* model = modelForId(static_cast<std::uint8_t>(modelId));
            check(model && profileFor(*model).powerOn
                      && profileFor(*model).powerOn->extraPreambleBytes == 0
                      && profileFor(*model).powerOn->controllerAddress == 0xE0
                      && profileFor(*model).powerOn->readyDelayMs == 1000,
                  "705 and MK2 use standard framing, independently of the 9700 profile");
            IcomCivBackendTestAccess::connect(wakeBackend, "Custom network name", 0x50, true);
            check(radio.wakeIcomRadio(modelId, 0x50, &error),
                  "705 and MK2 accept an explicit wake at a custom destination");
            check(IcomCivBackendTestAccess::outbound(wakeBackend).count(
                      QStringLiteral("fe fe 50 e0 18 01 fd")) == 1,
                  "standard-profile wake sends exactly one literal power-on frame");
            IcomCivBackendTestAccess::connect(wakeBackend, "Custom network name", 0x50, true);
            IcomCivBackendTestAccess::inject(wakeBackend, modelId == 0xA4
                ? "fefee0501900a4fd" : "fefee0501900b6fd");
            check(!radio.radioWakeActive() && radio.isConnected(),
                  "705 and MK2 wake complete only when wire identity matches");
            radio.disconnectFromRadio();
        }
    }
    std::printf("icom_identity_test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
