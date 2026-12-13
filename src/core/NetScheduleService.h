#pragma once

#include "models/NetEntry.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <functional>

namespace AetherSDR {

class NetScheduleService : public QObject {
    Q_OBJECT
public:
    static constexpr int kMaxInterval = 52;
    static constexpr int kFilterLimitHz = 12000;

    explicit NetScheduleService(const QString& path, QObject* parent = nullptr);
    const QList<NetEntry>& entries() const { return m_entries; }
    QJsonObject execute(const QString& action, const QJsonObject& params);
    // Dialog edits use the revision captured before opening a modal editor.
    QJsonObject write(const QString& action, NetEntry entry, QString expectedRevision = {});

    // Compare only the imported entries against the snapshot the user reviewed.
    // A changed target aborts the whole import, preserving unrelated concurrent edits.
    QJsonObject importEntries(QList<NetEntry> original, QList<NetEntry> merged);

Q_SIGNALS:
    void changed();

private:
    QString reload();
    QJsonObject withSchedule(bool writing, const std::function<QJsonObject()>& operation);
    QJsonObject executeCurrent(const QString& action, const QJsonObject& params);
    QJsonObject writeLocked(const QString& action, NetEntry entry, const QString& expectedRevision);
    QJsonObject importLocked(const QList<NetEntry>& original, const QList<NetEntry>& merged);
    QJsonObject commit(const QList<NetEntry>& proposed);
    int indexOf(const QString& id) const;
    QString m_path;
    QByteArray m_fileHash;
    QList<NetEntry> m_entries;
};

} // namespace AetherSDR
