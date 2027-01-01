#include "core/backends/icom/IcomCivBackend.h"
#include "core/Resampler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <QTimer>
#include <QEventLoop>
#include <QPointer>
#include <string>
#include <utility>
#include <vector>

namespace AetherSDR::icom {

namespace {

QString antennaPortName(std::uint8_t port)
{
    return QStringLiteral("ANT%1").arg(port + 1);
}

}

bool IcomCivBackend::hasDualReceivers() const
{
    return m_model && profileFor(*m_model).dualReceiver.has_value();
}

bool IcomCivBackend::dualTxReceiverReady() const
{
    const ReceiverState& tx = m_receivers[m_dualTxReceiver];
    return m_dualSplit.has_value() && !m_dualRequestedTxReceiver && tx.modeKnown && tx.frequencyHz != 0;
}

bool IcomCivBackend::hasSelectedBandDualwatch() const
{
    return m_model && profileFor(*m_model).selectedBandDualwatch;
}

void IcomCivBackend::requestMainVfoEdit(std::optional<CivMode> mode, bool data, int filter)
{
    if (!m_session || !m_connected || m_confirmedScopeSource != 0) { return; }
    const qint64 now = nowMs();
    if (m_pendingMainVfoEdit && now >= m_pendingMainVfoEdit->deadlineMs) {
        m_pendingMainVfoEdit.reset();
    }
    if (m_pendingMainVfoEdit) {
        if (mode) {
            m_pendingMainVfoEdit->mode = mode;
            m_pendingMainVfoEdit->data = data;
        }
        if (filter) { m_pendingMainVfoEdit->filter = filter; }
        return;
    }
    if (!m_mainModeConfirmed) { return; }
    const CivMode nextMode = mode.value_or(m_mode);
    const bool nextData = mode ? data : m_dataMode;
    const int nextFilter = filter ? filter : m_filter;
    m_mainModeConfirmed = false;
    m_pendingMainVfoEdit = MainVfoEdit{now + IcomCivScheduler::kLateReplyGraceMs, std::nullopt};
    sendUserCommand(cmdSetVfoMode(m_session->civAddress(), nextMode, nextData, nextFilter));
}

void IcomCivBackend::pollSelectedBandRadio()
{
    const std::uint8_t address = m_session->civAddress();
    const auto read = [this, address](std::uint8_t command, std::uint8_t sub) {
        const auto frame = buildFrameSub(address, command, sub);
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Control);
    };
    read(cmd::kVfoControl, 0xd2);
    read(cmd::kFunction, 0x59);
    read(cmd::kScope, scope::kMainSub);
    read(0x25, vfoMode::kSelected);
    read(cmd::kVfoMode, vfoMode::kSelected);
    if (profileFor(*m_model).supports(IcomFeature::CwKeyerControls)) {
        read(cmd::kLevel, level::kCwPitch);
    }
    if (const auto item = profileFor(*m_model).networkAfIfItem) {
        const auto frame = cmdReadSetting(address, *item);
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Control);
    }
}

bool IcomCivBackend::selectedBandCommandAllowed(const CivFrame& frame, bool writing) const
{
    if (!frame.hasSub) { return false; }
    switch (frame.cmd) {
    case cmd::kReadId:
        return !writing && frame.sub == 0;
    case cmd::kVfoControl:
        return !writing && frame.sub == 0xd2;
    case cmd::kFunction:
        return frame.sub == 0x59;
    case cmd::kLevel: {
        if (frame.sub != level::kCwPitch
            || !profileFor(*m_model).supports(IcomFeature::CwKeyerControls)) {
            return false;
        }
        if (frame.data.size() != 2) {
            return !writing && frame.data.empty();
        }
        const auto raw = decodeLevel(frame.data);
        return raw && *raw <= 255;
    }
    case 0x25:
    case cmd::kVfoMode:
        return frame.sub == vfoMode::kSelected;
    case cmd::kControl:
        return !writing && frame.sub == control::kPtt;
    case cmd::kSetting: {
        const auto item = profileFor(*m_model).networkAfIfItem;
        return !writing && item && frame.sub == settingSub::kMenu && frame.data.size() >= 2
            && frame.data[0] == encodeBcdByte(*item / 100) && frame.data[1] == encodeBcdByte(*item % 100);
    }
    case cmd::kScope:
        switch (frame.sub) {
        case scope::kOnOff:
        case scope::kDataOutput:
        case scope::kMainSub:
            return true;
        case scope::kSingleDual:
            return !writing;
        case scope::kMode:
        case scope::kSpan:
        case scope::kEdgeNumber:
        case scope::kReference:
        case scope::kSweepSpeed:
            return !frame.data.empty() && m_confirmedScopeSource == frame.data[0];
        case scope::kFixedEdge:
            return m_confirmedScopeSource == 0;
        }
    }
    return false;
}

bool IcomCivBackend::validSelectedBandReply(const CivFrame& frame) const
{
    if (frame.isOk() || frame.isNg() || frame.cmd == cmd::kReadId) { return true; }
    if (!frame.hasSub) { return false; }
    switch (frame.cmd) {
    case 0x25: {
        const auto hz = decodeFreqExact(frame.data, kFreqBytes);
        const auto envelope = regionalTuningEnvelope(m_model->civAddress);
        return frame.sub == vfoMode::kSelected && hz && envelope
            && *hz >= envelope->minHz && *hz <= envelope->maxHz;
    }
    case cmd::kVfoMode: {
        const auto state = decodeVfoMode(frame.data);
        if (frame.sub != vfoMode::kSelected || !state || state->filter == 0) { return false; }
        const auto modes = modeListFor(*m_model);
        return std::ranges::find(modes, modeToNeutral(state->mode, state->dataMode)) != modes.end();
    }
    case cmd::kSetting:
        return frame.data.size() == 3 && frame.data[2] <= 1 && selectedBandCommandAllowed(frame, false);
    case cmd::kLevel:
        return !frame.data.empty() && selectedBandCommandAllowed(frame, false);
    case cmd::kVfoControl:
    case cmd::kFunction:
    case cmd::kControl:
        return selectedBandCommandAllowed(frame, false) && frame.data.size() == 1 && frame.data[0] <= 1;
    case cmd::kScope:
        if (frame.sub == scope::kMainSub || frame.sub == scope::kOnOff || frame.sub == scope::kDataOutput) {
            return frame.data.size() == 1 && frame.data[0] <= 1;
        }
        if (frame.sub == scope::kSingleDual) {
            return frame.data.size() == 1 && frame.data[0] == 0;
        }
        if (frame.sub == scope::kWaveData) {
            constexpr std::size_t headerBytes = 4 + 2 * kFreqBytes + 1;
            if (frame.data.size() < headerBytes || m_confirmedScopeSource != frame.data[0]
                || frame.data[1] != 1 || frame.data[2] != 1) {
                return false;
            }
            if (frame.data[headerBytes - 1] == 1) {
                return frame.data.size() == headerBytes;
            }
            const auto bins = std::span(frame.data).subspan(headerBytes);
            return frame.data[headerBytes - 1] == 0 && bins.size() == static_cast<std::size_t>(m_model->scopePoints)
                && std::ranges::all_of(bins, [this](std::uint8_t bin) { return bin <= m_model->scopeMaxAmplitude; });
        }
        return selectedBandCommandAllowed(frame, false);
    }
    return false;
}

bool IcomCivBackend::refuseDeferredSubControl(int receiver)
{
    if (!hasDualReceivers() || receiver == 0) { return false; }
    emit configurationWarning(QStringLiteral("This SUB control is deferred in the initial dual-receiver bring-up."));
    return true;
}

std::optional<ModulationProfile> IcomCivBackend::currentModulationProfile() const
{
    auto profile = modulationProfileFor(*m_model);
    if (profile && hasDualReceivers()) {
        const int data = m_receivers[m_dualTxReceiver].data;
        if (data >= 1 && data <= 3) {
            profile->dataInputItem = profileFor(*m_model).dualReceiver->dataInputItems[data - 1];
        }
    }
    return profile;
}

std::vector<std::uint8_t> IcomCivBackend::receiverCommand(
    const std::vector<std::uint8_t>& frame, std::uint8_t receiver) const
{
    if (!hasDualReceivers()) { return frame; }
    const auto parsed = parseFrame(frame);
    if (!parsed) { return frame; }
    const std::uint8_t address = frame[2];
    if (parsed->cmd == cmd::kReadFreq) {
        return buildFrameSub(address, 0x25, receiver);
    }
    if (parsed->cmd == cmd::kReadMode) {
        return buildFrameSub(address, 0x26, receiver);
    }
    const auto listed = [](std::uint8_t value, std::initializer_list<std::uint8_t> allowed) {
        return std::ranges::find(allowed, value) != allowed.end();
    };
    const bool addressedNoSub = !parsed->hasSub && parsed->cmd == cmd::kAttenuator;
    const bool addressed = addressedNoSub || (parsed->hasSub && (
        (parsed->cmd == cmd::kLevel && listed(parsed->sub, {0x01,0x02,0x03,0x05,0x06,0x07,0x08,0x0d,0x11,0x12,0x13}))
        || (parsed->cmd == cmd::kMeter && listed(parsed->sub, {0x01,0x02,0x05,0x07}))
        || (parsed->cmd == cmd::kFunction && listed(parsed->sub, {0x02,0x12,0x22,0x32,0x40,0x41,0x42,0x43,0x48,0x50,0x56,0x57}))
        || (parsed->cmd == cmd::kSetting && listed(parsed->sub, {0x03,0x04}))
        || (parsed->cmd == cmd::kTone && listed(parsed->sub, {0x00,0x01}))));
    if (addressed) {
        return buildFrameSub(address, 0x29, receiver,
            std::span<const std::uint8_t>(frame).subspan(4, frame.size() - 5));
    }
    return frame;
}

void IcomCivBackend::initializeDualReceivers()
{
    if (m_dualInitialized || !m_session) { return; }
    m_dualInitialized = true;
    resetDualTransceiveState();
    for (int receiver = 0; receiver < 2; ++receiver) {
        ReceiverState& state = m_receivers[receiver];
        ScopeGeometry geometry;
        if (m_model->scopePoints == kScopePointsIc7851) {
            geometry = ScopeGeometry::ic7851();
        } else {
            geometry.points = m_model->scopePoints;
            geometry.maxAmplitude = m_model->scopeMaxAmplitude;
            geometry.divisionsUsb = m_model->scopeDivisionsUsb;
        }
        state.scope = ScopeDecoder(geometry);
        state.calibration = ScopeCalibration::forGeometry(geometry);
        state.calibration.spanDb = profileFor(*m_model).dualReceiver->scopeSpanDb;
        state.audio = std::make_unique<Resampler>(m_audioRateHz, kEngineAudioRateHz, 4096);
        state.visible = receiver == 0;
        state.monitorPan = receiver == 0 ? 50 : 100;
    }
    publishDualPan(0);
    // Wait for the first MAIN reply or sweep. The initial Centre value
    // is only a placeholder until the radio reports its mode.
    m_receivers[0].viewInitialized = true;
    if (m_session->rxChannels() != 2) {
        emit configurationWarning(QStringLiteral(
            "Dual-receiver radio connected with mono LAN audio. SUB audio is unavailable; "
            "check the selected Icom model and CI-V address, then reconnect."));
    }
    sendDualConnectReadBurst();
}

