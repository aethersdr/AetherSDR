#pragma once

#include "models/TuningIndicatorModel.h"

#include <QString>
#include <QTimer>
#include <QWidget>

class QPaintEvent;

namespace AetherSDR {

// The tuning indicator's bar in the VFO flag (#1494): a fixed pointer over
// the center segment (the pitch) and one block that steps segment to segment.
// Green block under the pointer = centered (+/-20 Hz); amber block = off, on
// the side the slice is tuned in RF terms (right = above the signal); no block
// = no signal.
// RTTY: the same 7 slots as two halves of 3, the lower RF tone on the left and
// the upper on the right (as on the panadapter), the middle slot empty, a
// pointer and a block per tone.
// Visual only. Screen readers get the same text as the tooltip, as the
// accessible description: "centered", "tuned N Hz high/low" or "no signal";
// in RTTY the same words for both tones when their blocks share a box, else
// one statement per tone, for example "lower tone centered, upper tone tuned
// 30 Hz high".
//
// The widget itself never hides: the VFO flag's collapse hides and restores
// its children by their visibility, so State::Hidden draws nothing, takes no
// width (the RADE badge shares the frequency row) and is invisible to
// assistive technology instead.
class TuningIndicatorBar : public QWidget {
    Q_OBJECT
public:
    explicit TuningIndicatorBar(QWidget* parent = nullptr);

    // State::Hidden draws nothing and takes no width (outside CW and RTTY, other slices).
    void setReading(const TuningIndicatorModel::Reading& reading);
    const TuningIndicatorModel::Reading& reading() const { return m_reading; }

    // A suppressed bar keeps its reading but behaves as State::Hidden: the
    // frequency row has no room for it beside the duplex badge (#7702).
    void setSuppressed(bool suppressed);
    bool isShown() const { return !m_suppressed && m_reading.state != TuningIndicatorModel::State::Hidden; }

    QString accessibleValueText() const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QString stateText(TuningIndicatorModel::State state, int offsetHz) const;
    QString describedText() const;

    TuningIndicatorModel::Reading m_reading;
    bool m_suppressed{false};
    QTimer m_descriptionUpdate;
};

} // namespace AetherSDR
