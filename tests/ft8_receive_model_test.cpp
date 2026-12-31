#include <QStandardPaths>
// The FT8/FT4 tool's receive model and decoder: slot audio reaches the decoder whole (a stand-in decoder, so it needs no
// WSJT-X), only checked jt9 releases are launched (RFC #8044 condition 1), what a crashed run left behind is freed, and,
// with an installed WSJT-X of a supported release, two decoders run apart and decode (condition 4). Without one, exit 77.
// Nothing here opens a radio, an audio device or a socket. AETHER_FT8_JT9 names a jt9 to use instead of the installed one.
#include "models/Ft8Decoder.h"
#include "models/Ft8Jt9Version.h"
#include "models/Ft8ReceiveModel.h"
#include "models/RadioModel.h"

#include "TestSettingsProfile.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSharedMemory>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>

#include <cstdio>
#include <functional>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace AetherSDR {
class Ft8ReceiveModelTestAccess {
public:
    // 12 kHz audio as the resampler hands it on, heard from `captureMs`.
    static void feed(Ft8ReceiveModel& model, const std::vector<float>& samples, qint64 captureMs)
    {
        model.ingest(samples.data(), int(samples.size()), captureMs, captureMs, false);
    }
};
} // namespace AetherSDR

using namespace AetherSDR;

namespace {

int failures = 0;
// A part needing an installed WSJT-X was skipped: exit 77 when nothing failed.
bool g_skippedWsjtx = false;

void check(bool ok, const char* what)
{
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", what);
    if (!ok) ++failures;
}

bool waitFor(const std::function<bool()>& done, int ms = 3000)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(2);
    }
    return done();
}

void settle(int ms = 150) { waitFor([] { return false; }, ms); }

// ---- slots, with a stand-in decoder -------------------------------------------------------------------

class FakeDecoder final : public Ft8Decoder {
public:
    bool start() override { m_running = true; emit runningChanged(true); return true; }
    void stop() override { if (!m_running) return; m_running = false; emit runningChanged(false); }
    bool isRunning() const override { return m_running; }
    bool isBusy() const override { return false; }
    QString workingFolder() const override { return {}; }
    void setSettings(const Ft8DecoderSettings& s) override { settings = s; }
    Ft8MultithreadSettings effectiveMultithread() const override { return settings.multithread; }
    QVector<double> passSeconds(Ft8Mode) const override { return {12.0}; }
    void beginSlot(const Ft8DecoderSlot& s) override { begun.append(s); fed.append(0); dropped.append(false); }
    void feed(const qint16*, int count) override { if (!fed.isEmpty()) fed.last() += count; }
    void dropSlot() override { if (!dropped.isEmpty()) dropped.last() = true; }
    void discard() override {}

    Ft8DecoderSettings settings;
    QList<Ft8DecoderSlot> begun;
    QList<int> fed;
    QList<bool> dropped;

private:
    bool m_running = false;
};

struct FakeRig {
    RadioModel radio;
    FakeDecoder* decoder = new FakeDecoder;
    Ft8ReceiveModel model{radio, std::unique_ptr<Ft8Decoder>(decoder)};
    QTemporaryDir dir;
    Ft8ToolConfig cfg;
    explicit FakeRig(const char* mode = "FT8")
    {
        cfg.station.myCall = QStringLiteral("K1ABC");
        cfg.station.myGrid = QStringLiteral("FN42");
        cfg.decoder.mode = QString::fromLatin1(mode);
        cfg.saving.allTxt = Ft8ToolConfig::Saving::AllTxt::Disabled;
        cfg.saving.saveDir = dir.path();
        model.setConfig(cfg);
        model.start();
    }
    // `ms` of silence heard from `from`, in 100 ms blocks as the radio delivers it.
    void hear(qint64 from, int ms)
    {
        const std::vector<float> block(1200, 0.0f);
        for (int at = 0; at < ms; at += 100) Ft8ReceiveModelTestAccess::feed(model, block, from + at);
    }
};

constexpr qint64 kSlot0 = 1'800'000'000'000;   // a multiple of 15 s

