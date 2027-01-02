#pragma once

#include "core/backends/hl2/Hl2DbReference.h"
#include "core/backends/hl2/Hl2PsPowerMeter.h"
#include "core/dsp/WdspChannel.h"

#include <QMetaType>
#include <QObject>
#include <QString>
#include <QVariantMap>

#include <complex>
#include <functional>
#include <optional>
#include <vector>

class QTimer;

namespace AetherSDR::hl2 {

class Hl2TxDsp;

struct Hl2PureSignalStatus {
    quint64 generation = 0;
    bool available = false;
    QString unavailableReason;
    bool enabled = false;
    bool autoCalibrate = false;
    bool autoAttenuate = true;
    bool calibrating = false;
    bool singleCalibrating = false;
    bool correcting = false;
    int fileError = 0;
    int feedbackLevel = 0;
    int calibrationCount = 0;
    int engineState = 0;
    int attenuationDb = 31;
    int feedbackLimit = 0;
    double maxTx = 0.0;
    bool keyed = false;
    bool measureOnly = false;
};

[[nodiscard]] QVariantMap pureSignalStatusFields(const Hl2PureSignalStatus& s);

struct Hl2PsGain {
    static constexpr int kAttMin = -28;
    static constexpr int kAttMax = 31;
    static constexpr int kWindowLow = 128;
    static constexpr int kWindowHigh = 181;
    static constexpr int kScale = 256;
    static constexpr int kMaxStepDb = 10;

    [[nodiscard]] static int clampAtt(int att) noexcept
    {
        return att < kAttMin ? kAttMin : (att > kAttMax ? kAttMax : att);
    }
    [[nodiscard]] static bool inWindow(int fb) noexcept
    {
        return fb > kWindowLow && fb <= kWindowHigh;
    }
    [[nodiscard]] static int stepDb(int fb) noexcept;
    [[nodiscard]] static int limit(int att, int fb) noexcept
    {
        if (att >= kAttMax && fb > kWindowHigh) { return 1; }
        if (att <= kAttMin && fb > 0 && fb <= kWindowLow) { return -1; }
        return 0;
    }
    [[nodiscard]] static int lnaGainDbForAtt(int att) noexcept { return 19 - att; }
};

// The two figures between the feedback input and the amplifier output.
struct Hl2PsSamplerPath {
    static constexpr double kDefaultCouplingDb = 55.0;
    double portLossDb{0.0};                 // feedback port to the J19 reference point
    double couplingDb{kDefaultCouplingDb};  // the sampler's coupling factor
};

// Feedback dBFS to dBm at the amplifier output: the receive reference at the
// gain PureSignal commands while keyed (19 - att), plus port loss and coupling.
// Not valid while the gateware's cw_on forces -12 dB; the meter refuses those.
[[nodiscard]] inline double hl2PsOutputDbm(double dbfs, int attDb, Hl2DbReference reference,
                                           const Hl2PsSamplerPath& path) noexcept
{
    reference.setLnaGainDb(Hl2PsGain::lnaGainDbForAtt(attDb));
    return reference.toDbm(dbfs) + path.portLossDb + path.couplingDb;
}

class Hl2PsMeasuredAt {
public:
    void observe(bool feedbackFresh, int attempts, int attNow) noexcept
    {
        if (feedbackFresh && m_attempts && attempts != *m_attempts) { m_att = attNow; }
        m_attempts = attempts;
    }
    [[nodiscard]] int limit(int attNow, int fb) const noexcept
    {
        return m_att && *m_att == attNow ? Hl2PsGain::limit(attNow, fb) : 0;
    }
    void reset() noexcept
    {
        m_att.reset();
        m_attempts.reset();
    }

private:
    std::optional<int> m_att;
    std::optional<int> m_attempts;
};

struct Hl2PsOverload {
    [[nodiscard]] static bool next(bool current, bool psEnabled, bool keyedWholeWindow,
                                   bool overloadInWindow) noexcept
    {
        if (!psEnabled) { return false; }
        return keyedWholeWindow ? overloadInWindow : current;
    }
};

class Hl2PsController {
public:
    enum class Mode {
        Off,
        Auto,
        Single,
        Hold,
        Restoring,
    };
    enum EngineState {
        LReset, LWait, LMoxDelay, LSetup, LCollect, MoxCheck, LCalc, LDelay, LStayOn, LTurnOn
    };

    struct Flags {
        bool reset = false, mancal = false, automode = false, turnon = false;
        bool operator==(const Flags&) const = default;
    };
    struct Report {
        int state = LReset;
        bool correcting = false;
        int feedbackLevel = 0;
        bool feedbackFresh = false;
        int attempts = 0;
    };
    struct Step {
        std::optional<Flags> flags;
        std::optional<int> attenuationDb;
    };

