#include "core/LocalMemoryBank.h"

#include "core/AppSettings.h"
#include "core/LocalMemoryStore.h"
#include "core/LogManager.h"
#include "core/backends/MemoryWireCodec.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>

namespace AetherSDR {

namespace {

// Writes are coalesced: a CSV import runs create+set per record back to back,
// and rewriting the whole file on each one would turn a 500-channel import into
// 1000 file writes. Every path that could lose the window (disconnect,
// teardown) calls flush().
constexpr int kSaveDebounceMs = 750;

// Internal sentinel for a memory command the local bank rejected. Not a
// SmartSDR protocol response code — it just has to be non-zero, which is what
// the client's response callback reads as a failure, and distinguishable in a
// log. Numbered alongside kProfileLoadSuppressedCommandCode (0x50000061).
constexpr int kLocalMemoryError = 0x50000062;

}  // namespace

LocalMemoryBank::LocalMemoryBank(QObject* parent)
    : QObject(parent)
{
    m_filePath = LocalMemoryStore::defaultFilePath();
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kSaveDebounceMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &LocalMemoryBank::flush);
}

LocalMemoryBank::~LocalMemoryBank()
{
    flush();
}

void LocalMemoryBank::setFilePath(const QString& path)
{
    if (path == m_filePath)
        return;
    // Anything pending belongs to the OLD file — write it there before moving,
    // or switching paths (only tests do today) would silently discard it.
    flush();
    ++m_generation;
    m_filePath = path;
    m_loaded = false;
    m_entries.clear();
}

void LocalMemoryBank::load()
{
    if (m_loaded)
        return;

    // The document is the bank's home (RFC #4603 PR 6). The legacy file is a
    // one-time import source, consulted only while no document exists, and
    // left FROZEN afterwards — the document's existence is the migration
    // marker, matching the frozen-XML contract the settings store itself uses.
    int storedRowVersion = 0;
    using Status = AppSettings::FeatureReadStatus;
    Status status;
    const QJsonObject doc = AppSettings::instance().radioFeatureExact(
        LocalMemoryStore::documentFamily(), QString(),
        LocalMemoryStore::documentFeature(), &storedRowVersion, &status);

    LocalMemoryStore::ParseResult parsed;
    bool importedFromLegacy = false;
    if (storedRowVersion > LocalMemoryStore::kFormatVersion) {
        parsed.unreadable = true;
        parsed.errors << QStringLiteral("memory bank row schema %1 is newer than this build's %2")
                             .arg(storedRowVersion).arg(LocalMemoryStore::kFormatVersion);
    } else if (status == Status::Missing) {
        parsed = LocalMemoryStore::load(m_filePath);
        importedFromLegacy = parsed.overwritable() && !parsed.memories.isEmpty();
    } else if (status == Status::Present && !doc.isEmpty()) {
        parsed = LocalMemoryStore::parse(QJsonDocument(doc).toJson(QJsonDocument::Compact));
    } else {
        parsed.unreadable = true;
        parsed.errors << QStringLiteral("The memory bank document is unavailable or corrupt.");
    }
    m_entries = parsed.memories;
    m_dirty = false;

    // Two separate facts:
    //   m_loaded   - the read was ATTEMPTED (latches, so nothing re-reads; a
    //                re-read would wipe m_entries between commands).
    //   m_writable - the file was UNDERSTOOD, so replacing it is safe (a damaged
    //                file must not be overwritten by the empty bank).
    m_loaded = true;
    m_writable = parsed.overwritable();
    // Baseline for the concurrent-writer check in flush().
    m_seenDocument = doc;

    if (!parsed.ok()) {
        m_lastError = parsed.errors.join(QStringLiteral("; "));
        qCWarning(lcProtocol).noquote()
            << "LocalMemoryBank: problems reading the memory bank —" << m_lastError
            << (m_writable ? "(bank is still writable)"
                           : "(bank is READ-ONLY; edits will be refused)");
        return;
    }

    // Loading never guesses recallability or upgrades an existing document.
    // Experimental Icom imports did not preserve split/RPS metadata, so only
    // an explicit Sync with the corrected codec can safely repair those rows.

    if (importedFromLegacy) {
        // Claim the legacy channels into the document now, so the migration
        // is not contingent on the operator making an edit first. The legacy
        // file stays untouched as a downgrade snapshot.
        m_dirty = true;
        if (!flush()) { return; }
        qCInfo(lcProtocol).noquote()
            << "LocalMemoryBank: imported" << m_entries.size()
            << "memories from the legacy file" << m_filePath
            << "into the settings store (file left frozen)";
    }

    m_lastError.clear();
    qCInfo(lcProtocol).noquote()
        << "LocalMemoryBank: loaded" << m_entries.size() << "memories";
}

int LocalMemoryBank::allocateSlot() const
{
    // Lowest free index, so removing a channel and adding another reuses the
    // hole instead of growing the numbering forever. Matches how the slot
    // numbers read in the browse panel.
    int index = 0;
    while (m_entries.contains(index))
        ++index;
    return index;
}

