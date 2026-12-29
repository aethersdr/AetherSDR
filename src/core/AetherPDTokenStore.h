#pragma once

#include <QString>
#include <QtTypes>

#include <functional>

class QObject;

namespace AetherSDR {

// Per-radio AetherPD credentials use their own keychain slots and revisions.
// No Tailscale credential is read, replaced or deleted by this store.
class AetherPDTokenStore {
public:
    // First: serial/plan digest. Candidate: serial/installation identity.
    enum class Entry { Owner, First, Candidate, Removal };

    // Invoke on the application thread with a context on that thread.
    // Calls back with the stored token, or an empty
    // string when none is stored or the keychain is unavailable.
    static void load(const QString& radioSerial, QObject* context,
                     std::function<void(const QString&)> callback,
                     Entry entry = Entry::Owner);
    // An empty token deletes the entry. `done` (optional) runs on context's
    // thread with whether the token reached persistent storage and, if not,
    // why: losing the only admin token without a word is worse than saying so.
    static void save(const QString& radioSerial, const QString& token,
                     QObject* context = nullptr,
                     std::function<void(bool persisted, const QString& error)> done = {},
                     Entry entry = Entry::Owner);
    // Capture when adopting a token. Saves (including identical bytes), observed
    // backend changes and uncertain reads advance this process's revision.
    // The local revision is paired with the last observed persistent version.
    [[nodiscard]] static quint64 revision(const QString& radioSerial, Entry entry = Entry::Owner);
    // Retire only the token/revision pair still current in this process.
    // Retirement rechecks that version under the shared persistence authority.
    // True means deletion was requested, not that persistence succeeded.
    // An admitted request reports actual persistent removal through `done`.
    static bool clearIfCurrent(const QString& radioSerial, const QString& expectedToken,
                               quint64 expectedRevision, Entry entry = Entry::Owner,
                               QObject* context = nullptr, std::function<void(bool)> done = {});
    // Promote only after radio confirmation, against the exact keychain
    // observation and process revision. Never falls back to an unconditional save.
    static bool replaceIfCurrent(const QString& radioSerial, const QString& expectedToken,
                                 quint64 expectedRevision, const QString& replacement, QObject* context,
                                 std::function<void(bool persisted, const QString& error)> done,
                                 Entry entry = Entry::Owner);
    // Explicit verified-candidate adoption, or creation of its separate slot.
    // Requires an observed absence and refuses a competing backend primary.
    static bool createIfMissing(const QString& radioSerial, quint64 expectedRevision, const QString& token,
                                QObject* context, std::function<void(bool, const QString&)> done,
                                Entry entry = Entry::Owner);
    [[nodiscard]] static bool isDurableCurrent(const QString& radioSerial, const QString& token,
                                               quint64 expectedRevision, Entry entry = Entry::Owner);
    [[nodiscard]] static bool persistentStoreAvailable();
    // What a finished keychain read yields: the read, unless a save happened
    // while it ran, in which case that save's (newer) token, or none if the
    // save deleted it. Public for its test.
    [[nodiscard]] static QString pickLoadedToken(bool savedSinceReadStarted, const QString& read,
                                                 const QString& sessionNow);
};

}  // namespace AetherSDR
