#pragma once

#include "GuardedSlider.h"

#include <QString>
#include <QTimer>

namespace AetherSDR {

enum class SquelchGateState;

// The fill and tooltip follow each gate report. Assistive technology gets
// only a state that has held for a quarter second.
class SquelchSlider final : public GuardedSlider {
public:
    explicit SquelchSlider(QWidget* parent = nullptr);
    void setGate(SquelchGateState gate);

private:
    void announceGate();

    QTimer m_settle;
    QString m_liveLine;
    QString m_announcedLine;
};

} // namespace AetherSDR
