#pragma once

#include "DesktopPd.h"
#include "core/txlinearity/IqStreamCapture.h"
#include "core/txlinearity/LiveMonitor.h"
#include "core/txlinearity/OnAirRecorder.h"
#include <QVector>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace AetherSDR {

// Offline preparation and compare-before-restore. IDs are fixture identities,
// never commands. A caller must prove each capability on the selected path.
class PdFeedback final {
public:
    struct Receiver {
        std::uint64_t identity{};
        int antenna{}, gain{}, channel{}, rate{};
        bool muted{}, fdx{};
        bool operator==(const Receiver&) const = default;
    };
    enum class RadioApd { Unknown, Disabled, Enabled, Unsupported };
    struct Path {
        std::uint64_t key{};
        int sampler{}, channel{}, gain{};
        bool independent{}, borrowAllowed{}, receiveDuringTx{}, rate48{}, fdxRequired{}, fdxAvailable{};
        bool nativeActive{}, waveformBusy{}, channelBusy{}, externalAmp{}, postAmp{}, lan{};
        RadioApd radioApd{RadioApd::Unknown};
    };
    std::optional<Receiver> prepare(const Path& path, Receiver current)
    {
        if (!path.lan || m_key || path.key <= m_previous || !current.identity || path.sampler <= 0 || path.channel <= 0
            || current.channel || path.channelBusy || path.waveformBusy || path.nativeActive
            || (path.radioApd != RadioApd::Disabled && path.radioApd != RadioApd::Unsupported)
            || !path.rate48 || !path.receiveDuringTx
            || (!path.independent && !path.borrowAllowed) || (path.externalAmp && !path.postAmp)
            || (path.fdxRequired && !path.fdxAvailable)) {
            return {};
        }
        m_key = m_previous = path.key;
        m_original = current;
        m_requested = {current.identity, path.sampler, path.gain, path.channel, 48000,
                       path.independent ? current.muted : true, current.fdx || path.fdxRequired};
        return m_requested;
    }

    bool ready(std::uint64_t key, const Receiver& observed) const
    {
        return key && key == m_key && observed == m_requested;
    }

    std::optional<Receiver> release(std::uint64_t key, Receiver current, bool rfAbsent)
    {
        if (!rfAbsent || !key || key != m_key) {
            return {};
        }
        m_key = 0;
        if (current.identity != m_requested.identity || current.channel != m_requested.channel) {
            return {};
        }
        const auto restore = [&](auto member) {
            if (current.*member == m_requested.*member) {
                current.*member = m_original.*member;
            }
        };
        restore(&Receiver::antenna);
        restore(&Receiver::gain);
        restore(&Receiver::muted);
        restore(&Receiver::fdx);
        restore(&Receiver::rate);
        restore(&Receiver::channel);
        return current;
    }

private:
    std::uint64_t m_key{}, m_previous{};
    Receiver m_original{}, m_requested{};
};

// Sole consumer of the correction worker's monitor ring. Destruction has
// no effect on capture ownership. Drain on the model thread only.
class PdMonitorReader final {
public:
    PdMonitorReader(std::uint64_t key, double scale, txlin::LivePassband passband)
        : m_key(key), m_scale(scale), m_signal{passband, 0} {}

    int drain(DesktopPd& source, txlin::IqStreamCapture& capture, txlin::LiveMonitor& live,
              txlin::OnAirRecorder& take)
    {
        if (!m_key || !std::isfinite(m_scale) || m_scale <= 0) {
            return 0;
        }
        int count = 0;
        DesktopPd::SampleBlock block;
        while (count < 16 && source.readMonitor(m_key, block)) {
            if (block.session != m_key) {
                break;
            }
            if (block.index != m_next) {
                capture.noteGap();
                live.noteGap();
                take.gap();
            }
            m_next = block.index + 1;
            const auto* data = reinterpret_cast<const float*>(block.iq.data());
            const std::span<const float> iq(data, block.iq.size() * 2);
            live.setFullScale(m_scale);
            live.submitIq(QVector<float>(iq.begin(), iq.end()), 48000);
            if (take.recording()) {
                take.feed(iq, 48000, m_scale, block.arrivalNs / 1000000, m_signal);
            }
            ++count;
            capture.feed(iq, 48000);
        }
        return count;
    }

private:
    std::uint64_t m_key{}, m_next{};
    double m_scale{};
    txlin::OnAirRecorder::Signal m_signal;
};
}
