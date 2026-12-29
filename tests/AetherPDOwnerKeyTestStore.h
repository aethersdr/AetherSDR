#pragma once

#include "core/TailnetShimOwnerKeyTransaction.h"
#include <QHash>
#include <QPointer>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <utility>

namespace AetherPDTest {
using OwnerKeyEntry = AetherSDR::TailnetShimOwnerKeyTransaction::Entry;
using OwnerKeyTransaction = AetherSDR::TailnetShimOwnerKeyTransaction;
// Injected persistence contract shared by transaction, model and widget checks.
// No system keychain or network socket is opened by this fixture.
struct OwnerKeyStorage : std::enable_shared_from_this<OwnerKeyStorage> {
    struct Item { QString token; quint64 revision{0}; bool durable{false}; bool missing{true}; };
    explicit OwnerKeyStorage(QString radioSerial = QStringLiteral("OWNER-TEST")) : serial(std::move(radioSerial)) {}
    QString serial;
    const QString installation{64, u'c'};
    QHash<QString, Item> values;
    QString paused, failWrite;
    bool available{true}, applyFailure{false}, failRetirement{false}, badCandidateReadback{false};
    int generated{0}, writes{0}, retirements{0}, candidateReads{0};
    bool held{false};
    struct Held {
        explicit Held(std::shared_ptr<OwnerKeyStorage> value) : owner(std::move(value)) {}
        ~Held() { owner->held = false; }
        std::shared_ptr<OwnerKeyStorage> owner;
    };
    std::function<void()> pending;
    static QString key(const QString& id, OwnerKeyEntry entry) { return QString::number(int(entry)) + u':' + id; }
    Item& active() { return values[key(serial, OwnerKeyEntry::TailnetShim)]; }
    Item& candidate() { return values[key(serial + u'/' + installation, OwnerKeyEntry::AetherPDOwnerCandidate)]; }
    void release() { const std::function<void()> action = std::exchange(pending, {}); if (action) { action(); } }
    void schedule(const QString& label, std::function<void()> action)
    {
        if (paused == label) { if (pending) { std::cerr << "overlapping injected storage operations\n"; std::exit(1); } pending = std::move(action); }
        else { action(); }
    }
    OwnerKeyTransaction::Acquire acquire()
    {
        const std::shared_ptr<OwnerKeyStorage> self = shared_from_this();
        return [self](const QString&) -> OwnerKeyTransaction::Lease {
            if (self->held) { return {}; }
            self->held = true;
            return std::make_shared<Held>(self);
        };
    }
    OwnerKeyTransaction::Credentials operations()
    {
        const std::shared_ptr<OwnerKeyStorage> self = shared_from_this();
        OwnerKeyTransaction::Credentials ops;
        ops.available = [self] { return self->available; };
        ops.revision = [self](const QString& id, OwnerKeyEntry entry) { return self->values.value(key(id, entry)).revision; };
        ops.durable = [self](const QString& id, const QString& token, quint64 revision, OwnerKeyEntry entry) {
            const Item item = self->values.value(key(id, entry));
            return item.durable && !token.isEmpty() && item.token == token && item.revision == revision;
        };
        ops.load = [self](const QString& id, QObject* context, std::function<void(const QString&)> done, OwnerKeyEntry entry) {
            const QPointer<QObject> guard(context);
            self->schedule(entry == OwnerKeyEntry::TailnetShim ? QStringLiteral("load-active") : QStringLiteral("load-candidate"),
                [self, id, entry, guard, done = std::move(done)] {
                if (!guard) { return; }
                QString token = self->values[key(id, entry)].token;
                if (entry == OwnerKeyEntry::AetherPDOwnerCandidate && ++self->candidateReads > 1 && self->badCandidateReadback) {
                    token = QString(64, u'd');
                }
                done(token);
            });
        };
        const auto write = [self](bool creating, const QString& id, const QString& expected, quint64 revision,
                                   const QString& token, QObject* context, OwnerKeyTransaction::Done done, OwnerKeyEntry entry) {
            Item& item = self->values[key(id, entry)];
            if (item.revision != revision || (creating ? !item.missing || !item.token.isEmpty() : item.token != expected)) { return false; }
            const quint64 writing = ++item.revision;
            const QString label = entry == OwnerKeyEntry::TailnetShim ? QStringLiteral("promote") : QStringLiteral("save-candidate");
            ++self->writes;
            const QPointer<QObject> guard(context);
            self->schedule(label, [self, id, entry, writing, token, label, guard, done = std::move(done)] {
                Item& current = self->values[key(id, entry)];
                const bool matched = current.revision == writing;
                const bool failed = self->failWrite == label;
                if (matched && (!failed || self->applyFailure)) {
                    current.token = token; current.missing = false; current.durable = !failed; ++current.revision;
                }
                if (guard) { done(matched && !failed, {}); }
            });
            return true;
        };
        ops.create = [write](const QString& id, quint64 revision, const QString& token, QObject* context, OwnerKeyTransaction::Done done, OwnerKeyEntry entry) {
            return write(true, id, {}, revision, token, context, std::move(done), entry);
        };
        ops.replace = [write](const QString& id, const QString& expected, quint64 revision, const QString& token,
                               QObject* context, OwnerKeyTransaction::Done done, OwnerKeyEntry entry) {
            return write(false, id, expected, revision, token, context, std::move(done), entry);
        };
        ops.retire = [self](const QString& id, const QString& expected, quint64 revision, OwnerKeyEntry entry,
                            QObject* context, std::function<void(bool)> done) {
            Item& item = self->values[key(id, entry)];
            if (item.token != expected || item.revision != revision || !item.durable) { return false; }
            ++self->retirements;
            const QPointer<QObject> guard(context);
            self->schedule(QStringLiteral("retire"), [self, id, expected, revision, entry, guard, done = std::move(done)] {
                Item& item = self->values[key(id, entry)];
                const bool removed = !self->failRetirement && item.token == expected && item.revision == revision;
                if (removed) { item.token.clear(); item.durable = false; item.missing = true; ++item.revision; }
                if (guard) { done(removed); }
            });
            return true;
        };
        return ops;
    }
};

} // namespace AetherPDTest
