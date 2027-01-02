#pragma once

#include "core/EscAutopilot.h"
#include "core/RadioSettingsScope.h"
#include "models/EscMemory.h"

#include <QElapsedTimer>
#include <QJsonObject>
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

    // Where the beam points, if that is known. Asked when a setting is kept or
    // looked up.
    void setHeadingSource(std::function<std::optional<double>(const QString& band)> source) { m_heading = std::move(source); }

    [[nodiscard]] bool canPair() const;  // whether DIV can be switched here
    [[nodiscard]] QString reasonAgainstPairing() const;
    [[nodiscard]] QString reasonAgainst() const;  // empty if it can be turned on
    [[nodiscard]] bool isOn() const { return m_on; }
    [[nodiscard]] bool isSecondAlone() const { return m_secondAlone; }
    void setOn(bool on);
    // Whether it began here with what worked last time.
    [[nodiscard]] bool isRecalled() const { return m_recalled; }
    // The better antenna alone instead of its own choice, to compare.
    [[nodiscard]] bool canCompare() const;
    [[nodiscard]] bool isComparing() const { return m_comparing; }
    void setComparing(bool on);
    // The panadapter shows the second antenna's picture instead of its own.
    [[nodiscard]] bool canShowSecond() const { return m_on && m_secondHeld; }
    [[nodiscard]] bool isSecondShown() const { return m_secondShown; }
    void setSecondShown(bool on);
    // Before one takes the place of a slice there: gives back mute and ESC.
    void makeWayForExternalReceiver(const QString& panId);
    [[nodiscard]] QString panId() const;  // it works on, while on
    // Why it went off by itself, until it is used again.
    [[nodiscard]] QString lastNote() const { return m_note; }

    enum class Activity { Off, Starting, Settling, Measuring, Steering, NoSignal, Held, TooFar };
    [[nodiscard]] Activity activity() const;
    // Held, and not because of a transmission.
    [[nodiscard]] bool isProfileLoading() const;
    // Held while TX Linearity listens to its sampler input.
    [[nodiscard]] bool isReceiverLent() const;

    // TX Linearity uses the same panadapter's IQ, and borrows its receiver while
    // the operator transmits. Auto ESC waits meanwhile and goes on as it was.
    using LeaseSource = std::function<std::shared_ptr<DaxIqChannelLease>(const QString& panId)>;
    void setLinearity(LeaseSource lease, std::function<std::optional<QString>(const QString& panId)> awayFrom);
    [[nodiscard]] std::shared_ptr<DaxIqChannelLease> lease(const QString& panId) const;
    // Estimated, over the first antenna alone; only while steering.
    [[nodiscard]] std::optional<double> gainDb() const { return m_gainDb; }
    // The slice it works on, or would: of a diversity pair the main one.
    [[nodiscard]] SliceModel* slice() const;
    [[nodiscard]] QString antenna(bool second) const;
    [[nodiscard]] SliceModel* linkedSlice() const;  // the other one of that pair

    // ESC by hand, or off again. Off ends Auto ESC too, and both antennas play.
    void setEscOn(bool on);

    // Auto Level: without ESC, both ears equally loud in the PC audio. In the
    // radio it changes only L/R, see putFirstInItsEar(). It waits while the two ears aren't the two antennas,
    // and lets go when the operator moves the volume or L/R of one of them.
    struct LevelMatch {
        std::function<void(bool on)> run;
        std::function<void()> restart;
        std::function<double()> leftDb;  // now; the right side gets the opposite
        std::function<bool()> appSetsSound;  // as SPLIT does: not the operator
    };
    void setLevelMatch(LevelMatch match) { m_match = std::move(match); }
    [[nodiscard]] bool isAutoLevelOn() const { return m_autoLevel; }
    void setAutoLevelOn(bool on);
    [[nodiscard]] QString reasonAgainstAutoLevel() const;  // or why it waits
    // What an antenna is turned up by, while it works.
    [[nodiscard]] std::optional<double> autoLevelDb(bool second) const;
    [[nodiscard]] QString autoLevelNote() const { return m_levelNote; }  // why it let go just now

    // What the radio's S-meters say of both antennas while ESC is off.
    struct Level {
        qint64 atMs{0};  // steady_clock
        float firstDbm{0.0f};
        float secondDbm{0.0f};
    };
    static constexpr qint64 kLevelsMs = 30000;
    [[nodiscard]] const std::deque<Level>& levels() const { return m_levels; }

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
    void leveled();  // levels() did

