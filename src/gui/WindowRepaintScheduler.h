#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVariantMap>
#include <QWindow>

class QWidget;

namespace AetherSDR {

// QWidget keeps dirty regions until it handles UpdateRequest. Defer that
// delivery, not individual widgets or their model updates, so meters, moving
// overlays and QRhi surfaces share the same backing-store synchronization.
// Only windows containing a live pan are paced; no continuously running timer.
// Any watched window gets no delivery while it is minimized or unexposed: presenting
// to one can block the GUI thread, for over a second a frame on XWayland (#7286).
class WindowRepaintScheduler final : public QObject {
    Q_OBJECT
public:
    static WindowRepaintScheduler* ensureFor(QWidget* window, bool initiallyEnabled = true);
    // For every other window: held while hidden, not paced. ensureFor() may still add pacing.
    static void watch(QWidget* window);
    bool isEnabled() const { return m_enabled; }
    Q_INVOKABLE void setEnabled(bool enabled);
    // Bridge A/B control: sets this window, unless it is only watched, and the state
    // every scheduler created later starts in (e.g. a pan floated after the toggle).
    Q_INVOKABLE void setEnabledForProcess(bool enabled);
    static void clearProcessOverride();
    Q_INVOKABLE QVariantMap statsSnapshot(bool reset = false);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    WindowRepaintScheduler(QWidget* window, bool initiallyEnabled);
    void deliverPending();
    bool holdWhileHidden();
    void resumeIfShown();
    qint64 frameIntervalNs() const;

    QWidget* const m_window;
    QPointer<QWindow> m_exposeSource;
    QTimer m_timer;
    QElapsedTimer m_lastDelivery;
    QElapsedTimer m_statsClock;
    bool m_enabled{true};
    bool m_pacingChosen{true};
    bool m_delivering{false};
    bool m_pending{false};
    quint64 m_requests{0};
    quint64 m_deferred{0};
    quint64 m_deliveries{0};
};

} // namespace AetherSDR
