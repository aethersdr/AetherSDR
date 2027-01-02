#pragma once
#include "core/backends/flex/FlexWaveformStream.h"
#include "core/aetherpd/DesktopPd.h"
extern "C" {
#include "pd_tx_guard.h"
#include "pd_stream_guard.h"
}
#include <QtEndian>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <span>

namespace AetherSDR {
// Candidate type-1 RAW profile. No UDP or TX authority. An invalid sampler stream
// may leave the clock alive only after the DSP confirms audio bypass.
class FlexPdPackets final {
public:
    static constexpr qint64 kSlotNs = 128LL * 1000000000 / FlexWaveformStream::kRxSampleRateHz;
    using Packet = std::array<unsigned char, 28 + 8 * 128>;
    using Bytes = std::span<const unsigned char>;

    FlexPdPackets(std::uint64_t key, quint32 tx, quint32 iq, DesktopPd* engine = nullptr)
        : m_engine(engine)
    {
        m_open = tx != iq && pd_tx_guard_init(&m_tx, tx, key, kSlotNs - 1)
            && pd_guard_init(&m_iq, iq, key, 48000, 25000000);
    }
    void close() { m_open = false; }

    bool clockPacket(std::uint64_t key, Bytes data, qint64 arrival, qint64 age)
    {
        if (!m_open || key != m_tx.generation) {
            return false;
        }
        const bool first = !m_tx.seen;
        const auto result = pd_tx_guard_check(&m_tx, key, data.data(), data.size(), arrival, age);
        if (result != (first ? PD_TX_START : PD_TX_ACCEPT) || m_tx.samples != 128 || m_pending) {
            return fault();
        }
        // Only the radio cadence is used. Audio belongs to the PC strip.
        m_clockAge = age;
        m_pending = true;
        return true;
    }

    template<class Consumer>
    bool feedback(std::uint64_t key, Bytes data, qint64 arrival, qint64 age, Consumer consume)
    {
        if (!m_open || m_retired || key != m_iq.generation) {
            return false;
        }
        pd_guard_frame frame{};
        const bool first = !m_iq.seen;
        const auto result = pd_guard_check(&m_iq, key, data.data(), data.size(), age, &frame);
        if (result != (first ? PD_GUARD_START : PD_GUARD_ACCEPT)
            || arrival < 0 || (!first && (arrival < m_lastIq || arrival - m_lastIq > 25000000))
            || (m_used && arrival - m_partial.arrivalNs > 25000000 - std::max(age, m_firstAge))) {
            return retire(key);
        }
        m_lastIq = arrival;
        // The radio packet and the 128-pair processing block have independent
        // boundaries. Preserve the oldest arrival time across packet splits.
        for (size_t i = 0; i < frame.complex_samples; ++i) {
            if (!m_used) {
                m_partial.session = key;
                m_partial.index = m_blocks;
                m_partial.arrivalNs = arrival;
                m_firstAge = age;
            }
            const unsigned char* p = frame.payload + i * 8;
            m_partial.iq[m_used++] = {std::bit_cast<float>(qFromLittleEndian<quint32>(p)),
                                      std::bit_cast<float>(qFromLittleEndian<quint32>(p + 4))};
            if (m_used == m_partial.iq.size()) {
                if (!consume(m_partial)) {
                    return retire(key);
                }
                ++m_blocks;
                m_used = 0;
            }
        }
        return true;
    }

    bool rawReturn(const DesktopPd::SampleBlock& drive, quint32 seconds, quint64 picos, Packet& out, qint64 dispatchNs)
    {
        out = {};
        // Never catch up a missed RAW slot by sending old drive into the next one.
        if (!m_open || !m_pending || drive.session != m_tx.generation || drive.index != m_returns
            || dispatchNs < m_tx.last_arrival_ns || dispatchNs - m_tx.last_arrival_ns >= kSlotNs - m_clockAge
            || picos >= 1000000000000ULL || drive.arrivalNs != m_tx.last_arrival_ns) {
            return fault();
        }
        using Stream = FlexWaveformStream;
        const quint32 header = Stream::kHdrIfDataStream | Stream::kHdrClassPresent
            | Stream::kHdrTsiUtc | Stream::kHdrTsfRealTime | ((m_returns & 15) << 16) | (out.size() / 4);
        auto* p = out.data();
        qToBigEndian(header, p);
        qToBigEndian(m_tx.sid, p + 4);
        qToBigEndian(Stream::kFlexOui, p + 8);
        qToBigEndian(Stream::kAudioClassId, p + 12);
        qToBigEndian(seconds, p + 16);
        qToBigEndian(picos, p + 20);
        for (size_t i = 0; i < drive.iq.size(); ++i) {
            const auto value = drive.iq[i];
            if (!(std::abs(value) <= 1.000001f)) {
                out = {};
                return fault();
            }
            qToBigEndian(std::bit_cast<quint32>(value.real()), p + 28 + i * 8);
            qToBigEndian(std::bit_cast<quint32>(value.imag()), p + 32 + i * 8);
        }
        ++m_returns;
        m_pending = false;
        return true;
    }

private:
    bool retire(std::uint64_t key)
    {
        m_retired = true;
        m_used = 0;
        if (!m_engine || !m_engine->lostFeedback(key)) {
            close();
        }
        return false;
    }
    bool fault()
    {
        close();
        return false;
    }
    DesktopPd* m_engine{};
    bool m_open{}, m_pending{}, m_retired{};
    std::uint64_t m_returns{}, m_blocks{};
    DesktopPd::SampleBlock m_partial{};
    size_t m_used{};
    qint64 m_firstAge{}, m_lastIq{}, m_clockAge{};
    pd_tx_guard m_tx{};
    pd_stream_guard m_iq{};
};
}
