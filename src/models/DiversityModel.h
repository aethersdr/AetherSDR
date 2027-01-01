#pragma once

#include "core/EscAutopilot.h"

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QThread>
#include <QTimer>
#include <QVector>

#include <deque>
#include <functional>
#include <memory>
#include <optional>

namespace AetherSDR {

class DaxIqChannelLease;
class EscWorker;
class PanadapterModel;
class RadioModel;
class SliceModel;

// Auto ESC (#8354): borrows the IQ of both antennas, lets EscAutopilot work out
// the setting on a thread of its own, and is the only one that writes it.
//
// It lets go, and says why, as soon as anybody else changes ESC or DIV, and
// gives back all it borrowed. It never turns ESC on again by itself.
class DiversityModel : public QObject {
    Q_OBJECT
public:
    explicit DiversityModel(RadioModel& radio, QObject* parent = nullptr);
    ~DiversityModel() override;

    // Gives the slice to work on. Asked when it is turned on.
    void setSliceSource(std::function<SliceModel*()> source) { m_source = std::move(source); }

    [[nodiscard]] bool canPair() const;  // whether DIV can be switched here
    [[nodiscard]] QString reasonAgainst() const;  // empty if it can be turned on
    [[nodiscard]] bool isOn() const { return m_on; }
    void setOn(bool on);
    // Why it went off by itself, until it is used again.
    [[nodiscard]] QString lastNote() const { return m_note; }

    enum class Activity { Off, Starting, Settling, Measuring, Steering, NoSignal, Held, TooFar };
    [[nodiscard]] Activity activity() const;
    // Estimated, over the first antenna alone; only while steering.
    [[nodiscard]] std::optional<double> gainDb() const { return m_gainDb; }
    // The slice it works on, or would: of a diversity pair the main one.
    [[nodiscard]] SliceModel* slice() const;
    [[nodiscard]] QString antenna(bool second) const;

    // The last minute, oldest first; empty entries while it wasn't measuring.
    static constexpr int kSampleMs = 500;
    static constexpr int kSamples = 120;
    struct Sample {
        EscAutopilot::Picture picture;  // the map only in latest()
        double phaseRad{0.0};           // as the radio had it
        double gain{0.0};
    };
    [[nodiscard]] const std::deque<std::optional<Sample>>& history() const { return m_history; }
    [[nodiscard]] const std::optional<Sample>& latest() const { return m_latest; }

signals:
    void changed();
    void sampled();  // history() and latest() moved on

private:
    struct Write {
        double value;
        qint64 atMs;
    };
    [[nodiscard]] SliceModel* partner(const SliceModel& slice) const;
    [[nodiscard]] QString reasonForRadio() const;
    [[nodiscard]] QString reasonFor(const SliceModel* slice) const;
    [[nodiscard]] QList<int> freeChannels() const;
    [[nodiscard]] int rateFor(double offsetHz) const;  // 0: too far away
    [[nodiscard]] double offsetHz() const;
    [[nodiscard]] double widestHz() const;

    void start(SliceModel* slice);
    void borrowSecond();
    void secondReady(const QString& sourceId);
    void stop();
    void letGo(const QString& why);
    void spotChanged();
    void beginSpot();
    void tick();
    void sample();
    void apply(double phaseRad, double gain, bool test);
    void escSeen(double value, QList<Write>& writes);

    RadioModel& m_radio;
    std::function<SliceModel*()> m_source;
    QThread m_thread;
    EscWorker* m_worker;  // lives on m_thread
    std::unique_ptr<DaxIqChannelLease> m_leases[2];
    int m_channels[2]{0, 0};
    int m_previousRates[2]{0, 0};
    QObject* m_links{nullptr};  // every connection of this run

    QPointer<SliceModel> m_slice;
    QPointer<SliceModel> m_second;
    QPointer<PanadapterModel> m_pan;
    bool m_on{false};
    bool m_secondHeld{false};
    bool m_held{false};
    bool m_stale{false};   // ESC may not be what the worker thinks
    bool m_tooFar{false};
    bool m_testing{false};
    bool m_writing{false};
    int m_rate{0};
    int m_run{0};
    double m_centerMhz{0.0};
    EscAutopilot::Setting m_kept;  // the last that wasn't a test
    QList<Write> m_phaseWrites;
    QList<Write> m_gainWrites;
    std::optional<EscAutopilot::State> m_state;
    std::optional<double> m_gainDb;
    std::deque<std::optional<Sample>> m_history;
    std::optional<Sample> m_latest;
    std::optional<EscAutopilot::Picture> m_fresh;
    qint64 m_sampledMs{0};
    QString m_note;
    QTimer m_tick;
    QElapsedTimer m_clock;
    qint64 m_heardMs[2]{0, 0};
    qint64 m_feedFromMs{0};
};

} // namespace AetherSDR
