#pragma once

#include "core/TxCoordinator.h"
#include "core/tnc/AnsiTerminalBuffer.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25LinkTiming.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

class QFile;

namespace AetherSDR {

class Ax25Connection;
class HeardList;

// Connected-mode AX.25 client terminal, the calling-side counterpart of
// PmsMailbox, driving an Ax25Connection outbound to a packet BBS.
//   * Command mode  — typed lines are TNC commands (CONNECT, BYE, MYCALL,
//                     DISP, FRACK, RETRY, PACLEN, TXDELAY, TXTAIL, MONITOR,
//                     MHEARD, LOG, ANSI, CHARSET, CLEAR, HELP, ...).
//   * Converse mode — once linked, lines go to the peer as CR-terminated
//                     I-frames; raw peer bytes are emitted for CP437/ANSI-BBS
//                     rendering.
// Ctrl-C (in the GUI) or the escape char ('~' alone on a line) returns to
// command mode without disconnecting.
class TncTerminal : public QObject {
    Q_OBJECT

public:
    enum class Mode { Command, Converse };

    enum class OutputKind {
        System,        // *** link notices and confirmations
        CommandResult, // DISP, MHEARD, STATUS, HELP tables
        LocalEcho,     // operator-entered text
        Monitor,       // decoded on-air frames when MONITOR ON
    };

    static constexpr int kAutoTiming = 0;
    static constexpr int kDefaultMaxRetries = 8;
    static constexpr int kDefaultTxTailMs = 150;
    static constexpr int kMinPaclen = 16;
    static constexpr int kMaxPaclen = 256;
    static constexpr int kMaxRetrySecs = 60;
    static constexpr int kMaxTries = 20;
    static constexpr int kMaxTxDelayFlags = 127;
    static constexpr int kMaxTxTailMs = 500;

    explicit TncTerminal(QObject* parent = nullptr);
    void setTransmitProgram(const TxCoordinator::Request& input) { m_txProgram = input; }
    ~TncTerminal() override;

    // Our station callsign-SSID (the address outbound connects originate from).
    // Invalid/empty text leaves the terminal unable to connect until set.
    void setMyCall(const QString& callWithSsid);
    QString myCall() const;
    bool hasMyCall() const;

    // Last dialed peer callsign, used to seed Tab completion on CONNECT.
    void setLastPeerCall(const QString& call);
    QString lastPeerCall() const { return m_lastPeerCall; }

    // The single character that, alone on a line in converse mode, returns to the
    // command prompt. Default '~'. A null QChar is ignored.
    void setEscapeChar(QChar c);
    QChar escapeChar() const { return m_escape; }

    // Data-link tunables forwarded to the Ax25Connection (retries / timers / MTU).
    void setRetryTimeoutMs(int t1);
    void setMaxRetries(int n2);
    void setPaclen(int bytes);

    // Operator-configured overrides (0 = Auto for retrySecs/paclen/txDelayFlags).
    // Setting these from settings restore does not emit configChanged(); TNC
    // commands do emit configChanged() so the dialog applies & persists them.
    void setRetryOverrideSecs(int secs);
    int retryOverrideSecs() const { return m_retryOverrideSecs; }

    int maxRetries() const;

    void setPaclenOverride(int bytes);
    int paclenOverride() const { return m_paclenOverride; }

    void setTxDelayFlags(int flags);
    int txDelayFlags() const { return m_txDelayFlags; }

    void setProfileDefaultTxDelayFlags(int flags) { m_profileDefaultTxDelayFlags = flags; }
    int effectiveTxDelayFlags() const
    {
        return m_txDelayFlags > 0 ? m_txDelayFlags : m_profileDefaultTxDelayFlags;
    }

    void setTxTailMs(int ms);
    int txTailMs() const { return m_txTailMs; }

    void setMonitorEnabled(bool on);
    bool isMonitorEnabled() const { return m_monitorEnabled; }

    void setAnsiEnabled(bool on);
    bool isAnsiEnabled() const { return m_ansiEnabled; }

    void setCharset(AnsiTerminalBuffer::Charset charset);
    AnsiTerminalBuffer::Charset charset() const { return m_charset; }

    // Tell the terminal which air interface it is running over, and re-derive
    // T1/T2/T3 and paclen from it. Any explicit overrides are re-applied by
    // the caller or through applyLinkProfile().
    void setLinkProfile(const ax25::LinkTimingProfile& profile);
    int recommendedRetryTimeoutMs() const;
    int recommendedPaclen() const;
    int expectedRoundTripMs() const;
    int idlePollMs() const;

    // The shared station-heard log (for the MHEARD command and Tab completion).
    // Non-owning; the GUI feeds it from the RX path. Safe to leave unset.
    void setHeardList(HeardList* heard) { m_heard = heard; }

