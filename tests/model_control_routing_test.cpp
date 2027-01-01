#include "FlexSliceStatusTestSupport.h"
#include "FlexCommandTestSupport.h"
// Socket-free production model/encoder and routing checks. No radio peer or TX.
#include "TestSettingsProfile.h"
#include "core/ClientEq.h"
#include "core/backends/flex/FlexBackend.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include <QCoreApplication>
#include <QSignalSpy>
#include <QStringList>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <limits>
#include <vector>

using namespace AetherSDR;
namespace {
int failures = 0;
void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}
struct TxCase {
    const char* name;
    std::function<void(TransmitModel&)> apply;
    QStringList expected;
};
void transmitEncoding()
{
    const std::vector<TxCase> cases{
        {"setRfPower", [](TransmitModel& model) { model.setRfPower(42); }, {QStringLiteral("transmit set rfpower=42")}},
        {"setTunePower", [](TransmitModel& model) { model.setTunePower(11); }, {QStringLiteral("transmit set tunepower=11")}},
        {"setTuneMode", [](TransmitModel& model) { model.setTuneMode(QStringLiteral("two_tone")); }, {QStringLiteral("transmit set tune_mode=two_tone")}},
        {"setMicSelection", [](TransmitModel& model) { model.setMicSelection(QStringLiteral("BAL")); }, {QStringLiteral("mic input BAL")}},
        {"setMicLevel", [](TransmitModel& model) { model.setMicLevel(34); }, {QStringLiteral("transmit set miclevel=34")}},
        {"setMicAcc", [](TransmitModel& model) { model.setMicAcc(true); }, {QStringLiteral("mic acc 1")}},
        {"setSpeechProcessorEnable", [](TransmitModel& model) { model.setSpeechProcessorEnable(true); }, {QStringLiteral("transmit set speech_processor_enable=1")}},
        {"setSpeechProcessorLevel", [](TransmitModel& model) { model.setSpeechProcessorLevel(1); }, {QStringLiteral("transmit set speech_processor_level=1")}},
        {"setDax", [](TransmitModel& model) { model.setDax(true); }, {QStringLiteral("transmit set dax=1")}},
        {"setSbMonitor", [](TransmitModel& model) { model.setSbMonitor(true); }, {QStringLiteral("transmit set mon=1")}},
        {"setMonGainSb", [](TransmitModel& model) { model.setMonGainSb(35); }, {QStringLiteral("transmit set mon_gain_sb=35")}},
        {"setVoxEnable", [](TransmitModel& model) { model.setVoxEnable(true); }, {QStringLiteral("transmit set vox_enable=1")}},
        {"setVoxLevel", [](TransmitModel& model) { model.setVoxLevel(26); }, {QStringLiteral("transmit set vox_level=26")}},
        {"setVoxDelay", [](TransmitModel& model) { model.setVoxDelay(27); }, {QStringLiteral("transmit set vox_delay=27")}},
        {"setMicBoost", [](TransmitModel& model) { model.setMicBoost(true); }, {QStringLiteral("mic boost 1")}},
        {"setMicBias", [](TransmitModel& model) { model.setMicBias(true); }, {QStringLiteral("mic bias 1")}},
        {"setPttMicOverride", [](TransmitModel& model) { model.setPttMicOverride(true); }, {QStringLiteral("transmit set ptt_mic_override=1")}},
        {"setAmCarrierLevel", [](TransmitModel& model) { model.setAmCarrierLevel(28); }, {QStringLiteral("transmit set am_carrier=28")}},
        {"setDexp", [](TransmitModel& model) { model.setDexp(true); }, {QStringLiteral("transmit set compander=1")}},
        {"setDexpLevel", [](TransmitModel& model) { model.setDexpLevel(29); }, {QStringLiteral("transmit set compander_level=29")}},
        {"setTxFilter", [](TransmitModel& model) { model.setTxFilter(200, 2800); }, {QStringLiteral("transmit set filter_low=200 filter_high=2800")}},
        {"setCwSpeed", [](TransmitModel& model) { model.setCwSpeed(25); }, {QStringLiteral("cw wpm 25")}},
        {"setCwPitch", [](TransmitModel& model) { model.setCwPitch(700); }, {QStringLiteral("cw pitch 700")}},
        {"setCwBreakIn", [](TransmitModel& model) { model.setCwBreakIn(true); }, {QStringLiteral("cw break_in 1")}},
        {"setCwDelay", [](TransmitModel& model) { model.setCwDelay(300); }, {QStringLiteral("cw break_in_delay 300")}},
        {"setCwSidetone", [](TransmitModel& model) { model.setCwSidetone(true); }, {QStringLiteral("cw sidetone 1")}},
        {"setCwIambic", [](TransmitModel& model) { model.setCwIambic(true); }, {QStringLiteral("cw iambic 1")}},
        {"setCwIambicMode", [](TransmitModel& model) { model.setCwIambicMode(1); }, {QStringLiteral("cw mode 1")}},
        {"setCwSwapPaddles", [](TransmitModel& model) { model.setCwSwapPaddles(true); }, {QStringLiteral("cw swap 1")}},
        {"setCwlEnabled", [](TransmitModel& model) { model.setCwlEnabled(true); }, {QStringLiteral("cw cwl_enabled 1")}},
        {"setMonGainCw", [](TransmitModel& model) { model.setMonGainCw(34); }, {QStringLiteral("transmit set mon_gain_cw=34")}},
        {"setMonPanCw", [](TransmitModel& model) { model.setMonPanCw(35); }, {QStringLiteral("transmit set mon_pan_cw=35")}},
        {"loadProfile", [](TransmitModel& model) { model.loadProfile(QStringLiteral("TX Profile")); }, {QStringLiteral("profile tx load \"TX Profile\"")}},
        {"loadMicProfile", [](TransmitModel& model) { model.loadMicProfile(QStringLiteral("Mic Profile")); }, {QStringLiteral("profile mic load \"Mic Profile\"")}},
        {"setApdEnabled", [](TransmitModel& model) { model.setApdEnabled(true); }, {QStringLiteral("apd enable=1")}},
        {"setApdSamplerPort", [](TransmitModel& model) { model.setApdSamplerPort(QStringLiteral("ANT1"), QStringLiteral("RX_A")); }, {QStringLiteral("apd sampler tx_ant=ANT1 sample_port=RX_A")}},
        {"resetApdEqualizer", [](TransmitModel& model) { model.resetApdEqualizer(); }, {QStringLiteral("apd reset")}},
        {"setAtuMemories", [](TransmitModel& model) { model.setAtuMemories(true); }, {QStringLiteral("atu set memories_enabled=1")}},
        {"atuClearMemories", [](TransmitModel& model) { model.atuClearMemories(); }, {QStringLiteral("atu clear")}},
    };
    FlexBackend backend;
    QStringList commands;
    FlexCommandTestAccess::record(backend, [&](const QString& command, FlexCommandTestAccess::Reply) { commands.append(command); });
    for (const TxCase& test : cases) {
        TransmitModel model;
        check(model.metaObject()->indexOfSignal("commandReady(QString)") == -1,
              "TX has no raw-command signal");
        QObject::connect(&model, &TransmitModel::controlRequested, &backend,
                         [&](const TransmitControlRequest& request) {
            check(backend.requestTransmitControl(request) == ReceiveDispatch::Dispatched,
                  "Flex accepts a supported typed setting");
        });
        commands.clear();
        test.apply(model);
        check(commands == test.expected, test.name);
    }
    TransmitModel model;
    QObject::connect(&model, &TransmitModel::controlRequested, &backend,
                     [&](const TransmitControlRequest& request) { backend.requestTransmitControl(request); });
    model.setCwDelay(300);
    model.setHoldBreakInDelay(true);
    commands.clear();
    model.setCwSpeed(27);
    check(commands == QStringList{"cw wpm 27", "cw break_in_delay 300"},
          "held CW delay follows speed and is not treated as readback");
    commands.clear();
    model.setCwSpeed(27);
    check(commands == QStringList{"cw wpm 27"}, "unchanged speed does not reassert delay");
    commands.clear();
    TransmitDelta delta;
    delta.rfPower = 33;
    model.applyChanges(delta);
    check(commands.isEmpty() && model.rfPowerIsFromRadio(), "radio power readback never becomes a request");
    commands.clear();
    check(backend.requestTransmitControl({TransmitControlRequest::Field::ProcessorEnabled,
              ProcessorSetting{true, 20}}) == ReceiveDispatch::Dispatched
              && commands == QStringList{"transmit set speech_processor_enable=1"},
          "Flex processor enable is independent of the companion level domain");
    commands.clear();
    check(backend.requestTransmitControl({TransmitControlRequest::Field::ProcessorLevel,
              ProcessorSetting{true, 20}}) == ReceiveDispatch::Unsupported && commands.isEmpty(),
          "Flex processor level still rejects values outside its three-step ladder");
}
struct SliceCase {
    const char* name;
    std::function<void(SliceModel&)> apply;
    QStringList expected;
};
void sliceEncoding()
{
    const std::vector<SliceCase> cases{
        {"setTxAntenna", [](SliceModel& model) { model.setTxAntenna(QStringLiteral("ANT2")); }, {QStringLiteral("slice set 7 txant=ANT2")}},
        {"setRit", [](SliceModel& model) { model.setRit(true, 123); }, {QStringLiteral("slice set 7 rit_on=1 rit_freq=123")}},
        {"setXit", [](SliceModel& model) { model.setXit(true, -321); }, {QStringLiteral("slice set 7 xit_on=1 xit_freq=-321")}},
        {"setRit clamps to the FlexLib range", [](SliceModel& model) { model.setRit(true, 120000); }, {QStringLiteral("slice set 7 rit_on=1 rit_freq=99999")}},
        {"setXit clamps to the FlexLib range", [](SliceModel& model) { model.setXit(true, -120000); }, {QStringLiteral("slice set 7 xit_on=1 xit_freq=-99999")}},
        {"setDaxChannel", [](SliceModel& model) { model.setDaxChannel(3); }, {QStringLiteral("slice set 7 dax=3")}},
        {"setRttyMark", [](SliceModel& model) { model.setRttyMark(2100); }, {QStringLiteral("slice set 7 rtty_mark=2100")}},
        {"setRttyShift", [](SliceModel& model) { model.setRttyShift(250); }, {QStringLiteral("slice set 7 rtty_shift=250")}},
        {"setDiglOffset", [](SliceModel& model) { model.setDiglOffset(100); }, {QStringLiteral("slice set 7 digl_offset=100")}},
        {"setDiguOffset", [](SliceModel& model) { model.setDiguOffset(101); }, {QStringLiteral("slice set 7 digu_offset=101")}},
        {"setTxSlice", [](SliceModel& model) { model.setTxSlice(true); }, {QStringLiteral("slice set 7 tx=1")}},
        {"setActive", [](SliceModel& model) { model.setActive(true); }, {QStringLiteral("slice set 7 active=1")}},
        {"setRecordOn", [](SliceModel& model) { model.setRecordOn(true); }, {QStringLiteral("slice set 7 record=1")}},
        {"setPlayOn", [](SliceModel& model) { model.setPlayOn(true); }, {QStringLiteral("slice set 7 play=1")}},
        {"setFmToneMode", [](SliceModel& model) { model.setFmToneMode(QStringLiteral("ctcss_tx")); }, {QStringLiteral("slice set 7 fm_tone_mode=ctcss_tx")}},
        {"setFmToneValue", [](SliceModel& model) { model.setFmToneValue(QStringLiteral("88.5")); }, {QStringLiteral("slice set 7 fm_tone_value=88.5")}},
        {"setFmToneValue keeps the tenths digit", [](SliceModel& model) { model.setFmToneValue(QStringLiteral("67.0")); }, {QStringLiteral("slice set 7 fm_tone_value=67.0")}},
        {"setRepeaterOffsetDir", [](SliceModel& model) { model.setRepeaterOffsetDir(QStringLiteral("up")); }, {QStringLiteral("slice set 7 repeater_offset_dir=up")}},
        {"setFmRepeaterOffsetFreq", [](SliceModel& model) { model.setFmRepeaterOffsetFreq(0.6); }, {QStringLiteral("slice set 7 fm_repeater_offset_freq=0.600000")}},
        {"setTxOffsetFreq", [](SliceModel& model) { model.setTxOffsetFreq(-0.6); }, {QStringLiteral("slice set 7 tx_offset_freq=-0.600000")}},
        {"setFmDeviation", [](SliceModel& model) { model.setFmDeviation(3000); }, {QStringLiteral("slice set 7 fm_deviation=3000")}},
        {"setRfGain", [](SliceModel& model) { model.setRfGain(12); }, {QStringLiteral("slice set 7 rfgain=12")}},
        {"setDiversity", [](SliceModel& model) { model.setDiversity(true); }, {QStringLiteral("slice set 7 diversity=1")}},
        {"setEscEnabled", [](SliceModel& model) { model.setEscEnabled(true); }, {QStringLiteral("slice set 7 esc=on")}},
        {"setEscGain", [](SliceModel& model) { model.setEscGain(0.5f); }, {QStringLiteral("slice set 7 esc_gain=0.500000")}},
        {"setEscPhaseShift", [](SliceModel& model) { model.setEscPhaseShift(45); }, {QStringLiteral("slice set 7 esc_phase_shift=45.000000")}},
    };
    FlexBackend backend;
    QStringList commands;
    backend.setSliceCommandSinkForTest([&](const QString& command) { commands.append(command); });
    for (const SliceCase& test : cases) {
        SliceModel model(7);
        check(model.metaObject()->indexOfSignal("commandReady(QString)") == -1,
              "slice has no raw-command signal");
        QObject::connect(&model, &SliceModel::controlRequested, &backend,
                         [&](const SliceControlRequest& request) {
            check(backend.requestSliceControl(7, request) == ReceiveDispatch::Dispatched,
                  "Flex accepts a supported slice setting");
        });
        commands.clear();
        test.apply(model);
        check(commands == test.expected, test.name);
    }
    commands.clear();
    backend.setCommandSinkForTest([&](const QString& command) { commands.append(command); });
    check(backend.requestSliceControl(7, {SliceControlRequest::Field::TxAntenna,
              QStringLiteral("ANT1\ntransmit mox 1")}) == ReceiveDispatch::Unsupported,
          "antenna values cannot introduce a second command");
    check(backend.requestSliceControl(7, {SliceControlRequest::Field::EscGain,
              std::numeric_limits<double>::quiet_NaN()}) == ReceiveDispatch::Unsupported,
          "nonfinite slice settings fail closed");
    check(backend.requestTransmitControl({TransmitControlRequest::Field::TxProfile,
              QStringLiteral("name\"\ntransmit mox 1")}) == ReceiveDispatch::Unsupported,
          "profile value cannot escape its quoting");
    check(commands.isEmpty(), "invalid requests produce no output");
    SliceModel clamped(7);
    QSignalSpy ritChanged(&clamped, &SliceModel::ritChanged);
    clamped.setRit(true, 120000);
    clamped.setXit(true, -120000);
    check(clamped.ritFreq() == 99999 && clamped.xitFreq() == -99999 && ritChanged.size() == 1
              && ritChanged.at(0).at(1).toInt() == 99999,
          "an out-of-range RIT/XIT offset is stored and published at its limit");
}

