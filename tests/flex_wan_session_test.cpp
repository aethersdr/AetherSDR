#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "core/SettingsDatabase.h"
#include "core/SettingsPaths.h"
#include "core/backends/flex/FlexWanSession.h"
#include "core/backends/flex/FlexStatusIngress.h"
#include "core/backends/flex/SmartLinkClient.h"
#include "core/backends/flex/SmartLinkCredentials.h"
#include "core/control/RadioConnectionTarget.h"
#include "models/RadioModel.h"

#include <QCoreApplication>
#include <QEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <utility>

namespace AetherSDR {
class FlexWanSessionTestAccess {
public:
    static void transport(FlexWanSession& session, int& binds, int& stops, QStringList& dials, bool bindOk = true)
    {
        session.m_prepareReceive = [&binds, bindOk](const WanRadioInfo&) {
            ++binds;
            return ReceiveTransportResult{bindOk, quint16(bindOk ? 49152 : 0), ReceiveTransportResult::Transport::Wan};
        };
        session.m_stopReceive = [&stops] { ++stops; };
        session.m_dial = [&dials](const QString&, quint16, const QString& handle) { dials.append(handle); };
    }
    static quint64 epoch(const FlexWanSession& session) { return session.m_epoch; }
    static void deadline(FlexWanSession& session) { QMetaObject::invokeMethod(&session.m_deadline, "timeout", Qt::DirectConnection); }
    static WanConnection& wire(FlexWanSession& session) { return session.m_connection; }
    static QSslSocket& socket(WanConnection& wire) { return wire.m_socket; }
    static bool validated(const WanConnection& wire) { return wire.m_validated; }
    static bool deadlineActive(const FlexWanSession& session) { return session.m_deadline.isActive(); }
    static void present(WanConnection& wire, const QString& host, const QString& fingerprint)
    {
        wire.m_host = host;
        wire.resetSessionState();
        wire.checkPeerFingerprint(fingerprint);
    }
    static void connectedForCleanup(FlexWanSession& session)
    {
        session.m_connection.m_connected = true;
        session.m_connection.m_commands.begin(++session.m_connection.m_sessionGeneration);
    }
};
struct SmartLinkClientTestAccess {
    static SmartLinkCredentials& credentials(SmartLinkClient& client) { return client.m_credentials; }
    static void authenticated(SmartLinkClient& client) { client.m_authenticated = true; client.m_serverConnected = true; }
    static void sent(SmartLinkClient& client) { client.m_connectSent = true; }
    static void reply(SmartLinkClient& client, const QString& serial, const QString& handle)
    { client.parseConnectReady(QStringLiteral("radio connect_ready serial=%1 handle=%2").arg(serial, handle)); }
    static bool brokerRetired(const SmartLinkClient& client) { return !client.m_serverConnected && client.m_readBuffer.isEmpty(); }
};
struct SmartLinkAccountModelTestAccess {
    static SmartLinkClient& client(SmartLinkAccountModel& model) { return *model.m_client; }
};
struct SmartLinkCredentialsTestAccess {
    static void execute(SmartLinkCredentials& store, SmartLinkCredentials::Execute executor)
    { store.m_state->execute = std::move(executor); }
};
}

using namespace AetherSDR;
namespace {
class Account final : public RemoteRadioAccount {
public:
    struct Request { quint64 lease; Ready ready; Failed failed; QList<quint32> evictions; quint16 port; };
    QList<Request> requests;
    QList<quint64> cancellations;
    std::function<void()> onBegin;
    std::function<void()> onCancel;
    quint64 beginConnection(const QString&, quint16 port, const QList<quint32>& handles, Ready ready, Failed failed) override
    {
        const quint64 lease = quint64(requests.size() + 1);
        requests.append({lease, std::move(ready), std::move(failed), handles, port});
        if (const auto notify = std::exchange(onBegin, {})) { notify(); }
        return lease;
    }
    void cancelConnection(quint64 lease) override
    {
        cancellations.append(lease);
        if (onCancel) { onCancel(); }
    }
};
RemoteRadioRequest request(const std::shared_ptr<Account>& account)
{
    RemoteRadioRequest result;
    result.account = account;
    result.radio.serial = QStringLiteral("test-radio");
    result.radio.publicIp = QStringLiteral("192.0.2.1");
    result.radio.publicTlsPort = 4994;
    result.radio.publicUdpPort = 4993;
    return result;
}
}

