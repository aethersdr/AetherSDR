// FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
// 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
// WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
#include "Ft8Jt9Decoder.h"

#include "Ft8Jt9DecData.h"
#include "Ft8Jt9Version.h"
#include "Ft8Message.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSharedMemory>
#include <QStandardPaths>
#include <QThread>
#include <QFutureWatcher>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>
#include <QTimeZone>
#include <QTimer>

#include <algorithm>
#include <cstring>
#include <functional>
#include <utility>

#ifdef Q_OS_UNIX
#include <unistd.h>
#include <cerrno>
#include <csignal>
#endif

Q_DECLARE_LOGGING_CATEGORY(lcFt8)

namespace AetherSDR {

namespace {

constexpr int kHsym = Ft8ModeInfo::kHsymSamples;               // one 0.288 s step
constexpr int kMaxSlotSamples = 15 * Ft8ModeInfo::kSampleRate;   // FT8's slot, the longer one: 180000
// The shared-memory key's stem. Each run adds this process's id and a run count, so two AetherSDR instances, or a
// run that starts while the last one's jt9 is still exiting, never share a decoder (RFC #8044 condition 4).
const QString kKeyStem = QStringLiteral("aethersdr-ft8");

// A stopped run's jt9 and its shared memory, until the jt9 has exited: it was told to quit (Ft8Jt9Ipc::quit), which it
// sees within 10 ms when idle (jt9a.f90) or after the decode in progress. Nothing here waits on the GUI thread; a
// jt9 still there after 3 s is killed. The memory is released only after the jt9 has gone, so the segment is
// removed with it (a detach while jt9 is attached would leave it behind on macOS and Linux).
class Jt9Reaper {
public:
    static void reap(std::unique_ptr<QProcess> proc, std::unique_ptr<QSharedMemory> shm)
    {
        QProcess* p = proc.release();
        QSharedMemory* s = shm.release();
        p->disconnect();                                  // the decoder's handlers are for the running decoder only
        if (p->state() == QProcess::NotRunning) {
            release(s);
            p->deleteLater();
            return;
        }
        pending().push_back({p, s});
        QObject::connect(p, &QProcess::finished, p, [p] { finish(p); });
        QTimer::singleShot(3000, p, [p] {
            if (p->state() != QProcess::NotRunning) p->kill();
        });
    }
    // A jt9 of an earlier run is still exiting: its memory is not released yet.
    static bool busy() { return !pending().empty(); }
    // Runs fn (in ctx's thread, unless ctx is gone) once no jt9 is still exiting: at once if none is. A new run waits
    // for this, so the system's shared-memory room (macOS: 100 MB, two decoders' worth, WSJT-X's included) is never
    // asked for a new block while the last run's is still held.
    static void whenIdle(QObject* ctx, std::function<void()> fn)
    {
        if (!busy()) {
            QTimer::singleShot(0, ctx, std::move(fn));
            return;
        }
        waiters().push_back({QPointer<QObject>(ctx), std::move(fn)});
    }
    // The application event loop may have stopped. Hand the remaining process
    // and its segment to the pool together so the final detach follows exit.
    static void finishAll()
    {
        while (!pending().empty()) {
            const Entry entry = pending().back();
            pending().pop_back();
            entry.proc->disconnect();
            entry.proc->moveToThread(nullptr);
            entry.shm->moveToThread(nullptr);
            QThreadPool::globalInstance()->start([entry] {
                QProcess* p = entry.proc;
                p->moveToThread(QThread::currentThread());
                entry.shm->moveToThread(QThread::currentThread());
                std::unique_ptr<QProcess> process(p);
                if (p->state() != QProcess::NotRunning && !p->waitForFinished(1000)) {
                    p->kill();
                    p->waitForFinished(1000);
                }
                process.reset();
                release(entry.shm);
            });
        }
    }

private:
    struct Entry {
        QProcess* proc;
        QSharedMemory* shm;
    };
    static std::vector<Entry>& pending()
    {
        static std::vector<Entry> list;
        return list;
    }
    struct Waiter {
        QPointer<QObject> ctx;
        std::function<void()> fn;
    };
    static std::vector<Waiter>& waiters()
    {
        static std::vector<Waiter> list;
        return list;
    }
    static void release(QSharedMemory* s)
    {
        if (!s) return;
        if (s->isAttached()) s->detach();
        delete s;
    }
    static void finish(QProcess* p)
    {
        auto& list = pending();
        const auto it = std::find_if(list.begin(), list.end(), [p](const Entry& e) { return e.proc == p; });
        if (it == list.end()) return;
        release(it->shm);
        list.erase(it);
        p->disconnect();
        p->deleteLater();
        if (list.empty()) {
            std::vector<Waiter> ready;
            ready.swap(waiters());
            for (Waiter& w : ready) {
                if (w.ctx) QTimer::singleShot(0, w.ctx.data(), std::move(w.fn));
            }
        }
    }
};

QString runsFolder()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty()) { return {}; }
    const QString root = base + QStringLiteral("/aethersdr-ft8");
    if (!QDir().mkpath(root)) { return {}; }
    const QFileInfo info(root);
    if (info.isSymLink() || !info.isDir()) { return {}; }
#ifdef Q_OS_UNIX
    if (info.ownerId() != ::geteuid()
        || !QFile::setPermissions(root, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)) {
        return {};
    }
#endif
    return root;
}

