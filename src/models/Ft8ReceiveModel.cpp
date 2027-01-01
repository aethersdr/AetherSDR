// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8ReceiveModel.h"

#include "BandSettings.h"
#include "DecoderAudioModel.h"
#include "Ft8Jt9Decoder.h"
#include "Ft8Message.h"
#include "Ft8ReplayFile.h"
#include "Ft8Saver.h"
#include "RadioModel.h"
#include "SliceModel.h"
#include "TransmitModel.h"
#include "core/AppSettings.h"
#include "core/DecoderPcmAdapter.h"
#include "core/Resampler.h"
#include "core/dsp/FftwPlannerLock.h"

#include <fftw3.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QThreadPool>
#include <QTimeZone>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <map>
#include <mutex>
#include <numbers>
#include <utility>
#include <vector>

Q_LOGGING_CATEGORY(lcFt8, "aether.ft8ft4", QtInfoMsg)

namespace AetherSDR {

namespace {

constexpr int kRate = 12000;
constexpr int kMaxSlotSamples = 15 * kRate;   // FT8's slot, the longer one: 180000
constexpr int kHsym = 3456;                // one 0.288 s step (WSJT-X)
// The slot length, late-start guard and the rest of what depends on the mode: Ft8ModeInfo.
constexpr int kDayMs = 24 * 60 * 60 * 1000;   // the .wav cleanup's period

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

QString slotText(int nutc) { return QStringLiteral("%1").arg(nutc, 6, 10, QChar('0')); }

// The waterfall's FFT, on the UI thread with the rest of the model. FFTW's
// planner is process-global and not thread-safe, so planning and destruction
// take fftwPlannerMutex(); like TuningEstimator, only with try_lock, because a
// blocking lock here could freeze the window for seconds while another thread
// plans (#5895). A busy lock skips the line (or, at destruction, leaks the plan).
struct Spectrogram {
    fftw_plan plan = nullptr;
    std::vector<double> window, in;
    std::vector<std::complex<double>> out;
    std::vector<float> history;   // 12 kHz samples not yet consumed by a hop

    Spectrogram()
        : window(Ft8ReceiveModel::kSpecFft), in(Ft8ReceiveModel::kSpecFft),
          out(Ft8ReceiveModel::kSpecFft / 2 + 1)
    {
        const int n = Ft8ReceiveModel::kSpecFft;
        for (int i = 0; i < n; ++i)
            window[size_t(i)] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / n);
    }
    ~Spectrogram()
    {
        if (!plan) return;
        std::unique_lock<std::mutex> lock(fftwPlannerMutex(), std::try_to_lock);
        if (lock.owns_lock()) fftw_destroy_plan(plan);
    }
    bool ensurePlan()
    {
        if (plan) return true;
        std::unique_lock<std::mutex> lock(fftwPlannerMutex(), std::try_to_lock);
        if (!lock.owns_lock()) return false;
        plan = fftw_plan_dft_r2c_1d(Ft8ReceiveModel::kSpecFft, in.data(),
                                    reinterpret_cast<fftw_complex*>(out.data()),
                                    FFTW_ESTIMATE | FFTW_UNALIGNED);
        return plan != nullptr;
    }
    // Appends samples; calls emitLine(samplesStillBuffered, dB) per hop.
    template <typename F> void feed(const float* x, int n, F&& emitLine)
    {
        history.insert(history.end(), x, x + n);
        const size_t fft = size_t(Ft8ReceiveModel::kSpecFft);
        size_t at = 0;
        while (history.size() - at >= fft) {
            if (ensurePlan()) {
                for (size_t i = 0; i < fft; ++i) in[i] = double(history[at + i]) * window[i];
                fftw_execute_dft_r2c(plan, in.data(), reinterpret_cast<fftw_complex*>(out.data()));
                QVector<float> db(Ft8ReceiveModel::kSpecBins);
                const double scale = 4.0 / double(fft);   // full-scale sine on a bin = 0 dB
                for (int k = 0; k < Ft8ReceiveModel::kSpecBins; ++k)
                    db[k] = float(20.0 * std::log10(std::max(std::abs(out[size_t(k)]) * scale, 1e-10)));
                emitLine(int(history.size() - at - fft), db);
            }
            at += size_t(Ft8ReceiveModel::kSpecHop);
        }
        history.erase(history.begin(), history.begin() + qsizetype(at));
    }
};

} // namespace

