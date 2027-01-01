#include "NewInstallDefaults.h"

#include "DisplaySettings.h"
#include "VuMeterSettings.h"
#include "core/AppSettings.h"

namespace AetherSDR::NewInstallDefaults {

void apply()
{
    AppSettings& settings = AppSettings::instance();
    if (!settings.createdNewStore()) {
        return;
    }
    DisplaySettings::setSmartMtr(true);
    VuMeterSettingsCodec::Snapshot meter;
    meter.multiScale = true;
    settings.setValue(VuMeterSettingsCodec::kSettingsKey, VuMeterSettingsCodec::encode(meter));
    settings.save();
}

} // namespace AetherSDR::NewInstallDefaults
