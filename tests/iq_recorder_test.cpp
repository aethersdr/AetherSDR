// IqRecorder (#7707): the SigMF pair on disk says what the radio sent. Socket-free;
// files go to a temporary folder. The packet stamps marked MEASURED are real; every
// other input is CONSTRUCTED and exercises the layout and the arithmetic only.

#include "core/backends/flex/PanadapterStream.h"
#include "core/iq/IqRecorder.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <cstdio>
#include <memory>

using namespace AetherSDR;

namespace {

constexpr int kPacketSamples = 176;
constexpr int kChannel = 2;
constexpr double kCenterHz = 7095000.0;
int failures = 0;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) { ++failures; }
}

// MEASURED: count and radio time (ns) of DAX IQ packets from a FLEX-8400, tcpdump,
// 2026-12-26 20:48:56Z, 48 kHz, 176 samples each.
struct Stamp { int count; qint64 ns; };
constexpr Stamp kMeasured[] = {{1, 1798318136516202616}, {2, 1798318136519869282},
                               {3, 1798318136523535949}, {4, 1798318136527202616}};

// Packet n of the stream: the measured ones, then on at the same spacing.
Stamp stampOf(int n)
{
    return n < 4 ? kMeasured[n] : Stamp{(n + 1) & 15, kMeasured[0].ns + qint64{n} * 11'000'000 / 3};
}

struct Rig {
    std::shared_ptr<std::atomic_bool> lease = std::make_shared<std::atomic_bool>(true);
    IqRecorder recorder;
    IqRecorderStatus status;

    Rig()
    {
        QObject::connect(&recorder, &IqRecorder::statusChanged, &recorder,
            [this](const IqRecorderStatus& s) { status = s; });
    }

    // Sample k of packet n is (n + k / 256, -n), which float32 holds exactly.
    DaxIqFrame packet(int n, int rate = 48000) const
    {
        DaxIqFrame frame;
        frame.channel = kChannel;
        frame.sampleRate = rate;
        frame.active = lease;
        frame.producedNs = PcmFrame::clockNs();
        frame.packetCount = stampOf(n).count;
        frame.radioNs = stampOf(n).ns;
        for (int k = 0; k < kPacketSamples; ++k) {
            frame.samples << static_cast<float>(n) + static_cast<float>(k) / 256.0f << static_cast<float>(-n);
        }
        return frame;
    }
    void feed(int n) { recorder.receive(packet(n)); }
    bool endedWith(const char* words) const
    {
        return status.state == IqRecorderStatus::State::Idle && status.endReason.contains(QLatin1String(words));
    }
};

