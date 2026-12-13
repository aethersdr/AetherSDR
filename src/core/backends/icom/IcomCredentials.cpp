#include "core/SettingsCredentialPolicy.h"
#include "core/backends/icom/IcomCredentials.h"

#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QTimer>
#include <QMap>
#include <QRegularExpression>
#include <QtGlobal>

#include <utility>
#include <vector>

#ifdef HAVE_KEYCHAIN
#include <qt6keychain/keychain.h>
#endif

namespace AetherSDR {
namespace {

Q_LOGGING_CATEGORY(lcIcomCred, "aether.icom.cred")

// Same service every other AetherSDR credential uses, so one keychain entry
// group holds them all.
constexpr const char* kKeychainService = "AetherSDR";
constexpr const char* kKeychainKey     = "icom_password";

// Guarded because the connect path reads it from RadioModel's thread while the
// keychain callback writes it from wherever the job completed.
QMutex g_mutex;
QString g_sessionPassword;
QMap<QString, QString> g_connectionPasswords;

#ifdef HAVE_KEYCHAIN
struct PendingLoad {
    QPointer<QObject> context;
    std::function<void(const QString&)> callback;
};

bool g_loadInFlight{false};
std::vector<PendingLoad> g_pendingLoads;
#endif

}  // namespace

void IcomCredentials::loadForConnection(const QString& id, QObject* context,
                                        std::function<void(const QString&)> callback)
{
    if (id.isEmpty()) { load(context, std::move(callback)); return; }
    static const QRegularExpression valid(QStringLiteral("^[a-f0-9]{64}$"));
    if (!context) { return; }
    if (!valid.match(id).hasMatch()) {
        QTimer::singleShot(0, context, [callback = std::move(callback)] { callback({}); });
        return;
    }
    QString cached;
    {
        const QMutexLocker lock(&g_mutex);
        cached = g_connectionPasswords.value(id);
    }
    if (!cached.isEmpty()) {
        QTimer::singleShot(0, context, [callback = std::move(callback), cached] { callback(cached); });
        return;
    }
#ifdef HAVE_KEYCHAIN
    auto* job = new QKeychain::ReadPasswordJob(QLatin1String(kKeychainService));
    job->setAutoDelete(true);
    job->setKey(SettingsCredentialPolicy::icomCredentialKey(id));
    job->setInsecureFallback(false);
    QObject::connect(job, &QKeychain::Job::finished, context, [id, callback = std::move(callback)](QKeychain::Job* job) {
        const QString value = job->error() == QKeychain::NoError
            ? static_cast<QKeychain::ReadPasswordJob*>(job)->textData() : QString();
        if (!value.isEmpty()) {
            const QMutexLocker lock(&g_mutex);
            g_connectionPasswords[id] = value;
        }
        callback(value);
    });
    job->start();
#else
    QTimer::singleShot(0, context, [callback = std::move(callback)] { callback({}); });
#endif
}

void IcomCredentials::saveForConnection(const QString& id, const QString& password)
{
    static const QRegularExpression valid(QStringLiteral("^[a-f0-9]{64}$"));
    if (!valid.match(id).hasMatch() || password.isEmpty()) { return; }
    {
        const QMutexLocker lock(&g_mutex);
        g_connectionPasswords[id] = password;
    }
#ifdef HAVE_KEYCHAIN
    auto* job = new QKeychain::WritePasswordJob(QLatin1String(kKeychainService));
    job->setAutoDelete(true);
    job->setKey(SettingsCredentialPolicy::icomCredentialKey(id));
    job->setInsecureFallback(false);
    job->setTextData(password);
    QObject::connect(job, &QKeychain::Job::finished, job, [](QKeychain::Job* job) {
        if (job->error() != QKeychain::NoError) { qCWarning(lcIcomCred) << "saved connection credential write failed:" << job->errorString(); }
    });
    job->start();
#endif
}

void IcomCredentials::load(QObject* context, std::function<void(const QString&)> callback)
{
#ifdef HAVE_KEYCHAIN
    if (context == nullptr) {
        qCWarning(lcIcomCred) << "cannot load a credential without a callback context";
        return;
    }

    bool startRead = false;
    {
        QMutexLocker lock(&g_mutex);
        g_pendingLoads.push_back({context, std::move(callback)});
        if (!g_loadInFlight) {
            g_loadInFlight = true;
            startRead = true;
        }
    }

    // Several startup paths can ask for the Icom password before the first
    // asynchronous read completes. A new ad-hoc-signed macOS build may need
    // operator approval for that item; issuing one job per caller turns the
    // legitimate authorization challenge into several identical prompts.
    if (!startRead) {
        return;
    }

    auto* job = new QKeychain::ReadPasswordJob(QLatin1String(kKeychainService));
    job->setAutoDelete(true);
    job->setKey(QLatin1String(kKeychainKey));
    QObject::connect(job, &QKeychain::Job::finished, job,
                     [](QKeychain::Job* j) {
        QString value;
        if (j->error() == QKeychain::NoError) {
            value = static_cast<QKeychain::ReadPasswordJob*>(j)->textData();
        } else if (j->error() != QKeychain::EntryNotFound) {
            // EntryNotFound is the ordinary first-run case and not worth a
            // warning; anything else means the keyring is there and refused us,
            // which the operator may need to act on.
            qCWarning(lcIcomCred) << "keychain read failed:" << j->errorString();
        }

        std::vector<PendingLoad> pending;
        {
            QMutexLocker lock(&g_mutex);
            if (j->error() == QKeychain::NoError) {
                g_sessionPassword = value;
            }
            g_loadInFlight = false;
            pending = std::move(g_pendingLoads);
            g_pendingLoads.clear();
        }

        // A context object both selects the callback thread and makes delivery
        // mortal: Qt drops the functor if its receiver was destroyed while the
        // keychain dialog was open.
        for (PendingLoad& request : pending) {
            if (!request.context) {
                continue;
            }
            QTimer::singleShot(
                0, request.context,
                [callback = std::move(request.callback), value] {
                    callback(value);
                });
        }
    });
    job->start();
#else
    Q_UNUSED(context);
    callback(cachedSessionPassword());
#endif
}

void IcomCredentials::save(const QString& password)
{
    // Prime the cache FIRST, unconditionally. The keychain job is async, and a
    // connect issued in the same breath as the save would otherwise race it and
    // authenticate with an empty password.
    setSessionPassword(password);

#ifdef HAVE_KEYCHAIN
    if (password.isEmpty()) {
        // DELETE rather than storing an empty string: "the operator cleared the
        // field" and "the operator has a blank password" are different states,
        // and storing the latter would silently re-supply a blank on next load.
        auto* job = new QKeychain::DeletePasswordJob(QLatin1String(kKeychainService));
        job->setAutoDelete(true);
        job->setKey(QLatin1String(kKeychainKey));
        job->start();
        return;
    }
    auto* job = new QKeychain::WritePasswordJob(QLatin1String(kKeychainService));
    job->setAutoDelete(true);
    job->setKey(QLatin1String(kKeychainKey));
    job->setTextData(password);
    QObject::connect(job, &QKeychain::Job::finished, job, [](QKeychain::Job* j) {
        if (j->error() != QKeychain::NoError)
            qCWarning(lcIcomCred) << "keychain save failed:" << j->errorString();
    });
    job->start();
#else
    qCWarning(lcIcomCred)
        << "Icom password kept for this session only: built without QtKeychain";
#endif
}

QString IcomCredentials::cachedSessionPassword()
{
    QMutexLocker lock(&g_mutex);
    return g_sessionPassword;
}

QString IcomCredentials::environmentPassword()
{
    return qEnvironmentVariable("AETHER_ICOM_PASSWORD");
}

QString IcomCredentials::sessionPassword()
{
    if (const QString cached = cachedSessionPassword(); !cached.isEmpty()) {
        return cached;
    }
    // HEADLESS FALLBACK. An automation or CI launch has no dialog to type into
    // and, on a build without QtKeychain, nothing persisted either — so the
    // bridge's connect verb had no way to authenticate and `connect ip <host>
    // icom` could only ever fail.
    //
    // An environment variable rather than a bridge argument on purpose: bridge
    // commands are echoed into the app log ring, and a password in the log is
    // exactly the exposure the keychain policy exists to avoid.
    return environmentPassword();
}

void IcomCredentials::setSessionPassword(const QString& password)
{
    QMutexLocker lock(&g_mutex);
    g_sessionPassword = password;
}

void IcomCredentials::clearSession()
{
    QMutexLocker lock(&g_mutex);
    g_sessionPassword.clear();
}

bool IcomCredentials::persistentStoreAvailable()
{
#ifdef HAVE_KEYCHAIN
    return true;
#else
    return false;
#endif
}

}  // namespace AetherSDR