void slotAssembly()
{
    {
        FakeRig r;
        check(r.model.isRunning() && r.decoder->settings.myCall == QLatin1String("K1ABC")
                  && r.decoder->settings.lowHz == r.cfg.waterfall.startHz && r.decoder->settings.highHz == r.cfg.waterfall.endHz,
              "slots: the decoder gets the station and the decode range");
        r.hear(kSlot0, 30000);
        check(r.decoder->begun.size() == 2 && r.decoder->begun[0].startMs == kSlot0 && r.decoder->begun[1].startMs == kSlot0 + 15000
                  && r.decoder->fed == QList<int>({180000, 180000}) && !r.decoder->dropped.contains(true),
              "slots: 30 s of FT8 audio is two whole slots");
        check(!r.decoder->begun[0].recorded, "slots: live audio is not marked recorded");
        QSignalSpy decoded(&r.model, &Ft8ReceiveModel::decoded);
        Ft8DecodedMessage message;
        message.message = QStringLiteral("CQ K1ABC FN42");
        message.hz = 900;
        r.decoder->decoded(r.decoder->begun[0], 41, message);
        r.decoder->decoded(r.decoder->begun[0], 47, message);
        message.hz = 1200;
        r.decoder->decoded(r.decoder->begun[0], 50, message);
        r.decoder->decoded(r.decoder->begun[1], 41, message);
        check(decoded.count() == 3, "suppress repeated passes but keep another frequency or slot");
    }
    {
        FakeRig r("FT4");
        r.hear(kSlot0, 15000);
        check(r.decoder->begun.size() == 2 && r.decoder->begun[1].startMs == kSlot0 + 7500 && r.decoder->begun[1].mode == Ft8Mode::Ft4
                  && r.decoder->fed == QList<int>({90000, 90000}),
              "slots: FT4 slots are 7.5 s");
    }
}

// ---- releases, and WSJT-X's jt9 ----------------------------------------------------------

