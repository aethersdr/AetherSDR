// Runs a recording through AetherTX's Multiband and CFC, in that order, with
// the app's own stage classes, and writes a WAV at the same rate and length:
//
//   tx_tone_replay in.wav out.wav settings.json
//   tx_tone_replay --defaults
//
// settings.json holds {"multiband": {...}, "cfc": {...}} in the shape of the
// app's settings and TX profiles; what is missing keeps its default. A stage
// runs when its object is there and does not say "enabled": false. --defaults
// prints both objects with every key.
//
// WAV: PCM 16, 24 or 32 bit or float, any rate, the first channel; the output is
// mono 32-bit float. The CFC's delay and that of the conversion to 48 kHz are
// taken out, so the output lines up with the input. Nothing limits the output:
// it can pass full scale. No radio, no audio device, no settings of the app.

#include "core/ClientCfc.h"
#include "core/ClientCfcJson.h"
#include "core/ClientMultiband.h"
#include "core/ClientMultibandJson.h"
#include "core/Resampler.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace AetherSDR;

namespace {

constexpr int kRate = 48000;
constexpr int kBlock = 480;

struct Wav {
    int rate{0};
    std::vector<float> samples;
};

bool readWav(const QString& path, Wav& wav)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray data = file.readAll();
    const auto* p = reinterpret_cast<const uchar*>(data.constData());
    const qsizetype size = data.size();
    if (size < 12 || std::memcmp(p, "RIFF", 4) != 0 || std::memcmp(p + 8, "WAVE", 4) != 0) {
        return false;
    }
    int format = 0;
    int channels = 0;
    int bits = 0;
    for (qsizetype at = 12; at + 8 <= size;) {
        const uchar* chunk = p + at;
        const qsizetype length =
            std::min<qsizetype>(qFromLittleEndian<quint32>(chunk + 4), size - at - 8);
        const uchar* body = chunk + 8;
        if (std::memcmp(chunk, "fmt ", 4) == 0 && length >= 16) {
            format = qFromLittleEndian<quint16>(body);
            channels = qFromLittleEndian<quint16>(body + 2);
            wav.rate = static_cast<int>(qFromLittleEndian<quint32>(body + 4));
            bits = qFromLittleEndian<quint16>(body + 14);
            if (format == 0xFFFE && length >= 26) {
                format = qFromLittleEndian<quint16>(body + 24);
            }
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            const bool pcm = format == 1 && (bits == 16 || bits == 24 || bits == 32);
            if (channels < 1 || wav.rate < 8000 || !(pcm || (format == 3 && bits == 32))) {
                return false;
            }
            const int bytes = bits / 8;
            for (qsizetype i = 0; i + bytes * channels <= length; i += bytes * channels) {
                const uchar* s = body + i;
                if (format == 3) {
                    wav.samples.push_back(qFromLittleEndian<float>(s));
                } else if (bits == 16) {
                    wav.samples.push_back(qFromLittleEndian<qint16>(s) / 32768.0f);
                } else if (bits == 24) {
                    const quint32 word = quint32(s[0]) << 8 | quint32(s[1]) << 16 | quint32(s[2]) << 24;
                    wav.samples.push_back(static_cast<float>(static_cast<qint32>(word) / 2147483648.0));
                } else {
                    wav.samples.push_back(
                        static_cast<float>(qFromLittleEndian<qint32>(s) / 2147483648.0));
                }
            }
            return true;
        }
        at += 8 + length + (length & 1);
    }
    return false;
}

