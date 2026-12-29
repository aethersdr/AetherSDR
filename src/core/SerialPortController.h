#pragma once

#include <QObject>
#include <QString>
#include "TxCoordinator.h"
#include "SerialOpenError.h"

#if defined(HAVE_SERIALPORT) || defined(Q_OS_WIN)
#include <QElapsedTimer>
#endif
#ifdef HAVE_SERIALPORT
#ifndef Q_OS_WIN
#include <QSerialPort>
#include <QTimer>
#endif
#endif

#include <atomic>

#ifdef Q_OS_WIN
#include <QThread>
#endif

namespace AetherSDR {

// DTR/RTS outputs for hardware PTT/CW keying; CTS/DSR/DCD inputs for foot
// switch, straight key or paddle. DCD is monitored for accessories wired to
// FTDI DCD# (e.g. HaliKey Serial wires TRS Ring to both DSR and DCD).
// Windows uses Win32 WaitCommEvent directly: GetCommModemStatus returns stale
// data on FTDI-like drivers outside a WaitCommEvent completion. Linux/macOS
// poll pinoutSignals() on a timer and need Qt6::SerialPort (no-op stub
// without HAVE_SERIALPORT).

class SerialPortController : public QObject {
    Q_OBJECT

public:
    // Output functions (DTR/RTS)
    enum class PinFunction { None, PTT, CwKey, CwPTT };
    // Input functions (CTS/DSR/DCD)
    enum class InputFunction { None, PttInput, CwKeyInput, CwDitInput, CwDahInput };

    explicit SerialPortController(QObject* parent = nullptr);
    ~SerialPortController() override;
    // Trusted composition, before moveToThread/open. Immutable while the
    // device watcher is running; raw input captures its request before queues.
    void setTxProducer(const TxCoordinator::Producer& producer) { m_txProducer = producer; }

    bool open(const QString& portName, int baudRate = 9600,
              int dataBits = 8, int parity = 0, int stopBits = 1,
              SerialOpenOrigin origin = SerialOpenOrigin::Requested);
    void close();
    bool isOpen() const;
    QString portName() const;

    // Output pin config (DTR/RTS)
    void setDtrFunction(PinFunction fn) { m_dtrFn = fn; }
    void setRtsFunction(PinFunction fn) { m_rtsFn = fn; }
    void setDtrPolarity(bool activeHigh) { m_dtrActiveHigh = activeHigh; }
    void setRtsPolarity(bool activeHigh) { m_rtsActiveHigh = activeHigh; }

    PinFunction dtrFunction() const { return m_dtrFn; }
    PinFunction rtsFunction() const { return m_rtsFn; }
    bool dtrPolarity() const { return m_dtrActiveHigh; }
    bool rtsPolarity() const { return m_rtsActiveHigh; }

    // Input pin config (CTS/DSR/DCD)
    void setCtsFunction(InputFunction fn) { m_ctsFn = fn; updatePolling(); }
    void setDsrFunction(InputFunction fn) { m_dsrFn = fn; updatePolling(); }
    void setDcdFunction(InputFunction fn) { m_dcdFn = fn; updatePolling(); }
    void setCtsPolarity(bool activeHigh) { m_ctsActiveHigh = activeHigh; }
    void setDsrPolarity(bool activeHigh) { m_dsrActiveHigh = activeHigh; }
    void setDcdPolarity(bool activeHigh) { m_dcdActiveHigh = activeHigh; }

    InputFunction ctsFunction() const { return m_ctsFn; }
    InputFunction dsrFunction() const { return m_dsrFn; }
    InputFunction dcdFunction() const { return m_dcdFn; }
    bool ctsPolarity() const { return m_ctsActiveHigh; }
    bool dsrPolarity() const { return m_dsrActiveHigh; }
    bool dcdPolarity() const { return m_dcdActiveHigh; }

    // Paddle swap (swap dit/dah without rewiring)
    void setPaddleSwap(bool swap) { m_paddleSwap = swap; }
    bool paddleSwap() const { return m_paddleSwap; }

