// rtty_replay — replay a recording through the RTTY pane's receive decoder offline.
//
//   rtty_replay [options] <in.wav | in.f32>
//     --backend <key>  receive decoder (default: the pane's default; --list names them)
//     --mark <hz>      Mark tone in audio (default 2125)
//     --shift <hz>     space = Mark + Shift in RTTY-mode audio (default 170)
//     --baud <baud>    default 45.45
//     --rev            REV: read the space tone as mark
//     --option k=v     a setting of the selected backend (repeatable), e.g. afc=false
//     --out <file>     the decoded text, exactly as emitted
//     --scores <file>  one line per text delivery: confidence, then the text (C-escaped)
//     --list           print the available backends and exit
//
// Input: WAV (PCM16 or float32, mono or stereo, 24 or 48 kHz) or raw .f32 (mono float32,
// 24 kHz). Audio goes through the production chain (PcmProducer → DecoderPcmAdapter →
// RttyRxModel), paced by the decoder's own readings (one per 0.5 s decoded), so it never
// overruns the decoder's 4 s input buffer. Prints the text, the statistics the pane shows,
// and the input resets seen (3 = start, first block and stop; more = audio was lost).

#include "core/DecoderPcmAdapter.h"
#include "models/RttyRxModel.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QStringList>
#include <QThread>
#include <QVariantMap>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <optional>
#include <vector>

using namespace AetherSDR;

namespace {

struct Audio {
    std::vector<float> samples;   // interleaved
    int rate = 0;
    int channels = 0;
};

quint16 le16(const char* p) { return quint16(quint8(p[0]) | (quint8(p[1]) << 8)); }
quint32 le32(const char* p) { return quint32(le16(p)) | (quint32(le16(p + 2)) << 16); }

bool readWav(const QByteArray& d, Audio& a, QString& error)
{
    if (d.size() < 12 || std::memcmp(d.constData(), "RIFF", 4) != 0
        || std::memcmp(d.constData() + 8, "WAVE", 4) != 0) {
        error = "not a RIFF/WAVE file";
        return false;
    }
    int format = 0, bits = 0;
    qsizetype pos = 12;
    while (pos + 8 <= d.size()) {
        const char* chunk = d.constData() + pos;
        const qsizetype size = le32(chunk + 4);
        const char* body = chunk + 8;
        if (pos + 8 + size > d.size()) { error = "truncated chunk"; return false; }
        if (std::memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
            format = le16(body);
            a.channels = le16(body + 2);
            a.rate = int(le32(body + 4));
            bits = le16(body + 14);
            if (format == 0xFFFE && size >= 26) { format = le16(body + 24); }   // extensible: subformat
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            if (format == 1 && bits == 16) {
                a.samples.resize(size_t(size / 2));
                for (size_t i = 0; i < a.samples.size(); ++i) {
                    a.samples[i] = float(qint16(le16(body + 2 * i))) / 32768.0f;
                }
            } else if (format == 3 && bits == 32) {
                a.samples.resize(size_t(size / 4));
                std::memcpy(a.samples.data(), body, a.samples.size() * 4);
            } else {
                error = QString("unsupported WAV format %1 / %2 bits").arg(format).arg(bits);
                return false;
            }
            return true;
        }
        pos += 8 + size + (size & 1);
    }
    error = "no data chunk";
    return false;
}

bool readAudio(const QString& path, Audio& a, QString& error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) { error = f.errorString(); return false; }
    const QByteArray d = f.readAll();
    if (path.endsWith(".f32", Qt::CaseInsensitive)) {
        a.rate = 24000;
        a.channels = 1;
        a.samples.resize(size_t(d.size() / 4));
        std::memcpy(a.samples.data(), d.constData(), a.samples.size() * 4);
        return true;
    }
    return readWav(d, a, error);
}

bool pumpUntil(const std::function<bool()>& done, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > timeoutMs) { return false; }
        // All events, not only queued calls: a decoder that loads a model first runs on timers.
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        QThread::msleep(1);
    }
    return true;
}

void pumpFor(int ms)
{
    pumpUntil([] { return false; }, ms);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
}

