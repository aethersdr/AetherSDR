#pragma once

#include <QJsonObject>
#include <QLatin1String>
#include <QString>

#include <array>
#include <atomic>
#include <cstddef>

namespace AetherSDR {

// Why a block of DAX/TCI transmit audio went no further than AudioEngine.
// Each value is one early return in feedDaxTxAudio(), feedDaxTxAudioInternal(),
// or the final permit check in emitDaxTxPacket(). Until these were counted, every one of
// them looked the same from outside: the TX meter moves and no RF comes out
// (#4640).
enum class DaxTxFeedDrop {
    WsprActive,            // the built-in WSPR beacon owns the stream for its frame
    StreamNotSelected,     // no confirmed, selected dax_tx stream for this client
    NoTxContext,           // the transmit coordinator did not admit this audio
    RadioNotTransmitting,  // low-latency route: the radio is not keyed
    MicVoiceActive,        // radio DAX route: a microphone voice over owns TX
    InputRejected,         // the block was refused as oversized
    PacketNotPermitted,    // built, then refused at the final stream permit
    Count
};

// Counts are per AudioEngine and only ever grow. Written on the audio path,
// read from the GUI thread for diagnostics, so every field is atomic.
class DaxTxFeedCounters {
public:
    static QLatin1String name(DaxTxFeedDrop drop)
    {
        switch (drop) {
        case DaxTxFeedDrop::WsprActive:           return QLatin1String("wspr_active");
        case DaxTxFeedDrop::StreamNotSelected:    return QLatin1String("stream_not_selected");
        case DaxTxFeedDrop::NoTxContext:          return QLatin1String("no_tx_context");
        case DaxTxFeedDrop::RadioNotTransmitting: return QLatin1String("radio_not_transmitting");
        case DaxTxFeedDrop::MicVoiceActive:       return QLatin1String("mic_voice_active");
        case DaxTxFeedDrop::InputRejected:        return QLatin1String("input_rejected");
        case DaxTxFeedDrop::PacketNotPermitted:   return QLatin1String("packet_not_permitted");
        case DaxTxFeedDrop::Count:                break;
        }
        return QLatin1String("unknown");
    }

    void noteBlock() { m_blocks.fetch_add(1, std::memory_order_relaxed); }
    void notePacketSent() { m_packetsSent.fetch_add(1, std::memory_order_relaxed); }
    // A host-modulating radio (Hermes-Lite 2) has no packet plane: the block is
    // handed to the backend's modulator whole.
    void noteHostBlock() { m_hostBlocks.fetch_add(1, std::memory_order_relaxed); }
    void noteDrop(DaxTxFeedDrop drop)
    {
        const auto index = static_cast<std::size_t>(drop);
        if (index >= m_drops.size()) { return; }
        m_drops[index].fetch_add(1, std::memory_order_relaxed);
        m_lastDrop.store(static_cast<int>(index), std::memory_order_relaxed);
    }

    quint64 blocks() const { return m_blocks.load(std::memory_order_relaxed); }
    quint64 packetsSent() const { return m_packetsSent.load(std::memory_order_relaxed); }
    quint64 hostBlocks() const { return m_hostBlocks.load(std::memory_order_relaxed); }
    quint64 drops(DaxTxFeedDrop drop) const
    {
        const auto index = static_cast<std::size_t>(drop);
        return index < m_drops.size() ? m_drops[index].load(std::memory_order_relaxed) : 0;
    }

    QJsonObject toJson() const
    {
        QJsonObject dropped;
        for (std::size_t i = 0; i < m_drops.size(); ++i) {
            dropped[name(static_cast<DaxTxFeedDrop>(i))] =
                static_cast<qint64>(m_drops[i].load(std::memory_order_relaxed));
        }
        const int last = m_lastDrop.load(std::memory_order_relaxed);
        return {
            {QStringLiteral("blocks_in"), static_cast<qint64>(blocks())},
            {QStringLiteral("packets_sent"), static_cast<qint64>(packetsSent())},
            {QStringLiteral("blocks_to_host_modulator"), static_cast<qint64>(hostBlocks())},
            {QStringLiteral("dropped"), dropped},
            {QStringLiteral("last_drop"), last < 0
                ? QString() : QString(name(static_cast<DaxTxFeedDrop>(last)))},
        };
    }

private:
    std::atomic<quint64> m_blocks{0};
    std::atomic<quint64> m_packetsSent{0};
    std::atomic<quint64> m_hostBlocks{0};
    std::array<std::atomic<quint64>, static_cast<std::size_t>(DaxTxFeedDrop::Count)> m_drops{};
    std::atomic<int> m_lastDrop{-1};
};

} // namespace AetherSDR