struct Ft8ReceiveModel::Impl {
    RadioModel& radio;
    std::unique_ptr<DecoderAudioModel> audio;
    QPointer<SliceModel> slice;

    std::unique_ptr<Ft8Decoder> decoder;
    bool running = false;

    std::unique_ptr<Resampler> resampler;   // 24 kHz -> 12 kHz
    QByteArray resampled;
    Spectrogram spectrogram;

    // The slot being filled, WSJT-X Detector style: samples are appended from
    // the moment the clock enters the slot.
    std::vector<qint16> slotAudio = std::vector<qint16>(kMaxSlotSamples, 0);
    Ft8Mode mode = Ft8Mode::Ft8;   // the config's mode; setConfig() changes it between slots
    qint64 slotIndex = -1;
    qint64 slotStartMs = 0;
    int nutc = 0;
    int kin = 0;
    // The input level's block (WSJT-X's symspec): the last samples written to the slot buffer, up to kHsym.
    std::array<qint16, kHsym> levelBlock{};
    int levelFill = 0;
    bool skipSlot = false;
    double dialMhz = 0.0;
    QString band;
    double passStart = 0.0;    // seconds into its slot when the running pass began

    // A replay of saved slot files (File > Open). While it is on, the live audio is not
    // decoded; each file is fed through ingest() as if its slot had just been heard.
    struct Replay {
        enum class Phase { Idle, Waiting, Decoding };
        Phase phase = Phase::Idle;
        QStringList files;
        int index = 0;             // the file being (or next to be) decoded
        qint64 nameMs = 0;         // its time stamp: the slot's, and the clock's origin
        qint64 realStartMs = 0;    // wall clock when it was fed
        QString current;           // its file name
        int decodes = 0;
        int done = 0;
        QString notes;             // the mode rule of each file, one per line
        bool fileDone = false;     // its last pass ended
        bool active() const { return phase != Phase::Idle; }
    } replay;
    QVector<Ft8SlotRecord> records;
    QSet<QPair<int, QString>> seen;
    qint64 seenSlot = -1;

    // The model's clock: the wall clock, or during a replay the file's time stamp plus the real time
    // since it was fed, so a replayed slot's stage times read like a live one's.
    qint64 clockMs() const
    {
        return replay.phase == Replay::Phase::Decoding ? replay.nameMs + (nowMs() - replay.realStartMs) : nowMs();
    }
    // The slot in progress will not be decoded, for `reason` (kept for the first one given).
    void markSkip(const QString& reason)
    {
        skipSlot = true;
        decoder->dropSlot();
        if (slotIndex < 0 || records.isEmpty() || records.last().slotStartMs != slotStartMs) return;
        Ft8SlotRecord& r = records.last();
        if (r.decoded) { r.decoded = false; r.skipReason = reason; }
    }
    Ft8SlotRecord* recordFor(qint64 startMs)
    {
        for (qsizetype i = records.size() - 1; i >= 0; --i)
            if (records[i].slotStartMs == startMs) return &records[i];
        return nullptr;
    }

    Ft8ToolConfig config = Ft8ToolConfig::load();

    // Saving. One writer thread takes the ALL.TXT lines and the slots' .wav files in order, so
    // a file is never deleted before it is written, and the GUI thread and the decode stages
    // never wait on the disk. A slot's .wav is queued when the slot ends (WSJT-X saves the
    // period's audio and may delete it later); under "Save decoded" it goes when the slot had no
    // decodes, which is known once the last pass has finished (or, failing that, two slots later).
    struct SlotSave {
        QString dir;
        Ft8ToolConfig::Saving::Wav mode = Ft8ToolConfig::Saving::Wav::None;
        int decodes = 0;
        bool audioQueued = false;
        bool decodesDone = false;
    };
    std::map<qint64, SlotSave> saves;   // by slot start
    QThreadPool writer;
    QTimer* cleanupTimer = nullptr;

    explicit Impl(RadioModel& r) : radio(r)
    {
        writer.setMaxThreadCount(1);
        mode = Ft8ModeInfo::fromName(config.decoder.mode);
    }

    void resetSlot()
    {
        resampler.reset();
        spectrogram.history.clear();
        slotIndex = -1;
        kin = 0;
        levelFill = 0;
    }
};

