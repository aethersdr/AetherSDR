#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace AetherSDR {

class AudioEngine;

namespace DeviceDiagnostics {

struct AudioBusType {
    QString type;
    QString source;
};

struct TxAudioResamplingRoute {
    bool voiceInputNormalizingTo48k{false};
    bool voiceEgressResamplingTo24k{false};
    bool radeResamplingTo24k{false};
};

// Mirrors AudioEngine::onTxAudioReady() route priority without requiring an
// audio device in diagnostics tests. RADE consumes the mic buffer first, DAX
// bypasses it, and normal voice always performs the 48 -> 24 kHz egress SRC.
inline constexpr TxAudioResamplingRoute txAudioResamplingRoute(
    bool radeMode,
    bool daxTxMode,
    bool voiceInputNeedsNormalization,
    bool radeInputNeedsResampling) noexcept
{
    if (radeMode) {
        return {
            .radeResamplingTo24k = radeInputNeedsResampling,
        };
    }
    if (daxTxMode) {
        return {};
    }
    return {
        .voiceInputNormalizingTo48k = voiceInputNeedsNormalization,
        .voiceEgressResamplingTo24k = true,
    };
}

inline QJsonObject txAudioResamplingDiagnostics(
    const TxAudioResamplingRoute& route, bool streaming)
{
    QJsonObject fields;
    fields["voice_input_normalizing_to_48k"] =
        streaming ? QJsonValue(route.voiceInputNormalizingTo48k) : QJsonValue();
    fields["voice_egress_resampling_to_24k"] =
        streaming ? QJsonValue(route.voiceEgressResamplingTo24k) : QJsonValue();
    fields["rade_resampling_to_24k"] =
        streaming ? QJsonValue(route.radeResamplingTo24k) : QJsonValue();
    return fields;
}

inline AudioBusType inferAudioBusType(const QString& description, const QByteArray& id)
{
    const QString text = (description + QLatin1Char(' ') + QString::fromLatin1(id)).toLower();

    if (text.contains(QStringLiteral("bluetooth"))
        || text.contains(QStringLiteral("airpods"))
        || text.contains(QStringLiteral(" bt "))
        || text.startsWith(QStringLiteral("bt "))
        || text.endsWith(QStringLiteral(" bt"))
        || text.contains(QStringLiteral("bth"))
        || text.contains(QStringLiteral("hfp"))
        || text.contains(QStringLiteral("sco"))) {
        return {QStringLiteral("Bluetooth"), QStringLiteral("name/id heuristic")};
    }

    if (text.contains(QStringLiteral("usb"))
        || text.contains(QStringLiteral("vid_"))
        || text.contains(QStringLiteral("pid_"))
        || text.contains(QStringLiteral("vid:"))
        || text.contains(QStringLiteral("pid:"))) {
        return {QStringLiteral("USB"), QStringLiteral("name/id heuristic")};
    }

    return {QStringLiteral("Unknown"), QStringLiteral("not exposed by Qt")};
}

QJsonObject buildAudioDevicesSnapshot(const AudioEngine* audio, const QJsonObject& snapshot);
QJsonObject buildAudioStartupSnapshot(const AudioEngine* audio, const QJsonObject& snapshot);
void annotateSliceAudioRoutes(QJsonObject* snapshot, const QJsonObject& audioDevices);

} // namespace DeviceDiagnostics
} // namespace AetherSDR
