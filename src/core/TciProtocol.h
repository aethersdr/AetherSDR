#pragma once
#ifdef HAVE_WEBSOCKETS

#include <QString>
#include <QStringList>
#include <functional>
#include <map>
#include <memory>
#include <optional>

namespace AetherSDR {

class MeterModel;
class RadioModel;
class SliceModel;
struct RadioCapabilities;
class TciRoutingState;
class TciTrxMap;

// TCI protocol handler — text command parser and response generator.
// No I/O — receives a command string, returns the response.
// Reference: https://github.com/ExpertSDR3/TCI (protocol v2.0)
class TciProtocol {
public:
    struct VfoRequest
    {
        int trx { -1 };
        int channel { -1 };
        long long frequencyHz { 0 };
    };

    struct SplitRequest
    {
        int trx { -1 };
        bool enabled { false };
    };

    struct TrxRequest
    {
        int trx { -1 };
        bool transmitting { false };
        QString source;
    };
    static std::optional<TrxRequest> parseTrxRequest(const QStringList& args);

    struct TuneRequest
    {
        int trx { 0 };
        bool tune { false };
    };

    struct CwTextSend
    {
        QString verb;   // "cw_msg" or "cw_macros", for the log line
        QString text;
        // cw_msg replaces only this client's tracked CWX text (TCI 2.1 §3.5).
        bool replaces{false};
    };

    // rx_ctun_ex SET, already inverted: CTUN on is center lock off.
    struct CenterLockRequest
    {
        int trx { -1 };
        int sliceId { -1 };
        bool locked { false };
    };

    // keyer:<trx>,<state>[,<ms>] keys the TX slice's CW; trx is not used.
    // Until this client sends a release with ms > 0, a key-down with ms > 0 is
    // one timed element (CwKeyer sends no key-up after it): TciServer releases
    // it after ms. After one, the client is read as TCI 2.1: a press's ms is
    // the pause before it and the press is untimed. No ms, or 0, is untimed.
    struct KeyerRequest
    {
        bool down { false };
        int durationMs { 0 };
    };
    // A longer element is a key-up: a 1 WPM dah (3.6 s) still fits. It does
    // not bound a TCI 2.1 press, whose duration is a pause.
    static constexpr int kKeyerMaxDurationMs = 5000;

    explicit TciProtocol(RadioModel* model, TciRoutingState* routingState = nullptr,
                         const TciTrxMap* trxMap = nullptr);

    // Process one TCI command (without trailing semicolon).
    // Returns response string (with trailing semicolon) or empty if no response.
    QString handleCommand(const QString& cmd);

    // Generate the init burst sent to newly connected clients.
    QString generateInitBurst();

    // After handleCommand(), if the command changed radio state,
    // this returns a notification to broadcast to every client.
    // Returns empty if no broadcast needed.
    QString pendingNotification();
    std::optional<VfoRequest> takeVfoRequest();
    std::optional<SplitRequest> takeSplitRequest();
    std::optional<TrxRequest> takeTrxRequest();
    std::optional<TuneRequest> takeTuneRequest();
    // Validated cw_msg / cw_macros text. TciServer sends it with the client's
    // own TX request, so the text ends when that client goes away (#6187).
    std::optional<CwTextSend> takeCwTextSend();
    // True once after a cw_macros_stop, so TciServer knows which client
    // stopped the text (a cw_msg waits only behind its own client's stop).
    bool takeCwMacrosStop();
    std::optional<CenterLockRequest> takeCenterLockRequest();

    // Center lock lives in MainWindow, not RadioModel, so TciServer injects
    // a query for `rx_ctun_ex` GETs. Unset (tests, no GUI) = GET unanswered.
    void setCenterLockQuery(std::function<bool(int sliceId)> query)
    {
        m_centerLockQuery = std::move(query);
    }

    // Whether trx 0 is in split. TciServer owns the answer, so the init burst
    // and `split_enable:0` GETs match its broadcasts (#8213). Unset (tests) =
    // only a split requested over TCI counts.
    void setMainSplitQuery(std::function<bool()> query)
    {
        m_mainSplitQuery = std::move(query);
    }