Ft8ReceiveModel::Ft8ReceiveModel(RadioModel& radio, std::unique_ptr<Ft8Decoder> decoder, QObject* parent)
    : QObject(parent), m(std::make_unique<Impl>(radio))
{
    m->decoder = decoder ? std::move(decoder) : std::make_unique<Ft8Jt9Decoder>();
    qRegisterMetaType<Ft8Decode>();
    Impl& d = *m;
    connect(&radio.transmitModel(), &TransmitModel::transmittingChanged, this, &Ft8ReceiveModel::transmittingChanged);
    d.audio = std::make_unique<DecoderAudioModel>(radio, DecoderAudioModel::Consumer::Ft8);
    connect(d.audio.get(), &DecoderAudioModel::pcmReady, this, &Ft8ReceiveModel::onPcm);
    connect(d.audio.get(), &DecoderAudioModel::sourceReset, this, [this] {
        m->resampler.reset();
        m->spectrogram.history.clear();
        m->markSkip(QStringLiteral("gap"));   // the slot in progress has a gap or another source
    });
    connect(d.audio.get(), &DecoderAudioModel::routeStatusChanged, this, [this] {
        qCInfo(lcFt8) << "audio route status" << int(m->audio->routeStatus())
                         << "(0 inactive, 1 shared RX mix, 2 DAX unavailable, 3 DAX/native)";
    });
    connect(d.decoder.get(), &Ft8Decoder::problem, this, &Ft8ReceiveModel::statusChanged);
    connect(d.decoder.get(), &Ft8Decoder::runningChanged, this, &Ft8ReceiveModel::onDecoderRunning);
    connect(d.decoder.get(), &Ft8Decoder::passStarted, this, [this](const Ft8DecoderSlot& slot, int) {
        m->passStart = double(m->clockMs() - slot.startMs) / 1000.0;
        emit decodingChanged(true);
    });
    connect(d.decoder.get(), &Ft8Decoder::decoded, this, &Ft8ReceiveModel::onDecoded);
    connect(d.decoder.get(), &Ft8Decoder::passFinished, this, &Ft8ReceiveModel::onPassFinished);
    connect(d.decoder.get(), &Ft8Decoder::idle, this, &Ft8ReceiveModel::onDecoderIdle);
    d.decoder->setSettings(decoderSettings());
    d.cleanupTimer = new QTimer(this);
    d.cleanupTimer->setInterval(kDayMs);
    connect(d.cleanupTimer, &QTimer::timeout, this, &Ft8ReceiveModel::removeOldFiles);
    connect(&radio, &RadioModel::sliceRemoved, this, [this](int id) {
        if (m->slice && m->slice->sliceId() == id) setSlice(nullptr);
    });

}

Ft8ReceiveModel::~Ft8ReceiveModel()
{
    stop();
    m->audio.reset();
}

bool Ft8ReceiveModel::isRunning() const { return m->running; }
SliceModel* Ft8ReceiveModel::slice() const { return m->slice; }
QString Ft8ReceiveModel::outputDir() const { return m->decoder->workingFolder(); }

Ft8Mode Ft8ReceiveModel::mode() const { return m->mode; }

QVector<double> Ft8ReceiveModel::stageSeconds() const { return m->decoder->passSeconds(m->mode); }

// The decoder's part of the settings.
Ft8DecoderSettings Ft8ReceiveModel::decoderSettings() const
{
    const Ft8ToolConfig& c = m->config;
    Ft8DecoderSettings s;
    s.program = c.decoder.jt9Path;
    s.depth = c.decoder.depth;
    s.enableAp = c.decoder.enableAp;
    s.rxOffsetHz = c.decoder.rxOffsetHz;
    s.lowHz = c.waterfall.startHz;
    s.highHz = c.waterfall.endHz;
    s.myCall = myCall();
    s.myGrid = myGrid();
    s.multithread = c.decoder.multithread;
    return s;
}

const Ft8ToolConfig& Ft8ReceiveModel::config() const { return m->config; }

