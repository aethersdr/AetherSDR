#pragma once

#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TunerModel.h"

#include <QPointer>
#include <QString>

namespace AetherSDR {

// A slice number and a tuner handle can both be reused while a modal dialog
// runs or while the sweep waits for a status update.
struct SwrSweepTarget {
    RadioControlSession session{};
    QPointer<SliceModel> slice;
    quint64 tunerGeneration{0};
    bool requiresBypass{false};

    enum class StopAction { Wait, Restore, SkipRestore };

    StopAction afterStop(const RadioModel& radio, quint64 receipt, qint64 elapsedMs) const
    {
        constexpr int kMinimumWaitMs = 350;
        constexpr int kStopTimeoutMs = 1800;
        if (!radio.controlSessionCurrent(session)) {
            return StopAction::SkipRestore;
        }
        if (elapsedMs >= kMinimumWaitMs && radio.tuneStopConfirmed(receipt)) {
            return StopAction::Restore;
        }
        return elapsedMs >= kStopTimeoutMs ? StopAction::SkipRestore : StopAction::Wait;
    }

    static SwrSweepTarget capture(RadioModel& radio, SliceModel* tx)
    {
        const TunerModel& tuner = radio.tunerModel();
        return {radio.controlSession(), tx, tuner.modeSourceGeneration(),
                tuner.isPresent() && tuner.isOperate()};
    }

    bool selected(const RadioModel& radio, const QString& pan) const
    {
        return radio.controlSessionCurrent(session) && slice
            && radio.slice(slice->sliceId()) == slice && radio.sliceOwnedByUs(slice->sliceId())
            && radio.txSlice() == slice && slice->panId() == pan && !slice->isLocked();
    }

    bool sameTuner(const TunerModel& tuner) const
    {
        return tunerGeneration == tuner.modeSourceGeneration()
            && (tuner.isPresent() ? tuner.reportedOperate() == requiresBypass : !requiresBypass);
    }

    bool bypassReady(const TunerModel& tuner) const
    {
        return sameTuner(tuner) && (!requiresBypass || tuner.reportedBypass() == true);
    }
};

} // namespace AetherSDR
