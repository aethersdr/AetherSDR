#include "SatelliteElementsStore.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>

namespace AetherSDR {

namespace {
constexpr int kTransferTimeoutMs = 20000;
}

QVector<SatelliteElementsStore::Source> SatelliteElementsStore::defaultSources()
{
    // AMSAT first (the amateur-satellite standard, and it names the newest
    // satellites); CelesTrak for those AMSAT lacks, and for the weather
    // satellites. Both publish the OMM form, which carries catalogue numbers
    // over 99999 that two-line sets cannot. CelesTrak is asked for CSV, the
    // smallest form it serves (RFC #8282 ruling, item 7).
    return {
        {QStringLiteral("amsat"),
         QUrl(QStringLiteral("https://orbdata.amsat.org/gpdata/AMSAT-GeneralPerturbations.json")),
         QStringLiteral("json")},
        {QStringLiteral("celestrak-amateur"),
         QUrl(QStringLiteral("https://celestrak.org/NORAD/elements/gp.php?GROUP=amateur&FORMAT=csv")),
         QStringLiteral("csv")},
        {QStringLiteral("celestrak-weather"),
         QUrl(QStringLiteral("https://celestrak.org/NORAD/elements/gp.php?GROUP=weather&FORMAT=csv")),
         QStringLiteral("csv")},
    };
}

SatelliteElementsStore::SatelliteElementsStore(QObject* parent)
    : QObject(parent)
{
    m_nam.setTransferTimeout(kTransferTimeoutMs);
}

void SatelliteElementsStore::setFolder(const QString& folder)
{
    m_folder = folder;
}

QString SatelliteElementsStore::userListPath() const
{
    return m_folder.isEmpty() ? QString() : QDir(m_folder).filePath(QStringLiteral("satellites.json"));
}

QString SatelliteElementsStore::pathFor(const Source& source) const
{
    return QDir(m_folder).filePath(QStringLiteral("elements-%1.%2").arg(source.name, source.suffix));
}

QString SatelliteElementsStore::refusalPathFor(const Source& source) const
{
    return QDir(m_folder).filePath(QStringLiteral("elements-%1.refused").arg(source.name));
}

QString SatelliteElementsStore::triedPathFor(const Source& source) const
{
    return QDir(m_folder).filePath(QStringLiteral("elements-%1.tried").arg(source.name));
}

void SatelliteElementsStore::noteTried(const Source& source, const QDateTime& now)
{
    m_tried.insert(source.name, now);
    if (m_folder.isEmpty()) {
        return;
    }
    QDir().mkpath(m_folder);
    QSaveFile file(triedPathFor(source));
    const QByteArray body = now.toUTC().toString(Qt::ISODate).toUtf8() + "\n";
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size() || !file.commit()) {
        qWarning() << "SatelliteElementsStore: could not record the try in" << m_folder;
    }
}

bool SatelliteElementsStore::fetchDue(bool refused, const QDateTime& copyAt, const QDateTime& triedAt,
                                      const QDateTime& now)
{
    if (refused) {
        return false;
    }
    if (copyAt.isValid() && copyAt.secsTo(now) < kRefreshHours * 3600) {
        return false;       // this one is still fresh, whatever the others are
    }
    if (triedAt.isValid() && triedAt.secsTo(now) < kRetryMinutes * 60) {
        return false;       // the sources ask not to be hammered
    }
    return true;
}

QVector<SatelliteElementsStore::Source> SatelliteElementsStore::dueSources(const QDateTime& now) const
{
    QVector<Source> due;
    if (m_folder.isEmpty()) {
        return due;
    }
    for (const Source& source : defaultSources()) {
        const QFileInfo copy(pathFor(source));
        QDateTime copyAt = copy.exists() ? copy.lastModified().toUTC() : QDateTime();
        // Elements that arrived this run count even if they could not be
        // saved: asking again would not save them either.
        const QDateTime received = m_received.value(source.name);
        if (received.isValid() && (!copyAt.isValid() || received > copyAt)) {
            copyAt = received;
        }
        // The later of this run's try and the one a previous run recorded.
        QDateTime triedAt = m_tried.value(source.name);
        QFile record(triedPathFor(source));
        if (record.open(QIODevice::ReadOnly)) {
            const QDateTime written = QDateTime::fromString(
                QString::fromLatin1(record.readLine(64).trimmed()), Qt::ISODate);
            // A time in the future is a damaged record or a changed clock: not believed.
            if (written.isValid() && written <= now && (!triedAt.isValid() || written > triedAt)) {
                triedAt = written;
            }
        }
        if (fetchDue(refused(source), copyAt, triedAt, now)) {
            due.append(source);
        }
    }
    return due;
}