    // Directory for session transcript logs. The LOG command writes a
    // timestamped file here. Empty (default) disables logging.
    void setLogDirectory(const QString& dir) { m_logDir = dir; }
    bool isLogging() const;
    void setLogging(bool on);
    void printMheard() { cmdMheard(); }
    void printHelp();
    void printDisp();

    // When on, low-level protocol activity (TX/RX frame detail) is echoed inline
    // into the transcript, prefixed with '·'.
    void setVerbose(bool on) { m_verbose = on; }
    bool isVerbose() const { return m_verbose; }

    // True if submitting this line can key transmit (CONNECT, BYE/DISC while
    // connected, or a converse-mode line). Local inspection/config commands
    // return false so they work offline or on receive-only radios.
    bool requiresTxAuthorization(const QString& line) const;

    // Context-aware completion for Command mode: completes TNC verbs at token 0,
    // heard stations + last dialed call after C/CONNECT/VIA, and keyword values
    // (ON/OFF, AUTO, CP437/UTF8) for config verbs. Returns the full completed
    // input string (or empty if no match).
    QString completeInput(const QString& input) const;
    QStringList completionCandidates(const QString& input) const;

    // Feed a formatted on-air frame line when MONITOR ON is enabled.
    void onMonitorFrame(const QString& formattedLine);

    const Ax25Connection* link() const { return m_link; }

    Mode mode() const { return m_mode; }
    bool isConnected() const;
    bool isConnecting() const { return m_connecting; }
    QString peerCall() const;
    QString statusSummary() const;
    QString linkStats() const;
    // Compact single-line telemetry for the Concept A micro-header.
    QString compactTelemetry() const;
    quint64 txBytes() const { return m_txBytes; }
    quint64 rxBytes() const { return m_rxBytes; }

public slots:
    void onAirFrame(const QByteArray& rawNoFcs);
    void submitLine(const QString& line);
    void enterCommandMode();
    void noteScreenCleared() { m_atLineStart = true; }
    void disconnectLink();
    void reset();

signals:
    void transmitFrame(const QByteArray& rawNoFcs,
                       const AetherSDR::TxCoordinator::Request& input);

    // Combined plain-text output stream (peer + local), preserved for headless
    // tests and transcript loggers.
    void output(const QString& text);

    // Semantically tagged local TNC output (notices, tables, echo, monitor).
    void localOutput(const QString& text, AetherSDR::TncTerminal::OutputKind kind);

    // Raw AX.25 peer payload bytes for byte-faithful CP437 / ANSI-BBS rendering.
    void peerDataReceived(const QByteArray& rawBytes);

    // Emitted by CLEAR / CLS so the terminal widget resets its buffer.
    void clearRequested();

    // Emitted when a TNC command mutates a persisted terminal/link parameter.
    void configChanged();

    void activity(const QString& message);
    void stateChanged();
    void connectRequested(const QString& peer);

private:
    TxCoordinator::Request m_txProgram;
    void onLinkConnected(const ax25::Address& peer);
    void onLinkDisconnected(const ax25::Address& peer, bool byPeer);
    void onLinkConnectFailed(const ax25::Address& peer, const QString& reason);
    void onLinkData(const QByteArray& data);
    void onLinkActivity(const QString& msg);

    void handleCommand(const QString& line);
    void sendToPeer(const QString& line);
    void setMode(Mode mode);
    void emitLine(const QString& text, OutputKind kind = OutputKind::System);
    void emitLocal(const QString& text, OutputKind kind);
    void emitOutput(const QString& text);
    void cmdMheard();
    void cmdStatus();
    void cmdDisp();
    void cmdHelp();

    Ax25Connection* m_link{nullptr};
    HeardList* m_heard{nullptr};
    ax25::Address m_myCall;
    QString m_lastPeerCall;
    Mode m_mode{Mode::Command};
    QChar m_escape{QLatin1Char('~')};
    bool m_connecting{false};
    bool m_verbose{false};
    bool m_atLineStart{true};
    bool m_failureReported{false};

    int m_retryOverrideSecs{kAutoTiming};
    int m_paclenOverride{kAutoTiming};
    int m_txDelayFlags{kAutoTiming};
    int m_profileDefaultTxDelayFlags{64};
    int m_txTailMs{kDefaultTxTailMs};
    bool m_monitorEnabled{false};
    bool m_ansiEnabled{true};
    AnsiTerminalBuffer::Charset m_charset{AnsiTerminalBuffer::Charset::Cp437};

    quint64 m_txBytes{0};
    quint64 m_rxBytes{0};

    QString m_logDir;
    QFile* m_logFile{nullptr};
};

} // namespace AetherSDR
