#pragma once

namespace AetherSDR::NewInstallDefaults {

// Choices a new install starts with that an upgrade must not see. They are
// saved as if picked, because an upgraded store that never saved them reads
// the older fallback. Call once, after AppSettings::load().
void apply();

} // namespace AetherSDR::NewInstallDefaults