class ConnectedBackend final : public FlexBackend {
public:
    bool connected{true};
    bool refuseVox{false};
    std::optional<RadioCapabilities> overrideCaps;
    bool isConnected() const override { return connected; }
    RadioCapabilities capabilities() const override
    {
        if (overrideCaps) { return *overrideCaps; }
        return FlexBackend::capabilities();
    }
    ReceiveDispatch requestTransmitControl(const TransmitControlRequest& request,
                                            TunePowerContext context) override
    {
        if (refuseVox && request.field == TransmitControlRequest::Field::VoxEnabled) {
            return ReceiveDispatch::Unsupported;
        }
        return FlexBackend::requestTransmitControl(request, context);
    }
};

void refusedBeaconVox()
{
    QStringList commands;
    RadioModel radio;
    auto owned = std::make_unique<ConnectedBackend>();
    auto* backend = owned.get();
    backend->setCommandSinkForTest([&](const QString& command) { commands << command; });
    backend->overrideCaps = backend->capabilities();
    using Processing = RadioCapabilities::WsprProcessingControl;
    backend->overrideCaps->wsprProcessingControl = Processing{{Processing::Field::Vox}};
    radio.setBackendForTest(std::move(owned), QStringLiteral("beacon-vox"));
    auto& tx = radio.transmitModel();
    const RadioControlFence current = [] { return true; };
    const auto refuse = [&] {
        commands.clear();
        backend->refuseVox = true;
        RadioModel::WsprProcessing saved;
        const quint64 before = tx.voxIntentMark();
        check(!radio.suspendWsprProcessing(saved, current) && !saved.vox
                  && tx.voxIntentMark() == before + 1,
              "a refused VOX bypass aborts preparation without owing a restore");
        radio.restoreWsprProcessing(saved, current);
        check(commands.isEmpty(), "a refused bypass never sends a compensating VOX enable");
    };
    tx.setVoxEnable(true);
    refuse();
    check(tx.voxEnable() && !tx.voxStateConfirmed(), "rollback keeps an optimistic VOX value unconfirmed");
    TransmitDelta status;
    status.voxEnable = true;
    radio.applyBackendTransmitDeltaForTest(status);
    check(tx.voxStateConfirmed(), "radio status confirms VOX before preparation");
    refuse();
    check(tx.voxEnable() && tx.voxStateConfirmed(), "rollback preserves the confirmed VOX setting");

    const auto observer = QObject::connect(&tx, &TransmitModel::phoneStateChanged, &radio, [&] {
        if (!tx.voxEnable() && !tx.voxStateConfirmed()) {
            status.voxEnable = false;
            radio.applyBackendTransmitDeltaForTest(status);
        }
    });
    refuse();
    QObject::disconnect(observer);
    check(!tx.voxEnable() && tx.voxStateConfirmed(), "a newer VOX status supersedes rollback");
}

