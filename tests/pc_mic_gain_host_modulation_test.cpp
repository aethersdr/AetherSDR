// The MIC slider on a host-modulating radio is the client PC mic gain, as on a
// Flex with a PC mic: the engine's attenuator follows that radio's own level,
// the saved (Flex) PcMicGain is untouched and comes back on a family that uses
// it, and the modulator's gain stays unity. The shipping binding
// (gui/PcMicGain.h) on a real RadioModel and AudioEngine with injected
// backends. Socket-free; the engine is never started and, with no
// TxController, every key is refused.

#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/DeviceDiagnostics.h"
#include "core/RadioCertification.h"
#include "core/TxCoordinator.h"
#include "core/backends/IRadioBackend.h"
#include "core/backends/TransmitDelta.h"
#include "core/backends/TxAudioSource.h"
#include "core/backends/hl2/Hl2Backend.h"
#include "core/backends/hl2/Hl2TxDsp.h"
#include "gui/PcMicGain.h"
#include "models/RadioModel.h"
#include "models/TransmitModel.h"
#include "TestSettingsProfile.h"

#include <QCoreApplication>
#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>

#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>

namespace AetherSDR {

namespace hl2 {
// The modulator's mic gain, read on its own thread after everything queued to it.
struct Hl2DspReadbackTestAccess {
    static double modulatorMicGain(Hl2Backend& backend)
    {
        double gain = -1.0;
        QMetaObject::invokeMethod(backend.m_txDsp, [&gain, dsp = backend.m_txDsp] {
            gain = dsp->micGain();
        }, Qt::BlockingQueuedConnection);
        return gain;
    }
};
} // namespace hl2

class RadioCertificationTestAccess {
public:
    static QJsonArray stages(const RadioCertification& cert) { return cert.m_stages; }
    static void controlEffect(RadioCertification& cert, const RadioCertification::Options& o)
    {
        cert.stageControlEffect(o);
    }
    static void carrierSuppression(RadioCertification& cert, const RadioCertification::Options& o)
    {
        cert.stageCarrierSuppression(o);
    }
};

} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int failures = 0;

void check(bool condition, const char* message, int value)
{
    std::printf("[%s] %s (%d)\n", condition ? "PASS" : "FAIL", message, value);
    std::fflush(stdout);
    failures += !condition;
}

// Declares whichever family the test needs; never opens a transport.
class FakeBackend final : public hl2::Hl2Backend {
public:
    explicit FakeBackend(RadioCapabilities caps) : m_caps(std::move(caps)) {}
    RadioCapabilities capabilities() const override { return m_caps; }
    bool isConnected() const override { return linked; }
    bool linked{true};

private:
    RadioCapabilities m_caps;
};

RadioCapabilities hostModulatingCaps()
{
    RadioCapabilities caps;
    caps.family = QStringLiteral("hl2");
    caps.takesTxAudioOverSeam = true;
    caps.canTransmit = true;
    caps.hostModulates = true;
    return caps;
}

RadioCapabilities radioModulatingCaps()
{
    RadioCapabilities caps;
    caps.family = QStringLiteral("flex");
    caps.canTransmit = true;
    return caps;
}

// Receive-only: the modulator is never reached, so this is not the HL2 rule.
RadioCapabilities receiveOnlyHostCaps()
{
    RadioCapabilities caps = hostModulatingCaps();
    caps.canTransmit = false;
    return caps;
}

FakeBackend* install(RadioModel& radio, const RadioCapabilities& caps)
{
    auto* fake = new FakeBackend(caps);
    std::unique_ptr<IRadioBackend> owned(static_cast<IRadioBackend*>(fake));
    radio.setBackendForTest(std::move(owned), caps.family);
    return fake;
}

void connectEdge(RadioModel& radio, FakeBackend* fake, bool connected)
{
    fake->linked = connected;
    emit radio.connectionStateChanged(connected);
}

