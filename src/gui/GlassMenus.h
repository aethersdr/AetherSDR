#pragma once

class QMenu;

namespace AetherSDR::glassmenu {

// Gives a menu the Clear Obsidian glass of the title bar's menus on a theme
// that has glass menus, and hands back what it had on any other.
// Called once per menu, as it is polished; a menu that outlives a theme change
// follows it. Menus that use RoundedMenu.h themselves are left alone.
void dress(QMenu* menu);

}  // namespace AetherSDR::glassmenu
