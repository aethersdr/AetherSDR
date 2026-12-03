#include "models/MemoryAutomation.h"
#include "core/AppSettings.h"
#include "models/RadioModel.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <cmath>
#include <limits>

namespace AetherSDR {
namespace {
struct Field {
    QString key;
    std::function<QJsonValue(const MemoryEntry&)> read;
    std::function<bool(const QJsonValue&, MemoryPatch&)> patch;
    std::function<bool(const MemoryDelta&)> observed;
};

template <bool Hertz = false, typename T>
Field field(const char* name, T MemoryEntry::* member, std::optional<T> MemoryPatch::* setter,
            std::optional<T> MemoryDelta::* status)
{
    return {QString::fromLatin1(name),
            [member](const MemoryEntry& e) -> QJsonValue {
                if constexpr (Hertz) {
                    return static_cast<qint64>(std::llround(e.*member * 1e6));
                }
                return e.*member;
            },
            [setter](const QJsonValue& value, MemoryPatch& p) {
                if constexpr (std::is_same_v<T, QString>) {
                    if (!value.isString()) {
                        return false;
                    }
                    p.*setter = value.toString();
                } else if constexpr (std::is_same_v<T, bool>) {
                    if (!value.isBool()) {
                        return false;
                    }
                    p.*setter = value.toBool();
                } else {
                    const double n = value.toDouble();
                    if (!value.isDouble() || !std::isfinite(n)) {
                        return false;
                    }
                    if constexpr (std::is_same_v<T, int>) {
                        if (std::floor(n) != n || n < std::numeric_limits<int>::min() ||
                            n > std::numeric_limits<int>::max()) {
                            return false;
                        }
                    }
                    if (Hertz && (std::floor(n) != n || n < 0 || n > 9007199254740991.0)) {
                        return false;
                    }
                    p.*setter = static_cast<T>(Hertz ? n / 1e6 : n);
                }
                return true;
            },
            [status](const MemoryDelta& delta) { return (delta.*status).has_value(); }};
}

const QList<Field>& fields()
{
    static const QList<Field> all{
        field("name", &MemoryEntry::name, &MemoryPatch::name, &MemoryDelta::name),
        field("group", &MemoryEntry::group, &MemoryPatch::group, &MemoryDelta::group),
        field("owner", &MemoryEntry::owner, &MemoryPatch::owner, &MemoryDelta::owner),
        field("mode", &MemoryEntry::mode, &MemoryPatch::mode, &MemoryDelta::mode),
        field<true>("frequencyHz", &MemoryEntry::freq, &MemoryPatch::freq, &MemoryDelta::freq),
        field("offsetDir", &MemoryEntry::offsetDir, &MemoryPatch::offsetDir, &MemoryDelta::offsetDir),
        field<true>("offsetHz", &MemoryEntry::repeaterOffset, &MemoryPatch::repeaterOffset,
                    &MemoryDelta::repeaterOffset),
        field("toneMode", &MemoryEntry::toneMode, &MemoryPatch::toneMode, &MemoryDelta::toneMode),
        field("toneValue", &MemoryEntry::toneValue, &MemoryPatch::toneValue, &MemoryDelta::toneValue),
        field("step", &MemoryEntry::step, &MemoryPatch::step, &MemoryDelta::step),
        field("rxFilterLow", &MemoryEntry::rxFilterLow, &MemoryPatch::rxFilterLow, &MemoryDelta::rxFilterLow),
        field("rxFilterHigh", &MemoryEntry::rxFilterHigh, &MemoryPatch::rxFilterHigh, &MemoryDelta::rxFilterHigh),
        field("squelch", &MemoryEntry::squelch, &MemoryPatch::squelch, &MemoryDelta::squelch),
        field("squelchLevel", &MemoryEntry::squelchLevel, &MemoryPatch::squelchLevel, &MemoryDelta::squelchLevel),
        field("rttyMark", &MemoryEntry::rttyMark, &MemoryPatch::rttyMark, &MemoryDelta::rttyMark),
        field("rttyShift", &MemoryEntry::rttyShift, &MemoryPatch::rttyShift, &MemoryDelta::rttyShift),
        field("diglOffset", &MemoryEntry::diglOffset, &MemoryPatch::diglOffset, &MemoryDelta::diglOffset),
        field("diguOffset", &MemoryEntry::diguOffset, &MemoryPatch::diguOffset, &MemoryDelta::diguOffset),
    };
    return all;
}

QJsonObject values(const MemoryEntry& entry)
{
    QJsonObject result;
    for (const auto& f : fields()) {
        result[f.key] = f.read(entry);
    }
    return result;
}

QJsonObject outcome(const QString& name, const QJsonObject& store, const QString& reason = {})
{
    QJsonObject r{{"ok", name == "confirmed"}, {"outcome", name}, {"store", store}};
    if (!reason.isEmpty()) {
        r["reason"] = reason;
        r["error"] = reason;
    }
    return r;
}

struct Write {
    bool done{false};
    bool accepted{false};
    int index{-1};
    QHash<int, QJsonObject> observed;
    QSet<int> removed;
    QSet<int> retired;
    QString lockedSlot;
};
} // namespace

MemoryAutomation::MemoryAutomation(RadioModel& model, QObject* parent)
    : QObject(parent), m_model(model), m_instance(QUuid::createUuid().toString())
{
}

MemoryAutomation::~MemoryAutomation() { cancelPending(); }

void MemoryAutomation::cancelPending() { Q_EMIT retiring(); }

QJsonObject MemoryAutomation::store() const
{
    const bool local = m_model.usesLocalMemoryBank();
    const auto session = m_model.controlSession();
    const auto& bank = m_model.localMemoryBank();
    const QString identity = local ? AppSettings::instance().filePath() : m_model.serial();
    const QJsonArray parts{m_instance,
                           local,
                           identity,
                           QString::number(session.backendGeneration),
                           QString::number(session.connectionGeneration),
                           local ? QString::number(bank.generation()) : QString{}};
    const QString id = QString::fromLatin1(
        QCryptographicHash::hash(QJsonDocument(parts).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256)
            .toHex());
    const bool writable =
        local ? bank.isWritable() && bank.isLoaded()
              : m_model.isConnected() && !identity.isEmpty() && m_model.backendCapabilities().canWriteMemories;
    QJsonArray keys;
    if (writable) {
        for (const auto& f : fields()) {
            keys.append(f.key);
        }
    }
    QJsonObject result{{"id", id},
                       {"kind", local ? "local_bank" : "flex_radio"},
                       {"writable", writable},
                       {"writableFields", keys},
                       {"complete", local && bank.isLoaded() && bank.isWritable() && bank.lastError().isEmpty()},
                       {"stale", local ? !bank.lastError().isEmpty() : !m_model.isConnected()}};
    if (!local) {
        result["serial"] = identity;
    }
    return result;
}

QJsonObject MemoryAutomation::entry(int index, const QString& storeId) const
{
    const auto e = m_model.usesLocalMemoryBank() ? m_model.localMemoryBank().entries().value(index)
                                                 : m_model.memories().value(index);
    return {{"id", storeId + ":" + QString::number(index)},
            {"revision", QString::number(m_model.memorySlotRevision(index))},
            {"index", index},
            {"fields", values(e)},
            {"channel", e.channel},
            {"importSource", e.importSource}};
}

void MemoryAutomation::execute(const QString& action, const QJsonObject& params, const Reply& reply)
{
    if (m_model.usesLocalMemoryBank() && !m_model.localMemoryBank().isLoaded()) {
        m_model.publishLocalMemories();
    }
    const QJsonObject original = store();
    const QString storeId = original["id"].toString();
    if (storeId != m_currentStore) {
        m_creates.clear();
        m_currentStore = storeId;
    }
    const auto refuse = [&](const QString& reason) { reply(outcome("refused", original, reason)); };
    const bool create = action == "create", edit = action == "update", remove = action == "delete";
    QSet<QString> keys;
    if (action == "list") {
        keys = {"store", "group", "minHz", "maxHz"};
    } else if (action == "get") {
        keys = {"id"};
    } else if (create) {
        keys = {"store", "requestId", "fields"};
    } else if (edit) {
        keys = {"id", "revision", "fields"};
    } else if (remove) {
        keys = {"id", "revision"};
    } else {
        refuse("invalid_action");
        return;
    }
    for (const auto& key : params.keys()) {
        if (!keys.contains(key)) {
            refuse("invalid_field:" + key);
            return;
        }
    }
    if ((create || params.contains("store")) && params["store"].toString().isEmpty()) {
        refuse("invalid_field:store");
        return;
    }
    if ((create || params.contains("store")) && params["store"] != storeId) {
        reply(outcome("cancelled", original, "store_changed"));
        return;
    }
    const auto& entries = m_model.usesLocalMemoryBank() ? m_model.localMemoryBank().entries() : m_model.memories();
    if (action == "list") {
        for (const QString& key : {"minHz", "maxHz"}) {
            const auto val = params.value(key);
            if (!val.isUndefined() && (!val.isDouble() || val.toInteger(-1) < 0)) {
                refuse("invalid_field:" + key);
                return;
            }
        }
        if ((params.contains("group") && !params["group"].isString()) ||
            params["minHz"].toDouble() > params["maxHz"].toDouble(std::numeric_limits<double>::max())) {
            refuse("invalid_filter");
            return;
        }
        QJsonArray found;
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            const qint64 hz = std::llround(it->freq * 1e6);
            if (params.contains("group") && it->group != params["group"].toString()) {
                continue;
            }
            if (hz < params["minHz"].toDouble() ||
                hz > params["maxHz"].toDouble(std::numeric_limits<double>::max())) {
                continue;
            }
            found.append(entry(it.key(), storeId));
        }
        auto r = outcome("confirmed", original);
        r["entries"] = found;
        reply(r);
        return;
    }
    int index = -1;
    if (!create) {
        const QString id = params["id"].toString();
        if (id.isEmpty()) {
            refuse("invalid_field:id");
            return;
        }
        if (!id.startsWith(storeId + ":")) {
            reply(outcome("cancelled", original, "store_changed"));
            return;
        }
        bool ok = false;
        index = id.sliced(storeId.size() + 1).toInt(&ok);
        if (!ok || id != storeId + ":" + QString::number(index) || !entries.contains(index)) {
            refuse("not_found");
            return;
        }
        if (action == "get") {
            auto r = outcome("confirmed", original);
            r["entry"] = entry(index, storeId);
            reply(r);
            return;
        }
        if (params["revision"].toString().isEmpty()) {
            refuse("invalid_field:revision");
            return;
        }
        if (params["revision"] != QString::number(m_model.memorySlotRevision(index))) {
            refuse("stale_revision");
            return;
        }
    }
    if (!original["writable"].toBool()) {
        refuse("read_only_store");
        return;
    }
    const QJsonObject supplied = params["fields"].toObject();
    MemoryPatch patch;
    if (!remove) {
        QJsonObject remaining = supplied;
        for (const auto& f : fields()) {
            if (remaining.contains(f.key) && !f.patch(remaining.take(f.key), patch)) {
                refuse("invalid_field:" + f.key);
                return;
            }
        }
        if (!remaining.isEmpty()) {
            refuse("unsupported_field:" + remaining.keys().first());
            return;
        }
        if (!patch.valid() || (create && (!patch.name || patch.name->trimmed().isEmpty() || !patch.group ||
                                          !patch.freq || !patch.mode))) {
            refuse("invalid_fields");
            return;
        }
    }
    const QString key = params["requestId"].toString();
    if (create) {
        if (key.isEmpty() || key.size() > 128) {
            refuse("invalid_request_id");
            return;
        }
        const auto prior = m_creates.constFind(key);
        if (prior != m_creates.cend()) {
            if (prior->first != supplied) {
                refuse("request_id_conflict");
                return;
            }
            reply(prior->second);
            return;
        }
        if (m_creates.size() >= 10000) {
            refuse("request_limit");
            return;
        }
        m_creates.insert(key, {supplied, outcome("unverified", original, "reconcile_original_store")});
    }
    dispatchWrite(action, params, patch, index, original, reply);
}

