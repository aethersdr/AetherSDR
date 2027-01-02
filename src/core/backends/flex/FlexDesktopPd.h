#pragma once

#include "core/backends/Predistortion.h"
#include "core/backends/SliceObservation.h"
#include "core/backends/flex/FlexPdTap.h"

#include <QHostAddress>
#include <QObject>
#include <QTimer>

#include <functional>
#include <memory>
#include <span>

namespace AetherSDR {

struct ParsedMessage;
class FlexPdWorker;

// Desktop AetherPD on a Flex: registers a RAW waveform, puts the slice in its
// mode, and runs the signal through a FlexPdWorker. To the rest of the app the
// slice stays in USB or LSB with the operator's filter: mask() hides the
// waveform's mode, and takeMode() and takeFilter() catch what the radio would
// not do in it. It cannot key; the worker follows the interlock status, read on
// the connection's own thread, because a late unkey holds the radio on the air.
class FlexDesktopPd final : public QObject {
    Q_OBJECT
public:
    // Our mode's name on the radio. December's on-radio waveform is "PD".
    static inline const QString kMode = QStringLiteral("AEPD");
    using Reply = std::function<void(int code, const QString& body)>;
    using Sender = std::function<bool(const QString& command, Reply reply)>;
    struct Radio {
        Sender send;
        QHostAddress address;
        quint32 clientHandle{0};
    };

    explicit FlexDesktopPd(QObject* parent = nullptr);
    ~FlexDesktopPd() override;

    [[nodiscard]] std::shared_ptr<FlexPdAudioTap> audioTap() const;
    // For the thread that reads the radio's lines: every line, in order.
    [[nodiscard]] std::function<void(const ParsedMessage&)> lineTap() const;

    void setRadio(Radio radio) { m_radio = std::move(radio); }
    [[nodiscard]] bool request(const PredistortionRequest& request);
    void submitFeedback(std::span<const float> iq, double fullScale, bool gap);
    // Before the app leaves the radio, which would keep our mode for the slice.
    void leaveRadio();
    // The session is gone: nothing can be sent any more.
    void sessionEnded();
    [[nodiscard]] bool engaged() const { return m_phase != Phase::Off; }

    // True if the command was for this, and must not go to the radio.
    [[nodiscard]] bool takeMode(int sliceId, const QString& mode);
    [[nodiscard]] bool takeFilter(int sliceId, int lowHz, int highHz);
    // Every slice status on its way to the app.
    void mask(SliceObservation& slice);

signals:
    void statusChanged(const AetherSDR::PredistortionStatus& status);
    void observed(const AetherSDR::SliceObservation& slice);

private:
    struct Tap;
    enum class Phase { Off, Registering, Entering, Engaged, Leaving };
    bool engage(const PredistortionPath& path, bool correct);
    void registered(int code, const QString& body);
    void leave(const QString& reason);
    void finish(const QString& reason, const QString& mode);
    void applyPath();
    void tick();
    void publish(const QString& reason = {});
    void echo();
    [[nodiscard]] QString modeName() const;
    bool send(const QString& command, Reply reply = {});

    std::shared_ptr<Tap> m_tap;
    std::shared_ptr<FlexPdWorker> m_worker;
    Radio m_radio;
    Phase m_phase{Phase::Off};
    quint64 m_engagement{0};     // an answer of an earlier one says nothing
    PredistortionPath m_path;
    bool m_correct{true};
    bool m_pathChanged{false};   // while transmitting; applied after it
    bool m_there{false};         // the radio reported the slice in our mode
    QString m_name, m_leaveReason;
    quint16 m_port{0};
    QTimer m_timer, m_deadline;
};

} // namespace AetherSDR
