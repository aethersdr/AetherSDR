// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#pragma once
// The FT8/FT4 tool's receive model: takes the active slice's receive audio, cuts it into UTC slots,
// hands them to a decoder (Ft8Decoder) and reports its decodes, the waterfall's spectrum and the
// input level. Receive only: there is no transmit path here. Started and stopped by the FT8/FT4 window.
//
// Settings (call, grid, decoder, decode range) come from Ft8ToolConfig, loaded at construction and
// replaced with setConfig(). The operator's files (the slots' .wav and ALL.TXT, config().saving) are
// written by Ft8Saver on a writer thread of its own, so saving never waits for, or delays, a decode.

#include "Ft8Decoder.h"
#include "Ft8Mode.h"
#include "Ft8ToolConfig.h"

#include <QMetaType>
#include <QStringList>
#include <QObject>
#include <QString>
#include <QVector>
#include <functional>
#include <memory>

namespace AetherSDR {

class RadioModel;
class SliceModel;
struct DecoderPcmBlock;

struct Ft8Decode {
    QString mode = QStringLiteral("FT8");   // "FT8" or "FT4": the mode of the slot it was decoded in
    int slotUtc = 0;       // hhmmss of the slot start
    qint64 slotStartMs = 0;   // the slot start, ms since the epoch (UTC)
    int stage = 0;         // 41, 47 or 50 (FT8), 21 (FT4)
    double dialMhz = 0;    // the slice frequency at the slot start (0: no slice)
    double arrivalS = 0;   // seconds into the slot when jt9 printed it
    int snr = 0;           // dB, jt9's 2500 Hz reference
    double dt = 0;         // s
    int hz = 0;            // audio offset
    QString message;
    QString ap;            // a-priori tag (a1..a7), empty if none
    QString band;          // from the slice frequency at the slot start
    QString raw;           // jt9's line as printed
    bool replayed = false;    // from a saved .wav (File > Open)
};

// One slot as the model saw it.
struct Ft8SlotRecord {
    struct Stage {
        int stage = 0;
        double startS = 0;
        double doneS = 0;
        int decodes = 0;
    };
    int slotUtc = 0;
    qint64 slotStartMs = 0;
    QString mode;
    QString band;
    double dialMhz = 0;
    bool decoded = true;        // false: the slot was skipped
    QString skipReason;         // "late", "transmitting", "gap", "mode change" (empty when decoded)
    QVector<Stage> stages;
    int decodes = 0;
    bool replayed = false;
    // The slot's first audio: when it was heard (the producer's clock, what the slot and "late" are
    // judged by) and when the model processed it, ms since the epoch; a replay has its file's stamp
    // and the virtual clock. The lag is the difference: a stalled GUI thread shows up here, not as a
    // late slot.
    qint64 captureMs = 0;
    qint64 processedMs = 0;
    qint64 lagMs() const { return processedMs - captureMs; }
};

class Ft8ReceiveModel final : public QObject {
    Q_OBJECT
public:
    // The waterfall's spectrum lines: 3840-point Hann FFTs of the 12 kHz audio
    // jt9 gets, every 0.16 s, bins 0..kSpecBins-1 at kSpecBinHz (0-3200 Hz).
    static constexpr int kSpecFft = 3840;
    static constexpr int kSpecHop = 1920;
    static constexpr double kSpecBinHz = 12000.0 / kSpecFft;   // 3.125 Hz
    static constexpr int kSpecBins = 1025;

    // `decoder` null: WSJT-X's jt9.
    explicit Ft8ReceiveModel(RadioModel& radio, std::unique_ptr<Ft8Decoder> decoder = nullptr,
                             QObject* parent = nullptr);
    ~Ft8ReceiveModel() override;

    // Launch jt9 and start decoding the slice. Returns false (and emits a
    // status) when shared memory or jt9 cannot be brought up.
    bool start();
    void stop();
    bool isRunning() const;

    void setSlice(SliceModel* slice);
    SliceModel* slice() const;
    QString outputDir() const;
    QString jt9Path() const;  // the jt9 program in use: the configured path or the platform default
    // The platform's usual install of jt9: the first of the stock locations that exists, else the first
    // (macOS /Applications/wsjtx.app, Windows %ProgramFiles%\wsjtx\bin and C:\WSJT\wsjtx\bin, Linux
    // /usr/bin and /usr/local/bin).
    static QString defaultJt9Path();
    // The multithreaded decoder settings the model acts on: the configured ones, with "on" ignored (the
    // stored value stays in the config) unless the jt9 in use is from WSJT-X 3.0.2 or later. 3.0.0's
    // live multithreaded decoder fails; an unknown version gates like an old one.
    Ft8MultithreadSettings effectiveMultithread() const;
    QString myCall() const;   // the configured call, as given to jt9
    // The radio's GPS grid when AutoGrid is set and the radio has one, else
    // the configured grid.
    QString myGrid() const;
    // A jt9 decode stage is running (WSJT-X's "decoding" flag).
    bool isDecoding() const;

