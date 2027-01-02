#pragma once

#include "core/aetherpd/DesktopPd.h"
#include "core/txlinearity/CaptureRing.h"

#include <QHostAddress>
#include <QString>

#include <array>
#include <atomic>
#include <complex>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <thread>

class QUdpSocket;

namespace AetherSDR {

// The signal path of desktop AetherPD on a Flex: a waveform registered with
// underlying_mode=RAW (docs/architecture/aetherpd-desktop.md). One thread of its
// own owns the socket, the modulator, the corrector and the packets, because the
// radio asks for transmit audio every 5.3 ms and the main thread can be busy for
// longer than it holds in reserve.
//
// It cannot key. It answers the radio's requests for transmit audio between key()
// and unkey() only. No answer leaves after unkey() returns: a waveform that goes
// on answering holds the radio on the air (rade-v2-waveform-design.md §7.1 T16).
class FlexPdWorker final {
public:
    static constexpr int kRateHz = 24000;
    static constexpr int kBlock = 128;
    // Silence ahead of each over for the radio to hold, as late answers leave
    // holes otherwise (§7.1 T19).
    static constexpr int kReservePackets = 8;
    using Audio = DesktopPd::Audio;

    struct Status {
        DesktopPd::Status pd;
        bool keyed{false};
        quint64 txPackets{0};      // answered, this key
        quint64 rxPackets{0};
        quint64 emptyBlocks{0};    // answered without audio, this key
        quint64 sendErrors{0};
        quint64 feedbackGaps{0};
        double worstAnswerMs{0};   // arrival to answer, this key
        double worstGapMs{0};      // between two requests, this key
        double peakDrive{0};
    };

    FlexPdWorker();
    ~FlexPdWorker();
    FlexPdWorker(const FlexPdWorker&) = delete;
    FlexPdWorker& operator=(const FlexPdWorker&) = delete;

    // Starts the thread. Returns the port the radio should send to, 0 on failure.
    quint16 open(const QHostAddress& radio, const QHostAddress& local = QHostAddress::AnyIPv4,
                 quint16 port = 0);
    void close();

    // Any thread from here on.
    void setStreams(quint32 rxIn, quint32 txIn);
    // The sideband and where the feedback is. Drops what was learned. Refused
    // while keyed, and without a receiver the audio goes out uncorrected.
    bool configure(const DesktopPd::Live& live);
    void forget();
    // The operator's comparison: off is the same path without correction.
    void setLearning(bool on);
    // Audio frequencies as the radio counts them: both below zero for LSB.
    void setReceiveFilter(int lowHz, int highHz);
    void key(quint64 session);
    void unkey(bool clean);

    // Processed microphone audio, 24 kHz mono. One producer thread.
    void submitAudio(std::span<const float> mono);
    // Interleaved I/Q of the sampler receiver. One producer thread.
    void submitFeedback(std::span<const float> iq, double fullScale, bool gap);

    [[nodiscard]] Status status() const;

    // For the bench, before open(): audio made on demand, in place of
    // submitAudio(), a look at what was sent, and datagrams of other streams.
    std::function<void(Audio&)> source;
    std::function<void(const DesktopPd::SampleBlock&)> sent;
    std::function<void(std::span<const unsigned char>, qint64 arrivalNs)> other;

private:
    struct Feedback {
        std::array<std::complex<float>, 512> iq{};
        int count{0};
        bool gap{false};
    };
    struct Receiver;

    void run(QHostAddress radio, QHostAddress local, quint16 wanted);
    void onDatagram(QUdpSocket& socket, std::span<const unsigned char> data, qint64 arrivalNs);
    void answer(QUdpSocket& socket, qint64 arrivalNs);
    bool nextAudio(Audio& audio);
    void applyConfiguration();
    void followKey();
    void drainFeedback();
    bool send(QUdpSocket& socket, quint32 stream, int& count, std::span<const std::complex<float>> pairs);
    void publish();

    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<int> m_port{-1};         // -1 until the thread has tried
    std::atomic<quint32> m_rxIn{0};
    std::atomic<quint32> m_txIn{0};
    std::atomic<quint64> m_key{0};       // 0: not keyed
    std::atomic<bool> m_clean{false};
    std::atomic<bool> m_forget{false};
    std::atomic<bool> m_gap{false};
    std::atomic<bool> m_learning{true};

    std::mutex m_sending;                // one answer, against unkey()
    mutable std::mutex m_mutex;          // of the three below
    std::optional<DesktopPd::Live> m_wanted;
    std::optional<std::pair<int, int>> m_wantedFilter;
    Status m_published;

    txlin::CaptureRing<Audio> m_audio{32};
    txlin::CaptureRing<Feedback> m_feedback{256};
    Audio m_filling{};                   // the producer's
    int m_filled{0};

    // The thread's own.
    QHostAddress m_radio;
    DesktopPd m_pd;
    bool m_open{false};                  // m_pd has been started
    DesktopPd::Live m_live;
    std::unique_ptr<Receiver> m_receiver;
    quint64 m_session{0};
    bool m_primed{false};
    int m_txCount{0};
    int m_rxCount{0};
    qint64 m_lastRequestNs{0};
    qint64 m_lastAnswerNs{0};
    qint64 m_publishedNs{0};
    Status m_status;
};

} // namespace AetherSDR
