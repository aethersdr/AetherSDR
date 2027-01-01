#pragma once

#include "core/backends/AntennaIqRequest.h"
#include "core/backends/DisplayObservation.h"
#include "core/backends/SliceObservation.h"

#include <QHash>
#include <QList>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <functional>

namespace AetherSDR {

// A FLEX sends DAX IQ per panadapter, so a second antenna's IQ needs a second
// one in the radio. This makes it, sets it up and removes it, and keeps every
// report about it from the rest of the program (#8354).
//
// Measured on a FLEX-8600 (firmware 4.3.19): the panadapter's reports come
// before the reply that names it. The radio puts a slice on it 0.1 s later,
// audible and marked active, but the transmit marker stays where it was. With
// that slice removed the panadapter goes on sending IQ.
class FlexAntennaIqSource : public QObject {
    Q_OBJECT
public:
    using Sink = std::function<bool(const QString& command, const RadioControlCompletion& reply)>;

    explicit FlexAntennaIqSource(QObject* parent = nullptr);

    void setSink(Sink sink) { m_sink = std::move(sink); }
    void setClientHandleProvider(std::function<quint32()> provider) { m_handle = std::move(provider); }

    bool start(const AntennaIqRequest& request, AntennaIqCompletion completion);
    bool retune(double centerMhz);
    void stop();

    // Shows its picture in place of another panadapter's. `look` is how that
    // one is set up, one "key=value" each; what changes there later follows
    // through alsoSet(). Empty IDs: each shows its own again.
    bool show(const QString& panId, const QString& waterfallId,
              const QStringList& panLook, const QStringList& waterfallLook);
    void alsoSet(const QString& id, const QString& fields);
    QString shownPan() const { return m_shownPan; }
    QString shownWaterfall() const { return m_shownWaterfall; }

    // The connection is gone, and with it everything the radio held for it.
    void sessionEnded();
    bool active() const { return m_state != State::Off; }

    // Another panadapter may only be asked for while this one's is not on its
    // way: its first reports carry nothing to tell the two apart. Runs `create`
    // now or as soon as that is settled.
    void whenPanIdsAreClear(std::function<void()> create);
    void panCreationStarted() { ++m_otherCreations; }
    void panCreationEnded();

    // Every report passes through here on its way to the model.
    void filter(const DisplayObservation& observation);
    void filter(const SliceObservation& observation);

signals:
    void displayObserved(const AetherSDR::DisplayObservation& observation);
    void sliceObserved(const AetherSDR::SliceObservation& observation);
    // It ended without stop(): the radio or another client removed it.
    void lost();
    // The picture to take instead of that of `pan`; all empty: none.
    void swapped(const QString& pan, const QString& waterfall,
                 const QString& sourcePan, const QString& sourceWaterfall);

private:
    enum class State { Off, Waiting, Creating, SettingUp, On, Stopping };

    void create();
    void claim(const QString& panId);
    void created(const RadioControlReply& result);
    void setUp();
    void finish(const RadioControlReply& result);
    void remove();
    void gone();
    void releaseHeld();
    void leave(const QString& panId);  // another client's
    void removeSlice(int sliceId);
    void releaseActive();
    void hide();
    bool send(const QString& command, const RadioControlCompletion& reply = {});

    Sink m_sink;
    std::function<quint32()> m_handle;
    State m_state{State::Off};
    quint64 m_run{0};  // replies to an earlier one are ignored
    AntennaIqRequest m_request;
    AntennaIqCompletion m_completion;
    QString m_panId;
    QSet<QString> m_waterfalls;
    QSet<int> m_slices;            // the radio put on it, being removed
    QSet<QString> m_known;         // panadapters reported by the radio
    // Until the reply names ours, every new panadapter that may be it is kept
    // back with its waterfall and slices. Nothing of it is touched before.
    bool m_awaiting{false};
    QString m_guess;               // the first one of this client
    QSet<QString> m_candidates;
    QHash<QString, QString> m_fallOf;  // waterfall -> candidate
    QHash<int, QString> m_sliceOf;     // slice -> candidate
    QList<DisplayObservation> m_held;
    QList<SliceObservation> m_heldSlices;
    QMap<int, SliceObservation> m_active;  // who was active, until its slice is gone
    QTimer m_sliceWindow;
    QString m_shownPan;
    QString m_shownWaterfall;
    QTimer m_swapTimer;
    int m_otherCreations{0};
    int m_unanswered{0};  // of what it can't do without
    QList<std::function<void()>> m_queued;
};

} // namespace AetherSDR