void offlineGraphicEq()
{
    using Path = GraphicEqRequest::Path;
    ClientEq rx;
    ClientEq tx;
    RadioModel radio;
    auto owned = std::make_unique<ConnectedBackend>();
    auto* backend = owned.get();
    backend->overrideCaps = RadioCapabilities{};
    auto& caps = *backend->overrideCaps;
    caps.canTransmit = false;
    caps.hostModulates = false;
    radio.setBackendForTest(std::move(owned), QStringLiteral("client-eq"));
    auto& eq = radio.equalizerModel();
    QObject::connect(&eq, &EqualizerModel::rxStateChanged, &radio, [&] {
        (void)radio.applyClientGraphicEq(Path::Receive, rx);
    });
    QObject::connect(&eq, &EqualizerModel::txStateChanged, &radio, [&] {
        (void)radio.applyClientGraphicEq(Path::Transmit, tx);
    });
    eq.setRxEnabled(true);
    check(rx.isEnabled(), "the local RX EQ is active before disconnect");
    backend->connected = false;
    eq.setRxEnabled(false);
    eq.setRxBand(EqualizerModel::B1k, -4);
    check(!radio.isConnected() && !rx.isEnabled() && rx.band(EqualizerModel::B1k).gainDb == -4.0f,
          "offline RX edits reach ClientEq even on a receive-only backend");
    backend->connected = true;
    check(!rx.isEnabled(), "reconnect needs no TX-capable host or further edit to bypass RX EQ");

    backend->connected = false;
    caps.hostModulates = true;
    caps.radioGraphicEqControl = GraphicEqControl{{Path::Transmit}};
    eq.setTxEnabled(true);
    eq.setRxEnabled(true);
    check(rx.isEnabled() && !tx.isEnabled(), "an offline radio-owned TX EQ leaves local RX available");
    caps.hostModulates = false;
    caps.canTransmit = true;
    caps.radioGraphicEqControl = GraphicEqControl{{Path::Receive}};
    eq.setRxEnabled(false);
    eq.setTxBand(EqualizerModel::B63, 6);
    check(rx.isEnabled() && tx.isEnabled() && tx.band(0).gainDb == 6.0f,
          "an offline radio-owned RX EQ leaves local TX available");
    caps.radioGraphicEqControl = GraphicEqControl{{Path::Receive, Path::Transmit}};
    eq.setTxEnabled(false);
    eq.setRxBand(EqualizerModel::B1k, 3);
    check(tx.isEnabled() && rx.band(EqualizerModel::B1k).gainDb == -4.0f,
          "an idle radio with both hardware paths cannot overwrite either client EQ");
}

