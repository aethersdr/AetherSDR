#pragma once

#include <QJsonObject>
#include <QStringList>

#include <vector>

namespace AetherSDR {

class RadioSettingsScope;

// What one radio's modulator is asked to do for the voice: one per-radio
// `TxProcessing` feature document (docs/agents/settings.md). Everything is off
// by default, and a disabled stage's parameters are stored, not applied.
// `wanted` is the operator's wish; TxProcessingPolicy.h decides who runs it.
struct TxProcessingSettings {
    // The HL2's TXA rate, which bounds the EQ and CFC frequencies.
    static constexpr double kDspRateHz = 48000.0;

    struct PhaseRotator {
        bool wanted = false;
        double cornerHz = 338.0;
        int stages = 8;
        bool operator==(const PhaseRotator&) const = default;
    };
    struct EqBand {
        double hz = 0.0;
        double gainDb = 0.0;
        bool operator==(const EqBand&) const = default;
    };
    // Flat, with points at 0 and fs/2 so WDSP's ctfmode 0 never rolls off.
    struct Eq {
        bool wanted = false;
        double preampDb = 0.0;
        std::vector<EqBand> bands{{0.0, 0.0}, {1000.0, 0.0}, {8000.0, 0.0}, {24000.0, 0.0}};
        bool operator==(const Eq&) const = default;
    };
    struct Leveler {
        bool wanted = false;
        double maxGainDb = 5.0;
        int attackMs = 1;
        int decayMs = 500;
        bool operator==(const Leveler&) const = default;
    };
    struct CfcPoint {
        double hz = 0.0;
        double compressDb = 0.0;
        double postEqDb = 0.0;
        bool operator==(const CfcPoint&) const = default;
    };
    struct Cfc {
        bool wanted = false;
        double precompDb = 0.0;
        bool postEqEnabled = false;
        double postEqPreDb = 0.0;
        std::vector<CfcPoint> points{{200.0, 0.0, 0.0}, {1000.0, 0.0, 0.0},
                                     {2000.0, 0.0, 0.0}, {3000.0, 0.0, 0.0},
                                     {4000.0, 0.0, 0.0}};
        bool operator==(const Cfc&) const = default;
    };
    struct Compressor {
        bool wanted = false;
        double gainDb = 0.0;
        bool operator==(const Compressor&) const = default;
    };
    struct Cessb {
        bool wanted = false;
        bool operator==(const Cessb&) const = default;
    };

    PhaseRotator phaseRotator;
    Eq eq;
    Leveler leveler;
    Cfc cfc;
    Compressor compressor;
    Cessb cessb;

    bool operator==(const TxProcessingSettings&) const = default;

    // ---- ranges (SPEC-wdsp-txa-stages sections 2 and 7) ----
    // The TXA stages' own, not the AetherTX strip's: ClientCfc takes 2..10 bands
    // of 10..9990 Hz and 0..20 dB, ClientLeveler the same 20/10/5000 plus a hang.
    // A level match between the owners has to map one onto the other.

    static constexpr double kMinCornerHz = 50.0;    // WDSP's own clamp (phrot.c)
    static constexpr double kMaxCornerHz = 2000.0;
    static constexpr int kMinRotatorStages = 1;
    static constexpr int kMaxRotatorStages = 16;
    static constexpr int kMinEqBands = 4;           // WDSP ignores a shorter profile
    static constexpr int kMaxEqBands = 64;
    static constexpr double kMaxEqGainDb = 24.0;    // +/-
    static constexpr double kMaxEqPreampDb = 24.0;  // +/-; the spec gives no preamp range
    static constexpr double kMaxLevelerGainDb = 20.0;
    static constexpr int kMinLevelerAttackMs = 1;
    static constexpr int kMaxLevelerAttackMs = 10;
    static constexpr int kMinLevelerDecayMs = 1;
    static constexpr int kMaxLevelerDecayMs = 5000;
    static constexpr int kMinCfcPoints = 1;
    static constexpr int kMaxCfcPoints = 64;
    static constexpr double kMaxCfcPrecompDb = 16.0;
    static constexpr double kMaxCfcCompressDb = 16.0;
    static constexpr double kMaxCfcPostEqDb = 24.0; // +/-
    static constexpr double kMaxCompressorGainDb = 20.0;

    // Empty when the value may be used; otherwise the first reason why not.
    // EQ frequencies run 0..fs/2; CFC's are above 0 and BELOW fs/2, because a
    // last CFC frequency at fs/2 makes WDSP's output NaN.
    [[nodiscard]] static QString validate(const PhaseRotator& v);
    [[nodiscard]] static QString validate(const Eq& v);
    [[nodiscard]] static QString validate(const Leveler& v);
    [[nodiscard]] static QString validate(const Cfc& v);
    [[nodiscard]] static QString validate(const Compressor& v);
    [[nodiscard]] QString validate() const;

    // ---- the document ----

    static constexpr const char* kFeature = "TxProcessing";
    static constexpr int kSchemaVersion = 1;

    // An absent field is its default. A function with any field of the wrong
    // type or out of range is dropped whole to its defaults, i.e. off, and
    // named in `issues`; the other functions still load.
    static TxProcessingSettings fromJson(const QJsonObject& doc, QStringList* issues = nullptr);
    // Write `next` into `doc`. Only functions that differ from what `doc` loads
    // as are touched, and in those only the fields above, so a field of another
    // build survives (inside a band or point list it does not: lists are
    // replaced whole).
    static void mergeInto(QJsonObject& doc, const TxProcessingSettings& next);

    enum class LoadStatus {
        Loaded, Missing, NoSerial, NewerSchema, Unreadable,
    };
    // This radio's own row only: a family-wide row must not switch transmit
    // processing on for a radio nobody configured. Anything but Loaded is all
    // defaults, so all off.
    static TxProcessingSettings load(const RadioSettingsScope& scope,
                                     LoadStatus* status = nullptr,
                                     QStringList* issues = nullptr);

    enum class SaveResult {
        Saved, Unchanged, NoSerial, Invalid, NewerSchema, Unreadable, WriteFailed,
    };
    static SaveResult save(const RadioSettingsScope& scope, const TxProcessingSettings& next);
};

}  // namespace AetherSDR