    // The radio's own callsign and GPS grid: only suggestions for the settings
    // window's empty fields, never used to decode.
    QString radioCallsign() const;
    QString radioGpsGrid() const;
    // The radio is transmitting (the band selector is ignored then).
    bool isTransmitting() const;
    // Appends the decode's ALL.TXT line, as WSJT-X writes it, and counts it for the slot's .wav under
    // "Save decoded". The file work is queued on the writer thread.
    void saveDecode(const Ft8Decode& decode);

    // The mode the model decodes in: the config's decoder.mode, as of the last setConfig().
    Ft8Mode mode() const;
    // When jt9 decodes in a slot under the current settings, in seconds from the slot
    // start (11.8, 13.5, 14.4 for the standard FT8 decoder, 6.05 for FT4; see Ft8StageSchedule.h).
    QVector<double> stageSeconds() const;
    const Ft8ToolConfig& config() const;
    // Takes effect at the next stage (the jt9 path at the next start()). A new decoder.mode drops
    // the slot in progress and starts the next one in that mode; jt9 is not restarted.
    void setConfig(const Ft8ToolConfig& config);

    // Decode saved slot .wav files through the receive path (stage schedule, jt9, everything after it)
    // as WSJT-X's File > Open does. The live audio is not decoded while it runs. Refused (false, `error`
    // says why) when the model is not running, a replay is already going, or the radio is transmitting.
    bool startReplay(const QStringList& files, QString* error = nullptr);
    void cancelReplay();
    bool isReplaying() const;
    QString replayText() const;   // "Replay 261210_120000.wav (1 of 3)"; empty when not replaying
    // The last slots, oldest first (at most kMaxSlotRecords).
    QVector<Ft8SlotRecord> slotRecords() const;
    static constexpr int kMaxSlotRecords = 100;
    // The input level of one block of samples, WSJT-X's symspec: *pxDb = 10 log10(mean square), *pxMaxDb =
    // 20 log10(peak), each 0 for silence. The model reports one block per kHsym (3456) samples.
    static void blockLevel(const qint16* x, int n, float* pxDb, float* pxMaxDb);
    // The window's Rx gain (Ft8ToolConfig::Decoder::rxGainDb) on live audio, in place: x times 10^(dB/20).
    static void applyRxGain(float* x, int n, int gainDb);

signals:
    void replayChanged(bool on, const QString& text);
    void replayFinished(int files, int decodes, const QString& note);
    void runningChanged(bool running);
    void decodingChanged(bool decoding);
    void transmittingChanged(bool transmitting);   // the radio's, as isTransmitting()
    void statusChanged(const QString& text);
    void slotStarted(int slotUtc, const QString& band, double dialMhz, bool decoding);
    void decoded(const AetherSDR::Ft8Decode& decode);
    void stageFinished(int slotUtc, int stage, int decodes, double startS, double doneS);
    // A slot's last decode pass is done: its decodes are final (the map's Live view switches to them).
    void slotDecodesFinal(qint64 slotStartMs);
    // One line in dB, kSpecBins long; utcMs is when its newest sample was heard.
    void spectrumLine(qint64 utcMs, const QVector<float>& db);
    // The input level meter's reading, every 0.288 s while audio is ingested (live or replayed): the block's
    // mean level and its peak, in dB. 0, 0 when decoding stops.
    void inputLevel(float pxDb, float pxMaxDb);

private:
    friend class Ft8ReceiveModelTestAccess;
    void onPcm(const DecoderPcmBlock& block);
    void ingest(const float* samples, int n, qint64 captureMs, qint64 processedMs, bool replayed);
    void advanceReplay();
    void finishReplay(const QString& why);
    Ft8DecoderSettings decoderSettings() const;
    void onDecoderRunning(bool on);
    void onDecoded(const Ft8DecoderSlot& slot, int pass, const Ft8DecodedMessage& message);
    void onPassFinished(const Ft8DecoderSlot& slot, int pass, int decodes, bool last);
    void onDecoderIdle();
    // Saving: run `job` on the writer thread, and report a failure on the GUI thread.
    void queueWrite(std::function<QString()> job);
    void resolveSave(qint64 slotStartMs);
    void removeOldFiles();

    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace AetherSDR

Q_DECLARE_METATYPE(AetherSDR::Ft8Decode)