void IcomCivBackend::initialiseDualScopeMode(int receiver, ScopeMode reported)
{
    if (receiver != 0 || m_receivers[0].scopeModeInitialized
        || !m_session || !m_connected || m_dualRestoring) { return; }
    m_receivers[0].scopeModeInitialized = true;
    if (reported != ScopeMode::Centre) { return; }

    // Keep the connect read pipeline active and let any later operator
    // selection supersede both the startup write and its confirmation.
    const auto address = m_session->civAddress();
    const auto write = cmdScopeMode(address, static_cast<std::uint8_t>(ScopeMode::ScrollF), 0);
    const auto key = semanticKey(write);
    queueWrite(write, key, IcomCivScheduler::Priority::Maintenance, true);
    queueRead(cmdReadScopeMode(address, 0), key, IcomCivScheduler::Priority::Maintenance);
}

void IcomCivBackend::sendDualConnectReadBurst()
{
    if (!m_session || !m_connected || m_dualRestoring) { return; }
    m_connectHydrating = true;
    m_connectHydrateUntilMs = nowMs() + kConnectHydrateMaxMs;
    updateReadPipelineWidth();
    pollDualReceivers();

    const std::uint8_t address = m_session->civAddress();
    const IcomModelProfile& profile = profileFor(*m_model);
    const auto readCore = [this](const std::vector<std::uint8_t>& frame) {
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Control);
    };
    const auto readMaint = [this](const std::vector<std::uint8_t>& frame) {
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Maintenance);
    };

    readCore(cmdReadLevel(address, level::kRfPower));
    for (std::uint8_t receiver : {0, 1}) {
        for (std::uint8_t which : {level::kAf, level::kRf, level::kSquelch}) {
            readCore(receiverCommand(cmdReadLevel(address, which), receiver));
        }
        readCore(receiverCommand(cmdReadFunction(address, func::kAgc), receiver));
        readCore(receiverCommand(cmdReadFunction(address, func::kPreamp), receiver));
        readCore(receiverCommand(cmdReadAttenuator(address), receiver));

        for (std::uint8_t which : {level::kNrLevel, level::kNbLevel, level::kNotchPos}) {
            readMaint(receiverCommand(cmdReadLevel(address, which), receiver));
        }
        for (std::uint8_t fn : {func::kNoiseReduce, func::kNoiseBlanker,
                                func::kAutoNotch, func::kManualNotch}) {
            readMaint(receiverCommand(cmdReadFunction(address, fn), receiver));
        }
    }

    for (std::uint8_t which : {level::kMicGain, level::kCompLevel, level::kMonitor,
                               level::kVoxGain, level::kCwPitch, level::kKeySpeed}) {
        readMaint(cmdReadLevel(address, which));
    }
    for (std::uint8_t fn : {func::kCompressor, func::kMonitorFn, func::kVox, func::kBreakIn}) {
        readMaint(cmdReadFunction(address, fn));
    }
    if (profile.setMenu.voxDelayItem >= 0) {
        readMaint(cmdReadSetting(address, profile.setMenu.voxDelayItem));
    }
    if (capabilities().hasRadioDialLock) {
        readMaint(receiverCommand(cmdReadFunction(address, func::kDialLock), 0));
    }
    if (txBandwidthProfileFor(*m_model)) {
        readMaint(cmdReadFunction(address, func::kTxBandwidth));
    }
    for (std::uint8_t sub : {tuneOffset::kFrequency, tuneOffset::kRitOnOff, tuneOffset::kXitOnOff}) {
        readMaint(cmdReadTuneOffset(address, sub));
    }
    queueTunerReadIfSupported(address, IcomCivScheduler::Priority::Maintenance);

    if (profile.supports(IcomFeature::FmRepeaterBasic) && profile.fmRepeater) {
        for (std::uint8_t receiver : {0, 1}) {
            readMaint(receiverCommand(cmdReadFunction(address, func::kRepeaterTone), receiver));
            if (profile.supports(IcomFeature::FmRepeaterCtcssRx)) {
                readMaint(receiverCommand(cmdReadToneSquelch(address), receiver));
                readMaint(receiverCommand(
                    cmdReadRepeaterToneRegister(address, repeaterTone::kRxCtcss), receiver));
            }
            readMaint(receiverCommand(
                cmdReadRepeaterToneRegister(address, repeaterTone::kTxCtcss), receiver));
        }
    }
    if (profile.supports(IcomFeature::TxFrequencyCheck)) {
        readMaint(cmdReadTransmitFrequencyCheck(address));
    }
    if (m_model->hasTransmit && profile.supports(IcomFeature::DigitalPredistortion)
        && m_dpdSupport != DpdSupportState::Unavailable) {
        readMaint(cmdReadDpd(address));
    }
    pumpCiv(nowMs());
}

void IcomCivBackend::resetDualTransceiveState()
{
    if (m_dualTransceiveTrailingTimer) {
        m_dualTransceiveTrailingTimer->stop();
    }
    m_dualSelectedReceiver.reset();
    m_dualTransceiveReceiver.reset();
    m_dualTransceiveLastFreqAtMs.reset();
    m_dualTransceiveFreqGen = 0;
    m_dualTransceiveProbeEpoch = 0;
    m_dualTrackingDetectedUntilMs.reset();
    m_lastDualTransceiveFreqPollMs.reset();
    m_lastDualTransceiveModePollMs.reset();
    m_dualTransceiveTrailingFreq = false;
    m_dualTransceiveTrailingMode = false;
    m_dualRecentTransceiveFreqs.clear();
    for (ReceiverState& state : m_receivers) {
        state.freqReadDispatchedGen = 0;
        state.lastTransceiveAppliedGen = 0;
        state.lastProbeChangedEpoch = 0;
    }
}

void IcomCivBackend::applyDualReceiverFrequency(int receiver, std::uint64_t reported,
                                                bool fromAddressedReadback)
{
    if (receiver < 0 || receiver > 1) { return; }
    if (fromAddressedReadback && receiver == 0) {
        noteControlSeen(cmd::kReadFreq, 0, false);
    }
    ReceiverState& state = m_receivers[receiver];
    const bool expectedTune = state.commandedFrequencyHz
        && *state.commandedFrequencyHz == reported;
    if (state.windowTarget && reported != state.frequencyHz && !expectedTune) {
        state.windowTarget.reset();
        state.pendingCenterHz.reset();
    }
    if (receiver == m_dualTxReceiver && state.frequencyHz != reported) {
        m_dualCwRoute.reset();
    }
    state.frequencyHz = reported;
    if (fromAddressedReadback) {
        state.commandedFrequencyHz.reset();
    }
    flushDualScopeWindow(receiver);
    if (receiver == m_dualTxReceiver) {
        m_frequencyHz = state.frequencyHz;
        confirmState(QStringLiteral("frequency"),
                     QVariant::fromValue<qulonglong>(state.frequencyHz));
        refreshDpdForTxContext();
    }
    publishDualReceiver(receiver);
}

void IcomCivBackend::queueDualTransceiveReads(bool frequency, bool mode,
                                              bool bothReceivers, qint64 now)
{
    if (!m_session || !m_connected || m_dualRestoring) { return; }
    const std::uint8_t address = m_session->civAddress();
    const int primary = m_dualTransceiveReceiver.value_or(m_dualSelectedReceiver.value_or(0));
    const int secondary = 1 - primary;
    if (frequency) {
        const auto fPrimary = buildFrameSub(address, 0x25, static_cast<std::uint8_t>(primary));
        queueRead(fPrimary, semanticKey(fPrimary), IcomCivScheduler::Priority::Operator);
        if (bothReceivers) {
            const auto fSecondary = buildFrameSub(address, 0x25,
                                                  static_cast<std::uint8_t>(secondary));
            queueRead(fSecondary, semanticKey(fSecondary), IcomCivScheduler::Priority::Operator);
        }
        m_lastDualTransceiveFreqPollMs = now;
        ++m_dualTransceiveProbeEpoch;
    }
    if (mode) {
        const auto mPrimary = buildFrameSub(address, 0x26, static_cast<std::uint8_t>(primary));
        queueRead(mPrimary, semanticKey(mPrimary), IcomCivScheduler::Priority::Operator);
        if (bothReceivers) {
            const auto mSecondary = buildFrameSub(address, 0x26,
                                                  static_cast<std::uint8_t>(secondary));
            queueRead(mSecondary, semanticKey(mSecondary), IcomCivScheduler::Priority::Operator);
        }
        m_lastDualTransceiveModePollMs = now;
    }
    pumpCiv(now);
}

void IcomCivBackend::scheduleDualTransceiveTrailingRead(bool frequency, bool mode)
{
    if (frequency) { m_dualTransceiveTrailingFreq = true; }
    if (mode) { m_dualTransceiveTrailingMode = true; }
    if (m_dualTransceiveTrailingTimer) {
        m_dualTransceiveTrailingTimer->start(static_cast<int>(kDualTransceiveTrailingMs));
    }
}

void IcomCivBackend::flushDualTransceiveTrailingRead()
{
    const bool freq = std::exchange(m_dualTransceiveTrailingFreq, false);
    const bool mode = std::exchange(m_dualTransceiveTrailingMode, false);
    if (!freq && !mode) { return; }
    if (!m_connected || !m_session || m_dualRestoring || !hasDualReceivers()) { return; }
    // An already dispatched probe may predate the last knob step. Keep one
    // trailing request per command until it can no longer coalesce with that probe.
    const bool deferFreq = freq && m_civScheduler.hasReadInFlight(0x25);
    const bool deferMode = mode && m_civScheduler.hasReadInFlight(0x26);
    if (deferFreq || deferMode) {
        scheduleDualTransceiveTrailingRead(deferFreq, deferMode);
    }
    queueDualTransceiveReads(freq && !deferFreq, mode && !deferMode, /*bothReceivers=*/true, nowMs());
}

