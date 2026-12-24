#pragma once

#include <QList>
#include <QString>
#include <QStringView>

namespace AetherSDR {

bool aetherDspModeRequiresDisable(QStringView mode);

struct AetherDspSliceAudioState {
    QString mode;
    bool muted{false};
    float gain{0.0f};
    bool receiving{true};
    // The slice's audio comes from its own managed KiwiSDR source, which runs
    // its own NNR model, rather than from the radio's mixed RX stream.
    bool ownSource{false};
};

// One reading of the audible slices, so the auto-off exemption and the main
// RX's NNR slot can never disagree. The radio sends one mixed RX stream and
// NNR runs one model on it.
struct AetherDspMixState {
    // An audible slice uses a mode outside the analog-voice list.
    bool restricted{false};
    // Restricted, yet NNR can serve every audible slice: no digital or other
    // non-voice mode, and the main mix is not voice and CW together.
    bool cwOnly{false};
    // The audible main-mix slices are non-empty and all CW: the main RX's NNR
    // runs the CW-trained slot.
    bool mainRxCw{false};
};

AetherDspMixState aetherDspMixState(const QList<AetherDspSliceAudioState>& slices);
bool aetherDspMixRequiresDisable(const QList<AetherDspSliceAudioState>& slices);
// NNR has CW-trained models, so it keeps running while the mix is cwOnly.
bool aetherDspMethodRunsInCw(QStringView method);

class AetherDspModePolicy {
public:
    enum class ActionKind {
        None,
        Disable,
        Enable,
    };

    struct Action {
        ActionKind kind{ActionKind::None};
        QString method;
    };

    // cwOnly is AetherDspMixState::cwOnly: a method that runs in CW
    // (aetherDspMethodRunsInCw) is exempt from that restriction.
    Action update(bool restricted, QStringView enabledMethod, bool cwOnly = false);
    void noteUserOverride();

    bool restricted() const { return m_restricted; }
    QString methodForPersistence(QStringView enabledMethod) const;

private:
    bool m_restricted{false};
    bool m_cwOnly{false};
    bool m_userOverride{false};
    // The override was made while the mix was cwOnly, so it does not carry a
    // CW-capable method into a digital restriction.
    bool m_overrideWhileCwOnly{false};
    QString m_autoDisabledMethod;
};

} // namespace AetherSDR
