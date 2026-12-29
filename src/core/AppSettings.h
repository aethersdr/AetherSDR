#pragma once

#include <functional>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QPair>
#include <QReadWriteLock>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <memory>
#include <optional>

class QLockFile;

namespace AetherSDR {

class SettingsDatabase;

// Client settings store, SQLite-backed (RFC #4603) at <config>/AetherSDR/AetherSDR.db
// (~/.config, ~/Library/Preferences, %LOCALAPPDATA%). Values are strings;
// booleans are "True"/"False". Reads/writes hit an in-memory cache and save()
// commits dirty rows in one transaction. Accessors are thread-safe, but save()
// does I/O: never call it from the audio callback. First launch imports the
// legacy XML store and keeps a credential-free downgrade snapshot. Credentials
// go to QtKeychain or the session vault.
class AppSettings {
public:
    static AppSettings& instance();

    // Load settings from disk. Called once at startup. Performs the one-time
    // XML -> SQLite import, integrity checks, and corruption recovery.
    void load();

    // Commit dirty keys to the database in one transaction.
    void save();

    // Replace one app-global row with edit(current file value) in a single write
    // transaction, for a row that several processes update. The file, not this
    // cache, supplies the current value (empty when absent). On failure the file
    // and the cache are unchanged and nothing is left to save later.
    bool updateAppRow(const QString& key, const std::function<QString(const QString&)>& edit);

    // Get/set top-level settings.
    QVariant value(const QString& key, const QVariant& defaultValue = {}) const;
    void setValue(const QString& key, const QVariant& val);
    void remove(const QString& key);
    bool contains(const QString& key) const;

    // Per-station settings (rows in station_settings keyed by station name).
    QVariant stationValue(const QString& key, const QVariant& defaultValue = {}) const;
    void setStationValue(const QString& key, const QVariant& val);
    void removeStationValue(const QString& key);

    // ── Radio-scoped feature documents (RFC #4603 proposals A/B) ─────────────
    // One versioned JSON document per (family, radio, feature) — Constitution
    // Principle V: one feature-owned object, one owner, one migration point.
    // Reads and writes go straight to the database under the I/O mutex (no
    // cache): documents are read at connect time and written debounced, and
    // a whole-document write IS the atomic feature update (rfoust review).
    // Read fallback: exact radio → family-wide (radioId "") → empty object.
    // schemaVersionOut receives the stored document version (0 when absent).
    QJsonObject radioFeature(const QString& family, const QString& radioId,
                             const QString& feature,
                             int* schemaVersionOut = nullptr) const;
    // Exact-row read — NO family-wide fallback. The write-side schema guard
    // must judge the row it is about to overwrite, not whatever the read
    // fallback resolves to (PR #4614 review).
    enum class FeatureReadStatus { Missing, Present, Corrupt, Unavailable };
    // Status distinguishes absence from a corrupt row or failed/closed store.
    // Exact reads report the raw schema even if JSON parsing fails.
    QJsonObject radioFeatureExact(const QString& family, const QString& radioId,
                                  const QString& feature,
                                  int* schemaVersionOut = nullptr,
                                  FeatureReadStatus* statusOut = nullptr) const;
    bool setRadioFeature(const QString& family, const QString& radioId,
                         const QString& feature, int schemaVersion,
                         const QJsonObject& doc);
    // Compare and replace inside one write transaction. nullopt expects a
    // missing row; an object expects that exact document and schema.
    bool compareAndSetRadioFeature(const QString& family, const QString& radioId,
                                  const QString& feature, int expectedSchema,
                                  const std::optional<QJsonObject>& expected,
                                  int schemaVersion, const QJsonObject& doc);
    bool removeRadioFeature(const QString& family, const QString& radioId,
                            const QString& feature);

    // Station name (defaults to "AetherSDR").
    QString stationName() const;
    void setStationName(const QString& name);

    // Key enumeration for diagnostics and the --config CLI (the settings
    // browser of RFC #4603 proposal D). Not for feature code — features own
    // their keys and never iterate the shared namespace.
    QStringList allKeysForDiagnostics() const;
    QStringList stationKeysForDiagnostics() const;
    // radio_settings rows as "family/radioId/feature@vN<TAB-side value>" pairs
    // for the sanitizer's dump — the third table is part of "the whole store"
    // (PR #4614 review).
    QList<QPair<QString, QString>> radioFeaturesForDiagnostics() const;
    // The same enumeration, structured — for the Settings Browser (RFC #4603
    // proposal D), which needs the scope coordinates as data, not a display
    // string. Same diagnostics-only contract as the accessors above.
    struct RadioFeatureEntry {
        QString family;
        QString radioId;        // "" = family-wide default row
        QString feature;
        int schemaVersion = 0;
        QString value;          // the JSON document, as stored
    };
    QList<RadioFeatureEntry> radioFeatureEntriesForDiagnostics() const;

    // True when the store accepts writes this session (loaded, not the
    // newer-schema read-only mode, not failed). The Settings Browser uses
    // this to disable its edit affordances instead of letting writes fail
    // one save() at a time.
    bool storeWritable() const;
    // Includes newer-schema read-only sessions; failed/unattempted loads are false.
    bool storeReadable() const;