void processingAndSpeedOwnership()
{
    QStringList commands;
    RadioModel radio;
    auto owned = std::make_unique<ConnectedBackend>();
    auto* backend = owned.get();
    backend->setCommandSinkForTest([&](const QString& command) { commands << command; });
    bool acceptEq = true;
    backend->setAudioCommandSinkForTest([&](const QString& command, FlexBackend::CommandReply,
                                           const AudioControlGuard&) {
        if (!acceptEq) { return false; }
        commands << command;
        return true;
    });
    radio.setBackendForTest(std::move(owned), QStringLiteral("capability-test"));
    auto& tx = radio.transmitModel();
    auto& eq = radio.equalizerModel();
    const auto caps = backend->capabilities();
    QSignalSpy controls(&tx, &TransmitModel::controlRequested);
    QSignalSpy keys(&tx, &TransmitModel::moxCommandIssued);
    check(caps.radioBandStack && caps.wsprProcessingControl && caps.speechProcessorControl,
          "Flex declares the features used by the band, beacon and certification paths");
    commands.clear();
    radio.cwxModel().adoptSpeed(21);
    TransmitDelta status;
    status.cwSpeed = 26;
    radio.applyBackendTransmitDeltaForTest(status);
    check(tx.cwSpeed() == 26 && radio.cwxModel().speed() == 21 && commands.isEmpty(),
          "an independent text speed survives a physical keyer report");
    backend->overrideCaps = caps;
    auto& features = *backend->overrideCaps;
    features.cwTextControl.reset();
    features.hasRadioSideCwKeyer = true;
    radio.applyBackendTransmitDeltaForTest(status);
    check(radio.cwxModel().speed() == 26 && commands.isEmpty(),
          "a shared text keyer adopts even a repeated speed report without echo");

    features.hasRadioSideCwKeyer = false;
    status.cwSpeed = 29;
    radio.applyBackendTransmitDeltaForTest(status);
    check(radio.cwxModel().speed() == 29 && commands.isEmpty(), "host speed follows the shared keyer");
    const RadioControlFence current = [] { return true; };
    RadioModel::WsprProcessing saved;
    tx.setSpeechProcessorEnable(true);
    tx.setDexp(true);
    tx.setVoxEnable(true);
    eq.setTxEnabled(true);
    check(!controls.isEmpty() && keys.isEmpty(), "typed control observer sees edits without any key intent");
    commands.clear();
    features.wsprProcessingControl.reset();
    check(radio.suspendWsprProcessing(saved, current) && commands.isEmpty(),
          "speech controls alone do not opt a backend into WSPR bypass");
    features.wsprProcessingControl = caps.wsprProcessingControl;
    features.radioGraphicEqControl.reset();
    check(!radio.suspendWsprProcessing(saved, current) && commands.isEmpty(),
          "incomplete bypass profile refuses before touching any control");
    features = caps;
    const QStringList bypass{"transmit set speech_processor_enable=0", "transmit set compander=0",
                             "transmit set vox_enable=0", "eq TXsc mode=False"};
    check(radio.suspendWsprProcessing(saved, current) && commands == bypass && keys.isEmpty(),
          "the full station chain is suspended exactly once, without keying");
    const QStringList restore{"transmit set speech_processor_enable=1", "transmit set compander=1",
                              "transmit set vox_enable=1", "eq TXsc mode=True"};
    radio.restoreWsprProcessing(saved, current);
    for (qsizetype stop = 1; stop <= bypass.size(); ++stop) {
        commands.clear();
        saved = {};
        check(!radio.suspendWsprProcessing(saved, [&] { return commands.size() < stop; })
                  && commands == bypass.mid(0, stop),
              "cancellation at each dispatch prevents further preparation");
        commands.clear();
        radio.restoreWsprProcessing(saved, current);
        check(commands == restore.mid(0, stop) && keys.isEmpty(),
              "only the successfully borrowed prefix is restored");
    }
    saved = {};
    check(radio.suspendWsprProcessing(saved, current), "prepare before superseding operator edits");
    tx.setVoxEnable(false);
    eq.setTxEnabled(false);
    commands.clear();
    radio.restoreWsprProcessing(saved, current);
    radio.restoreWsprProcessing(saved, current);
    check(commands == QStringList{"transmit set speech_processor_enable=1", "transmit set compander=1"}
              && !eq.txEnabled() && !tx.voxEnable(),
          "a newer edit wins even if the value is unchanged, repeated cleanup is inert");

    commands.clear();
    saved = {};
    bool live = true;
    const auto cancel = QObject::connect(&tx, &TransmitModel::speechProcessorCommandIssued,
                                        &radio, [&] { live = false; });
    check(!radio.suspendWsprProcessing(saved, [&] { return live; }),
          "synchronous cancellation stops preparation");
    QObject::disconnect(cancel);
    radio.restoreWsprProcessing(saved, current);
    check(commands == QStringList{"transmit set speech_processor_enable=0",
                                  "transmit set speech_processor_enable=1"},
          "partial cleanup leaves later controls untouched");
    saved = {};
    eq.setTxEnabled(true);
    acceptEq = false;
    check(!radio.suspendWsprProcessing(saved, current), "refused TX EQ dispatch blocks the frame");
    acceptEq = true;
    commands.clear();
    radio.restoreWsprProcessing(saved, current);
    check(eq.txEnabled() && tx.speechProcessorEnable() && tx.dexpOn()
              && commands == QStringList{"transmit set speech_processor_enable=1", "transmit set compander=1"},
          "refused preparation recovers the borrowed state");
    saved = {};
    features.wsprProcessingControl->bypass = {RadioCapabilities::WsprProcessingControl::Field::Expander};
    commands.clear();
    check(radio.suspendWsprProcessing(saved, current) && commands == QStringList{"transmit set compander=0"},
          "only the declared processing subset is borrowed");
    radio.restoreWsprProcessing(saved, current);
    features = caps;
    saved = {};
    check(radio.suspendWsprProcessing(saved, current), "prepare before session replacement");
    const auto swapOnRestore = QObject::connect(&tx, &TransmitModel::controlRequested, &radio, [&] {
        auto next = std::make_unique<ConnectedBackend>();
        next->setCommandSinkForTest([&](const QString& command) { commands << command; });
        radio.setBackendForTest(std::move(next), QStringLiteral("capability-test"));
    });
    commands.clear();
    radio.restoreWsprProcessing(saved, current);
    QObject::disconnect(swapOnRestore);
    check(commands == QStringList{restore.first()} && !tx.dexpOn() && !eq.txEnabled(),
          "a replacement in the first restore stops the remaining writes");
    commands.clear();
    radio.restoreWsprProcessing(saved, current);
    check(commands.isEmpty(), "no processing changes cross a session replacement");

    const int before = radio.cwxModel().speed();
    const auto swap = QObject::connect(&tx, &TransmitModel::cwSpeedChanged, &radio, [&] {
        auto replacement = std::make_unique<ConnectedBackend>();
        replacement->overrideCaps = caps;
        replacement->overrideCaps->cwTextControl.reset();
        radio.setBackendForTest(std::move(replacement), QStringLiteral("shared-keyer"));
    });
    status.cwSpeed = 33;
    radio.applyBackendTransmitDeltaForTest(status);
    QObject::disconnect(swap);
    check(radio.cwxModel().speed() == before, "a replaced session cannot adopt a stale CW speed");
}

