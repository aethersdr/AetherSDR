#include "FlexTxAudio.h"
#include "FlexBackend.h"
#include "FlexReceiveData.h"
#include "PanadapterStream.h"
#include "core/LogManager.h"
#include <QtEndian>
#include <algorithm>
#include <cstring>
#include <utility>

namespace AetherSDR {
namespace {
constexpr int kHeader = 28;
constexpr int kVoiceBytes = 240 * 2 * sizeof(qint16);
constexpr quint16 kStereo = 0x03e3;
constexpr quint16 kMono = 0x0123;
constexpr quint16 kOpus = 0x8005;

QByteArray frame(quint32 id, quint16 code, quint8 count, int payloadBytes)
{
    // Flex Opus uses the exact payload length even when the VITA word count rounds up.
    const int bytes = kHeader + payloadBytes;
    QByteArray packet(bytes, '\0');
    const quint32 type = code == kOpus ? 3u : 1u;
    const quint32 header = (type << 28) | (1u << 27) | (3u << 22) | (1u << 20)
        | (quint32(count) << 16) | quint32((bytes + 3) / 4);
    qToBigEndian(header, packet.data());
    qToBigEndian(id, packet.data() + 4);
    qToBigEndian<quint32>(0x001c2d, packet.data() + 8);
    qToBigEndian<quint32>(0x534c0000u | code, packet.data() + 12);
    return packet;
}
}

std::shared_ptr<TxAudioOutput> FlexBackend::createTxAudioOutput()
{
    const ReceiveDataLease binding = m_receiveData->sessionLease();
    if (!binding || !binding->current() || !isConnected() || connectionClosing()) { return {}; }
    auto writer = std::make_unique<FlexTxAudio>(binding, m_panStream, m_desktopPdAudio);
    return std::shared_ptr<FlexTxAudio>(writer.release(), [](FlexTxAudio* output) { output->deleteLater(); });
}

FlexTxAudio::FlexTxAudio(ReceiveDataLease binding, PanadapterStream* stream,
                         std::shared_ptr<FlexPdAudioTap> predistortion)
    : m_binding(std::move(binding)), m_predistortion(std::move(predistortion))
{
    if (!stream) { return; }
    // Qt retires the connection with the UDP worker. The lease also fences
    // queued calls across a rebind on the same worker.
    connect(this, &FlexTxAudio::packetReady, stream,
        [stream, lease = m_binding, revisions = m_revisions](const QByteArray& packet, const TxCoordinator::Context& context,
                                    const DaxTxAudioPermit& permit, const MicrophoneRoute& mic, quint64 revision) {
            const auto dispatch = context.beginDispatch(TxCoordinator::monotonicMs());
            if (!dispatch || !lease->current() || packet.size() < kHeader) { return; }
            const quint32 id = qFromBigEndian<quint32>(packet.constData() + 4);
            if (mic.streamId) {
                if (revision != revisions->mic.load() || mic.streamId != id || !mic.current()) { return; }
            } else if (revision != revisions->dax.load() || !permit.permitsStream(id)) {
                return;
            }
            stream->sendToRadio(packet);
        }, Qt::QueuedConnection);
}

void FlexTxAudio::clearDax()
{
    ++m_revisions->dax;
    m_pcm.clear();
    m_daxContext = {};
    m_permit = DaxTxAudioPermit::blocked();
}

void FlexTxAudio::clearMicrophone()
{
    ++m_revisions->mic;
    m_voice.clear();
    m_pacer.clear();
    m_micContext = {};
    m_longestGapMs = 0;
    m_lastTickMs = -1;
    // VOX and RX metering use the same continuous encoder between overs.
    // Discard stale media on every fence, but keep the codec on a live route.
    if (!m_mic.current() || !m_binding->current()) {
        m_codec.reset();
        m_mic = {};
    }
}

TxAudioOutput::Result FlexTxAudio::dax(const QByteArray& pcm, Format format, TxAudioSource source,
                                       const TxCoordinator::Context& context, quint32 id,
                                       const DaxTxAudioPermit& permit)
{
    Result result;
    const bool stereo = format == Format::FloatStereo;
    const int stride = stereo ? 2 * sizeof(float) : sizeof(qint16);
    const int bytes = kDaxFramesPerPacket * stride;
    if (pcm.isEmpty() || pcm.size() % stride) { return result; }
    if (!m_binding->current() || !permit.permitsStream(id)
        || !context.permitsDispatch(TxCoordinator::monotonicMs())) {
        result.refused = daxPacketCount(pcm.size(), format);
        return result;
    }
    if (format != m_format || source != m_source || !m_permit.sameGrant(permit)
        || !m_daxContext.sameContext(context)) {
        clearDax();
        m_format = format;
        m_source = source;
        m_permit = permit;
        m_daxContext = context;
    }
    if (stereo && m_predistortion && m_predistortion->takeFloatStereo(pcm)) {
        result.queued = daxPacketCount(pcm.size(), format);
        return result;
    }
    m_pcm.append(pcm);
    qsizetype offset = 0;
    while (m_pcm.size() - offset >= bytes) {
        if (!permit.permitsStream(id) || !m_binding->current()
            || !context.permitsDispatch(TxCoordinator::monotonicMs())) {
            result.refused = daxPacketCount(m_pcm.size() - offset, format);
            clearDax();
            return result;
        }
        QByteArray packet = frame(id, stereo ? kStereo : kMono, m_count, bytes);
        if (stereo) {
            qToBigEndian<quint32>(m_pcm.constData() + offset, bytes / sizeof(float), packet.data() + kHeader);
        } else {
            std::memcpy(packet.data() + kHeader, m_pcm.constData() + offset, bytes);
        }
        m_count = (m_count + 1) & 0xf;
        ++result.queued;
        offset += bytes;
        emit packetReady(packet, context, permit, {}, m_revisions->dax.load());
    }
    m_pcm.remove(0, offset);
    return result;
}

void FlexTxAudio::microphone(const QByteArray& pcm, const TxCoordinator::Context& context,
                             const MicrophoneRoute& route, bool transmitting)
{
    if (!m_binding->current() || !route.current() || !context.permitsDispatch(TxCoordinator::monotonicMs())
        || pcm.isEmpty() || pcm.size() % (2 * sizeof(qint16))) { return; }
    const bool newRoute = route.live != m_mic.live || route.streamId != m_mic.streamId;
    if (newRoute || !m_micContext.sameContext(context)) {
        clearMicrophone();
        if (newRoute) { m_codec.reset(); }
        m_mic = route;
        m_micContext = context;
    }
    if (m_predistortion && m_predistortion->takeInt16Stereo(pcm)) { return; }
    if (!m_codec) {
        m_codec = std::make_unique<OpusCodec>();
        if (!m_codec->isValid()) {
            qCWarning(lcAudio) << "Flex: Opus TX codec unavailable, microphone transport disabled";
        }
    }
    if (!m_codec->isValid()) { return; }
    m_voice.append(pcm);
    while (m_voice.size() >= kVoiceBytes) {
        const QByteArray opus = m_codec->encode(m_voice.left(kVoiceBytes));
        m_voice.remove(0, kVoiceBytes);
        if (opus.isEmpty()) { continue; }
        QByteArray packet = frame(route.streamId, kOpus, 0, int(opus.size()));
        std::memcpy(packet.data() + kHeader, opus.constData(), opus.size());
        if (m_pacer.enqueue({std::move(packet), context})) {
            ++m_drops;
            if (!m_dropTimer.isValid() || m_dropTimer.hasExpired(1000)) {
                qCWarning(lcAudio) << "FlexTxAudio: Opus TX pacing queue overflow — dropped"
                                   << m_drops << "oldest 10 ms packet(s); queue depth" << m_pacer.queueDepth()
                                   << "; longest wait between sends" << m_longestGapMs << "ms; transmitting"
                                   << transmitting;
                m_longestGapMs = 0;
                m_drops = 0;
                m_dropTimer.restart();
            }
        }
    }
}

void FlexTxAudio::tick(qint64 elapsedMs)
{
    if (!m_mic.streamId) { return; }
    if (!m_binding->current() || !m_mic.current()) {
        clearMicrophone();
        return;
    }
    if (m_lastTickMs >= 0) {
        m_longestGapMs = std::max(m_longestGapMs, elapsedMs - m_lastTickMs);
    }
    m_lastTickMs = elapsedMs;
    const auto drain = m_pacer.takeDue(elapsedMs, TxCoordinator::monotonicMs(), m_count);
    if (m_pacer.queueDepth() <= OpusTxPacer::kMaxPacketsPerDrain) {
        m_longestGapMs = 0;
    }
    for (const auto& packet : drain.packets) {
        emit packetReady(packet.payload, packet.context, {}, m_mic, m_revisions->mic.load());
    }
}

TxPacingStats FlexTxAudio::pacing() const
{
    return {m_pacer.queueDepth(), m_pacer.maxQueueDepth(), m_pacer.packetsSent(),
            m_pacer.catchUpPackets(), m_pacer.droppedPackets()};
}
} // namespace AetherSDR