    // Evidence-over-assertion verification reads: fetch the row from the
    // database FILE, not the cache. A failed save() deliberately keeps the
    // change in memory (dirty, for retry), so a cache re-read after save()
    // matches even when nothing was committed — only a file read proves
    // persistence (the --config set pattern; PR #4631 review). Returns
    // false when the row does not exist on disk.
    // readOk distinguishes an absent row (true) from a failed read.
    bool readAppRowFromDisk(const QString& key, QString& value, bool* readOk = nullptr) const;
    bool readStationRowFromDisk(const QString& key, QString& value) const;

    // Path of the settings database (the store this class persists to).
    QString filePath() const { return m_filePath; }
    // The frozen pre-SQLite XML snapshot (may not exist).
    QString legacyXmlPath() const;

    // Human-readable notice from load() when something a user should know
    // about happened (backup restored, newer schema opened read-only, changes
    // made by an older version not carried forward). Empty when clean.
    QString loadNotice() const;

    // ── Session credential vault ─────────────────────────────────────────────
    // Credentials are NEVER stored in the database. When the XML import (or a
    // no-keychain build) encounters one, it lands here — in memory, for this
    // process only. Features consume via take (one-shot) after which they own
    // writing it to the OS keychain.
    QString takeSessionCredential(const QString& keychainKey);
    void setSessionCredential(const QString& keychainKey, const QString& value);

    // GUI-client identity is persistent for ordinary reconnect/session restore,
    // but must be distinct for concurrently-running processes and automation
    // worktrees. Call once after load(), before constructing MainWindow.
    void initializeGuiClientIdentity();
    QString effectiveGuiClientId() const;
    QString persistentGuiClientId() const;
    QString effectiveStationName() const;
    QString automationIdentity() const;
    QString automationAgentName() const;
    bool guiClientIdentityIsTransient() const;
    bool rotatePersistentGuiClientId(const QString& reason);
    bool resolveLiveGuiClientIdCollision(const QString& otherStation);
    void recordPersistentGuiClientIdReply(const QString& clientId);

    // Clear all loaded settings from memory without writing anything back out.
    void reset();

    // Migrate from old QSettings (INI format) on a genuine first launch.
    void migrateFromQSettings();

    // Checkpoint + close the database and write a bounded pre-reset backup.
    // Reset Settings must call this before deleting store files (Windows holds
    // the files locked while a connection is open). Returns the backup path,
    // or an empty string if the backup could not be written.
    QString shutdownForReset();

private:
    enum class LoadState {
        NotAttempted,
        ReadyToSave,
        ReadOnly,   // newer-schema database — reads work, writes refused
        Failed,
    };

    AppSettings();
    ~AppSettings();
    AppSettings(const AppSettings&) = delete;
    AppSettings& operator=(const AppSettings&) = delete;

    // One-time path migration for the legacy XML file (Windows/macOS
    // triple-nesting). Still needed: the import reads the XML from the
    // canonical location.
    void migrateSettingsPath();

    // XML -> SQLite import. Returns true when the database was stamped.
    bool importLegacyXml(QMap<QString, QString> settings,
                         QMap<QString, QString> stationSettings,
                         const QString& stationName,
                         const QString& sourcePath,
                         const QString& sourceHash);
    // Divert every known credential out of the parsed XML into the session
    // vault (and on to the keychain) so it never reaches the database.
    void extractCredentials(QMap<QString, QString>& settings);
    void persistVaultToKeychain();
    void scrubLegacyXmlArtifacts();

    void quarantineCorruptStore();
    bool restoreNewestVerifiedBackup();
    QString writeRollingBackup(const QString& tag);
    void pruneBackups(const QString& tag, int keep);

    // Populate the cache from an open, stamped database.
    bool loadFromDatabase();

    QString m_filePath;                          // database path
    std::unique_ptr<SettingsDatabase> m_db;

    mutable QReadWriteLock m_lock;               // guards every field below
    QMap<QString, QString> m_settings;           // top-level key=value cache
    QMap<QString, QString> m_stationSettings;    // per-station key=value cache
    QSet<QString> m_dirtyKeys;
    QSet<QString> m_dirtyStationKeys;
    QString m_stationName{"AetherSDR"};
    QString m_stationRenamedFrom;                // pending station-row move
    QMap<QString, QString> m_sessionCredentials; // keychain key -> secret
    QString m_loadNotice;
    LoadState m_loadState{LoadState::NotAttempted};

    mutable QMutex m_saveMutex;                  // serializes save()/import/feature-doc I/O

    std::unique_ptr<QLockFile> m_guiClientLock;
    QString m_persistentGuiClientId;
    QString m_effectiveGuiClientId;
    QString m_effectiveStationName;
    QString m_automationIdentity;
    QString m_automationAgentName;
    bool m_guiClientIdentityInitialized{false};
    bool m_guiClientIdentityTransient{false};
};

} // namespace AetherSDR