    // The trx number on the air, -1 in receive. TciServer owns the answer, so
    // `trx:<n>;` GETs and the init burst name the number its broadcasts do
    // (#8234). Unset (tests) = GETs answer whether the radio is transmitting.
    void setOnAirTrxQuery(std::function<int()> query)
    {
        m_onAirTrxQuery = std::move(query);
    }
    std::optional<KeyerRequest> takeKeyerRequest();

    // After handleCommand(), if the command was a master-volume SET, this
    // returns the requested level (0-100). -1 means no master-volume change
    // was requested. The TciServer reads this to forward the request to
    // MainWindow (which owns the AudioEngine + RadioModel-lineout path).
    // Per TCI v2.0 spec, `volume:N;` is the global master volume command.
    int pendingMasterVolume() const { return m_pendingMasterVolume; }

    // TCI VOLUME wire scale is dB (-60..0, -60 = silence) per spec;
    // AetherSDR's internal master volume is 0-100 percent amplitude.
    // Conversions used by cmdVolume, the init burst, and TciServer's
    // master-volume broadcast.
    static int volumeDbFromPercent(int pct);
    static int volumePercentFromDb(double db);

    // After handleCommand(), if the command was a `tx_gain:N;` SET, this
    // returns the requested TCI TX gain (0-100); -1 means no change. TciServer
    // reads it and applies it via setTxGain() — TciProtocol can't reach
    // TciServer directly (same pattern as pendingMasterVolume).
    int pendingTxGain() const { return m_pendingTxGain; }

    // Power values announced by a drive / tune_drive SET, so that TciServer
    // can record them as the last value its clients heard. -1 = none.
    int pendingDrive() const { return m_pendingDrive; }
    int pendingTuneDrive() const { return m_pendingTuneDrive; }

    // GUI-focused TRX (#4160), pushed in by TciServer: scanning isActive() is
    // unreliable because two slices report active for one round trip after a
    // focus change. -1 = unknown; the scan is then the startup fallback. The
    // letter is sanitized here (the wire boundary) since a ',' or ';' would break
    // TCI framing; sanitizing is idempotent.
    // The IQ sample rate is server-wide state, seeded here because it's announced
    // in this client's init burst.
    void setIqSampleRate(int rate) { m_iqSampleRate = rate; }

    void setActiveSlice(int trx, const QString& letter)
    {
        m_activeTrx = trx;
        m_activeLetter = sanitizeSliceLetter(letter);
    }
    int activeTrx() const { return m_activeTrx; }

private:
    // Resolves the focused slice into its trx and display letter, falling
    // back to a slice scan while m_activeTrx is -1. Returns false when there
    // is no model or no slice reports active.
    bool resolveActiveSlice(int& trx, QString& letter) const;