void reportMic(TransmitModel& tx, const char* selection, int level)
{
    TransmitDelta d;
    d.micSelection = QString::fromLatin1(selection);
    d.micLevel = level;
    tx.applyChanges(d);
}

constexpr int kSaved = 40;
constexpr int kRadioLevel = 70;

int savedGain()
{
    return AppSettings::instance().value("PcMicGain", 100).toInt();
}

void testFamilySwap()
{
    RadioModel radio;
    AudioEngine audio;
    TransmitModel& tx = radio.transmitModel();
    bindPcMicGain(tx, &audio, [&audio](int percent) { audio.setPcMicGain(percent); });

    // Flex, PC mic: the saved gain is the operator's, and applies.
    FakeBackend* flex = install(radio, radioModulatingCaps());
    connectEdge(radio, flex, true);
    reportMic(tx, "PC", 50);
    check(audio.pcMicGain() == kSaved, "Flex PC mic applies the saved gain", audio.pcMicGain());
    reportMic(tx, "MIC", 50);
    check(audio.pcMicGain() == 100, "Flex hardware mic is unity", audio.pcMicGain());
    check(pcMicGainPercent(tx, true) == kSaved,
          "RADE applies the saved gain with a hardware mic selected", pcMicGainPercent(tx, true));
    reportMic(tx, "PC", 50);
    check(audio.pcMicGain() == kSaved, "back on PC, the saved gain again", audio.pcMicGain());
    connectEdge(radio, flex, false);

    // Connecting the host-modulating radio replaces the saved gain with this
    // radio's own level, with no mic event.
    FakeBackend* hl2 = install(radio, hostModulatingCaps());
    connectEdge(radio, hl2, true);
    check(tx.hostModulation() && tx.micSelection() == QLatin1String("PC"),
          "fixture: host modulation is on and the source is PC", tx.hostModulation());
    check(audio.pcMicGain() == tx.micLevel(),
          "host-modulating connect: the radio's own level", audio.pcMicGain());

    // The operator's slider move and a backend report are both mic state changes,
    // and each sets the client attenuator, as the slider does on a Flex PC mic.
    tx.setMicLevel(30);
    check(audio.pcMicGain() == 30, "host-modulating slider move sets the attenuator",
          audio.pcMicGain());
    reportMic(tx, "PC", 12);
    check(audio.pcMicGain() == 12, "host-modulating mic report sets the attenuator",
          audio.pcMicGain());
    tx.setMicLevel(0);
    check(audio.pcMicGain() == 0, "slider 0 is a mute, as on a Flex", audio.pcMicGain());
    tx.setMicLevel(100);
    check(audio.pcMicGain() == 100, "slider 100 is unity", audio.pcMicGain());
    check(savedGain() == kSaved, "the saved gain is untouched", savedGain());

    // radiocert's probe drives the engine directly: still a real attenuation.
    audio.setPcMicGain(50);
    check(audio.pcMicGain() == 50, "a direct setPcMicGain is not overridden", audio.pcMicGain());

    // And the next family has its gain back, including with no mic event.
    connectEdge(radio, hl2, false);
    flex = install(radio, radioModulatingCaps());
    connectEdge(radio, flex, true);
    check(!tx.hostModulation(), "fixture: host modulation is off", tx.hostModulation());
    check(audio.pcMicGain() == kSaved, "swap to a Flex restores the saved gain",
          audio.pcMicGain());
    connectEdge(radio, flex, false);

    // A receive-only session is not host modulation (hostModulates && canTransmit).
    FakeBackend* rxOnly = install(radio, receiveOnlyHostCaps());
    connectEdge(radio, rxOnly, true);
    check(!tx.hostModulation() && audio.pcMicGain() == kSaved,
          "a receive-only host radio does not take the rule", audio.pcMicGain());
}