void Ft8ReceiveModel::setConfig(const Ft8ToolConfig& config)
{
    Impl& d = *m;
    d.config = config;
    d.config.normalize();
    const Ft8Mode mode = Ft8ModeInfo::fromName(d.config.decoder.mode);
    if (mode == d.mode || d.replay.active()) {   // a replay ends in the new mode; its files keep their own
        d.decoder->setSettings(decoderSettings());
        return;
    }
    // A new mode: the slot in progress is dropped and the next one starts clean. jt9 keeps
    // running (WSJT-X does not restart it either: nmode goes in with each decode). A stage
    // already with jt9 finishes under the mode it started in.
    d.markSkip(QStringLiteral("mode change"));
    d.mode = mode;
    d.slotIndex = -1;
    d.kin = 0;
    d.decoder->discard();
    d.skipSlot = true;
    d.decoder->setSettings(decoderSettings());
    for (auto it = d.saves.begin(); it != d.saves.end();)   // as stop() does: the slot in progress is not saved
        it = it->second.audioQueued ? std::next(it) : d.saves.erase(it);
}

QString Ft8ReceiveModel::radioCallsign() const { return m->radio.callsign(); }

QString Ft8ReceiveModel::radioGpsGrid() const { return m->radio.gpsGrid(); }

// WSJT-X's symspec (lib/symspec.f90:63-75) over one block of the slot buffer's int16 values.
void Ft8ReceiveModel::applyRxGain(float* x, int n, int gainDb)
{
    if (gainDb == 0) return;
    const float g = std::pow(10.0f, float(gainDb) / 20.0f);
    for (int i = 0; i < n; ++i) x[i] *= g;
}

void Ft8ReceiveModel::blockLevel(const qint16* x, int n, float* pxDb, float* pxMaxDb)
{
    double sq = 0.0;
    int peak = 0;
    for (int i = 0; i < n; ++i) {
        const int v = std::abs(int(x[i]));
        sq += double(v) * v;
        peak = std::max(peak, v);
    }
    *pxDb = sq > 0.0 && n > 0 ? float(10.0 * std::log10(sq / n)) : 0.0f;
    *pxMaxDb = peak > 0 ? float(20.0 * std::log10(double(peak))) : 0.0f;
}

bool Ft8ReceiveModel::isTransmitting() const { return m->radio.transmitModel().isTransmitting(); }

QString Ft8ReceiveModel::myCall() const { return m->config.station.myCall; }

bool Ft8ReceiveModel::isDecoding() const { return m->decoder->isBusy(); }

QString Ft8ReceiveModel::myGrid() const
{
    QString grid;
    if (m->config.station.autoGrid) grid = m->radio.gpsGrid().trimmed();
    if (grid.isEmpty()) grid = m->config.station.myGrid;
    return grid.left(6).toUpper();
}

QString Ft8ReceiveModel::defaultJt9Path()
{
    return Ft8Jt9Decoder::defaultProgram();
}

Ft8MultithreadSettings Ft8ReceiveModel::effectiveMultithread() const { return m->decoder->effectiveMultithread(); }

QString Ft8ReceiveModel::jt9Path() const
{
    const QString& path = m->config.decoder.jt9Path;
    return path.isEmpty() ? defaultJt9Path() : path;
}

bool Ft8ReceiveModel::start()
{
    m->decoder->setSettings(decoderSettings());
    return m->decoder->start();
}

void Ft8ReceiveModel::stop() { m->decoder->stop(); }

void Ft8ReceiveModel::onDecoderRunning(bool on)
{
    Impl& d = *m;
    if (on == d.running) return;
    if (on) {
        d.resetSlot();
        d.running = true;
        removeOldFiles();                  // at start, then once a day
        d.cleanupTimer->start();
        d.audio->setSlice(d.slice);
        d.audio->setEnabled(d.slice != nullptr);
        emit runningChanged(true);
        // Listening is routine and says nothing; only a missing slice is a problem worth a word.
        if (!d.slice) {
            emit statusChanged(tr("Running, but there is no active slice."));
        }
        return;
    }
    cancelReplay();
    d.running = false;
    if (d.audio) d.audio->setEnabled(false);
    d.resetSlot();
    d.cleanupTimer->stop();
    // Slots whose audio is already queued are settled with the decodes so far; the one in
    // progress is not saved.
    for (auto it = d.saves.begin(); it != d.saves.end();) {
        if (!it->second.audioQueued) { it = d.saves.erase(it); continue; }
        it->second.decodesDone = true;
        const qint64 slotStartMs = (it++)->first;
        resolveSave(slotStartMs);
    }
    qCInfo(lcFt8) << "stopped";
    emit inputLevel(0.0f, 0.0f);   // WSJT-X's setValue(0, 0) when it stops
    emit runningChanged(false);
}

