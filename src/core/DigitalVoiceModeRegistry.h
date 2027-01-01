#pragma once

#include <QMutex>
#include <QObject>
#include <QString>
#include <QList>

#include <optional>

namespace AetherSDR {

enum class DigitalVoiceModeId {
    DStar,
#ifdef AETHER_ENABLE_RADE_V2
    // Gated with the descriptor rather than left permanently visible: with the
    // feature off there is no RAD2 entry to resolve, and descriptor() would
    // silently hand back D-STAR's. A compile error at the call site is the
    // better failure.
    RadeV2,
#endif
};

struct DigitalVoiceModeDescriptor {
    DigitalVoiceModeId id;
    QString settingsId;
    QString displayName;
    QString radioMode;
    QString underlyingMode;
    QString waveformName;

    // Does this mode need the out-of-process digital-voice waveform helper
    // (AETHER_ENABLE_DIGITAL_VOICE_HELPER) to work?
    //
    // D-STAR does: the ThumbDV vocoder lives behind that helper, so without it
    // the mode is offered and cannot function. RADE V2 does not — its codec is
    // in-process. Before this field existed the availability test was "is it a
    // digital-voice mode", which would have stripped RAD2 out of every mode
    // list on any build without the helper, with no error anywhere.
    bool requiresLocalHelper = true;
};

struct DigitalVoiceSliceClaim {
    DigitalVoiceModeId mode{DigitalVoiceModeId::DStar};
    int sliceId{-1};
    QString previousMode;
    quint64 instance{0};
};

// Which digital-voice modes are running, and which one slice is in one.
//
// Any number of modes run at once: RAD2 runs from connect to disconnect, D-STAR
// while its helper does. A slice can enter a mode only while it runs. The slice
// is exclusive: one digital-voice slice at a time, whatever the mode. An
// operator's choice moves it (transferSlice() reports the slice displaced); a
// slice the radio reports on its own is refused (claimSlice()).
class DigitalVoiceModeRegistry : public QObject
{
    Q_OBJECT

public:
    static DigitalVoiceModeRegistry& instance();

    static const QList<DigitalVoiceModeDescriptor>& supportedModes();
    static const DigitalVoiceModeDescriptor& descriptor(DigitalVoiceModeId id);
    static std::optional<DigitalVoiceModeId> modeForRadioMode(const QString& radioMode);

    void activateMode(DigitalVoiceModeId id);
    // Returns the slice that was in this mode, if any, so it can be restored.
    std::optional<DigitalVoiceSliceClaim> deactivateMode(DigitalVoiceModeId id);
    bool claimSlice(DigitalVoiceModeId id, int sliceId, QString* error = nullptr);
    bool claimSlice(DigitalVoiceModeId id,
                    int sliceId,
                    const QString& previousMode,
                    QString* error = nullptr, quint64 instance = 0);
    bool transferSlice(DigitalVoiceModeId id,
                       int sliceId,
                       const QString& previousMode,
                       std::optional<DigitalVoiceSliceClaim>* displaced,
                       QString* error = nullptr, quint64 instance = 0);
    void releaseSlice(int sliceId, quint64 instance = 0);

    bool isModeActive(DigitalVoiceModeId id) const;
    // Whether transmit in radioMode sends this PC's microphone whatever keyed it, so a
    // program's or a recording's own audio cannot go out. Only while this program
    // provides the mode: in another program's RAD2 the radio's own transmit audio, which
    // a client can feed, is what gets sent.
    bool sendsOnlyPcMicrophone(const QString& radioMode) const;
    // The slice in any digital-voice mode, or -1.
    int activeSliceId() const;
    // The slice in this mode, or -1, also when another mode has the slice.
    int activeSliceId(DigitalVoiceModeId id) const;
    std::optional<DigitalVoiceSliceClaim> activeClaim() const;

signals:
    void activeSliceChanged(int sliceId);
    // A slice was refused the mode because nothing provides it here right now.
    void inactiveModeRequested(AetherSDR::DigitalVoiceModeId id);

private:
    DigitalVoiceModeRegistry() = default;

    mutable QMutex m_mutex;
    QList<DigitalVoiceModeId> m_activeModes;
    std::optional<DigitalVoiceSliceClaim> m_claim;
};

} // namespace AetherSDR
