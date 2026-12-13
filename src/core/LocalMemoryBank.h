#pragma once

#include "core/backends/MemoryDelta.h"
#include "core/backends/MemoryRequest.h"
#include "models/MemoryEntry.h"

#include <optional>

#include <QDateTime>
#include <QMap>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

namespace AetherSDR {

// Client-side memory bank standing in for a radio that has no memory slots, so
// every memory path (dialog, browse panel, CSV, pan spots, `memory activate`)
// works unchanged. It answers the four commands (`memory create`, `memory set
// <idx> <kv...>`, `memory remove <idx>`, `memory apply <idx>`) locally in the
// same shape, decoded with MemoryWire::decodeStatus. One-way ownership: the bank
// returns a MemoryDelta; RadioModel applies it (0x7f -> ' ' decode,
// sanitisation, memoryChanged/memoryRemoved) and calls record() with the decoded
// MemoryEntry, which is persisted, so the JSON matches what the UI and CSV see.
class LocalMemoryBank : public QObject {
    Q_OBJECT

public:
    // The answer to one intercepted `memory …` command.
    struct CommandResult {
        // False means "not a command this bank owns" — the caller lets it take
        // its normal path rather than swallowing it.
        bool handled{false};

        // Response the client's callback receives. Non-zero code is a failure
        // and `body` is the reason, matching how a radio rejection reads.
        int code{0};
        QString body;

        // Apply through RadioModel so the cache and signals stay on one path.
        std::optional<MemoryDelta> delta;

        // >= 0 for `memory apply` — the slot the caller should recall onto the
        // active slice. There is no radio to do it for us.
        int recallIndex{-1};
    };

    explicit LocalMemoryBank(QObject* parent = nullptr);
    ~LocalMemoryBank() override;

    // The LEGACY import source (RFC #4603 PR 6: the bank lives in the
    // settings database now; the file is read once as a frozen import source
    // when no document exists). Defaults to LocalMemoryStore::defaultFilePath().
    // Setting it drops the loaded state so the next load() re-evaluates.
    void setFilePath(const QString& path);
    quint64 generation() const { return m_generation; }
    QString filePath() const { return m_filePath; }

    // Read the bank from disk. Idempotent: a second call without an intervening
    // setFilePath() is a no-op, so reconnecting does not re-read the file (and
    // cannot lose an unsaved edit made while disconnected).
    void load();
    bool isLoaded() const { return m_loaded; }
    // False when the file could not be understood, so edits are refused and the
    // file is never replaced. Distinct from isLoaded(), which only says the read
    // was attempted — see load().
    bool isWritable() const { return m_writable; }

    const QMap<int, MemoryEntry>& entries() const { return m_entries; }
    // Locate a row previously ingested from the same external source. The pair
    // is deliberately independent of the client slot number: native radio
    // channel numbers and CSV row numbers may collide with manual memories.
    int importedSlot(const QString& source, const QString& key) const;

    // Handle one `memory …` command. Returns handled=false for anything outside
    // the four verbs above.
    CommandResult handleCommand(const QString& command);

    struct EditResult {
        int code{0};
        QString message;
        int index{-1};
    };
    enum class SavePolicy { Debounced, BeforePublish };
    EditResult createEntry(const MemoryEntry& entry, SavePolicy policy = SavePolicy::Debounced);
    EditResult updateEntry(int index, const MemoryPatch& patch, SavePolicy policy = SavePolicy::Debounced);
    EditResult removeEntry(int index, SavePolicy policy = SavePolicy::Debounced);

    // RadioModel's post-decode view of a slot, and the authoritative one.
    void record(int index, const MemoryEntry& entry);
    void forget(int index);

    // Write now if anything is pending. Called on disconnect and at teardown so
    // the debounce window can never be the reason an edit is lost.
    // Returns false when pending edits could not be committed. Sync completion
    // must not confuse a decoded radio snapshot with a durably saved bank.
    bool flush();

    // Last file-write failure, empty when the last save succeeded. Surfaced so a
    // read-only config dir shows up as something other than memories that
    // quietly fail to come back.
    QString lastError() const { return m_lastError; }

    // A bank this large is a runaway import, not an operator's channel list.
    // Refusing past it keeps a loop bug from growing the file without bound.
    static constexpr int kMaxSlots = 10000;

signals:
    // A save failed. Emitted once per failure, not once per debounce tick.
    void saveFailed(const QString& error);

private:
    int allocateSlot() const;
    void scheduleSave();
    EditResult edit(int index, std::optional<MemoryEntry> entry, SavePolicy policy);
    bool persist(const QMap<int, MemoryEntry>& entries);
    bool foreignWriteDetected() const;

    quint64 m_generation{0};
    QString m_filePath;
    QMap<int, MemoryEntry> m_entries;
    QTimer m_saveTimer;
    QString m_lastError;
    // The read has been attempted (latches; nothing re-reads).
    bool m_loaded{false};
    // The stored bank (document or legacy file) was understood, so replacing
    // it wholesale is safe. False for a bank this build cannot read — see
    // load(), which explains why these must be two flags and not one.
    bool m_writable{true};
    bool m_dirty{false};
    // Compare the exact document, including rows without a savedAt stamp.
    QJsonObject m_seenDocument;
};

}  // namespace AetherSDR
