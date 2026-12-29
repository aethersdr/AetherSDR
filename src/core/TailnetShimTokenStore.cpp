#include "TailnetShimTokenStore.h"
#include "SettingsCredentialPolicy.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>

#ifdef HAVE_KEYCHAIN
#include "TailnetShimCredentialPersistence.h"
#endif

#include <utility>

namespace AetherSDR {

namespace {

QString keyFor(const QString& radioSerial, TailnetShimTokenStore::Entry entry)
{
    // One keychain entry per shim, per radio. A new shim adds a case here;
    // the entries are independent, so a token is never shared between them.
    switch (entry) {
    case TailnetShimTokenStore::Entry::Wspr:
        return QStringLiteral("AetherWSPR/AdminToken/") + radioSerial;
    case TailnetShimTokenStore::Entry::Ft8:
        return QStringLiteral("AetherFT8/AdminToken/") + radioSerial;
    case TailnetShimTokenStore::Entry::AetherPDFirst:
    case TailnetShimTokenStore::Entry::AetherPDOwnerCandidate: {
        const auto& type = entry == TailnetShimTokenStore::Entry::AetherPDFirst
            ? SettingsCredentialPolicy::kAetherPDFirstCredential : SettingsCredentialPolicy::kAetherPDOwnerCandidate;
        return SettingsCredentialPolicy::scopedCredentialKey(type,
            QString::fromLatin1(QCryptographicHash::hash(radioSerial.toUtf8(), QCryptographicHash::Sha256).toHex()));
    }
    case TailnetShimTokenStore::Entry::TailnetShim:
        break;
    }
    return QStringLiteral("TailnetShim/AdminToken/") + radioSerial;
}

// Session copy: always written, so a save followed at once by a load never
// races the keyring, and keychain-less builds still work until restart.
QHash<QString, QString>& sessionTokens()
{
    static QHash<QString, QString> tokens;
    return tokens;
}

// Bumped by every save, per entry: a keychain read that started before a
// save finishes after it, and must not put the older token back.
QHash<QString, quint64>& saveGenerations()
{
    static QHash<QString, quint64> generations;
    return generations;
}

QHash<QString, quint64>& credentialRevisions()
{
    static QHash<QString, quint64> revisions;
    return revisions;
}

#ifdef HAVE_KEYCHAIN
// A pending or failed write retains its session value. Once persistence is
// confirmed, each load consults the backend so other processes' changes count.
QHash<QString, bool>& sessionOverrides()
{
    static QHash<QString, bool> overrides;
    return overrides;
}

QHash<QString, QByteArray>& persistedVersions()
{
    static QHash<QString, QByteArray> versions;
    return versions;
}

QHash<QString, QByteArray>& persistedSelections()
{
    static QHash<QString, QByteArray> selections;
    return selections;
}

QSet<QString>& observedMissing()
{
    static QSet<QString> missing;
    return missing;
}

void conditionalWrite(const QString& key, const QString& expectedToken, const QString& replacement,
                      QObject* context, std::function<void(bool, const QString&)> done, bool creating)
{
    const QByteArray selection = persistedSelections().value(key);
    const quint64 generation = ++saveGenerations()[key];
    const quint64 revision = ++credentialRevisions()[key];
    sessionOverrides().insert(key, true);
    observedMissing().remove(key);
    const QPointer<QObject> guard(context);
    auto complete = [key, expectedToken, replacement, generation, revision, guard, hasContext = context != nullptr,
                     done = std::move(done)](tailnetshim::CredentialPersistence::Value result) {
        const bool current = saveGenerations().value(key) == generation && credentialRevisions().value(key) == revision
            && sessionTokens().value(key) == expectedToken;
        const bool persisted = result.error == tailnetshim::CredentialPersistence::Error::None
            && result.token == replacement && result.version.size() == 16 && result.selection.size() == 32;
        if (current) {
            ++credentialRevisions()[key];
            sessionOverrides().insert(key, false);
            if (persisted) {
                sessionTokens().insert(key, replacement);
                persistedVersions().insert(key, result.version);
                persistedSelections().insert(key, result.selection);
            } else {
                persistedVersions().remove(key);
                persistedSelections().remove(key);
            }
        }
        if (done && (!hasContext || guard)) {
            done(current && persisted, current && persisted ? QString()
                : QStringLiteral("owner credential changed or its replacement could not be confirmed; retain the saved candidate"));
        }
    };
    if (creating) {
        tailnetshim::CredentialPersistence::system().createIfMissing(key, replacement, std::move(complete));
    } else {
        tailnetshim::CredentialPersistence::system().compareAndWrite(key, expectedToken, selection, replacement, std::move(complete));
    }
}
#endif

}  // namespace

bool TailnetShimTokenStore::persistentStoreAvailable()
{
#ifdef HAVE_KEYCHAIN
    return true;
#else
    return false;
#endif
}

void TailnetShimTokenStore::save(const QString& radioSerial, const QString& token,
                                 QObject* context,
                                 std::function<void(bool persisted, const QString& error)> done,
                                 Entry entry)
{
    // Without a serial every radio would share one entry, and one radio's
    // token would be offered to another. Refuse, and say why.
    if (radioSerial.trimmed().isEmpty()) {
        if (done) {
            QTimer::singleShot(0, context ? context : QCoreApplication::instance(),
                               [done = std::move(done)] {
                done(false, QStringLiteral("the radio's serial number isn't known yet"));
            });
        }
        return;
    }
    const QString key = keyFor(radioSerial, entry);
    ++saveGenerations()[key];
    ++credentialRevisions()[key];
    if (token.isEmpty()) {
        sessionTokens().remove(key);
    } else {
        sessionTokens().insert(key, token);
    }
#ifdef HAVE_KEYCHAIN
    sessionOverrides().insert(key, true);
    const quint64 generation = saveGenerations().value(key);
    QPointer<QObject> guard(context);
    tailnetshim::CredentialPersistence::system().write(key, token,
                     [guard, key, generation, deleting = token.isEmpty(), hasContext = context != nullptr, done = std::move(done)](tailnetshim::CredentialPersistence::Value result) {
        using Error = tailnetshim::CredentialPersistence::Error;
        const bool ok = result.error == Error::None || (deleting && result.error == Error::Missing);
        if (!ok) {
            qWarning() << "TailnetShimTokenStore: keychain write failed:" << result.message;
        }
        if (saveGenerations().value(key) == generation) {
            sessionOverrides().insert(key, !ok);
            if (ok) {
                persistedVersions().insert(key, result.version);
                persistedSelections().insert(key, result.selection);
                if (deleting) { observedMissing().insert(key); }
                else { observedMissing().remove(key); }
            }
        }
        if (done && (!hasContext || guard)) {
            done(ok, ok ? QString() : result.message);
        }
    });
#else
    if (done) {
        QTimer::singleShot(0, context ? context : QCoreApplication::instance(), [done = std::move(done)] {
            done(false, QStringLiteral("this build has no system keychain support"));
        });
    }
#endif
}

quint64 TailnetShimTokenStore::revision(const QString& radioSerial, Entry entry)
{
    return credentialRevisions().value(keyFor(radioSerial, entry));
}

bool TailnetShimTokenStore::clearIfCurrent(const QString& radioSerial, const QString& expectedToken,
                                          quint64 expectedRevision, Entry entry, QObject* context,
                                          std::function<void(bool)> done)
{
    if (radioSerial.trimmed().isEmpty() || expectedToken.isEmpty()
        || sessionTokens().value(keyFor(radioSerial, entry)) != expectedToken
        || revision(radioSerial, entry) != expectedRevision) {
        return false;
    }
#ifdef HAVE_KEYCHAIN
    const QString key = keyFor(radioSerial, entry);
    if (sessionOverrides().value(key) || persistedVersions().value(key).size() != 16) { return false; }
    const quint64 generation = saveGenerations().value(key);
    const QPointer<QObject> guard(context);
    tailnetshim::CredentialPersistence::system().retire(key, expectedToken, persistedVersions().value(key),
        [key, expectedToken, expectedRevision, generation, guard, hasContext = context != nullptr, done = std::move(done)](tailnetshim::CredentialPersistence::Value result) {
        const bool removed = result.error == tailnetshim::CredentialPersistence::Error::Missing;
        if (saveGenerations().value(key) == generation && credentialRevisions().value(key) == expectedRevision
            && sessionTokens().value(key) == expectedToken) {
            ++credentialRevisions()[key];
            if (removed) {
                ++saveGenerations()[key];
                sessionTokens().remove(key);
                sessionOverrides().insert(key, false);
                observedMissing().insert(key);
            }
            persistedVersions().remove(key);
            persistedSelections().remove(key);
        }
        if (done && (!hasContext || guard)) { done(removed); }
    });
#else
    save(radioSerial, QString(), context, [done = std::move(done)](bool, const QString&) { if (done) { done(false); } }, entry);
#endif
    return true;
}

bool TailnetShimTokenStore::replaceIfCurrent(const QString& radioSerial, const QString& expectedToken,
                                            quint64 expectedRevision, const QString& replacement, QObject* context,
                                            std::function<void(bool, const QString&)> done, Entry entry)
{
    if (radioSerial.trimmed().isEmpty() || expectedToken.isEmpty() || replacement.isEmpty()
        || sessionTokens().value(keyFor(radioSerial, entry)) != expectedToken
        || revision(radioSerial, entry) != expectedRevision) {
        return false;
    }
#ifdef HAVE_KEYCHAIN
    const QString key = keyFor(radioSerial, entry);
    if (sessionOverrides().value(key) || persistedSelections().value(key).size() != 32) {
        return false;
    }
    conditionalWrite(key, expectedToken, replacement, context, std::move(done), false);
    return true;
#else
    Q_UNUSED(context)
    Q_UNUSED(done)
    Q_UNUSED(entry)
    return false;
#endif
}

bool TailnetShimTokenStore::createIfMissing(const QString& radioSerial, quint64 expectedRevision, const QString& token,
                                           QObject* context, std::function<void(bool, const QString&)> done, Entry entry)
{
    if (radioSerial.trimmed().isEmpty() || token.isEmpty() || !sessionTokens().value(keyFor(radioSerial, entry)).isEmpty()
        || revision(radioSerial, entry) != expectedRevision) { return false; }
#ifdef HAVE_KEYCHAIN
    const QString key = keyFor(radioSerial, entry);
    if (sessionOverrides().value(key) || !observedMissing().contains(key)) { return false; }
    conditionalWrite(key, {}, token, context, std::move(done), true);
    return true;
#else
    Q_UNUSED(context)
    Q_UNUSED(done)
    return false;
#endif
}

bool TailnetShimTokenStore::isDurableCurrent(const QString& radioSerial, const QString& token,
                                             quint64 expectedRevision, Entry entry)
{
#ifdef HAVE_KEYCHAIN
    const QString key = keyFor(radioSerial, entry);
    return !radioSerial.trimmed().isEmpty() && !token.isEmpty() && sessionTokens().value(key) == token
        && revision(radioSerial, entry) == expectedRevision && !sessionOverrides().value(key)
        && persistedVersions().value(key).size() == 16 && persistedSelections().value(key).size() == 32;
#else
    Q_UNUSED(radioSerial)
    Q_UNUSED(token)
    Q_UNUSED(expectedRevision)
    Q_UNUSED(entry)
    return false;
#endif
}

void TailnetShimTokenStore::load(const QString& radioSerial, QObject* context,
                                 std::function<void(const QString&)> callback, Entry entry)
{
    // As save() does: with no context the callback still runs, on the app.
    if (!context) {
        context = QCoreApplication::instance();
    }
    if (radioSerial.trimmed().isEmpty()) {
        // No serial, no entry to read: never another radio's token.
        QTimer::singleShot(0, context, [callback = std::move(callback)] { callback(QString()); });
        return;
    }
    const QString key = keyFor(radioSerial, entry);
    const QString session = sessionTokens().value(key);
#ifdef HAVE_KEYCHAIN
    if (session.isEmpty() || !sessionOverrides().value(key)) {
        const quint64 startedAt = saveGenerations().value(key);
        QPointer<QObject> guard(context);
        tailnetshim::CredentialPersistence::system().read(key,
                         [guard, key, startedAt, callback = std::move(callback)](tailnetshim::CredentialPersistence::Value result) {
            using Error = tailnetshim::CredentialPersistence::Error;
            QString read;
            if (result.error == Error::None) { read = result.token; }
            const bool savedSince = saveGenerations().value(key) != startedAt;
            const QString token = pickLoadedToken(savedSince, read, sessionTokens().value(key));
            if (!savedSince) {
                if (result.error == Error::None || result.error == Error::Missing) {
                    if (result.error == Error::Missing) { observedMissing().insert(key); }
                    else { observedMissing().remove(key); }
                    if (sessionTokens().value(key) != token || persistedVersions().value(key) != result.version
                        || persistedSelections().value(key) != result.selection) {
                        ++credentialRevisions()[key];
                    }
                    persistedVersions().insert(key, result.version);
                    persistedSelections().insert(key, result.selection);
                    if (token.isEmpty()) { sessionTokens().remove(key); }
                    else { sessionTokens().insert(key, token); }
                } else {
                    // An uncertain backend read cannot authorize retirement
                    // using a previously adopted process-local revision.
                    ++credentialRevisions()[key];
                    persistedVersions().remove(key);
                    persistedSelections().remove(key);
                    observedMissing().remove(key);
                }
                sessionOverrides().insert(key, false);
            }
            if (guard) {
                callback(token);
            }
        });
        return;
    }
#endif
    // Read when it runs, not now: a save in between is the newer token.
    QTimer::singleShot(0, context, [key, callback = std::move(callback)] {
        callback(sessionTokens().value(key));
    });
}

QString TailnetShimTokenStore::pickLoadedToken(bool savedSinceReadStarted, const QString& read,
                                               const QString& sessionNow)
{
    return savedSinceReadStarted ? sessionNow : read;
}

}  // namespace AetherSDR
