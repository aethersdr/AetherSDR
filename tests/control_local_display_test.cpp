#include "core/control/LocalDisplay.h"
#include "core/control/DisplayMapping.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdio>
#include <limits>
#include <vector>

using namespace AetherSDR::control::display;

namespace {
constexpr qint64 kSecond = 1'000'000'000;
bool check(bool ok, const char* message)
{
    std::fprintf(stderr, "[%s] %s\n", ok ? "PASS" : "FAIL", message);
    return ok;
}

bool timing()
{
    for (int source = 1; source <= 60; ++source) {
        for (int target = 1; target <= 60; ++target) {
            Rate rate;
            int delivered = 0;
            for (int i = 0; i < source * 60; ++i) {
                if (rate.due(i * kSecond / source, target)) { ++delivered; }
            }
            if (delivered != 60 * std::min(source, target)) { return false; }
        }
    }
    Rate rate;
    return rate.due(0, 20) && !rate.due(1, 20) && rate.due(8 * kSecond, 20)
        && !rate.due(8 * kSecond + 1, 20) && !rate.due(0, 20);
}

bool boundaries(const QString& endpoint)
{
    for (int width : {1, 65524, 65525, 65535}) {
        Writer writer;
        Reader reader;
        if (!writer.create(endpoint, {{width, 60}, {width, 30}}) || writer.activate()) { return false; }
        const QJsonObject descriptor = writer.descriptor();
        for (const char* field : {"nonce", "binding", "bytes", "spectrumBins", "version", "cursorBytes"}) {
            QJsonObject bad = descriptor;
            bad.remove(QLatin1String(field));
            if (reader.attach(bad)) { return false; }
        }
        Reader duplicate;
        if (!reader.attach(descriptor) || duplicate.attach(descriptor)
            || !writer.activate() || writer.activate()) { return false; }

        std::vector<float> bins(width, -107.25f);
        Frame f;
        f.samples = bins;
        f.geometry = 7;
        f.boundsKnown = true;
        f.lowMhz = -0.125;
        f.highMhz = 0.375;
        f.timecode = 0xffffffffU;
        f.black = 0;
        f.coherent = true;
        f.scaleGeneration = 123;
        f.minDbm = -140;
        f.maxDbm = -30;
        if (!writer.publish(Plane::Spectrum, f, 0) || !writer.publish(Plane::Waterfall, f, 0)) {
            return false;
        }
        auto held = reader.read(Plane::Spectrum);
        auto row = reader.read(Plane::Waterfall);
        if (!held || !row || !held->current() || row->frame().timecode != f.timecode
            || !row->frame().coherent || row->frame().black != f.black
            || row->frame().lowMhz != f.lowMhz || row->frame().highMhz != f.highMhz
            || held->frame().scaleGeneration != 123 || held->frame().minDbm != -140
            || held->frame().geometry != 7 || held->frame().samples.size() != bins.size()) {
            return false;
        }
        row.reset();
        if (reader.read(Plane::Waterfall)) { return false; }
        f.timecode = 0;
        if (!writer.publish(Plane::Waterfall, f, kSecond)
            || !reader.read(Plane::Waterfall)) { return false; }
        for (int i = 1; i < 50; ++i) {
            bins.front() = float(i);
            if (!writer.publish(Plane::Spectrum, f, i * kSecond)
                || reader.read(Plane::Spectrum) || held->frame().samples.front() != -107.25f) {
                return false;
            }
        }
        writer.invalidate();
        if (held->current()) { return false; }
        held.reset();
        if (reader.read(Plane::Spectrum)) { return false; }
        bins.front() = std::numeric_limits<float>::infinity();
        if (writer.publish(Plane::Spectrum, f, 50 * kSecond)) { return false; }
        bins.front() = 5;
        // A rejected sample must leave the same tick available for a valid frame.
        if (!writer.publish(Plane::Spectrum, f, 50 * kSecond)) { return false; }
        auto fresh = reader.read(Plane::Spectrum);
        if (!fresh || fresh->frame().sequence != 51 || fresh->frame().source != 52) { return false; }
        bins.push_back(0);
        f.samples = bins;
        if (writer.publish(Plane::Spectrum, f, 52 * kSecond)
            || fresh->current() || reader.state() != State::Oversize) { return false; }
        reader.detach();
        if (fresh->current() || fresh->frame().samples.front() != 5) { return false; }
    }
    return !Limits{{65536, 1}, {}}.valid() && !Limits{{}, {}}.valid()
        && !Limits{{0, 1}, {}}.valid() && !Limits{{2, 61}, {}}.valid();
}

bool layout(const QString& endpoint)
{
    if (MappingPolicy::windowsName("fixture") != "Local\\fixture"
        || MappingPolicy::windowsDacl(L"S-1-5-21-123") != L"D:P(A;;GA;;;S-1-5-21-123)"
        || !MappingPolicy::acceptsPosix(42, 42, 0600, 4096, 4096)
        || MappingPolicy::acceptsPosix(43, 42, 0600, 4096, 4096)
        || MappingPolicy::acceptsPosix(42, 42, 0640, 4096, 4096)
        || MappingPolicy::acceptsPosix(42, 42, 0602, 4096, 4096)
        || MappingPolicy::acceptsPosix(42, 42, 0600, 4095, 4096)
        || MappingPolicy::acceptsPosix(42, 42, 0600, 4097, 4096)) { return false; }
    const Limits limits{{2, 60}, {}};
    Writer writer;
    if (!writer.create(endpoint, limits)) { return false; }
    const auto d = writer.descriptor();
    const QString suffix = d.value("binding").toString().left(24);
    Mapping payload;
    Mapping cursor;
    const quint64 bytes = limits.bytes() - Mapping::rounded(256);
    if (!payload.map("add" + suffix, bytes, false)
        || !cursor.map("adc" + suffix, Mapping::rounded(256), true)) { return false; }
    const auto bytesAt = [&](int offset, int count) {
        return QByteArray(payload.data() + offset, count).toHex();
    };
    if (bytesAt(0, 8) != "4144535001000000" || bytesAt(40, 16) != "02000000000000003c00000000000000") {
        return false;
    }
    Reader reader;
    cursor.data()[4] = 2;
    if (reader.attach(d)) { return false; }
    cursor.data()[4] = 1;
    if (!reader.attach(d) || !writer.activate()) { return false; }
    const float samples[] = {-1.0f, .5f};
    Frame frame;
    frame.samples = samples;
    frame.level = Level::Relative;
    frame.black = 0;
    if (!writer.publish(Plane::Spectrum, frame, 0)
        || bytesAt(128, 16) != "01000000000000000100000000000000"
        || bytesAt(208, 12) != "020000000200000004000000"
        || bytesAt(256, 8) != "000080bf0000003f") { return false; }
    auto view = reader.read(Plane::Spectrum);
    if (!view || reader.stale(Plane::Spectrum, 6000) || !reader.stale(Plane::Waterfall, 6000)) {
        return false;
    }
    writer.invalidate();
    if (view->current()) { return false; }
    view.reset();
    CursorWord(*reinterpret_cast<quint64*>(cursor.data() + 136)).store(4);
    return !writer.publish(Plane::Spectrum, frame, kSecond) && reader.state() == State::Retired;
}

bool pendingCrash(const QString& endpoint)
{
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(), {"--abandon", endpoint});
    if (!child.waitForFinished(10000) || child.exitCode() != 0) { return false; }
    const auto d = QJsonDocument::fromJson(child.readAllStandardOutput()).object();
    if (d.isEmpty()) { return false; }
    Mapping::recover(endpoint);
    Reader reader;
    return !reader.attach(d) && QDir(QFileInfo(endpoint).absolutePath())
        .entryList({"fixture.pending-*"}, QDir::Files).isEmpty();
}