void IcomCivBackend::handleDualTransceiveFrame(const CivFrame& frame)
{
    if (!m_session || !m_connected || m_dualRestoring) { return; }
    const qint64 now = nowMs();
    const bool isFreq = frame.cmd == cmd::kSetFreqTrx || frame.cmd == cmd::kReadFreq;
    const bool isMode = frame.cmd == cmd::kSetModeTrx || frame.cmd == cmd::kReadMode;
    std::optional<std::uint64_t> hz;
    if (frame.cmd == cmd::kSetFreqTrx) {
        hz = decodeFreqExact(frame.data, m_model->freqBytes);
        if (!hz || (m_model->tuningMinHz > 0 && *hz < m_model->tuningMinHz)
            || (m_model->tuningMaxHz > 0 && *hz > m_model->tuningMaxHz)) {
            return;
        }
    }
    if (frame.to == kBroadcastAddress
        && (frame.cmd == cmd::kSetFreqTrx || frame.cmd == cmd::kSetModeTrx)) {
        m_lastTransceiveAtMs = now;
        ++m_framesObserved;
        m_lastInboundCivAtMs = now;
        m_civScheduler.setInteractiveQuietUntil(now, kDualTransceiveQuietMs);
    }

    if (isFreq) {
        if (hz) {
            if (m_dualTransceiveReceiver && m_dualTransceiveLastFreqAtMs
                && now - *m_dualTransceiveLastFreqAtMs > kDualTransceiveLockExpiryMs) {
                m_dualTransceiveReceiver.reset();
                ++m_dualTransceiveProbeEpoch;
            }
            if (m_dualTrackingDetectedUntilMs && now < *m_dualTrackingDetectedUntilMs) {
                m_dualTransceiveReceiver.reset();
            }
            ++m_dualTransceiveFreqGen;
            m_dualRecentTransceiveFreqs.push_back(DualTransceiveSample{m_dualTransceiveFreqGen, *hz});
            while (m_dualRecentTransceiveFreqs.size() > kDualRecentTransceiveMax) {
                m_dualRecentTransceiveFreqs.pop_front();
            }
            m_dualTransceiveLastFreqAtMs = now;

            bool appliedDirectly = false;
            if (m_dualTransceiveReceiver) {
                const int r = *m_dualTransceiveReceiver;
                const ReceiverState& locked = m_receivers[r];
                const ReceiverState& peer = m_receivers[1 - r];
                const auto absDiff = [](std::uint64_t a, std::uint64_t b) {
                    return a > b ? a - b : b - a;
                };
                const std::uint64_t distLocked = locked.frequencyHz != 0
                    ? absDiff(*hz, locked.frequencyHz)
                    : std::numeric_limits<std::uint64_t>::max();
                const std::uint64_t distOther = peer.frequencyHz != 0
                    ? absDiff(*hz, peer.frequencyHz)
                    : std::numeric_limits<std::uint64_t>::max();
                const bool clientTunePending = locked.commandedFrequencyHz.has_value()
                    && *locked.commandedFrequencyHz != *hz;
                if (distLocked > kDualTransceiveMaxStepHz || distOther <= distLocked) {
                    m_dualTransceiveReceiver.reset();
                    m_lastDualTransceiveFreqPollMs.reset();
                    ++m_dualTransceiveProbeEpoch;
                } else if (!clientTunePending) {
                    m_receivers[r].lastTransceiveAppliedGen = m_dualTransceiveFreqGen;
                    applyDualReceiverFrequency(r, *hz, /*fromAddressedReadback=*/false);
                    appliedDirectly = true;
                }
            }

            if (appliedDirectly) {
                const bool subActive = m_receivers[1].visible || m_dualWatch.value_or(false)
                    || m_dualSplit.value_or(false);
                if (!m_lastDualTransceiveFreqPollMs
                    || now - *m_lastDualTransceiveFreqPollMs >= kDualTransceiveConfirmIntervalMs) {
                    queueDualTransceiveReads(true, false, subActive, now);
                }
                scheduleDualTransceiveTrailingRead(true, false);
            } else {
                if (!m_lastDualTransceiveFreqPollMs
                    || now - *m_lastDualTransceiveFreqPollMs >= kDualTransceiveMinIntervalMs) {
                    queueDualTransceiveReads(true, false, /*bothReceivers=*/true, now);
                }
                scheduleDualTransceiveTrailingRead(true, false);
            }
            return;
        }
        if (!m_lastDualTransceiveFreqPollMs
            || now - *m_lastDualTransceiveFreqPollMs >= kDualTransceiveMinIntervalMs) {
            queueDualTransceiveReads(true, false, /*bothReceivers=*/true, now);
        } else {
            scheduleDualTransceiveTrailingRead(true, false);
        }
        return;
    }

    if (isMode) {
        if (!m_lastDualTransceiveModePollMs
            || now - *m_lastDualTransceiveModePollMs >= kDualTransceiveMinIntervalMs) {
            queueDualTransceiveReads(false, true, /*bothReceivers=*/true, now);
        }
        scheduleDualTransceiveTrailingRead(false, true);
    }
}

void IcomCivBackend::pollDualReceivers()
{
    if (!m_session || !m_connected || m_dualRestoring) { return; }
    // The connect burst consumes the first poll. Count completed polls
    // here so global DPD readback stays independent of the receiver slots.
    if (m_dualControlPollPhase % 3 == 1 && m_model->hasTransmit
        && profileFor(*m_model).supports(IcomFeature::DigitalPredistortion)
        && m_dpdSupport != DpdSupportState::Unavailable) {
        queueRead(cmdReadDpd(m_session->civAddress()), "dpd", IcomCivScheduler::Priority::Maintenance);
    }
    const std::uint8_t address = m_session->civAddress();
    const qint64 now = nowMs();
    const int phase = ++m_dualControlPollPhase;
    const bool initial = (phase == 1);
    const bool subActive = m_receivers[1].visible || m_dualWatch.value_or(false)
        || m_dualSplit.value_or(false);
    const bool transceiveActive = m_lastTransceiveAtMs >= 0
        && now - m_lastTransceiveAtMs < kTransceiveActiveWindowMs;
    const int freqModePeriod = transceiveActive ? kTransceiveBackoffSeconds : 2;
    const auto read = [this](const std::vector<std::uint8_t>& frame) {
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Control);
    };
    const auto readMaint = [this](const std::vector<std::uint8_t>& frame) {
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Maintenance);
    };
    const auto lanOutputRead = cmdReadSetting(address, profileFor(*m_model).dualReceiver->lanOutputItem);
    if (m_lanOutput < 0) { read(lanOutputRead); }
    for (std::uint8_t receiver : {0, 1}) {
        const ReceiverState& state = m_receivers[receiver];
        const bool pollFreqMode = initial
            || (phase % freqModePeriod == 0
                && (receiver == 0 || subActive || phase % 4 == 0));
        if (pollFreqMode || state.frequencyHz == 0) {
            read(buildFrameSub(address, 0x25, receiver));
        }
        if (pollFreqMode || !state.modeKnown) {
            read(buildFrameSub(address, 0x26, receiver));
        }
        if (initial || receiver == 0 || subActive) {
            requestDualPassband(receiver);
        }
        if (initial || (phase % 3 == 0 && (receiver == 0 || subActive))) {
            const auto prio = initial ? IcomCivScheduler::Priority::Control
                                      : IcomCivScheduler::Priority::Maintenance;
            const auto edge = cmdReadScopeEdgeNumber(address, receiver);
            const auto mode = cmdReadScopeMode(address, receiver);
            queueRead(edge, semanticKey(edge), prio);
            queueRead(mode, semanticKey(mode), prio);
        }
        if (initial || (phase % 6 == 0 && (receiver == 0 || subActive))) {
            const auto reference = buildFrameSub(address, cmd::kScope, scope::kReference,
                      std::array<std::uint8_t,1>{receiver});
            queueRead(reference, semanticKey(reference),
                      IcomCivScheduler::Priority::Maintenance, 0, {receiver});
        }
    }
    if (initial || phase % 4 == 0) {
        readMaint(buildFrameSub(address, cmd::kVfoControl, 0xd2));
    }
    if (initial || phase % 2 == 0) {
        read(buildFrame(address, cmd::kDuplex));
        read(buildFrameSub(address, cmd::kVfoControl, 0xc2));
        read(cmdReadTransmitFrequency(address));
    }
    if (initial) {
        read(buildFrameSub(address, cmd::kControl, control::kPtt));
    } else if (m_lanOutput >= 0 && phase % 12 == 0) {
        readMaint(lanOutputRead);
    }
    pollDualAntennas(now);
    const bool periodicModMenu = initial || phase % 12 == 0;
    const auto modMenuPrio = initial ? IcomCivScheduler::Priority::Control
                                     : IcomCivScheduler::Priority::Maintenance;
    if (const auto mod = currentModulationProfile()) {
        if (periodicModMenu || m_dualModInputs[0] < 0) {
            const auto frame = cmdReadSetting(address, mod->dataOffInputItem);
            queueRead(frame, semanticKey(frame), modMenuPrio);
        }
        if (periodicModMenu) {
            const auto dataFrame = cmdReadSetting(address, mod->dataInputItem);
            queueRead(dataFrame, semanticKey(dataFrame), modMenuPrio);
            const auto levelFrame = cmdReadSetting(address, mod->networkLevelItem);
            queueRead(levelFrame, semanticKey(levelFrame), modMenuPrio);
        }
    }
    const auto& dataInputItems = profileFor(*m_model).dualReceiver->dataInputItems;
    for (std::size_t i = 0; i < dataInputItems.size(); ++i) {
        if (periodicModMenu || m_dualModInputs[i + 1] < 0) {
            readMaint(cmdReadSetting(address, dataInputItems[i]));
        }
    }
    if (phase % 2 == 1) {
        const int slot = (phase / 2) % 3;
        if (slot == 0) {
            for (std::uint8_t receiver : {0, 1}) {
                if (receiver == 1 && !subActive) { continue; }
                readMaint(receiverCommand(cmdReadLevel(address, level::kAf), receiver));
                readMaint(receiverCommand(cmdReadLevel(address, level::kRf), receiver));
                readMaint(receiverCommand(cmdReadLevel(address, level::kSquelch), receiver));
            }
        } else if (slot == 1) {
            for (std::uint8_t receiver : {0, 1}) {
                if (receiver == 1 && !subActive) { continue; }
                readMaint(receiverCommand(cmdReadFunction(address, func::kAgc), receiver));
                readMaint(receiverCommand(cmdReadFunction(address, func::kPreamp), receiver));
                readMaint(receiverCommand(cmdReadAttenuator(address), receiver));
            }
        } else {
            if (!m_tuning) {
                readMaint(cmdReadLevel(address, level::kRfPower));
            }
            for (std::uint8_t sub : {tuneOffset::kFrequency, tuneOffset::kRitOnOff, tuneOffset::kXitOnOff}) {
                readMaint(cmdReadTuneOffset(address, sub));
            }
        }
    }
    pumpCiv(now);
    if (m_connected && m_lanOutputReadStartedAt && m_lanOutput < 0 && !m_lanOutputUnknownWarned
        && now - *m_lanOutputReadStartedAt >= kLanOutputReadTimeoutMs) {
        m_lanOutputUnknownWarned = true;
        const QString warning = QStringLiteral(
            "LAN AF/IF output could not be read. PC receive audio is withheld until AF is confirmed. "
            "Check the radio's LAN AF/IF Output menu and CI-V connection.");
        emit configurationWarning(warning);
    }
}

void IcomCivBackend::pollDualAntennas(qint64 now)
{
    const auto& profile = profileFor(*m_model).antennaRouting;
    if (!profile) { return; }
    const auto address = m_session->civAddress();
    const bool initial = !m_lastDualAntennaPoll.has_value();
    const bool subActive = m_receivers[1].visible || m_dualWatch.value_or(false)
        || m_dualSplit.value_or(false);
    if (initial || now - *m_lastDualAntennaPoll >= 2000) {
        m_lastDualAntennaPoll = now;
        const auto prio = initial ? IcomCivScheduler::Priority::Control
                                  : IcomCivScheduler::Priority::Maintenance;
        for (std::uint8_t receiver : {0, 1}) {
            if (receiver == 1 && !initial && !subActive && m_dualControlPollPhase % 6 != 0) {
                continue;
            }
            const auto frame = cmdReadReceiverAntenna(address, receiver);
            queueRead(frame, semanticKey(frame), prio);
        }
    }
    if (m_lastAntennaSettingsPoll && now - *m_lastAntennaSettingsPoll < 5000) { return; }
    m_lastAntennaSettingsPoll = now;
    const auto readSetting = [this, address](int item) {
        if (item < 0) { return; }
        const auto frame = cmdReadSetting(address, item);
        queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Maintenance, 0,
                  {encodeBcdByte(item / 100), encodeBcdByte(item % 100)});
    };
    for (const int item : profile->connectorItems) { readSetting(item); }
    readSetting(profile->rxConnectorItem);
}