// A run that ended in a crash leaves its shared memory behind on macOS and Linux, and perhaps its jt9. macOS has
// room for only two decoders' worth, and each run has a key of its own, so nothing would ever free it. The runs
// whose process is gone are found by their folders (<time>-<pid>-<run>). Each one's jt9 is told to quit, as
// WSJT-X tells an orphaned one (main.cpp); the memory is freed when the last user, the caller, lets go of it.
std::vector<std::unique_ptr<QSharedMemory>> claimDeadRuns()
{
    std::vector<std::unique_ptr<QSharedMemory>> claimed;
#ifdef Q_OS_UNIX
    static const QRegularExpression name(QStringLiteral("^\\d{6}_\\d{6}-((\\d+)-\\d+)$"));
    const QString root = runsFolder();
    if (root.isEmpty()) { return claimed; }
    for (const QFileInfo& folder : QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        if (folder.ownerId() != ::geteuid() || folder.isSymLink()) { continue; }
        const QRegularExpressionMatch m = name.match(folder.fileName());
        if (!m.hasMatch()) continue;
        const auto pid = pid_t(m.captured(2).toLongLong());
        if (pid <= 0 || ::kill(pid, 0) == 0 || errno != ESRCH) continue;   // alive, or not ours to judge
        auto left = std::make_unique<QSharedMemory>(
            QSharedMemory::legacyNativeKey(kKeyStem + QLatin1Char('-') + m.captured(1)));
        if (left->attach()) {
            if (left->size() >= Ft8Jt9Ipc().totalBytes() && left->lock()) {
                Ft8Jt9Ipc::quit(left->data());
                left->unlock();
            }
            qCInfo(lcFt8).noquote() << "releasing the shared memory of a run that ended early:" << folder.fileName();
            claimed.push_back(std::move(left));
        }
        QDir(folder.absoluteFilePath()).removeRecursively();
    }
#endif
    return claimed;
}

template <size_t N> void pad(char (&dst)[N], const QString& s)
{
    const QByteArray b = s.toLatin1();
    std::memset(dst, ' ', N);
    std::memcpy(dst, b.constData(), std::min<size_t>(N, size_t(b.size())));
}

} // namespace

Ft8Jt9Decoder::Ft8Jt9Decoder(QObject* parent)
    : Ft8Decoder(parent), m_audio(size_t(kMaxSlotSamples), 0)
{
}

Ft8Jt9Decoder::~Ft8Jt9Decoder()
{
    blockSignals(true);   // the receive model may be half gone
    stop();
    if (!QCoreApplication::instance() || QThread::currentThread()->loopLevel() == 0) {
        Jt9Reaper::finishAll();
    }
}