bool consume(bool soak)
{
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly)) { return false; }
    const QJsonObject d = QJsonDocument::fromJson(input.readLine(4096)).object();
    Reader r;
    if (!r.attach(d)) { return false; }
    std::puts("attached");
    std::fflush(stdout);
    unsigned seen[2]{};
    quint64 last[2]{};
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 1900000 && r.state() != State::Retired) {
        for (Plane p : {Plane::Spectrum, Plane::Waterfall}) {
            auto view = r.read(p);
            if (!view) { continue; }
            const Frame& f = view->frame();
            const unsigned index = unsigned(p);
            if (f.sequence <= last[index] || f.samples.size() != 2048
                || f.timecode != (f.sequence - 1) * (index + 1)) { return false; }
            last[index] = f.sequence;
            for (size_t i = 0; i < f.samples.size(); ++i) {
                if (f.samples[i] != float(f.timecode + i + index)) { return false; }
            }
            ++seen[index];
            if (!soak && last[0] % 30 == 0 && last[1] * 2 == last[0]) {
                std::puts("caught up");
                std::fflush(stdout);
            }
        }
        QThread::msleep(1);
    }
    std::printf("%u %u\n", seen[0], seen[1]);
    return r.state() == State::Retired && seen[0] && seen[1];
}

bool crossProcess(const QString& endpoint, bool soak)
{
    const int seconds = soak ? 1800 : 2;
    Writer writer;
    if (!writer.create(endpoint, {{2048, 30}, {2048, 15}})) { return false; }
    QProcess reader;
    QStringList arguments{"--reader"};
    if (soak) { arguments.append("--soak"); }
    reader.start(QCoreApplication::applicationFilePath(), arguments);
    if (!reader.waitForStarted(5000)) { return false; }
    reader.write(QJsonDocument(writer.descriptor()).toJson(QJsonDocument::Compact) + '\n');
    reader.closeWriteChannel();
    if (!reader.waitForReadyRead(5000) || reader.readLine().trimmed() != "attached"
        || !writer.activate()) { return false; }
    QElapsedTimer clock;
    clock.start();
    std::array<float, 2048> bins;
    for (int i = 0; i < seconds * 30; ++i) {
        const qint64 t = i * kSecond / 30;
        const qint64 wait = t - clock.nsecsElapsed();
        if (soak && wait > 0) { QThread::usleep(static_cast<unsigned long>(wait / 1000)); }
        for (Plane p : {Plane::Spectrum, Plane::Waterfall}) {
            if (p == Plane::Waterfall && (i % 2)) { continue; }
            Frame frame;
            frame.timecode = quint32(i);
            for (size_t j = 0; j < bins.size(); ++j) { bins[j] = float(i + j + unsigned(p)); }
            frame.samples = bins;
            if (!writer.publish(p, frame, t)) { return false; }
        }
        // Two bursts exercise slot reuse without depending on scheduler throughput.
        if (!soak && (i + 1) % 30 == 0
            && (!reader.waitForReadyRead(5000) || reader.readLine().trimmed() != "caught up")) {
            return false;
        }
    }
    if (soak) { QThread::msleep(40); }
    writer.retire();
    if (!reader.waitForFinished(5000) || reader.exitCode() != 0) { return false; }
    const QList<QByteArray> counts = reader.readAllStandardOutput().simplified().split(' ');
    if (counts.size() != 2) { return false; }
    std::fprintf(stderr, "Received %d/%d spectra and %d/%d rows\n", counts[0].toInt(), seconds * 30,
                 counts[1].toInt(), seconds * 15);
    if (!soak) { return counts[0].toInt() >= 2 && counts[1].toInt() >= 2; }
    return counts[0].toInt() >= seconds * 30 * .95 && counts[1].toInt() >= seconds * 15 * .95;
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const bool soak = app.arguments().contains("--soak");
    if (app.arguments().contains("--reader")) { return consume(soak) ? 0 : 1; }
    if (app.arguments().size() == 3 && app.arguments()[1] == "--abandon") {
        Writer pending;
        if (!pending.create(app.arguments()[2], {{1, 1}, {}})) { return 1; }
        std::puts(QJsonDocument(pending.descriptor()).toJson(QJsonDocument::Compact).constData());
        std::fflush(stdout);
        std::_Exit(0); // simulate loss before ready, skipping the writer destructor
    }
    QTemporaryDir temp;
    if (!temp.isValid()) { return 1; }
    if (!Mapping::supported()) { return 77; }
    const QString endpoint = temp.filePath("fixture");
    return check(timing(), "fractional pacing and no replay after a stall")
        && check(layout(endpoint), "mapping access policy, golden layout, cursor validation and freshness")
        && check(pendingCrash(endpoint), "recover only this endpoint's abandoned pending mappings")
        && check(boundaries(endpoint), "exclusive mapping, pinning, geometry and sample bounds")
        && check(crossProcess(endpoint, soak), "native writer and independent reader")
        ? 0 : 1;
}