void Ft8ReceiveModel::setSlice(SliceModel* slice)
{
    m->slice = slice;
    m->audio->setSlice(slice);
    m->audio->setEnabled(m->running && slice != nullptr);
}

void Ft8ReceiveModel::onPcm(const DecoderPcmBlock& block)
{
    Impl& d = *m;
    if (!d.running || block.samples.isEmpty()) return;
    if (d.replay.active()) return;   // the radio's audio is not decoded while files are
    if (block.discontinuity) d.markSkip(QStringLiteral("gap"));

    if (!d.resampler)
        d.resampler = std::make_unique<Resampler>(DecoderPcmBlock::kSampleRateHz, kRate, 16384);
    const int n = d.resampler->process(block.samples.constData(), int(block.samples.size()), d.resampled);
    applyRxGain(reinterpret_cast<float*>(d.resampled.data()), n, d.config.decoder.rxGainDb);
    const float* out = reinterpret_cast<const float*>(d.resampled.constData());

    // Slot, lateness and the waterfall's time stamps go by when the audio was heard
    // (block.captureMs); processing time is only for the stage triggers and the slot record.
    const qint64 processed = nowMs();
    const qint64 captureEnd = block.captureMs + qint64(n) * 1000 / kRate;
    // The waterfall sees every sample, decoded slot or not.
    d.spectrogram.feed(out, n, [&](int buffered, const QVector<float>& db) {
        emit spectrumLine(captureEnd - qint64(buffered) * 1000 / kRate, db);
    });
    ingest(out, n, block.captureMs, processed, false);
}