    // Command handlers — return response string or empty
    QString cmdVfo(const QStringList& args, bool isSet);
    QString cmdModulation(const QStringList& args, bool isSet);
    QString cmdTrx(const QStringList& args, bool isSet);
    QString cmdTune(const QStringList& args, bool isSet);
    QString cmdDrive(const QStringList& args, bool isSet);
    QString cmdTuneDrive(const QStringList& args, bool isSet);
    QString cmdMicLevel(const QStringList& args, bool isSet);
    QString cmdTxGain(const QStringList& args, bool isSet);
    QString cmdRitEnable(const QStringList& args, bool isSet);
    QString cmdXitEnable(const QStringList& args, bool isSet);
    QString cmdRitOffset(const QStringList& args, bool isSet);
    QString cmdXitOffset(const QStringList& args, bool isSet);
    QString cmdSplitEnable(const QStringList& args, bool isSet);
    QString cmdRxFilterBand(const QStringList& args, bool isSet);
    QString cmdCwMacrosSpeed(const QStringList& args, bool isSet);
    QString cmdCwMsg(const QStringList& args);
    QString cmdLock(const QStringList& args, bool isSet);
    QString cmdRxCtunEx(const QStringList& args, bool isSet);
    QString cmdSqlEnable(const QStringList& args, bool isSet);
    QString cmdSqlLevel(const QStringList& args, bool isSet);
    void queueSquelch(SliceModel* s, int trx, bool on, int level);
    QString cmdVolume(const QStringList& args, bool isSet);
    QString cmdMute(const QStringList& args, bool isSet);
    QString cmdAgcMode(const QStringList& args, bool isSet);
    QString cmdAgcGain(const QStringList& args, bool isSet);
    QString cmdRxNbEnable(const QStringList& args, bool isSet);
    QString cmdRxNrEnable(const QStringList& args, bool isSet);
    QString cmdRxAnfEnable(const QStringList& args, bool isSet);
    QString cmdRxApfEnable(const QStringList& args, bool isSet);
    // AetherSDR extensions (slice quick-record record/play)
    QString cmdRxRecord(const QStringList& args, bool isSet);
    QString cmdRxPlay(const QStringList& args, bool isSet);
    QString cmdActiveSlice(const QStringList& args);
    QString cmdSpot(const QStringList& args);
    QString cmdSpotDelete(const QStringList& args);
    QString cmdSpotClear();
    QString cmdCwMacros(const QStringList& args);
    QString cmdCwMacrosStop();
    QString cmdStart();
    QString cmdStop();
    QString cmdTxEnable(const QStringList& args);
    QString cmdKeyer(const QStringList& args);
    QString cmdCwKeyerSpeed(const QStringList& args, bool isSet);
    QString cmdCwMacrosDelay(const QStringList& args, bool isSet);
    QString cmdCwTerminal(const QStringList& args, bool isSet);
    QString cmdDds(const QStringList& args, bool isSet);
    QString cmdIf(const QStringList& args, bool isSet);
    QString cmdRxChannelEnable(const QStringList& args, bool isSet);
    QString cmdRxVolume(const QStringList& args, bool isSet);
    QString cmdRxMute(const QStringList& args, bool isSet);
    QString cmdRxBalance(const QStringList& args, bool isSet);
    QString cmdMonEnable(const QStringList& args, bool isSet);
    QString cmdMonVolume(const QStringList& args, bool isSet);
    QString cmdRxNbParam(const QStringList& args, bool isSet);
    QString cmdRxBinEnable(const QStringList& args, bool isSet);
    QString cmdRxAncEnable(const QStringList& args, bool isSet);
    QString cmdRxDseEnable(const QStringList& args, bool isSet);
    QString cmdRxNfEnable(const QStringList& args, bool isSet);
    QString cmdDiglOffset(const QStringList& args, bool isSet);
    QString cmdDiguOffset(const QStringList& args, bool isSet);
    QString cmdSetInFocus();
    QString cmdTxFrequency();

    // Helpers
    SliceModel* sliceForTrx(int trx) const;
    SliceModel* sliceForVfo(int trx, int channel) const;
    int txTrx() const;

public:
    // Mode conversion (public for TciServer broadcast use)
    static QString smartsdrToTci(const QString& mode);
    // `ok` reports whether `mode` was a recognised TCI modulation name. The
    // return value falls back to "USB" when it isn't, so a caller that must
    // reject an unrecognised name rather than silently substitute USB has to
    // check `ok` — which is why it is not defaulted (#4523).
    static QString tciToSmartSDR(const QString& mode, bool* ok);
    // The mode a slice in `current` takes when a client sends `mode`. A FreeDV
    // slice (RAD2 included) reports as digu/digl; the same name coming back must
    // not switch it out of FreeDV, as in rigctld and SmartSDR CAT.
    static QString tciToSmartSDR(const QString& mode, const QString& current, bool* ok);

    // Slice display letter for `active_slice` (#4160), public for the same
    // reason. `index_letter` is radio-supplied, and a stray ',' or ';' in it
    // would corrupt the TCI framing for every client, so it is reduced to the
    // short alphanumeric label it is meant to be (Principle VII).
    static QString sanitizeSliceLetter(const QString& letter);

    // Map a slice to its contiguous TCI TRX index (0..N-1) within the
    // owned-slice list.  Falls back to the raw Flex sliceId() if the
    // slice is not in the model's list.
    static int tciTrxForSlice(RadioModel* model, const SliceModel* slice);