bool IcomCivBackend::handleDualAntennaFrame(const CivFrame& frame)
{
    const auto& profile = profileFor(*m_model).antennaRouting;
    if (!profile) { return false; }

    const auto observe = [this, &frame] {
        std::vector<std::uint8_t> body{frame.cmd, frame.sub};
        body.insert(body.end(), frame.data.begin(), frame.data.end());
        traceCiv(false, body, false);
        ++m_framesObserved;
        m_lastInboundCivAtMs = nowMs();
        const bool accepted = m_civScheduler.observe(frame, m_lastInboundCivAtMs)
            != IcomCivScheduler::Observation::Stale;
        refreshAntennaReplayPermits(m_lastInboundCivAtMs);
        return accepted;
    };
    if (isReceiverAntennaCommand(frame)) {
        const auto selection = decodeReceiverAntenna(frame);
        if (!selection || frame.to != kControllerAddress || selection->port >= profile->portCount
            || (profile->ant4ReceiveOnlyOption && selection->port == 3 && selection->rxAntenna)) {
            return true;
        }
        auto& antenna = m_receivers[frame.sub].antenna;
        if (observe() && antenna != selection) {
            antenna = selection;
            publishDualAntenna(frame.sub);
        }
        pumpCiv(nowMs());
        return true;
    }

    if (frame.cmd != cmd::kSetting || !frame.hasSub || frame.sub != settingSub::kMenu
        || frame.data.size() < 2) { return false; }
    const auto matchesItem = [&frame](int item) {
        return item >= 0 && frame.data[0] == encodeBcdByte(item / 100)
            && frame.data[1] == encodeBcdByte(item % 100);
    };
    const auto connector = std::ranges::find_if(profile->connectorItems, matchesItem);
    const bool rxConnector = matchesItem(profile->rxConnectorItem);
    if (connector == profile->connectorItems.end() && !rxConnector) { return false; }

    const bool ant4 = connector == profile->connectorItems.begin() + 2;
    const int maximum = ant4 && profile->ant4ReceiveOnlyOption ? 2 : 1;
    if (frame.to != kControllerAddress || frame.data.size() != 3
        || frame.data[2] > maximum) { return true; }
    if (observe()) {
        int& mode = rxConnector ? m_rxAntennaConnectorMode
            : m_antennaConnectorModes[1 + (connector - profile->connectorItems.begin())];
        if (mode != frame.data[2]) {
            mode = frame.data[2];
            publishDualAntenna(0);
            publishDualAntenna(1);
        }
    }
    pumpCiv(nowMs());
    return true;
}

bool IcomCivBackend::rxAntennaAvailable(std::uint8_t port) const
{
    const auto& profile = *profileFor(*m_model).antennaRouting;
    if (profile.ant4ReceiveOnlyOption) {
        return port != 3 && m_antennaConnectorModes[3] == 2;
    }
    return m_rxAntennaConnectorMode == 0;
}

bool IcomCivBackend::antennaSelectionAvailable(AntennaSelection selection) const
{
    const auto& profile = *profileFor(*m_model).antennaRouting;
    return selection.port < profile.portCount
        && (selection.port == 0 || profile.connectorItems[selection.port - 1] < 0
            || m_antennaConnectorModes[selection.port] == 1)
        && (!selection.rxAntenna || rxAntennaAvailable(selection.port));
}

void IcomCivBackend::publishDualAntenna(int receiver)
{
    const auto& state = m_receivers[receiver];
    const auto& profile = profileFor(*m_model).antennaRouting;
    if (!profile || !state.visible) { return; }

    SliceDelta delta;
    QStringList ports;
    if (state.antenna) {
        for (std::uint8_t port = 0; port < profile->portCount; ++port) {
            if (antennaSelectionAvailable({port, false})) { ports.append(antennaPortName(port)); }
        }
    }
    const bool tx = m_dualSplit.has_value() && receiver == m_dualTxReceiver;
    delta.txAntennaList = tx ? ports : QStringList{};
    if (state.antenna) {
        const QString port = antennaPortName(state.antenna->port);
        delta.rxAntenna = state.antenna->rxAntenna ? QStringLiteral("RX-ANT") : port;
        delta.txAntenna = tx ? port : QString{};
        if (antennaSelectionAvailable({state.antenna->port, true})) {
            ports.append(QStringLiteral("RX-ANT"));
        }
    }
    delta.rxAntennaList = ports;
    emit sliceChanged(receiver, delta);
}

bool IcomCivBackend::antennaWritesAllowed(qint64 now) const
{
    const auto ptt = m_confirmedState.constFind(QStringLiteral("ptt"));
    return !m_keyed && !m_tuning && !m_pendingPttIntent.has_value()
        && ptt != m_confirmedState.cend() && ptt->session == m_sessionGeneration
        && ptt->accepted && !ptt->pending && !ptt->value.toBool() && now - ptt->atMs <= 2000;
}

bool IcomCivBackend::antennaReceiverAllowed(std::optional<int> requiredTxReceiver) const
{
    return !requiredTxReceiver || (m_dualSplit.has_value() && !m_dualRequestedTxReceiver
                                   && *requiredTxReceiver == m_dualTxReceiver);
}

ReceiveDispatch IcomCivBackend::requestDualAntenna(int receiver, const QString& name, bool transmit)
{
    if (receiver < 0 || receiver > 1 || !m_connected || !m_session || m_dualRestoring
        || !m_receivers[receiver].visible) { return ReceiveDispatch::Unsupported; }

    const auto selected = m_receivers[receiver].antenna;
    publishDualAntenna(receiver);
    const std::optional<int> requiredTxReceiver = transmit ? std::optional(receiver) : std::nullopt;
    if (!selected || !antennaWritesAllowed(nowMs()) || !antennaReceiverAllowed(requiredTxReceiver)) {
        return ReceiveDispatch::Unsupported;
    }

    std::optional<AntennaSelection> requested;
    if (!transmit && name == QLatin1String("RX-ANT")) {
        requested = AntennaSelection{selected->port, true};
    } else {
        const auto& profile = *profileFor(*m_model).antennaRouting;
        for (std::uint8_t port = 0; port < profile.portCount; ++port) {
            if (name == antennaPortName(port)) {
                requested = AntennaSelection{port,
                    transmit && selected->rxAntenna && rxAntennaAvailable(port)};
                break;
            }
        }
    }
    if (!requested || !antennaSelectionAvailable(*requested)) { return ReceiveDispatch::Unsupported; }
    sendUserCommand(cmdSetReceiverAntenna(m_session->civAddress(),
        static_cast<std::uint8_t>(receiver), *requested), {}, requiredTxReceiver);
    return ReceiveDispatch::Dispatched;
}

void IcomCivBackend::requestDualPassband(int receiver)
{
    ReceiverState& state = m_receivers[receiver];
    if (!m_session || !state.modeKnown || state.pendingMode || nowMs() < state.nextPassbandReadMs
        || filterWidthLimitsFor(filterMode(state.mode, state.data != 0)).maxHz == 0) {
        return;
    }
    const auto priority = state.nextPassbandReadMs == 0 ? IcomCivScheduler::Priority::Operator
                                                       : IcomCivScheduler::Priority::Maintenance;
    state.nextPassbandReadMs = nowMs() + 3000;
    const auto address = m_session->civAddress();
    for (const auto& command : {cmdReadFilterWidth(address), cmdReadLevel(address, level::kPbtInner),
                                cmdReadLevel(address, level::kPbtOuter)}) {
        const auto wire = receiverCommand(command, receiver);
        queueRead(wire, semanticKey(wire), priority);
    }
}

static bool isPassbandRegister(std::span<const std::uint8_t> data)
{
    return data.size() >= 2
        && ((data[0] == cmd::kSetting && data[1] == settingSub::kFilterWidth)
            || (data[0] == cmd::kLevel && (data[1] == level::kPbtInner || data[1] == level::kPbtOuter)));
}

void IcomCivBackend::invalidateDualPassband(int receiver)
{
    m_civScheduler.invalidateMatching([receiver](const IcomCivScheduler::Request& request) {
        const auto& wire = request.frame;
        return wire.size() >= 9 && wire[4] == 0x29 && wire[5] == receiver
            && isPassbandRegister(std::span(wire).subspan(6));
    });
}

bool IcomCivBackend::handleDualPassband(const CivFrame& frame)
{
    if (!isPassbandRegister(frame.data)) { return false; }
    if (frame.to != kControllerAddress) { return true; }
    const auto payload = std::span(frame.data).subspan(2);
    ReceiverState& state = m_receivers[frame.sub];
    const bool width = frame.data[0] == cmd::kSetting;
    if (payload.size() != (width ? 1u : 2u)
        || !std::ranges::all_of(payload, [](auto b) { return (b >> 4) <= 9 && (b & 15) <= 9; })) {
        return true;
    }
    const auto value = width ? filterWidthHzFromCode(filterMode(state.mode, state.data != 0),
                                                      decodeBcdByte(payload.front()))
                             : decodeLevel(payload);
    if (!value || (!width && *value > 255)) { return true; }
    const qint64 now = nowMs();
    const auto observation = m_civScheduler.observe(frame, now);
    ++m_framesObserved;
    m_lastInboundCivAtMs = now;
    std::vector<std::uint8_t> body{frame.cmd, frame.sub};
    body.insert(body.end(), frame.data.begin(), frame.data.end());
    traceCiv(false, body, false);
    if (observation == IcomCivScheduler::Observation::Accepted && state.modeKnown && !state.pendingMode) {
        int& current = width ? state.widthHz : (frame.data[1] == level::kPbtInner ? state.pbtInner : state.pbtOuter);
        const bool changed = current != *value;
        if (changed) {
            current = *value;
            if (width) {
                state.slotWidths[state.filter - 1] = *value;
                publishCapabilities();
            }
        }
        if (width || changed) {
            publishDualReceiver(frame.sub, width ? ModeFilterReport::WidthOnly : ModeFilterReport::Snapshot);
        }
    }
    pumpCiv(now);
    return true;
}

void IcomCivBackend::publishDualReceiver(int receiver, ModeFilterReport report)
{
    const ReceiverState& state = m_receivers[receiver];
    if (!state.visible) { return; }
    SliceDelta delta;
    delta.modeFilterReport = report;
    if (state.frequencyHz > 0) { delta.frequency = state.frequencyHz / 1e6; }
    if (state.modeKnown) {
        const std::string mode = modeToNeutral(state.mode, state.data != 0);
        delta.mode = QString::fromStdString(mode);
        delta.hardwareDataMode = static_cast<int>(state.data);
        const std::string ladder = filterMode(state.mode, state.data != 0);
        if (state.widthHz > 0) {
            const auto edges = passbandFromWidthAndPbt(passbandCentreHz(ladder, state.widthHz),
                                                       state.widthHz, state.pbtInner, state.pbtOuter);
            delta.filterLow = edges.lowHz;
            delta.filterHigh = edges.highHz;
        } else {
            const auto [low, high] = passbandForModeAndFilter(ladder, state.filter);
            delta.filterLow = low;
            delta.filterHigh = high;
        }
    }
    QStringList modes;
    for (const std::string_view mode : modeListFor(*m_model)) {
        modes.append(QString::fromUtf8(mode.data(), static_cast<int>(mode.size())));
    }
    delta.modeList = modes;
    emit sliceChanged(receiver, delta);
}

void IcomCivBackend::syncDualTransmit()
{
    const ReceiverState& tx = m_receivers[m_dualTxReceiver];
    m_frequencyHz = tx.frequencyHz;
    m_mode = tx.mode;
    m_dataMode = tx.data != 0;
    updateSessionTxLowLatencyMode();
    m_filter = tx.filter;
    m_dataOffModInput = m_dualModInputs[0];
    m_dataModInput = tx.data > 0 ? m_dualModInputs[tx.data] : -1;
    for (int receiver = 0; receiver < 2; ++receiver) {
        if (!m_receivers[receiver].visible) { continue; }
        SliceDelta delta;
        delta.txSlice = receiver == m_dualTxReceiver;
        emit sliceChanged(receiver, delta);
    }
    maybeRunAutoModInputSetup();
    checkModInput();
    refreshDpdForTxContext();
}