int LocalMemoryBank::importedSlot(const QString& source, const QString& key) const
{
    if (source.isEmpty() || key.isEmpty()) {
        return -1;
    }
    for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it) {
        if (it->importSource == source && it->importKey == key) {
            return it.key();
        }
    }
    return -1;
}

LocalMemoryBank::EditResult LocalMemoryBank::createEntry(const MemoryEntry& entry, SavePolicy policy)
{
    load();
    if (!m_writable) { return {kLocalMemoryError, m_lastError, -1}; }
    if (!MemoryPatch::fromEntry(entry).valid()) {
        return {kLocalMemoryError, QStringLiteral("Invalid memory entry."), -1};
    }
    if (m_entries.size() >= kMaxSlots) {
        return {kLocalMemoryError, QStringLiteral("The memory bank is full."), -1};
    }
    const int index = allocateSlot();
    return edit(index, entry, policy);
}

LocalMemoryBank::EditResult LocalMemoryBank::updateEntry(int index, const MemoryPatch& patch, SavePolicy policy)
{
    load();
    if (!m_writable) { return {kLocalMemoryError, m_lastError, index}; }
    if (!patch.valid() || !m_entries.contains(index)) {
        return {kLocalMemoryError, QStringLiteral("Invalid memory update or unknown slot."), index};
    }
    return edit(index, patch.appliedTo(m_entries.value(index)), policy);
}

LocalMemoryBank::EditResult LocalMemoryBank::removeEntry(int index, SavePolicy policy)
{
    load();
    if (!m_writable) { return {kLocalMemoryError, m_lastError, index}; }
    if (index < 0) { return {kLocalMemoryError, QStringLiteral("Invalid memory slot."), index}; }
    return edit(index, std::nullopt, policy);
}

LocalMemoryBank::EditResult LocalMemoryBank::edit(int index, std::optional<MemoryEntry> entry,
                                                  SavePolicy policy)
{
    if (policy == SavePolicy::Debounced) {
        if (entry) { record(index, *entry); }
        else { forget(index); }
        return {0, {}, index};
    }

    // Keep an uncommitted bridge edit out of the live cache and any later
    // debounce retry. Include, but never discard, pending panel edits.
    auto staged = m_entries;
    if (entry) {
        entry->index = index;
        staged.insert(index, *entry);
    } else {
        staged.remove(index);
    }
    if (!persist(staged)) {
        return {kLocalMemoryError, QStringLiteral("persist_failed"), -1};
    }
    m_entries.swap(staged);
    m_saveTimer.stop();
    return {0, {}, index};
}

LocalMemoryBank::CommandResult LocalMemoryBank::handleCommand(const QString& command)
{
    CommandResult result;

    const QString trimmed = command.trimmed();
    if (!trimmed.startsWith(QLatin1String("memory ")))
        return result;

    const QString rest = trimmed.mid(7).trimmed();
    const QString verb = rest.section(QLatin1Char(' '), 0, 0);
    const QString tail = rest.section(QLatin1Char(' '), 1).trimmed();

    // The bank must be readable before it is written, or a create would
    // allocate slot 0 on top of an existing channel list.
    load();

    auto reject = [&result](const QString& reason) {
        result.handled = true;
        result.code = kLocalMemoryError;
        result.body = reason;
        return result;
    };

    // Refuse every write up front when the file could not be read, and say why.
    // Without this the command runs against an in-memory bank that flush() will
    // then decline to persist, so the operator sees an Add "succeed" and vanish
    // at restart. Naming the file is the point — the fix is theirs to make.
    if (!m_writable) {
        return reject(QString("The memory file at %1 could not be read, so it "
                              "will not be overwritten: %2")
                          .arg(m_filePath, m_lastError));
    }

    // The index argument for every verb that takes one.
    auto slotArgument = [&tail](bool* ok) {
        return tail.section(QLatin1Char(' '), 0, 0).toInt(ok);
    };

    if (verb == QLatin1String("create")) {
        if (m_entries.size() >= kMaxSlots) {
            return reject(QStringLiteral("The memory bank is full (%1 channels).")
                              .arg(kMaxSlots));
        }

        const int index = allocateSlot();
        MemoryEntry entry;
        entry.index = index;
        m_entries.insert(index, entry);
        scheduleSave();

        result.handled = true;
        result.code = 0;
        // The client parses this as the new slot id, exactly as it parses the
        // radio's create response.
        result.body = QString::number(index);
        result.delta = MemoryWire::decodeStatus(index, {});
        return result;
    }

    if (verb == QLatin1String("set")) {
        bool ok = false;
        const int index = slotArgument(&ok);
        if (!ok)
            return reject(QStringLiteral("The memory id isn't a number."));
        if (!m_entries.contains(index))
            return reject(QString("There is no memory in slot %1.").arg(index));

        const QString kvTail = tail.section(QLatin1Char(' '), 1).trimmed();
        const QMap<QString, QString> kvs = MemoryWire::parseKvTail(kvTail);
        if (kvs.isEmpty())
            return reject(QStringLiteral("The memory update had no fields to set."));

        result.handled = true;
        result.code = 0;
        // RadioModel applies this and calls record() with the decoded entry —
        // that is what reaches the file, not the wire-encoded text here.
        result.delta = MemoryWire::decodeStatus(index, kvs);
        return result;
    }

    if (verb == QLatin1String("remove")) {
        bool ok = false;
        const int index = slotArgument(&ok);
        if (!ok)
            return reject(QStringLiteral("The memory id isn't a number."));
        // Removing something already gone is not an error. The dialog's
        // create→set→remove cleanup path can arrive here after the slot went,
        // and failing it would report a cleanup problem that does not exist.
        forget(index);

        result.handled = true;
        result.code = 0;
        MemoryDelta delta;
        delta.index = index;
        delta.removed = true;
        result.delta = delta;
        return result;
    }

    if (verb == QLatin1String("apply")) {
        bool ok = false;
        const int index = slotArgument(&ok);
        if (!ok)
            return reject(QStringLiteral("The memory id isn't a number."));
        if (!m_entries.contains(index))
            return reject(QString("There is no memory in slot %1.").arg(index));

        result.handled = true;
        result.code = 0;
        // No radio-side apply exists — the caller recalls it onto the active
        // slice itself.
        result.recallIndex = index;
        return result;
    }

    // Some other `memory …` verb. Leave it alone rather than answering for it.
    return result;
}

