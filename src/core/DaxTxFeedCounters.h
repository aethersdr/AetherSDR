#pragma once

#include <QJsonObject>
#include <QLatin1String>
#include <QString>

#include <array>
#include <atomic>
#include <cstddef>

namespace AetherSDR {

// Counters for transmit audio that stops before the radio (#4640), one set in
// the TCI IO worker and one in AudioEngine. Written on a realtime or IO thread
// and read from the GUI thread, so every field is atomic.

// One sequence across every counter set, so a reader can tell which layer's
// last outcome is the newer one.
inline quint64 nextTxAudioSequence()
{
    static std::atomic<quint64> sequence{0};
    return sequence.fetch_add(1, std::memory_order_relaxed) + 1;
}

template <typename Reason, std::size_t N>
class TxAudioDropCounters {
public:
    static constexpr qint64 kLogIntervalMs = 5000;

    // What happened to the most recent block: the counts run from app start,
    // so "some audio got out once" does not say audio is getting out now.
    enum class Outcome : int { None, Out, Dropped };

    void noteIn() { m_in.fetch_add(1, std::memory_order_relaxed); }
    void noteOut()
    {
        m_out.fetch_add(1, std::memory_order_relaxed);
        m_lastOutcome.store(static_cast<int>(Outcome::Out), std::memory_order_relaxed);
        m_lastOutcomeSeq.store(nextTxAudioSequence(), std::memory_order_relaxed);
    }

    // True when this drop should be logged: once per episode, not per block.
    // A line is due when the reason differs from the last one logged, or audio
    // got through since, and kLogIntervalMs has passed. nowMs is any monotonic
    // clock. Zero means count and log only. A delayed bridge drop must
    // also leave a newer outcome on this thread intact.
    bool noteDrop(Reason reason, qint64 nowMs, quint64 outcomeSeq = nextTxAudioSequence())
    {
        const auto index = static_cast<std::size_t>(reason);
        if (index >= N) { return false; }
        m_drops[index].fetch_add(1, std::memory_order_relaxed);
        if (outcomeSeq > lastOutcomeSequence()) {
            m_lastDrop.store(static_cast<int>(index), std::memory_order_relaxed);
            m_lastOutcome.store(static_cast<int>(Outcome::Dropped), std::memory_order_relaxed);
            m_lastOutcomeSeq.store(outcomeSeq, std::memory_order_relaxed);
        }
        const quint64 out = m_out.load(std::memory_order_relaxed);
        const bool newEpisode = m_loggedReason.load(std::memory_order_relaxed) != static_cast<int>(index)
            || m_loggedOut.load(std::memory_order_relaxed) != out;
        if (!newEpisode || nowMs - m_loggedAtMs.load(std::memory_order_relaxed) < kLogIntervalMs) {
            return false;
        }
        m_loggedReason.store(static_cast<int>(index), std::memory_order_relaxed);
        m_loggedOut.store(out, std::memory_order_relaxed);
        m_loggedAtMs.store(nowMs, std::memory_order_relaxed);
        return true;
    }