void IcomCivBackend::refreshDpdForTxContext()
{
    // The radio can turn DPD off by itself when the transmit frequency, mode
    // or DATA level changes. Frequency reports update the shared transmit
    // fields first, so compare against a context kept only for DPD.
    const ReceiverState& tx = m_receivers[m_dualTxReceiver];
    const DpdTxContext context{tx.frequencyHz, tx.mode, tx.data};
    if (std::exchange(m_dpdTxContext, context) == context) { return; }
    if (m_session && m_connected && !m_dualRestoring && m_model && m_model->hasTransmit
        && profileFor(*m_model).supports(IcomFeature::DigitalPredistortion)
        && m_dpdSupport == DpdSupportState::Confirmed) {
        queueRead(cmdReadDpd(m_session->civAddress()), "dpd",
                  IcomCivScheduler::Priority::Maintenance);
    }
}

void IcomCivBackend::writeDualMode(int receiver, CivMode mode, std::uint8_t data, int filter,
                                   bool completeRecall)
{
    if (!m_connected || !m_session || receiver < 0 || receiver > 1 || data > 3
        || filter < 1 || filter > 3 || (!completeRecall && !m_receivers[receiver].modeKnown)) { return; }
    invalidateDualPassband(receiver);
    if (receiver == m_dualTxReceiver) {
        m_dualCwRoute.reset();
    }
    m_receivers[receiver].pendingMode = mode;
    const std::array<std::uint8_t, 3> value{
        static_cast<std::uint8_t>(mode), data, static_cast<std::uint8_t>(filter)};
    sendUserCommand(buildFrameSub(m_session->civAddress(), 0x26,
                                  static_cast<std::uint8_t>(receiver), value));
}

void IcomCivBackend::setActiveSlice(int receiver)
{
    if (!hasDualReceivers() || receiver < 0 || receiver > 1 || !m_receivers[receiver].visible) { return; }
    const bool changed = m_dualFocus != receiver;
    m_dualFocus = receiver;
    if (changed) { publishCapabilities(); }
    for (int index = 0; index < 2; ++index) {
        if (!m_receivers[index].visible) { continue; }
        SliceDelta delta;
        delta.active = index == receiver;
        emit sliceChanged(index, delta);
    }
}