QByteArray escaped(const QString& text)
{
    QByteArray out;
    for (const char c : text.toUtf8()) {
        if (c == '\n') { out += "\\n"; }
        else if (c == '\r') { out += "\\r"; }
        else if (c == '\\') { out += "\\\\"; }
        else { out += c; }
    }
    return out;
}

int usage()
{
    std::fprintf(stderr, "usage: rtty_replay [--backend k] [--mark hz] [--shift hz] [--baud b] [--rev] [--option k=v]\n"
                         "                   [--out file] [--scores file] [--list] <in.wav|in.f32>\n");
    return 2;
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments().mid(1);
    QString backend, input, outPath, scoresPath;
    QVariantMap options;
    int mark = 2125, shift = 170;
    float baud = 45.45f;
    bool rev = false;
    for (int i = 0; i < args.size(); ++i) {
        const QString& a = args[i];
        auto next = [&]() -> QString { return i + 1 < args.size() ? args[++i] : QString(); };
        if (a == "--list") {
            for (const QString& key : RttyRxModel::availableBackends()) { std::printf("%s\n", qPrintable(key)); }
            return 0;
        }
        if (a == "--backend") { backend = next(); }
        else if (a == "--mark") { mark = next().toInt(); }
        else if (a == "--shift") { shift = next().toInt(); }
        else if (a == "--baud") { baud = next().toFloat(); }
        else if (a == "--rev") { rev = true; }
        else if (a == "--option") {
            const QString kv = next();
            const qsizetype eq = kv.indexOf('=');
            if (eq <= 0) { return usage(); }
            options.insert(kv.left(eq), kv.mid(eq + 1));
        }
        else if (a == "--out") { outPath = next(); }
        else if (a == "--scores") { scoresPath = next(); }
        else if (a.startsWith("--") || !input.isEmpty()) { return usage(); }
        else { input = a; }
    }
    if (input.isEmpty()) { return usage(); }

    Audio audio;
    QString error;
    if (!readAudio(input, audio, error)) {
        std::fprintf(stderr, "%s: %s\n", qPrintable(input), qPrintable(error));
        return 1;
    }
    if ((audio.rate != 24000 && audio.rate != 48000) || (audio.channels != 1 && audio.channels != 2)) {
        std::fprintf(stderr, "%s: %d Hz, %d channels; needs 24 or 48 kHz, mono or stereo\n",
                     qPrintable(input), audio.rate, audio.channels);
        return 1;
    }

    RttyRxModel model;
    if (!backend.isEmpty() && !model.selectBackend(backend)) {
        std::fprintf(stderr, "backend '%s' not available (--list)\n", qPrintable(backend));
        return 2;
    }
    if (!options.isEmpty()) { model.setBackendOptions(model.backendKey(), options); }
    QString decoded;
    QByteArray scores;
    std::vector<float> snrs;
    long readings = 0, resets = 0, lockedN = 0;
    QObject::connect(&model, &RttyRxModel::textDecoded, &app, [&](const QString& text, float conf) {
        decoded += text;
        scores += QByteArray::number(conf, 'f', 4) + '\t' + escaped(text) + '\n';
    });
    QObject::connect(&model, &RttyRxModel::statsUpdated, &app, [&](float, float snrDb, bool locked) {
        ++readings;
        snrs.push_back(snrDb);
        if (locked) { ++lockedN; }
    });
    QObject::connect(&model, &RttyRxModel::statsReset, &app, [&] { ++resets; });
    model.setMarkFreqHz(mark);
    model.setShiftHz(shift);
    model.setBaudRate(baud);
    model.setReversePolarity(rev);

    DecoderPcmAdapter adapter;
    adapter.selectRoute(DecoderPcmAdapter::RouteLane::NativeSlice, 7);
    PcmProducer producer;
    producer.start(PcmPurpose::Slice, 7,
                   {audio.rate, audio.channels == 1 ? PcmLayout::Mono : PcmLayout::Stereo});
    model.start();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    // DeepRTTY: wait for its model. While another run holds the model folder the request is
    // refused at once: ask again for about a minute. A failed download is tried once more.
    const bool late = !model.delayNote().isEmpty();
    if (late) {
        int downloads = 0;
        for (int tries = 0; ; ++tries) {
            if (model.preparing()) { ++downloads; }
            pumpUntil([&] { return !model.preparing(); }, 60000);
            if (!model.canRetry() || downloads == 2 || tries == 240) { break; }
            pumpFor(250);
            model.retry();
        }
        if (model.preparing() || model.canRetry()) {
            std::fprintf(stderr, "%s: %s\n", qPrintable(model.status()), qPrintable(model.detail()));
            return 3;
        }
        // Its text comes seconds late: silence after the recording brings out the last of it.
        const int seconds = 5 + options.value(QStringLiteral("interval"), 1).toInt();
        audio.samples.resize(audio.samples.size() + size_t(seconds * audio.rate * audio.channels), 0.0f);
    }

    // Each reset also sends a neutral reading; the rest come one per 0.5 s decoded.
    const size_t frames = audio.samples.size() / size_t(audio.channels);
    const size_t halfSecond = size_t(audio.rate / 2);
    auto decodedHalves = [&] { return readings - resets; };
    constexpr size_t kBlock = 1000;
    for (size_t off = 0; off < frames; off += kBlock) {
        const long fedHalves = long(off / halfSecond);
        if (!pumpUntil([&] { return fedHalves - decodedHalves() <= 4; }, 10000)) {
            std::fprintf(stderr, "decoder stalled at %.1f s\n", double(off) / audio.rate);
            return 3;
        }
        const size_t len = std::min(kBlock, frames - off);
        const QVector<float> v(audio.samples.begin() + qsizetype(off * audio.channels),
                               audio.samples.begin() + qsizetype((off + len) * audio.channels));
        const std::optional<PcmFrame> frame = producer.produce(v);
        const std::optional<DecoderPcmBlock> block = frame ? adapter.accept(*frame) : std::nullopt;
        if (!block) {
            std::fprintf(stderr, "block at %.1f s not accepted\n", double(off) / audio.rate);
            return 3;
        }
        model.feedPcmBlock(*block);
    }
    // A decoder's own delay (fldigi: resampler, filter passes, a part block) may hold back up to
    // 1 s of readings; the drain below lets it finish.
    const long allHalves = long(frames / halfSecond);
    if (!pumpUntil([&] { return decodedHalves() >= allHalves - 2; }, 10000)) {
        std::fprintf(stderr, "decoder did not finish (%ld of %ld readings)\n", decodedHalves(), allHalves);
        return 3;
    }
    pumpFor(1500);
    model.stop();
    pumpFor(50);
    if (resets > 3) {
        std::fprintf(stderr, "warning: %ld input resets (3 expected): audio was lost\n", resets);
    }

    if (!outPath.isEmpty()) {
        QFile f(outPath);
        if (!f.open(QIODevice::WriteOnly)) { std::fprintf(stderr, "%s: cannot write\n", qPrintable(outPath)); return 1; }
        f.write(decoded.toUtf8());
    }
    if (!scoresPath.isEmpty()) {
        QFile f(scoresPath);
        if (!f.open(QIODevice::WriteOnly)) { std::fprintf(stderr, "%s: cannot write\n", qPrintable(scoresPath)); return 1; }
        f.write(scores);
    }
    std::sort(snrs.begin(), snrs.end());
    auto pct = [&](double p) { return snrs.empty() ? 0.0f : snrs[size_t(p * double(snrs.size() - 1))]; };
    std::printf("=== %s  backend=%s mark=%d shift=%d baud=%.2f rev=%d  %.1f s\n", qPrintable(input),
                qPrintable(model.backendKey()), mark, shift, double(baud), rev ? 1 : 0,
                double(frames) / audio.rate);
    std::printf("stats: n=%ld  snrDb p10 %.1f  median %.1f  p90 %.1f  locked %.0f %%  resets %ld\n",
                readings, double(pct(0.1)), double(pct(0.5)), double(pct(0.9)),
                readings ? 100.0 * double(lockedN) / double(readings) : 0.0, resets);
    std::printf("text (%lld chars): %s\n", static_cast<long long>(decoded.size()), decoded.toUtf8().constData());
    return 0;
}
