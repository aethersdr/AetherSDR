#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QString>
#include <functional>

namespace AetherSDR {
class RadioModel;
struct MemoryPatch;

class MemoryAutomation : public QObject {
    Q_OBJECT
public:
    using Reply = std::function<void(const QJsonObject&)>;
    explicit MemoryAutomation(RadioModel& model, QObject* parent = nullptr, int timeoutMs = 5000);
    ~MemoryAutomation() override;
    void cancelPending();
    void execute(const QString& action, const QJsonObject& params, const Reply& reply);

Q_SIGNALS:
    void retiring();

private:
    void dispatchWrite(const QString& action, const QJsonObject& params, const MemoryPatch& patch, int index,
                       const QJsonObject& original, const Reply& reply);
    QJsonObject store() const;
    QJsonObject entry(int index, const QString& storeId) const;
    RadioModel& m_model;
    const int m_timeoutMs;
    QString m_instance;
    QString m_currentStore;
    QSet<QString> m_pendingSlots;
    // -1 means allocation timed out before an index was known.
    QSet<int> m_unverifiedRadioSlots;
    QHash<QString, QPair<QJsonObject, QJsonObject>> m_creates;
};

} // namespace AetherSDR
