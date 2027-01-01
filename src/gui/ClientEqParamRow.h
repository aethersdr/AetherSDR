#pragma once

#include "EqRowColors.h"
#include "core/ClientEq.h"
#include <QWidget>

#include <optional>

class QHBoxLayout;

namespace AetherSDR {

// Bottom-of-editor strip: one column per active band showing freq (Hz), gain
// (dB) and Q in the band's colour; the selected band's gain is boxed.
// Left-click selects; right-click offers numeric entry (#2655). Numeric writes go
// through ClientEq::setBand() (same path as canvas drags) and emit bandEdited()
// so the host can persist and redraw.
class ClientEqParamRow : public QWidget {
    Q_OBJECT

public:
    explicit ClientEqParamRow(QWidget* parent = nullptr);

    void setEq(ClientEq* eq);
    void setColors(const EqRowColors& colors);

signals:
    void bandSelected(int idx);
    // Fired when the user commits a numeric value via the column's
    // right-click context menu.  Host wiring connects this to
    // saveClientEqSettings() + canvas update().
    void bandEdited(int idx);

public slots:
    void refresh();           // rebuild columns to match current band count
    void refreshValues();     // update text without re-laying-out (drag path)
    void setSelectedBand(int idx);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    class Column;  // implemented in the .cpp

    void rebuild();
    void updateNarrow();

    ClientEq*    m_eq{nullptr};
    QHBoxLayout* m_layout{nullptr};
    int          m_selectedBand{-1};
    std::optional<EqRowColors> m_colors;
    // With m_colors: too many bands for the width, so the values go without
    // their units.
    bool         m_narrow{false};
    // With m_colors: the units fit in smaller text.
    bool         m_tight{false};
};

} // namespace AetherSDR