bool IcomCivBackend::handleDualReceiverFrame(const CivFrame& frame)
{
    if (handleDualAntennaFrame(frame)) { return true; }
    if (frame.hasSub && ((frame.cmd == cmd::kSetting && frame.sub == settingSub::kFilterWidth)
        || (frame.cmd == cmd::kLevel && (frame.sub == level::kPbtInner || frame.sub == level::kPbtOuter)))) {
        return true;
    }
    const bool waveform = frame.cmd == cmd::kScope && frame.hasSub && frame.sub == 0;
    if (waveform) {
        if (frame.data.empty() || frame.data[0] > 1) { return true; }
        const int receiver = frame.data[0];
        ReceiverState& state = m_receivers[receiver];
        const auto sweep = state.scope.feed(frame);
        warnScopeRejection(state.scope);
        if (!sweep || sweep->bandwidthHz() <= 0) { return true; }
        const qint64 sweepNow = nowMs();
        if (state.blankSweepUntilMs > 0 && sweepNow < state.blankSweepUntilMs
            && !sweep->outOfRange && !sweep->raw.empty()
            && std::ranges::all_of(sweep->raw, [](std::uint8_t v) { return v == 0; })) {
            state.blankSweepUntilMs = 0;
            return true;
        }
        ++state.scopeFrames;
        state.lastScopeAtMs = sweepNow;
        if (state.scopeMode != sweep->mode) { state.edgesOnWire.clear(); }
        noteSweepOnWire(state.edgesOnWire, sweep->startHz, sweep->endHz, 0, sweepNow);
        if (state.windowTarget) {
            const auto target = *state.windowTarget;
            // A matching sweep can predate a different write, queued or on the
            // wire, that can still move the radio after it.
            const auto written = m_dualWrittenPresets.find({state.windowRange, state.borrowedSlot});
            const bool otherWrite = written != m_dualWrittenPresets.end()
                && (written->second.lowerHz != target.lowerHz || written->second.upperHz != target.upperHz);
            const bool matched = !otherWrite && !earlierWriteOnWire(state.edgesOnWire, target)
                && sweep->startHz == static_cast<std::int64_t>(target.lowerHz)
                && sweep->endHz == static_cast<std::int64_t>(target.upperHz);
            if (!matched && nowMs() < state.windowHoldUntilMs) { return true; }
            if (matched || nowMs() >= state.windowHoldUntilMs) { state.windowTarget.reset(); }
        }
        state.centerHz = sweep->centreHz();
        state.spanHz = sweep->bandwidthHz() / 2;
        const bool modeChanged = state.scopeFrames == 1 || state.scopeMode != sweep->mode;
        state.scopeMode = sweep->mode;
        initialiseDualScopeMode(receiver, state.scopeMode);
        if (modeChanged && state.visible) {
            emit panZoomPlacementChanged(QString::number(receiver), state.scopeMode == ScopeMode::Centre
                ? PanZoomPlacement::FitAroundCenter : PanZoomPlacement::CenterAllocation);
            emit panViewHoldChanged(QString::number(receiver), scopeModeHoldsView(state.scopeMode));
            emit panScopeModeChanged(QString::number(receiver), sweep->mode == ScopeMode::Centre ? 0
                : sweep->mode == ScopeMode::ScrollF ? 1 : sweep->mode == ScopeMode::Fixed ? 2 : -1);
        }
        settleDualPanLifecycle();
        if (!state.visible) { return true; }
        // The deferred center request owns the displayed geometry until it runs.
        if (state.pendingCenterHz && state.scopeMode != ScopeMode::Centre) { return true; }
        const std::vector<float> bins = toDbm(*sweep, state.scope.geometry(), state.calibration);
        emit panCenterBandwidthChanged(QString::number(receiver), sweep->centreHz() / 1e6,
                                       sweep->bandwidthHz() / 1e6);
        emit spectrumFrameReady(receiver, QByteArray(reinterpret_cast<const char*>(bins.data()),
            static_cast<qsizetype>(bins.size() * sizeof(float))));
        return true;
    }
    if (frame.cmd == cmd::kScope && frame.hasSub && frame.sub == scope::kFixedEdge) {
        return handleDualScopePreset(frame);
    }
    const bool frequency = frame.cmd == 0x25;
    const bool mode = frame.cmd == 0x26;
    const bool split = frame.cmd == cmd::kDuplex;
    const bool txFrequency = frame.cmd == cmd::kControl && frame.hasSub && frame.sub == control::kReadTxFreq;
    const bool scopeState = frame.cmd == cmd::kScope;
    const bool dualWatch = frame.cmd == cmd::kVfoControl && frame.hasSub && frame.sub == 0xc2;
    const bool selectedBand = frame.cmd == cmd::kVfoControl && frame.hasSub && frame.sub == 0xd2;
    if (frame.cmd == 0x29) {
        if (!frame.hasSub || frame.sub > 1 || frame.data.size() < 2) { return true; }
        if (handleDualPassband(frame)) { return true; }
        if (frame.sub != 0) {
            const qint64 now = nowMs();
            const auto observation = m_civScheduler.observe(frame, now);
            ++m_framesObserved;
            m_lastInboundCivAtMs = now;
            if (observation == IcomCivScheduler::Observation::Stale) {
                pumpCiv(now);
                return true;
            }
            const auto inner = parseFrame(buildFrame(frame.from, frame.data.front(),
                std::span<const std::uint8_t>(frame.data).subspan(1)));
            if (!inner) {
                pumpCiv(now);
                return true;
            }
            ReceiverState& sub = m_receivers[1];
            const QString subPan = QStringLiteral("1");
            switch (inner->cmd) {
            case cmd::kLevel: {
                if (!inner->hasSub) { break; }
                const auto raw = decodeLevel(inner->data);
                if (!raw) { break; }
                const int pct = levelRawToPercent(*raw);
                switch (inner->sub) {
                case level::kAf: {
                    sub.afGainPercent = pct;
                    SliceDelta d;
                    d.audioGain = pct;
                    emit sliceChanged(1, d);
                    break;
                }
                case level::kRf:
                    sub.rfGainPercent = pct;
                    emit panRfGainChanged(subPan, pct);
                    break;
                case level::kSquelch: {
                    sub.squelchPercent = pct;
                    if (*raw > 0) { sub.squelchOnAtZero = false; }
                    sub.squelchOn = *raw > 0 || sub.squelchOnAtZero;
                    SliceDelta d;
                    d.squelchOn = sub.squelchOn;
                    if (sub.squelchOn) { d.squelchLevel = pct; }
                    emit sliceChanged(1, d);
                    break;
                }
                case level::kNrLevel: {
                    const int nrPct = nrRawToPercent(*raw);
                    sub.nrLevelPercent = nrPct;
                    SliceDelta d;
                    d.nrLevel = nrPct;
                    emit sliceChanged(1, d);
                    break;
                }
                case level::kNbLevel: {
                    sub.nbLevelPercent = pct;
                    SliceDelta d;
                    d.nbLevel = pct;
                    emit sliceChanged(1, d);
                    break;
                }
                case level::kNotchPos: {
                    sub.notchPosPercent = pct;
                    SliceDelta d;
                    d.mnLevel = pct;
                    emit sliceChanged(1, d);
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case cmd::kFunction: {
                if (!inner->hasSub || inner->data.empty()) { break; }
                const int v = inner->data[0];
                switch (inner->sub) {
                case func::kPreamp:
                    sub.preampStep = std::clamp(v, 0, 2);
                    emit panPreampChanged(subPan, sub.preampStep);
                    break;
                case func::kAgc:
                    if (inner->data.size() == 1 && v >= 1 && v <= 3) {
                        SliceDelta d;
                        d.agcMode = v == 1 ? QStringLiteral("fast")
                                  : v == 3 ? QStringLiteral("slow")
                                           : QStringLiteral("med");
                        sub.agcMode = *d.agcMode;
                        emit sliceChanged(1, d);
                    }
                    break;
                case func::kNoiseBlanker: {
                    sub.nbEnableConfirmed = v ? 1 : 0;
                    SliceDelta d;
                    d.nb = (v != 0);
                    emit sliceChanged(1, d);
                    break;
                }
                case func::kNoiseReduce: {
                    sub.nrEnableConfirmed = v ? 1 : 0;
                    SliceDelta d;
                    d.nr = (v != 0);
                    emit sliceChanged(1, d);
                    break;
                }
                case func::kAutoNotch: {
                    sub.anfEnableConfirmed = v ? 1 : 0;
                    SliceDelta d;
                    d.anf = (v != 0);
                    emit sliceChanged(1, d);
                    break;
                }
                case func::kManualNotch: {
                    sub.mnEnableConfirmed = v ? 1 : 0;
                    SliceDelta d;
                    d.mn = (v != 0);
                    emit sliceChanged(1, d);
                    break;
                }
                case func::kRepeaterTone:
                case func::kToneSquelch: {
                    if (inner->sub == func::kRepeaterTone) {
                        sub.repeaterToneOn = v != 0;
                    } else {
                        sub.repeaterTsqlOn = v != 0;
                    }
                    SliceDelta d;
                    if (sub.repeaterTsqlOn.value_or(false)) {
                        d.fmToneMode = sub.basicTsqlRequestedMode == QLatin1String("ctcss_rx")
                            ? QStringLiteral("ctcss_rx") : QStringLiteral("ctcss_txrx");
                    } else if (sub.repeaterToneOn.value_or(false)) {
                        d.fmToneMode = QStringLiteral("ctcss_tx");
                    } else {
                        d.fmToneMode = QStringLiteral("off");
                    }
                    emit sliceChanged(1, d);
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case cmd::kAttenuator: {
                if (inner->data.empty()) { break; }
                const int db = decodeBcdByte(inner->data[0]);
                const auto steps = attenStepsFor(*m_model, sub.frequencyHz);
                int reported = db > 0 ? 1 : 0;
                for (std::size_t i = 0; i < steps.size(); ++i) {
                    if (steps[i].db == db) {
                        reported = static_cast<int>(i);
                        break;
                    }
                }
                sub.attenStep = reported;
                emit panAttenuatorChanged(subPan, reported);
                break;
            }
            case cmd::kTone: {
                if (!inner->hasSub) { break; }
                if (inner->sub == repeaterTone::kTxCtcss) {
                    if (const auto hz = decodeRepeaterToneHz(inner->data)) {
                        sub.repeaterToneHz = *hz;
                        SliceDelta d;
                        d.fmToneValue = *hz;
                        emit sliceChanged(1, d);
                    }
                } else if (inner->sub == repeaterTone::kRxCtcss) {
                    if (const auto reg = decodeRepeaterToneRegister(inner->data);
                        reg && !reg->txReverse && !reg->rxReverse && reg->value <= 2999) {
                        sub.repeaterRxToneHz = static_cast<double>(reg->value) / 10.0;
                        SliceDelta d;
                        d.fmToneRxValue = sub.repeaterRxToneHz;
                        emit sliceChanged(1, d);
                    }
                }
                break;
            }
            default:
                break;
            }
            pumpCiv(now);
            return true;
        }
        return false;
    }
    if (!frequency && !mode && !split && !scopeState && !dualWatch && !selectedBand && !txFrequency) { return false; }
    if (txFrequency && (frame.data.size() != kFreqBytes || !decodeFreq(frame.data))) { return true; }
    if ((frequency || mode) && (!frame.hasSub || frame.sub > 1)) { return true; }
    if (frequency && (frame.data.size() != kFreqBytes || !decodeFreq(frame.data))) { return true; }
    if (mode && (frame.data.size() != 3 || frame.data[1] > 3
        || frame.data[2] < 1 || frame.data[2] > 3
        || modeToNeutral(static_cast<CivMode>(frame.data[0]), frame.data[1] != 0).empty())) { return true; }
    if (split && (frame.data.size() != 1 || frame.data[0] > 1)) { return true; }
    if (dualWatch && (frame.data.size() != 1 || frame.data[0] > 1)) { return true; }
    if (selectedBand && (frame.data.size() != 1 || frame.data[0] > 1)) { return true; }
    if (scopeState && (!frame.hasSub || frame.sub == 0x10 || frame.sub == 0x11 || frame.sub == 0x13)) { return false; }
    if (scopeState && (frame.data.size() < 2 || frame.data[0] > 1)) { return true; }
    const qint64 now = nowMs();
    std::vector<std::uint8_t> body{frame.cmd};
    if (frame.hasSub) { body.push_back(frame.sub); }
    body.insert(body.end(), frame.data.begin(), frame.data.end());
    traceCiv(false, body, false);
    const std::uint64_t lateRepliesBefore = m_civScheduler.stats().lateReplies;
    const auto observation = m_civScheduler.observe(frame, now);
    // A late match identifies the read. Only the expected slot value confirms restoration.
    const bool matchedRestoreRead = observation == IcomCivScheduler::Observation::Accepted
        || (observation == IcomCivScheduler::Observation::Unmatched
            && m_civScheduler.stats().lateReplies > lateRepliesBefore);
    ++m_framesObserved;
    m_lastInboundCivAtMs = now;
    if (observation == IcomCivScheduler::Observation::Stale) { return true; }
    if (frequency) {
        const int rx = frame.sub;
        ReceiverState& state = m_receivers[rx];
        const std::uint64_t reported = *decodeFreq(frame.data);
        const std::uint64_t previousHz = state.frequencyHz;

        std::optional<std::uint64_t> matchedTransceiveGen;
        if (m_dualTransceiveLastFreqAtMs
            && now - *m_dualTransceiveLastFreqAtMs <= kDualTransceiveLockExpiryMs) {
            for (auto it = m_dualRecentTransceiveFreqs.rbegin();
                 it != m_dualRecentTransceiveFreqs.rend(); ++it) {
                if (it->frequencyHz == reported) {
                    matchedTransceiveGen = it->gen;
                    break;
                }
            }
        }

        const bool staleDuringLockedBurst = m_dualTransceiveReceiver == rx
            && state.lastTransceiveAppliedGen > state.freqReadDispatchedGen
            && matchedTransceiveGen.has_value()
            && *matchedTransceiveGen <= state.lastTransceiveAppliedGen
            && reported != state.frequencyHz;

        if (staleDuringLockedBurst) {
            if (rx == 0) { noteControlSeen(cmd::kReadFreq, 0, false); }
            state.commandedFrequencyHz.reset();
        } else {
            const bool changed = previousHz != 0 && reported != previousHz;
            applyDualReceiverFrequency(rx, reported, /*fromAddressedReadback=*/true);

            if (m_dualTransceiveReceiver == rx && !matchedTransceiveGen
                && m_dualTransceiveLastFreqAtMs
                && now - *m_dualTransceiveLastFreqAtMs <= kDualTransceiveLockExpiryMs
                && state.lastTransceiveAppliedGen > 0) {
                m_dualTransceiveReceiver.reset();
            } else if (changed && m_dualTransceiveProbeEpoch > 0
                       && m_dualTransceiveLastFreqAtMs
                       && now - *m_dualTransceiveLastFreqAtMs <= kDualTransceiveLockExpiryMs) {
                state.lastProbeChangedEpoch = m_dualTransceiveProbeEpoch;
                const ReceiverState& other = m_receivers[1 - rx];
                if (other.lastProbeChangedEpoch == m_dualTransceiveProbeEpoch) {
                    m_dualTrackingDetectedUntilMs = now + kDualTrackingHoldMs;
                    m_dualTransceiveReceiver.reset();
                } else if (matchedTransceiveGen
                           && (!m_dualTrackingDetectedUntilMs
                               || now >= *m_dualTrackingDetectedUntilMs)) {
                    m_dualTransceiveReceiver = rx;
                    if (!m_dualRecentTransceiveFreqs.empty()) {
                        const auto& latest = m_dualRecentTransceiveFreqs.back();
                        if (latest.gen > *matchedTransceiveGen
                            && latest.gen > state.freqReadDispatchedGen
                            && latest.frequencyHz != reported) {
                            const auto absDiff = [](std::uint64_t a, std::uint64_t b) {
                                return a > b ? a - b : b - a;
                            };
                            const std::uint64_t distRx = absDiff(latest.frequencyHz, reported);
                            const std::uint64_t distOther = other.frequencyHz != 0
                                ? absDiff(latest.frequencyHz, other.frequencyHz)
                                : std::numeric_limits<std::uint64_t>::max();
                            if (distRx <= kDualTransceiveMaxStepHz && distRx < distOther) {
                                state.lastTransceiveAppliedGen = latest.gen;
                                applyDualReceiverFrequency(rx, latest.frequencyHz,
                                                           /*fromAddressedReadback=*/false);
                            }
                        }
                    }
                }
            }
        }
    } else if (mode) {
        if (frame.sub == 0) { noteControlSeen(cmd::kVfoMode, vfoMode::kSelected, true); }
        ReceiverState& state = m_receivers[frame.sub];
        const bool modeChanged = !state.modeKnown || state.mode != static_cast<CivMode>(frame.data[0])
            || state.data != frame.data[1];
        const bool contextChanged = modeChanged || state.filter != frame.data[2] || state.pendingMode;
        if (frame.sub == m_dualTxReceiver && modeChanged) {
            m_dualCwRoute.reset();
        }
        state.pendingMode.reset();
        if (contextChanged) {
            invalidateDualPassband(frame.sub);
            if (modeChanged) { state.slotWidths = {}; }
            state.widthHz = state.slotWidths[frame.data[2] - 1];
            state.pbtInner = state.pbtOuter = kPbtCentreCode;
            state.nextPassbandReadMs = 0;
        }
        state.mode = static_cast<CivMode>(frame.data[0]);
        state.data = frame.data[1];
        state.filter = frame.data[2];
        state.modeKnown = true;
        if (contextChanged) {
            requestDualPassband(frame.sub);
            publishCapabilities();
        }
        if (frame.sub == m_dualTxReceiver) {
            confirmState(QStringLiteral("mode"), QStringLiteral("%1/%2/%3")
                .arg(frame.data[0]).arg(state.data).arg(state.filter));
        }
        publishDualReceiver(frame.sub, ModeFilterReport::ModeOnly);
    } else if (scopeState && frame.sub == scope::kReference && frame.data.size() == 4) {
        const auto magnitude = std::span<const std::uint8_t>(frame.data).subspan(1,2);
        if ((magnitude[0] >> 4) <= 9 && (magnitude[0] & 15) <= 9
            && (magnitude[1] >> 4) <= 9 && (magnitude[1] & 15) == 0 && frame.data[3] <= 1) {
            const double value = (decodeBcdByte(magnitude[0]) + decodeBcdByte(magnitude[1]) / 100.0)
                * (frame.data[3] == 0 ? 1 : -1);
            const auto& profile = *profileFor(*m_model).dualReceiver;
            if (value >= profile.referenceMinDb && value <= profile.referenceMaxDb) {
                m_receivers[frame.data[0]].calibration.referenceDb = value;
                publishScopeDbmRange();
            }
        }
    } else if (scopeState && frame.sub == scope::kEdgeNumber && frame.data.size() == 2
               && frame.data[1] >= 1 && frame.data[1] <= 4) {
        m_receivers[frame.data[0]].edgeSlot = frame.data[1];
        if (m_dualRestoring && m_dualRestoreSlots[frame.data[0]] == frame.data[1]
            && matchedRestoreRead) { m_dualRestoreSlots[frame.data[0]] = 0; }
        for (int receiver = 0; receiver < 2; ++receiver) { flushDualScopeWindow(receiver); }
    } else if (scopeState && frame.sub == scope::kMode && frame.data.size() == 2 && frame.data[1] <= 3) {
        auto& state = m_receivers[frame.data[0]];
        if (state.scopeMode != static_cast<ScopeMode>(frame.data[1])) { state.edgesOnWire.clear(); }
        state.scopeMode = static_cast<ScopeMode>(frame.data[1]);
        initialiseDualScopeMode(frame.data[0], state.scopeMode);
        if (state.visible) {
            emit panZoomPlacementChanged(QString::number(frame.data[0]), state.scopeMode == ScopeMode::Centre
                ? PanZoomPlacement::FitAroundCenter : PanZoomPlacement::CenterAllocation);
            emit panViewHoldChanged(QString::number(frame.data[0]), scopeModeHoldsView(state.scopeMode));
            emit panScopeModeChanged(QString::number(frame.data[0]), frame.data[1] == 0 ? 0 : frame.data[1] == 3 ? 1 : frame.data[1] == 1 ? 2 : -1);
        }
    } else if (dualWatch) {
        if (m_dualWatch == true && frame.data[0] == 0 && !m_dualPanClosing) { m_dualWatchOwned = false; }
        m_dualWatch = frame.data[0] != 0;
    } else if (selectedBand) {
        const int selected = frame.data[0];
        if (m_dualSelectedReceiver != selected) {
            m_dualSelectedReceiver = selected;
            if (m_dualTransceiveReceiver && *m_dualTransceiveReceiver != selected) {
                m_dualTransceiveReceiver.reset();
            }
            m_lastDualTransceiveFreqPollMs.reset();
            ++m_dualTransceiveProbeEpoch;
        }
    } else if (split) {
        const bool splitChanged = m_dualSplit != (frame.data[0] != 0);
        const int receiver = frame.data[0];
        m_dualSplit = receiver != 0;
        m_dualTxReceiver = receiver;
        if (m_dualRequestedTxReceiver == receiver) { m_dualRequestedTxReceiver.reset(); }
        refreshAntennaReplayPermits(now);
        if (splitChanged) {
            m_dualCwRoute.reset();
            publishDualAntenna(0);
            publishDualAntenna(1);
        }
    } else if (txFrequency) {
        noteControlSeen(cmd::kControl, control::kReadTxFreq, true);
        m_dualTxFrequencyHz = decodeFreq(frame.data);
        TransmitDelta delta;
        delta.transmitFreq = *m_dualTxFrequencyHz / 1e6;
        emit transmitChanged(delta);
    }
    settleDualPanLifecycle();
    syncDualTransmit();
    pumpCiv(now);
    return true;
}

void IcomCivBackend::onDualAudio(const std::vector<float>& interleaved)
{
    if (!m_connected || m_dualRestoring || m_modRestoring || interleaved.empty() || interleaved.size() % 2 != 0
        || interleaved.size() > static_cast<std::size_t>(PcmFrame::kMaxFrames) * 2
        || m_lanOutput != 0 || !m_dualInitialized
        || !std::ranges::all_of(interleaved, [](float v) { return std::isfinite(v); })) { return; }
    const std::size_t frames = interleaved.size() / 2;
    std::array<QByteArray, 2> streams;
    for (int receiver = 0; receiver < 2; ++receiver) {
        if (!m_receivers[receiver].audio) { return; }
        std::vector<float> mono(frames);
        double sumSquares = 0;
        for (std::size_t i = 0; i < frames; ++i) {
            mono[i] = interleaved[i * 2 + receiver];
            sumSquares += static_cast<double>(mono[i]) * mono[i];
        }
        m_receivers[receiver].audioFrames += frames;
        m_receivers[receiver].audioRms = std::sqrt(sumSquares / frames);
        streams[receiver] = m_receivers[receiver].audio->processMonoToStereo(mono.data(), static_cast<int>(frames));
    }
    if (streams[0].isEmpty() || streams[0].size() != streams[1].size()) { return; }
    for (int receiver = 0; receiver < 2; ++receiver) {
        if (m_receivers[receiver].visible) { publishLegacySliceAudio(receiver, streams[receiver]); }
    }
    QByteArray mixed(streams[0].size(), Qt::Uninitialized);
    const float* main = reinterpret_cast<const float*>(streams[0].constData());
    const float* sub = reinterpret_cast<const float*>(streams[1].constData());
    float* out = reinterpret_cast<float*>(mixed.data());
    std::array<std::array<double,2>,2> weights{};
    std::array<double,2> gains{};
    for (int receiver = 0; receiver < 2; ++receiver) {
        const ReceiverState& state = m_receivers[receiver];
        const double balance = state.monitorPan / 100.0;
        weights[receiver] = {std::min(1.0, 2.0 * (1.0 - balance)), std::min(1.0, 2.0 * balance)};
        gains[receiver] = state.monitorMute || !state.visible ? 0.0 : 1.0;
        if (!state.visible) { weights[receiver] = {0.0, 0.0}; }
    }
    for (qsizetype i = 0; i < mixed.size() / static_cast<qsizetype>(sizeof(float)); ++i) {
        const int channel = i % 2;
        const double divisor = std::max(1.0, weights[0][channel] + weights[1][channel]);
        out[i] = static_cast<float>((main[i] * gains[0] * weights[0][channel]
                                 + sub[i] * gains[1] * weights[1][channel]) / divisor);
    }
    if (!shouldMuteTxSpeaker(nowMs())) {
        publishLegacyAudio(mixed);
    }
}

void IcomCivBackend::publishDualReceiverControls(int receiver)
{
    const auto& state = m_receivers[receiver];
    if (!state.visible) { return; }
    const QString id = QString::number(receiver);
    emit panRfGainInfoChanged(id, 0, 100, 1, QStringLiteral("%"));
    const auto preampLabels = preampLabelsFor(*m_model, state.frequencyHz);
    if (!preampLabels.empty()) {
        QStringList labels;
        for (const std::string_view label : preampLabels) {
            labels << QString::fromUtf8(label.data(), static_cast<int>(label.size()));
        }
        emit panPreampInfoChanged(id, labels);
    }
    const auto attenSteps = attenStepsFor(*m_model, state.frequencyHz);
    if (!attenSteps.empty()) {
        QStringList labels;
        for (const auto& step : attenSteps) {
            labels << QString::fromUtf8(step.label.data(), static_cast<int>(step.label.size()));
        }
        emit panAttenuatorInfoChanged(id, labels);
    }
}

void IcomCivBackend::publishDualPan(int receiver)
{
    const auto& state = m_receivers[receiver];
    if (!state.visible) { return; }
    const QString id = QString::number(receiver);
    emit panCenterBandwidthChanged(id, state.centerHz / 1e6, state.spanHz * 2.0 / 1e6);
    emit panScopeModesChanged(id, {QStringLiteral("Center"), QStringLiteral("Scroll-F"), QStringLiteral("Fixed")});
    emit panScopeModeChanged(id, state.scopeMode == ScopeMode::Centre ? 0 : state.scopeMode == ScopeMode::ScrollF ? 1 : 2);
    emit panZoomPlacementChanged(id, state.scopeFrames == 0 ? PanZoomPlacement::Unknown
        : state.scopeMode == ScopeMode::Centre ? PanZoomPlacement::FitAroundCenter
                                              : PanZoomPlacement::CenterAllocation);
    emit panViewHoldChanged(id, state.scopeFrames > 0 && scopeModeHoldsView(state.scopeMode));
    emit panRangeChanged(id, state.calibration.floorDbm, state.calibration.floorDbm + state.calibration.spanDb);
    emit panBandwidthLimitsChanged(id, 0.005, 1.0);
    publishDualReceiverControls(receiver);
    SliceDelta delta;
    delta.inUse = true;
    delta.panId = id;
    delta.active = receiver == m_dualFocus;
    delta.txSlice = receiver == m_dualTxReceiver;
    if (state.afGainPercent) {
        delta.audioGain = *state.afGainPercent;
    }
    delta.audioPan = state.monitorPan;
    delta.audioMute = state.monitorMute;
    emit sliceChanged(receiver, delta);
    publishDualReceiver(receiver);
    publishDualAntenna(receiver);
}

bool IcomCivBackend::createPanadapter()
{
    if (!hasDualReceivers() || !m_session || !m_connected || m_keyed || !m_dualInitialized
        || m_receivers[1].visible || m_dualPanOpening || m_dualPanClosing) { return false; }
    m_dualPanOpening = true;
    m_dualPanWatchRequested = false;
    const auto paneEpoch = ++m_dualPaneEpoch;
    if (!m_dualPanHasOpened) {
        sendUserCommand(cmdScopeMode(m_session->civAddress(), 3, 1));
        m_receivers[1].viewInitialized = true;
    }
    sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kScope, 0x13,
                                 std::array<std::uint8_t,1>{1}));
    const auto watchRead = buildFrameSub(m_session->civAddress(), cmd::kVfoControl, 0xc2);
    queueRead(watchRead, semanticKey(watchRead), IcomCivScheduler::Priority::Operator);
    settleDualPanLifecycle();
    const auto generation = m_sessionGeneration;
    QTimer::singleShot(10000, this, [this, generation, paneEpoch] {
        if (generation != m_sessionGeneration || paneEpoch != m_dualPaneEpoch || !m_dualPanOpening) { return; }
        m_dualPanOpening = false;
        if (m_dualWatchOwned) {
            sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kVfoControl, 0xc2,
                                         std::array<std::uint8_t,1>{0}));
            m_dualWatchOwned = false;
        }
        emit configurationWarning(QStringLiteral("SUB did not confirm Dualwatch and scope mode; the second pan was not opened."));
    });
    return true;
}

void IcomCivBackend::settleDualPanLifecycle()
{
    if (!m_session || !m_connected) { return; }
    if (m_dualPanOpening && m_dualWatch) {
        if (!*m_dualWatch) {
            if (!m_dualPanWatchRequested) {
                m_dualPanWatchRequested = true;
                m_dualWatchOwned = true;
                sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kVfoControl, 0xc2,
                                             std::array<std::uint8_t,1>{1}));
            }
        } else if (m_dualPanHasOpened || m_receivers[1].scopeMode == ScopeMode::ScrollF) {
            m_dualPanOpening = false;
            m_dualPanHasOpened = true;
            m_receivers[1].visible = true;
            m_receivers[0].monitorPan = m_dualMainMonitorPan;
            SliceDelta main;
            main.audioPan = m_receivers[0].monitorPan;
            emit sliceChanged(0, main);
            publishDualPan(1);
            const std::uint8_t address = m_session->civAddress();
            for (const auto& frame : {buildFrameSub(address, 0x25, 1),
                                      buildFrameSub(address, 0x26, 1)}) {
                queueRead(frame, semanticKey(frame), IcomCivScheduler::Priority::Control);
            }
        }
    }
    if (m_dualPanClosing && m_dualWatch == false) {
        m_dualPanClosing = false;
        m_dualWatchOwned = false;
        m_receivers[1].visible = false;
        m_dualMainMonitorPan = m_receivers[0].monitorPan;
        m_receivers[0].monitorPan = 50;
        setActiveSlice(0);
        emit sliceRemoved(1);
        emit panRemoved(QStringLiteral("1"));
        SliceDelta main;
        main.audioPan = 50;
        emit sliceChanged(0, main);
    }
}

