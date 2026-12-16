#pragma once

#include <optional>

#include <QMetaType>
#include <QString>

namespace AetherSDR {

// Normalized radio-global status delta (aetherd RFC 2.3), present-only like the
// sub-model deltas: the Flex boundary fills only reported fields and
// RadioModel::applyRadioChanges applies those plus its own orchestration. The
// Flex-specific fields (MultiFlex, radio_options, freq calibration, rtty default)
// are simply absent on a backend with no analog.
struct RadioDelta {
    // Identity / capability
    std::optional<QString> model;
    std::optional<int>     slicesAvailable;   // "slices=N" free-slot count
    std::optional<QString> callsign;
    std::optional<QString> nickname;
    std::optional<QString> region;
    std::optional<int>     iaruRegion;        // 1..3; 0 = unknown; absent = unchanged
    std::optional<QString> radioOptions;
    std::optional<QString> bandsRaw;          // optional "bands=" declaration (validated model-side; see RadioModel::declaredBands())
    std::optional<QString> ip;
    std::optional<QString> netmask;
    std::optional<QString> gateway;
    std::optional<QString> networkName;

    // Global flags
    std::optional<bool>    remoteOnEnabled;
    std::optional<bool>    multiFlexEnabled;      // mf_enable
    std::optional<bool>    enforcePrivateIp;      // enforce_private_ip_connections
    std::optional<bool>    binauralRx;
    std::optional<bool>    fullDuplex;            // full_duplex_enabled
    std::optional<bool>    muteLocalWhenRemote;   // mute_local_audio_when_remote
    std::optional<bool>    autoSave;
    std::optional<bool>    lowLatencyDigital;     // low_latency_digital_modes
    std::optional<bool>    tnfEnabled;

    // Calibration / defaults
    std::optional<int>     freqErrorPpb;
    std::optional<double>  calFreqMhz;            // cal_freq
    // pll_done: false while the PLL calibrates, true (any nonzero byte) when done.
    std::optional<bool>    pllDone;
    std::optional<int>     rttyMarkDefault;

    // Audio outputs
    std::optional<int>     lineoutGain;
    std::optional<bool>    lineoutMute;
    std::optional<int>     headphoneGain;
    std::optional<bool>    headphoneMute;
    std::optional<bool>    frontSpeakerMute;

    // DAX-IQ capacity
    std::optional<int>     daxiqCapacity;
    std::optional<int>     daxiqAvailable;

    // Numeric transport peer, which may differ from the radio-reported IP behind NAT.
    // Keep the shared status types usable by Qt Core consumers.
    std::optional<QString> peerAddress;
};

}  // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::RadioDelta)