// RFC #8044 condition 1: a jt9 from any release but the supported ones, or of a release that cannot be read,
// is refused at start, with a message naming its release and the supported ones, and is never launched. (The "jt9"
// here is a script that does nothing, its release fixed by the cache: were the gate to fail, launching it is harmless.)
void versionGate()
{
    using V = Ft8Jt9Version;
    QTemporaryDir dir;
#ifdef Q_OS_WIN
    const QString exe = dir.filePath(QStringLiteral("fake-jt9.bat"));
    const QByteArray body = "@exit /b 0\r\n";
#else
    const QString exe = dir.filePath(QStringLiteral("fake-jt9"));
    const QByteArray body = "#!/bin/sh\nexit 0\n";
#endif
    {
        QFile f(exe);
        check(f.open(QIODevice::WriteOnly) && f.write(body) == body.size(), "(version gate: the stand-in jt9 is written)");
        f.close();
        f.setPermissions(f.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    }
    check(QFileInfo(exe).isExecutable(), "(version gate: the stand-in jt9 is executable)");
    struct Case {
        V version;
        const char* says;
    };
    for (const Case& c : {Case{{2, 7, 0}, "WSJT-X 2.7.0"}, Case{{3, 3, 0}, "WSJT-X 3.3.0"}, Case{{3, 0, 3}, "WSJT-X 3.0.3"},
                          Case{{3, 1, 0}, "WSJT-X 3.1.0"}, Case{{3, 2, 0}, "WSJT-X 3.2.0"},
                          Case{{3, 2, 1}, "WSJT-X 3.2.1"}, Case{{}, "could not be read"}}) {
        V::setCachedForTest(exe, c.version);
        RadioModel radio;
        Ft8ReceiveModel model(radio);
        Ft8ToolConfig cfg;
        cfg.decoder.jt9Path = exe;
        model.setConfig(cfg);
        QStringList said;
        QObject::connect(&model, &Ft8ReceiveModel::statusChanged, [&said](const QString& t) { said << t; });
        check(model.start(), "version probe accepted asynchronously");
        waitFor([&] { return said.join(QString()).contains(QLatin1String(c.says)); });
        const QString text = said.join(QLatin1Char('\n'));
        check(!model.isRunning() && text.contains(QLatin1String(c.says))
                  && text.contains(QLatin1String("supports WSJT-X 3.0.0, 3.0.1 and 3.0.2"))
                  && text.contains(QLatin1String("official package")),
              qPrintable(QStringLiteral("version gate: %1 is refused, saying so").arg(QLatin1String(c.says))));
    }
    V::setCachedForTest(exe, {3, 0, 2});
    QFile replaced(exe);
    check(replaced.open(QIODevice::Append) && replaced.write(" ") == 1, "changed stand-in decoder");
    replaced.close();
    check(!V::detect(exe).valid(), "an in-place change invalidates the cached decoder release");
    V::clearCache();
}

// A run that ends without its destructors: what a crash of AetherSDR leaves behind, in a process of its own.
QString runKey(qint64 pid) { return QStringLiteral("aethersdr-ft8-%1-1").arg(pid); }

#ifdef Q_OS_UNIX
[[noreturn]] void crashedRun(const QString& root)
{
    QCoreApplication::setApplicationName(QStringLiteral("ft8-crash"));
    const qint64 pid = ::getpid();
    QDir().mkpath(QStringLiteral("%1/aethersdr-ft8/261210_120000-%2-1").arg(root).arg(pid));
    auto* memory = new QSharedMemory(QSharedMemory::legacyNativeKey(runKey(pid)));
    const bool ok = memory->create(4096);
    std::printf("%lld %d\n", static_cast<long long>(pid), ok ? 1 : 0);
    std::fflush(stdout);
    ::_exit(0);
}
#endif

void crashedRunIsCleanedUp(const char* self)
{
#ifdef Q_OS_UNIX
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QProcess crash;
    crash.start(QString::fromLocal8Bit(self), {QStringLiteral("--crash"), root});
    crash.waitForFinished(10000);
    const QList<QByteArray> said = crash.readAllStandardOutput().trimmed().split(' ');
    check(said.size() == 2 && said[1] == "1", "(a run ended without cleaning up)");
    if (said.size() != 2) { return; }
    const qint64 pid = said[0].toLongLong();
    const QString folder = QStringLiteral("%1/aethersdr-ft8/261210_120000-%2-1").arg(root).arg(pid);

    QTemporaryDir target;
    const QString link = folder + QStringLiteral("2");
    QFile sentinel(target.filePath(QStringLiteral("keep")));
    check(target.isValid() && sentinel.open(QIODevice::WriteOnly) && QFile::link(target.path(), link),
          "created symlinked run with sentinel");
    sentinel.close();

    // Any start will do; this "jt9" exits at once.
    QTemporaryDir dir;
    const QString exe = dir.filePath(QStringLiteral("fake-jt9"));
    QFile f(exe);
    check(f.open(QIODevice::WriteOnly) && f.write("#!/bin/sh\nexit 0\n") > 0, "(the stand-in jt9 is written)");
    f.close();
    f.setPermissions(f.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    Ft8Jt9Version::setCachedForTest(exe, {3, 0, 2});
    RadioModel radio;
    Ft8ReceiveModel model(radio);
    Ft8ToolConfig cfg;
    cfg.decoder.jt9Path = exe;
    model.setConfig(cfg);
    model.start();
    settle(800);
    QSharedMemory left(QSharedMemory::legacyNativeKey(runKey(pid)));
    check(sentinel.exists() && QFileInfo(link).isSymLink(), "cleanup skips linked runs and preserves their targets");
    QFile::remove(link);
    check(!left.attach(), "a start frees the shared memory that a crashed run left behind");
    check(!QFileInfo::exists(folder), "...and removes its folder");
    model.stop();
    Ft8Jt9Version::clearCache();
#else
    (void)self;   // Windows frees it with the process
#endif
}

struct Rig {
    RadioModel radio;
    Ft8ReceiveModel model{radio};
    QTemporaryDir dir;
    QList<Ft8Decode> decodes;
    Ft8ToolConfig cfg;
    explicit Rig(const QString& jt9)
    {
        cfg.station.myCall = QStringLiteral("K5PTB");
        cfg.station.myGrid = QStringLiteral("EM10");
        cfg.decoder.jt9Path = jt9;
        cfg.saving.allTxtDir = dir.filePath(QStringLiteral("txt"));
        cfg.saving.saveDir = dir.filePath(QStringLiteral("wav"));
        cfg.saving.wav = Ft8ToolConfig::Saving::Wav::None;
        cfg.saving.allTxt = Ft8ToolConfig::Saving::AllTxt::Disabled;
        cfg.saving.removeOld = false;
        model.setConfig(cfg);
        QObject::connect(&model, &Ft8ReceiveModel::decoded, [this](const Ft8Decode& d) { decodes.append(d); });
    }
};

// RFC #8044 condition 4: each decoder is its own. A second model in the process (a second AetherSDR window's worth)
// never stops the first's jt9: with one fixed shared-memory key, the second start told the first's jt9 to quit. Each
// jt9 needs a 48 MB block, and macOS allows 100 MB in all (WSJT-X's installer settings), so a second decoder runs
// only where there is room (not while another AetherSDR or WSJT-X is decoding); without room it is refused, and the
// first must still run. A decoder stopped and started again at once starts, after its last jt9 has gone.
void twoDecodersApart(const QString& jt9)
{
    Rig a(jt9);
    Rig b(jt9);
    check(a.model.start(), "decoders: the first starts");
    settle(1000);
    check(a.model.isRunning(), "decoders: (the first is running)");
    QStringList refused;
    QObject::connect(&b.model, &Ft8ReceiveModel::statusChanged, [&](const QString& t) { refused << t; });
    b.model.start();
    settle(1500);
    check(a.model.isRunning(), "decoders: a second decoder starting never stops the first");
    const bool both = b.model.isRunning();
    if (both) {
        check(a.model.outputDir() != b.model.outputDir(), "decoders: each has its own run folder");
        const QStringList slot{QStringLiteral(AETHER_SOURCE_DIR "/tests/fixtures/ft8_replay/261210_120000.wav")};
        QSignalSpy aDone(&a.model, &Ft8ReceiveModel::replayFinished);
        QSignalSpy bDone(&b.model, &Ft8ReceiveModel::replayFinished);
        QString why;
        check(a.model.startReplay(slot, &why) && b.model.startReplay(slot, &why), "decoders: both replay a slot");
        check(waitFor([&] { return aDone.count() == 1 && bDone.count() == 1; }, 120000), "decoders: both replays finish");
        std::printf("      decoders: %d and %d decodes\n", int(a.decodes.size()), int(b.decodes.size()));
        check(!a.decodes.isEmpty() && a.decodes.size() == b.decodes.size(), "decoders: each decodes the slot, the same decodes");
    } else {
        // Only the system's shared-memory limit may refuse it, never a name the first one holds.
        check(!refused.join(QLatin1Char(' ')).contains(QLatin1String("already exists")), "decoders: the second has its own memory");
        std::printf("      decoders: no room for a second 48 MB block here (another decoder is running): the side-by-side "
                    "replay was not run\n");
    }
    b.model.stop();
    const int before = int(a.decodes.size());
    a.model.stop();
    check(a.model.start(), "decoders: one stopped and started again at once starts");
    check(waitFor([&] { return a.model.isRunning(); }, 5000), "decoders: ...and runs, once its last jt9 has gone");
    const QStringList again{QStringLiteral(AETHER_SOURCE_DIR "/tests/fixtures/ft8_replay/261210_120000.wav")};
    QSignalSpy done(&a.model, &Ft8ReceiveModel::replayFinished);
    QString why;
    check(a.model.startReplay(again, &why), "decoders: the restarted decoder replays a slot");
    check(waitFor([&] { return done.count() == 1; }, 120000) && int(a.decodes.size()) > before,
          "decoders: ...and decodes it");
    a.model.stop();
}

} // namespace

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef Q_OS_UNIX
    if (argc == 3 && QByteArray(argv[1]) == "--crash") { crashedRun(QString::fromLocal8Bit(argv[2])); }
#endif
    TestSettingsProfile settings(QStringLiteral("ft8-receive-model-test"));
    QApplication app(argc, argv);
    slotAssembly();
    versionGate();
    crashedRunIsCleanedUp(argv[0]);
    QString jt9;
    for (const QString& c : QStringList{qEnvironmentVariable("AETHER_FT8_JT9")} + ft8DefaultJt9Candidates()) {
        if (QFileInfo(c).isFile() && QFileInfo(c).isExecutable() && Ft8Jt9Version::detect(c).supported()) {
            jt9 = c;
            break;
        }
    }
    if (!jt9.isEmpty()) {
        std::printf("      jt9 %s (WSJT-X %s)\n", qPrintable(QDir::toNativeSeparators(jt9)),
                    qPrintable(Ft8Jt9Version::detect(jt9).text()));
        twoDecodersApart(jt9);
    } else {
        std::printf("SKIP: no jt9 of WSJT-X %s is installed: its parts did not run\n", qPrintable(Ft8Jt9Version::supportedText()));
        g_skippedWsjtx = true;
    }
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : (g_skippedWsjtx ? 77 : 0);
}