// The receive path after the resampler: slot assembly and the decoder. Live audio and a
// replayed file come through here alike. `captureMs` is when the first sample was heard, the time the
// slot is judged by (a replay passes the file's time stamp, which is never "late"); `processedMs` is
// when it reached us, kept for the slot record (a replay passes its virtual clock).
void Ft8ReceiveModel::ingest(const float* out, int n, qint64 captureMs, qint64 processedMs, bool replayed)
{
    Impl& d = *m;
    const qint64 slotMs = Ft8ModeInfo::slotMs(d.mode);
    const Ft8ModeInfo::FirstAudio heard = Ft8ModeInfo::judgeFirstAudio(captureMs, d.mode);
    const qint64 index = heard.index;
    if (index != d.slotIndex) {
        // The slot that just ended: its audio goes to the writer (a slot with a gap, a late start
        // or a transmission was never entered, or was dropped).
        if (d.slotIndex >= 0) {
            const auto it = d.saves.find(d.slotStartMs);
            if (it != d.saves.end()) {
                if (d.skipSlot || index != d.slotIndex + 1) {
                    d.saves.erase(it);
                } else {
                    it->second.audioQueued = true;
                    // FT4 saves 21 * 3456 samples, FT8 the whole slot.
                    std::vector<qint16> audio(d.slotAudio.begin(),
                                              d.slotAudio.begin() + Ft8ModeInfo::saveSamples(d.mode));
                    queueWrite([dir = it->second.dir, startMs = d.slotStartMs, audio = std::move(audio)] {
                        return Ft8Saver::writeWav(dir, startMs, audio);
                    });
                    resolveSave(d.slotStartMs);
                }
            }
            // A slot whose last pass never finished is settled now, with what it had.
            while (!d.saves.empty() && d.saves.begin()->first <= index * slotMs - 2 * slotMs) {
                const qint64 startMs = d.saves.begin()->first;
                d.saves.begin()->second.decodesDone = true;
                if (!d.saves.begin()->second.audioQueued) d.saves.erase(d.saves.begin());
                else resolveSave(startMs);
            }
        }
        // New slot (WSJT-X's Detector resets kin here too).
        d.slotIndex = index;
        d.slotStartMs = replayed ? d.replay.nameMs : heard.slotStartMs;   // a replay keeps the file's stamp (FT4 :08)
        d.nutc = Ft8ModeInfo::nutc(d.slotStartMs);
        d.kin = 0;
        d.levelFill = 0;
        d.dialMhz = d.slice ? d.slice->frequency() : 0.0;
        d.band = BandSettings::bandForFrequency(d.dialMhz);
        d.decoder->setSettings(decoderSettings());   // the radio's GPS grid may have moved
        if (replayed) { d.seen.clear(); }
        d.decoder->beginSlot({d.slotStartMs, d.mode, d.dialMhz, d.band, replayed});
        const bool late = !replayed && heard.late;
        const bool tx = d.radio.transmitModel().isTransmitting();
        d.skipSlot = late || tx;
        if (d.skipSlot) d.decoder->dropSlot();
        // A replayed slot's audio is not the receive stream's: it is never saved as a .wav.
        if (!d.skipSlot && !replayed && d.config.saving.wav != Ft8ToolConfig::Saving::Wav::None) {
            Impl::SlotSave save;
            save.dir = Ft8Saver::saveDir(d.config.saving);
            save.mode = d.config.saving.wav;
            d.saves[d.slotStartMs] = save;
        }
        Ft8SlotRecord rec;
        rec.slotUtc = d.nutc;
        rec.slotStartMs = d.slotStartMs;
        rec.mode = Ft8ModeInfo::name(d.mode);
        rec.band = d.band;
        rec.dialMhz = d.dialMhz;
        rec.decoded = !d.skipSlot;
        rec.skipReason = tx ? QStringLiteral("transmitting") : late ? QStringLiteral("late") : QString();
        rec.replayed = replayed;
        rec.captureMs = captureMs;
        rec.processedMs = processedMs;
        d.records.append(rec);
        while (d.records.size() > kMaxSlotRecords) d.records.removeFirst();
        if (d.skipSlot) {
            qCInfo(lcFt8).noquote() << slotText(d.nutc) << "not decoded:"
                << (tx ? QStringLiteral("transmitting")
                       : QStringLiteral("first audio %1 ms into the slot").arg(captureMs - d.slotStartMs));
        }
        emit slotStarted(d.nutc, d.band, d.dialMhz, !d.skipSlot);
    }
    if (d.radio.transmitModel().isTransmitting()) d.markSkip(QStringLiteral("transmitting"));

    const int take = std::min(n, Ft8ModeInfo::slotSamples(d.mode) - d.kin);
    for (int i = 0; i < take; ++i) {
        const float v = std::clamp(out[i] * 32767.0f, -32768.0f, 32767.0f);
        d.slotAudio[size_t(d.kin + i)] = qint16(std::lrint(v));
    }
    // The input level meter: one reading per kHsym samples, as symspec makes it.
    for (int i = 0; i < take; ++i) {
        d.levelBlock[size_t(d.levelFill++)] = d.slotAudio[size_t(d.kin + i)];
        if (d.levelFill == kHsym) {
            float px = 0.0f, pxMax = 0.0f;
            blockLevel(d.levelBlock.data(), kHsym, &px, &pxMax);
            d.levelFill = 0;
            emit inputLevel(px, pxMax);
        }
    }
    d.kin += take;
    d.decoder->feed(d.slotAudio.data() + (d.kin - take), take);
}

void Ft8ReceiveModel::onPassFinished(const Ft8DecoderSlot& slot, int pass, int decodes, bool last)
{
    Impl& d = *m;
    const double done = double(d.clockMs() - slot.startMs) / 1000.0;
    const double start = d.passStart;
    const int nutc = Ft8ModeInfo::nutc(slot.startMs);
    qCDebug(lcFt8).noquote() << QStringLiteral("%1 stage %2: %3 decodes, started %4 s, done %5 s")
        .arg(slotText(nutc)).arg(pass).arg(decodes).arg(start, 0, 'f', 2).arg(done, 0, 'f', 2);
    if (Ft8SlotRecord* rec = d.recordFor(slot.startMs)) {
        rec->stages.append({pass, start, done, decodes});
        rec->decodes += decodes;
    }
    if (slot.recorded && d.replay.phase == Impl::Replay::Phase::Decoding) {
        d.replay.decodes += decodes;
        d.replay.fileDone = last;
    }
    emit decodingChanged(false);
    if (last) {   // the slot's decode count is final
        const auto it = d.saves.find(slot.startMs);
        if (it != d.saves.end()) it->second.decodesDone = true;
        resolveSave(slot.startMs);
    }
    emit stageFinished(nutc, pass, decodes, start, done);
    if (last) emit slotDecodesFinal(slot.startMs);
}