class FlexWanSessionTest : public QObject {
    Q_OBJECT
private slots:
    void certificateCheckWaitsForEncryptionAndRequiresPeerCertificate()
    {
        WanConnection wire;
        QSignalSpy failed(&wire, &WanConnection::certificateRefused);
        QSslSocket& socket = FlexWanSessionTestAccess::socket(wire);
        emit socket.connected();
        QVERIFY(failed.isEmpty());
        QVERIFY(!FlexWanSessionTestAccess::validated(wire));
        emit socket.encrypted();
        QCOMPARE(failed.size(), 1);
        QVERIFY(!FlexWanSessionTestAccess::validated(wire));
    }

    void firstUseRequiresDurablePin()
    {
        AppSettings& settings = AppSettings::instance();
        settings.load();
        const QString host = QStringLiteral("pin-fixture.invalid");
        const QString fingerprint(64, QLatin1Char('a'));
        const QString key = QStringLiteral("SmartLinkCertFingerprintCache");
        WanConnection wire;
        QSignalSpy failed(&wire, &WanConnection::certificateRefused);
        // Exercise the production save refusal in an isolated profile.
        {
            QCoreApplication::instance()->setProperty("AetherSettingsResetInProgress", true);
            const auto restore = qScopeGuard([] { QCoreApplication::instance()->setProperty("AetherSettingsResetInProgress", false); });
            FlexWanSessionTestAccess::present(wire, host, fingerprint);
            QCOMPARE(failed.size(), 1);
            QVERIFY(!FlexWanSessionTestAccess::validated(wire));
            QVERIFY(!QJsonDocument::fromJson(settings.value(key).toByteArray()).object().contains(host));
        }
        FlexWanSessionTestAccess::present(wire, host, fingerprint);
        QCOMPARE(failed.size(), 1);
        QVERIFY(FlexWanSessionTestAccess::validated(wire));
        QString persisted;
        QVERIFY(settings.readAppRowFromDisk(key, persisted));
        QCOMPARE(QJsonDocument::fromJson(persisted.toUtf8()).object().value(host).toObject().value("fp").toString(), fingerprint);
    }

    void acceptedCertificateRequiresDurablePin()
    {
        AppSettings& settings = AppSettings::instance();
        settings.load();
        const QString host = QStringLiteral("accept-fixture.invalid");
        const QString oldPin(64, QLatin1Char('b'));
        const QString newPin(64, QLatin1Char('c'));
        const auto pinned = [&host] {
            for (const PinnedCertInfo& pin : WanCertCache::listPinnedCerts()) {
                if (pin.host == host) { return pin.fingerprintHex; }
            }
            return QString();
        };
        WanConnection wire;
        FlexWanSessionTestAccess::present(wire, host, oldPin);
        QCOMPARE(pinned(), oldPin);
        QSignalSpy refused(&wire, &WanConnection::certificateRefused);
        QSignalSpy mismatch(&wire, &WanConnection::certFingerprintMismatch);
        {
            QCoreApplication::instance()->setProperty("AetherSettingsResetInProgress", true);
            const auto restore = qScopeGuard([] { QCoreApplication::instance()->setProperty("AetherSettingsResetInProgress", false); });
            FlexWanSessionTestAccess::present(wire, host, newPin);
            QCOMPARE(mismatch.size(), 1);
            wire.acceptPresentedCert();
            QCOMPARE(refused.size(), 1);
            QVERIFY(!FlexWanSessionTestAccess::validated(wire));
            QCOMPARE(pinned(), oldPin);
        }
        FlexWanSessionTestAccess::present(wire, host, newPin);
        wire.acceptPresentedCert();
        QCOMPARE(refused.size(), 1);
        QVERIFY(FlexWanSessionTestAccess::validated(wire));
        QCOMPARE(pinned(), newPin);
    }

