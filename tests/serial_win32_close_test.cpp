#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/LogManager.h"
#include "core/SerialOpenError.h"
#include "core/TxCoordinator.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef Q_OS_WIN
#define Q_OS_WIN
#endif
#define SerialPortController SerialPortControllerWin32
#include "core/SerialPortController.cpp"
#include "serial_port_controller_win32_moc.inc"

using namespace std::chrono_literals;

namespace {

struct FakePort {
    std::mutex ioLock;
    std::mutex state;
    std::condition_variable changed;
    DWORD mask{0};
    DWORD lines{0};
    DWORD pendingEvents{0};
    bool open{false};
    bool waiting{false};
    std::thread::id waiter;
    bool cancelRequested{false};
    int cancelsToMiss{0};
    int cancelsMissed{0};
    int threadHandles{0};
    std::vector<std::string> calls;
};

FakePort* g_port = nullptr;
thread_local DWORD t_lastError = 0;
const HANDLE kPortHandle = reinterpret_cast<HANDLE>(0x100);
const HANDLE kPseudoHandle = reinterpret_cast<HANDLE>(-2);

bool isPort(HANDLE handle) { return handle == kPortHandle; }

void record(const char* call)
{
    std::lock_guard state(g_port->state);
    g_port->calls.emplace_back(call);
}

void setCts(FakePort& port, bool on)
{
    std::lock_guard state(port.state);
    port.lines = on ? (port.lines | MS_CTS_ON) : (port.lines & ~MS_CTS_ON);
    port.pendingEvents |= EV_CTS;
    port.changed.notify_all();
}

bool waitUntil(const std::function<bool()>& done, std::chrono::milliseconds limit)
{
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

bool watcherWaiting(FakePort& port)
{
    return waitUntil([&port] {
        std::lock_guard state(port.state);
        return port.waiting;
    }, 5s);
}

} // namespace

HANDLE CreateFileW(LPCWSTR, DWORD, DWORD, void*, DWORD, DWORD, HANDLE)
{
    std::lock_guard state(g_port->state);
    g_port->open = true;
    return kPortHandle;
}

BOOL CloseHandle(HANDLE handle)
{
    if (isPort(handle)) {
        std::lock_guard io(g_port->ioLock);
        std::lock_guard state(g_port->state);
        g_port->open = false;
        g_port->calls.emplace_back("CloseHandle");
        return TRUE;
    }
    delete static_cast<std::thread::id*>(handle);
    std::lock_guard state(g_port->state);
    --g_port->threadHandles;
    return TRUE;
}

DWORD GetLastError() { return t_lastError; }
BOOL GetCommState(HANDLE, DCB*) { return TRUE; }
BOOL SetCommState(HANDLE, DCB*) { return TRUE; }

BOOL SetCommMask(HANDLE, DWORD mask)
{
    std::lock_guard io(g_port->ioLock);
    std::lock_guard state(g_port->state);
    g_port->mask = mask;
    return TRUE;
}

BOOL EscapeCommFunction(HANDLE, DWORD function)
{
    std::lock_guard io(g_port->ioLock);
    record(function == CLRRTS ? "CLRRTS" : function == SETRTS ? "SETRTS"
         : function == CLRDTR ? "CLRDTR" : "SETDTR");
    return TRUE;
}

BOOL GetCommModemStatus(HANDLE, DWORD* status)
{
    std::lock_guard io(g_port->ioLock);
    std::lock_guard state(g_port->state);
    *status = g_port->lines;
    return TRUE;
}

BOOL WaitCommEvent(HANDLE, DWORD* events, void*)
{
    std::lock_guard io(g_port->ioLock);
    std::unique_lock state(g_port->state);
    g_port->waiting = true;
    g_port->waiter = std::this_thread::get_id();
    g_port->cancelRequested = false;
    g_port->changed.wait(state, [] {
        return (g_port->pendingEvents & g_port->mask) != 0 || g_port->cancelRequested;
    });
    const bool cancelled = g_port->cancelRequested;
    g_port->waiting = false;
    if (cancelled) {
        g_port->calls.emplace_back("aborted");
        t_lastError = ERROR_OPERATION_ABORTED;
        return FALSE;
    }
    *events = std::exchange(g_port->pendingEvents, 0);
    return TRUE;
}

HANDLE GetCurrentProcess() { return kPseudoHandle; }
HANDLE GetCurrentThread() { return kPseudoHandle; }

BOOL DuplicateHandle(HANDLE, HANDLE, HANDLE, HANDLE* target, DWORD access, BOOL, DWORD)
{
    if (access != THREAD_TERMINATE) {
        return FALSE;
    }
    *target = new std::thread::id(std::this_thread::get_id());
    std::lock_guard state(g_port->state);
    ++g_port->threadHandles;
    return TRUE;
}

BOOL CancelSynchronousIo(HANDLE thread)
{
    std::lock_guard state(g_port->state);
    if (g_port->cancelsMissed < g_port->cancelsToMiss) {
        ++g_port->cancelsMissed;
        t_lastError = ERROR_NOT_FOUND;
        return FALSE;
    }
    if (!g_port->waiting || g_port->waiter != *static_cast<std::thread::id*>(thread)) {
        t_lastError = ERROR_NOT_FOUND;
        return FALSE;
    }
    g_port->cancelRequested = true;
    g_port->changed.notify_all();
    return TRUE;
}

namespace {

using Controller = AetherSDR::SerialPortController;
using AetherSDR::SerialOpenFailureKind;

int failures = 0;

void check(bool condition, const std::string& what)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", what.c_str());
    std::fflush(stdout);
    if (!condition) {
        ++failures;
    }
}

struct Outcome {
    int closedReports{0};
    int lossReports{0};
};

struct Session {
    FakePort port;
    Outcome outcome;
    QThread thread;
    QObject worker;
    std::unique_ptr<Controller> controller;

