#pragma once

#include "core/OpusCodec.h"
#include "core/backends/flex/FlexPdTap.h"
#include "core/backends/flex/OpusTxPacer.h"
#include "core/ReceiveData.h"
#include "core/backends/TxAudioOutput.h"
#include <QElapsedTimer>
#include <QObject>

namespace AetherSDR {

class PanadapterStream;

class FlexTxAudio final : public QObject, public TxAudioOutput {
    Q_OBJECT
public:
    explicit FlexTxAudio(ReceiveDataLease binding, PanadapterStream* stream,
                         std::shared_ptr<FlexPdAudioTap> predistortion = {});
    void microphone(const QByteArray& int16Stereo, const TxCoordinator::Context& context,
                    const MicrophoneRoute& route, bool transmitting) override;
    Result dax(const QByteArray& pcm, Format format, TxAudioSource source,
               const TxCoordinator::Context& context, quint32 id, const DaxTxAudioPermit& permit) override;
    void tick(qint64 elapsedMs) override;
    void clearDax() override;
    void clearMicrophone() override;
    void resetSequence() override { m_count = 0; }
    TxPacingStats pacing() const override;

signals:
    void packetReady(const QByteArray& packet, const AetherSDR::TxCoordinator::Context& context,
                     const AetherSDR::DaxTxAudioPermit& permit, const AetherSDR::MicrophoneRoute& microphone,
                     quint64 revision);

private:
    // A format change or explicit discard can retire queued media without
    // changing the operation, the stream grant, or the UDP binding.
    struct Revisions {
        std::atomic<quint64> dax{0};
        std::atomic<quint64> mic{0};
    };
    const std::shared_ptr<Revisions> m_revisions = std::make_shared<Revisions>();
    const ReceiveDataLease m_binding;
    const std::shared_ptr<FlexPdAudioTap> m_predistortion;
    quint8 m_count = 0;
    QByteArray m_pcm;
    Format m_format = Format::FloatStereo;
    TxAudioSource m_source = TxAudioSource::Microphone;
    DaxTxAudioPermit m_permit = DaxTxAudioPermit::blocked();
    TxCoordinator::Context m_daxContext;
    TxCoordinator::Context m_micContext;
    MicrophoneRoute m_mic;
    QByteArray m_voice;
    std::unique_ptr<OpusCodec> m_codec;
    OpusTxPacer m_pacer;
    QElapsedTimer m_dropTimer;
    quint64 m_drops = 0;
    qint64 m_lastTickMs = -1;
    qint64 m_longestGapMs = 0;
};

} // namespace AetherSDR
