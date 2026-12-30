#include "PathReportStore.h"

#include "MaidenheadLocator.h"
#include "SettingsPaths.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLockFile>
#include <QRandomGenerator>

#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <bit>
#include <tuple>
#include <utility>

namespace AetherSDR {

namespace {

constexpr int kSchemaVersion = 1;
constexpr qint64 kSecondsPerHour = 3600;
constexpr qint64 kMaxClockSkewSeconds = 10 * 60;
constexpr int kMinSnrDb = -60;
constexpr int kMaxSnrDb = 100;
constexpr quint64 kMinuteMask = (quint64{1} << 60) - 1;
constexpr std::array<int, 11> kBands{160, 80, 60, 40, 30, 20, 17, 15, 12, 10, 6};
constexpr std::array<int, 9> kForecastBands{80, 60, 40, 30, 20, 17, 15, 12, 10};
constexpr int kMaxKnownCalls = 20'000;
constexpr int kMaxKnownModes = 200;
constexpr int kMaxModeLength = 20;
constexpr int kBusyTimeoutMs = 5000;

constexpr const char* kSchema =
    "CREATE TABLE IF NOT EXISTS reports("
    " hour INTEGER NOT NULL, band INTEGER NOT NULL, direction INTEGER NOT NULL,"
    " own_call TEXT NOT NULL, far_call TEXT NOT NULL, mode TEXT NOT NULL,"
    " minutes INTEGER NOT NULL, snr INTEGER, locator TEXT NOT NULL,"
    " PRIMARY KEY(hour, band, direction, own_call, far_call, mode));"
    "CREATE TABLE IF NOT EXISTS coverage("
    " hour INTEGER NOT NULL, kind INTEGER NOT NULL, band INTEGER NOT NULL,"
    " own_call TEXT NOT NULL, mode TEXT NOT NULL, minutes INTEGER NOT NULL,"
    " PRIMARY KEY(hour, kind, band, own_call, mode));"
    // The last deletion of the history: its number, and the minute it covers.
    "CREATE TABLE IF NOT EXISTS deletion(number INTEGER NOT NULL, minute INTEGER NOT NULL);";
constexpr qint64 kUnknownDeletion = -1;  // differs from every number in a file

// Another running copy may have saved the same hour, so rows are merged.
constexpr const char* kSaveReport =
    "INSERT INTO reports(hour, band, direction, own_call, far_call, mode, minutes, snr, locator)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)"
    " ON CONFLICT(hour, band, direction, own_call, far_call, mode) DO UPDATE SET"
    " minutes = minutes | excluded.minutes,"
    " snr = max(ifnull(snr, excluded.snr), ifnull(excluded.snr, snr)),"
    " locator = CASE WHEN length(excluded.locator) > length(locator)"
    " THEN excluded.locator ELSE locator END";
constexpr const char* kSaveCoverage =
    "INSERT INTO coverage(hour, kind, band, own_call, mode, minutes)"
    " VALUES(?1, ?2, ?3, ?4, ?5, ?6)"
    " ON CONFLICT(hour, kind, band, own_call, mode) DO UPDATE SET"
    " minutes = minutes | excluded.minutes";

class Statement {
public:
    Statement(sqlite3* db, const char* sql) { sqlite3_prepare_v2(db, sql, -1, &m_stmt, nullptr); }
    ~Statement() { sqlite3_finalize(m_stmt); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind(int index, qint64 value) { sqlite3_bind_int64(m_stmt, index, value); }
    void bind(int index, const QString& text)
    {
        const QByteArray utf8 = text.toUtf8();
        sqlite3_bind_text(m_stmt, index, utf8.constData(), static_cast<int>(utf8.size()),
                          SQLITE_TRANSIENT);
    }
    // A statement that failed to prepare fails here with SQLITE_MISUSE.
    int step() { return sqlite3_step(m_stmt); }
    bool run()
    {
        const bool done = step() == SQLITE_DONE;
        sqlite3_reset(m_stmt);
        sqlite3_clear_bindings(m_stmt);
        return done;
    }
    qint64 number(int column) const { return sqlite3_column_int64(m_stmt, column); }
    bool isNull(int column) const
    {
        return sqlite3_column_type(m_stmt, column) == SQLITE_NULL;
    }
    QString text(int column) const
    {
        const auto* bytes = reinterpret_cast<const char*>(sqlite3_column_text(m_stmt, column));
        return QString::fromUtf8(bytes, sqlite3_column_bytes(m_stmt, column));
    }

private:
    sqlite3_stmt* m_stmt{nullptr};
};

class Database {
public:
    Database(const QString& path, int flags)
    {
        if (sqlite3_open_v2(path.toUtf8().constData(), &m_db, flags, nullptr) == SQLITE_OK) {
            sqlite3_busy_timeout(m_db, kBusyTimeoutMs);
        }
    }
    ~Database() { sqlite3_close(m_db); }
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    sqlite3* get() const { return m_db; }
    bool isOpen() const { return sqlite3_errcode(m_db) == SQLITE_OK; }
    bool exec(const char* sql)
    {
        return sqlite3_exec(m_db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    // -1 if it cannot be read.
    int version()
    {
        Statement statement(m_db, "PRAGMA user_version");
        return statement.step() == SQLITE_ROW ? static_cast<int>(statement.number(0)) : -1;
    }
    QString error() const { return QString::fromUtf8(sqlite3_errmsg(m_db)); }
    // What the last error says about the file. A missing table or column means
    // that this is no report history.
    PathReportFile::State state() const
    {
        const int code = sqlite3_errcode(m_db);
        return code == SQLITE_CORRUPT || code == SQLITE_NOTADB || code == SQLITE_ERROR
            ? PathReportFile::State::Damaged
            : PathReportFile::State::Unreadable;
    }

private:
    sqlite3* m_db{nullptr};
};

bool deleteBefore(sqlite3* db, qint64 firstHour)
{
    for (const char* sql : {"DELETE FROM reports WHERE hour < ?1",
                            "DELETE FROM coverage WHERE hour < ?1"}) {
        Statement old(db, sql);
        old.bind(1, firstHour);
        if (!old.run()) {
            return false;
        }
    }
    return true;
}

// SQLite's own file beside a database that was being written. It must follow a
// renamed or deleted database, or SQLite would apply it to the next one.
QString journalOf(const QString& path)
{
    return path + QStringLiteral("-journal");
}

QString normalizedCall(const QString& call)
{
    // Receive-only stations report under free-form names, so this checks the
    // characters rather than the shape of a callsign.
    const QString upper = call.trimmed().toUpper();
    if (upper.size() < 3 || upper.size() > 20) {
        return {};
    }
    bool hasLetter = false;
    for (qsizetype i = 0; i < upper.size(); ++i) {
        const QChar c = upper.at(i);
        const bool letter = c >= u'A' && c <= u'Z';
        const bool digit = c >= u'0' && c <= u'9';
        const bool mark = i > 0 && (c == u'/' || c == u'_' || c == u'-');
        if (!letter && !digit && !mark) {
            return {};
        }
        hasLetter = hasLetter || letter;
    }
    return hasLetter ? upper : QString();
}

QString normalizedLocator(const QString& locator)
{
    const QString upper = locator.trimmed().toUpper();
    if (upper.size() < 4 || upper.size() > 10 || upper.size() % 2 != 0) {
        return {};
    }
    // Pairs of letters and digits in turn; only the first letters end at R.
    for (qsizetype i = 0; i < upper.size(); ++i) {
        const bool digits = i / 2 % 2 == 1;
        const QChar last = digits ? u'9' : (i < 2 ? u'R' : u'X');
        if (upper.at(i) < (digits ? u'0' : u'A') || upper.at(i) > last) {
            return {};
        }
    }
    return upper.left(6);
}

void setError(QString* error, const QString& text)
{
    if (error) {
        *error = text;
    }
}

QString lockOf(const QString& path)
{
    return path + QStringLiteral(".lock");
}

void protect(const QString& path)
{
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

bool createSchema(Database& db)
{
    const QByteArray stamp = "PRAGMA user_version=" + QByteArray::number(kSchemaVersion);
    return db.exec(kSchema) && (db.version() == kSchemaVersion || db.exec(stamp.constData()));
}

// Reads all of the file, so only for one that is in doubt. A missing one is good.
PathReportFile::State inspect(const QString& path, QString* error)
{
    using State = PathReportFile::State;
    if (!QFile::exists(path) || QFileInfo(path).size() == 0) {
        return State::Good;
    }
    Database db(path, SQLITE_OPEN_READWRITE);
    const int version = db.isOpen() ? db.version() : -1;
    if (version > kSchemaVersion) {
        setError(error, QStringLiteral("report history is from a newer version"));
        return State::Newer;
    }
    if (version == 0) {
        return State::Damaged;
    }
    if (version > 0) {
        Statement check(db.get(), "PRAGMA quick_check(1)");
        const int result = check.step();
        if (result == SQLITE_ROW) {
            return check.text(0) == QLatin1String("ok") ? State::Good : State::Damaged;
        }
    }
    setError(error, db.error());
    return db.state();
}

} // namespace

bool PathReportStore::Key::operator<(const Key& other) const
{
    return std::tie(hour, bandMeters, direction, ownCall, farCall, mode)
        < std::tie(other.hour, other.bandMeters, other.direction, other.ownCall,
                   other.farCall, other.mode);
}

bool PathReportStore::ReportKey::operator<(const ReportKey& other) const
{
    return std::tie(key, minute) < std::tie(other.key, other.minute);
}

bool PathReportStore::CoverageKey::operator<(const CoverageKey& other) const
{
    return std::tie(hour, kind, bandMeters, ownCall, mode)
        < std::tie(other.hour, other.kind, other.bandMeters, other.ownCall, other.mode);
}

PathReportStore::PathReportStore(QString filePath, int retentionDays, int maxRecords)
    : m_filePath(std::move(filePath))
    , m_retentionDays(std::clamp(retentionDays, 1, kMaxRetentionDays))
    , m_maxRecords(std::max(maxRecords, 1))
{
}

QString PathReportStore::defaultFilePath()
{
    return SettingsPaths::pathReportsPath();
}

QString PathReportStore::callFrom(const QString& text)
{
    const auto known = m_calls.constFind(text);
    if (known != m_calls.constEnd()) {
        return *known;
    }
    const QString call = normalizedCall(text);
    if (!call.isEmpty()) {
        if (m_calls.size() >= kMaxKnownCalls) {
            m_calls.clear();
        }
        m_calls.insert(text, call);
    }
    return call;
}

QString PathReportStore::modeFrom(const QString& text)
{
    const auto known = m_modes.constFind(text);
    if (known != m_modes.constEnd()) {
        return *known;
    }
    // An odd name is no reason to lose the report, so it only loses its mode.
    QString mode = text.trimmed().toUpper();
    const bool printable = std::ranges::all_of(
        mode, [](QChar c) { return c >= u' ' && c <= u'~'; });
    if (mode.size() > kMaxModeLength || !printable) {
        mode.clear();
    }
    if (m_modes.size() >= kMaxKnownModes) {
        m_modes.clear();
    }
    m_modes.insert(text, mode);
    return mode;
}

bool PathReportStore::normalize(Key& key, Value& value)
{
    key.mode = modeFrom(key.mode);
    key.ownCall = callFrom(key.ownCall);
    key.farCall = callFrom(key.farCall);
    value.locator = normalizedLocator(value.locator);
    const bool snrOk = !value.bestSnrDb
        || (*value.bestSnrDb >= kMinSnrDb && *value.bestSnrDb <= kMaxSnrDb);
    const bool directionOk = key.direction == PathReportDirection::HeardByFar
        || key.direction == PathReportDirection::HeardFar;
    return !key.ownCall.isEmpty() && !key.farCall.isEmpty() && key.ownCall != key.farCall
        && !value.locator.isEmpty() && snrOk && directionOk && key.hour > 0
        && std::ranges::find(kBands, key.bandMeters) != kBands.end()
        && value.minutes != 0 && (value.minutes & ~kMinuteMask) == 0;
}

PathReportStore::AddResult PathReportStore::merge(const Key& key, const Value& value)
{
    const auto [it, inserted] = m_records.try_emplace(key, value);
    if (inserted) {
        while (size() > m_maxRecords) {
            m_records.erase(m_records.begin());
        }
        return AddResult::Added;
    }

    Value& kept = it->second;
    Value merged = kept;
    merged.minutes |= value.minutes;
    if (value.bestSnrDb) {
        merged.bestSnrDb = std::max(kept.bestSnrDb.value_or(kMinSnrDb), *value.bestSnrDb);
    }
    if (value.locator.size() > kept.locator.size()) {
        merged.locator = value.locator;
    }
    if (merged.minutes == kept.minutes && merged.bestSnrDb == kept.bestSnrDb
        && merged.locator == kept.locator) {
        return AddResult::Duplicate;
    }
    kept = merged;
    return AddResult::Merged;
}

bool PathReportStore::inRange(qint64 epochSeconds, qint64 nowEpochSeconds) const
{
    return epochSeconds > 0 && epochSeconds <= nowEpochSeconds + kMaxClockSkewSeconds
        && epochSeconds >= nowEpochSeconds - m_retentionDays * 24 * kSecondsPerHour;
}

PathReportStore::AddResult PathReportStore::addReport(const PathReport& report,
                                                      qint64 nowEpochSeconds)
{
    if (!inRange(report.epochSeconds, nowEpochSeconds)) {
        return AddResult::Rejected;
    }
    Key key{report.epochSeconds / kSecondsPerHour, report.bandMeters, report.direction,
            report.ownCall, report.farCall, report.mode};
    Value value{report.farLocator,
                quint64{1} << (report.epochSeconds % kSecondsPerHour / 60), report.snrDb};
    if (!normalize(key, value)) {
        return AddResult::Rejected;
    }
    prune(nowEpochSeconds);
    const AddResult result = merge(key, value);
    if (result != AddResult::Duplicate) {
        // Only this report, not the record it went into: that may hold what
        // another copy of the app has deleted since.
        const int minute = static_cast<int>(report.epochSeconds % kSecondsPerHour / 60);
        const auto [it, inserted] = m_unsavedReports.try_emplace({key, minute}, value);
        if (!inserted) {
            it->second.bestSnrDb = std::max(it->second.bestSnrDb, value.bestSnrDb);
            if (value.locator.size() > it->second.locator.size()) {
                it->second.locator = value.locator;
            }
        }
        if (static_cast<int>(m_unsavedReports.size()) > m_maxRecords) {
            m_unsavedReports.erase(m_unsavedReports.begin());
        }
    }
    return result;
}

bool PathReportStore::addCoverage(const PathCoverage& coverage, qint64 nowEpochSeconds)
{
    const QString ownCall = callFrom(coverage.ownCall);
    if (ownCall.isEmpty() || !inRange(coverage.epochSeconds, nowEpochSeconds)) {
        return false;
    }
    const bool bandKnown = std::ranges::find(kBands, coverage.bandMeters) != kBands.end();
    prune(nowEpochSeconds);
    m_unsavedCoverage[{coverage.epochSeconds / kSecondsPerHour, static_cast<int>(coverage.kind),
                       bandKnown ? coverage.bandMeters : 0, ownCall, modeFrom(coverage.mode)}]
        |= quint64{1} << (coverage.epochSeconds % kSecondsPerHour / 60);
    return true;
}

void PathReportStore::prune(qint64 nowEpochSeconds)
{
    m_firstHour = nowEpochSeconds / kSecondsPerHour - m_retentionDays * 24;
    const auto drop = [this](auto& kept, const auto& hourOf) {
        while (!kept.empty() && hourOf(*kept.begin()) < m_firstHour) {
            kept.erase(kept.begin());
        }
    };
    drop(m_records, [](const auto& entry) { return entry.first.hour; });
    drop(m_unsavedReports, [](const auto& entry) { return entry.first.key.hour; });
    drop(m_unsavedCoverage, [](const auto& entry) { return entry.first.hour; });
}

QStringList PathReportStore::damagedFiles() const
{
    const QFileInfo info(m_filePath);
    QStringList paths;
    const QStringList names = info.dir().entryList(
        {info.fileName() + QStringLiteral(".damaged-*")}, QDir::Files | QDir::Hidden);
    for (const QString& name : names) {
        paths << info.dir().filePath(name);
    }
    return paths;
}

bool PathReportStore::pruneFiles(qint64 nowEpochSeconds, QString* error)
{
    const qint64 firstHour = nowEpochSeconds / kSecondsPerHour - m_retentionDays * 24;
    bool pruned = true;
    // Renaming keeps a file's time, so this is when it was last written.
    for (const QString& path : damagedFiles()) {
        QFile file(path);
        if (QFileInfo(path).lastModified().toSecsSinceEpoch() < firstHour * kSecondsPerHour
            && !file.remove()) {
            pruned = false;
            setError(error, file.errorString());
        }
    }
    if (!QFile::exists(m_filePath)) {
        return pruned;
    }
    Database db(m_filePath, SQLITE_OPEN_READWRITE);
    if (!db.isOpen() || db.version() != kSchemaVersion) {
        return pruned;  // load() and save() say what is wrong with it
    }
    {
        Statement old(db.get(), "SELECT EXISTS(SELECT 1 FROM reports WHERE hour < ?1)"
                                " OR EXISTS(SELECT 1 FROM coverage WHERE hour < ?1)");
        old.bind(1, firstHour);
        if (old.step() == SQLITE_ROW && old.number(0) == 0) {
            return pruned;
        }
    }
    if (!db.exec("PRAGMA secure_delete=ON") || !db.exec("BEGIN IMMEDIATE")
        || !deleteBefore(db.get(), firstHour) || !db.exec("COMMIT")) {
        setError(error, db.error());
        return false;
    }
    return pruned;
}

bool PathReportStore::clear(qint64 nowEpochSeconds, QString* error)
{
    if (!QDir().mkpath(QFileInfo(m_filePath).absolutePath())) {
        setError(error, QStringLiteral("cannot create the settings folder"));
        return false;
    }
    QLockFile lock(lockOf(m_filePath));
    if (!lock.tryLock(kBusyTimeoutMs)) {
        setError(error, QStringLiteral("the report history is busy"));
        return false;
    }
    // The file stays, or is made, because it tells other running copies of the
    // app about the deletion. One that is no history of this version goes first.
    const PathReportFile::State state = inspect(m_filePath, error);
    if (state == PathReportFile::State::Unreadable) {
        return false;
    }
    QStringList doomed = damagedFiles();
    if (state != PathReportFile::State::Good) {
        doomed << journalOf(m_filePath) << m_filePath;
    }
    bool gone = true;
    for (const QString& path : std::as_const(doomed)) {
        QFile file(path);
        if (file.exists() && !file.remove()) {
            gone = false;
            setError(error, file.errorString());
        }
    }
    const bool isNew = !QFile::exists(m_filePath);
    Database db(m_filePath, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    const qint64 number =
        1 + static_cast<qint64>(QRandomGenerator::global()->generate64() >> 2);
    const QByteArray mark = "INSERT INTO deletion VALUES(" + QByteArray::number(number) + ','
        + QByteArray::number(nowEpochSeconds / 60) + ')';
    if (!db.isOpen() || !db.exec("PRAGMA secure_delete=ON") || !db.exec("BEGIN IMMEDIATE")
        || !createSchema(db)
        || !db.exec("DELETE FROM reports; DELETE FROM coverage; DELETE FROM deletion")
        || !db.exec(mark.constData()) || !db.exec("COMMIT") || !db.exec("VACUUM")) {
        setError(error, db.error());
        return false;
    }
    if (isNew) {
        protect(m_filePath);
    }
    m_records.clear();
    m_unsavedReports.clear();
    m_unsavedCoverage.clear();
    m_rewrite = false;
    m_deletion = number;
    if (gone) {
        m_file = {};
    }
    return gone;
}

bool PathReportStore::load(qint64 nowEpochSeconds, QString* error)
{
    m_file = {};
    if (QFile::exists(m_filePath)) {
        m_file.state = read(error);
    }
    prune(nowEpochSeconds);
    return m_file.state == PathReportFile::State::Good;
}

PathReportFile::State PathReportStore::read(QString* error)
{
    using State = PathReportFile::State;
    // Writable, because SQLite may have to finish what a crash interrupted.
    Database db(m_filePath, SQLITE_OPEN_READWRITE);
    const auto fail = [&](State state, const QString& text) {
        setError(error, text);
        return state;
    };
    const int version = db.isOpen() ? db.version() : -1;
    if (version < 0) {
        return fail(db.state(), db.error());
    }
    if (version > kSchemaVersion) {
        return fail(State::Newer, QStringLiteral("report history is from a newer version"));
    }
    if (version == 0) {
        // An empty file is a new database; anything else is not ours.
        return QFileInfo(m_filePath).size() == 0
            ? State::Good
            : fail(State::Damaged, QStringLiteral("not a report history"));
    }

    bool deleted = false;
    if (!reconcile(db.get(), &deleted) || !readRows(db.get())) {
        const State state = db.state();
        m_deletion = kUnknownDeletion;
        return fail(state, db.error());
    }
    return State::Good;
}

bool PathReportStore::reconcile(sqlite3* db, bool* deleted)
{
    *deleted = false;
    qint64 number = 0;
    qint64 minute = 0;
    {
        // Files of the first builds have no such table.
        Statement table(db, "SELECT count(*) FROM sqlite_schema WHERE name = 'deletion'");
        if (table.step() != SQLITE_ROW) {
            return false;
        }
        if (table.number(0) > 0) {
            Statement last(db, "SELECT number, minute FROM deletion");
            const int result = last.step();
            if (result == SQLITE_ROW) {
                number = last.number(0);
                minute = last.number(1);
            } else if (result != SQLITE_DONE) {
                return false;
            }
        }
    }
    if (number == m_deletion) {
        return true;
    }
    *deleted = true;
    m_deletion = number;
    m_records.clear();
    m_rewrite = false;
    std::erase_if(m_unsavedReports, [minute](const auto& entry) {
        return entry.first.key.hour * 60 + entry.first.minute <= minute;
    });
    for (auto& [key, minutes] : m_unsavedCoverage) {
        const qint64 covered = std::clamp<qint64>(minute - key.hour * 60 + 1, 0, 60);
        minutes &= ~((quint64{1} << covered) - 1);
    }
    std::erase_if(m_unsavedCoverage, [](const auto& entry) { return entry.second == 0; });
    for (const auto& [pending, value] : m_unsavedReports) {
        merge(pending.key, value);
    }
    return true;
}

void PathReportStore::refresh()
{
    if (m_file.state != PathReportFile::State::Good || !QFile::exists(m_filePath)) {
        return;
    }
    Database db(m_filePath, SQLITE_OPEN_READWRITE);
    bool deleted = false;
    if (db.isOpen() && db.version() == kSchemaVersion && reconcile(db.get(), &deleted) && deleted
        && !readRows(db.get())) {
        m_deletion = kUnknownDeletion;  // so the next look reads it again
    }
}

bool PathReportStore::readRows(sqlite3* db)
{
    // Rows in the future are kept: a computer without a clock battery can load
    // this before its time is set. Newest first, so the oldest are left out if
    // there are too many.
    QVector<std::pair<Key, Value>> rows;
    int result = SQLITE_ERROR;
    {
        Statement select(db,
                         "SELECT hour, band, direction, own_call, far_call, mode, minutes, snr,"
                         " locator FROM reports ORDER BY hour DESC LIMIT ?1");
        select.bind(1, m_maxRecords);
        while ((result = select.step()) == SQLITE_ROW) {
            Key key{select.number(0), static_cast<int>(select.number(1)),
                    static_cast<PathReportDirection>(select.number(2)), select.text(3),
                    select.text(4), select.text(5)};
            Value value{select.text(8), static_cast<quint64>(select.number(6)), std::nullopt};
            if (!select.isNull(7)) {
                value.bestSnrDb = static_cast<int>(select.number(7));
            }
            if (normalize(key, value)) {
                rows.append({key, value});
            }
        }
    }
    if (result != SQLITE_DONE) {
        return false;
    }
    for (const auto& [key, value] : std::as_const(rows)) {
        merge(key, value);
    }
    return true;
}

bool PathReportStore::recover(QString* error)
{
    // Another copy of the app may have put the file right since this one looked.
    const PathReportFile::State state = inspect(m_filePath, error);
    m_rewrite = !m_records.empty();
    if (state == PathReportFile::State::Damaged) {
        m_deletion = 0;  // the new file knows of none
        return keepAside(error);
    }
    m_file.state = state;
    return state == PathReportFile::State::Good;
}

bool PathReportStore::keepAside(QString* error)
{
    const QString stem = m_filePath + QStringLiteral(".damaged-")
        + QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString name = stem;
    for (int next = 2; QFile::exists(name); ++next) {
        name = stem + QLatin1Char('-') + QString::number(next);
    }
    QFile file(m_filePath);
    if (!file.rename(name)) {
        setError(error, file.errorString());
        return false;
    }
    if (QFile::exists(journalOf(m_filePath))) {
        QFile::rename(journalOf(m_filePath), journalOf(name));
    }
    m_file.keptAs = QFileInfo(name).fileName();
    return true;
}

bool PathReportStore::save(QString* error)
{
    m_file.saveFailed = hasUnsaved() && !write(error);
    return !m_file.saveFailed;
}

bool PathReportStore::write(QString* error)
{
    QLockFile lock(lockOf(m_filePath));  // held only while a damaged file is replaced
    bool recovered = false;
    switch (m_file.state) {
    case PathReportFile::State::Unreadable:
    case PathReportFile::State::Newer:
        setError(error, QStringLiteral("the existing report history must not be changed"));
        return false;
    case PathReportFile::State::Damaged:
        if (m_file.keptAs.isEmpty()) {
            if (!lock.tryLock(kBusyTimeoutMs)) {
                setError(error, QStringLiteral("the report history is busy"));
                return false;
            }
            if (!recover(error)) {
                return false;
            }
            recovered = true;
        }
        break;
    case PathReportFile::State::Good:
        break;
    }
    if (!QDir().mkpath(QFileInfo(m_filePath).absolutePath())) {
        setError(error, QStringLiteral("cannot create the settings folder"));
        return false;
    }

    const bool isNew = !QFile::exists(m_filePath);
    Database db(m_filePath, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    const auto fail = [&] {
        setError(error, db.error());
        if (db.state() == PathReportFile::State::Damaged) {
            // Found only now, so the next save puts it aside.
            m_file.state = PathReportFile::State::Damaged;
            m_file.keptAs.clear();
        }
        return false;
    };
    if (!db.isOpen() || !db.exec("BEGIN IMMEDIATE")) {
        return fail();
    }
    if (isNew) {
        protect(m_filePath);
    }
    // Looked at again: another copy of the app may have written since the load.
    const int version = db.version();
    if (version > kSchemaVersion) {
        m_file.state = PathReportFile::State::Newer;
        setError(error, QStringLiteral("report history is from a newer version"));
        return false;
    }
    bool deleted = false;
    if (version < 0 || !createSchema(db) || !reconcile(db.get(), &deleted)
        || !writeRows(db.get()) || !db.exec("COMMIT")) {
        const bool failed = fail();
        if (deleted) {
            m_deletion = kUnknownDeletion;  // so the next save reads the file again
        }
        return failed;
    }
    m_unsavedReports.clear();
    m_unsavedCoverage.clear();
    m_rewrite = false;
    if ((deleted || recovered) && !readRows(db.get())) {
        m_deletion = kUnknownDeletion;
    }
    return true;
}

bool PathReportStore::writeRows(sqlite3* db) const
{
    Statement report(db, kSaveReport);
    const auto save = [&report](const Key& key, const Value& value) {
        report.bind(1, key.hour);
        report.bind(2, key.bandMeters);
        report.bind(3, static_cast<int>(key.direction));
        report.bind(4, key.ownCall);
        report.bind(5, key.farCall);
        report.bind(6, key.mode);
        report.bind(7, static_cast<qint64>(value.minutes));
        if (value.bestSnrDb) {
            report.bind(8, *value.bestSnrDb);
        }
        report.bind(9, value.locator);
        return report.run();
    };
    if (m_rewrite
        && !std::ranges::all_of(m_records, [&save](const auto& entry) {
               return save(entry.first, entry.second);
           })) {
        return false;
    }
    if (!std::ranges::all_of(m_unsavedReports, [&save](const auto& entry) {
            return save(entry.first.key, entry.second);
        })) {
        return false;
    }
    Statement coverage(db, kSaveCoverage);
    for (const auto& [key, minutes] : m_unsavedCoverage) {
        coverage.bind(1, key.hour);
        coverage.bind(2, key.kind);
        coverage.bind(3, key.bandMeters);
        coverage.bind(4, key.ownCall);
        coverage.bind(5, key.mode);
        coverage.bind(6, static_cast<qint64>(minutes));
        if (!coverage.run()) {
            return false;
        }
    }
    if (!deleteBefore(db, m_firstHour)) {
        return false;
    }
    Statement excess(db, "DELETE FROM reports WHERE rowid IN (SELECT rowid FROM reports"
                         " ORDER BY hour DESC LIMIT -1 OFFSET ?1)");
    excess.bind(1, m_maxRecords);
    return excess.run();
}

QString PathReportStore::latestOwnCall() const
{
    return m_records.empty() ? QString() : m_records.crbegin()->first.ownCall;
}

template <typename Visitor>
void PathReportStore::visit(const QString& ownCall, int bandMeters,
                            PathReportDirection direction, qint64 fromHour, qint64 toHour,
                            Visitor visitor) const
{
    const QString own = normalizedCall(ownCall);
    if (own.isEmpty()) {
        return;
    }
    // One seek per hour, so other bands in the hour cost nothing.
    auto it = m_records.lower_bound(Key{fromHour, bandMeters, direction, own, {}});
    while (it != m_records.end() && it->first.hour < toHour) {
        const Key& key = it->first;
        if (key.bandMeters == bandMeters && key.direction == direction
            && key.ownCall == own) {
            visitor(key, it->second);
            ++it;
            continue;
        }
        const Key wanted{key.hour, bandMeters, direction, own, {}};
        it = m_records.lower_bound(
            key < wanted ? wanted : Key{key.hour + 1, bandMeters, direction, own, {}});
    }
}

QVector<PathHourRecord> PathReportStore::records(const QString& ownCall, int bandMeters,
                                                 PathReportDirection direction,
                                                 qint64 fromHour, qint64 toHour) const
{
    QVector<PathHourRecord> found;
    visit(ownCall, bandMeters, direction, fromHour, toHour,
          [&found](const Key& key, const Value& value) {
              found.append({key.ownCall, key.farCall, value.locator, key.bandMeters,
                            key.hour, std::popcount(value.minutes), value.bestSnrDb,
                            key.direction, key.mode});
          });
    return found;
}

QVector<PathHourActivity> PathReportStore::activity(const QString& ownCall, int bandMeters,
                                                    PathReportDirection direction,
                                                    qint64 fromHour, qint64 toHour) const
{
    QVector<PathHourActivity> found;
    QString lastFar;  // a station's modes in one hour are neighbors
    visit(ownCall, bandMeters, direction, fromHour, toHour,
          [&found, &lastFar](const Key& key, const Value& value) {
              if (found.isEmpty() || found.last().hour != key.hour) {
                  found.append({key.hour, 0, 0});
                  lastFar.clear();
              }
              if (key.farCall != lastFar) {
                  lastFar = key.farCall;
                  ++found.last().farStations;
              }
              found.last().reports += std::popcount(value.minutes);
          });
    return found;
}

PathForecastHistory PathReportStore::forecastHistory(const QString& ownCall, double ownLat,
                                                     double ownLon, qint64 issueHour) const
{
    PathForecastHistory history;
    QHash<QString, int> indexOf;
    struct Place {
        QString locator;
        qint64 hour{0};
    };
    QVector<Place> places;  // of history.receivers: the longest locator, then the latest
    const qint64 fromHour = issueHour - PathForecastHistory::kHours;
    for (const int band : kForecastBands) {
        const qsizetype firstOfBand = history.airHours.size();
        visit(ownCall, band, PathReportDirection::HeardByFar, fromHour, issueHour,
              [&](const Key& key, const Value& value) {
                  if (history.airHours.size() == firstOfBand
                      || history.airHours.last().hour != key.hour) {
                      history.airHours.append({band, key.hour, 0});
                  }

                  const auto known = indexOf.constFind(key.farCall);
                  const int index = known != indexOf.constEnd()
                      ? *known
                      : static_cast<int>(places.size());
                  if (known == indexOf.constEnd()) {
                      indexOf.insert(key.farCall, index);
                      places.append({value.locator, key.hour});
                      history.receivers.append({key.farCall, 0.0, 0.0});
                  } else if (Place& place = places[index];
                             value.locator.size() > place.locator.size()
                             || (value.locator.size() == place.locator.size()
                                 && key.hour > place.hour)) {
                      place = {value.locator, key.hour};
                  }
                  std::optional<double> snrDb;
                  if (value.bestSnrDb) {
                      snrDb = *value.bestSnrDb;
                  }
                  // The model knows no modes: several from one station in one
                  // hour are neighbors here, and count as one report.
                  if (!history.reports.isEmpty()) {
                      PathForecastHistory::Report& last = history.reports.last();
                      if (last.receiver == index && last.bandMeters == band
                          && last.hour == key.hour) {
                          last.snrDb = std::max(last.snrDb, snrDb);
                          return;
                      }
                  }
                  ++history.airHours.last().listeners;
                  history.reports.append({index, band, key.hour, snrDb});
              });
    }

    // Drop the short paths and close the gaps they leave.
    QVector<PathForecastHistory::Receiver> kept;
    QVector<int> newIndex(history.receivers.size(), -1);
    for (int i = 0; i < history.receivers.size(); ++i) {
        PathForecastHistory::Receiver& receiver = history.receivers[i];
        if (MaidenheadLocator::toLatLon(places[i].locator, receiver.lat, receiver.lon)
            && PathForecastHistory::distanceKm(ownLat, ownLon, receiver.lat, receiver.lon)
                > PathForecastHistory::kMinDistanceKm) {
            newIndex[i] = static_cast<int>(kept.size());
            kept.append(receiver);
        }
    }
    history.receivers = kept;
    for (PathForecastHistory::Report& report : history.reports) {
        report.receiver = newIndex[report.receiver];
    }
    history.reports.removeIf(
        [](const PathForecastHistory::Report& report) { return report.receiver < 0; });
    return history;
}

} // namespace AetherSDR
