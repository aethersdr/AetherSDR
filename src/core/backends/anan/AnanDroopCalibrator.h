#pragma once

#include "core/backends/anan/AnanDroopCorrection.h"
#include "core/backends/anan/P2Protocol.h"
#include "core/RadioSettingsScope.h"

#include <QElapsedTimer>
#include <QMap>
#include <QMetaObject>
#include <QObject>
#include <QTimer>
#include <QVector>

#include <array>
#include <functional>
#include <utility>

namespace AetherSDR {

class AnanDroopCalibrator : public QObject {
    Q_OBJECT

public:
    struct Hooks {
        std::function<bool()> available;
        std::function<void(int)> requestRate;
        std::function<void(bool)> bypass;
        std::function<QString(const QMap<int, anan::DroopCorrectionTable>&)> apply;
    };
    explicit AnanDroopCalibrator(Hooks hooks = {}, QObject* parent = nullptr);
    void setLandedRate(int rateKsps) { m_landedRateKsps = rateKsps; }
    void onSpectrumFrame(const std::vector<float>& binsDbm);

    enum class Phase { Idle, WaitingForRateLanded, Settling, Sampling };

    [[nodiscard]] bool isRunning() const noexcept { return m_phase != Phase::Idle; }
    [[nodiscard]] int  rateIndex() const noexcept { return m_rateIdx; }
    [[nodiscard]] int  totalRates() const noexcept { return static_cast<int>(kRatesKsps.size()); }
    [[nodiscard]] bool hasResult() const { return !m_measuredTables.isEmpty(); }
    [[nodiscard]] const QMap<int, anan::DroopCorrectionTable>& measuredTables() const
    {
        return m_measuredTables;
    }

    using Curve = std::array<float, anan::kDroopCorrectionFftSize>;

    [[nodiscard]] static Curve medianPowerCurve(const QVector<Curve>& captures);

    [[nodiscard]] static float referenceLevel(const Curve& curve,
                                              float windowFraction = 0.15f);

    [[nodiscard]] static anan::DroopCorrectionTable computeCorrection(
        const Curve& curve, float referenceDb, float capDb = 90.0f);

    static constexpr const char* kFeature = "DroopCalibration";
    static constexpr int kSchemaVersion = 1;

    [[nodiscard]] static QMap<int, anan::DroopCorrectionTable> loadTables(
        const RadioSettingsScope& scope);

    [[nodiscard]] static QString saveTables(
        const RadioSettingsScope& scope,
        const QMap<int, anan::DroopCorrectionTable>& tables);

public slots:
    void start();

    void stop(bool restoreRate = true);

    void applyResult();

    void clear();

signals:
    void started();
    void progress(int rateIndex, int totalRates, int percent);
    void rateSampled(int rateKsps, int sampleCount);
    void finished(bool applied);
    void error(const QString& reason);

private slots:
    void advance();

private:
    void requestCurrentRate();
    void finishSweep(bool applied, bool restoreRate = true);
    void abortSweep(const QString& reason);
    [[nodiscard]] int currentTargetRateKsps() const;

    void setDspBypass(bool bypassed);

    static constexpr auto& kRatesKsps = anan::kDdc0RatesKsps;
    static constexpr int kSamplesPerRate = 8;
    static constexpr int kSampleSpacingMs = 300;
    static constexpr int kRateWaitTimeoutMs = 90'000;
    static constexpr int kPostLandSettleMs = 500;
    static constexpr int kPollIntervalMs = 200;
    static constexpr int kSampleStallTimeoutMs = 15'000;

    Hooks m_hooks;
    int m_landedRateKsps = 0;
    QTimer m_pollTimer;
    Phase m_phase = Phase::Idle;
    int m_rateIdx = -1;
    qint64 m_phaseStartedAtMs = 0;
    qint64 m_lastSampleAtMs = 0;
    QElapsedTimer m_clock;
    int m_originalRateKsps = 0;

    bool m_haveLatestFrame = false;
    Curve m_latestFrame{};
    QVector<Curve> m_pendingCaptures;
    QMap<int, anan::DroopCorrectionTable> m_measuredTables;
};

}
