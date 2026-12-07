#pragma once

#include <cstdint>

#include "core/backends/hl2/Hl2BandscopeHeadroom.h"

namespace AetherSDR::hl2 {

enum class AutoGainWindow {
    Void,
    Clean,
    Marginal,
    Hot
};

enum class AutoGainReason {
    Disarmed,
    Warmup,
    Keyed,
    UnkeyHoldoff,
    Void,
    Stale,
    Cooldown,
    AttackHot,
    AttackMarginal,
    AtFloor,
    Dwell,
    ReleaseHold,
    HeadroomHold,
    HeadroomAbsent,
    Release,
    Idle
};

struct AutoGainConfig {
    int minSamples = 4;
    int hotNumerator = 1;
    int hotDenominator = 2;

    int firstStepHotDb = 6;
    int firstStepMarginalDb = 3;
    int attackStepDb = 3;
    std::int64_t quietPeriodMs = 3000;
    std::int64_t attackCooldownMs = 200;

    int releaseStepDb = 1;
    std::int64_t releaseIntervalMs = 500;
    std::int64_t releaseDwellMs = 3000;

    std::int64_t probeConfirmMs = 0;

    bool tripFloorBindsRelease = true;

    bool requireHeadroomToRelease = false;

    double releaseHeadroomMarginDb = 0.0;

    double headroomBiasDb = 0.0;

    bool headroomRailAttacks = false;

    int maxOffsetDb = 26;

    std::int64_t unkeyHoldoffMs = 300;
    std::int64_t stalenessMs = 1000;
    int warmupWindows = 3;
    std::int64_t floorAlarmMs = 10000;

    int tripMarginDb = 2;
    int tripMarginGrowthDb = 1;
    int tripMarginMaxDb = 4;
    std::int64_t tripForgetMs = 300000;
    std::int64_t tripBackoffWindowMs = 60000;
    std::int64_t dwellBackoffMaxMs = 30000;

    friend constexpr bool operator==(const AutoGainConfig&,
                                     const AutoGainConfig&) noexcept = default;
};

[[nodiscard]] constexpr AutoGainConfig binaryHighLowConfig(
    int lowOffsetDb = 26, std::int64_t holdMs = 60000) noexcept
{
    AutoGainConfig c;
    c.maxOffsetDb = lowOffsetDb;
    c.firstStepHotDb = lowOffsetDb;
    c.firstStepMarginalDb = lowOffsetDb;
    c.attackStepDb = lowOffsetDb;
    c.releaseStepDb = lowOffsetDb;
    c.releaseDwellMs = holdMs;
    c.releaseIntervalMs = 0;
    c.tripMarginDb = 0;
    c.tripMarginGrowthDb = 0;
    c.tripMarginMaxDb = 0;
    c.dwellBackoffMaxMs = holdMs;
    return c;
}

[[nodiscard]] constexpr AutoGainConfig probingReleaseConfig(
    std::int64_t baseProbeIntervalMs = 30000,
    std::int64_t maxProbeIntervalMs = 480000,
    std::int64_t probeConfirmMs = 3000) noexcept
{
    AutoGainConfig c;
    c.firstStepHotDb = 6;
    c.firstStepMarginalDb = 6;
    c.attackStepDb = 6;
    c.releaseStepDb = 6;
    c.maxOffsetDb = 24;

    c.releaseDwellMs = baseProbeIntervalMs;
    c.dwellBackoffMaxMs = maxProbeIntervalMs;
    c.probeConfirmMs = probeConfirmMs;
    c.releaseIntervalMs = probeConfirmMs;

    c.tripFloorBindsRelease = false;
    c.tripMarginDb = 0;
    c.tripMarginGrowthDb = 0;
    c.tripMarginMaxDb = 0;

    c.tripBackoffWindowMs = maxProbeIntervalMs * 2;
    c.tripForgetMs = 3600000;
    return c;
}

inline constexpr std::int64_t kBandscopeProbeConfirmMs = 30000;

[[nodiscard]] inline AutoGainConfig bandscopeReleaseConfig(
    double headroomBiasDb,
    double releaseHeadroomMarginDb = 2.0) noexcept
{
    AutoGainConfig c = probingReleaseConfig();
    c.probeConfirmMs = kBandscopeProbeConfirmMs;
    c.requireHeadroomToRelease = true;
    c.headroomBiasDb = headroomBiasDb;
    c.releaseHeadroomMarginDb = releaseHeadroomMarginDb;
    c.headroomRailAttacks = true;
    return c;
}

inline constexpr std::int64_t kElapsedCapMs = 1'000'000'000;

struct AutoGainState {
    int offsetDb = 0;
    int tripOffsetDb = -1;
    int tripMarginDb = 0;
    bool releasedSinceTrip = false;
    std::int64_t dwellRequiredMs = 0;
    std::int64_t cleanMs = 0;
    std::int64_t sinceAttackMs = kElapsedCapMs;
    std::int64_t sinceReleaseMs = kElapsedCapMs;
    std::int64_t sinceValidMs = 0;
    std::int64_t sinceTripMs = 0;
    std::int64_t atFloorHotMs = 0;
    int warmupRemaining = 0;
    bool stale = false;
    bool floorAlarmed = false;
};

struct AutoGainObservation {
    int samples = 0;
    int overloadSamples = 0;
    std::int64_t elapsedMs = 0;
    bool keyed = false;
    std::int64_t msSinceUnkey = -1;
    int availableOffsetDb = 60;
    bool resetWarmup = false;
    bool baselineMoved = false;
    bool bandChanged = false;