void routingAndReentrancy()
{
    RadioModel radio;
    auto owned = std::make_unique<ConnectedBackend>();
    ConnectedBackend* backend = owned.get();
    QStringList commands;
    backend->setCommandSinkForTest([&](const QString& cmd) { commands.append(cmd); });
    backend->setSliceCommandSinkForTest([&](const QString& cmd) { commands.append(cmd); });
    radio.setBackendForTest(std::move(owned), QStringLiteral("model-control-test"));
    createOwnedFlexSlice(radio, 0);
    SliceDelta delta;
    delta.inUse = true; delta.frequency = 14.2; delta.mode = QStringLiteral("USB");
    delta.panId = QStringLiteral("receiver"); delta.filterLow = 100; delta.filterHigh = 2800;
    emit backend->sliceChanged(0, delta);
    SliceModel* slice = radio.slice(0);
    check(slice != nullptr, "production status creates the routed slice");
    if (!slice) { return; }
    commands.clear();
    slice->setRit(true, 100);
    check(commands == QStringList{"slice set 0 rit_on=1 rit_freq=100"}, "RIT has one route");
    commands.clear();
    QSignalSpy dropped(&radio, &RadioModel::commandDropped);
    slice->applyRecalledFmRepeater(QStringLiteral("up"), 0.6, QStringLiteral("ctcss_tx"), 88.5);
    check(commands.isEmpty() && dropped.isEmpty()
              && slice->repeaterOffsetDir() == QStringLiteral("up"),
          "Flex local-bank recall stays local without an unsupported-control notice");
    backend->connected = false;
    slice->setXit(true, 200);
    check(commands.isEmpty(), "disconnected slice cannot dispatch");
    backend->connected = true;
    commands.clear();
    std::thread wrongThread([slice] { slice->setDaxChannel(4); });
    wrongThread.join();
    check(commands.isEmpty(), "off-thread setter never dispatches");
    TransmitModel* tx = &radio.transmitModel();
    QObject::connect(tx, &TransmitModel::rfPowerChanged, tx, [tx](int power) {
        if (power == 41) { tx->setRfPower(42); }
    });
    tx->setRfPower(41);
    check(commands == QStringList{"transmit set rfpower=42"}, "superseded power intent never dispatches");
    commands.clear();
    QObject::connect(tx, &TransmitModel::micStateChanged, tx, [tx] { tx->invalidateControlIntents(); });
    tx->setMicLevel(32);
    check(commands.isEmpty(), "retired TX setting cannot dispatch after notification");
}