    // TCI's tx_enable is a per-receiver permission advertisement.  It does
    // not identify the slice which currently owns TX; PTT routing resolves
    // that separately when a client deliberately keys the radio.
    static bool transmitPermitted(const RadioModel* model, const SliceModel* slice);
    // vfo_limits for this model, in Hz. The defaults are the fixed values every
    // setup has always been given; only a configured client transverter (#6472)
    // raises the upper limit, to the top of its RF window, so a client that
    // honours the advertised range can tune a 10 GHz band.
    static QString vfoLimits(const RadioModel* model, qint64 defaultMinHz, qint64 defaultMaxHz);
    static constexpr qint64 kInitVfoMinHz = 1'000;
    static constexpr qint64 kInitVfoMaxHz = 75'000'000;

    // The single scan for "which trx is the TX slice", returning -1 when none
    // is marked. Both TX-trx resolvers build on this so the scan lives in one
    // place; they differ ONLY in how they map the -1 sentinel (txTrx() below
    // returns 0 for the request/response wire; TciServer's async broadcast
    // resolves -1 against a cached last-known trx, #4161). Keeping the scan
    // shared means a future change to slice iteration can't drift one path.
    static int txSliceTrxOrNone(RadioModel* model);

    // Resolve a contiguous TCI receiver index, then the legacy raw Flex slice
    // id, then the first slice for compatibility. Shared by parser and server
    // command paths so GET and SET never target different receivers.
    static SliceModel* resolveSliceForTrx(RadioModel* model, int trx);

    // Same resolution WITHOUT the first-slice fallback: an unresolvable trx
    // returns nullptr instead of silently addressing slices[0]. Use on any
    // path that keys the radio (#4547) — the compatibility fallback is a
    // reasonable guess for a read, but under PTT it transmits on a slice the
    // client never asked for, on that slice's band and antenna. The positional
    // and raw-id steps are unchanged, so a correctly-addressed legacy client
    // still resolves; only the guess is withdrawn.
    static SliceModel* resolveSliceForTrxStrict(RadioModel* model, int trx);

    static long long mhzToHz(double mhz);

    // A slice squelch level (0..100) as the spec's sql_level dB, the scale
    // sql_level GET and SET use. TciServer relays GUI changes with it.
    static int squelchLevelDb(RadioModel* model, SliceModel* s, int level);

    // TCI 2.1 §AGC_GAIN: the gain in dB over -20..120. The AGC-T knob (0..100)
    // maps onto that range linearly, the same for every backend. A KiwiSDR
    // receive replacement already holds its AGC threshold in dB and passes
    // through unchanged. TciServer relays GUI changes with it.
    static int agcGainDb(SliceModel* s);
    static int agcGainDbForLevel(int level);
    static int agcLevelForGainDb(double db);

    // TCI 2.1 §AGC_MODE has three modes (normal, fast, off); the slice has
    // four (off, slow, med, fast). normal is the medium setting, and slow,
    // which TCI has no word for, reports as normal. agcModeForTciWord returns
    // an empty string for a word TCI does not define: the SET is ignored.
    static QString tciAgcMode(const QString& radioMode);
    static QString agcModeForTciWord(const QString& word);

    // IQ center (DDS) for a slice = its populated panadapter center in Hz.
    // Falls back to the slice frequency while the pan is absent or its center
    // still holds the model placeholder (#3910, #3913 review).
    static long long ddsCenterHz(RadioModel* model, const SliceModel* slice);

    // Extract the text from `cw_macros:<trx>,<text>` (#4997). A base-10
    // integer first argument is always a receiver address: an in-range value
    // is stripped and an out-of-range/stale value fails closed. A nonnumeric
    // first argument is retained for compatibility with index-less clients.
    // Public and pure so the boundary rule can be tested without a radio-side
    // CW keyer; trxCount is the same dynamic count advertised to TCI clients.
    [[nodiscard]] static QString cwMacrosTextFromArgs(const QStringList& args,
                                                      int trxCount);

    // TCI 2.1 §3.2.1: text commands carry the protocol's reserved characters
    // escaped, «^» for «:», «~» for «,» and «*» for «;». The server turns
    // them back before keying.
    [[nodiscard]] static QString decodeCwTextEscapes(const QString& text);