    HeadroomObservation headroom;
};

struct AutoGainAction {
    int deltaDb = 0;
    AutoGainState next;
    AutoGainReason reason = AutoGainReason::Idle;
    bool warnFloorOnce = false;
    bool holdWarning = false;
};

[[nodiscard]] constexpr AutoGainWindow classifyWindow(int samples,
                                                      int overloadSamples,
                                                      const AutoGainConfig& cfg) noexcept
{
    if (samples < cfg.minSamples || samples <= 0) {
        return AutoGainWindow::Void;
    }
    const int over = overloadSamples < 0 ? 0
                   : (overloadSamples > samples ? samples : overloadSamples);
    if (over == 0) {
        return AutoGainWindow::Clean;
    }
    if (static_cast<std::int64_t>(over) * cfg.hotDenominator
        > static_cast<std::int64_t>(samples) * cfg.hotNumerator) {
        return AutoGainWindow::Hot;
    }
    return AutoGainWindow::Marginal;
}

namespace detail {

constexpr std::int64_t addMs(std::int64_t a, std::int64_t b) noexcept
{
    const std::int64_t sum = a + (b < 0 ? 0 : b);
    return sum > kElapsedCapMs ? kElapsedCapMs : sum;
}

constexpr int clampInt(int lo, int v, int hi) noexcept
{
    return v < lo ? lo : (v > hi ? hi : v);
}

}

[[nodiscard]] constexpr AutoGainAction autoGainStep(const AutoGainState& state,
                                                    const AutoGainObservation& obs,
                                                    const AutoGainConfig& cfg) noexcept
{
    AutoGainAction out;
    AutoGainState next = state;

    next.sinceAttackMs = detail::addMs(next.sinceAttackMs, obs.elapsedMs);
    next.sinceReleaseMs = detail::addMs(next.sinceReleaseMs, obs.elapsedMs);
    if (next.tripOffsetDb >= 0) {
        next.sinceTripMs = detail::addMs(next.sinceTripMs, obs.elapsedMs);
    }

    if (obs.bandChanged) {
        next.tripOffsetDb = -1;
        next.tripMarginDb = 0;
        next.sinceTripMs = 0;
        next.dwellRequiredMs = 0;
        next.releasedSinceTrip = false;
    }
    if (obs.baselineMoved) {
        next.tripOffsetDb = -1;
        next.tripMarginDb = 0;
        next.sinceTripMs = 0;
        next.dwellRequiredMs = 0;
        next.releasedSinceTrip = false;
    }
    if (obs.resetWarmup) {
        next.warmupRemaining = cfg.warmupWindows;
        next.cleanMs = 0;
    }

    const int ceiling = detail::clampInt(0,
        cfg.maxOffsetDb < obs.availableOffsetDb ? cfg.maxOffsetDb : obs.availableOffsetDb,
        cfg.maxOffsetDb);
    if (next.offsetDb > ceiling) {
        out.deltaDb = ceiling - next.offsetDb;
        next.offsetDb = ceiling;
    }
    out.holdWarning = next.offsetDb > 0;

    if (obs.keyed) {
        next.warmupRemaining = cfg.warmupWindows;
        next.cleanMs = 0;
        next.sinceValidMs = 0;
        out.next = next;
        out.reason = AutoGainReason::Keyed;
        return out;
    }
    if (obs.msSinceUnkey >= 0 && obs.msSinceUnkey < cfg.unkeyHoldoffMs) {
        next.warmupRemaining = cfg.warmupWindows;
        next.cleanMs = 0;
        next.sinceValidMs = 0;
        out.next = next;
        out.reason = AutoGainReason::UnkeyHoldoff;
        return out;
    }

    AutoGainWindow w = classifyWindow(obs.samples, obs.overloadSamples, cfg);

    if (cfg.headroomRailAttacks && obs.headroom.railed()
        && w == AutoGainWindow::Clean) {
        w = AutoGainWindow::Marginal;
    }

    if (w == AutoGainWindow::Void) {
        next.sinceValidMs = detail::addMs(next.sinceValidMs, obs.elapsedMs);
        next.stale = next.sinceValidMs >= cfg.stalenessMs;
        out.next = next;
        out.reason = next.stale ? AutoGainReason::Stale : AutoGainReason::Void;
        return out;
    }
    next.sinceValidMs = 0;
    next.stale = false;

    if (next.warmupRemaining > 0) {
        --next.warmupRemaining;
        out.next = next;
        out.reason = AutoGainReason::Warmup;
        return out;
    }

    if (w == AutoGainWindow::Hot || w == AutoGainWindow::Marginal) {
        next.cleanMs = 0;

        const bool probeInFlight = cfg.probeConfirmMs > 0 && next.releasedSinceTrip;
        if (next.tripOffsetDb < 0 || next.offsetDb >= next.tripOffsetDb
            || probeInFlight) {
            const bool repeat = next.tripOffsetDb >= 0
                             && next.releasedSinceTrip
                             && next.sinceTripMs <= cfg.tripBackoffWindowMs;
            if (next.offsetDb > next.tripOffsetDb) {
                next.tripOffsetDb = next.offsetDb;
            }
            next.sinceTripMs = 0;
            next.releasedSinceTrip = false;
            if (repeat) {
                next.tripMarginDb = next.tripMarginDb + cfg.tripMarginGrowthDb;
                if (next.tripMarginDb > cfg.tripMarginMaxDb) {
                    next.tripMarginDb = cfg.tripMarginMaxDb;
                }
                const std::int64_t base = next.dwellRequiredMs > 0 ? next.dwellRequiredMs
                                                                   : cfg.releaseDwellMs;
                const std::int64_t cap = cfg.dwellBackoffMaxMs > base ? cfg.dwellBackoffMaxMs
                                                                      : base;
                next.dwellRequiredMs = base * 2 > cap ? cap : base * 2;
            } else {
                next.tripMarginDb = cfg.tripMarginDb;
            }
        }

        if (next.offsetDb >= ceiling) {
            next.atFloorHotMs = detail::addMs(next.atFloorHotMs, obs.elapsedMs);
            if (!next.floorAlarmed && next.atFloorHotMs >= cfg.floorAlarmMs) {
                next.floorAlarmed = true;
                out.warnFloorOnce = true;
            }
            out.next = next;
            out.reason = AutoGainReason::AtFloor;
            out.holdWarning = next.offsetDb > 0;
            return out;
        }
        next.atFloorHotMs = 0;

        if (next.sinceAttackMs < cfg.attackCooldownMs) {
            out.next = next;
            out.reason = AutoGainReason::Cooldown;
            return out;
        }

        const bool firstAfterQuiet = next.sinceAttackMs >= cfg.quietPeriodMs;
        int step = firstAfterQuiet
                     ? (w == AutoGainWindow::Hot ? cfg.firstStepHotDb
                                                 : cfg.firstStepMarginalDb)
                     : cfg.attackStepDb;
        if (step < 0) {
            step = 0;
        }
        const int room = ceiling - next.offsetDb;
        const int delta = step > room ? room : step;
        if (delta <= 0) {
            out.next = next;
            out.reason = AutoGainReason::Cooldown;
            return out;
        }
        next.offsetDb += delta;
        next.sinceAttackMs = 0;
        out.deltaDb += delta;
        out.next = next;
        out.reason = w == AutoGainWindow::Hot ? AutoGainReason::AttackHot
                                              : AutoGainReason::AttackMarginal;
        out.holdWarning = true;
        return out;
    }

    next.cleanMs = detail::addMs(next.cleanMs, obs.elapsedMs);
    next.atFloorHotMs = 0;
    next.floorAlarmed = false;

    if (next.tripOffsetDb >= 0 && next.sinceTripMs >= cfg.tripForgetMs) {
        next.tripOffsetDb = -1;
        next.tripMarginDb = 0;
        next.dwellRequiredMs = 0;
        next.releasedSinceTrip = false;
    }

    if (cfg.probeConfirmMs > 0 && next.releasedSinceTrip
        && next.sinceReleaseMs >= cfg.probeConfirmMs
        && next.cleanMs >= cfg.probeConfirmMs) {
        next.releasedSinceTrip = false;
        next.dwellRequiredMs = 0;
    }

    if (next.offsetDb <= 0) {
        out.next = next;
        out.reason = AutoGainReason::Idle;
        out.holdWarning = false;
        return out;
    }

    const int releaseFloor = (cfg.tripFloorBindsRelease && next.tripOffsetDb >= 0)
                               ? next.tripOffsetDb + next.tripMarginDb : 0;
    if (next.offsetDb <= releaseFloor) {
        out.next = next;
        out.reason = AutoGainReason::ReleaseHold;
        return out;
    }

    const std::int64_t dwell = next.dwellRequiredMs > 0 ? next.dwellRequiredMs
                                                        : cfg.releaseDwellMs;
    if (next.cleanMs < dwell) {
        out.next = next;
        out.reason = AutoGainReason::Dwell;
        return out;
    }
    if (next.sinceReleaseMs < cfg.releaseIntervalMs) {
        out.next = next;
        out.reason = AutoGainReason::Dwell;
        return out;
    }

    int step = cfg.releaseStepDb < 0 ? 0 : cfg.releaseStepDb;
    const int room = next.offsetDb - releaseFloor;
    const int delta = step > room ? room : step;
    if (delta <= 0) {
        out.next = next;
        out.reason = AutoGainReason::ReleaseHold;
        return out;
    }

    if (cfg.requireHeadroomToRelease) {
        if (!obs.headroom.isMeasurement()) {
            out.next = next;
            out.reason = AutoGainReason::HeadroomAbsent;
            return out;
        }
        if (!headroomLicensesStepDb(obs.headroom,
                                    static_cast<double>(delta),
                                    cfg.releaseHeadroomMarginDb,
                                    cfg.headroomBiasDb)) {
            out.next = next;
            out.reason = AutoGainReason::HeadroomHold;
            return out;
        }
    }
    next.offsetDb -= delta;
    next.sinceReleaseMs = 0;
    next.releasedSinceTrip = true;
    out.deltaDb -= delta;
    out.next = next;
    out.reason = AutoGainReason::Release;
    out.holdWarning = next.offsetDb > 0;
    return out;
}

}