void noOpReentrancy()
{
    SliceModel slice(7);
    QSignalSpy toneChanged(&slice, &SliceModel::fmToneValueChanged);
    QSignalSpy offsetChanged(&slice, &SliceModel::fmRepeaterOffsetFreqChanged);
    QSignalSpy daxChanged(&slice, &SliceModel::daxChannelChanged);
    QSignalSpy escChanged(&slice, &SliceModel::escGainChanged);
    QObject::connect(&slice, &SliceModel::controlRequested, &slice,
                     [&](const SliceControlRequest& request) {
        using Field = SliceControlRequest::Field;
        switch (request.field) {
        case Field::FmToneValue: slice.setFmToneValue(QStringLiteral("88.50")); break;
        case Field::RepeaterOffset: slice.setFmRepeaterOffsetFreq(0.6); break;
        case Field::DaxChannel: slice.setDaxChannel(99); break;
        case Field::EscGain: slice.setEscGain(3.0f); break;
        default: break;
        }
    });
    slice.setFmToneValue(QStringLiteral("88.50"));
    slice.setFmRepeaterOffsetFreq(0.6);
    slice.setDaxChannel(8);
    slice.setEscGain(2.0f);
    check(toneChanged.size() == 1 && offsetChanged.size() == 1
              && daxChanged.size() == 1 && escChanged.size() == 1,
          "reentrant equal or clamped no-ops do not cancel the accepted intent's notification");
}

