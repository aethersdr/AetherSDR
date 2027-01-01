#pragma once

#include "core/AetherAgcHandoff.h"
#include "core/dsp/WcpAgc.h"

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <functional>
#include <optional>

namespace AetherSDR {

class AudioEngine;
class RadioModel;
class SliceModel;

// AetherAGC as the operator has it (#5704): on or off, its speed, its threshold
// or Auto AGC. It connects the engine's stage, the hand-off and the radio, and
// lives as long as the main window, not as long as AetherRX.
//
// On is for this session: nothing switches a radio's AGC off by itself at the
// next start. What stays is the note of each band whose AGC is off because of
// this, with the slice and its antenna. After a crash, or when the radio brings
// such a band back, the old speed returns once to that slice, if its AGC still
// is off. Any other slice is left alone.
class AetherAgcController : public QObject {
    Q_OBJECT

public:
    AetherAgcController(AudioEngine* audio, RadioModel* radio, QObject* parent = nullptr);
    ~AetherAgcController() override;

    // Gives the active slice, which it would take. Asked for each time.
    void setSliceSource(std::function<SliceModel*()> source);
    [[nodiscard]] SliceModel* slice() const { return m_handoff.slice(); }

    [[nodiscard]] QString reasonAgainst() const;  // empty if it can be used
    [[nodiscard]] bool isOn() const { return m_handoff.isActive(); }
    // By the operator.
    void setOn(bool on);
    // Why it went off by itself, until it is used again.
    [[nodiscard]] QString lastNote() const { return m_note; }
    void clearNote() { m_note.clear(); }

    [[nodiscard]] QString speed() const { return m_speed; }  // "slow", "med", "fast"
    void setSpeed(const QString& speed);
    [[nodiscard]] bool isAuto() const { return m_auto; }
    void setAuto(bool on);
    [[nodiscard]] double thresholdDb() const;
    void setThresholdDb(double dbfs);  // Auto AGC lets go
    // The noise reduction in use, as AetherNR calls it; empty: none.
    [[nodiscard]] QString noiseReduction() const;
    // Whether AetherAGC works ahead of it. Kept for each method.
    [[nodiscard]] bool isBeforeNoiseReduction() const;
    void setBeforeNoiseReduction(bool before);

    // On quitting, while there still is a radio to talk to.
    void shutDown();

    void look();  // now, not at the next tick

    static constexpr int kTickMs = 250;
    // A band change that replaces the slice keeps AetherAGC on.
    static constexpr int kResumeMs = 5000;
    // After the radio's AGC came on: until what was sent before must have shown.
    static constexpr int kSettleMs = 2000;

signals:
    void changed();

private:
    [[nodiscard]] AetherAgcHandoff::Conditions conditionsFor(const SliceModel* slice) const;
    [[nodiscard]] QString placeKey(const SliceModel& slice) const;  // band and antenna
    [[nodiscard]] SliceModel* active() const { return m_source ? m_source() : nullptr; }
    bool takeOver();
    bool resume();
    void followPlace();
    void putBackMarked();
    void noteSlices();
    void followVolume();
    void rememberThreshold();
    void startAuto();
    void loadRadio();
    void saveRadio();
    void mark(const SliceModel& slice, const QString& speed);
    void clearMark(const QString& band);
    // The speed noted for this very slice where it is now; else empty.
    [[nodiscard]] QString markedSpeed(const SliceModel& slice) const;
    void saveSettings() const;

    AudioEngine* m_audio;
    QPointer<RadioModel> m_radio;
    std::function<SliceModel*()> m_source;
    AetherAgcHandoff m_handoff;
    QTimer m_tick;

    QString m_speed{QStringLiteral("med")};
    bool m_auto{false};
    double m_thresholdDb{-60.0};
    QJsonObject m_places;  // method -> "before" or "after", where it isn't ours
    QString m_note;
    int m_resumeTicks{0};
    int m_settleTicks{0};
    int m_sliceId{-1};  // it was on last
    QPointer<SliceModel> m_taken;  // the same

    // Of the radio it is connected to; kept with it.
    QString m_radioKey;
    QJsonObject m_doc;
    QString m_place;
    QString m_markedBand;
    // At the last look, to tell an AGC that is off because of this from one
    // that the operator took along switched off from another band.
    struct Seen {
        QPointer<SliceModel> slice;
        QString band;
        bool off{false};
    };
    QHash<const SliceModel*, Seen> m_seen;
    QMetaObject::Connection m_volume;
};

}  // namespace AetherSDR
