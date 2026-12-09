#pragma once

// SpotHub's band for a spot, and the bands its Spot List can filter (#7742).
//
// The Band column and the "Bands:" checkboxes are built from the same table,
// BandDefs.h's kBands, so every band the column can show has a checkbox.
// Before #7742 the column used its own HF + 2 m list and the checkboxes a
// fixed 160m..6m list: a 2 m spot had a band but no checkbox, and a 70 cm
// spot had no band at all, so neither could be hidden.

#include "models/BandDefs.h"
#include "models/BandSettings.h"

#include <QString>
#include <QStringList>

namespace AetherSDR::SpotBands {

// The band name a spot at freqMhz is filed under, or an empty string when it
// is in no amateur band (such a spot is always shown).
//
// 60 m is the one exception to kBands: its entry is the FCC channel range
// (5.3305..5.4064 MHz), which gates PTT and must not widen (#4723), while
// other countries' 60 m allocations run from about 5.25 to 5.45 MHz. SpotHub
// keeps its old 5.0..5.5 MHz span so those spots stay filed under 60m.
inline QString bandForFrequency(double freqMhz)
{
    if (freqMhz >= 5.0 && freqMhz <= 5.5)
        return QStringLiteral("60m");
    const QString band = BandSettings::bandForFrequency(freqMhz);
    return band == QLatin1String("GEN") ? QString() : band;
}

// Every band bandForFrequency() can return, low to high: one checkbox each.
inline QStringList filterBands()
{
    QStringList bands;
    bands.reserve(kBandCount);
    for (const BandDef& b : kBands)
        bands.append(QString::fromLatin1(b.name));
    return bands;
}

} // namespace AetherSDR::SpotBands