void heldDelayReentrancy()
{
    TransmitModel model;
    FlexBackend backend;
    QStringList commands;
    QObject::connect(&model, &TransmitModel::controlRequested, &backend,
                     [&](const TransmitControlRequest& request) { backend.requestTransmitControl(request); });
    backend.setCommandSinkForTest([&](const QString& command) { commands.append(command); });
    model.setHoldBreakInDelay(true);
    bool nested = false;
    QObject::connect(&model, &TransmitModel::phoneStateChanged, &model, [&] {
        if (!nested) {
            nested = true;
            model.setCwSpeed(27);
        }
    });
    model.setCwDelay(300);
    check(commands == QStringList{"cw wpm 27", "cw break_in_delay 300"},
          "held-delay reassertion retires the outer pending delay intent");
}

void deletionAndMalformedInput()
{
    check(!SliceControlRequest{}.valid() && !TransmitControlRequest{}.valid(),
          "default-constructed control requests fail closed");
    using Field = SliceControlRequest::Field;
    using Origin = SliceControlRequest::Origin;
    check(SliceControlRequest{Field::RepeaterRecall, RepeaterSetting{"up", 600000, "ctcss_tx", 88.5},
                              Origin::RadioDefaultRestore}.valid()
              && !SliceControlRequest{Field::TxSlice, true, Origin::RadioDefaultRestore}.valid()
              && !SliceControlRequest{Field::RepeaterRecall, true, Origin::RadioDefaultRestore}.valid(),
          "restore origin permits valid grouped recall but neither TX selection nor malformed payloads");
    int requests = 0;
    auto tx = std::make_unique<TransmitModel>();
    QObject::connect(tx.get(), &TransmitModel::controlRequested, QCoreApplication::instance(),
                     [&](const TransmitControlRequest&) { ++requests; });
    QObject::connect(tx.get(), &TransmitModel::micStateChanged, QCoreApplication::instance(),
                     [&] { tx.reset(); });
    tx->setMicLevel(17);
    check(!tx && requests == 0, "deletion from a local notification retires the pending TX intent");
    auto slice = std::make_unique<SliceModel>(7);
    QObject::connect(slice.get(), &SliceModel::controlRequested, QCoreApplication::instance(),
                     [&](const SliceControlRequest&) { ++requests; slice.reset(); });
    slice->setFmToneValue(QStringLiteral("not a frequency"));
    check(slice && requests == 0, "invalid tone text is not converted to a zero-valued command");
    slice->setDaxChannel(2);
    check(!slice && requests == 1, "deletion from slice dispatch has no stale notification tail");
}
}
// A VOX change the caller waits on (the voice keyer's recording hold, #6292)
// goes through the Flex encoder's reply-aware sink and reports the radio's own
// code, matched by ticket; every other control stays on the plain sink. No
// optimistic write: the model follows the answer.
static void answeredVoxEncoding()
{
    TransmitModel model;
    FlexBackend backend;
    check(backend.answersTransmitControl(), "the backend owns its default reply-aware transport");
    backend.setAnsweredCommandSinkForTest({});
    check(!backend.answersTransmitControl(), "removing the test transport disables reply support");
    QStringList plain;
    QStringList answered;
    std::function<void(bool)> reply;
    backend.setCommandSinkForTest([&plain](const QString& command) { plain << command; });
    backend.setAnsweredCommandSinkForTest([&answered, &reply](const QString& command,
                                                       std::function<void(bool)> done) {
        answered << command;
        reply = std::move(done);
    });
    QObject::connect(&model, &TransmitModel::controlRequested, &backend,
                     [&backend](const TransmitControlRequest& request) {
        backend.requestTransmitControl(request);
    });
    QObject::connect(&backend, &IRadioBackend::transmitControlAnswered, &model,
                     [&model](quint64 ticket, bool applied) { model.handleControlAnswer(ticket, applied); });
    QSignalSpy answers(&model, &TransmitModel::voxEnableAnswered);

    model.setVoxEnable(true);
    const quint64 ticket = model.requestVoxEnable(false);
    check(backend.answersTransmitControl()
              && plain == QStringList{QStringLiteral("transmit set vox_enable=1")}
              && answered == QStringList{QStringLiteral("transmit set vox_enable=0")} && ticket != 0,
          "a ticketed VOX request takes the reply-aware sink and an operator click does not");
    check(model.voxEnable() && answers.isEmpty(), "the model does not move before the radio answers");
    reply(true);
    check(!model.voxEnable() && answers.size() == 1
              && answers[0][0].toULongLong() == ticket && !answers[0][1].toBool()
              && answers[0][2].toBool() && answers[0][3].toBool(),
          "the radio's answer is reported by ticket and moves the model");
    reply(true);
    check(answers.size() == 1, "a second answer to the same ticket is ignored");

    const quint64 refused = model.requestVoxEnable(true);
    reply(false);
    check(!model.voxEnable() && answers.size() == 2 && answers[1][0].toULongLong() == refused
              && !answers[1][2].toBool(),
          "a refused request leaves the model as the radio last reported");
}

int main(int argc, char** argv)
{
    TestSettingsProfile settings(QStringLiteral("model-control-routing"));
    if (!settings.isValid()) {
        std::fprintf(stderr, "Cannot create isolated settings profile\n");
        return 1;
    }
    QCoreApplication app(argc, argv);
    transmitEncoding();
    sliceEncoding();
    offlineGraphicEq();
    refusedBeaconVox();
    processingAndSpeedOwnership();
    routingAndReentrancy();
    noOpReentrancy();
    heldDelayReentrancy();
    deletionAndMalformedInput();
    answeredVoxEncoding();
    return failures ? 1 : 0;
}