QString Ft8Jt9Decoder::defaultProgram() { return ft8PickJt9(ft8DefaultJt9Candidates()); }

QString Ft8Jt9Decoder::program() const
{
    return m_settings.program.isEmpty() ? defaultProgram() : m_settings.program;
}

Ft8MultithreadSettings Ft8Jt9Decoder::effectiveMultithread() const
{
    Ft8MultithreadSettings mt = m_settings.multithread;
    // The stored "on" is kept in the settings and ignored here, not overwritten.
    if (mt.enabled && !m_multithreadAvailable) mt.enabled = false;
    return mt;
}

QVector<double> Ft8Jt9Decoder::passSeconds(Ft8Mode mode) const
{
    QVector<double> out;
    for (const Ft8Stage& st : ft8StageSchedule(mode, effectiveMultithread()))
        out.append(double(st.hsym) * kHsym / Ft8ModeInfo::kSampleRate);
    return out;
}

dec_data_t* Ft8Jt9Decoder::dd() { return m_ipc.payload(m_shm->data()); }

void Ft8Jt9Decoder::withLock(const std::function<void()>& fn)
{
    if (!m_shm || !m_shm->isAttached()) return;
    const bool lock = m_ipc.needsLock();
    if (lock) m_shm->lock();
    fn();
    if (lock) m_shm->unlock();
}

bool Ft8Jt9Decoder::start()
{
    if (m_running || m_startDeferred) { return true; }
    // An earlier run's jt9 is still exiting (normally ~10 ms; 3 s at most): start once it has, so the new block of
    // shared memory is never asked for while the old one is held. Nothing waits here.
    if (Jt9Reaper::busy()) {
        if (!m_startDeferred) {
            m_startDeferred = true;
            Jt9Reaper::whenIdle(this, [this] {
                if (!m_startDeferred) return;   // stopped meanwhile
                m_startDeferred = false;
                start();
            });
        }
        return true;
    }

    if (auto dead = claimDeadRuns(); !dead.empty()) {
        // Their jt9s need a moment to go (10 ms when idle); then letting go frees the memory.
        m_startDeferred = true;
        auto held = std::make_shared<decltype(dead)>(std::move(dead));
        const quint64 probe = ++m_probe;
        QTimer::singleShot(300, this, [this, held, probe] {
            held->clear();
            if (probe != m_probe) { return; }
            if (!m_startDeferred) return;   // stopped meanwhile
            m_startDeferred = false;
            start();
        });
        return true;
    }

    const QString jt9 = QFileInfo(program()).absoluteFilePath();
    if (!QFileInfo(jt9).isFile() || !QFileInfo(jt9).isExecutable()) {
        emit problem(tr("jt9 not found at %1. Install WSJT-X 3.0.2 (on Linux, the official package from the "
                              "WSJT-X website), or set its path in Settings, then close and reopen the window.").arg(jt9));
        return false;
    }
    m_startDeferred = true;
    const quint64 probe = ++m_probe;
    auto* watcher = new QFutureWatcher<Ft8Jt9Version>(this);
    connect(watcher, &QFutureWatcher<Ft8Jt9Version>::finished, this, [this, watcher, probe, jt9] {
        watcher->deleteLater();
        if (probe != m_probe || !m_startDeferred) { return; }
        m_startDeferred = false;
        if (QFileInfo(program()).absoluteFilePath() != jt9) {
            start();
            return;
        }
        launch(jt9, watcher->result());
    });
    watcher->setFuture(QtConcurrent::run([jt9] { return Ft8Jt9Version::detect(jt9); }));
    return true;
}

