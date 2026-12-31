#pragma once

#include "CanonWindow.h"

#include <QPointer>

#include <array>

class QButtonGroup;
class QLabel;
class QPushButton;
class QSpinBox;

namespace AetherSDR {

class LpMeterApplet;
class LpMeterConnection;

// What can be set on a TelePost LP-100A over its cable, opened from the gear in
// the applet's title bar, and the full scale of the applet's power gauge.
// Non-modal; a change applies at once. The meter has only "next" commands, so a
// mark moves when a reading shows the change, never when it is asked for.
class LpMeterSettingsDialog : public CanonWindow {
    Q_OBJECT

public:
    // Open the window, or raise the one `owner` already has.
    static void open(LpMeterConnection* connection, LpMeterApplet* applet, QWidget* owner);

    LpMeterSettingsDialog(LpMeterConnection* connection, LpMeterApplet* applet, QWidget* parent);

private:
    void refresh();
    void refreshScales();

    QPointer<LpMeterConnection> m_connection;
    QPointer<LpMeterApplet> m_applet;
    QButtonGroup* m_power{nullptr};
    QButtonGroup* m_alarm{nullptr};
    QPushButton* m_screen{nullptr};
    std::array<QSpinBox*, 3> m_scales{};   // by power range: high, mid, low
    QLabel* m_status{nullptr};
    bool m_failed{false};                  // the last change did not arrive
};

} // namespace AetherSDR