// A replayed file's last pass is done: the next file, or the end. Or a live pass that was running when the
// replay was asked for has ended, and the first file can go.
void Ft8ReceiveModel::onDecoderIdle()
{
    Impl& d = *m;
    if (d.replay.phase == Impl::Replay::Phase::Decoding && d.replay.fileDone) {
        ++d.replay.done;
        d.replay.phase = Impl::Replay::Phase::Waiting;
    }
    if (d.replay.phase == Impl::Replay::Phase::Waiting) advanceReplay();
}

void Ft8ReceiveModel::queueWrite(std::function<QString()> job)
{
    m->writer.start([this, job = std::move(job)] {
        const QString why = job();
        if (why.isEmpty()) return;
        qCWarning(lcFt8).noquote() << "saving failed:" << why;
        QMetaObject::invokeMethod(this, [this, why] { emit statusChanged(tr("Saving failed: %1").arg(why)); },
                                  Qt::QueuedConnection);
    });
}

// Once a slot's audio is queued and its decode count is final, the .wav stays or goes.
void Ft8ReceiveModel::resolveSave(qint64 slotStartMs)
{
    const auto it = m->saves.find(slotStartMs);
    if (it == m->saves.end() || !it->second.audioQueued || !it->second.decodesDone) return;
    const Impl::SlotSave save = it->second;
    m->saves.erase(it);
    if (!Ft8Saver::keepWav(save.mode, save.decodes))
        queueWrite([dir = save.dir, slotStartMs] { return Ft8Saver::removeWav(dir, slotStartMs); });
}

void Ft8ReceiveModel::removeOldFiles()
{
    if (!m->config.saving.removeOld) return;
    queueWrite([dir = Ft8Saver::saveDir(m->config.saving)] {
        const int n = Ft8Saver::removeOld(dir, Ft8Saver::kRemoveAfterDays);
        if (n > 0) qCInfo(lcFt8) << "removed" << n << "saved .wav file(s) older than 30 days from" << dir;
        return QString();
    });
}

void Ft8ReceiveModel::saveDecode(const Ft8Decode& decode)
{
    Impl& d = *m;
    const auto it = d.saves.find(decode.slotStartMs);
    if (it != d.saves.end()) ++it->second.decodes;
    const QString name = Ft8Saver::allTxtFileName(d.config.saving.allTxt, decode.slotStartMs);
    if (name.isEmpty()) return;
    queueWrite([dir = Ft8Saver::allTxtDir(d.config.saving), name,
                line = Ft8Saver::allTxtLine(decode.slotStartMs, decode.dialMhz, decode.raw, decode.mode)] {
        return Ft8Saver::appendLine(dir, name, line);
    });
}

void Ft8ReceiveModel::onDecoded(const Ft8DecoderSlot& slot, int pass, const Ft8DecodedMessage& message)
{
    // Passes are serialized. A late pass still belongs to its original slot.
    if (m->seenSlot != slot.startMs) {
        m->seenSlot = slot.startMs;
        m->seen.clear();
    }
    const QPair<int, QString> key{message.hz, message.message};
    if (m->seen.contains(key)) { return; }
    m->seen.insert(key);
    Ft8Decode dec;
    dec.mode = Ft8ModeInfo::name(slot.mode);
    dec.slotUtc = Ft8ModeInfo::nutc(slot.startMs);
    dec.slotStartMs = slot.startMs;
    dec.dialMhz = slot.dialMhz;
    dec.stage = pass;
    dec.arrivalS = double(m->clockMs() - slot.startMs) / 1000.0;
    dec.band = slot.band;
    dec.raw = message.line;
    dec.replayed = slot.recorded;
    dec.snr = message.snr;
    dec.dt = message.dt;
    dec.hz = message.hz;
    dec.message = message.message;
    dec.ap = message.ap;
    emit decoded(dec);
}

// ---- replay -----------------------------------------------------------------

bool Ft8ReceiveModel::isReplaying() const { return m->replay.active(); }

QString Ft8ReceiveModel::replayText() const
{
    const Impl::Replay& r = m->replay;
    if (!r.active()) return QString();
    return tr("Replay %1 (%2 of %3)").arg(r.current.isEmpty() ? tr("starting") : r.current)
        .arg(std::min(r.index + 1, int(r.files.size()))).arg(r.files.size());
}

QVector<Ft8SlotRecord> Ft8ReceiveModel::slotRecords() const { return m->records; }

