#pragma once

#include "RoundedMenu.h"

#include <QColorDialog>

namespace AetherSDR {

// Options for a color dialog. A theme with glass pop-ups uses Qt's own dialog,
// which GlassPopups can dress; the others keep the system's color window.
inline QColorDialog::ColorDialogOptions glassColorOptions(QColorDialog::ColorDialogOptions options = {})
{
    if (glassMenus()) {
        options |= QColorDialog::DontUseNativeDialog;
    }
    return options;
}

}  // namespace AetherSDR