    explicit Session(Controller::PinFunction rts = Controller::PinFunction::None)
    {
        g_port = &port;
        controller = std::make_unique<Controller>();
        controller->setCtsFunction(Controller::InputFunction::PttInput);
        controller->setCtsPolarity(true);
        controller->setRtsFunction(rts);
        QObject::connect(controller.get(), &Controller::connectionStateChanged, controller.get(),
                         [this](bool open, const QString&, const QString&, int, int kind) {
            if (open) {
                return;
            }
            ++outcome.closedReports;
            if (kind != static_cast<int>(SerialOpenFailureKind::None)) {
                ++outcome.lossReports;
            }
        });
        controller->moveToThread(&thread);
        worker.moveToThread(&thread);
        thread.start();
    }

    ~Session()
    {
        thread.quit();
        thread.wait();
    }

    void openPort()
    {
        QMetaObject::invokeMethod(&worker, [this] {
            controller->open(QStringLiteral("COM3"));
        }, Qt::BlockingQueuedConnection);
    }

    bool finishesWithoutPinChange(const std::function<void()>& action)
    {
        std::atomic<bool> done{false};
        QMetaObject::invokeMethod(&worker, [&] {
            action();
            done = true;
        }, Qt::QueuedConnection);
        const bool finished = waitUntil([&done] { return done.load(); }, 2s);
        int pinChanges = 0;
        while (!done) {
            setCts(port, ++pinChanges % 2 != 0);
            waitUntil([&done] { return done.load(); }, 100ms);
        }
        if (!finished) {
            std::printf("       stalled until %d CTS change(s)\n", pinChanges);
        }
        return finished;
    }
};

void closeWithIdlePins()
{
    Session s;
    s.openPort();
    check(watcherWaiting(s.port), "close: the watcher is blocked in WaitCommEvent");
    check(s.finishesWithoutPinChange([&s] { s.controller->close(); }),
          "close: returns without a CTS/DSR/DCD change");
    check(!s.port.open, "close: the COM handle is released");
    check(s.outcome.closedReports == 1 && s.outcome.lossReports == 0,
          "close: reported once, not as a lost device");
    check(s.port.threadHandles == 0, "close: no thread handle is leaked");

    s.openPort();
    check(watcherWaiting(s.port), "reopen: the watcher is waiting again");
    check(s.finishesWithoutPinChange([&s] { s.controller->close(); }),
          "reopen: the second close returns too");
}

void closeWithAssignedOutput()
{
    Session s(Controller::PinFunction::PTT);
    s.openPort();
    check(watcherWaiting(s.port), "RTS output: the watcher is blocked in WaitCommEvent");
    s.port.calls.clear();
    check(s.finishesWithoutPinChange([&s] { s.controller->close(); }),
          "RTS output: close returns without a pin change");
    const std::vector<std::string> expected{"aborted", "CLRRTS", "CloseHandle"};
    check(s.port.calls == expected,
          "RTS output: wait aborted, then RTS deasserted, then the handle closed");
}

void cancelBetweenWaits()
{
    Session s;
    s.port.cancelsToMiss = 3;
    s.openPort();
    check(watcherWaiting(s.port), "missed cancel: the watcher is blocked in WaitCommEvent");
    check(s.finishesWithoutPinChange([&s] { s.controller->close(); }),
          "missed cancel: close retries until the wait is aborted");
}

void destroyWhileOpen()
{
    Session s;
    s.openPort();
    check(watcherWaiting(s.port), "exit: the watcher is blocked in WaitCommEvent");
    check(s.finishesWithoutPinChange([&s] { s.controller.reset(); }),
          "exit: destroying the controller returns without a pin change");
    check(!s.port.open, "exit: the COM handle is released");
}

void pinChangeStillPublishes()
{
    Session s;
    std::atomic<int> presses{0};
    QObject::connect(s.controller.get(), &Controller::externalPttChanged, s.controller.get(),
                     [&presses](bool active) { presses += active ? 1 : 0; });
    s.openPort();
    check(watcherWaiting(s.port), "pedal: the watcher is blocked in WaitCommEvent");
    std::this_thread::sleep_for(30ms);
    setCts(s.port, true);
    check(waitUntil([&presses] { return presses.load() == 1; }, 2s),
          "pedal: a CTS change still publishes one PTT press");
    check(s.finishesWithoutPinChange([&s] { s.controller->close(); }),
          "pedal: close returns with the pedal held");
}

} // namespace

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("serial-win32-close"));
    QCoreApplication app(argc, argv);
    if (!profile.isValid()) {
        return 1;
    }

    closeWithIdlePins();
    closeWithAssignedOutput();
    cancelBetweenWaits();
    destroyWhileOpen();
    pinChangeStillPublishes();

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
