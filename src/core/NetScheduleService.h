#pragma once

#include "models/NetEntry.h"

#include <QJsonObject>
#include <QList>
#include <QObject>

namespace AetherSDR {

class NetScheduleService : public QObject {
    Q_OBJECT
public:
    explicit NetScheduleService(const QString& path, QObject* parent = nullptr);
    const QList<NetEntry>& entries() const { return m_entries; }
    QJsonObject execute(const QString& action, const QJsonObject& params);
    // Dialog edits use the revision captured before opening a modal editor.
    QJsonObject write(const QString& action, NetEntry entry, const QString& expectedRevision = {});

    // Compare only the imported entries against the snapshot the user reviewed.
    // A changed target aborts the whole import, preserving unrelated concurrent edits.
    QJsonObject importEntries(const QList<NetEntry>& original, const QList<NetEntry>& merged);

Q_SIGNALS:
    void changed();

private:
    QJsonObject commit(const QList<NetEntry>& proposed);
    int indexOf(const QString& id) const;
    QString m_path;
    QString m_loadError;
    QList<NetEntry> m_entries;
};

} // namespace AetherSDR