    // Apply configuration from AppSettings. The port is opened only while
    // SerialPortOpen is "True" (the operator's request for this session; a
    // device loss withdraws it, #7581); SerialAutoOpen is consumed once at
    // startup by MainWindow (#6972).
    // Returns false if applying the settings could not open the requested port.
    bool loadSettings(SerialOpenOrigin origin = SerialOpenOrigin::Requested);

    // Startup, GUI thread, before the first loadSettings(). Legacy releases
    // reopened the port when either SerialAutoOpen or SerialPortOpen was true,
    // so the first launch after upgrade carries SerialPortOpen=True into
    // SerialAutoOpen once and writes SerialAutoOpenMigrated; after that the
    // Auto-open checkbox alone decides. Then seeds this session's request
    // (SerialPortOpen) from SerialAutoOpen and saves (#6972 ruling (a)).
    static void seedStartupSettings();

public slots:
    void setTransmitting(bool tx);
    void setCwKeyDown(bool down);

signals:
    void externalPttChanged(bool active, const TxCoordinator::Request& input);
    void cwKeyChanged(bool down, const TxCoordinator::Request& input);
    void cwPaddleChanged(bool dit, bool dah, const TxCoordinator::Request& input,
                         const TxCoordinator::Request& straightKeyInput);
    void txInputsCancelled();
    void errorOccurred(const QString& msg);
    // The observed result of every open(), close() and device loss (#6972,
    // #7581). On failure or loss, open is false and error/nativeCode/failureKind
    // (SerialOpenFailureKind) describe it; group is set only when joining it is the remedy. device is
    // the full system path (/dev/ttyUSB0, COM3). origin tags open failures; a
    // loss is always Requested, even when startup opened the port.
    void connectionStateChanged(bool open, const QString& device,
                                const QString& error, int nativeCode,
                                int failureKind, const QString& group,
                                SerialOpenOrigin origin = SerialOpenOrigin::Requested);

private:
    friend class TxOperationIntegrationTestAccess;
    friend class SerialInputBaselineTestAccess;
    void publishPttInput(bool active, const TxCoordinator::Request& input = {});
    void publishKeyInput(bool down, const TxCoordinator::Request& input = {});
    void publishPaddleInput(bool dit, bool dah, const TxCoordinator::Request& input = {});
    void retireTxInputs();
    // Discard queued input and publish the release of held PTT, key and paddle.
    void releaseHeldTxInputs();
    TxCoordinator::Producer m_txProducer;
    TxCoordinator::Request m_pttInput;
    TxCoordinator::Request m_keyInput;
    TxCoordinator::Request m_paddleInput;
    TxCoordinator::Request m_paddleKeyInput;
    bool m_pttInputHeld{false};
    bool m_keyInputHeld{false};
    bool m_paddleInputHeld{false};
    std::atomic<quint64> m_inputPortEpoch{0};
    void applyPin(PinFunction targetFn, bool active);
    void updatePolling();
    // lost: the port was open and the device went away, not a refused open.
    void reportOpenFailure(const SerialOpenFailure& failure, bool lost = false);
    void queuePortLoss(quint64 portEpoch, SerialOpenFailure failure);
    void withdrawOpenRequest();
    void closePort(SerialOpenFailure failure);
    void publishPortClosed(const QString& device, SerialOpenFailure failure);

    // Output state
    PinFunction m_dtrFn{PinFunction::None};
    PinFunction m_rtsFn{PinFunction::None};
    bool m_dtrActiveHigh{true};
    bool m_rtsActiveHigh{true};

    // Input state
    InputFunction m_ctsFn{InputFunction::None};
    InputFunction m_dsrFn{InputFunction::None};
    InputFunction m_dcdFn{InputFunction::None};
    bool m_ctsActiveHigh{false};
    bool m_dsrActiveHigh{false};
    bool m_dcdActiveHigh{false};
    bool m_paddleSwap{false};

#if defined(HAVE_SERIALPORT) || defined(Q_OS_WIN)
    // Shared input tracking state (always accessed on this object's thread)
    bool          m_lastCtsActive{false};
    bool          m_lastDsrActive{false};
    bool          m_lastDcdActive{false};
    bool          m_lastKeyDown{false};
    bool          m_lastDitActive{false};
    bool          m_lastDahActive{false};
    // The roles, polarities and paddle swap the current baseline was taken
    // under. An in-place reload acts only on the pins whose settings differ.
    InputFunction m_baseCtsFn{InputFunction::None};
    InputFunction m_baseDsrFn{InputFunction::None};
    InputFunction m_baseDcdFn{InputFunction::None};
    bool          m_baseCtsActiveHigh{false};
    bool          m_baseDsrActiveHigh{false};
    bool          m_baseDcdActiveHigh{false};
    bool          m_basePaddleSwap{false};
    void          recordBaselineSettings();
    // A paddle line active at open, ignored until it is released.
    bool          m_ditHeldAtOpen{false};
    bool          m_dahHeldAtOpen{false};
    QElapsedTimer m_debounceTimer;
    static constexpr int DEBOUNCE_MS = 20;

