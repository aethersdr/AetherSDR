#pragma once

#include <QAccessible>
#include <QApplication>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

namespace AetherSDR {

class PeripheralLossAnnouncement {
public:
    PeripheralLossAnnouncement()
    {
        constexpr int kRecoveryDelayMs = 1000;
        m_recovery.setSingleShot(true);
        m_recovery.setInterval(kRecoveryDelayMs);
        QObject::connect(&m_recovery, &QTimer::timeout, &m_recovery, [this]() {
            m_lastLoss.invalidate();
            if (QAccessible::isActive()) {
                announce(m_panel, true, m_restored);
            }
        });
    }

    void reset()
    {
        m_recovery.stop();
        m_lastLoss.invalidate();
    }

    void observe(QWidget* panel, bool direct, bool relay, const QString& restored)
    {
        // After losing only the direct path, the surviving relay is not a recovery.
        if (!m_lastLoss.isValid() || (!direct && (m_lastHadRelay || !relay))) {
            m_recovery.stop();
            return;
        }
        m_panel = panel;
        m_restored = restored;
        if (!m_recovery.isActive()) {
            m_recovery.start();
        }
    }

    void report(QWidget* panel, bool relay, const QString& message)
    {
        constexpr int kRepeatedLossIntervalMs = 10000;
        m_recovery.stop();
        if (!QAccessible::isActive()) {
            return;
        }
        // Losing the remaining control path always escalates immediately.
        if (relay == m_lastHadRelay && m_lastLoss.isValid()
            && !m_lastLoss.hasExpired(kRepeatedLossIntervalMs)) {
            return;
        }
        m_lastHadRelay = relay;
        m_lastLoss.start();

        announce(panel, relay, message);
    }

private:
    static void announce(QWidget* panel, bool polite, const QString& message)
    {
        QWidget* target = panel->window();
        while (!target->isVisible() && target->parentWidget()) {
            target = target->parentWidget()->window();
        }
        if (!target->isVisible() && QApplication::activeWindow()) {
            target = QApplication::activeWindow();
        }
        QAccessibleAnnouncementEvent event(target, message);
        using Politeness = QAccessible::AnnouncementPoliteness;
        event.setPoliteness(polite ? Politeness::Polite : Politeness::Assertive);
        QAccessible::updateAccessibility(&event);
    }

    QTimer m_recovery;
    QWidget* m_panel{nullptr}; // Owns this helper.
    QString m_restored;
    QElapsedTimer m_lastLoss;
    bool m_lastHadRelay{false};
};

} // namespace AetherSDR
