#pragma once

namespace AetherSDR {

class PlasmaArtwork;

// Draws AetherSDR's standard controls with the active theme's artwork when that
// theme is a Plasma Style (RFC #8394). With any other theme it does nothing.
namespace PlasmaControls {

// Sets the application's style. Call once, before the first window.
void install();

// The artwork in use. Null unless the theme is a Plasma Style.
PlasmaArtwork* artwork();

} // namespace PlasmaControls
} // namespace AetherSDR