bool IcomCivBackend::removePanadapter(const QString& id)
{
    if (!hasDualReceivers() || id != QLatin1String("1") || !m_session || !m_connected || m_keyed
        || !m_receivers[1].visible || m_dualPanOpening || m_dualPanClosing) { return false; }
    const auto paneEpoch = ++m_dualPaneEpoch;
    auto& sub = m_receivers[1];
    sub.windowTarget.reset();
    sub.pendingCenterHz.reset();
    sub.windowFlushScheduled = false;
    ++sub.windowEpoch;
    if (m_dualWatchOwned && m_dualWatch == true) {
        m_dualPanClosing = true;
        sendUserCommand(buildFrameSub(m_session->civAddress(), cmd::kVfoControl, 0xc2,
                                     std::array<std::uint8_t,1>{0}));
        const auto generation = m_sessionGeneration;
        QTimer::singleShot(10000, this, [this, generation, paneEpoch] {
            if (generation != m_sessionGeneration || paneEpoch != m_dualPaneEpoch || !m_dualPanClosing) { return; }
            m_dualPanClosing = false;
            emit configurationWarning(QStringLiteral("Dualwatch did not confirm off; SUB remains open."));
        });
    } else {
        m_dualWatchOwned = false;
        m_receivers[1].visible = false;
        m_dualMainMonitorPan = m_receivers[0].monitorPan;
        m_receivers[0].monitorPan = 50;
        setActiveSlice(0);
        emit sliceRemoved(1);
        emit panRemoved(QStringLiteral("1"));
        SliceDelta main;
        main.audioPan = 50;
        emit sliceChanged(0, main);
    }
    return true;
}