bool Ft8Jt9Decoder::launch(const QString& jt9, const Ft8Jt9Version& jt9Version)
{
    m_multithreadAvailable = jt9Version.supportsMultithread();
    if (!jt9Version.supported()) {
        const QString which = jt9Version.valid() ? tr("This jt9 is from WSJT-X %1").arg(jt9Version.text())
                                                 : tr("This jt9's WSJT-X version could not be read");
        emit problem(tr("%1; the FT8 window supports WSJT-X %2. Install one of those (on Linux, the official "
                              "package from the WSJT-X website), or set its jt9 in Settings, then close and reopen "
                              "the window.").arg(which, Ft8Jt9Version::supportedText()));
        return false;
    }
    if (m_settings.multithread.enabled && !jt9Version.supportsMultithread()) {
        emit problem(jt9Version.valid()
            ? tr("Multithreaded decoder off: this jt9 is WSJT-X %1 and needs 3.0.2.").arg(jt9Version.text())
            : tr("Multithreaded decoder off: this jt9's WSJT-X version is unknown and it needs 3.0.2."));
    }

    // This run's key and folder: this process's id and a count of its runs (every decoder's), so nothing shares them.
    static int runs = 0;
    const QString run = QStringLiteral("%1-%2").arg(QCoreApplication::applicationPid()).arg(++runs);
    const QString key = kKeyStem + QLatin1Char('-') + run;
    const QString root = runsFolder();
    m_runDir = root + QLatin1Char('/')
        + QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyMMdd_hhmmss")) + QLatin1Char('-') + run;
    if (root.isEmpty() || !QDir().mkdir(m_runDir)
        || !QDir(m_runDir).mkdir(QStringLiteral("data")) || !QDir(m_runDir).mkdir(QStringLiteral("temp"))) {
        m_runDir.clear();
        emit problem(tr("Cannot create the private jt9 run directory."));
        return false;
    }

    // Shared memory, as WSJT-X main.cpp:378-410 sets it up.
    m_incompatible = false;
    m_ipc = Ft8Jt9Ipc(jt9Version.hasGenerationIpc() ? Ft8Jt9Ipc::Form::Wsjtx32 : Ft8Jt9Ipc::Form::Wsjtx30);
    m_shm = std::make_unique<QSharedMemory>(QSharedMemory::legacyNativeKey(key));
    if (!m_shm->create(m_ipc.totalBytes())) {
        const QString why = m_shm->errorString();
        m_shm.reset();
        qCWarning(lcFt8).noquote() << "shared memory not created:" << why;
        emit problem(tr("Shared memory (%1 MB) not available: %2. On macOS jt9 needs "
                              "kern.sysv.shmmax raised, as WSJT-X's installer does. Close and reopen the window to try again.")
                           .arg(m_ipc.totalBytes() / 1000000).arg(why));
        return false;
    }
    withLock([this] { m_ipc.initialize(m_shm->data()); });

    // jt9, with WSJT-X's arguments (mainwindow.cpp:1110-1134).
    QProcessEnvironment penv = QProcessEnvironment::systemEnvironment();
    penv.insert(QStringLiteral("OMP_STACKSIZE"), QStringLiteral("10M"));
    m_proc = std::make_unique<QProcess>();
    QProcess* proc = m_proc.get();
    connect(proc, &QProcess::readyReadStandardOutput, this, &Ft8Jt9Decoder::readLines);
    connect(proc, &QProcess::readyReadStandardError, this, [proc] {
        const QByteArray err = proc->readAllStandardError().trimmed();
        if (!err.isEmpty()) qCWarning(lcFt8).noquote() << "jt9 stderr:" << QString::fromLocal8Bit(err);
    });
    connect(proc, &QProcess::finished, this, [this, proc, jt9Version](int code, QProcess::ExitStatus status) {
        if (!m_running || m_proc.get() != proc) return;   // stop() asked for it, or an earlier run's
        qCWarning(lcFt8) << "jt9 exited" << code << status;
        readLines();   // what it said last
        if (!m_running || m_proc.get() != proc) return;   // a receiver of its last decodes stopped us
        const QString release = jt9Version.text();
        const bool incompatible = m_incompatible;
        stop();
        if (incompatible) {
            emit problem(tr("This jt9 is from WSJT-X %1, but its interface is not the one the FT8 window knows. Install "
                                  "WSJT-X 3.0.2, or set its jt9 in Settings, then close and reopen the window.")
                               .arg(release));
            return;
        }
        emit problem(tr("jt9 exited unexpectedly (code %1). Decoding stopped: close and reopen the window to restart it.").arg(code));
    });
    // A start that fails later than start() itself (no waitForStarted on the GUI thread).
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || !m_running || m_proc.get() != proc) return;
        const QString why = proc->errorString();
        stop();
        emit problem(tr("jt9 did not start: %1. Close and reopen the window to try again.").arg(why));
    });
    proc->setProcessEnvironment(penv);
    const int fftThreads = std::min(std::max(QThread::idealThreadCount() - 1, 1), 3);
    proc->start(jt9, {QStringLiteral("-s"), key, QStringLiteral("-w"), QStringLiteral("1"),
                       QStringLiteral("-m"), QString::number(fftThreads),
                       QStringLiteral("-e"), QFileInfo(jt9).absolutePath(),
                       QStringLiteral("-a"), m_runDir + QStringLiteral("/data"),
                       QStringLiteral("-t"), m_runDir + QStringLiteral("/temp"),
                       // The read-only data jt9 ships with (ALLCALL7.TXT, which the
                       // multithreaded decoder opens), as WSJT-X 3.0.2 passes it
                       // (mainwindow.cpp:1133). jt9 3.0.0 accepts -r as well.
                       QStringLiteral("-r"), ft8WsjtxDataDir(jt9)});
    if (proc->state() == QProcess::NotRunning) {   // refused at once (a failure later comes as errorOccurred)
        emit problem(tr("jt9 did not start: %1. Close and reopen the window to try again.").arg(proc->errorString()));
        Jt9Reaper::reap(std::move(m_proc), std::move(m_shm));
        return false;
    }

    discard();
    m_busy = false;
    m_running = true;
    qCInfo(lcFt8).noquote() << QStringLiteral("jt9 running (%1), depth %2, mycall '%3', grid '%4'; output in %5")
        .arg(jt9).arg(m_settings.depth).arg(m_settings.myCall, m_settings.myGrid, m_runDir);
    emit runningChanged(true);
    return true;
}