// A grant that arrives mid-session revises the capability after connect.
void testMidSessionGrant()
{
    RadioModel radio;
    AudioEngine audio;
    TransmitModel& tx = radio.transmitModel();
    bindPcMicGain(tx, &audio, [&audio](int percent) { audio.setPcMicGain(percent); });
    tx.applyMicSelectionState(QStringLiteral("PC"));
    check(audio.pcMicGain() == kSaved, "before the grant: the saved gain", audio.pcMicGain());
    tx.setMicLevel(kSaved == 64 ? 63 : 64);
    tx.setHostModulation(true);
    check(audio.pcMicGain() == tx.micLevel(), "host modulation begins: the radio's level",
          audio.pcMicGain());
    tx.setHostModulation(false);
    check(audio.pcMicGain() == kSaved, "host modulation ends: the saved gain", audio.pcMicGain());
}

// The stages that move the gain leave it as they found it, which on a
// host-modulating radio is that radio's level and not the saved value.
void testRadiocertRestore()
{
    RadioModel radio;
    AudioEngine audio;
    FakeBackend* hl2 = install(radio, hostModulatingCaps());
    bindPcMicGain(radio.transmitModel(), &audio,
                  [&audio](int percent) { audio.setPcMicGain(percent); });
    connectEdge(radio, hl2, true);
    radio.transmitModel().setMicLevel(kRadioLevel);

    RadioCertification cert(&radio, &audio);
    RadioCertification::Options o;
    o.settleMs = 0;
    RadioCertificationTestAccess::carrierSuppression(cert, o);
    check(audio.pcMicGain() == kRadioLevel, "carrier-suppression restores the radio's level",
          audio.pcMicGain());
    const QJsonObject measured = RadioCertificationTestAccess::stages(cert)
        .first().toObject().value(QStringLiteral("measured")).toObject();
    const int reported = measured.value(QStringLiteral("micGainRestoredTo")).toInt(-1);
    check(reported == kRadioLevel, "and reports the value it restored", reported);
    RadioCertificationTestAccess::controlEffect(cert, o);
    check(audio.pcMicGain() == kRadioLevel, "control-effect restores the radio's level",
          audio.pcMicGain());
}

// The support bundle reports both: the saved value and what the engine applies.
// On a host-modulating radio they differ (40 saved, the radio's 70 applied).
void testDiagnosticsReportApplied()
{
    RadioModel radio;
    AudioEngine audio;
    FakeBackend* hl2 = install(radio, hostModulatingCaps());
    bindPcMicGain(radio.transmitModel(), &audio,
                  [&audio](int percent) { audio.setPcMicGain(percent); });
    connectEdge(radio, hl2, true);
    radio.transmitModel().setMicLevel(kRadioLevel);

    const QJsonObject devices = DeviceDiagnostics::buildAudioDevicesSnapshot(&audio, {})
                                    .value(QStringLiteral("volumes")).toObject();
    const QJsonObject startup = DeviceDiagnostics::buildAudioStartupSnapshot(&audio, {})
                                    .value(QStringLiteral("volumes")).toObject();
    for (const QJsonObject& v : {devices, startup}) {
        const int saved = v.value(QStringLiteral("pc_mic_gain_pct")).toInt(-1);
        const int applied = v.value(QStringLiteral("engine_pc_mic_gain_pct")).toInt(-1);
        check(saved == kSaved, "diagnostics: pc_mic_gain_pct is the saved value", saved);
        check(applied == kRadioLevel,
              "diagnostics: engine_pc_mic_gain_pct is the applied value", applied);
    }
    const QJsonValue none = DeviceDiagnostics::buildAudioDevicesSnapshot(nullptr, {})
                                .value(QStringLiteral("volumes")).toObject()
                                .value(QStringLiteral("engine_pc_mic_gain_pct"));
    check(none.isNull(), "diagnostics: no engine, engine_pc_mic_gain_pct is null",
          static_cast<int>(none.type()));
}