void MemoryAutomation::dispatchWrite(const QString& action, const QJsonObject& params, const MemoryPatch& patch,
                                     int index, const QJsonObject& original, const Reply& reply)
{
    const bool create = action == "create";
    const bool remove = action == "delete";
    const QString key = params["requestId"].toString();
    const QString storeId = original["id"].toString();
    const QJsonObject supplied = params["fields"].toObject();
    const auto state = std::make_shared<Write>();
    if (!create) {
        state->lockedSlot = params["id"].toString();
        if (m_pendingSlots.contains(state->lockedSlot)) {
            reply(outcome("refused", original, "write_pending"));
            return;
        }
        m_pendingSlots.insert(state->lockedSlot);
    }
    auto* operation = new QTimer(this);
    operation->setSingleShot(true);
    // Invalidate the typed create/populate fence synchronously even inside a
    // timer or signal dispatch. The timer itself is deleted after dispatch.
    auto* replyOwner = new QObject(operation);
    state->index = index;
    const auto finish = [=, this](QJsonObject r) {
        if (state->done) {
            return;
        }
        state->done = true;
        operation->stop();
        delete replyOwner;
        m_pendingSlots.remove(state->lockedSlot);
        operation->deleteLater();
        if (create && state->index >= 0 && r["outcome"] != "confirmed") {
            r["candidateIndex"] = state->index;
        }
        if (create && m_currentStore == storeId) {
            m_creates[key].second = r;
        }
        reply(r);
    };
    const bool local = m_model.usesLocalMemoryBank();
    const auto expected = values(patch.appliedTo(m_model.memories().value(index)));
    const auto verify = [=, this] {
        if (state->done) {
            return;
        }
        if (store()["id"] != storeId) {
            finish(outcome("cancelled", original, "store_changed"));
            return;
        }
        if (!remove && state->index >= 0 && state->retired.contains(state->index)) {
            finish(outcome("cancelled", original, "slot_changed"));
            return;
        }
        if (!state->accepted) {
            return;
        }
        if (local && !m_model.localMemoryBank().flush()) {
            finish(outcome("refused", original, "persist_failed"));
            return;
        }
        if (remove) {
            if (m_model.memories().contains(index) ||
                (local ? m_model.localMemoryBank().entries().contains(index) : !state->removed.contains(index))) {
                return;
            }
        } else {
            if (!m_model.memories().contains(state->index)) {
                return;
            }
            const auto observed = local ? values(m_model.localMemoryBank().entries().value(state->index))
                                        : state->observed.value(state->index);
            const auto current = values(m_model.memories().value(state->index));
            for (const auto& name : supplied.keys()) {
                if (observed.value(name) != expected.value(name) || current.value(name) != expected.value(name)) {
                    return;
                }
            }
        }
        auto r = outcome("confirmed", original);
        if (!remove) {
            r["entry"] = entry(state->index, storeId);
        }
        finish(r);
    };
    connect(&m_model, &RadioModel::radioMemoryObserved, operation, [=, this](const MemoryDelta& d) {
        if (state->done || (state->index >= 0 && state->index != d.index)) {
            return;
        }
        // Complete after the model has published this delta, including an
        // authoritative removal whose map erase follows the observation signal.
        QTimer::singleShot(0, operation, verify);
        if (d.removed) {
            state->observed.remove(d.index);
            state->removed.insert(d.index);
            state->retired.insert(d.index);
            return;
        }
        state->removed.remove(d.index);
        const auto e = m_model.memories().value(d.index);
        for (const auto& f : fields()) {
            if (f.observed(d)) {
                state->observed[d.index][f.key] = f.read(e);
            }
        }
    });
    connect(this, &MemoryAutomation::retiring, operation,
            [=] { finish(outcome("cancelled", original, "store_changed")); });
    connect(&m_model, &RadioModel::connectionStateChanged, operation, verify);
    connect(operation, &QTimer::timeout, operation, [=, this] {
        if (store()["id"] != storeId) {
            finish(outcome("cancelled", original, "store_changed"));
        } else {
            finish(outcome("unverified", original, "reconcile_original_store"));
        }
    });
    operation->start(5000);
    const auto completed = [=, this](const RadioControlReply& result, int slot) {
        if (state->done) {
            return;
        }
        state->index = slot;
        if (store()["id"] != storeId || result.kind == RadioControlReply::Kind::Cancelled) {
            finish(outcome("cancelled", original, "store_changed"));
            return;
        }
        if (result.kind != RadioControlReply::Kind::Accepted) {
            const bool uncertain =
                !local &&
                ((create && slot >= 0) || (result.kind == RadioControlReply::Kind::Failed && result.code == -1));
            auto response = outcome(uncertain ? "unverified" : "refused", original,
                                    uncertain ? QStringLiteral("reconcile_original_store") : result.message);
            response["error"] = result.message;
            finish(response);
            return;
        }
        state->accepted = true;
        verify();
    };
    const auto session = m_model.controlSession();
    if (create) {
        m_model.createMemory(patch.appliedTo(MemoryEntry{}), replyOwner, completed, session,
                             RadioModel::MemoryWritePolicy::AwaitRadioStatus, [=, this](int candidate) {
                                 state->index = candidate;
                                 if (store()["id"] != storeId) {
                                     finish(outcome("cancelled", original, "store_changed"));
                                     return;
                                 }
                                 const QString slotId = storeId + ":" + QString::number(candidate);
                                 if (m_pendingSlots.contains(slotId)) {
                                     finish(outcome("unverified", original, "reconcile_original_store"));
                                     return;
                                 }
                                 state->lockedSlot = slotId;
                                 m_pendingSlots.insert(state->lockedSlot);
                             });
    } else {
        MemoryRequest request{remove ? MemoryRequest::Action::Remove : MemoryRequest::Action::Update, index,
                              patch};
        request.expectedRevision = m_model.memorySlotRevision(index);
        m_model.requestMemory(
            request, replyOwner, [=](const RadioControlReply& r) { completed(r, index); }, session,
            RadioModel::MemoryWritePolicy::AwaitRadioStatus);
    }
}
} // namespace AetherSDR
