#pragma once

#include "SatelliteLocal.h"

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVector>

class QNetworkReply;

namespace AetherSDR {

// Orbit elements for working satellite passes out: fetched from public
// amateur-satellite sources, kept in a folder, and read from there when there
// is no network. It only ever downloads public element files; it sends nothing
// about the station or the radio.
class SatelliteElementsStore : public QObject {
    Q_OBJECT

public:
    struct Source {
        QString name;       // also names the cache file
        QUrl url;
        QString suffix;     // of the cache file: "json" or "csv"
    };
    static QVector<Source> defaultSources();

    explicit SatelliteElementsStore(QObject* parent = nullptr);

    void setFolder(const QString& folder);
    QString folder() const { return m_folder; }
    QString userListPath() const;

    // Everything in the folder, newest set winning later (SatelliteLocal picks).
    SatelliteLocal::ElementFile elements() const { return m_elements; }
    // The shipped list with the user's file merged over it.
    QVector<SatListEntry> list(QString* userListError = nullptr) const;
    // Pure: the same, from the two files' contents. A user file that cannot
    // be read is reported and leaves the shipped list as it is.
    static QVector<SatListEntry> listFrom(const QByteArray& shipped, const QByteArray& user,
                                          QString* userListError = nullptr);
    // When the oldest copy was saved. Invalid while any source that has not
    // refused has no copy. For showing the age; what is fetched is decided
    // for each source by dueSources().
    QDateTime fetchedAt() const { return m_fetchedAt; }
    QString lastError() const { return m_lastError; }

    // Reads the folder. Returns true if anything usable was there.
    bool load();
    // Downloads each source whose own copy is older than kRefreshHours (or
    // absent). A source with a fresh copy is left alone whatever the others do.
    void refreshIfDue(const QDateTime& now);
    // Pure: is one source to be asked now? `copyAt` is when its copy was
    // saved and `triedAt` when it was last asked without success; either may
    // be invalid (no copy, never failed).
    static bool fetchDue(bool refused, const QDateTime& copyAt, const QDateTime& triedAt, const QDateTime& now);
    // The sources refreshIfDue(now) would ask. Reads the folder, sends nothing.
    QVector<Source> dueSources(const QDateTime& now) const;
    // A try that brought no elements. Written beside the cache, so that a
    // restart does not ask again inside kRetryMinutes.
    void noteTried(const Source& source, const QDateTime& now);
    QString triedPathFor(const Source& source) const;
    // Elements arrived from this source. Remembered for this run, so that a
    // copy that cannot be saved is not downloaded again every kRetryMinutes.
    void noteReceived(const Source& source, const QDateTime& now) { m_received.insert(source.name, now); }
    bool busy() const { return m_pending > 0; }

    // A body is accepted only if it holds at least this many readable sets:
    // a source that is down answers with a short error page, not elements.
    static constexpr int kMinSets = 5;
    static constexpr int kRefreshHours = 12;
    static constexpr int kRetryMinutes = 30;
    static constexpr qint64 kMaxBytes = 8 * 1024 * 1024;
    // Pure: would this body be kept?
    static bool acceptable(const QByteArray& body);

    // What to do with one reply. Pure.
    enum class Outcome {
        Keep,       // element sets: save them
        TryLater,   // no answer, or an answer without elements: ask again after kRetryMinutes
        Refused,    // HTTP 403 or 404: this address is not asked again
    };
    static Outcome outcomeOf(bool networkError, int httpStatus, const QByteArray& body);

    // CelesTrak's usage policy blocks a client that keeps asking for an
    // address that answers 403 or 404. A refusal is therefore written beside
    // the cache and outlives a restart; it ends only when the source's address
    // changes (a new release) or the operator deletes the file.
    bool refused(const Source& source) const;
    // The hosts of the sources that have refused. Reads the folder.
    QStringList refusedHosts() const;
    void noteRefused(const Source& source, int httpStatus);
    QString pathFor(const Source& source) const;
    QString refusalPathFor(const Source& source) const;

signals:
    void changed();     // new elements are in elements()

private:
    void finished(const Source& source, QNetworkReply* reply);

    QNetworkAccessManager m_nam;
    QString m_folder;
    SatelliteLocal::ElementFile m_elements;
    QDateTime m_fetchedAt;
    QHash<QString, QDateTime> m_tried;     // by source name: asked, this run
    // Kept in memory as well as beside the cache, so that a folder that
    // cannot be written does not make this run forget them.
    QHash<QString, QDateTime> m_received;  // by source name: elements arrived, this run
    QSet<QString> m_refusedNow;            // addresses that refused, this run
    QString m_lastError;
    int m_pending{0};
    bool m_gotNew{false};
};

} // namespace AetherSDR