void Ft8Jt9Decoder::stop()
{
    ++m_probe;
    m_startDeferred = false;   // a start waiting for an earlier jt9 is called off
    if (!m_running) return;
    m_running = false;
    // jt9 is told to quit and left to exit on its own; the reaper releases the memory once it has.
    withLock([this] { Ft8Jt9Ipc::quit(m_shm->data()); });
    if (m_proc) Jt9Reaper::reap(std::move(m_proc), std::move(m_shm));
    m_shm.reset();
    discard();
    m_busy = false;
    emit runningChanged(false);
}

void Ft8Jt9Decoder::discard()
{
    m_pending.clear();
    m_filled = 0;
    m_nextStage = 0;
    m_dropped = true;
}

void Ft8Jt9Decoder::beginSlot(const Ft8DecoderSlot& slot)
{
    if (!m_pending.empty()) {
        qCInfo(lcFt8).noquote() << QStringLiteral("%1").arg(m_nutc, 6, 10, QChar('0')) << m_pending.size()
                                   << "queued stage(s) of the previous slot dropped";
    }
    discard();
    m_dropped = false;
    m_slot = slot;
    m_nutc = Ft8ModeInfo::nutc(slot.startMs);
    m_stages = ft8StageSchedule(slot.mode, effectiveMultithread());
    if (!m_lastBand.isEmpty() && slot.band != m_lastBand) m_bandChanged = true;
    m_lastBand = slot.band;
}