    static constexpr int kSingleAttempts = 3;
    static constexpr int kSingleGainMoves = 5;

    void selectOff();
    void selectAuto();
    void selectSingle();
    void selectRestoring();
    void stopAuto(bool correctionHeld);
    void reset();

    void setAutoAttenuate(bool on) { m_autoAttenuate = on; }
    void setAttenuationDb(int att) { m_att = Hl2PsGain::clampAtt(att); }

    Step step(const Report& r);

    [[nodiscard]] Mode mode() const noexcept { return m_mode; }
    [[nodiscard]] int attenuationDb() const noexcept { return m_att; }
    [[nodiscard]] bool autoAttenuate() const noexcept { return m_autoAttenuate; }
    [[nodiscard]] bool calibrating() const noexcept
    {
        return m_mode == Mode::Auto || m_mode == Mode::Single;
    }

private:
    void select(Mode m);
    [[nodiscard]] static Flags flagsFor(Mode m) noexcept;
    [[nodiscard]] std::optional<int> gainMove(const Report& r);

    Mode m_mode = Mode::Off;
    std::optional<Flags> m_pending;
    bool m_autoAttenuate = true;
    int m_att = Hl2PsGain::kAttMax;
    std::optional<int> m_lastAttempts;
    bool m_settling = false;
    bool m_sawActive = false;
    bool m_collected = false;
    int m_singleStarts = 0;
    int m_singleGainMoves = 0;
};

class Hl2PureSignal : public QObject {
    Q_OBJECT

public:
    static constexpr double kHwPeak = 0.233;
    static constexpr double kMoxDelaySec = 0.2;
    static constexpr double kLoopDelaySec = 0.0;
    static constexpr double kTxDelaySec = 150e-9;
    static constexpr int kTickMs = 100;
    static constexpr std::size_t kFeedChunk = 512;

    explicit Hl2PureSignal(Hl2TxDsp* tx, QObject* parent = nullptr);
    ~Hl2PureSignal() override;

    void setTxGainSink(std::function<void(int db)> sink) { m_txGainSink = std::move(sink); }

    void feed(const std::vector<std::complex<float>>& txRef,
              const std::vector<std::complex<float>>& feedback,
              const Hl2PsFeedContext& context = {});

    [[nodiscard]] bool isEnabled() const noexcept { return m_enabled; }
    [[nodiscard]] bool isMeasureOnly() const noexcept { return m_measureOnly; }

public slots:
    void setEnabled(bool on, quint64 generation = 0);
    void setKeyed(bool keyed);
    void setFeedbackRateHz(int hz);
    void setAutoCalibrate(bool on);
    void calibrateOnce();
    void resetCorrection();
    void setAutoAttenuate(bool on);
    void setAttenuationDb(int att);
    void saveCorrection(const QString& path);
    void restoreCorrection(const QString& path);
    void setAvailability(bool available, const QString& reason);
    // The wire on, the samples collected, the WDSP controller held Off at a
    // fixed attenuation: nothing is fitted or applied.
    void setMeasureOnly(bool on, int att);

signals:
    void statusChanged(const AetherSDR::hl2::Hl2PureSignalStatus& status);
    // Every finished feedback window while enabled and keyed, valid or refused.
    void feedbackWindow(const AetherSDR::hl2::Hl2PsPowerWindow& window);

private:
    friend struct Hl2PureSignalTestAccess;
    void onTick();
    WdspChannel* channel();
    void seedChannel(WdspChannel* ch);
    void startController();
    void flushFeed();
    void pumpIdle(WdspChannel* ch);
    void applyAttenuation(int att);
    [[nodiscard]] int currentAttenuationDb() const noexcept;
    void publish();

    Hl2TxDsp* m_tx;
    QTimer* m_timer = nullptr;
    Hl2PsController m_ctl;
    std::function<void(int)> m_txGainSink;
    bool m_enabled = false;
    bool m_wantAuto = false;
    bool m_keyed = false;
    WdspChannel::PureSignalInfo m_lastInfo;
    quint64 m_generation = 0;
    Hl2PsMeasuredAt m_measured;
    bool m_available = false;
    QString m_unavailableReason;
    int m_feedbackRateHz = 48000;
    unsigned long long m_seededGeneration = 0;
    std::vector<double> m_txBuf;
    std::vector<double> m_rxBuf;
    std::size_t m_fill = 0;
    Hl2PureSignalStatus m_last;
    bool m_havePublished = false;
    bool m_measureOnly = false;
    int m_measureAtt = Hl2PsGain::kAttMax;
    Hl2PsPowerMeter m_meter;
};

}

Q_DECLARE_METATYPE(AetherSDR::hl2::Hl2PureSignalStatus)
Q_DECLARE_METATYPE(AetherSDR::hl2::Hl2PsPowerWindow)
