#pragma once

#include <QJsonObject>
#include <QString>

namespace AetherSDR {

class RadioSettingsScope;

// Configuration of the linearity check: one JSON object under a single root key
// ("TxLinearity"), read and written as a unit.
//
// Shape:
//   {"daxChannel":int, "averages":int, "timeoutSec":int, "window":string,
//    "maxOrder":int, "powerSource":string}
// What is owed to one radio is in that radio's own "TxLinearity" document of
// the radio_settings store; see owedTuneMode() and owedReceiver().
//
// There is no legacy-flat-key migration here because this feature has never
// shipped: the object is the only shape its settings have ever had.
//
// WHAT IS DELIBERATELY ABSENT. That a dummy load is connected is never stored:
// the operator's click on the test button confirms it, for that one test.
//
// The transmit timeout IS persisted, but restoring it can only ever tighten
// the interlock: TxLinearitySafety::setLimits() refuses a value that loosens a
// limit without an explicit override, so a corrupted or hand-edited stored
// value cannot quietly widen the transmit window.
struct TxLinearitySettings {
    int daxChannel = 4;   // C-QUAM and WFM start at 1
    int averages = 8;
    int timeoutSec = 10;
    QString window = QStringLiteral("blackman-harris-7");
    int maxOrder = 7;
    QString powerSource = QStringLiteral("radio");   // or a device: "pgxl", "tgxl", "lp100a", ...

    // Read the whole object, falling back to the defaults above for any field
    // the stored document is missing or has stored with the wrong type. A
    // partially-written or hand-edited document degrades field by field rather
    // than resetting the operator's whole setup.
    static TxLinearitySettings load();

    // Write the whole object atomically under the single root key.
    void save() const;

    // Clamp every field into the range its control accepts. Called by load(),
    // so a stored document that is out of range — from an older build with
    // different limits, or from a hand edit — can never drive a control past
    // its bounds or hand the analyzer an unusable FFT configuration.
    void clampToValidRanges();

    // The tune generator setting a two-tone test replaced on one radio, kept
    // until that radio has it back, so that a crash or a dropped connection
    // cannot leave the operator's TUNE button sending two tones.
    // Empty: nothing is owed. A write that fails is logged and returns false.
    static QString owedTuneMode(const RadioSettingsScope& radio);
    static bool setOwedTuneMode(const RadioSettingsScope& radio, const QString& mode);

    // The same for the operator's receiver while it listens to the sampler: its
    // antenna, full duplex and mutes, as TxLinearityModel wrote them.
    static QJsonObject owedReceiver(const RadioSettingsScope& radio);
    static bool setOwedReceiver(const RadioSettingsScope& radio, const QJsonObject& receiver);

    static QString rootKey();   // "TxLinearity"
};

}  // namespace AetherSDR