bool SatelliteElementsStore::refused(const Source& source) const
{
    if (m_refusedNow.contains(source.url.toString(QUrl::FullyEncoded))) {
        return true;
    }
    if (m_folder.isEmpty()) {
        return false;
    }
    QFile file(refusalPathFor(source));
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    // First line: the address that was refused. A different address is a
    // different request, so the refusal no longer applies.
    const QByteArray address = file.readLine(4096).trimmed();
    return address == source.url.toString(QUrl::FullyEncoded).toUtf8();
}

QStringList SatelliteElementsStore::refusedHosts() const
{
    QStringList hosts;
    for (const Source& source : defaultSources()) {
        if (refused(source) && !hosts.contains(source.url.host())) {
            hosts.append(source.url.host());
        }
    }
    return hosts;
}

void SatelliteElementsStore::noteRefused(const Source& source, int httpStatus)
{
    m_refusedNow.insert(source.url.toString(QUrl::FullyEncoded));
    if (m_folder.isEmpty()) {
        return;
    }
    QDir().mkpath(m_folder);
    QSaveFile file(refusalPathFor(source));
    const QByteArray body = source.url.toString(QUrl::FullyEncoded).toUtf8() + "\n"
        + "HTTP " + QByteArray::number(httpStatus) + "\n"
        + "This address refused the request, so AetherSDR does not ask it again.\n"
        + "Delete this file to let it try once more.\n";
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size() || !file.commit()) {
        qWarning() << "SatelliteElementsStore: could not record the refusal in" << m_folder;
    }
}

SatelliteElementsStore::Outcome SatelliteElementsStore::outcomeOf(bool networkError, int httpStatus,
                                                                  const QByteArray& body)
{
    if (httpStatus == 403 || httpStatus == 404) {
        return Outcome::Refused;
    }
    if (networkError || !acceptable(body)) {
        return Outcome::TryLater;
    }
    return Outcome::Keep;
}

bool SatelliteElementsStore::acceptable(const QByteArray& body)
{
    return body.size() <= kMaxBytes && SatelliteLocal::parseElements(body).sets.size() >= kMinSets;
}

QVector<SatListEntry> SatelliteElementsStore::listFrom(const QByteArray& shippedJson, const QByteArray& userJson,
                                                       QString* userListError)
{
    const QVector<SatListEntry> shipped = SatelliteLocal::parseList(shippedJson);
    if (userJson.trimmed().isEmpty()) {
        return shipped;
    }
    QString error;
    const QVector<SatListEntry> user = SatelliteLocal::parseList(userJson, &error);
    if (!error.isEmpty()) {
        // A broken user file must not take the whole list away.
        if (userListError) {
            *userListError = error;
        }
        return shipped;
    }
    return SatelliteLocal::mergeLists(shipped, user);
}

QVector<SatListEntry> SatelliteElementsStore::list(QString* userListError) const
{
    QByteArray shipped;
    QFile bundled(QStringLiteral(":/satellites.json"));
    if (bundled.open(QIODevice::ReadOnly)) {
        shipped = bundled.readAll();
    }
    QByteArray user;
    QFile mine(userListPath());
    if (!m_folder.isEmpty() && mine.open(QIODevice::ReadOnly)) {
        user = mine.read(kMaxBytes);
    }
    return listFrom(shipped, user, userListError);
}