// The slider never reaches the HL2 modulator: its gain stays unity at every
// position, so TCI/DAX (ClientLeveled) and microphone blocks are not scaled
// there, and the radio still remembers the position.
void testModulatorStaysUnity()
{
    using Access = hl2::Hl2DspReadbackTestAccess;
    hl2::Hl2Backend backend;
    for (const int level : {0, 1, 25, 50, 51, 70, 100}) {
        backend.setMicGain(level);
        const double gain = Access::modulatorMicGain(backend);
        check(gain == 1.0, "the modulator's mic gain is unity at every slider position",
              level);
    }
    backend.setMicGain(37);
    const int remembered = backend.currentOperatingState()
        .extension.value(QStringLiteral("txSetpoints")).toObject()
        .value(QStringLiteral("micPercent")).toInt(-1);
    check(remembered == 37, "the radio remembers the slider position", remembered);
}

// The ENGINE never applies the PC mic gain to TCI/DAX audio on a host-modulating
// radio: the block it hands on is the client's samples, whatever the slider
// says. That was already true on main (the HL2's TCI/DAX scaling sat in
// Hl2TxDsp), so this guards the engine path, not the change: the guard for
// "not scaled at the modulator" is testModulatorStaysUnity.
void testEngineNeverScalesDax()
{
    RadioModel radio;
    AudioEngine audio;
    FakeBackend* hl2 = install(radio, hostModulatingCaps());
    TransmitModel& tx = radio.transmitModel();
    bindPcMicGain(tx, &audio, [&audio](int percent) { audio.setPcMicGain(percent); });
    connectEdge(radio, hl2, true);
    audio.setHostModulation(true);

    constexpr int kFrames = 480;
    QByteArray in(kFrames * 2 * static_cast<int>(sizeof(float)), Qt::Uninitialized);
    auto* f = reinterpret_cast<float*>(in.data());
    for (int i = 0; i < kFrames * 2; ++i) {
        f[i] = 0.5f;
    }
    for (const int level : {100, 25, 0}) {
        tx.setMicLevel(level);
        QByteArray out;
        TxAudioSource tag = TxAudioSource::Microphone;
        const auto conn = QObject::connect(&audio, &AudioEngine::txFinalMonitorPcmReady,
            [&out, &tag](const QByteArray& pcm, TxAudioSource source) {
                out = pcm;
                tag = source;
            });
        audio.feedTciTxAudio(in, TxCoordinator::Context{});
        QObject::disconnect(conn);
        qint16 first = 0;
        if (out.size() >= static_cast<int>(sizeof(qint16))) {
            std::memcpy(&first, out.constData(), sizeof(qint16));
        }
        check(audio.pcMicGain() == level, "fixture: the slider set the attenuator", level);
        check(tag == TxAudioSource::ClientLeveled && first == 16384,
              "the engine hands a TCI/DAX block on unscaled by the slider", first);
    }
}

// MainWindow is not a test target: its session wiring must use the binding and
// must not read the saved gain for itself. A tripwire on today's spelling, not
// a behavior test: a reformat or a correct refactor of those lines fails it,
// and then this check is updated to match.
void testMainWindowUsesBinding()
{
    QFile source(QStringLiteral(AETHER_SOURCE_DIR "/src/gui/MainWindow_Session.cpp"));
    const bool opened = source.open(QIODevice::ReadOnly);
    const QByteArray text = opened ? source.readAll() : QByteArray();
    const auto bindings = static_cast<int>(
        text.count("bindPcMicGain(m_radioModel.transmitModel(), this,"));
    check(bindings == 1, "MainWindow binds the gain once", bindings);
    const auto reads = static_cast<int>(text.count("value(\"PcMicGain\""));
    check(opened && reads == 0, "and never applies the saved gain itself", reads);
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("pc-mic-gain-host-modulation-test"));
    QCoreApplication app(argc, argv);
    check(profile.isValid(), "settings are isolated", 0);
    AppSettings::instance().load();
    AppSettings::instance().setValue(QStringLiteral("PcMicGain"), kSaved);

    testFamilySwap();
    testMidSessionGrant();
    testRadiocertRestore();
    testDiagnosticsReportApplied();
    testModulatorStaysUnity();
    testEngineNeverScalesDax();
    testMainWindowUsesBinding();

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
