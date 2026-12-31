#pragma once

#include <QString>

struct sqlite3;
struct sqlite3_stmt;

namespace AetherSDR {

// A small SQLite file with a schema of its own, for data that does not belong in
// the settings store. Implemented in SettingsDatabase.cpp, the only source that
// may include sqlite3.h. Not for settings: those go through AppSettings.
class SqliteFile {
public:
    enum class Mode { Existing, CreateIfMissing };
    static constexpr int kBusyTimeoutMs = 5000;

    // Opens for writing, because SQLite may have to finish what a crash interrupted.
    SqliteFile(const QString& path, Mode mode);
    ~SqliteFile();
    SqliteFile(const SqliteFile&) = delete;
    SqliteFile& operator=(const SqliteFile&) = delete;

    bool isOpen() const;
    bool exec(const char* sql);  // one or more statements, without their rows
    int version();               // PRAGMA user_version; -1 if it cannot be read
    // Both are about the last call that failed.
    QString error() const;
    // Not a database, a damaged one, or one without the expected tables. False
    // for what may pass, such as a file that is busy.
    bool isDamaged() const;

private:
    friend class SqliteStatement;
    sqlite3* m_db{nullptr};
};

class SqliteStatement {
public:
    enum class Step { Row, Done, Failed };

    // One that does not compile fails at its first step.
    SqliteStatement(SqliteFile& file, const char* sql);
    ~SqliteStatement();
    SqliteStatement(const SqliteStatement&) = delete;
    SqliteStatement& operator=(const SqliteStatement&) = delete;

    // Parameters count from 1. One that is not bound is NULL.
    void bind(int index, qint64 value);
    void bind(int index, const QString& text);
    Step step();
    bool run();  // to its end, ready to be bound again

    // Columns of the current row count from 0.
    qint64 number(int column) const;
    bool isNull(int column) const;
    QString text(int column) const;

private:
    sqlite3_stmt* m_stmt{nullptr};
};

} // namespace AetherSDR