void Ft8Jt9Decoder::feed(const qint16* samples, int count)
{
    const int take = std::min(count, Ft8ModeInfo::slotSamples(m_slot.mode) - m_filled);
    if (take > 0) std::copy_n(samples, take, m_audio.begin() + m_filled);
    m_filled += std::max(take, 0);
    // WSJT-X triggers on the sample count (dataSink's m_ihsym), not the clock.
    while (m_nextStage < m_stages.size() && m_filled >= m_stages[m_nextStage].hsym * kHsym) {
        const int stage = m_stages[m_nextStage++].hsym;
        if (m_dropped) continue;
        // A recorded slot is one decode request, at its end, flagged as disk data: WSJT-X's early
        // decodes are live only (mainwindow.cpp:2376-2380, `!m_diskData`), and for disk data jt9 itself runs the
        // FT8 passes 41, 47 and 50 (jt9a.f90:58-71), without the wall-clock bail-out a live pass has
        // (ft8_decode.f90:141). Sent pass by pass without the flag, a fast replay's subtraction stopped at random.
        if (m_slot.recorded && m_nextStage < m_stages.size()) continue;
        if (!m_busy) {
            startStage(stage);
        } else {
            m_pending.push_back(stage);
            qCInfo(lcFt8).noquote() << QStringLiteral("%1").arg(m_nutc, 6, 10, QChar('0')) << "stage" << stage
                                       << "queued: jt9 still busy with stage" << m_busyStage;
        }
    }
}

