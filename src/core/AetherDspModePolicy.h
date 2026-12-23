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
};

bool aetherDspMixRequiresDisable(const QList<AetherDspSliceAudioState>& slices);
// True when the mix is restricted and every slice restricting it is CW.
bool aetherDspMixRestrictedOnlyByCw(const QList<AetherDspSliceAudioState>& slices);
// NNR has CW-trained models, so it keeps running when only CW restricts.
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

    // cwOnly: every slice restricting the mix is CW, which a method that
    // runs in CW (aetherDspMethodRunsInCw) is exempt from.
    Action update(bool restricted, QStringView enabledMethod, bool cwOnly = false);
    void noteUserOverride();

    bool restricted() const { return m_restricted; }
    QString methodForPersistence(QStringView enabledMethod) const;

private:
    bool m_restricted{false};
    bool m_userOverride{false};
    QString m_autoDisabledMethod;
};

} // namespace AetherSDR
