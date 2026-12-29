#include "models/AetherPDOwnerKeyModel.h"
#include "AetherPDControlKeyTestStore.h"
#include "AetherPDTestNetwork.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <memory>

namespace {
using namespace AetherSDR;
const QString kOwner(64, u'a'), kCandidate(64, u'b');
QByteArray advertised(int version = 1)
{
    return QJsonDocument(QJsonObject{{"version", "0.5.0"}, {"state", "ready"},
        {"provisioned", true}, {"claimable", false}, {"installation_id", QString(64, u'c')},
        {"service", "aetherpd"}, {"control_version", 1}, {"owner_key_version", version}}).toJson();
}
QByteArray confirmed()
{
    return QJsonDocument(QJsonObject{{"state", "owner_key_current"}, {"installation_id", QString(64, u'c')},
        {"owner_key_sha256", QString::fromLatin1(QCryptographicHash::hash(kCandidate.toLatin1(), QCryptographicHash::Sha256).toHex())}}).toJson();
}
struct Fixture {
    std::shared_ptr<AetherPDTest::OwnerKeyStorage> store = std::make_shared<AetherPDTest::OwnerKeyStorage>();
    std::unique_ptr<Network> network = std::make_unique<Network>();
    bool current{true}, idle{true};
    int invalidations{0};
    AetherPDOwnerKeyModel model;
    Fixture() : model(*network, store->operations(), store->acquire(), [s = store] {
        ++s->generated; return kCandidate;
    })
    {
        store->active() = {kOwner, 1, true, false};
        model.setContext(store->serial, QHostAddress(QStringLiteral("192.168.50.200")),
                         [this] { return current; }, [this] { return idle; });
        QObject::connect(&model, &AetherPDOwnerKeyModel::credentialMayHaveChanged, &model, [this] { ++invalidations; });
    }
    void ready(int version = 1)
    {
        model.refresh(); network->last->complete(200, advertised(version));
    }
};
}
int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    {
        Fixture f;
        if (!check(f.network->sent.empty() && !f.model.canReplace() && !f.model.canResume(),
                   "construction never contacts the radio or admits an unchecked key change")) { return 1; }
        f.ready();
        if (!check(f.model.canReplace() && !f.model.canResume() && f.store->writes == 0
                   && f.network->sent.size() == 1 && f.network->sent[0].method == QNetworkAccessManager::GetOperation,
                   "refresh only reads public support and credentials")) { return 1; }
        f.idle = false;
        if (!check(!f.model.canReplace() && !f.model.begin(false) && f.network->sent.size() == 1,
                   "changed idle admission is checked at the action boundary")) { return 1; }
        f.idle = true;
        f.store->paused = QStringLiteral("save-candidate");
        if (!check(f.model.begin(false) && f.model.busy() && !f.model.begin(false) && !f.model.refresh()
                   && f.network->sent.size() == 1, "busy change blocks duplicates and waits for persistent save")) { return 1; }
        f.store->release();
        if (!check(f.network->sent.size() == 2 && f.network->last->url().path() == "/v1/owner-key",
                   "one operator change sends exactly one owner-key request after persistence")) { return 1; }
        bool earlyAdmission = false;
        QObject::connect(&f.model, &AetherPDOwnerKeyModel::changed, &f.model, [&] {
            earlyAdmission |= f.store->active().token == kCandidate && f.store->candidate().token.isEmpty()
                && f.model.canReplace();
        });
        f.network->last->complete(200, confirmed());
        if (!check(!f.model.busy() && f.invalidations == 1 && f.store->active().token == kCandidate
                   && f.store->candidate().token.isEmpty() && f.model.receipt().contains("verified")
                   && !f.model.receipt().contains(kCandidate) && !f.model.summary().contains(kOwner)
                   && f.network->sent.size() == 2 && !earlyAdmission,
                   "completion keeps admission closed through its final receipt and requires fresh key readback")) { return 1; }
    }
    for (int version : {0, 2}) {
        Fixture f; f.ready(version);
        if (!check(!f.model.canReplace() && !f.model.canResume() && !f.model.begin(false)
                   && f.store->writes == 0, "unsupported installed contracts stay unavailable")) { return 1; }
    }
    {
        Fixture f; f.store->available = false; f.ready();
        if (!check(!f.model.canReplace() && !f.model.begin(false), "unavailable persistent keychain prevents replacement")) { return 1; }
    }
    {
        Fixture f; f.store->candidate() = {QStringLiteral("invalid"), 1, true, false}; f.ready();
        if (!check(!f.model.canResume() && !f.model.canReplace() && f.store->candidate().token == "invalid",
                   "invalid saved candidate is retained and both actions are blocked")) { return 1; }
    }
    {
        Fixture f; f.ready(); f.model.begin(false);
        f.network->last->complete(0, {}, QNetworkReply::RemoteHostClosedError);
        if (!check(!f.model.busy() && f.invalidations == 1 && f.store->candidate().token == kCandidate
                   && f.store->active().token == kOwner && f.network->sent.size() == 2,
                   "lost response retains both keys and never retries automatically")) { return 1; }
        f.ready();
        if (!check(f.model.canResume() && !f.model.canReplace() && f.model.begin(true),
                   "explicit resume reuses the saved candidate")) { return 1; }
        f.network->last->complete(200, confirmed());
        if (!check(f.store->generated == 1 && f.store->active().token == kCandidate && f.store->candidate().token.isEmpty(),
                   "resume does not generate another key")) { return 1; }
    }
    {
        Fixture f; f.store->active() = {}; f.store->candidate() = {kCandidate, 1, true, false}; f.ready();
        if (!check(f.model.canResume() && !f.model.canReplace() && f.model.begin(true),
                   "saved candidate recovery is available without the active credential")) { return 1; }
        f.network->last->complete(200, confirmed());
        if (!check(f.store->active().token == kCandidate && f.store->candidate().token.isEmpty(),
                   "confirmed candidate is conditionally adopted")) { return 1; }
    }
    {
        Fixture f; f.store->paused = QStringLiteral("load-candidate"); f.ready();
        f.current = false; f.model.reconcile(); f.store->release();
        if (!check(!f.model.canReplace() && !f.model.canResume() && !f.model.begin(false) && f.store->writes == 0,
                   "retired context drops delayed credential results")) { return 1; }
    }
    {
        Fixture f; f.store->paused = QStringLiteral("load-candidate"); f.ready();
        QTimer* deadline = f.model.findChild<QTimer*>(QStringLiteral("ownerKeyCheckDeadline"));
        if (!check(deadline && QMetaObject::invokeMethod(deadline, "timeout", Qt::DirectConnection),
                   "preflight deadline can expire without a long wall-clock wait")) { return 1; }
        f.store->release(); f.store->paused.clear();
        if (!check(!f.model.canReplace() && f.model.summary().contains("timed out"),
                   "late storage completion cannot revive timed-out admission")) { return 1; }
        f.ready();
        if (!check(f.model.canReplace(), "operator refresh can recover a timed-out preflight")) { return 1; }
    }
    {
        Fixture f; f.ready(); f.network.reset();
        if (!check(!f.model.canReplace() && !f.model.begin(false) && !f.model.refresh(),
                   "destroyed injected transport never falls back to real networking")) { return 1; }
    }
    std::cout << "Owner-key model checks passed\n";
    return 0;
}
