#pragma once

#include "core/TxCoordinator.h"
#include "core/tnc/AgwpeAutoSetup.h"
#include "core/tnc/AgwpeTxSlice.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25LinkTiming.h"

#include <QByteArray>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

namespace AetherSDR {

class AgwpeServer;
class TxController;

// The AGWPE feature's configuration, as ONE nested AppSettings object under
// "AetherModemAgwpe" (Constitution Principle V).
struct AgwpeSettings {
    static constexpr int kDefaultPort = 8000; // AGWPE convention
    static constexpr int kMinPort = 1024;
    static constexpr int kMaxPort = 65535;

    bool enabled{false};
    int port{kDefaultPort};
    bool autoSetup{true}; // set baud/mode/simplex from the band on connect
    // Operator's permission for the host to key the radio. Off until the
    // operator turns it on; then it stays on, across restarts, until turned off.
    bool transmitAllowed{false};

    static AgwpeSettings load();
    void save() const; // one atomic replacement of the whole object
};

// Everything the AGWPE host port needs apart from widgets: the server, its
// settings, the operator's transmit arm, per-client transmit authority, and
// which received frames belong to it. The AetherModem window only adds a UI
// section and feeds radio events in, so this class can become one modem
// instance's role when RFC #6690's instances land, without rewriting it.
//
// Transmit permission: the host can key the radio only while the operator
// allows it. Unlike the #7159 / #7296 arm it persists (RFC #7715, decision
// D2): off by default, and once allowed it stays allowed.

class AgwpeService : public QObject {
    Q_OBJECT

public:
    using ControllerFactory = std::function<std::shared_ptr<TxController>()>;
    using TxSliceProvider = std::function<AgwpeTxSlice()>;

    explicit AgwpeService(QObject* parent = nullptr);
    ~AgwpeService() override;

    // Mints one transmit controller per host client (created when the client
    // connects, invalidated when it leaves).
    void setTxControllerFactory(ControllerFactory factory) { m_factory = std::move(factory); }

    // Reports the attached slice. The host keys only while that slice is
    // already the radio's TX slice: the modem's TX path would otherwise move
    // the TX slice to it unannounced. Without a provider nothing is keyed.
    void setTxSliceProvider(TxSliceProvider provider) { m_txSlice = std::move(provider); }
    // Why the radio side does not allow the host to key now ("" = it does).
    QString transmitBlockReason() const;

    // The attached slice's frequency or mode changed, another slice was
    // attached, it stopped (or became) the TX slice, or the modem's baud
    // changed. A live session that has keyed drops WITHOUT keying, telling
    // the host why (#7159 rule; RFC #7715). Frames the client already queued,
    // with or without a session (beacons, a closing UA or DM), lose their
    // transmit authority if the channel they were queued for has changed.
    void channelChanged();

    // The operator switched the modem off: drop a live session silently and
    // void every frame the client has queued.
    void modemTurnedOff();

    // TX pacing for the AGWPE link, as for the Terminal and Mailbox links
    // (see AgwpeServer::setExternalTxPacing). The owner reports every frame.
    void setExternalTxPacing(std::function<bool()> channelBusy);
    void notifyTxStarted(const QByteArray& rawNoFcs);
    void notifyTxCompleted(const QByteArray& rawNoFcs);
    void notifyTxDropped(const QByteArray& rawNoFcs);

    // The Terminal or Mailbox has a session: why a connect is refused ("" =
    // neither does). Checked before any setup.
    void setOtherSessionCheck(std::function<QString()> check);
    // Who else answers inbound connects to `call` ("" = nobody): the server
    // then leaves inbound calls to that callsign alone.
    void setInboundOwner(std::function<QString(const ax25::Address&)> owner);
    // For the status line and tests.
    QString otherSessionReason() const { return m_otherSession ? m_otherSession() : QString(); }
    QString inboundOwnerReason(const ax25::Address& call) const
    {
        return m_inboundOwner ? m_inboundOwner(call) : QString();
    }

    const AgwpeSettings& settings() const { return m_settings; }
    // Each setter persists. Enable starts/stops the listener.
    bool setEnabled(bool on);
    void setPort(int port);
    void setAutoSetup(bool on);

    // Window/app teardown: stop listening WITHOUT persisting "disabled", so
    // the server comes back next launch.
    void shutdown();

    bool isListening() const;
    QString lastError() const;

    void setTransmitArmed(bool armed); // persists
    bool transmitArmed() const { return m_armed; }

    // Air interface and operator paclen override (0 = derive from profile).
    void setLinkProfile(const ax25::LinkTimingProfile& profile, int paclenOverride);

    // Offer a decoded frame. Returns true when the AGWPE session owns it; the
    // caller must then NOT pass it to the terminal or mailbox (an idle link
    // answers stray I-frames with DM, which tears the session down). An
    // inbound connect is not taken while the client has no transmit authority.
    bool offerFrame(const QByteArray& rawNoFcs, bool fcsOk);

    // What the radio should be set to for a connect on this frequency, or
    // nothing when auto setup is off.
    std::optional<agwpe::AutoSetup> setupForConnect(double frequencyMhz,
                                                    const QStringList& radioModes) const;

    QString statusSummary() const;

    // Report an AGWPE event the AetherModem window composed itself (auto setup,
    // enabling the modem, a dropped frame). Goes out on activity(), so it reaches
    // the log file as well as the window, like the server's own events.
    void report(const QString& message) { emit activity(message); }
    const AgwpeServer* server() const { return m_server; }

signals:
    // A frame to key, with the client's transmit authority attached.
    void transmitFrame(const QByteArray& rawNoFcs, const AetherSDR::TxCoordinator::Request& input);
    // The host is dialing `peer`. Emitted before the first SABM is built, so a
    // handler may still change the modem profile and slice mode.
    void connectRequested(const QString& peer);
    void stateChanged();
    void armedChanged(bool armed);
    void activity(const QString& message);

private:
    // The connected client holds a transmit controller that is still valid.
    bool clientHasAuthority() const;
    void onServerTransmit(const QByteArray& rawNoFcs);
    // Void every request the client's controller has issued (queued frames
    // then die at dequeue) and give a connected client a fresh one, unless its
    // authority had already been voided from outside.
    void renewController();
    // The client dialed: give it a fresh controller even if its authority had
    // been voided (an operator Stop, a radio session reset).
    void restoreController();
    std::shared_ptr<TxController> newController() const;
    // A frame the server handed us was not queued: tell its link, which
    // paces T1 by the queue, so it retries (or gives up) as for a lost frame.
    void dropLinkFrame(const QByteArray& rawNoFcs, const QString& why);

    AgwpeServer* m_server{nullptr};
    AgwpeSettings m_settings;
    ControllerFactory m_factory;
    TxSliceProvider m_txSlice;
    std::function<QString()> m_otherSession;
    std::function<QString(const ax25::Address&)> m_inboundOwner;
    std::shared_ptr<TxController> m_controller;
    // The channel the client's most recent queued frame was queued for.
    std::optional<AgwpeTxSlice> m_queuedOn;
    bool m_armed{false};
};

} // namespace AetherSDR
