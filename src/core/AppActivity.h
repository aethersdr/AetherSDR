#pragma once

#include <QThread>

#include <utility>

// Holds, for the life of the process, the OS opt-outs that keep audio, DAX
// and TCI flowing while AetherSDR is hidden or muted: no App Nap (macOS), no
// power throttling (Windows); no-op on Linux. Never blocks system sleep; that
// is SleepInhibitor's job, and only while connected.
// Per-OS policy and caveats: docs/architecture/pipelines.md ("Thread QoS").
// Call once from the GUI thread after QApplication exists.
namespace AetherSDR {
#if defined(__APPLE__) || defined(_WIN32)
void keepAppActive();
#else
inline void keepAppActive() {}
#endif

// An OS activity held on and off: set() is idempotent, a failed begin leaves it
// released so the next set(true) retries, and destruction releases it. The
// begin/end hooks are the seam the test drives without OS calls.
class ActivityHold {
public:
    using BeginFn = void* (*)();
    using EndFn = void (*)(void*);

    ActivityHold(BeginFn begin, EndFn end) : m_begin(begin), m_end(end) {}
    ~ActivityHold() { set(false); }
    ActivityHold(const ActivityHold&) = delete;
    ActivityHold& operator=(const ActivityHold&) = delete;

    void set(bool held)
    {
        if (held && !m_token) {
            m_token = m_begin();
        } else if (!held && m_token) {
            m_end(std::exchange(m_token, nullptr));
        }
    }
    bool isHeld() const { return m_token != nullptr; }

private:
    BeginFn m_begin;
    EndFn m_end;
    void* m_token{nullptr};
};

// While a radio is connected, macOS holds an NSActivityLatencyCritical activity
// beside keepAppActive()'s. It asks macOS for its highest timer and I/O
// precision with the app in the background; no in-app measurement yet shows a
// difference. It changes no sleep or App Nap behaviour. Elsewhere begin returns
// nullptr and the hold stays released. One per RadioModel; the OS ORs them.
#ifdef Q_OS_MACOS
void* beginLatencyCriticalActivity();
void endLatencyCriticalActivity(void* token);
#else
inline void* beginLatencyCriticalActivity() { return nullptr; }
inline void endLatencyCriticalActivity(void*) {}
#endif

class LatencyCriticalHold : public ActivityHold {
public:
    LatencyCriticalHold()
        : ActivityHold(beginLatencyCriticalActivity, endLatencyCriticalActivity) {}
};

// Starts a thread that carries audio or data streams at High QoS: the GUI
// thread's class on macOS (performance cores), no power throttling on
// Windows, a no-op on Linux. Never add setPriority() or start(priority) to
// such a thread: on macOS an explicit priority silently cancels the QoS class.
inline void startStreamThread(QThread* thread)
{
    thread->setServiceLevel(QThread::QualityOfService::High);
    thread->start();
}
} // namespace AetherSDR
