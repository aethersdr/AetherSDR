#pragma once

#include <QAccessible>
#include <QApplication>
#include <QElapsedTimer>
#include <QWidget>

namespace AetherSDR {

class PeripheralLossAnnouncement {
public:
    void reset() { m_lastLoss.invalidate(); }

    void report(QWidget* panel, bool relay, const QString& message)
    {
        constexpr int kRepeatedLossIntervalMs = 10000;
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

        QWidget* target = panel->window();
        while (!target->isVisible() && target->parentWidget()) {
            target = target->parentWidget()->window();
        }
        if (!target->isVisible() && QApplication::activeWindow()) {
            target = QApplication::activeWindow();
        }
        QAccessibleAnnouncementEvent event(target, message);
        using Politeness = QAccessible::AnnouncementPoliteness;
        event.setPoliteness(relay ? Politeness::Polite : Politeness::Assertive);
        QAccessible::updateAccessibility(&event);
    }

private:
    QElapsedTimer m_lastLoss;
    bool m_lastHadRelay{false};
};

} // namespace AetherSDR
