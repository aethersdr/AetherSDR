// SliceModel::applyChanges emits the noise-blanker signals only on a real
// change (#7475), the way nbLevel already did. A backend may then echo its
// blanker state freely: an unchanged echo emits nothing, a changed one emits
// once, and the kind-precedence rules of the three-state blanker hold.
//
// Socket-free: a SliceModel and its signals, no backend and no radio.

#include "models/SliceModel.h"
#include "core/backends/NoiseBlankerKind.h"
#include "core/backends/SliceDelta.h"

#include <QCoreApplication>
#include <QSignalSpy>

#include <cstdio>
#include <optional>

using AetherSDR::NoiseBlankerFill;
using AetherSDR::NoiseBlankerKind;
using AetherSDR::SliceDelta;
using AetherSDR::SliceModel;

namespace {

int g_failed = 0;

void check(const char* what, bool ok)
{
    std::printf("  %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++g_failed;
}

struct Spies {
    explicit Spies(SliceModel& s)
        : on(&s, &SliceModel::nbChanged)
        , kind(&s, &SliceModel::nbKindChanged)
        , fill(&s, &SliceModel::nbFillChanged)
    {}
    void clear() { on.clear(); kind.clear(); fill.clear(); }
    QSignalSpy on;
    QSignalSpy kind;
    QSignalSpy fill;
};

void apply(SliceModel& s, std::optional<bool> nb, std::optional<NoiseBlankerKind> kind,
           std::optional<NoiseBlankerFill> fill = std::nullopt)
{
    SliceDelta d;
    d.nb = nb;
    d.nbKind = kind;
    d.nbFill = fill;
    s.applyChanges(d);
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    // ── nbFill ──────────────────────────────────────────────────────────────
    {
        SliceModel s(0);
        Spies spy(s);
        apply(s, std::nullopt, std::nullopt, AetherSDR::kDefaultNoiseBlankerFill);
        check("an unchanged nbFill echo emits nothing", spy.fill.count() == 0);
        apply(s, std::nullopt, std::nullopt, NoiseBlankerFill::MeanHold);
        check("a changed nbFill emits nbFillChanged exactly once",
              spy.fill.count() == 1
                  && spy.fill.first().at(0).value<NoiseBlankerFill>() == NoiseBlankerFill::MeanHold);
        spy.clear();
        apply(s, std::nullopt, std::nullopt, NoiseBlankerFill::MeanHold);
        check("repeating the new fill emits nothing", spy.fill.count() == 0);
        check("a fill-only delta touches neither nbChanged nor nbKindChanged",
              spy.on.count() == 0 && spy.kind.count() == 0);
    }

    // ── nb (the bool door) ──────────────────────────────────────────────────
    {
        SliceModel s(0);
        Spies spy(s);
        apply(s, false, std::nullopt);
        check("an unchanged nb=false echo on an Off slice emits nothing",
              spy.on.count() == 0 && spy.kind.count() == 0);
        apply(s, true, std::nullopt);
        check("nb=true from Off gives Impulse", s.nbKind() == NoiseBlankerKind::Impulse);
        check("and emits nbChanged(true) and nbKindChanged exactly once",
              spy.on.count() == 1 && spy.on.first().at(0).toBool()
                  && spy.kind.count() == 1);
        spy.clear();
        apply(s, true, std::nullopt);
        check("an unchanged nb=true echo emits nothing",
              spy.on.count() == 0 && spy.kind.count() == 0);
        apply(s, false, std::nullopt);
        check("nb=false sets Off", s.nbKind() == NoiseBlankerKind::Off && !s.nbOn());
        check("and emits nbChanged(false) and nbKindChanged exactly once",
              spy.on.count() == 1 && !spy.on.first().at(0).toBool()
                  && spy.kind.count() == 1);
    }

    // ── nbKind ──────────────────────────────────────────────────────────────
    {
        SliceModel s(0);
        Spies spy(s);
        apply(s, std::nullopt, NoiseBlankerKind::Off);
        check("an unchanged nbKind=Off echo emits nothing",
              spy.on.count() == 0 && spy.kind.count() == 0);
        apply(s, true, NoiseBlankerKind::Advanced);
        check("a changed kind emits nbKindChanged exactly once",
              spy.kind.count() == 1
                  && spy.kind.first().at(0).value<NoiseBlankerKind>() == NoiseBlankerKind::Advanced);
        check("and Off -> Advanced is an on/off change, so nbChanged fires once",
              spy.on.count() == 1 && spy.on.first().at(0).toBool());
        spy.clear();
        apply(s, true, NoiseBlankerKind::Advanced);
        check("an unchanged nb+kind echo emits nothing",
              spy.on.count() == 0 && spy.kind.count() == 0);
        apply(s, std::nullopt, NoiseBlankerKind::Advanced);
        check("an unchanged kind-only echo emits nothing",
              spy.on.count() == 0 && spy.kind.count() == 0);

        // Precedence: a bare bool echo must not downgrade a host kind.
        apply(s, true, std::nullopt);
        check("a bare nb=true echo does not downgrade Advanced",
              s.nbKind() == NoiseBlankerKind::Advanced);
        check("and, changing nothing, emits nothing",
              spy.on.count() == 0 && spy.kind.count() == 0);

        // Advanced -> Impulse: the kind moves, the bool does not.
        apply(s, true, NoiseBlankerKind::Impulse);
        check("Advanced -> Impulse emits nbKindChanged once",
              spy.kind.count() == 1 && s.nbKind() == NoiseBlankerKind::Impulse);
        check("but not nbChanged, since the blanker stayed on", spy.on.count() == 0);
        spy.clear();

        // The on/off state alone still fires nbChanged.
        apply(s, std::nullopt, NoiseBlankerKind::Off);
        check("Impulse -> Off by kind fires nbChanged(false) once",
              spy.on.count() == 1 && !spy.on.first().at(0).toBool());
        check("and nbKindChanged once", spy.kind.count() == 1);
        spy.clear();
        apply(s, true, std::nullopt);
        check("Off -> on by bool fires nbChanged(true) once",
              spy.on.count() == 1 && spy.on.first().at(0).toBool()
                  && s.nbKind() == NoiseBlankerKind::Impulse);
    }

    // ── one delta, all three fields, only what changed is emitted ──────────
    {
        SliceModel s(0);
        Spies spy(s);
        apply(s, true, NoiseBlankerKind::Advanced, AetherSDR::kDefaultNoiseBlankerFill);
        check("a combined delta that changes only the kind leaves nbFillChanged silent",
              spy.fill.count() == 0 && spy.kind.count() == 1 && spy.on.count() == 1);
        spy.clear();
        apply(s, true, NoiseBlankerKind::Advanced, NoiseBlankerFill::Interpolate);
        check("and one that changes only the fill emits only nbFillChanged",
              spy.fill.count() == 1 && spy.kind.count() == 0 && spy.on.count() == 0);
    }

    std::printf("%s\n", g_failed == 0 ? "ALL PASS" : "FAILURES");
    return g_failed == 0 ? 0 : 1;
}