QByteArray contents(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QJsonObject metadata(const QString& base)
{
    return QJsonDocument::fromJson(contents(base + QStringLiteral(".sigmf-meta"))).object();
}

qint64 number(const QJsonValue& object, const char* key)
{
    return object.toObject().value(QLatin1String(key)).toInteger(-1);
}

// Sample start, samples lost before it, center.
bool captureIs(const QJsonValue& capture, qint64 start, qint64 lost, qint64 centerHz)
{
    return number(capture, "core:sample_start") == start && number(capture, "core:global_index") == start + lost
        && number(capture, "core:frequency") == centerHz;
}

void recordsWhatTheRadioSent(const QString& base)
{
    Rig rig;
    rig.recorder.start(base, kChannel, kCenterHz, QStringLiteral("FLEX-8400"));
    DaxIqFrame other = rig.packet(0);
    other.channel = kChannel + 1;
    rig.recorder.receive(other);
    check(rig.status.state == IqRecorderStatus::State::Waiting, "waits for its own channel's first packet");

    for (int n : {0, 1, 2, 3}) { rig.feed(n); }
    rig.recorder.setCenter(kCenterHz);              // no change: nothing to note
    rig.recorder.setCenter(7100000.0);              // from sample 4 * 176
    rig.feed(4);
    rig.recorder.setTransmitting(true);             // from sample 5 * 176
    rig.feed(5);
    rig.feed(7);                                    // 6 lost
    rig.feed(6);                                    // late: already counted as lost
    rig.recorder.setTransmitting(false);
    rig.feed(7 + 1 + 16);                           // 16 lost: the count alone shows nothing
    rig.feed(24 + 1 + 93);                          // 93 lost
    DaxIqFrame untimed = rig.packet(118 + 1 + 5);   // 5 lost, and no radio time to say so
    untimed.radioNs = -1;
    rig.recorder.receive(untimed);
    rig.recorder.stop();
    check(rig.status.state == IqRecorderStatus::State::Idle && rig.status.endReason.isEmpty()
        && rig.status.gaps == 4 && !rig.status.gapsExact && rig.status.bytes == 10 * kPacketSamples * 8,
        "Stop ends it without a reason and keeps its figures");

    const QByteArray data = contents(base + QStringLiteral(".sigmf-data"));
    bool same = data.size() == 10 * kPacketSamples * 8;
    int at = 0;
    for (int n : {0, 1, 2, 3, 4, 5, 7, 24, 118, 124}) {
        for (float value : rig.packet(n).samples) {
            same = same && qFromLittleEndian<float>(data.constData() + at) == value;
            at += 4;
        }
    }
    check(same, "the data file holds the packets' samples, unscaled, without the late one");

    const QJsonObject meta = metadata(base);
    const QJsonObject global = meta.value(QStringLiteral("global")).toObject();
    check(global.value(QStringLiteral("core:datatype")) == QStringLiteral("cf32_le")
        && number(global, "core:sample_rate") == 48000 && number(global, "aethersdr:full_scale") == 32768
        && global.value(QStringLiteral("core:hw")) == QStringLiteral("FLEX-8400"),
        "global: sample format, rate, scale and radio model");

    constexpr qint64 p = kPacketSamples;
    const QJsonArray captures = meta.value(QStringLiteral("captures")).toArray();
    check(captures.size() == 6 && captureIs(captures[0], 0, 0, 7095000)
        && captureIs(captures[1], 4 * p, 0, 7100000)
        && captureIs(captures[2], 6 * p, 1 * p, 7100000)
        && captureIs(captures[3], 7 * p, 17 * p, 7100000)
        && captureIs(captures[4], 8 * p, 110 * p, 7100000)
        && captureIs(captures[5], 9 * p, 115 * p, 7100000),
        "captures: the retune and every gap, at the right sample and with the right length");
    bool marked = true;
    for (int i = 0; i < captures.size(); ++i) {
        marked = marked && captures[i].toObject().contains(QStringLiteral("aethersdr:gap_minimum")) == (i == 5);
    }
    check(marked, "only the gap without a radio time is marked as a minimum");
    const auto timeOf = [&](int i) {
        return QDateTime::fromString(captures[i].toObject().value(QStringLiteral("core:datetime")).toString(),
            Qt::ISODateWithMs);
    };
    // (8 + 110) packets of 176 samples at 48 kHz = 432.67 ms
    check(timeOf(0).isValid() && timeOf(0).msecsTo(timeOf(4)) == 432, "a capture's time counts the lost samples");

    const QJsonArray annotations = meta.value(QStringLiteral("annotations")).toArray();
    check(annotations.size() == 1 && number(annotations[0], "core:sample_start") == 5 * p
        && number(annotations[0], "core:sample_count") == 2 * p, "one TX annotation, from key down to key up");
}

// The S-meter's average belongs to one band inside the recording, or there is none.
void keepsALevelReference(const QTemporaryDir& dir)
{
    const auto record = [&](const char* name, auto&& readings) {
        const QString base = dir.filePath(QLatin1String(name));
        Rig rig;
        rig.recorder.start(base, kChannel, kCenterHz, {});
        rig.feed(0);
        readings(rig.recorder);
        rig.feed(1);
        rig.recorder.stop();
        return metadata(base).value(QStringLiteral("global")).toObject();
    };
    const QJsonObject kept = record("level", [](IqRecorder& recorder) {
        recorder.addLevelReading(-20.0, 7125000.0, 7128000.0);  // not in this 48 kHz recording
        recorder.addLevelReading(-80.0, 7094150.0, 7097000.0);
        recorder.addLevelReading(-90.0, 7094150.0, 7097000.0);
        recorder.setTransmitting(true);
        recorder.addLevelReading(10.0, 7094150.0, 7097000.0);
        recorder.setTransmitting(false);
    });
    check(kept.value(QStringLiteral("aethersdr:level_ref_dbm")).toDouble() == -82.6     // the mean of the powers
        && kept.value(QStringLiteral("aethersdr:level_ref_band_hz")).toArray() == QJsonArray{7094150, 7097000}
        && number(kept, "aethersdr:level_ref_readings") == 2,
        "level: the power average of the readings that count, with their band");
    const QJsonObject moved = record("moved", [](IqRecorder& recorder) {
        recorder.addLevelReading(-80.0, 7094150.0, 7097000.0);
        recorder.addLevelReading(-80.0, 7090150.0, 7093000.0);
        recorder.addLevelReading(-80.0, 7094150.0, 7097000.0);
    });
    const QJsonObject dropped = record("dropped", [](IqRecorder& recorder) {
        recorder.addLevelReading(-80.0, 7094150.0, 7097000.0);
        recorder.dropLevelReference();
        recorder.addLevelReading(-88.0, 7094150.0, 7097000.0);
    });
    check(!moved.isEmpty() && !moved.contains(QStringLiteral("aethersdr:level_ref_dbm"))
        && !dropped.isEmpty() && !dropped.contains(QStringLiteral("aethersdr:level_ref_dbm")),
        "level: a passband that moved or a dropped reference leaves none");
}

void endsWithItsStream(const QTemporaryDir& dir)
{
    const auto record = [&](Rig& rig, const char* name) {
        rig.recorder.start(dir.filePath(QLatin1String(name)), kChannel, kCenterHz, {});
        rig.feed(0);
        rig.feed(1);
    };
    {
        Rig rig;
        record(rig, "rate");
        rig.recorder.receive(rig.packet(2, 96000));
        check(rig.endedWith("48 to 96 kHz") && rig.status.bytes == 2 * kPacketSamples * 8,
            "a new rate ends the recording and is not written into it");
    }
    {
        Rig rig;
        record(rig, "restarted");
        rig.lease = std::make_shared<std::atomic_bool>(true);
        rig.feed(2);
        check(rig.endedWith("restarted") && rig.status.bytes == 2 * kPacketSamples * 8,
            "a restarted stream ends the recording and is not written into it");
    }
    {
        Rig rig;
        record(rig, "revoked");
        rig.lease->store(false);
        check(QTest::qWaitFor([&] { return rig.endedWith("stream ended"); }, 5000),
            "a stream that is gone ends the recording without another packet");
    }
    {
        Rig rig;
        record(rig, "told");
        rig.recorder.endStream(QStringLiteral("turned off"));
        check(rig.endedWith("turned off"), "the reason given for the end is kept");
    }
}

void neverOverwrites(const QTemporaryDir& dir)
{
    for (const char* suffix : {".sigmf-data", ".sigmf-meta"}) {
        const QString base = dir.filePath(QStringLiteral("taken") + QLatin1String(suffix + 7));
        QFile existing(base + QLatin1String(suffix));
        const bool made = existing.open(QIODevice::WriteOnly) && existing.write("mine") == 4;
        existing.close();
        Rig rig;
        rig.recorder.start(base, kChannel, kCenterHz, {});
        rig.feed(0);
        check(made && rig.endedWith("already exists") && rig.status.dataPath.isEmpty()
            && contents(base + QLatin1String(suffix)) == "mine"
            && QFile::exists(base + QStringLiteral(".sigmf-data")) != QFile::exists(base + QStringLiteral(".sigmf-meta")),
            "an existing file is left as it is and no other is made");
    }
}

// More packets than the subscription's queue holds, while the recorder cannot run.
void slowDiskLeavesAGap(const QString& base)
{
    PanadapterStream stream;
    Rig rig;
    static_cast<DaxReceive&>(stream).subscribeIq(&rig.recorder,
        [&](const DaxIqFrame& frame) { rig.recorder.receive(frame); });
    rig.recorder.start(base, kChannel, kCenterHz, {});
    const auto kept = [&] { return QFile(base + QStringLiteral(".sigmf-data")).size() / (kPacketSamples * 8); };
    constexpr int kSent = 5000;
    int n = 0;
    for (; n < 10; ++n) { emit stream.iqDataReady(rig.packet(n)); }
    const bool started = QTest::qWaitFor([&] { return kept() == 10; });
    for (; n < kSent; ++n) { emit stream.iqDataReady(rig.packet(n)); }
    for (qint64 last = -1; last != kept();) {
        last = kept();
        QTest::qWait(50);
    }
    rig.recorder.stop();
    const QJsonArray captures = metadata(base).value(QStringLiteral("captures")).toArray();
    const QJsonValue end = captures.last();
    const qint64 lost = (number(end, "core:global_index") - number(end, "core:sample_start")) / kPacketSamples;
    check(started && captures.size() == 2 && number(end, "core:sample_start") == 10 * kPacketSamples
        && rig.status.gapsExact && lost >= kSent - 10 - 4096 && kept() + lost == kSent,
        "packets a slow disk makes the queue drop are one gap of their exact length");
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    if (!dir.isValid()) {
        std::printf("no temporary folder\n");
        return 1;
    }
    recordsWhatTheRadioSent(dir.filePath(QStringLiteral("new folder/one")));
    keepsALevelReference(dir);
    endsWithItsStream(dir);
    neverOverwrites(dir);
    slowDiskLeavesAGap(dir.filePath(QStringLiteral("slow")));
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
