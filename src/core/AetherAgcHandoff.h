#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

namespace AetherSDR {

class SliceModel;

// Who levels the received audio: the radio's AGC or AetherAGC (#5704).
//
// Taking over puts AetherAGC in first and then switches the slice's AGC off in
// the radio; giving back goes the other way round. So there is always an AGC.
// The slice's old speed comes back only if the radio still is as this left it:
// a speed picked meanwhile, here or on another client, stands, and AetherAGC
// lets go. Nothing is ever sent twice.
//
// Not tied to a window: it runs with AetherRX closed.
class AetherAgcHandoff : public QObject {
    Q_OBJECT

public:
    // What it depends on. The owner reports every change.
    struct Conditions {
        bool connected{false};
        bool fullDuplex{false};        // it pauses while transmitting
        bool pcAudio{false};
        bool float32Audio{false};      // as received, not as asked for
        bool radioAgcCanBeOff{false};
        int audibleSlices{0};
        bool otherReceiver{false};     // the slice plays one, such as a KiwiSDR
        bool sliceIsAudible{false};    // of the slice to take over
    };
    // Why AetherAGC cannot be used now; empty if it can.
    [[nodiscard]] static QString reasonAgainst(const Conditions& conditions);

    explicit AetherAgcHandoff(QObject* parent = nullptr);
    ~AetherAgcHandoff() override;

    void setConditions(const Conditions& conditions);
    [[nodiscard]] QString reasonAgainst() const { return reasonAgainst(m_conditions); }

    // False if there is a reason against it. `before`: the speed to go back to,
    // if it is not the slice's own.
    bool takeOver(SliceModel* slice, const QString& before = {});
    void giveBack(const QString& why = {});
    // On quitting: the same, without waiting for the radio.
    void giveBackNow();

    // The radio closed the slice, as it can on a band change.
    void sliceClosed();
    // A bookmark recalled meanwhile changes it.
    [[nodiscard]] QString speedBefore() const;

    [[nodiscard]] bool isActive() const { return m_active; }
    [[nodiscard]] SliceModel* slice() const { return m_slice; }

    // The radio's AGC gets this long to be back before AetherAGC goes.
    static constexpr int kOverlapMs = 300;

signals:
    void engineWanted(bool on);
    // On its own, not by the operator: why it ended.
    void letGo(const QString& why);
    void radioTookOver();  // before letGo(): somebody switched its AGC on
    void lostSlice();      // before letGo()
    void gaveBack();       // the radio has its old speed again

private:
    void radioModeChanged(const QString& mode);
    void end(const QString& why, bool restore);

    Conditions m_conditions;
    QPointer<SliceModel> m_slice;
    QString m_before;
    bool m_active{false};
    bool m_switchedOff{false};  // the radio has confirmed, or shown, "off"
    QTimer m_overlap;
};

}  // namespace AetherSDR