bool Ft8ReceiveModel::startReplay(const QStringList& files, QString* error)
{
    Impl& d = *m;
    auto refuse = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    if (!d.running) return refuse(tr("FT8 is not running: close and reopen the window to start decoding"));
    if (d.replay.active()) return refuse(tr("a replay is already running"));
    if (files.isEmpty()) return refuse(tr("no files to replay"));
    if (d.radio.transmitModel().isTransmitting()) return refuse(tr("transmitting"));
    for (const QString& f : files) {
        qint64 ms = 0;
        if (!Ft8Replay::parseName(QFileInfo(f).fileName(), &ms))
            return refuse(tr("%1: the name is not yyMMdd_hhmmss.wav").arg(QFileInfo(f).fileName()));
    }
    d.replay = Impl::Replay();
    d.replay.files = files;
    d.replay.phase = Impl::Replay::Phase::Waiting;
    // The slot in progress is dropped (its audio is not saved): live decoding resumes with a clean slot.
    d.markSkip(QStringLiteral("replay"));
    for (auto it = d.saves.begin(); it != d.saves.end();)
        it = it->second.audioQueued ? std::next(it) : d.saves.erase(it);
    d.decoder->discard();
    d.slotIndex = -1;
    d.kin = 0;
    emit replayChanged(true, replayText());
    advanceReplay();
    return true;
}

void Ft8ReceiveModel::cancelReplay()
{
    Impl& d = *m;
    if (!d.replay.active()) return;
    d.decoder->discard();
    finishReplay(tr("canceled"));
}

// Waits for the decoder to be free, then feeds the next file; at the end of the list finishes.
void Ft8ReceiveModel::advanceReplay()
{
    Impl& d = *m;
    while (d.replay.phase == Impl::Replay::Phase::Waiting && !d.decoder->isBusy()) {
        if (d.replay.index >= d.replay.files.size()) {
            finishReplay(QString());
            return;
        }
        const QString path = d.replay.files.at(d.replay.index);
        Ft8ReplayFile file;
        QString why;
        if (!Ft8Replay::load(path, Ft8ModeInfo::fromName(d.config.decoder.mode), &file, &why)) {
            qCWarning(lcFt8).noquote() << "replay:" << why;
            emit statusChanged(tr("Replay: %1").arg(why));
            d.replay.notes += why + QLatin1Char('\n');
            ++d.replay.index;
            continue;
        }
        d.replay.current = file.name;
        d.replay.notes += QStringLiteral("%1: %2\n").arg(file.name, file.modeRule);
        d.replay.nameMs = file.nameMs;
        d.replay.realStartMs = nowMs();
        // The file's own mode, for this file only (the settings are not touched).
        d.mode = file.mode;
        d.slotIndex = -1;
        d.kin = 0;
        d.decoder->discard();
        d.replay.fileDone = false;
        d.replay.phase = Impl::Replay::Phase::Decoding;
        ++d.replay.index;
        emit replayChanged(true, replayText());
        std::vector<float> samples(file.samples.size());
        for (size_t i = 0; i < samples.size(); ++i) samples[i] = float(file.samples[i]) / 32767.0f;
        // The slot's grid: a file stamped :08 (FT4) belongs to the slot that began at :07.5.
        ingest(samples.data(), int(samples.size()), file.nameMs, d.clockMs(), true);
        if (d.skipSlot || !d.decoder->isBusy()) {
            // Nothing was started (the radio is transmitting): this file is done, undecoded.
            qCWarning(lcFt8).noquote() << "replay:" << file.name << "was not decoded";
            d.decoder->discard();
            ++d.replay.done;
            d.replay.phase = Impl::Replay::Phase::Waiting;
        }
    }
}

void Ft8ReceiveModel::finishReplay(const QString& why)
{
    Impl& d = *m;
    const int files = d.replay.done;
    const int decodes = d.replay.decodes;
    const QString notes = d.replay.notes + (why.isEmpty() ? QString() : why);
    d.mode = Ft8ModeInfo::fromName(d.config.decoder.mode);   // as it is set now: it may have changed meanwhile
    d.replay = Impl::Replay();
    // Live audio resumes with a clean slot (as setConfig does for a new mode).
    d.resampler.reset();
    d.spectrogram.history.clear();
    d.slotIndex = -1;
    d.kin = 0;
    d.decoder->discard();
    d.skipSlot = true;
    emit replayChanged(false, QString());
    emit replayFinished(files, decodes, notes.trimmed());
}

} // namespace AetherSDR