    // TCI 2.1 §3.2.2 CW message, long form `cw_msg:<trx>,<prefix>,<callsign>,<suffix>`.
    // Returns the text to key: the parts trimmed and joined with one space,
    // «_» as an empty prefix, «CALL$N» as the callsign N times (1-9; any
    // other «$...» or a repeat without a callsign fails closed), escapes decoded.
    // Empty when the receiver index is not a live one, when the
    // command is the one-argument callsign correction `cw_msg:<callsign>`
    // (which must never start a transmission), or when nothing is left to
    // key. Pure so the parse can be tested without a radio-side CW keyer.
    [[nodiscard]] static QString cwMsgTextFromArgs(const QStringList& args,
                                                   int trxCount);

    // TCI 2.1 §HW_SENSORS_ENABLE: arg1 enables, arg2 is the interval in ms
    // (30-1000, optional). Empty when arg1 is missing.
    static constexpr int kHwSensorsMinIntervalMs = 30;
    static constexpr int kHwSensorsMaxIntervalMs = 1000;
    static constexpr int kHwSensorsDefaultIntervalMs = 200;
    struct HwSensorsEnable
    {
        bool enabled { false };
        int intervalMs { kHwSensorsDefaultIntervalMs };
    };
    [[nodiscard]] static std::optional<HwSensorsEnable>
    parseHwSensorsEnable(const QString& argText);

    // §HW_SENSORS fields: supply V, current consumption A, temperature °C. A
    // field is engaged only when the backend declares that telemetry and a
    // fresh sample exists. No backend reports device current consumption, and
    // Icom's rail meter is Vd, the PA drain voltage, so an Icom sends NaN in arg1.
    struct HwSensorReadings
    {
        std::optional<double> supplyVolts;
        std::optional<double> currentAmps;
        std::optional<double> temperatureC;
    };
    [[nodiscard]] static HwSensorReadings hwSensorReadings(const RadioCapabilities& caps,
                                                           const MeterModel& meters,
                                                           const QString& family);
    // The three fields are positional and the spec forbids empty arguments,
    // so a field the radio does not measure is sent as NaN, never as a number.
    // Empty when no field is measured: such a radio sends no hw_sensors.
    [[nodiscard]] static std::optional<QString> hwSensorsMessage(const HwSensorReadings& r);

private:

    // split_enable state for `trx`: mainSplitQuery for trx 0, otherwise the
    // shared TCI split request.
    bool splitActive(int trx) const;

    RadioModel* m_model;
    TciRoutingState* m_routingState;
    // #4567: stable receiver numbering; nullptr falls back to the positional
    // statics (tests construct TciProtocol without a map).
    const TciTrxMap* m_trxMap{nullptr};
    QString m_pendingNotification;
    std::optional<VfoRequest> m_vfoRequest;
    std::optional<SplitRequest> m_splitRequest;
    std::optional<TrxRequest> m_trxRequest;
    std::optional<TuneRequest> m_tuneRequest;
    std::optional<CwTextSend> m_cwTextSend;
    bool m_cwMacrosStop{false};
    std::optional<CenterLockRequest> m_centerLockRequest;
    std::function<bool(int)> m_centerLockQuery;
    std::function<bool()> m_mainSplitQuery;
    std::function<int()> m_onAirTrxQuery;
    std::optional<KeyerRequest> m_keyerRequest;
    // Set by this client's first keyer: release carrying a duration (TCI 2.1).
    bool        m_keyerReleasesCarryDuration{false};
    int         m_pendingMasterVolume{-1};   // -1 = no change requested
    int         m_pendingTxGain{-1};         // -1 = no change requested
    int         m_pendingDrive{-1};
    int         m_pendingTuneDrive{-1};
    int         m_activeTrx{-1};             // -1 = focus not yet known (#4160)
    int         m_iqSampleRate{48000};       // seeded by TciServer, see setIqSampleRate
    QString     m_activeLetter;              // focused slice's display letter (#4160)
    bool        m_started{false};  // client sent START
    // sql_enable and sql_level each send the pair, and setSquelch runs on a
    // queued hop, so a burst carrying both would read the slice's old value
    // for the other half and undo its partner. Each half is held here until
    // its queued setSquelch runs; shared because that hop can outlive us.
    struct PendingSquelch { std::optional<bool> on; std::optional<int> level; };
    std::shared_ptr<std::map<int, PendingSquelch>> m_pendingSquelch{
        std::make_shared<std::map<int, PendingSquelch>>()};
};

} // namespace AetherSDR

#endif // HAVE_WEBSOCKETS
