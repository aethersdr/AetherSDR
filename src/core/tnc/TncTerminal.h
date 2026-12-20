#pragma once

#include "core/TxCoordinator.h"
#include "core/tnc/AnsiTerminalBuffer.h"
#include "core/tnc/Ax25.h"
#include "core/tnc/Ax25LinkTiming.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class QFile;

namespace AetherSDR {

class Ax25Connection;
class HeardList;

class TncTerminal : public QObject {
    Q_OBJECT

public:
    enum class Mode { Command, Converse };

    enum class OutputKind {
        System,
        CommandResult,
        LocalEcho,
        Monitor,
    };

    struct AirtimeEstimate {
        int lines{0};
        int bytes{0};
        int frames{0};
        int estimatedMs{0};
    };

    static constexpr int kAutoTiming = 0;
    static constexpr int kDefaultMaxRetries = ax25::kAx25DefaultRetries;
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

    void setMyCall(const QString& callWithSsid);
    QString myCall() const;
    bool hasMyCall() const;

    void setLastPeerCall(const QString& call);
    QString lastPeerCall() const { return m_lastPeerCall; }

    void setEscapeChar(QChar c);
    QChar escapeChar() const { return m_escape; }

    void setRetryTimeoutMs(int t1);
    void setMaxRetries(int n2);
    void setPaclen(int bytes);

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

    void setConokEnabled(bool on);
    bool isConokEnabled() const { return m_conokEnabled; }
    void setConokValidator(std::function<QString()> validator) { m_conokValidator = std::move(validator); }

    // Tell the terminal which air interface it is running over, and re-derive
    // T1/T2/T3 and paclen from it. Call this whenever the modem profile changes:
    // a timer sized for 1200-baud VHF is shorter than a single 300-baud HF
    // transmission, which makes HF connected mode fail by arithmetic rather than
    // by channel conditions. See Ax25LinkTiming.h and docs/HFMODEM.md §1.
    // Any explicit setRetryTimeoutMs()/setPaclen() afterwards still wins.
    void setLinkProfile(const ax25::LinkTimingProfile& profile);
    int recommendedRetryTimeoutMs() const;
    int recommendedPaclen() const;
    int expectedRoundTripMs() const;
    int idlePollMs() const;

    void setHeardList(HeardList* heard) { m_heard = heard; }

    void setLogDirectory(const QString& dir) { m_logDir = dir; }
    bool isLogging() const;
    void setLogging(bool on);
    void printMheard() { cmdMheard(); }
    void printHelp();
    void printDisp();
    void reportLocalNotice(const QString& text);

    void setVerbose(bool on) { m_verbose = on; }
    bool isVerbose() const { return m_verbose; }

    // The modem supplies TX pacing and carrier state. The automation
    // bridge reads the same link for live counters and RTT samples.
    Ax25Connection* link() { return m_link; }
    bool requiresTxAuthorization(const QString& line) const;
    AirtimeEstimate estimateAirtime(const QString& text) const;

    QString completeInput(const QString& input) const;
    QStringList completionCandidates(const QString& input) const;

    void onMonitorFrame(const QString& formattedLine);

    const Ax25Connection* link() const { return m_link; }

    Mode mode() const { return m_mode; }
    bool isConnected() const;
    bool isConnecting() const { return m_connecting; }
    QString peerCall() const;
    QString statusSummary() const;
    QString linkStats() const;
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
    void output(const QString& text);
    void localOutput(const QString& text, AetherSDR::TncTerminal::OutputKind kind);
    void peerDataReceived(const QByteArray& rawBytes);
    void clearRequested();
    void configChanged();
    void conokChanged(bool enabled);
    void linkIdle();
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
    bool m_conokEnabled{false};
    bool m_verbose{false};
    bool m_atLineStart{true};
    bool m_failureReported{false};
    std::function<QString()> m_conokValidator;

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
