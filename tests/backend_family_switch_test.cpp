// IRadioBackend threading contract, rule 5 (IRadioBackend.h, "THREADING AND
// LIFETIME CONTRACT"): teardown is bounded and ordered, and a delivery posted
// by a backend that has since been torn down does not reach the next session.
//
// Cycles every family the factory can build through the PRODUCTION switch
// (RadioModel::rebuildBackendForTest calls the same rebuildBackendForFamily()
// connectToRadio() calls, minus the dial), including a switch away from a LIVE
// simulator whose worker threads are streaming — the case where a
// BlockingQueuedConnection in a destructor turns into a wait cycle. A watchdog
// converts a hang into a failure instead of a CI timeout.
//
// A joined emitter thread queues the old backend's typed events without
// draining the main loop until after the replacement is installed.

#include "TestSanitizerBuild.h"
#include "TestSettingsProfile.h"
#include "core/backends/SliceObservation.h"
#include "core/RadioDiscovery.h"
#include "core/ReceiveData.h"
#include "core/backends/flex/PanadapterStream.h"
#include "core/backends/SliceDelta.h"
#include "core/backends/TransmitDelta.h"
#include "core/backends/sim/SimBackend.h"
#include "models/MeterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QMap>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

using namespace AetherSDR;

namespace {
int g_failures = 0;
void check(bool ok, const QString& what)
{
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", qPrintable(what));
    g_failures += !ok;
}

void spin(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

// A sanitizer build runs this workload — 12 cold family switches that construct
// and join HL2/ANAN worker threads each time — several times slower, and
// sanitizers.yml runs the suite unfiltered. Scale the time budgets rather than
// leave a correct-but-slow run to fail on wall clock; the watchdog below is the
// hard hang detector either way.
#ifdef AETHER_TEST_SANITIZED
constexpr int kSlowdown = 6;
#else
constexpr int kSlowdown = 1;
#endif

// A teardown that takes longer than this is not "slow"; it is waiting on
// something that is waiting on it.
constexpr int kStepBudgetMs = 5000 * kSlowdown;
constexpr int kConnectDeadlineMs = 3000 * kSlowdown;
constexpr int kWatchdogSeconds = 90 * kSlowdown;

std::atomic<bool> g_done{false};
std::atomic<const char*> g_phase{"startup"};

void watchdog()
{
    for (int i = 0; i < kWatchdogSeconds * 10; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (g_done.load()) return;
    }
    std::printf("[FAIL] watchdog: test hung for %d s during '%s' — teardown wait cycle\n",
                kWatchdogSeconds, g_phase.load());
    std::fflush(stdout);
    std::_Exit(2);
}

RadioInfo demoInfo()
{
    RadioInfo i;
    i.name    = QStringLiteral("FLEX-6700");
    i.model   = SimBackend::demoModelName();
    i.serial  = SimBackend::demoSerial();
    i.family  = SimBackend::familyName();
    i.address = QHostAddress(QHostAddress::LocalHost);   // synthetic; never dialed
    i.port    = 4992;
    return i;
}

bool waitForConnected(RadioModel& model, bool want)
{
    for (int i = 0; i * 50 < kConnectDeadlineMs && model.isConnected() != want; ++i)
        spin(50);
    return model.isConnected() == want;
}

// One production switch, timed.
bool switchTo(RadioModel& model, const QString& family, QSignalSpy& rebuilt)
{
    g_phase.store("switch");
    const int before = rebuilt.count();
    QElapsedTimer t;
    t.start();
    const bool built = model.rebuildBackendForTest(family);
    const qint64 ms = t.elapsed();
    if (!built) {
        std::printf("  %s: not built into this binary, skipped\n", qPrintable(family));
        return false;
    }
    check(model.family() == family, QStringLiteral("-> %1: model reports the family").arg(family));
    check(model.backend() != nullptr, QStringLiteral("-> %1: backend present").arg(family));
    check(rebuilt.count() == before + 1,
          QStringLiteral("-> %1: backendRebuilt announced exactly once").arg(family));
    check(ms < kStepBudgetMs,
          QStringLiteral("-> %1: teardown+setup within budget (%2 ms)").arg(family).arg(ms));
    check(model.slices().isEmpty(), QStringLiteral("-> %1: no slice models carried across").arg(family));
    check(model.panadapters().isEmpty(), QStringLiteral("-> %1: no pan models carried across").arg(family));
    return true;
}

// A slice the way a non-Flex backend announces one over the seam.
SliceDelta seamSlice()
{
    SliceDelta d;
    d.inUse = true;
    d.active = true;
    d.letter = QStringLiteral("A");
    d.panId = QStringLiteral("hl2-0");
    d.frequency = 14.225;
    d.mode = QStringLiteral("USB");
    d.filterLow = 100;
    d.filterHigh = 2700;
    return d;
}

void checkDemoMeters(RadioModel& model, double ratio)
{
    MeterModel& meters = model.meterModel();
    QSignalSpy updates(&meters, &MeterModel::meterUpdated);
    model.backend()->invokeExtension("sim", "swr", 0, ratio);
    const int id = meters.findMeter("TX", "SWR");
    check(id >= 0 && meters.value(id) == float(ratio) && updates.size() == 1,
          "Demo SWR arrives once on the typed route");
    if (id < 0 || !model.panStream()) {
        check(false, "Demo provides the compatibility stream and meter definition");
        return;
    }

    auto session = std::make_shared<ReceiveDataEpoch>();
    auto definition = std::make_shared<ReceiveDataEpoch>();
    definition->session = session;
    ReceiveMeterBatch stale{{{quint16(id), 6.5f, definition}}, ReceiveReceipt::now(), session};
    session->active.store(false);
    emit model.backend()->receiveMetersReady(stale);
    check(meters.value(id) == float(ratio) && updates.size() == 1,
          "a retired receive lease cannot update Demo SWR");
    PanadapterStream* stream = model.panStream();
    check(QMetaObject::invokeMethod(stream, [stream, id] {
        emit stream->meterDataReady({quint16(id)}, {512});
    }, Qt::BlockingQueuedConnection), "raw batch posted from the worker");
    QCoreApplication::sendPostedEvents(&model);
    check(meters.value(id) == float(ratio) && updates.size() == 1,
          "raw worker data cannot overwrite Demo SWR");
    model.backend()->invokeExtension("sim", "clear", 0);
    check(meters.value(id) == 1.1f && updates.size() == 2,
          "clearing Demo SWR delivers one nominal reading");
}

void checkDaxRetirement()
{
    RadioModel model;
    QSignalSpy rebuilt(&model, &RadioModel::backendRebuilt);
    QSignalSpy retired(&model, &RadioModel::daxStreamRetired);
    constexpr quint32 kStream = 0x04000008;
    PanadapterStream* stream = model.panStream();
    if (!stream || model.daxReceive() != stream) {
        check(false, "default Flex backend exposes its control source");
        return;
    }
    for (int i = 0; i < 2; ++i) {
        stream->registerDaxStream(kStream, 2);
        stream->unregisterDaxStream(kStream);
    }
    check(retired.size() == 2 && retired.last()[0].toInt() == 2
          && retired.last()[1].toUInt() == kStream,
          "one retirement per registration through the production binding");
    stream->registerDaxStream(kStream, 2);
    check(QMetaObject::invokeMethod(stream, [stream] {
        stream->unregisterDaxStream(kStream);
    }, Qt::BlockingQueuedConnection), "worker queued a retirement before teardown");
    switchTo(model, QStringLiteral("sim"), rebuilt);
    switchTo(model, QStringLiteral("hl2"), rebuilt);
    switchTo(model, QStringLiteral("flex"), rebuilt);
    QCoreApplication::sendPostedEvents(&model);
    check(retired.size() == 2, "old worker retirement cannot reach a replacement");
    if (auto* replacement = model.daxReceive()) {
        replacement->registerDaxStream(kStream, 2);
        replacement->unregisterDaxStream(kStream);
    }
    check(retired.size() == 3, "replacement delivers one retirement for the reused ID");
}

// How many capabilitiesChanged the model emits across ONE connect edge. The
// #4599 defect class is a connection installed per backend whose sender AND
// receiver both outlive it, so it gains a live copy per family switch and this
// count multiplies. The number itself does not matter — only that sixteen
// switches do not change it.
int capabilityEmissionsForOneConnect(RadioModel& model, const char* label)
{
    QSignalSpy caps(&model, &RadioModel::capabilitiesChanged);
    model.connectToRadio(demoInfo());
    check(waitForConnected(model, true),
          QStringLiteral("%1: simulator connected").arg(QLatin1String(label)));
    spin(300);
    const int n = caps.count();
    model.disconnectFromRadio();
    check(waitForConnected(model, false),
          QStringLiteral("%1: simulator disconnected").arg(QLatin1String(label)));
    spin(200);
    return n;
}
} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("backend-family-switch"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    std::thread(watchdog).detach();
#ifdef AETHER_TEST_SANITIZED
    std::printf("-- sanitizer build: time budgets scaled %dx\n", kSlowdown);
#endif

    checkDaxRetirement();
    QElapsedTimer destroyTimer;
    {
        RadioModel model;
        QSignalSpy rebuilt(&model, &RadioModel::backendRebuilt);
        QSignalSpy state(&model, &RadioModel::connectionStateChanged);

        // 1. Baseline for the accumulation pin, before any switch has happened.
        std::printf("-- baseline connect edge\n");
        g_phase.store("baseline");
        const int baselineCaps = capabilityEmissionsForOneConnect(model, "baseline");
        std::printf("  baseline: %d capabilitiesChanged on one connect edge\n", baselineCaps);

        // 2. Every family, cold: construct, wire, tear down, twice around.
        const QStringList cycle = {
            QStringLiteral("sim"),  QStringLiteral("hl2"),  QStringLiteral("anan"),
            QStringLiteral("icom"), QStringLiteral("rtl"),  QStringLiteral("flex"),
            QStringLiteral("hl2"),  QStringLiteral("sim"),  QStringLiteral("icom"),
            QStringLiteral("flex"), QStringLiteral("anan"), QStringLiteral("flex"),
            QStringLiteral("aetherd"), QStringLiteral("sim"), QStringLiteral("aetherd"),
            QStringLiteral("flex"),
        };
        std::printf("-- cold cycle\n");
        for (const QString& family : cycle) {
            switchTo(model, family, rebuilt);
        }

        // 3. #4599's defect class: per-backend wiring must not accumulate across
        //    those sixteen switches. A connection installed in setupBackend()
        //    whose sender and receiver are both `this` survives
        //    teardownBackend() and gains one live copy per switch; its symptom
        //    is N capabilitiesChanged per connect edge.
        std::printf("-- accumulation check (#4599 defect class)\n");
        g_phase.store("accumulation");
        const int afterCycleCaps = capabilityEmissionsForOneConnect(model, "accumulation");
        std::printf("  after 16 switches: %d capabilitiesChanged on one connect edge\n",
                    afterCycleCaps);
        check(afterCycleCaps == baselineCaps,
              QStringLiteral("per-connect capabilitiesChanged does not grow with switches (%1 -> %2)")
                  .arg(baselineCaps).arg(afterCycleCaps));

        // 4. Away from a LIVE simulator: threads streaming, then the switch.
        std::printf("-- live simulator -> hl2\n");
        g_phase.store("connect sim");
        model.connectToRadio(demoInfo());
        check(waitForConnected(model, true), "live: simulator connected");
        checkDemoMeters(model, 3.25);
        spin(500);                                    // let audio/spectrum stream
        switchTo(model, QStringLiteral("hl2"), rebuilt);
        spin(200);

        // 5. Back to a live simulator and tear it down through disconnect — the
        //    ordered path. Rule 5 says disconnected() lands exactly once, and
        //    the model must report it exactly once too.
        std::printf("-- live simulator -> disconnect -> flex\n");
        g_phase.store("reconnect sim");
        model.connectToRadio(demoInfo());
        check(waitForConnected(model, true), "live: simulator reconnected");
        checkDemoMeters(model, 4.5);
        g_phase.store("disconnect sim");
        {
            const int before = state.count();
            QElapsedTimer t;
            t.start();
            model.disconnectFromRadio();
            check(waitForConnected(model, false), "live: disconnect reported");
            const qint64 ms = t.elapsed();
            spin(300);                                // anything queued behind it lands
            int disconnects = 0;
            for (int i = before; i < state.count(); ++i)
                if (!state.at(i).at(0).toBool()) ++disconnects;
            check(disconnects == 1,
                  QStringLiteral("live: the clean disconnect reports disconnected EXACTLY once (%1)")
                      .arg(disconnects));
            check(ms < kStepBudgetMs,
                  QStringLiteral("live: disconnect within budget (%1 ms)").arg(ms));
        }
        switchTo(model, QStringLiteral("flex"), rebuilt);

        // 5b. The race that originally found the defect, kept as a secondary
        //     tripwire: the simulator's own trailing "slice 0 client_handle=…"
        //     echo, however the scheduler happens to order it. Catches a
        //     regression ~1 run in 6 by itself, which is why step 6 exists.
        std::printf("-- stale-status race (secondary)\n");
        g_phase.store("race");
        switchTo(model, QStringLiteral("hl2"), rebuilt);
        {
            QSignalSpy added(&model, &RadioModel::sliceAdded);
            QSignalSpy removed(&model, &RadioModel::sliceRemoved);
            model.emitBackendSliceChangedForTest(0, seamSlice());
            spin(300);
            check(removed.count() == 0,
                  QStringLiteral("race: no stale event removed the new slice (%1)").arg(removed.count()));
            check(added.count() == 1,
                  QStringLiteral("race: one seam sliceChanged -> one sliceAdded (%1)").arg(added.count()));
        }

        // Queue retirement under the old session and replace the backend
        // before the main thread can consume it.
        std::printf("-- deterministic stale-status injection\n");
        g_phase.store("inject");
        quint64 outgoingEpoch = 0;
        model.connectToRadio(demoInfo());
        check(waitForConnected(model, true), "inject: simulator connected");
        spin(300);
        {
            IRadioBackend* outgoing = model.backend();
            const auto session = outgoing->connectionSession();
            check(session && model.slice(0), "inject: the simulator has a live session and slice");
            if (session) {
                outgoingEpoch = session->epoch;
                if (SliceModel* slice = model.slice(0)) {
                    const double dial = slice->frequency();
                    check(slice->frequencyReportedKnown(), "malformed: valid initial report");
                    outgoing->invokeExtension("sim", "malformed", 1);
                    check(model.slice(0) == slice && slice->frequency() == dial
                          && !slice->frequencyReportedKnown(),
                          "malformed: VFO unchanged and reported frequency unknown");
                    outgoing->setSliceFrequency(0, 7'100'000);
                    check(model.slice(0) == slice && slice->frequencyReportedKnown(),
                          "malformed: valid report restores knowledge");
                }
                SliceObservation removed;
                removed.sliceId = 0;
                removed.ownerHandle = session->clientHandle;
                removed.statusEpoch = session->epoch;
                removed.values.inUse = false;
                std::thread enqueue([outgoing, removed] { emit outgoing->sliceObserved(removed); });
                enqueue.join();
            }
        }
        switchTo(model, QStringLiteral("hl2"), rebuilt);   // no spin in between
        // Independent producers can reuse an epoch. Only the receiver
        // generation can distinguish the queued removal in this case.
        emit model.backend()->connectionSessionStarting(outgoingEpoch);
        {
            QSignalSpy added(&model, &RadioModel::sliceAdded);
            QSignalSpy removed(&model, &RadioModel::sliceRemoved);
            model.emitBackendSliceChangedForTest(0, seamSlice());
            spin(300);
            check(removed.count() == 0,
                  QStringLiteral("inject: the injected stale status did not remove the new slice (%1)")
                      .arg(removed.count()));
            check(added.count() == 1,
                  QStringLiteral("inject: one sliceAdded (%1)").arg(added.count()));
            check(model.slices().size() == 1,
                  QStringLiteral("inject: exactly one slice model exists (%1)").arg(model.slices().size()));
        }

        // A queued raw spectrum must not be decoded using the NEXT backend's
        // pan geometry. Emit from a joined test thread to put the production
        // AutoConnection delivery in the main queue without draining it.
        {
            switchTo(model, QStringLiteral("sim"), rebuilt);
            IRadioBackend* outgoing = model.backend();
            QSignalSpy frames(&model, &RadioModel::panFeedSpectrumReady);
            const float value = -80.0f;
            const QByteArray frame(reinterpret_cast<const char*>(&value), sizeof(value));
            const SpectrumCoverage coverage{frame, 99.0, 101.0};
            std::thread enqueue([outgoing, frame, coverage] {
                emit outgoing->spectrumFrameReady(0, frame, coverage);
            });
            enqueue.join();
            switchTo(model, QStringLiteral("hl2"), rebuilt);
            spin(100);
            check(frames.isEmpty(), "stale spectrum cannot inherit replacement backend geometry");
            check(model.dataLiveness().spectrumMs < 0, "stale spectrum cannot refresh replacement liveness");
            emit model.backend()->spectrumFrameReady(0, frame);
            check(frames.size() == 1, "current backend spectrum still reaches the feed");
            check(model.dataLiveness().spectrumMs >= 0, "current spectrum refreshes liveness");
        }

        // 6b. The TX power latches do not survive a family switch (#5733).
        //     TransmitModel::resetState() is what says "this session's radio has
        //     not reported its drive", and onDisconnected() is its only other
        //     caller — a path a family switch provably never takes, which is why
        //     teardownBackend() has to make the same call. Without it the MQTT
        //     radio-state topic published the OUTGOING radio's drive as the
        //     INCOMING radio's confirmed state, for a radio that had said nothing.
        std::printf("-- power latches across a family switch\n");
        {
            TransmitModel& tx = model.transmitModel();

            // Stand in for the outgoing radio having reported its drive.
            TransmitDelta reported;
            reported.rfPower = 100;          // the value identical to the default
            reported.maxPowerLevel = 500;    // a 500 W ceiling, unlike the default
            tx.applyChanges(reported);
            check(tx.haveTransmitStatus() && tx.rfPowerIsFromRadio(),
                  QStringLiteral("latch: outgoing radio's drive is confirmed"));
            check(tx.haveMaxPowerLevel() && tx.maxPowerLevel() == 500,
                  QStringLiteral("latch: outgoing radio's 500 W ceiling is reported"));

            switchTo(model, QStringLiteral("sim"), rebuilt);

            check(!tx.haveTransmitStatus(),
                  QStringLiteral("latch: drive is unreported again after a family switch"));
            check(!tx.haveMaxPowerLevel(),
                  QStringLiteral("latch: the ceiling is unreported again after a family switch"));
            check(!tx.rfPowerIsFromRadio(),
                  QStringLiteral("latch: drive is not confirmed after a family switch"));
            // The VALUES deliberately survive: teardownBackend() uses the
            // signal-free resetPowerProvenance(), because it also runs from
            // ~RadioModel() where resetState()'s six TX emissions would reach
            // half-destroyed consumers. Nothing publishes an unvouched-for value,
            // so clearing the provenance is the whole of what has to cross here.
            check(tx.maxPowerLevel() == 500,
                  QStringLiteral("latch: the stale value survives, unvouched-for"));
        }

        switchTo(model, QStringLiteral("hl2"), rebuilt);

        // 7. Destroy the model with a backend attached (the app-exit path). The
        //    timer is declared OUTSIDE this scope so it outlives ~RadioModel and
        //    can actually be read.
        std::printf("-- destroy with hl2 attached\n");
        g_phase.store("destroy model");
        destroyTimer.start();
    }
    check(destroyTimer.elapsed() < kStepBudgetMs,
          QStringLiteral("destroy with a backend attached is bounded (%1 ms)")
              .arg(destroyTimer.elapsed()));
    g_done.store(true);

    std::printf("%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