bool writeWav(const QString& path, const Wav& wav)
{
    const quint32 bytes = static_cast<quint32>(wav.samples.size() * 4);
    QByteArray out(44, '\0');
    auto* p = reinterpret_cast<uchar*>(out.data());
    std::memcpy(p, "RIFF", 4);
    qToLittleEndian<quint32>(36 + bytes, p + 4);
    std::memcpy(p + 8, "WAVEfmt ", 8);
    qToLittleEndian<quint32>(16, p + 16);
    qToLittleEndian<quint16>(3, p + 20);
    qToLittleEndian<quint16>(1, p + 22);
    qToLittleEndian<quint32>(static_cast<quint32>(wav.rate), p + 24);
    qToLittleEndian<quint32>(static_cast<quint32>(wav.rate) * 4, p + 28);
    qToLittleEndian<quint16>(4, p + 32);
    qToLittleEndian<quint16>(32, p + 34);
    std::memcpy(p + 36, "data", 4);
    qToLittleEndian<quint32>(bytes, p + 40);
    for (const float sample : wav.samples) {
        uchar le[4];
        qToLittleEndian<float>(sample, le);
        out.append(reinterpret_cast<const char*>(le), 4);
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(out) == out.size();
}

// To another rate, lined up with the input.
std::vector<float> convert(const std::vector<float>& in, int from, int to)
{
    if (from == to) {
        return in;
    }
    Resampler resampler(from, to, 4096);
    QByteArray bytes;
    for (std::size_t at = 0; at < in.size(); at += 4096) {
        bytes += resampler.process(in.data() + at,
                                   static_cast<int>(std::min<std::size_t>(4096, in.size() - at)));
    }
    const auto delay = static_cast<std::size_t>(
        std::lround(static_cast<double>(resampler.groupDelayInputFrames()) * to / from));
    bytes += resampler.drain();
    std::vector<float> out(static_cast<std::size_t>(bytes.size()) / 4);
    std::memcpy(out.data(), bytes.constData(), out.size() * 4);
    out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(std::min(delay, out.size())));
    return out;
}

bool wanted(const QJsonObject& settings, const char* stage)
{
    const QJsonValue v = settings.value(QLatin1String(stage));
    return v.isObject() && v.toObject().value("enabled").toBool(true);
}

}  // namespace

int main(int argc, char** argv)
{
    ClientMultiband multiband;
    ClientCfc cfc;
    if (argc == 2 && std::strcmp(argv[1], "--defaults") == 0) {
        multiband.setEnabled(true);
        cfc.setEnabled(true);
        const QJsonObject both{{"multiband", clientMultibandToJson(multiband)},
                               {"cfc", clientCfcToJson(cfc)}};
        std::fputs(QJsonDocument(both).toJson().constData(), stdout);
        return 0;
    }
    if (argc != 4) {
        std::fputs("usage: tx_tone_replay in.wav out.wav settings.json\n"
                   "       tx_tone_replay --defaults\n", stderr);
        return 2;
    }
    Wav wav;
    if (!readWav(QString::fromLocal8Bit(argv[1]), wav) || wav.samples.empty()) {
        std::fprintf(stderr, "cannot read %s: a WAV of PCM 16, 24 or 32 bit or float\n", argv[1]);
        return 1;
    }
    QFile file(QString::fromLocal8Bit(argv[3]));
    const QJsonDocument doc =
        file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()) : QJsonDocument();
    if (!doc.isObject()) {
        std::fprintf(stderr, "cannot read %s: a JSON object\n", argv[3]);
        return 1;
    }
    const QJsonObject settings = doc.object();
    const bool runMultiband = wanted(settings, "multiband");
    const bool runCfc = wanted(settings, "cfc");
    applyClientMultibandJson(multiband, settings.value("multiband").toObject());
    applyClientCfcJson(cfc, settings.value("cfc").toObject());
    multiband.prepare(kRate);
    cfc.prepare(kRate);

    const std::size_t length = wav.samples.size();
    std::vector<float> audio = convert(wav.samples, wav.rate, kRate);
    const std::size_t delay = runCfc ? static_cast<std::size_t>(cfc.latencyFrames()) : 0;
    audio.resize(audio.size() + delay, 0.0f);
    for (std::size_t at = 0; at < audio.size(); at += kBlock) {
        const int n = static_cast<int>(std::min<std::size_t>(kBlock, audio.size() - at));
        if (runMultiband) {
            multiband.process(audio.data() + at, n, 1);
        }
        if (runCfc) {
            cfc.process(audio.data() + at, n, 1);
        }
    }
    audio.erase(audio.begin(), audio.begin() + static_cast<std::ptrdiff_t>(delay));
    wav.samples = convert(audio, kRate, wav.rate);
    wav.samples.resize(length, 0.0f);
    if (!writeWav(QString::fromLocal8Bit(argv[2]), wav)) {
        std::fprintf(stderr, "cannot write %s\n", argv[2]);
        return 1;
    }
    std::printf("%s: multiband %s, CFC %s, %zu samples at %d Hz\n", argv[2],
                runMultiband ? "on" : "off", runCfc ? "on" : "off", length, wav.rate);
    return 0;
}
