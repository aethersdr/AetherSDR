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
// Visual only. Screen readers get the same text as the tooltip, as the
// accessible description: "centered", "tuned N Hz high/low" or "no signal".
//
// The widget itself never hides: the VFO flag's collapse hides and restores
// its children by their visibility, so State::Hidden draws nothing, takes no
// width (the RADE badge shares the frequency row) and is invisible to
// assistive technology instead.
class TuningIndicatorBar : public QWidget {
    Q_OBJECT
public:
    explicit TuningIndicatorBar(QWidget* parent = nullptr);

    // State::Hidden draws nothing and takes no width (outside CW, other slices).
    void setReading(const TuningIndicatorModel::Reading& reading);
    const TuningIndicatorModel::Reading& reading() const { return m_reading; }

    QString accessibleValueText() const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    TuningIndicatorModel::Reading m_reading;
    QTimer m_descriptionUpdate;
};

} // namespace AetherSDR