    void pinsWrittenByAnotherProcessAreKept()
    {
        AppSettings& settings = AppSettings::instance();
        settings.load();
        const QString key = QStringLiteral("SmartLinkCertFingerprintCache");
        const QString ours = QStringLiteral("ours-fixture.invalid");
        const QString theirs = QStringLiteral("theirs-fixture.invalid");
        const QString fingerprint(64, QLatin1Char('d'));
        const auto hosts = [] {
            QStringList out;
            for (const PinnedCertInfo& pin : WanCertCache::listPinnedCerts()) { out.append(pin.host); }
            return out;
        };
        // A second connection to the store stands in for the other process:
        // this process's settings cache never learns about the row.
        const auto writeAsOther = [&key](const QJsonObject& pins) {
            SettingsDatabase other;
            return other.open(SettingsPaths::databasePath())
                && other.upsertApp(key, QString::fromUtf8(QJsonDocument(pins).toJson(QJsonDocument::Compact)));
        };
        WanCertCache::forgetAllPinnedCerts();
        QVERIFY(hosts().isEmpty());
        QVERIFY(writeAsOther({{theirs, QJsonObject{{"fp", fingerprint}}}}));
        QVERIFY(!settings.value(key).toString().contains(theirs));
        QCOMPARE(hosts(), QStringList{theirs});

        WanConnection wire;
        FlexWanSessionTestAccess::present(wire, ours, fingerprint);
        QVERIFY(FlexWanSessionTestAccess::validated(wire));
        QCOMPARE(hosts(), (QStringList{ours, theirs}));

        // Forgetting a pin this process never cached leaves the cached value
        // unchanged; the file must still lose it.
        WanCertCache::forgetPinnedCert(theirs);
        QCOMPARE(hosts(), QStringList{ours});
        const QJsonObject onlyOurs = QJsonDocument::fromJson(settings.value(key).toByteArray()).object();
        QJsonObject both = onlyOurs;
        both.insert(theirs, QJsonObject{{"fp", fingerprint}});
        QVERIFY(writeAsOther(both));
        WanCertCache::forgetPinnedCert(theirs);
        QCOMPARE(hosts(), QStringList{ours});

        // A pin saved between this connection's dial and its first-use check
        // is compared, not replaced.
        WanConnection late;
        QSignalSpy mismatch(&late, &WanConnection::certFingerprintMismatch);
        QVERIFY(writeAsOther(both));
        FlexWanSessionTestAccess::present(late, theirs, QString(64, QLatin1Char('e')));
        QCOMPARE(mismatch.size(), 1);
        QVERIFY(!FlexWanSessionTestAccess::validated(late));

        // A failed save leaves nothing behind for a later, unrelated save.
        {
            QCoreApplication::instance()->setProperty("AetherSettingsResetInProgress", true);
            const auto restore = qScopeGuard([] { QCoreApplication::instance()->setProperty("AetherSettingsResetInProgress", false); });
            WanCertCache::forgetAllPinnedCerts();
        }
        QVERIFY(writeAsOther(both));
        settings.setValue(QStringLiteral("UnrelatedFixture"), QStringLiteral("1"));
        settings.save();
        QCOMPARE(hosts(), (QStringList{ours, theirs}));
        WanCertCache::forgetAllPinnedCerts();
        QVERIFY(hosts().isEmpty());
    }

    void onlyCertificateRefusalIsTerminal_data()
    {
        QTest::addColumn<bool>("certificate");
        QTest::newRow("certificate") << true;
        QTest::newRow("link-failure") << false;
    }
    void onlyCertificateRefusalIsTerminal()
    {
        QFETCH(bool, certificate);
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials, order;
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        connect(&session, &FlexWanSession::refused, this, [&] { order.append("refused"); });
        connect(&session, &FlexWanSession::errorOccurred, this, [&] { order.append("error"); });
        connect(&session, &FlexWanSession::disconnected, this, [&] { order.append("disconnected"); });
        session.connectRadio(request(std::make_shared<Account>()));
        WanConnection& wire = FlexWanSessionTestAccess::wire(session);
        if (certificate) { emit wire.certificateRefused("no certificate"); }
        else { emit wire.errorOccurred("link lost"); }
        QTRY_VERIFY(!session.active());
        QCOMPARE(order, certificate ? (QStringList{"refused", "error", "disconnected"})
                                    : (QStringList{"error", "disconnected"}));
    }