bool SatelliteElementsStore::load()
{
    m_elements = {};
    m_fetchedAt = {};
    if (m_folder.isEmpty()) {
        return false;
    }
    for (const Source& source : defaultSources()) {
        QFile file(pathFor(source));
        if (!file.open(QIODevice::ReadOnly)) {
            m_fetchedAt = {};       // one missing: a fetch is due
            continue;
        }
        const SatelliteLocal::ElementFile one = SatelliteLocal::parseElements(file.read(kMaxBytes));
        m_elements.sets += one.sets;
        m_elements.rejected += one.rejected;
        if (one.newestEpoch.isValid() && (!m_elements.newestEpoch.isValid() || one.newestEpoch > m_elements.newestEpoch)) {
            m_elements.newestEpoch = one.newestEpoch;
        }
    }
    // Due again when the OLDEST copy is old. A source that refused is never
    // fetched, so its missing copy does not make a fetch due.
    QDateTime oldest;
    bool all = true;
    for (const Source& source : defaultSources()) {
        if (refused(source)) {
            continue;
        }
        const QFileInfo info(pathFor(source));
        if (!info.exists()) {
            all = false;
            break;
        }
        const QDateTime at = info.lastModified().toUTC();
        if (!oldest.isValid() || at < oldest) {
            oldest = at;
        }
    }
    m_fetchedAt = all && oldest.isValid() ? oldest : QDateTime();
    return !m_elements.sets.isEmpty();
}

void SatelliteElementsStore::refreshIfDue(const QDateTime& now)
{
    if (m_folder.isEmpty() || m_pending > 0) {
        return;
    }
    const QVector<Source> due = dueSources(now);
    if (due.isEmpty()) {
        return;
    }
    m_lastError.clear();
    m_gotNew = false;
    QDir().mkpath(m_folder);
    for (const Source& source : due) {
        // Asked: not again inside kRetryMinutes this run, even if neither the
        // copy nor the record of the try can be written.
        m_tried.insert(source.name, now);
        QNetworkRequest request(source.url);
        request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("AetherSDR"));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::NoLessSafeRedirectPolicy);
        QNetworkReply* reply = m_nam.get(request);
        ++m_pending;
        // Stop a reply that is too long while it arrives, not after all of it
        // is in memory. finished() then sees a network error: try later.
        connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received, qint64 total) {
            if (received > kMaxBytes || total > kMaxBytes) {
                reply->abort();
            }
        });
        connect(reply, &QNetworkReply::finished, this, [this, source, reply]() { finished(source, reply); });
    }
}

void SatelliteElementsStore::finished(const Source& source, QNetworkReply* reply)
{
    reply->deleteLater();
    --m_pending;
    const bool networkError = reply->error() != QNetworkReply::NoError;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = networkError ? QByteArray() : reply->read(kMaxBytes + 1);
    const Outcome outcome = outcomeOf(networkError, status, body);
    if (outcome == Outcome::TryLater) {
        noteTried(source, QDateTime::currentDateTimeUtc());
    }
    if (outcome == Outcome::Refused) {
        noteRefused(source, status);
        m_gotNew = true;    // read the folder again: this source no longer makes a fetch due
        m_lastError = tr("%1 refused the request for orbit elements (HTTP %2). It will not be asked again.")
                          .arg(source.url.host()).arg(status);
    } else if (outcome == Outcome::TryLater && networkError) {
        m_lastError = tr("Could not fetch orbit elements from %1").arg(source.url.host());
    } else if (outcome == Outcome::TryLater) {
        m_lastError = tr("%1 did not send orbit elements").arg(source.url.host());
    } else {
        noteReceived(source, QDateTime::currentDateTimeUtc());
        QSaveFile file(pathFor(source));
        if (file.open(QIODevice::WriteOnly) && file.write(body) == body.size() && file.commit()) {
            m_gotNew = true;
            QFile::remove(triedPathFor(source));
        } else {
            m_lastError = tr("Could not save orbit elements in %1").arg(m_folder);
        }
    }
    if (m_pending == 0) {
        if (m_gotNew) {
            load();
        }
        emit changed();
    }
}

} // namespace AetherSDR