void Ft8Jt9Decoder::startStage(int stage)
{
    if (!m_shm || !m_shm->isAttached()) return;   // no decoder running
    const Ft8Mode mode = m_slot.mode;
    const bool ft8 = mode == Ft8Mode::Ft8;
    const bool replay = m_slot.recorded;
    const int nsamp = std::min(stage * kHsym, Ft8ModeInfo::slotSamples(mode));
    auto& pr = dd()->params;
    m_shm->lock();
    std::memcpy(dd()->d2, m_audio.data(), size_t(nsamp) * sizeof(qint16));
    std::memset(dd()->d2 + nsamp, 0, size_t(kMaxSlotSamples - nsamp) * sizeof(qint16));
    std::memset(&pr, 0, sizeof pr);
    // jt9 file-mode defaults (jt9.f90:337-362) except where WSJT-X live differs.
    pr.nutc = m_nutc;
    pr.ndiskdat = replay;   // a replayed file is disk data (WSJT-X File > Open): jt9 runs the FT8 passes itself
    pr.ntrperiod = Ft8ModeInfo::trPeriod(mode);
    pr.nQSOProgress = 0;
    pr.nfqso = m_settings.rxOffsetHz;   // the Rx offset: jt9 favors decodes near it
    pr.nftx = 1500;
    pr.newdat = true;
    pr.npts8 = stage * Ft8ModeInfo::nsps(mode) / 16;
    pr.nfa = m_settings.lowHz;   // WSJT-X decodes the Wide Graph's span
    pr.nfSplit = 2700;
    pr.nfb = m_settings.highHz;
    pr.ntol = 20;
    pr.kin = nsamp;
    pr.nzhsym = stage;
    pr.nagain = false;
    pr.ndepth = m_settings.depth;
    pr.lft8apon = ft8 && m_settings.enableAp;
    // WSJT-X sets it when nothing was sent in 300 s: always, receive only. Disk data turns it off
    // (mainwindow.cpp:5387-5388); the replay's yymmdd is the file name's (:5565 area, read_wav_file).
    pr.lapcqonly = !replay;
    pr.napwid = ft8 ? 50 : 0;   // FT8 only (mainwindow.cpp:5472)
    pr.ntxmode = Ft8ModeInfo::jt9Mode(mode);   // nmode 8 (FT8), 5 (FT4); ntxmode follows it (:5469)
    pr.nmode = Ft8ModeInfo::jt9Mode(mode);
    pr.dttol = 3.0f;
    pr.n2pass = 2;
    pr.nranera = 6;
    pr.naggressive = 0;
    pr.nexp_decode = 0;
    pr.b_even_seq = (m_nutc % 10) == 0;
    pr.b_superfox = false;
    pr.yymmdd = replay ? int(QDateTime::fromMSecsSinceEpoch(m_slot.startMs, QTimeZone::UTC).toString(QStringLiteral("yyMMdd")).toInt()) : -1;
    pr.lmultift8 = false;
    // The multithreaded decoder's block, on every stage while it is on (an early stage
    // runs the standard decoder with it: lmultift8 false, two cycles).
    Ft8Stage info;
    info.hsym = stage;
    for (const Ft8Stage& st : m_stages)
        if (st.hsym == stage) info = st;
    m_busyLast = !m_stages.empty() && stage == m_stages.back().hsym;
    const Ft8MultithreadSettings mt = effectiveMultithread();
    if (ft8 && mt.enabled) {
        ft8FillMultithreadParams(pr, mt, info, m_slot.dialMhz, m_settings.myCall, m_bandChanged);
        m_bandChanged = false;
    }
    pad(pr.datetime, QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MMM-dd hh:mm")));
    const QString call = m_settings.myCall;
    pad(pr.mycall, call);
    pad(pr.mybcall, Ft8Message::baseCall(call));
    pad(pr.hiscall, QString());
    pad(pr.hisbcall, QString());
    pad(pr.mygrid, m_settings.myGrid);
    pad(pr.hisgrid, QString());
    m_shm->unlock();

    m_busy = true;
    m_busySlot = m_slot;
    m_busyStage = stage;
    m_busyDecodes = 0;
    bool asked = false;
    withLock([&] { asked = m_ipc.requestDecode(m_shm->data(), stage); });
    if (!asked) {
        stop();
        emit problem(tr("jt9 refused a decode request. Reopen the window to restart decoding."));
        return;
    }
    const quint64 request = ++m_requestId;
    QTimer::singleShot(int(Ft8ModeInfo::slotMs(m_busySlot.mode)), this, [this, request] {
        if (m_busy && m_requestId == request) {
            stop();
            emit problem(tr("jt9 did not finish within one slot. Reopen the window to restart decoding."));
        }
    });
    emit passStarted(m_busySlot, stage);
}

void Ft8Jt9Decoder::finishStage()
{
    withLock([this] { m_ipc.acknowledge(m_shm->data(), m_busyStage); });   // decodeDone(): we saw it finish
    m_busy = false;
    const Ft8DecoderSlot slot = m_busySlot;   // a receiver may stop us or start another slot
    emit passFinished(slot, m_busyStage, m_busyDecodes, m_busyLast);
    if (!m_running || m_busy) return;
    // m_pending is cleared at every slot boundary, so all of it is this slot's.
    if (!m_pending.empty()) {
        const int stage = m_pending.front();
        m_pending.erase(m_pending.begin());
        startStage(stage);
        return;
    }
    emit idle();
}

void Ft8Jt9Decoder::readLines()
{
    while (m_proc && m_proc->canReadLine()) {
        const QString line = QString::fromLatin1(m_proc->readLine()).trimmed();
        if (line.isEmpty()) continue;
        // 3.2's jt9a.f90, before it quits: "jt9a: Incompatible shared-memory protocol version." or "... layout."
        if (line.startsWith(QStringLiteral("jt9a: Incompatible shared-memory"))) {
            m_incompatible = true;
            continue;
        }
        if (Ft8Jt9Ipc::isStatusLine(line)) {
            if (m_busy && m_ipc.isFinished(line)) finishStage();
            continue;
        }
        if (!m_busy) continue;   // a late line after stop/reset
        Ft8ModeInfo::Line parsed;
        if (!Ft8ModeInfo::parseLine(line, &parsed)) { continue; }
        ++m_busyDecodes;
        qCDebug(lcFt8).noquote() << m_busyStage << line;
        Ft8DecodedMessage out;
        out.line = line;
        out.snr = parsed.snr;
        out.dt = parsed.dt;
        out.hz = parsed.hz;
        out.message = parsed.message;
        out.ap = parsed.ap;
        emit decoded(m_busySlot, m_busyStage, out);
    }
}

} // namespace AetherSDR
