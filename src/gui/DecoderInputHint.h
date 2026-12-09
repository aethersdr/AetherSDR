#pragma once

#include <QCoreApplication>
#include <QString>

namespace AetherSDR {

struct DecoderInputHint {
    QString text;
    QString reason;
};

inline DecoderInputHint decoderInputHint(bool usesSharedAudio, bool daxTransportUnavailable)
{
    if (usesSharedAudio) {
        return {QCoreApplication::translate("MainWindow", "RX: shared audio"),
                QCoreApplication::translate("MainWindow",
                    "Decoding the shared receive audio, which mixes every audible slice and "
                    "follows speaker gain and mute. Assign a DAX RX channel (1-8) to the "
                    "selected slice to decode it on its own.")};
    }
    if (daxTransportUnavailable) {
        return {QCoreApplication::translate("MainWindow", "RX: unavailable"),
                QCoreApplication::translate("MainWindow",
                    "No receive audio: the selected slice's DAX transport is unavailable.")};
    }
    return {};
}

} // namespace AetherSDR
