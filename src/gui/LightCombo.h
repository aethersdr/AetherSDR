#pragma once

#include "GuardedSlider.h"

namespace AetherSDR {

class LightComboPopup;

// AetherTX's drop-down list. The field and the list that opens from it are
// drawn here, in the light of the stage pages; nothing of the platform's style
// or its popup is used. It is a QComboBox in everything else: the model, the
// values and signals, the keys while closed. It declares no Q_OBJECT, so
// accessibility and the automation bridge go on seeing the class they know.
//
// Open, it takes Up, Down, Home, End, Page Up and Page Down, typing a name,
// Return or Space to choose and Escape to leave. It closes when it is disabled
// or its lines change.
class LightCombo final : public GuardedComboBox
{
public:
    explicit LightCombo(QWidget* parent = nullptr, int fontPixels = 11);

    void showPopup() override;
    void hidePopup() override;
    [[nodiscard]] bool isOpen() const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void changeEvent(QEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    friend class LightComboPopup;
    void choose(int row);
    [[nodiscard]] QFont textFont() const;

    int m_fontPixels;
    LightComboPopup* m_popup{nullptr};
};

} // namespace AetherSDR