bool IcomCivBackend::removeSlice(int receiver)
{
    return receiver == 1 && removePanadapter(QStringLiteral("1"));
}

void IcomCivBackend::requestDualScopeWindow(int receiver, double centerHz, double widthHz)
{
    if (!m_session || !m_connected || m_dualRestoring || m_keyed || receiver < 0 || receiver > 1
        || !std::isfinite(centerHz) || !std::isfinite(widthHz) || widthHz <= 0) { return; }
    auto& state = m_receivers[receiver];
    if (!state.visible || (receiver == 1 && m_dualPanClosing)
        || !state.frequencyHz || state.scopeMode == ScopeMode::Centre) { return; }
    const auto vfoHz = state.commandedFrequencyHz.value_or(state.frequencyHz);
    const auto range = scopeEdgeRangeFor(scopeEdgeRanges(), vfoHz);
    if (!range || range->number > 12) { return; }
    const double width = std::clamp(widthHz, 5000.0, 1e6);
    if (state.scopeMode == ScopeMode::ScrollF) {
        centerHz = scopeCentreHoldingVfo(centerHz, width, vfoHz,
            std::max(width * kScopeDragVfoMarginFraction, kScopeDragVfoMarginMinHz));
    }
    state.windowTarget = clampScopeEdgeWindow(*range, centerHz, width);
    state.windowRange = range->number;
    state.windowHoldUntilMs = nowMs() + 5000;
    if (!state.windowFlushScheduled) {
        state.windowFlushScheduled = true;
        const auto windowEpoch = ++state.windowEpoch;
        const int wait = static_cast<int>(std::max<qint64>(0,
            kScopeEdgeWriteIntervalMs - (nowMs() - state.lastWindowWriteMs)));
        const auto generation = m_sessionGeneration;
        QTimer::singleShot(wait, this, [this, receiver, generation, windowEpoch] {
            if (generation != m_sessionGeneration || windowEpoch != m_receivers[receiver].windowEpoch) { return; }
            m_receivers[receiver].windowFlushScheduled = false;
            flushDualScopeWindow(receiver);
        });
    }
}

void IcomCivBackend::flushDualScopeWindow(int receiver)
{
    auto& state = m_receivers[receiver];
    const auto& other = m_receivers[1 - receiver];
    if (!state.windowTarget || !m_session || !m_connected || m_keyed || !state.visible
        || m_dualRestoring || state.windowFlushScheduled || state.commandedFrequencyHz) { return; }
    const auto address = m_session->civAddress();
    if (!state.edgeSlot || !other.edgeSlot) {
        for (std::uint8_t index : {0, 1}) {
            const auto read = cmdReadScopeEdgeNumber(address, index);
            queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Operator);
        }
        pumpCiv(nowMs());
        return;
    }
    if (!state.borrowedSlot) {
        for (int slot : {4, 3, 2, 1}) {
            if (slot != other.edgeSlot && slot != other.borrowedSlot) {
                state.borrowedSlot = slot;
                break;
            }
        }
    }
    if (!state.borrowedSlot || state.borrowedSlot == other.edgeSlot) { return; }
    const ScopePresetKey key{state.windowRange, state.borrowedSlot};
    const auto target = *state.windowTarget;
    const auto write = cmdScopeFixedEdge(address, key.first, key.second, target.lowerHz, target.upperHz);
    const auto read = buildFrameSub(address, cmd::kScope, scope::kFixedEdge,
                                   std::array<std::uint8_t,2>{encodeBcdByte(key.first), encodeBcdByte(key.second)});
    if (!m_dualSavedPresets.contains(key)) {
        m_dualPresetReads.insert(key);
        queueRead(read, semanticKey(read), IcomCivScheduler::Priority::Operator);
        pumpCiv(nowMs());
        return;
    }
    if (const auto last = m_dualWrittenPresets.find(key); last != m_dualWrittenPresets.end()
        && last->second.lowerHz == target.lowerHz && last->second.upperHz == target.upperHz) { return; }
    if (!state.originalSlot) { state.originalSlot = state.edgeSlot; }
    m_dualWrittenPresets[key] = target;
    state.lastWindowWriteMs = nowMs();
    state.windowHoldUntilMs = nowMs() + 5000;
    sendUserCommand(write);
    if (state.edgeSlot != state.borrowedSlot) {
        sendUserCommand(cmdScopeEdgeNumber(address, state.borrowedSlot, static_cast<std::uint8_t>(receiver)));
    }
}

bool IcomCivBackend::handleDualScopePreset(const CivFrame& frame)
{
    if (frame.data.size() != 12) { return true; }
    if ((frame.data[0] >> 4) > 9 || (frame.data[0] & 15) > 9) { return true; }
    const int range = decodeBcdByte(frame.data[0]);
    const int slot = frame.data[1];
    const auto low = decodeFreq(std::span<const std::uint8_t>(frame.data).subspan(2, 5));
    const auto high = decodeFreq(std::span<const std::uint8_t>(frame.data).subspan(7, 5));
    if (range < 1 || range > 12 || slot < 1 || slot > 4 || !low || !high || *high < *low) { return true; }
    std::vector<std::uint8_t> body{cmd::kScope, scope::kFixedEdge};
    body.insert(body.end(), frame.data.begin(), frame.data.end());
    traceCiv(false, body, false);
    const std::uint64_t lateRepliesBefore = m_civScheduler.stats().lateReplies;
    const auto observation = m_civScheduler.observe(frame, nowMs());
    if (observation == IcomCivScheduler::Observation::Stale) { return true; }
    // A late match identifies the preset. Both edges must still equal the saved values.
    const bool matchedRestoreRead = observation == IcomCivScheduler::Observation::Accepted
        || (observation == IcomCivScheduler::Observation::Unmatched
            && m_civScheduler.stats().lateReplies > lateRepliesBefore);
    const ScopePresetKey key{range, slot};
    m_dualObservedPresets[key] = ScopeEdgeWindow{*low, *high};
    if (m_dualRestoring) {
        if (const auto expected = m_dualRestoreExpected.find(key); expected != m_dualRestoreExpected.end()
            && matchedRestoreRead
            && expected->second.lowerHz == *low && expected->second.upperHz == *high) {
            m_dualRestoreExpected.erase(expected);
        }
        pumpCiv(nowMs());
        return true;
    }
    const auto written = m_dualWrittenPresets.find(key);
    const auto original = m_dualSavedPresets.find(key);
    if (!m_dualPresetReads.contains(key) && written != m_dualWrittenPresets.end()
        && original != m_dualSavedPresets.end()
        && (*low != written->second.lowerHz || *high != written->second.upperHz)
        && (*low != original->second.lowerHz || *high != original->second.upperHz)) {
        m_dualWrittenPresets.erase(key);
        m_dualSavedPresets.erase(key);
        for (auto& state : m_receivers) {
            if (state.windowRange == range && state.borrowedSlot == slot) { state.windowTarget.reset(); }
        }
        pumpCiv(nowMs());
        return true;
    }
    if (observation == IcomCivScheduler::Observation::Accepted
        && m_dualPresetReads.erase(key) && !m_dualSavedPresets.contains(key)) {
        m_dualSavedPresets[key] = ScopeEdgeWindow{*low, *high};
    }
    for (int receiver = 0; receiver < 2; ++receiver) {
        if (m_receivers[receiver].windowRange == range && m_receivers[receiver].borrowedSlot == slot) {
            flushDualScopeWindow(receiver);
        }
    }
    pumpCiv(nowMs());
    return true;
}

bool IcomCivBackend::restoreDualScopePresetsConfirmed()
{
    if (!m_session || !m_connected || m_dualRestoring || !m_session->isLinkHealthy()) {
        return false;
    }
    const QPointer<IcomCivBackend> alive(this);
    const auto generation = m_sessionGeneration;
    m_dualRestoring = true;
    resetDualTransceiveState();
    retirePcmStreams();
    m_dualPanOpening = m_dualPanClosing = false;
    ++m_dualPaneEpoch;
    for (auto& state : m_receivers) {
        state.windowTarget.reset();
        state.pendingCenterHz.reset();
        state.windowFlushScheduled = false;
        ++state.windowEpoch;
    }
    terminateScheduler(IcomCivScheduler::TerminalOutcome::Cancelled, SchedulerWaiterOutcome::Cancelled);
    const auto address = m_session->civAddress();
    queueWrite(cmdSetPtt(address, false), "ptt", IcomCivScheduler::Priority::Emergency, true, false);
    if (capabilities().hasRadioSideCwKeyer) {
        queueWrite(cmdAbortCwMessage(address), "cw.message", IcomCivScheduler::Priority::Ptt, true, false);
    }
    const auto restore = [this](const std::vector<std::uint8_t>& frame) {
        const auto key = semanticKey(frame);
        queueWrite(frame, key, IcomCivScheduler::Priority::Operator);
        if (const auto read = confirmationFor(frame)) {
            queueRead(*read, key, IcomCivScheduler::Priority::Operator, nowMs());
        }
    };
    m_dualRestoreExpected.clear();
    m_dualRestoreSlots = {};
    for (const auto& [key, value] : m_dualSavedPresets) {
        if (!m_dualWrittenPresets.contains(key)) { continue; }
        m_dualRestoreExpected[key] = value;
        restore(cmdScopeFixedEdge(address, key.first, key.second, value.lowerHz, value.upperHz));
    }
    for (int receiver = 0; receiver < 2; ++receiver) {
        const auto& state = m_receivers[receiver];
        if (state.originalSlot && (state.edgeSlot == state.borrowedSlot || state.edgeSlot == state.originalSlot)) {
            m_dualRestoreSlots[receiver] = state.originalSlot;
            restore(cmdScopeEdgeNumber(address, state.originalSlot, static_cast<std::uint8_t>(receiver)));
        }
    }
    const bool restoreWatch = m_dualWatchOwned && m_dualWatch == true;
    if (restoreWatch) {
        restore(buildFrameSub(address, cmd::kVfoControl, 0xc2, std::array<std::uint8_t,1>{0}));
    }
    const qint64 startedAt = nowMs();
    pumpCiv(startedAt);
    QEventLoop loop;
    QTimer timer;
    constexpr qint64 kRestoreSilenceMs = 5'000;
    constexpr qint64 kRestoreLimitMs = 12'000;
    bool confirmed = false;
    QObject::connect(&timer, &QTimer::timeout, &loop, [alive, generation, startedAt, restoreWatch, &loop, &confirmed] {
        if (!alive || alive->m_sessionGeneration != generation
            || !alive->m_session || !alive->m_session->isLinkHealthy()) {
            loop.quit();
            return;
        }
        confirmed = alive->m_dualRestoreExpected.empty()
            && std::ranges::all_of(alive->m_dualRestoreSlots, [](int slot) { return slot == 0; })
            && (!restoreWatch || alive->m_dualWatch == false);
        const qint64 now = alive->nowMs();
        // Only replies matched to this reset scheduler, including late reads,
        // renew the silence budget. Serial writes on several bands can take longer.
        const qint64 lastReply = std::max<qint64>(startedAt, alive->m_civScheduler.stats().lastResponseAtMs);
        if (confirmed || now - startedAt >= kRestoreLimitMs || now - lastReply >= kRestoreSilenceMs) {
            loop.quit();
            return;
        }
        alive->pumpCiv(now);
        if (!alive->m_civScheduler.hasPendingConfirmations(now)) {
            loop.quit();
            return;
        }
    });
    timer.start(10);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (!alive) { return false; }
    m_dualRestoring = false;
    return confirmed && m_sessionGeneration == generation;
}

}
