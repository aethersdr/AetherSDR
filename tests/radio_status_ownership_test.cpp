#include "core/backends/flex/FlexCreateReply.h"
#include "models/RadioStatusOwnership.h"
#include "core/DaxTxPolicy.h"
#include "core/StreamStatus.h"
#include "core/UdpRegistrationPolicy.h"
#include "core/backends/flex/FlexStreamStatus.h"

#include <cstdio>

using namespace AetherSDR;
using namespace AetherSDR::RadioStatusOwnership;

namespace {

int failures = 0;

void check(bool condition, const char* name)
{
    if (condition) {
        std::printf("[PASS] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++failures;
    }
}

void testPanadapterOwnershipDecisions()
{
    constexpr quint32 ours = 0x12345678;
    QMap<QString, QString> noOwner;
    QMap<QString, QString> ourOwner{{QStringLiteral("client_handle"), QStringLiteral("0x12345678")}};
    QMap<QString, QString> otherOwner{{QStringLiteral("client_handle"), QStringLiteral("0x87654321")}};

    check(classifyOwnedStatus(false, noOwner, false, ours) == OwnedStatusAction::Defer,
          "unknown pan without client_handle is deferred");
    check(classifyOwnedStatus(false, ourOwner, false, ours) == OwnedStatusAction::Claim,
          "unknown pan with our client_handle is claimed");
    check(classifyOwnedStatus(false, otherOwner, false, ours) == OwnedStatusAction::Ignore,
          "unknown pan with another client_handle is ignored");
    check(classifyOwnedStatus(true, noOwner, false, ours) == OwnedStatusAction::Apply,
          "known pan can apply legacy status without client_handle");
    check(classifyOwnedStatus(true, otherOwner, false, ours) == OwnedStatusAction::Ignore,
          "known pan ignores conflicting other-client status");
    check(classifyOwnedStatus(false, noOwner, true, ours) == OwnedStatusAction::Remove,
          "pan removal wins over ownership uncertainty");
}

void testInterlockTxGate()
{
    // VOX keys the radio autonomously, so txRequested stays false. With VOX
    // enabled and TX owned, local TX must stay ON regardless of the interlock
    // source token (#3861).
    check(interlockKeepsLocalTxOn(true, false, false, false, false,
                                  QString(), true),
          "VOX-enabled owned TX keeps local TX on with absent source token");
    check(interlockKeepsLocalTxOn(true, false, false, false, false,
                                  QStringLiteral("VOX"), true),
          "VOX-enabled owned TX keeps local TX on with source=VOX");

    // Regression guards: behavior with VOX disabled must be unchanged.
    check(!interlockKeepsLocalTxOn(true, false, false, false, false,
                                   QStringLiteral("SW"), false),
          "VOX-off SW source without txRequested still forces off (optimistic unkey)");
    check(!interlockKeepsLocalTxOn(true, false, false, false, false,
                                   QString(), false),
          "VOX-off owned TX without any key path forces off");

    // Foreign TX owner always forces off, even with VOX enabled.
    check(!interlockKeepsLocalTxOn(false, false, false, false, false,
                                   QStringLiteral("VOX"), true),
          "foreign TX owner forces off even with VOX enabled");

    // Existing owned-TX paths unchanged with VOX off.
    check(interlockKeepsLocalTxOn(true, true, false, false, false,
                                  QStringLiteral("SW"), false),
          "SW MOX with txRequested keeps local TX on");
    check(interlockKeepsLocalTxOn(true, false, false, false, false,
                                  QStringLiteral("MIC"), false),
          "hardware MIC PTT keeps local TX on");
    check(interlockKeepsLocalTxOn(true, false, false, false, false,
                                  QStringLiteral("ACC"), false),
          "hardware ACC PTT keeps local TX on");
    check(interlockKeepsLocalTxOn(true, false, true, false, false,
                                  QString(), false),
          "CW key keeps local TX on");
    check(interlockKeepsLocalTxOn(true, false, false, false, true,
                                  QString(), false),
          "tune keeps local TX on");
    for (const QString& source : {QStringLiteral("RCA"), QStringLiteral("MIC,VOX"),
                                  QStringLiteral("VOX,MIC"), QStringLiteral("ACC,SW"),
                                  QStringLiteral("SW,RCA"), QStringLiteral("TC2,ACC,DVK"),
                                  QStringLiteral(",MIC,,")}) {
        check(interlockKeepsLocalTxOn(true, false, false, false, false, source, false),
              "exact hardware token anywhere in source list reconciles local TX");
        check(!interlockKeepsLocalTxOn(false, true, true, true, true, source, true),
              "foreign owner overrides all sources and local intents");
    }
    for (const QString& source : {QString(), QStringLiteral("SW"), QStringLiteral("VOX"),
                                  QStringLiteral("SW,VOX"), QStringLiteral("TUNE"),
                                  QStringLiteral("UNKNOWN"), QStringLiteral("MICROPHONE"),
                                  QStringLiteral("XACC,RCAX,VOXX"), QStringLiteral("MIC;VOX"),
                                  QStringLiteral(" MIC ")}) {
        check(!interlockKeepsLocalTxOn(true, false, false, false, false, source, false),
              "no exact hardware token or local intent keeps VOX-disabled TX off");
        check(interlockKeepsLocalTxOn(true, false, false, false, false, source, true),
              "VOX enable preserves legacy source-independent reconciliation");
    }
    const QString commaDense(1024 * 1024, QLatin1Char(','));
    check(!interlockKeepsLocalTxOn(true, false, false, false, false, commaDense, false),
          "large comma-dense source does not manufacture a hardware token");
    for (const QString& token : {QStringLiteral("MIC"), QStringLiteral("ACC"), QStringLiteral("RCA")}) {
        check(interlockKeepsLocalTxOn(true, false, false, false, false, commaDense + token, false),
              "large source preserves exact hardware token at the end without truncation");
        check(!interlockKeepsLocalTxOn(true, false, false, false, false,
                                      commaDense + token + QLatin1Char('X'), false),
              "large source preserves token boundaries at the end");
    }
    check(interlockKeepsLocalTxOn(true, false, false, true, false, QString(), false),
          "CWX intent keeps local TX on without a source");
}

void testOperatorTransmitGate()
{
    // args: (transmitting, daxTxActive, sourceIsTciHardware, sourceIsDax,
    //        sourceIsTuneCarrier, modeIsCw)

    // Operator MOX/PTT/VOX in a phone mode: transmitting, no DAX,
    // source not TCI/DAX/tune, not CW.
    check(operatorTransmitActive(true, false, false, false, false, false),
          "operator MOX/PTT keying runs the TX timer");

    // Idle: never active.
    check(!operatorTransmitActive(false, false, false, false, false, false),
          "no transmit -> timer off");

    // TCI-hardware PTT is excluded even though it is an owned SW transmit.
    check(!operatorTransmitActive(true, false, true, false, false, false),
          "TCI-hardware PTT does NOT run the timer");

    // DAX is excluded — both by the source flag and the daxTxActive guard.
    check(!operatorTransmitActive(true, false, false, true, false, false),
          "DAX transmit (source) does NOT run the timer");
    check(!operatorTransmitActive(true, true, false, false, false, false),
          "DAX transmit (active guard) does NOT run the timer");

    // Belt-and-suspenders: an in-flight DAX key that momentarily shows
    // transmitting must still be excluded.
    check(!operatorTransmitActive(true, true, false, true, false, false),
          "optimistic DAX key edge stays excluded");

    // TUNE, two-tone, and the internal ATU all use a tune-carrier source. They
    // are equipment setup/test carriers rather than operator overs.
    check(!operatorTransmitActive(true, false, false, false, true, false),
          "TUNE/two-tone/ATU carriers do NOT run the timer");

    // CW is excluded entirely — break-in/QSK per-element keying would thrash the
    // wall-clock timer, so it never displays for CW even on an owned MOX key.
    check(!operatorTransmitActive(true, false, false, false, false, true),
          "CW mode does NOT run the timer");
}

// The remote-audio rule fed the stream facts the status ingress decodes.
RemoteAudioRxAction applyRemoteAudioRxLine(RemoteAudioRxTracking& state, const QString& object,
                                           const QMap<QString, QString>& kvs, quint32 ours,
                                           bool allowUnknownOwner)
{
    const auto stream = flexStreamStatus(object, kvs);
    return stream ? applyRemoteAudioRxStatus(state, *stream, ours, allowUnknownOwner)
                  : RemoteAudioRxAction::NotRemoteAudio;
}

void testRemoteAudioRxTracking()
{
    constexpr quint32 ours = 0x12345678;
    RemoteAudioRxTracking state;

    QMap<QString, QString> otherRemoteAudio{
        {QStringLiteral("type"), QStringLiteral("remote_audio_rx")},
        {QStringLiteral("client_handle"), QStringLiteral("0x87654321")}
    };
    check(applyRemoteAudioRxLine(state,
                                   QStringLiteral("stream 0x0400000A"),
                                   otherRemoteAudio,
                                   ours,
                                   false) == RemoteAudioRxAction::IgnoredOtherClient,
          "remote_audio_rx for another client is ignored");
    check(state.streamId == 0, "ignored remote_audio_rx does not set stream id");

    QMap<QString, QString> noOwnerRemoteAudio{
        {QStringLiteral("type"), QStringLiteral("remote_audio_rx")}
    };
    check(applyRemoteAudioRxLine(state,
                                   QStringLiteral("stream 0x0400000A"),
                                   noOwnerRemoteAudio,
                                   ours,
                                   false) == RemoteAudioRxAction::DeferredUnknownOwner,
          "remote_audio_rx without owner is deferred when other clients may exist");
    check(state.streamId == 0, "deferred remote_audio_rx does not set stream id");

    check(applyRemoteAudioRxLine(state,
                                   QStringLiteral("stream 0x0400000A"),
                                   noOwnerRemoteAudio,
                                   ours,
                                   true) == RemoteAudioRxAction::Adopted,
          "remote_audio_rx without owner is adopted for legacy single-client status");
    check(state.streamId == 0x0400000A, "legacy remote_audio_rx adoption records stream id");

    state = {};
    state.createPending = true;
    QMap<QString, QString> ourRemoteAudio{
        {QStringLiteral("type"), QStringLiteral("remote_audio_rx")},
        {QStringLiteral("client_handle"), QStringLiteral("0x12345678")},
        {QStringLiteral("compression"), QStringLiteral("NONE")}
    };
    check(applyRemoteAudioRxLine(state,
                                   QStringLiteral("stream 0x0400000B"),
                                   ourRemoteAudio,
                                   ours,
                                   false) == RemoteAudioRxAction::Adopted,
          "owned remote_audio_rx status before create callback is adopted");
    check(state.streamId == 0x0400000B, "owned remote_audio_rx status records stream id");
    check(!state.createPending, "owned remote_audio_rx status clears create pending");
    check(state.clientHandle == ours, "owned remote_audio_rx status records owner");
    check(state.compression == QStringLiteral("NONE"), "owned remote_audio_rx status records compression");

    check(applyRemoteAudioRxLine(state,
                                   QStringLiteral("stream 0x0400000B"),
                                   QMap<QString, QString>{},
                                   ours,
                                   false) == RemoteAudioRxAction::Updated,
          "known remote_audio_rx can apply later status without type or owner");

    check(applyRemoteAudioRxLine(state,
                                   QStringLiteral("stream 0x0400000B removed"),
                                   QMap<QString, QString>{},
                                   ours,
                                   false) == RemoteAudioRxAction::Removed,
          "known remote_audio_rx removal clears stream");
    check(state.streamId == 0, "removed remote_audio_rx clears stream id");
}

void testStreamStatusOwnershipCompatibility()
{
    constexpr quint32 ours = 0x12345678;
    QMap<QString, QString> noOwner;
    QMap<QString, QString> unknownOwner{{QStringLiteral("client_handle"), QStringLiteral("0x00000000")}};
    QMap<QString, QString> orphanOwner{
        {QStringLiteral("client_handle"), QStringLiteral("0x00000000")},
        {QStringLiteral("ip"), QStringLiteral("0.0.0.0")}
    };
    QMap<QString, QString> ourOwner{{QStringLiteral("client_handle"), QStringLiteral("0x12345678")}};
    QMap<QString, QString> otherOwner{{QStringLiteral("client_handle"), QStringLiteral("0x87654321")}};

    check(streamStatusBelongsToUs(noOwner, ours),
          "stream status without client_handle remains legacy-compatible");
    check(streamStatusBelongsToUs(unknownOwner, ours),
          "client_handle zero without dead endpoint remains legacy-compatible");
    check(!streamStatusBelongsToUs(orphanOwner, ours),
          "client_handle zero with 0.0.0.0 endpoint is ignored as a dead stream");
    check(streamStatusBelongsToUs(ourOwner, ours),
          "stream status with our client_handle belongs to us");
    check(!streamStatusBelongsToUs(otherOwner, ours),
          "stream status with another client_handle is ignored");
    check(isDeadOrphanDaxRxStatus(orphanOwner),
          "dead DAX RX helper identifies owner-zero 0.0.0.0 endpoint");
    check(!isDeadOrphanDaxRxStatus(unknownOwner),
          "owner-zero stream without dead endpoint is not classified dead");
}

void testDaxTxStatusOwnership()
{
    constexpr quint32 ours = 0x12345678;
    constexpr quint32 current = 0x04000001;
    constexpr quint32 incoming = 0x04000002;
    QMap<QString, QString> noOwner;
    QMap<QString, QString> ownerZero{{QStringLiteral("client_handle"), QStringLiteral("0x00000000")}};
    QMap<QString, QString> ourOwner{{QStringLiteral("client_handle"), QStringLiteral("0x12345678")}};
    QMap<QString, QString> otherOwner{{QStringLiteral("client_handle"), QStringLiteral("0x87654321")}};

    check(!daxTxStatusCanUpdateLocalState(incoming, 0, noOwner, ours),
          "missing DAX TX client_handle does not steal unknown stream during startup");
    check(!daxTxStatusCanUpdateLocalState(incoming, 0, ownerZero, ours),
          "owner-zero DAX TX status does not steal unknown stream");
    check(daxTxStatusCanUpdateLocalState(incoming, 0, ourOwner, ours),
          "our DAX TX client_handle is adopted");
    check(!daxTxStatusCanUpdateLocalState(incoming, current, otherOwner, ours),
          "foreign DAX TX status does not overwrite our stream id");
    check(daxTxStatusCanUpdateLocalState(current, current, otherOwner, ours),
          "already-created DAX TX stream id can update local state");
    check(daxTxStatusCanUpdateLocalState(current, current, noOwner, ours),
          "missing owner can update an already-created DAX TX stream");
}

void testDaxTxPolicy()
{
    DaxTxPolicyContext windowsExternalRoute{
        DaxTxRequestReason::ExternalDaxRouteOnly,
        DaxTxPlatform::Windows,
        DaxTxMode::ExternalDax2,
        false,
        false
    };
    check(!evaluateDaxTxPolicy(windowsExternalRoute).allowed,
          "Windows external-DAX2 route-only policy does not create dax_tx");

    DaxTxPolicyContext windowsGenericAudio = windowsExternalRoute;
    windowsGenericAudio.reason = DaxTxRequestReason::GenericAudioRecreate;
    check(!evaluateDaxTxPolicy(windowsGenericAudio).allowed,
          "Windows generic audio recreation policy does not create dax_tx");

    DaxTxPolicyContext hostedBridge{
        DaxTxRequestReason::HostedDaxBridge,
        DaxTxPlatform::MacOS,
        DaxTxMode::HostedDax,
        true,
        true
    };
    check(evaluateDaxTxPolicy(hostedBridge).allowed,
          "hosted DAX bridge policy creates dax_tx when hosted DAX is available");

    DaxTxPolicyContext hostedTci = hostedBridge;
    hostedTci.reason = DaxTxRequestReason::TciTxAudio;
    check(evaluateDaxTxPolicy(hostedTci).allowed,
          "TCI DAX TX policy is explicit and allowed when supported");

    DaxTxPolicyContext windowsTci = windowsExternalRoute;
    windowsTci.reason = DaxTxRequestReason::TciTxAudio;
    check(evaluateDaxTxPolicy(windowsTci).allowed,
          "Windows external-DAX2 TCI policy creates its own dax_tx stream (#2276)");

    // Linux non-PipeWire — same regression class as Windows. The TciTxAudio
    // policy must allow regardless of hosted-DAX availability.
    DaxTxPolicyContext linuxNoBridgeTci{
        DaxTxRequestReason::TciTxAudio,
        DaxTxPlatform::Linux,
        DaxTxMode::None,
        false,
        false
    };
    check(evaluateDaxTxPolicy(linuxNoBridgeTci).allowed,
          "Linux without hosted DAX still creates its own dax_tx stream for TCI (#2276)");

    // AetherModemAx25Tx — regression guard for #2343.  The modem sends VITA-49
    // audio directly (never touches Windows audio devices), so it must be
    // allowed to register its own dax_tx stream slot even when SmartSDR DAX2
    // owns the Windows audio-device layer (ExternalDax2 mode).
    DaxTxPolicyContext windowsAx25 = windowsExternalRoute;
    windowsAx25.reason = DaxTxRequestReason::AetherModemAx25Tx;
    check(evaluateDaxTxPolicy(windowsAx25).allowed,
          "Windows ExternalDax2 AX.25 policy creates its own dax_tx stream (#2343)");

    // Linux without hosted DAX — AX.25 must also be unconditionally allowed.
    DaxTxPolicyContext linuxNoBridgeAx25{
        DaxTxRequestReason::AetherModemAx25Tx,
        DaxTxPlatform::Linux,
        DaxTxMode::None,
        false,
        false
    };
    check(evaluateDaxTxPolicy(linuxNoBridgeAx25).allowed,
          "Linux without hosted DAX still creates its own dax_tx stream for AX.25 (#2343)");

    DaxTxPolicyContext windowsWspr = windowsExternalRoute;
    windowsWspr.reason = DaxTxRequestReason::WsprBeacon;
    check(evaluateDaxTxPolicy(windowsWspr).allowed,
          "built-in WSPR creates its own dax_tx stream independently of DAX2");

    DaxTxPolicyContext windowsRxPlayback = windowsExternalRoute;
    windowsRxPlayback.reason = DaxTxRequestReason::RxPlaybackTx;
    check(evaluateDaxTxPolicy(windowsRxPlayback).allowed,
          "AetherRX TX Playback sends VITA-49 directly, so it creates its own "
          "dax_tx stream independently of DAX2, like AX.25 and WSPR");
    check(daxTxRequestReasonName(DaxTxRequestReason::RxPlaybackTx)
              == QStringLiteral("rx_playback_tx"),
          "RxPlaybackTx has a diagnostic name");
    DaxTxPolicyContext windowsVoiceKeyer = windowsExternalRoute;
    windowsVoiceKeyer.reason = DaxTxRequestReason::ClientVoiceKeyerTx;
    check(evaluateDaxTxPolicy(windowsVoiceKeyer).allowed,
          "client voice keyer creates its own dax_tx stream independently of DAX2 (RFC #4214)");
    check(daxTxRequestReasonName(DaxTxRequestReason::ClientVoiceKeyerTx)
              == QStringLiteral("client_voice_keyer_tx"),
          "client voice keyer reason has its own log name");
    DaxTxPolicyContext windowsRtty = windowsExternalRoute;
    windowsRtty.reason = DaxTxRequestReason::RttyTx;
    check(evaluateDaxTxPolicy(windowsRtty).allowed
              && daxTxRequestReasonName(DaxTxRequestReason::RttyTx) == QStringLiteral("rtty_tx"),
          "RTTY transmit creates its own dax_tx stream independently of DAX2 (#7814)");
}

void testUdpRegistrationPolicy()
{
    check(isUdpPortInUseError(kFlexUdpPortInUseCode, QString()),
          "UDP port collision helper matches Flex error code");
    check(isUdpPortInUseError(1, QStringLiteral("Port/IP pair already in use")),
          "UDP port collision helper matches radio error body");
    check(isUdpPortInUseError(1, QStringLiteral("port/ip PAIR already IN use")),
          "UDP port collision helper is case-insensitive");
    check(!isUdpPortInUseError(1, QStringLiteral("command syntax error")),
          "UDP port collision helper ignores unrelated errors");
    check(shouldRetryLanUdpPortRegistration(false, kFlexUdpPortInUseCode, QString()),
          "LAN UDP registration retries on port collision");
    check(!shouldRetryLanUdpPortRegistration(true, kFlexUdpPortInUseCode, QString()),
          "WAN UDP registration does not trigger LAN rebind policy");
}

void testCreateResponseParsing()
{
    check(FlexCreateReply::parseCreateResponseStreamId(QStringLiteral("4000009")) == 0x04000009,
          "numeric-only bare create response stream id parses as hex");
    check(FlexCreateReply::parseCreateResponseStreamId(QStringLiteral("400000A")) == 0x0400000A,
          "alpha bare create response stream id parses as hex");
    check(FlexCreateReply::parseCreateResponseStreamId(QStringLiteral("stream=0x0400000B")) == 0x0400000B,
          "keyed create response stream id parses");
    check(FlexCreateReply::parseCreateResponseStreamId(QStringLiteral("stream=4000009")) == 0x04000009,
          "numeric-only keyed create response stream id parses as hex");
    check(FlexCreateReply::parseCreateResponseStreamId(QStringLiteral("id=00000012")) == 0x12,
          "stream id fallback preserves leading-zero hex");
    check(FlexCreateReply::parseCreateResponseStreamId(QStringLiteral("stream=invalid id=4000009")) == 0,
          "invalid stream id cannot adopt the fallback id");
    check(FlexCreateReply::parseCreateResponseStreamId(QStringLiteral("100000000")) == 0,
          "overflowing stream id is refused");
    check(FlexCreateReply::parsePanafallCreatePanId(QStringLiteral("id=00000012")) == QStringLiteral("0x00000012"),
          "pan id fallback preserves leading-zero hex");
    check(normalizedFlexId(QStringLiteral("  0XABc  ")) == QStringLiteral("0x00000abc")
              && normalizedFlexId(QStringLiteral("FFFFFFFF")) == QStringLiteral("0xffffffff"),
          "display ids normalize mixed case, whitespace and the full unsigned range");
    check(normalizedFlexId(QStringLiteral("0")) == QStringLiteral("0x00000000")
              && normalizedFlexId(QStringLiteral("0x")).isEmpty()
              && normalizedFlexId(QStringLiteral("100000000")).isEmpty(),
          "an explicit zero stays distinct from missing or overflowing display ids");
    check(FlexCreateReply::parsePanafallCreatePanId(QStringLiteral("pan=bad-id id=40000000")).isEmpty(),
          "invalid pan cannot adopt the fallback id");
    check(streamCommandId(0x0400000A) == QStringLiteral("0400000a"),
          "stream command id is normalized for stream remove");
    check(FlexCreateReply::parsePanafallCreatePanId(QStringLiteral("0x40000000,0x42000000"))
              == QStringLiteral("0x40000000"),
          "panafall create comma response returns only the pan id");
    check(FlexCreateReply::parsePanafallCreatePanId(QStringLiteral("40000000,0x42000000"))
              == QStringLiteral("0x40000000"),
          "panafall create bare comma response normalizes only the pan id");
    check(FlexCreateReply::parsePanafallCreatePanId(QStringLiteral("pan=0x40000001 waterfall=0x42000001"))
              == QStringLiteral("0x40000001"),
          "panafall create keyed response returns pan id");
}

void testBoundedSliceCapacity()
{
    check(boundedSliceCapacity(8, 8, 8, 2) == 8,
          "slice capacity does not inflate above model limit");
    check(boundedSliceCapacity(8, 10, 8, 2) == 8,
          "stale inflated slice capacity is clamped back to model limit");
    check(boundedSliceCapacity(8, 10, 1, 2) == 8,
          "stale inflated slice capacity is clamped when reported total is below model limit");
    check(boundedSliceCapacity(8, 10, 1, -1) == 8,
          "stale inflated slice capacity is clamped when reported availability is invalid");
    check(boundedSliceCapacity(4, 10, 1, 2) == 4,
          "slice capacity clamps to lower model limits");
    check(boundedSliceCapacity(8, 4, 3, 5) == 8,
          "reported available slices can raise capacity up to model limit");
    check(boundedSliceCapacity(4, 4, 1, -1) == 4,
          "negative reported slice availability is ignored");
    check(boundedSliceCapacity(0, 4, 8, 2) == 4,
          "slice capacity does not change before model limit is known");
}

void testTgxlTuneCycle()
{
    using RadioStatusOwnership::TgxlTuneCycle;
    using RadioStatusOwnership::kTgxlTuneConfirmMs;

    {   // Normal tune: arm, key, tuning=1, tuning=0, unkey.
        TgxlTuneCycle c;
        c.arm(1000);
        check(c.update(true, false, 1010), "armed key edge is a provisional tune carrier");
        check(c.provisional && !c.latched, "key edge inside the window is provisional");
        check(c.update(true, true, 1100) && c.latched && !c.provisional,
              "tuning=1 confirms the tune");
        c.onTuningChanged(false, true);
        check(c.update(true, false, 1500), "latch holds after tuning=0 while keyed");
        check(!c.update(false, false, 1600), "unkey ends the tune cycle");
        check(!c.update(true, false, 1700), "quick MOX after the tune is the operator's");
    }
    {   // tuning=0 lands before the unkey.
        TgxlTuneCycle c;
        c.arm(0);
        c.update(true, true, 10);
        c.onTuningChanged(false, true);
        check(c.update(true, false, 20), "tuning=0 before unkey still holds the cycle");
        c.update(false, false, 30);
        check(!c.update(true, false, 40), "re-key after a clean tune is the operator's");
    }
    {   // Refused tune, then an operator key inside the window.
        TgxlTuneCycle c;
        c.arm(0);
        check(c.update(true, false, 100), "refused tune: key edge is provisional at first");
        check(c.update(true, false, 100 + kTgxlTuneConfirmMs - 1),
              "provisional holds until the deadline");
        check(!c.update(true, false, 100 + kTgxlTuneConfirmMs),
              "provisional released at the deadline: the over is the operator's");
        check(!c.update(true, false, 100 + kTgxlTuneConfirmMs + 500),
              "released over stays the operator's");
        c.update(false, false, 9000);
        check(!c.update(true, false, 9100), "arm window was cleared");
    }
    {   // Stale completion: radio unkeys before tuning=0, operator re-keys.
        TgxlTuneCycle c;
        c.arm(0);
        c.update(true, true, 10);
        check(!c.update(false, true, 20), "unkey ends the cycle while tuning is still true");
        check(!c.update(true, true, 30),
              "re-key while the tuner still says tuning is NOT latched");
        c.onTuningChanged(false, true);
        check(!c.update(true, false, 40),
              "late tuning=0 during the operator over leaves it operator-owned");
        c.update(false, false, 50);
        check(!c.update(true, false, 60), "next over is the operator's");
    }
    {   // Front-panel tune: no arm, tuning=1 mid-over.
        TgxlTuneCycle c;
        check(!c.update(true, false, 10), "unarmed key edge is the operator's");
        check(c.update(true, true, 20), "tuning=1 mid-over latches (front-panel tune)");
        check(!c.update(false, false, 30), "unkey ends it");
    }
    {   // tuning=0 unkeyed clears the window (refused, never keyed).
        TgxlTuneCycle c;
        c.arm(0);
        c.onTuningChanged(false, false);
        check(!c.update(true, false, 100), "window cleared by unkeyed tuning=0");
    }
    {   // Window expiry.
        TgxlTuneCycle c;
        c.arm(0);
        check(!c.update(true, false, 5000), "key after the 5 s window is the operator's");
    }
}

} // namespace

int main()
{
    std::printf("Radio status ownership tests\n\n");
    testPanadapterOwnershipDecisions();
    testInterlockTxGate();
    testOperatorTransmitGate();
    testRemoteAudioRxTracking();
    testStreamStatusOwnershipCompatibility();
    testDaxTxStatusOwnership();
    testDaxTxPolicy();
    testUdpRegistrationPolicy();
    testCreateResponseParsing();
    testBoundedSliceCapacity();
    testTgxlTuneCycle();

    if (failures) {
        std::printf("\n%d failure(s)\n", failures);
        return 1;
    }

    std::printf("\nAll tests passed\n");
    return 0;
}
