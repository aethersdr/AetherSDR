#pragma once

#include <QtGlobal>

namespace AetherSDR {

// Finds the packets missing from a DAX IQ stream. A packet says two things about
// its place: a count that wraps at 16, and the radio's time of its first sample.
// The time gives a hole's exact length and the count confirms it. Arrival times
// are not used: over Wi-Fi packets come late in bunches with nothing lost.
class IqGapTracker {
public:
    // A longer step in the radio's time is its clock being set, not a hole.
    static constexpr int kLongestHoleSeconds = 60;

    struct Step {
        qint64 missingSamples = 0;  // absent from the stream before this packet
        bool exact = true;          // false: at least this many (no usable radio time)
        bool late = false;          // its place was already counted as missing
    };

    void reset() { m_havePrevious = false; }

    // count: 0-15. radioNs: time of the packet's first sample, or -1 when the
    // packet carries none. samples: I,Q pairs in the packet.
    Step next(int count, qint64 radioNs, qint64 samples, int sampleRate)
    {
        Step step;
        const bool usable = samples > 0 && sampleRate > 0;
        if (m_havePrevious && usable) {
            const int skipped = (count - m_count - 1) & 15;
            const bool timed = radioNs >= 0 && m_radioNs >= 0;
            const double packetNs = static_cast<double>(samples) * 1e9 / sampleRate;
            const double ahead = timed ? static_cast<double>(radioNs - m_radioNs) / packetNs : 0.0;
            const qint64 missing = static_cast<qint64>(ahead + (ahead < 0.0 ? -0.5 : 0.5)) - 1;
            if (timed && skipped != 0 && missing < 0 && missing >= -kLateWindowPackets) {
                step.late = true;
                return step;        // the reference stays at the newest packet
            }
            if (timed && missing >= 0 && missing * packetNs <= kLongestHoleSeconds * 1e9
                && (missing & 15) == skipped) {
                step.missingSamples = missing * samples;
            } else if (skipped != 0) {
                step.missingSamples = skipped * samples;
                step.exact = false;
            }
        }
        m_havePrevious = usable;
        m_count = count;
        m_radioNs = radioNs;
        return step;
    }

private:
    static constexpr qint64 kLateWindowPackets = 16;

    bool m_havePrevious = false;
    int m_count = 0;
    qint64 m_radioNs = -1;
};

} // namespace AetherSDR
