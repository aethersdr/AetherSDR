#include "TestEventLoop.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>

#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>

namespace {
int failures = 0;

bool check(bool condition, const char* claim)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", claim);
        ++failures;
    }
    return condition;
}
} // namespace

class TestEventLoopTest : public QObject
{
    Q_OBJECT

signals:
    void observed(int value);

public:
    void alreadyTrueLeavesQueuedWorkAlone();
    void waitObservesWorkerWithoutDelivery();
    void timeoutAndDeferredDelete();
    void signalWaitCountsQueuedDeliveries();
    void pumpKeepsItsWindowAndDrainsQueuedWork();
};

void TestEventLoopTest::alreadyTrueLeavesQueuedWorkAlone()
{
    QObject receiver;
    bool delivered = false;
    check(QMetaObject::invokeMethod(&receiver, [&] { delivered = true; }, Qt::QueuedConnection),
          "queue the delivery before calling waitFor");
    check(AetherTest::waitFor([] { return true; }), "an initially true predicate succeeds");
    check(!delivered, "an initially true predicate leaves queued work alone");
    QCoreApplication::sendPostedEvents(&receiver, QEvent::MetaCall);
    check(delivered, "the pending work was deliverable");
}

void TestEventLoopTest::waitObservesWorkerWithoutDelivery()
{
    QSemaphore start;
    std::atomic_bool workerReady{false};
    std::thread worker([&] {
        start.acquire();
        workerReady.store(true);
    });

    int observations = 0;
    const auto joinWorker = qScopeGuard([&] {
        if (observations < 2) {
            start.release();
        }
        worker.join();
    });
    const bool result = AetherTest::waitFor([&] {
        // Release the worker during the wait without posting a GUI event.
        // Requiring several observations distinguishes periodic polling from
        // evaluating once on entry and twice when the timeout expires.
        ++observations;
        if (observations == 2) {
            start.release();
        }
        return observations >= 4 && workerReady.load();
    });
    check(result, "periodic observation sees the worker's flag without an event from the worker");
}

void TestEventLoopTest::timeoutAndDeferredDelete()
{
    constexpr int timeoutMs = 30;
    QElapsedTimer timer;
    timer.start();
    check(!AetherTest::waitFor([] { return false; }, timeoutMs), "an expired false predicate fails");
    check(timer.elapsed() >= timeoutMs, "waiting for a false predicate uses the timeout");

    auto owned = std::make_unique<QObject>();
    const QPointer<QObject> object(owned.get());
    owned.release()->deleteLater();
    check(AetherTest::waitFor([&] { return object.isNull(); }), "the nested loop delivers deferred deletion");
}

void TestEventLoopTest::signalWaitCountsQueuedDeliveries()
{
    QSignalSpy spy(this, &TestEventLoopTest::observed);
    check(spy.isValid(), "the signal observer is connected");
    emit observed(1);
    check(AetherTest::waitForSignal(spy, 1, 0), "the observer counts an already-emitted signal");
    check(!AetherTest::waitForSignal(spy, 2, 0), "an unmet count fails with no time remaining");

    // Emit on this thread so both QSignalSpy recording and inspection stay
    // on one thread, even though a worker initiates the deliveries.
    std::thread([this] {
        QMetaObject::invokeMethod(this, [this] { emit observed(2); }, Qt::QueuedConnection);
        QMetaObject::invokeMethod(this, [this] { emit observed(3); }, Qt::QueuedConnection);
    }).join();
    check(spy.size() == 1, "worker-posted signals are still pending before the wait");
    check(AetherTest::waitForSignal(spy, 3), "the observer waits for the requested emission count");
    if (check(spy.size() == 3, "the observer received all three signals")) {
        check(spy[1].first().toInt() == 2 && spy[2].first().toInt() == 3,
              "the two queued signals were delivered in order");
    }
}

void TestEventLoopTest::pumpKeepsItsWindowAndDrainsQueuedWork()
{
    QObject receiver;
    bool firstDelivered = false;
    check(QMetaObject::invokeMethod(&receiver, [&] { firstDelivered = true; }, Qt::QueuedConnection),
          "queue work inside the pumping window");
    constexpr int windowMs = 30;
    QElapsedTimer timer;
    timer.start();
    AetherTest::pumpFor(windowMs);
    check(firstDelivered, "the event loop delivers queued work during the window");
    check(timer.elapsed() >= windowMs, "delivering work does not shorten the pumping window");

    bool finalDelivered = false;
    check(QMetaObject::invokeMethod(&receiver, [&] { finalDelivered = true; }, Qt::QueuedConnection),
          "queue work for the final drain");
    AetherTest::pumpFor(0);
    check(finalDelivered, "even a zero-length window performs the final drain");
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    TestEventLoopTest test;
    test.alreadyTrueLeavesQueuedWorkAlone();
    test.waitObservesWorkerWithoutDelivery();
    test.timeoutAndDeferredDelete();
    test.signalWaitCountsQueuedDeliveries();
    test.pumpKeepsItsWindowAndDrainsQueuedWork();
    if (failures == 0) {
        std::puts("test_event_loop_test: all checks passed");
    }
    return failures == 0 ? 0 : 1;
}

#include "test_event_loop_test.moc"