    // What the CW key and paddle roles read from one sample of the input lines.
    struct CwLines {
        bool hasKey = false;
        bool keyDown = false;
        bool hasPaddle = false;
        bool dit = false;
        bool dah = false;
    };
    CwLines cwLines(bool ctsActive, bool dsrActive, bool dcdActive) const;
    // Raw levels of the input lines, read for a baseline.
    struct RawLines {
        bool cts = false;
        bool dsr = false;
        bool dcd = false;
    };
    // The levels at which every line reads active. A baseline whose read
    // failed uses them, so an unreadable line counts as held and keys nothing
    // until it is seen released and pressed again.
    RawLines heldLines() const;
    // The lines as they read at open are the baseline for every role, so a line
    // already active keys nothing until it is released and pressed again.
    void baselineInputs(bool ctsRaw, bool dsrRaw, bool dcdRaw);
    // loadSettings() with the port already open: release held inputs, then
    // baseline under the new polarity and roles.
    void rebaselineInPlace(bool ctsRaw, bool dsrRaw, bool dcdRaw);
    // One sample of the raw input lines, from the poll or the Win32 watcher.
    void applyInputSample(bool ctsRaw, bool dsrRaw, bool dcdRaw,
                          const TxCoordinator::Request& input);
#endif

// On Windows, HAVE_SERIALPORT is typically defined (Qt6::SerialPort ships for Windows),
// but the QSerialPort code path below is NOT used — the Win32 WaitCommEvent path takes over.
// The #ifdef HAVE_SERIALPORT guards in dependent files (e.g. MainWindow) are correct.
#ifdef Q_OS_WIN
    // Win32 path: owns the COM port handle exclusively for WaitCommEvent-based detection
    void*         m_hWin{nullptr};      // Win32 HANDLE cast to void*; nullptr = closed
    QString       m_winPortName;
    int           m_winBaudRate{0};
    QThread*      m_winWatchThread{nullptr};
    std::atomic<void*> m_hWinWatchThread{nullptr};
    std::atomic<bool> m_stopWinWatch{false};

    void runWinWatcher();

private slots:
    void processWinPinChange(bool dsrRaw, bool ctsRaw, bool dcdRaw, const TxCoordinator::Request& input);

#elif defined(HAVE_SERIALPORT)
    // Non-Windows path: poll via QSerialPort timer
    QSerialPort   m_port;
    QTimer        m_pollTimer;
    bool          m_pollLogged{false};
    // Diagnostic state for pollInputPins() logging — kept as members (not statics)
    // so a hypothetical second instance doesn't share state.
    QSerialPort::PinoutSignals m_lastRawPins{};
    bool                       m_lastDebounceLogged{false};
    QSerialPort::SerialPortError m_lastPollError{QSerialPort::NoError};
    // An error Qt raised on m_port, with its text; a device loss queues the close.
    void handlePortError(QSerialPort::SerialPortError error, const QString& errorText);
    static constexpr int POLL_INTERVAL_MS = 10;
    static constexpr int OUTPUT_SETTLE_MS = 50;
    PinFunction   m_baseDtrFn{PinFunction::None};
    PinFunction   m_baseRtsFn{PinFunction::None};
    bool          m_baseDtrActiveHigh{true};
    bool          m_baseRtsActiveHigh{true};
    bool restOutputs(bool dtr, bool rts);

private slots:
    void pollInputPins();
#endif
};

} // namespace AetherSDR