    void certificatePromptLeavesTheSocketSignal()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        QSignalSpy prompts(&session, &FlexWanSession::certificateRequired);
        session.connectRadio(request(std::make_shared<Account>()));
        emit FlexWanSessionTestAccess::wire(session).certFingerprintMismatch("host", "old", "new");
        QVERIFY(prompts.isEmpty());
        QTRY_COMPARE(prompts.size(), 1);
        // A prompt still queued when its attempt ends is dropped.
        emit FlexWanSessionTestAccess::wire(session).certFingerprintMismatch("host", "old", "new");
        session.disconnectRadio();
        session.connectRadio(request(std::make_shared<Account>()));
        QCoreApplication::processEvents();
        QCOMPARE(prompts.size(), 1);
    }

    void operatorDecisionPausesDeadline()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        session.connectRadio(request(std::make_shared<Account>()));
        QVERIFY(FlexWanSessionTestAccess::deadlineActive(session));
        emit FlexWanSessionTestAccess::wire(session).certFingerprintMismatch("host", "old", "new");
        QVERIFY(!FlexWanSessionTestAccess::deadlineActive(session));
        session.decideCertificate(FlexWanSessionTestAccess::epoch(session) + 1, true);
        QVERIFY(!FlexWanSessionTestAccess::deadlineActive(session));
        session.decideCertificate(FlexWanSessionTestAccess::epoch(session), true);
        QVERIFY(FlexWanSessionTestAccess::deadlineActive(session));
    }

    void missingSavedCredentialFailsHeadlessAttempt_data()
    {
        QTest::addColumn<bool>("readOk");
        QTest::newRow("vault-refused") << false;
        QTest::newRow("empty-token") << true;
    }
    void missingSavedCredentialFailsHeadlessAttempt()
    {
        QFETCH(bool, readOk);
        RadioModel model;
        auto target = control::makeModelRadioConnectionTarget(&model);
        SmartLinkAccountModel& account = model.smartLinkAccounts();
        SmartLinkClient& client = SmartLinkAccountModelTestAccess::client(account);
        SmartLinkCredentialsTestAccess::execute(SmartLinkClientTestAccess::credentials(client),
            [readOk](auto, const QString&, const QString&, auto complete) { complete(readOk, {}); });
        QSignalSpy desktopError(&account, &SmartLinkAccountModel::authFailed);
        QVERIFY(target->connectConfiguredRemote("legacy", "selected"));
        QCOMPARE(target->errorCode(), QStringLiteral("engine.authentication_failed"));
        QTRY_COMPARE(target->state(), control::RadioConnectionTarget::State::Idle);
        QVERIFY(desktopError.isEmpty());
    }

    void teardownReservesOwnershipThroughAccountCallbacks()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        auto account = std::make_shared<Account>();
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        session.connectRadio(request(account));
        account->onCancel = [&] {
            QVERIFY(session.active());
            QVERIFY(session.closing());
            session.connectRadio(request(account));
            QCOMPARE(account->requests.size(), 1);
        };
        QSignalSpy ended(&session, &FlexWanSession::disconnected);
        session.disconnectRadio();
        QCOMPARE(ended.size(), 1);
        QVERIFY(!session.active());
        account->onCancel = {};
        session.connectRadio(request(account));
        QCOMPARE(account->requests.size(), 2);
    }

    void replacementCredentialOwnerSharesPendingForgetOrder()
    {
        using Store = SmartLinkCredentials;
        QList<Store::Kind> started;
        QList<Store::Completion> completions;
        {
            Store old;
            SmartLinkCredentialsTestAccess::execute(old,
                [&](auto kind, const QString&, const QString&, auto completion) {
                    started.append(kind);
                    completions.append(std::move(completion));
                });
            old.write(QStringLiteral("legacy"), QStringLiteral("first"));
            old.write(QStringLiteral("legacy"), QStringLiteral("second"));
        }
        Store replacement;
        SmartLinkCredentialsTestAccess::execute(replacement,
            [&](auto kind, const QString&, const QString&, auto completion) {
                started.append(kind);
                completions.append(std::move(completion));
            });
        replacement.remove(QStringLiteral("legacy"));
        QCOMPARE(started.size(), 1);
        completions.takeFirst()(true, {});
        QCOMPARE(started, (QList<Store::Kind>{Store::Kind::Write, Store::Kind::Write}));
        completions.takeFirst()(true, {});
        QCOMPARE(started.last(), Store::Kind::Remove);
        completions.takeFirst()(true, {});
        QVERIFY(completions.isEmpty());
    }

    void cleanupWaitsForRepliesAndRejectsOrdinaryWrites_data()
    {
        QTest::addColumn<bool>("deferred");
        QTest::newRow("normal-close") << false;
        QTest::newRow("forced-close") << true;
    }
    void cleanupWaitsForRepliesAndRejectsOrdinaryWrites()
    {
        QFETCH(bool, deferred);
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials, writes;
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        session.connectRadio(request(std::make_shared<Account>()));
        FlexWanSessionTestAccess::connectedForCleanup(session);
        session.commands().setWriter([&](const FlexCommandSession::Write& write) {
            const auto result = write.run([&] { writes.append(write.command); return FlexCommandSession::WriteResult::Written; });
            session.commands().writeFinished(write.epoch, write.sequence, result);
            QTimer::singleShot(0, &session, [&, write] {
                QCOMPARE(session.commands().submit(QStringLiteral("ordinary setting"), {}), quint32(0));
                session.commands().answer(write.epoch, write.sequence, 0, {});
            });
            return true;
        });
        QSignalSpy ended(&session, &FlexWanSession::disconnected);
        RadioDisconnectRequest close;
        close.receiveStreamId = 0x123;
        close.completion = deferred ? RadioDisconnectRequest::Completion::Deferred : RadioDisconnectRequest::Completion::Wait;
        session.disconnectRadio(close);
        QCOMPARE(ended.size(), deferred ? 0 : 1);
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(writes, (QStringList{QStringLiteral("keepalive disable"), QStringLiteral("stream remove 0x123")}));
        QVERIFY(!session.active());
    }

    void headlessReservationCoversPendingCredentialAndCancellation()
    {
        RadioModel model;
        auto target = control::makeModelRadioConnectionTarget(&model);
        QVERIFY(target);
        SmartLinkCredentials::Completion pending;
        SmartLinkClient& client = SmartLinkAccountModelTestAccess::client(model.smartLinkAccounts());
        SmartLinkCredentialsTestAccess::execute(SmartLinkClientTestAccess::credentials(client),
            [&](auto, const QString&, const QString&, auto completion) { pending = std::move(completion); });
        QVERIFY(target->connectConfiguredRemote(QStringLiteral("legacy"), QStringLiteral("selected")));
        QCOMPARE(target->state(), control::RadioConnectionTarget::State::Connecting);
        QVERIFY(pending);
        QVERIFY(!target->connectConfiguredRemote(QStringLiteral("legacy"), QStringLiteral("another")));
        target->disconnectRadio();
        QTRY_COMPARE(target->state(), control::RadioConnectionTarget::State::Idle);
        pending(false, {});
        emit model.smartLinkAccounts().radioListReceived({});
        QCoreApplication::sendPostedEvents();
        QCOMPARE(target->state(), control::RadioConnectionTarget::State::Idle);
        QVERIFY(!model.isConnectAttemptInFlight());
        QVERIFY(!model.isConnected());
    }

    void lateCredentialFailureCannotCancelReplacement()
    {
        RadioModel model;
        auto target = control::makeModelRadioConnectionTarget(&model);
        SmartLinkClient& client = SmartLinkAccountModelTestAccess::client(model.smartLinkAccounts());
        QList<SmartLinkCredentials::Completion> reads;
        SmartLinkCredentialsTestAccess::execute(SmartLinkClientTestAccess::credentials(client),
            [&](auto, const QString&, const QString&, auto completion) { reads.append(std::move(completion)); });
        QVERIFY(target->connectConfiguredRemote("legacy", "selected"));
        target->disconnectRadio();
        QTRY_COMPARE(target->state(), control::RadioConnectionTarget::State::Idle);
        QVERIFY(target->connectConfiguredRemote("legacy", "selected"));
        QCOMPARE(reads.size(), 1);
        reads.takeFirst()(false, {});
        QCOMPARE(target->state(), control::RadioConnectionTarget::State::Connecting);
        QVERIFY(target->errorCode().isEmpty());
        QCOMPARE(reads.size(), 1);
        reads.takeFirst()(false, {});
        QCOMPARE(target->errorCode(), QStringLiteral("engine.authentication_failed"));
    }

    void headlessCancellationDuringReservationDoesNotReadCredentials()
    {
        RadioModel model;
        auto target = control::makeModelRadioConnectionTarget(&model);
        QVERIFY(target);
        int reads = 0;
        SmartLinkClient& client = SmartLinkAccountModelTestAccess::client(model.smartLinkAccounts());
        SmartLinkCredentialsTestAccess::execute(SmartLinkClientTestAccess::credentials(client),
            [&](auto, const QString&, const QString&, auto completion) { ++reads; completion(false, {}); });
        connect(target.get(), &control::RadioConnectionTarget::stateChanged, target.get(), [&] {
            if (target->state() == control::RadioConnectionTarget::State::Connecting) { target->disconnectRadio(); }
        });
        QVERIFY(target->connectConfiguredRemote(QStringLiteral("legacy"), QStringLiteral("selected")));
        QTRY_COMPARE(target->state(), control::RadioConnectionTarget::State::Idle);
        QCOMPARE(reads, 0);
        QVERIFY(!model.isConnectAttemptInFlight());
    }

    void cancellationRetiresBrokerAndUdpBeforeReplacement()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        auto account = std::make_shared<Account>();
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        QSignalSpy ended(&session, &FlexWanSession::disconnected);
        session.connectRadio(request(account));
        QCOMPARE(binds, 1);
        QCOMPARE(account->requests.size(), 1);
        QCOMPARE(account->requests.first().port, quint16(49152));
        const auto old = account->requests.first();
        session.disconnectRadio();
        QCOMPARE(ended.size(), 1);
        QCOMPARE(account->cancellations, QList<quint64>{old.lease});
        QVERIFY(stops > 0);
        session.connectRadio(request(account));
        old.ready(old.lease, QStringLiteral("obsolete"));
        old.failed(old.lease, QStringLiteral("obsolete failure"));
        QVERIFY(dials.isEmpty());
        QVERIFY(session.active());
        const auto next = account->requests.last();
        next.ready(next.lease, QStringLiteral("current"));
        QTRY_COMPARE(dials, QStringList{QStringLiteral("current")});
    }

    void cancelledDuringLeaseIssueCannotReplaceNewLease()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        auto account = std::make_shared<Account>();
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        account->onBegin = [&] {
            session.disconnectRadio();
            session.connectRadio(request(account));
        };
        session.connectRadio(request(account));
        QCOMPARE(account->requests.size(), 2);
        const auto old = account->requests.first();
        const auto live = account->requests.last();
        QCOMPARE(account->cancellations.count(old.lease), 1);
        QVERIFY(!account->cancellations.contains(live.lease));
        old.ready(old.lease, "stale");
        live.ready(live.lease, "current");
        QTRY_COMPARE(dials, QStringList{"current"});
        session.disconnectRadio();
        QCOMPARE(account->cancellations.count(live.lease), 1);
    }

    void retiredPingCannotAcknowledgeReplacement()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        auto account = std::make_shared<Account>();
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        QSignalSpy pings(&session, &FlexWanSession::pingMeasured);
        WanConnection& wire = FlexWanSessionTestAccess::wire(session);
        session.connectRadio(request(account));
        emit wire.connected();
        QTRY_VERIFY(session.isConnected());
        const quint64 retired = wire.lineEpoch();
        // Dropped by the closed snapshot: FIFO delivery runs it before the
        // replacement connects.
        emit wire.pingRttMeasured(91);
        session.disconnectRadio();
        session.connectRadio(request(account));
        emit wire.connected();
        QTRY_VERIFY(session.isConnected());
        QVERIFY(pings.isEmpty());
        // The epoch fence itself: a sample stamped with the retired line's
        // epoch, delivered while the replacement is connected.
        const quint64 live = wire.lineEpoch();
        QVERIFY(retired != 0 && retired != live);
        wire.setLineEpoch(retired);
        emit wire.pingRttMeasured(77);
        wire.setLineEpoch(live);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QVERIFY(pings.isEmpty());
        emit wire.pingRttMeasured(14);
        QTRY_COMPARE(pings.size(), 1);
        QCOMPARE(pings.first().first().toInt(), 14);
    }

    void failedBindNeverRequestsBrokerHandle()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        auto account = std::make_shared<Account>();
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials, false);
        QSignalSpy errors(&session, &FlexWanSession::errorOccurred);
        session.connectRadio(request(account));
        QCOMPARE(errors.size(), 1);
        QVERIFY(!session.active());
        QVERIFY(account->requests.isEmpty());
        QVERIFY(dials.isEmpty());
    }

    void cancellationDuringStartingDoesNotAllocateTransport()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        auto account = std::make_shared<Account>();
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        connect(&session, &FlexWanSession::starting, &session, [&] { session.disconnectRadio(); });
        session.connectRadio(request(account));
        QCOMPARE(binds, 0);
        QVERIFY(account->requests.isEmpty());
        QVERIFY(!session.active());
    }

    void timeoutAndQueuedLifecycleCannotEndReplacement()
    {
        FlexStatusIngress ingress;
        int binds = 0, stops = 0;
        QStringList dials;
        auto account = std::make_shared<Account>();
        FlexWanSession session(nullptr, &ingress);
        FlexWanSessionTestAccess::transport(session, binds, stops, dials);
        session.connectRadio(request(account));
        emit FlexWanSessionTestAccess::wire(session).disconnected();
        FlexWanSessionTestAccess::deadline(session);
        QVERIFY(!session.active());
        session.connectRadio(request(account));
        QCoreApplication::sendPostedEvents();
        QVERIFY(session.active());
        QCOMPARE(account->requests.size(), 2);
    }

    void brokerIsSingleFlightAndRejectsWrongOrRepeatedReply()
    {
        SmartLinkClient client;
        SmartLinkClientTestAccess::authenticated(client);
        QStringList handles;
        const auto ready = [&handles](quint64, const QString& handle) { handles.append(handle); };
        const auto failed = [](quint64, const QString&) {};
        const quint64 first = client.beginConnection(QStringLiteral("radio"), 49152, {}, ready, failed);
        QVERIFY(first);
        QVERIFY(client.accountLocked());
        QCOMPARE(client.beginConnection(QStringLiteral("radio"), 49153, {}, ready, failed), quint64(0));
        QSignalSpy refused(&client, &SmartLinkClient::accountChangeRefused);
        client.login({}, {});
        client.logout();
        QCOMPARE(refused.size(), 2);
        QVERIFY(client.accountLocked());
        SmartLinkClientTestAccess::sent(client);
        SmartLinkClientTestAccess::reply(client, QStringLiteral("wrong-radio"), QStringLiteral("wrong"));
        QVERIFY(handles.isEmpty());
        SmartLinkClientTestAccess::reply(client, QStringLiteral("radio"), QStringLiteral("first"));
        SmartLinkClientTestAccess::reply(client, QStringLiteral("radio"), QStringLiteral("duplicate"));
        QCOMPARE(handles, QStringList{QStringLiteral("first")});
        client.cancelConnection(first);
        QVERIFY(!client.accountLocked());
        QVERIFY(client.isAuthenticated());
        QVERIFY(SmartLinkClientTestAccess::brokerRetired(client));
        SmartLinkClientTestAccess::reply(client, QStringLiteral("radio"), QStringLiteral("late"));
        QCOMPARE(handles.size(), 1);
    }

    void brokerHandleValidation_data()
    {
        QTest::addColumn<QString>("handle");
        QTest::addColumn<bool>("accepted");
        QTest::newRow("auth0-handle") << QStringLiteral("auth0|0123456789abcdef01234567_00000000-1111-2222-3333-444444444444") << true;
        QTest::newRow("empty") << QString() << false;
        QTest::newRow("newline") << QStringLiteral("handle\n") << false;
        QTest::newRow("command-injection") << QStringLiteral("handle\r\nC1|transmit set rfpower=100") << false;
        QTest::newRow("tab") << QStringLiteral("handle\tother") << false;
        QTest::newRow("overlong") << QString(513, QLatin1Char('a')) << false;
    }

    void brokerHandleValidation()
    {
        QFETCH(QString, handle);
        QFETCH(bool, accepted);
        SmartLinkClient client;
        SmartLinkClientTestAccess::authenticated(client);
        QString received;
        int failures = 0;
        const quint64 lease = client.beginConnection(QStringLiteral("radio"), 49152, {},
            [&](quint64, const QString& value) { received = value; },
            [&](quint64, const QString&) { ++failures; });
        QVERIFY(lease);
        SmartLinkClientTestAccess::sent(client);
        SmartLinkClientTestAccess::reply(client, QStringLiteral("radio"), handle);
        QCOMPARE(received, accepted ? handle : QString());
        QCOMPARE(failures, accepted ? 0 : 1);
        client.cancelConnection(lease);
    }

    void credentialCleanupSurvivesOwnerDestruction()
    {
        using Store = SmartLinkCredentials;
        QList<Store::Kind> started;
        QList<Store::Completion> completions;
        bool delivered = false;
        {
            Store store([&](Store::Kind kind, const QString&, const QString&, Store::Completion complete) {
                started.append(kind);
                completions.append(std::move(complete));
            });
            store.read(QStringLiteral("legacy"), [&](bool, const QString&) { delivered = true; });
            store.write(QStringLiteral("legacy"), QStringLiteral("fixture-token"));
            store.remove(QStringLiteral("legacy"));
        }
        completions.takeFirst()(true, QStringLiteral("obsolete-token"));
        QVERIFY(!delivered);
        QCOMPARE(started.last(), Store::Kind::Write);
        completions.takeFirst()(true, {});
        QCOMPARE(started.last(), Store::Kind::Remove);
        completions.takeFirst()(true, {});
        QVERIFY(completions.isEmpty());
    }

    void credentialDeleteFollowsOutstandingWriteAndStaleReadIsRefused()
    {
        using Store = SmartLinkCredentials;
        QList<Store::Kind> started;
        QList<Store::Completion> completions;
        Store store([&](Store::Kind kind, const QString&, const QString&, Store::Completion complete) {
            started.append(kind); completions.append(std::move(complete));
        });
        store.write(QStringLiteral("legacy"), QStringLiteral("fixture-token"));
        store.remove(QStringLiteral("legacy"));
        QCOMPARE(started, QList<Store::Kind>{Store::Kind::Write});
        completions.takeFirst()(true, {});
        QCOMPARE(started, (QList<Store::Kind>{Store::Kind::Write, Store::Kind::Remove}));
        completions.takeFirst()(true, {});
        bool readAccepted = true;
        store.read(QStringLiteral("legacy"), [&](bool ok, const QString& token) { readAccepted = ok || !token.isEmpty(); });
        store.remove(QStringLiteral("legacy"));
        completions.takeFirst()(true, QStringLiteral("old-token"));
        QVERIFY(!readAccepted);
        QCOMPARE(started.last(), Store::Kind::Remove);
        completions.takeFirst()(true, {});
    }
};

int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("flex-wan-session"));
    if (!profile.isValid()) { return 1; }
    QCoreApplication app(argc, argv);
    FlexWanSessionTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "flex_wan_session_test.moc"
