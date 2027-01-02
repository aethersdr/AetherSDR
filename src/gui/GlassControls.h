#pragma once

class QAbstractButton;
class QComboBox;
class QWidget;

// The app's drop-downs, check boxes and radio buttons, drawn the way AetherTX
// draws its own on a theme with glass, and left alone on any other.
// GlassPopups calls these once per control, as it is polished.
namespace AetherSDR::glasscontrol {

// The field and the list it opens (LightComboPaint.h). The list stays Qt's,
// with its keys, its signals and its view(). An item delegate that isn't Qt's
// keeps its rows.
void dress(QComboBox* combo);
// Names the color token that a sheet gives the field's text for a reason, such
// as an unsent change. Shown in bold. Repaint the combo after setting it.
inline constexpr const char* kCueInkProperty = "aetherCueInk";
// The window Qt makes around a drop-down's list.
void dressList(QWidget* box);

// A QCheckBox's or QRadioButton's box, at the size it has (CanonIndicators.h).
// One without a box, such as AetherRX's keys, stays as it is.
void dressIndicator(QAbstractButton* button);

}  // namespace AetherSDR::glasscontrol