    quint64 in() const { return m_in.load(std::memory_order_relaxed); }
    quint64 out() const { return m_out.load(std::memory_order_relaxed); }
    quint64 drops(Reason reason) const
    {
        const auto index = static_cast<std::size_t>(reason);
        return index < N ? m_drops[index].load(std::memory_order_relaxed) : 0;
    }
    int lastDrop() const { return m_lastDrop.load(std::memory_order_relaxed); }
    Outcome lastOutcome() const
    {
        return static_cast<Outcome>(m_lastOutcome.load(std::memory_order_relaxed));
    }
    // 0 until there is an outcome; larger is newer, across both layers.
    quint64 lastOutcomeSequence() const { return m_lastOutcomeSeq.load(std::memory_order_relaxed); }
    // "none", `outName` or "dropped", for the published counts.
    QString lastOutcomeName(QLatin1String outName) const
    {
        switch (lastOutcome()) {
        case Outcome::Out:     return QString(outName);
        case Outcome::Dropped: return QStringLiteral("dropped");
        case Outcome::None:    break;
        }
        return QStringLiteral("none");
    }

private:
    std::atomic<quint64> m_lastOutcomeSeq{0};
    std::atomic<int> m_lastOutcome{static_cast<int>(Outcome::None)};
    std::atomic<quint64> m_in{0};
    std::atomic<quint64> m_out{0};
    std::array<std::atomic<quint64>, N> m_drops{};
    std::atomic<int> m_lastDrop{-1};
    std::atomic<int> m_loggedReason{-1};
    std::atomic<quint64> m_loggedOut{0};
    std::atomic<qint64> m_loggedAtMs{-kLogIntervalMs};
};

// Why a block of transmit audio on the DAX path went no further than
// AudioEngine. Each value is one early return in feedDaxBridgeTxAudio(),
// feedDaxTxAudio(), feedDaxTxAudioInternal() or sendModemTxAudio(), or the
// final permit check before queuing a transport packet.
enum class DaxTxFeedDrop {
    WsprActive,            // the built-in WSPR beacon owns the stream for its frame
    RadeActive,            // DAX bridge audio while RADE owns transmit audio
    DaxTxModeOff,          // DAX bridge audio while the engine's DAX TX mode is off
    TciActive,             // a TCI client is feeding this over's audio; another DAX source yields
    StreamNotSelected,     // no confirmed, selected dax_tx stream for this client
    NoTxContext,           // the transmit coordinator did not admit this audio
    RadioNotTransmitting,  // the radio is not keyed for this audio (low-latency route, modem PTT gate)
    MicVoiceActive,        // radio DAX route: a microphone voice over owns TX
    InputRejected,         // the block was refused as oversized
    PacketNotPermitted,    // refused at delivery, including a retired writer
    Count
};

class DaxTxFeedCounters {
public:
    static QLatin1String name(DaxTxFeedDrop drop)
    {
        switch (drop) {
        case DaxTxFeedDrop::WsprActive:           return QLatin1String("wspr_active");
        case DaxTxFeedDrop::RadeActive:           return QLatin1String("rade_active");
        case DaxTxFeedDrop::DaxTxModeOff:         return QLatin1String("dax_tx_mode_off");
        case DaxTxFeedDrop::TciActive:            return QLatin1String("tci_active");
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
    // Audio a program plays while the radio is in receive is expected, not a
    // fault, so its line is informational. So is DAX bridge audio while RADE,
    // a voice mode or a TCI client owns transmit: a program that plays all
    // the time reaches these gates on every block.
    static bool expectedWhenIdle(DaxTxFeedDrop drop)
    {
        return drop == DaxTxFeedDrop::RadioNotTransmitting || drop == DaxTxFeedDrop::RadeActive
            || drop == DaxTxFeedDrop::DaxTxModeOff || drop == DaxTxFeedDrop::TciActive;
    }

    // RADE and a TCI client each send their own audio down this path. DAX
    // bridge audio refused while either owns transmit is counted, but it does
    // not stand for the over: one block from a program left playing would
    // otherwise fail a healthy RADE or TCI over.
    static bool decidesOutcome(DaxTxFeedDrop drop)
    {
        return drop != DaxTxFeedDrop::RadeActive && drop != DaxTxFeedDrop::TciActive;
    }

    void noteBlock() { m_counts.noteIn(); }
    void notePacketSent()
    {
        m_packets.fetch_add(1, std::memory_order_relaxed);
        m_counts.noteOut();
    }
    // A host-modulating radio (Hermes-Lite 2) has no packet plane: the block is
    // handed to the backend's modulator whole.
    void noteHostBlock()
    {
        m_hostBlocks.fetch_add(1, std::memory_order_relaxed);
        m_counts.noteOut();
    }
    bool noteDrop(DaxTxFeedDrop drop, qint64 nowMs, quint64 sequence = nextTxAudioSequence())
    {
        const bool current = decidesOutcome(drop) && sequence > keyedSequence();
        return m_counts.noteDrop(drop, nowMs, current ? sequence : 0);
    }
    // The radio's rising transmit edge. An outcome stamped before it belongs
    // to an earlier over and says nothing about this one.
    void noteKeyUp()
    {
        m_keyedSeq.store(nextTxAudioSequence(), std::memory_order_relaxed);
    }
    quint64 keyedSequence() const { return m_keyedSeq.load(std::memory_order_relaxed); }

    quint64 blocks() const { return m_counts.in(); }
    quint64 hostBlocks() const { return m_hostBlocks.load(std::memory_order_relaxed); }
    // Its own counter, not out() minus hostBlocks(): two separate loads can
    // straddle a hand-off and read as -1.
    quint64 packetsSent() const { return m_packets.load(std::memory_order_relaxed); }
    quint64 drops(DaxTxFeedDrop drop) const { return m_counts.drops(drop); }

    QJsonObject toJson() const
    {
        QJsonObject dropped;
        quint64 droppedTotal = 0;
        for (std::size_t i = 0; i < kReasons; ++i) {
            const auto reason = static_cast<DaxTxFeedDrop>(i);
            const quint64 count = drops(reason);
            dropped[name(reason)] = static_cast<qint64>(count);
            if (reason != DaxTxFeedDrop::PacketNotPermitted) {
                droppedTotal += count;
            }
        }
        const int last = m_counts.lastDrop();
        return {
            {QStringLiteral("blocks_in"), static_cast<qint64>(blocks())},
            {QStringLiteral("packets_sent"), static_cast<qint64>(packetsSent())},
            {QStringLiteral("blocks_to_host_modulator"), static_cast<qint64>(hostBlocks())},
            {QStringLiteral("blocks_dropped"), static_cast<qint64>(droppedTotal)},
            {QStringLiteral("packets_dropped"), dropped.value(name(DaxTxFeedDrop::PacketNotPermitted))},
            {QStringLiteral("dropped"), dropped},
            {QStringLiteral("last_drop"), last < 0
                ? QString() : QString(name(static_cast<DaxTxFeedDrop>(last)))},
            {QStringLiteral("last_outcome"), m_counts.lastOutcomeName(QLatin1String("sent"))},
            {QStringLiteral("last_outcome_seq"), static_cast<qint64>(m_counts.lastOutcomeSequence())},
            {QStringLiteral("keyed_seq"), static_cast<qint64>(keyedSequence())},
        };
    }

private:
    static constexpr std::size_t kReasons = static_cast<std::size_t>(DaxTxFeedDrop::Count);
    TxAudioDropCounters<DaxTxFeedDrop, kReasons> m_counts;
    std::atomic<quint64> m_keyedSeq{0};
    std::atomic<quint64> m_packets{0};
    std::atomic<quint64> m_hostBlocks{0};
};

// Why a TX audio frame from a TCI client went no further than
// TciIoWorker::receiveBinary().
enum class TciTxAudioDrop {
    NotTxClient,      // the sender does not hold transmit; includes a refused key-up
    TxContextClosed,  // the transmit coordinator no longer admits this client's audio
    Malformed,        // not a usable TX audio frame
    Count
};

class TciTxAudioCounters {
public:
    static QLatin1String name(TciTxAudioDrop drop)
    {
        switch (drop) {
        case TciTxAudioDrop::NotTxClient:     return QLatin1String("not_tx_client");
        case TciTxAudioDrop::TxContextClosed: return QLatin1String("tx_context_closed");
        case TciTxAudioDrop::Malformed:       return QLatin1String("malformed");
        case TciTxAudioDrop::Count:           break;
        }
        return QLatin1String("unknown");
    }
    // A client that streams audio without holding transmit is expected between
    // overs; the refused key-up itself is reported where it is refused.
    static bool expectedWhenIdle(TciTxAudioDrop drop) { return drop == TciTxAudioDrop::NotTxClient; }

    void noteFrame() { m_counts.noteIn(); }
    void noteForwarded() { m_counts.noteOut(); }
    bool noteDrop(TciTxAudioDrop drop, qint64 nowMs)
    {
        const bool log = m_counts.noteDrop(drop, nowMs);
        // The IO thread is the sole writer. Non-owner frames update the traffic
        // totals but cannot supersede a fault on the transmitting client's path.
        if (drop == TciTxAudioDrop::Malformed) {
            m_malformedSeq.store(m_counts.lastOutcomeSequence(), std::memory_order_relaxed);
        } else if (drop == TciTxAudioDrop::TxContextClosed) {
            m_closedSeq.store(m_counts.lastOutcomeSequence(), std::memory_order_relaxed);
        }
        return log;
    }

    quint64 frames() const { return m_counts.in(); }
    quint64 forwarded() const { return m_counts.out(); }
    quint64 drops(TciTxAudioDrop drop) const { return m_counts.drops(drop); }

    QJsonObject toJson() const
    {
        QJsonObject dropped;
        for (std::size_t i = 0; i < kReasons; ++i) {
            const auto reason = static_cast<TciTxAudioDrop>(i);
            dropped[name(reason)] = static_cast<qint64>(drops(reason));
        }
        const int last = m_counts.lastDrop();
        const quint64 malformed = m_malformedSeq.load(std::memory_order_relaxed);
        const quint64 closed = m_closedSeq.load(std::memory_order_relaxed);
        const bool latestMalformed = malformed > closed;
        const quint64 ownerSeq = latestMalformed ? malformed : closed;
        const TciTxAudioDrop ownerDrop = latestMalformed ? TciTxAudioDrop::Malformed : TciTxAudioDrop::TxContextClosed;
        return {
            {QStringLiteral("last_owner_drop"), ownerSeq ? QString(name(ownerDrop)) : QString()},
            {QStringLiteral("last_owner_drop_seq"), static_cast<qint64>(ownerSeq)},
            {QStringLiteral("frames_in"), static_cast<qint64>(frames())},
            {QStringLiteral("frames_forwarded"), static_cast<qint64>(forwarded())},
            {QStringLiteral("dropped"), dropped},
            {QStringLiteral("last_drop"), last < 0
                ? QString() : QString(name(static_cast<TciTxAudioDrop>(last)))},
            {QStringLiteral("last_outcome"), m_counts.lastOutcomeName(QLatin1String("forwarded"))},
            {QStringLiteral("last_outcome_seq"), static_cast<qint64>(m_counts.lastOutcomeSequence())},
        };
    }

private:
    static constexpr std::size_t kReasons = static_cast<std::size_t>(TciTxAudioDrop::Count);
    TxAudioDropCounters<TciTxAudioDrop, kReasons> m_counts;
    std::atomic<quint64> m_malformedSeq{0};
    std::atomic<quint64> m_closedSeq{0};
};

} // namespace AetherSDR
