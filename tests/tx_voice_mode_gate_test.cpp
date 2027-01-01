// txVoiceStagesAllowed(): which transmissions voice processing may touch.
// Walks every mode the HL2 knows (hl2::knownModeStrings, so a new mode without
// a row fails here), every spelling outside it, and every source.

#include "core/TxVoiceModeGate.h"
#include "core/backends/hl2/Hl2ModeVocabulary.h"
#include "models/ModeVocabulary.h"

#include <QMap>

#include <cstdio>

using namespace AetherSDR;

namespace {
int g_failures = 0;
int g_checks = 0;

void check(bool ok, const QString& what)
{
    ++g_checks;
    if (!ok) {
        std::printf("[FAIL] %s\n", qPrintable(what));
        ++g_failures;
    }
}
}  // namespace

int main()
{
    const QStringList& known = hl2::knownModeStrings();
    // Exercise the HL2 list and a capability fixture that also blocks AM, DSB and FM.
    const QStringList rxOnlyTxa{"SAM", "WBFM", "WFM", "DRM", "RTTY"};
    const QStringList rxOnlyRestricted = rxOnlyTxa + QStringList{"AM", "DSB", "FM", "NFM"};

    struct Row { bool txa; bool restricted; };
    const QMap<QString, Row> rows = {
        {"LSB", {true, true}},    {"USB", {true, true}},
        {"DSB", {true, false}},   {"AM", {true, false}},
        {"FM", {true, false}},    {"NFM", {true, false}},
        {"CW", {false, false}},   {"CWU", {false, false}}, {"CWL", {false, false}},
        {"DIGU", {false, false}}, {"DIGL", {false, false}},
        {"SAM", {false, false}},  {"DRM", {false, false}},
        {"WBFM", {false, false}}, {"WFM", {false, false}},
        {"RTTY", {false, false}},
    };
    check(known.size() == rows.size(), "one row per known mode, none extra");

    const TxAudioSource sources[] = {TxAudioSource::Microphone,
                                     TxAudioSource::ClientLeveled,
                                     TxAudioSource::EngineGenerated};
    for (const QString& mode : known) {
        check(rows.contains(mode), mode + " has a row");
        const Row row = rows.value(mode);
        for (TxAudioSource s : sources) {
            const bool sourceOk = s != TxAudioSource::EngineGenerated;
            for (const QString& spelling : {mode, mode.toLower()}) {
                for (bool passes : {false, true}) {
                    // Microphone audio that skipped the strip is a modem or a
                    // recording, not a voice.
                    const bool open = sourceOk && (passes || s != TxAudioSource::Microphone);
                    check(txVoiceStagesAllowed(spelling, s, passes, known, rxOnlyTxa)
                              == (row.txa && open),
                          spelling + " TXA build, source " + QString::number(int(s)));
                    check(txVoiceStagesAllowed(spelling, s, passes, known, rxOnlyRestricted)
                              == (row.restricted && open),
                          spelling + " restricted modes, source " + QString::number(int(s)));
                }
            }
            // No vocabulary at all: nothing is known, nothing is allowed.
            check(!txVoiceStagesAllowed(mode, s, true, {}, rxOnlyTxa),
                  mode + " refused without a vocabulary");
        }
    }

    // Outside the HL2's vocabulary: data modes by any name, other radios' voice
    // modes (AME, FMN) and things that are not modes at all.
    for (const QString& mode : {QString(), QString(" "), QString("USB "), QString("SSB"),
                                QString("FT8"), QString("FT4"),
                                QString("JT65"), QString("WSPR"), QString("PSK31"),
                                QString("DFM"), QString("DSTR"), QString("FDV"),
                                QString("FDVU"), QString("RADE"), QString("FREEDV"),
                                QString("CWR"), QString("AME"), QString("FMN"),
                                QString("SPEC"), QString("USBX"), QString("DIGI")}) {
        check(!known.contains(mode, Qt::CaseInsensitive), "\"" + mode + "\" is unknown");
        for (TxAudioSource s : sources)
            check(!txVoiceStagesAllowed(mode, s, true, known, rxOnlyTxa),
                  "unknown \"" + mode + "\" refused, source " + QString::number(int(s)));
    }
    // An analog voice mode classed as DAX TX mutes the mic: carrier only.
    for (const QString& mode : known) {
        if (isAnalogVoiceMode(mode)) {
            check(!isDaxTxMode(mode), mode + " transmits from the mic, not DAX");
        }
    }
    for (const char* mode : {"DIGU", "DIGL", "RTTY", "DFM", "NT"}) {
        check(isDaxTxMode(QString::fromLatin1(mode)), QString(mode) + " transmits from DAX");
    }

    // A source added without a decision here is refused, not assumed voice.
    check(!txVoiceStagesAllowed("USB", static_cast<TxAudioSource>(99), true, known, rxOnlyTxa),
          "an unknown source is refused");

    // AetherTX's AetherVoice stage: voice modes of every radio, nothing else.
    for (const QString& mode : {QString("USB"), QString("LSB"), QString("DSB"), QString("AM"),
                                QString("AME"), QString("FM"), QString("NFM"), QString("usb"),
                                QString()}) {
        check(txAetherVoiceAllowed(mode, rxOnlyTxa), "AetherVoice runs in \"" + mode + "\"");
    }
    for (const QString& mode : {QString("DIGU"), QString("DIGL"), QString("RTTY"), QString("CW"),
                                QString("CWL"), QString("DFM"), QString("FDVU"), QString("FDVL"),
                                QString("DSTR"), QString("RADE"), QString("digu"),
                                QString("SAM")}) {  // SAM: receive-only here
        check(!txAetherVoiceAllowed(mode, rxOnlyTxa), "AetherVoice stands by in " + mode);
    }

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
