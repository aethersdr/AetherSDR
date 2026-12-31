#pragma once

#include "DbmRangeTransition.h"
#include "models/PanadapterModel.h"
#include "models/RadioModel.h"

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>

namespace AetherSDR::DbmRangeTransition {

// A pan can leave and return with identical levels, so levelChanged alone
// cannot retire an outstanding edit. Scope the observers to its timeout.
inline void watchPanRange(QObject* pane, RadioModel& radio, PanadapterModel* pan,
                          const std::shared_ptr<Handshake>& pending, quint64 generation,
                          int timeoutMs, const std::function<bool()>& wired,
                          const std::function<void()>& discardLocal,
                          const std::function<void(quint64)>& finish)
{
    const QPointer<RadioModel> model(&radio);
    const QPointer<PanadapterModel> original(pan);
    const quint64 revision = pan ? pan->ownershipRevision() : 0;
    const RadioControlSession session = radio.controlSession();
    auto* timer = new QTimer(pane);
    timer->setSingleShot(true);
    const auto discardIfStale = [model, original, revision, session, pending, generation,
                                 wired, discardLocal, timer] {
        const bool samePane = wired();
        if (samePane && original && original->ownershipRevision() == revision
            && model && model->controlSessionCurrent(session)
            && model->panadapter(original->panId()) == original) {
            return false;
        }
        timer->stop();
        timer->deleteLater();
        if (pending->discard(generation) && samePane) {
            discardLocal();
        }
        return true;
    };
    if (pan) {
        QObject::connect(pan, &PanadapterModel::geometryObservationChanged, timer, discardIfStale);
        QObject::connect(pan, &QObject::destroyed, timer, discardIfStale);
    }
    QObject::connect(&radio, &RadioModel::connectionStateChanged, timer, discardIfStale);
    QObject::connect(&radio, &RadioModel::panadapterRemoved, timer, discardIfStale);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, discardIfStale, finish, generation] {
        if (!discardIfStale()) {
            timer->deleteLater();
            finish(generation);
        }
    });
    timer->start(timeoutMs);
}

} // namespace AetherSDR::DbmRangeTransition