void LocalMemoryBank::record(int index, const MemoryEntry& entry)
{
    if (index < 0)
        return;

    MemoryEntry stored = entry;
    stored.index = index;

    // The dialog re-asserts the kv-set it just sent (handleMemoryStatus), so an
    // unconditional insert would mark the bank dirty twice per edit.
    const auto existing = m_entries.constFind(index);
    if (existing != m_entries.constEnd() && existing.value() == stored)
        return;

    m_entries.insert(index, stored);
    scheduleSave();
}

void LocalMemoryBank::forget(int index)
{
    if (m_entries.remove(index) > 0)
        scheduleSave();
}

void LocalMemoryBank::scheduleSave()
{
    m_dirty = true;
    m_saveTimer.start();
}

bool LocalMemoryBank::flush()
{
    m_saveTimer.stop();
    if (!m_dirty) {
        return true;
    }

    return persist(m_entries);
}

bool LocalMemoryBank::persist(const QMap<int, MemoryEntry>& entries)
{
    // Not writable means load() could not understand the file — a version this
    // build cannot read, a foreign format id, or JSON it could not parse.
    // Writing would destroy it.
    if (!m_writable) {
        qCWarning(lcProtocol).noquote()
            << "LocalMemoryBank: refusing to overwrite an unreadable bank";
        return false;
    }

    // Best-effort conflict detection. A second instance may share this bank.
    if (foreignWriteDetected()) {
        m_lastError = QStringLiteral(
            "The memory bank was changed by another program or window since "
            "it was read. Nothing was saved, so neither copy is lost — reopen "
            "the memory panel to pick up the other changes.");
        qCWarning(lcProtocol).noquote() << "LocalMemoryBank:" << m_lastError;
        emit saveFailed(m_lastError);
        return false;
    }

    const QString savedAt =
        QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    const QJsonObject envelope =
        QJsonDocument::fromJson(LocalMemoryStore::serialize(entries, savedAt))
            .object();
    if (!AppSettings::instance().setRadioFeature(
            LocalMemoryStore::documentFamily(), QString(),
            LocalMemoryStore::documentFeature(),
            LocalMemoryStore::formatVersionFor(entries), envelope)) {
        m_lastError = QStringLiteral("the settings store refused the write");
        qCWarning(lcProtocol).noquote()
            << "LocalMemoryBank: save failed —" << m_lastError;
        emit saveFailed(m_lastError);
        return false;
    }

    m_dirty = false;
    m_lastError.clear();
    m_seenDocument = envelope;
    qCDebug(lcProtocol).noquote()
        << "LocalMemoryBank: saved" << entries.size() << "memories";
    return true;
}

bool LocalMemoryBank::foreignWriteDetected() const
{
    using Status = AppSettings::FeatureReadStatus;
    Status status;
    int version = 0;
    const QJsonObject current = AppSettings::instance().radioFeatureExact(
        LocalMemoryStore::documentFamily(), QString(), LocalMemoryStore::documentFeature(),
        &version, &status);
    // A deleted row has no remaining content to protect.
    if (status == Status::Missing) { return false; }
    return status != Status::Present || version > LocalMemoryStore::kFormatVersion
        || current.isEmpty() || current != m_seenDocument;
}

}  // namespace AetherSDR