private:
    // Phase or gain: what the radio has reported, and what we sent since.
    struct EscValue {
        struct Write {
            double value;
            qint64 atMs;
        };
        double reported{0.0};
        QList<Write> sent;
        [[nodiscard]] double wanted() const { return sent.isEmpty() ? reported : sent.last().value; }
        void send(double value, qint64 nowMs);
        bool isOurs(double value, qint64 nowMs);
        void forgetOld(qint64 nowMs);
    };
    [[nodiscard]] SliceModel* partner(const SliceModel& slice) const;
    [[nodiscard]] QString reasonForRadio() const;
    // A KiwiSDR in place of a slice there: its sound has nothing to do with the
    // antennas, and ESC is kept off.
    [[nodiscard]] bool externalReceiverOn(const QString& panId) const;
    [[nodiscard]] QString reasonFor(const SliceModel* slice) const;
    [[nodiscard]] QList<int> freeChannels() const;
    [[nodiscard]] int rateFor(double offsetHz) const;  // 0: too far away
    [[nodiscard]] double offsetHz() const;  // where it listens, so with RIT
    [[nodiscard]] double widestHz() const;

    void start(SliceModel* slice);
    void setRate(int rate);
    bool isAway(const QString& panId);  // its receiver, or the samples still are
    bool away();                        // that of this run
    void borrowSecond();
    void secondReady(const QString& sourceId);
    void stop(bool escStaysOff = false);
    void letGo(const QString& why);
    // What is borrowed stands in the radio's settings meanwhile. If the program
    // ends before giving it back, the radio brings it along at the next
    // connection, as a panadapter on screen: then it is given back there.
    // What to give back after a crash, and where. False if it can't be stored.
    [[nodiscard]] QJsonObject borrowed() const;
    bool noteBorrowed();
    bool forgetBorrowed();
    void keepNoteCurrent();
    // What ESC was set to last, for the next time here.
    std::optional<EscAutopilot::Setting> recall();
    void learn();
    void storeLearned();
    void giveBackLeftovers();
    // Turned off while a profile loads, when the radio is told nothing.
    void giveBackOwed();
    void givePanBack(PanadapterModel* given, int channel, int back);
    bool isShared() const;  // with TX Linearity
    int wantedRate() const;
    void followSharing();
    // The main slice plays again, with ESC.
    void playMain(SliceModel* main, SliceModel* second);
    // Each antenna in its own ear, when ESC is to stay off.
    void playBoth(SliceModel* main, SliceModel* second);
    bool followCenter(double centerMhz);  // false: not on any more
    void spotChanged();
    void beginSpot(std::optional<EscAutopilot::Setting> start = std::nullopt);
    void followBeam();
    void tick();
    void sample();
    void apply(const EscAutopilot::Setting& setting, bool test);
    // The second antenna alone: the radio plays the linked slice only with ESC
    // off, so then the main one is muted and the linked one takes its place.
    void playSecond(bool on);
    void keepSound();
    void correctOnce(SliceModel* main);
    void setEsc(SliceModel& main, bool on);
    void noteLevel(int sliceId, float dbm);
    void followPair(SliceModel* main, SliceModel* second);
    // The radio leaves the second slice muted at level 50 when ESC goes off.
    void soundAfterEsc(SliceModel* main);
    void watchEsc(SliceModel* slice);
    void watchSound(SliceModel* slice);
    void followAutoLevel();
    QString reasonAgainstTwoEars() const;
    bool firstInTheMiddle() const;
    SliceModel* heardPair() const;  // its first slice
    void putFirstInItsEar();
    void keepEars(SliceModel* second);
    [[nodiscard]] bool escByOthers() const;
    void sendEsc(double phaseRad, double gain);
    void escChangedByHand();

    RadioModel& m_radio;
    std::function<SliceModel*()> m_source;
    [[nodiscard]] std::optional<double> heading() const;
    std::function<std::optional<double>(const QString& band)> m_heading;
    QThread m_thread;
    EscWorker* m_worker;  // lives on m_thread
    std::shared_ptr<DaxIqChannelLease> m_leases[2];
    LeaseSource m_otherLease;
    std::function<std::optional<QString>(const QString&)> m_awayFrom;
    QString m_awayPan;
    qint64 m_awayUntilMs{0};
    bool m_lent{false};        // at the last tick
    bool m_stayedAway{false};  // since it last ran
    int m_channels[2]{0, 0};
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
    bool m_comparing{false};
    bool m_writing{false};
    bool m_settingEsc{false};
    std::optional<qint64> m_sharedMs;  // last shared with TX Linearity
    QPointer<QObject> m_panLate;    // see givePanBack()
    QPointer<QObject> m_soundLate;  // see correctOnce()
    QPointer<QObject> m_soundOnce;  // soundAfterEsc() waits
    QPointer<SliceModel> m_levelMain;
    QPointer<SliceModel> m_levelSecond;
    QString m_levelAntennas[2];
    double m_levelMhz{0.0};
    std::optional<std::pair<qint64, float>> m_firstLevel;
    std::deque<Level> m_levels;
    LevelMatch m_match;
    QTimer m_levelTick;
    bool m_autoLevel{false};
    bool m_leveling{false};   // and it works
    QList<QPointer<SliceModel>> m_earsKept;  // second slices of the pairs whose L/R stays as it is
    qint64 m_middleSinceMs{-1};
    bool m_matching{false};   // soundAfterEsc() or correctOnce() is writing
    QString m_levelNote;
    QTimer m_levelNoteTimer;
    bool m_secondAlone{false};
    bool m_secondShown{false};
    bool m_wasShown{false};  // in this run: then its width is no longer ours
    int m_soundPan{50};       // of the main slice, before
    bool m_soundMuted{false};
    qint64 m_soundUntilMs{0}; // while the radio may still move it
    qint64 m_escUntilMs{0};   // while it may still report what ESC was before
    int m_rate{0};
    int m_run{0};
    double m_centerMhz{0.0};
    QString m_mainAntenna;   // the radio repeats them unchanged
    QString m_secondAntenna;
    int m_secondGain{0};  // its panadapter was set up with
    QString m_panAntenna;
    int m_panGain{0};
    double m_askedMhz{0.0};  // for the second antenna's IQ
    RadioSettingsScope m_scope;    // a slice or radio may be gone when it is stored
    QJsonObject m_noted;
    QJsonObject m_seenNote;
    QString m_place;
    bool m_recalled{false};
    std::optional<double> m_beam;  // the direction the setting belongs to
    bool m_turning{false};
    double m_turnedTo{0.0};
    qint64 m_turnedMs{0};
    qint64 m_steeringSinceMs{0};
    struct Learned {
        QString place;
        std::optional<double> heading;
        EscMemory::Entry entry;
    };
    std::optional<Learned> m_learned;
    EscAutopilot::Setting m_kept;  // the last that wasn't a test
    EscValue m_phase;
    EscValue m_gain;
    std::optional<EscAutopilot::State> m_state;
    std::optional<double> m_gainDb;
    std::deque<std::optional<Sample>> m_history;
    std::optional<Sample> m_latest;
    std::optional<EscAutopilot::Picture> m_fresh;
    qint64 m_sampledMs{0};
    QString m_note;
    QTimer m_tick;
    QTimer m_leftovers;
    struct Owed {
        QPointer<SliceModel> main;
        QPointer<SliceModel> second;
        QPointer<PanadapterModel> pan;  // null: nothing to unbind
        int channel{0};
        int panChannel{0};
        bool alone{false};
        bool both{false};               // and ESC is to stay off
        bool test{false};               // these two were a test, `kept` is not
        float phaseRad{0.0f};
        float gain{0.0f};
        EscAutopilot::Setting kept;
    };
    std::optional<Owed> m_owed;
    QTimer m_payBack;
    QElapsedTimer m_clock;
    qint64 m_heardMs[2]{0, 0};  // what it can use
    QString m_unusable;         // why what came last was not
    qint64 m_feedFromMs{0};
};

} // namespace AetherSDR
