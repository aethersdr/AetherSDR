// Our model, storage contract and HTTP are injected; no firmware peer or RF.
#include "AetherPDTestRadio.h"
#include "AetherPDControlKeyTestStore.h"
#include "TestSettingsProfile.h"
#include "core/AppSettings.h"
#include "gui/AetherPDDialog.h"
#include "gui/CanonPrompt.h"
#include "models/TransmitModel.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QPixmap>
#include <QScrollArea>
#include <QScrollBar>
#include <QTest>
#include <vector>

namespace {
using namespace AetherSDR;
using Access = SessionControlTestAccess;
const QString kOwner(64, u'a'), kCandidate(64, u'b');
struct Fixture {
    Network network;
    std::shared_ptr<AetherPDTest::OwnerKeyStorage> store = std::make_shared<AetherPDTest::OwnerKeyStorage>(QStringLiteral("PD-TEST"));
    RadioModel radio;
    std::vector<std::function<void(const QString&)>> loads;
    std::unique_ptr<AetherPDDialog> dialog;
    explicit Fixture(bool delayed = false)
    {
        store->active() = {kOwner, 1, true, false};
        auto owner = std::make_unique<AetherPDOwnerKeyModel>(network, store->operations(), store->acquire(),
            [s = store] { ++s->generated; return kCandidate; });
        Access::install(radio, network, std::move(owner)); Access::begin(radio);
        dialog = std::make_unique<AetherPDDialog>(&radio, [this, delayed](const QString&, QObject*, auto done) {
            if (delayed) { loads.push_back(std::move(done)); }
            else { done(store->active().token); }
        });
        dialog->show();
        QCoreApplication::processEvents();
        const auto sent = network.sent;
        for (const auto& request : sent) {
            if (request.request.url().path() != "/v1/status" && request.reply && !request.reply->isFinished()) {
                request.reply->complete(200, R"({"available":false,"state":"stopped"})");
            }
        }
        support();
    }
    void support(int version = 1, const QString& id = QString(64, u'c'))
    {
        const auto sent = network.sent;
        for (const auto& request : sent) {
            if (request.request.url().path() == "/v1/status" && request.reply && !request.reply->isFinished()) {
                request.reply->complete(200, QJsonDocument(QJsonObject{{"version", "0.5.0"}, {"state", "ready"},
                    {"provisioned", true}, {"claimable", false}, {"installation_id", id},
                    {"service", "aetherpd"}, {"control_version", 1}, {"owner_key_version", version}}).toJson());
            }
        }
    }
    QPushButton* button(const char* name) { return dialog->findChild<QPushButton*>(QString::fromLatin1(name)); }
    QPointer<CanonPrompt> prompt()
    {
        for (CanonPrompt* candidate : dialog->findChildren<CanonPrompt*>(QStringLiteral("pdOwnerKeyConfirm"))) {
            if (candidate->isVisible()) { return candidate; }
        }
        return {};
    }
    int mutations() const
    {
        int count = 0;
        for (const auto& r : network.sent) { if (r.method != QNetworkAccessManager::GetOperation) { ++count; } }
        return count;
    }
    void confirm()
    {
        network.last->complete(200, QJsonDocument(QJsonObject{{"state", "owner_key_current"},
            {"installation_id", store->installation},
            {"owner_key_sha256", QString::fromLatin1(QCryptographicHash::hash(kCandidate.toLatin1(), QCryptographicHash::Sha256).toHex())}}).toJson());
    }
};
}
int main(int argc, char** argv)
{
    TestSettingsProfile profile(QStringLiteral("aetherpd_owner_key_dialog_test"));
    if (!profile.isValid()) { return 1; }
    QApplication app(argc, argv);
    AppSettings::instance().load();
    for (Qt::Key key : {Qt::Key_Return, Qt::Key_Escape}) {
        Fixture f;
        if (!check(f.button("pdOwnerKeyReplace")->isEnabled() && !f.button("pdOwnerKeyResume")->isEnabled()
                   && !f.button("pdOwnerKeyResume")->accessibleDescription().isEmpty(),
                   "replacement and saved-change actions have distinct availability and accessible reasons")) { return 1; }
        auto* scroll = f.dialog->findChild<QScrollArea*>(QStringLiteral("pdScroll"));
        if (!check(scroll != nullptr, "long setup panel has a scrollable body")) { return 1; }
        f.dialog->resize(560, 480);
        QCoreApplication::processEvents();
        scroll->ensureWidgetVisible(f.button("pdOwnerKeyReplace"));
        QCoreApplication::processEvents();
        const QPoint position = f.button("pdOwnerKeyReplace")->mapTo(scroll->viewport(),
            f.button("pdOwnerKeyReplace")->rect().center());
        if (!check(scroll->viewport()->rect().contains(position), "key controls remain reachable in a small window")) { return 1; }
        f.button("pdOwnerKeyReplace")->click(); const QPointer<CanonPrompt> prompt = f.prompt();
        if (!check(prompt && prompt->cancelButton()->isDefault() && prompt->text().contains("Other computers")
                   && prompt->text().contains("local AetherPD control key") && f.mutations() == 0,
                   "review describes loss of old-key access and does not mutate")) { return 1; }
        const QString preview = qEnvironmentVariable("AETHERPD_OWNER_KEY_SCREENSHOT");
        if (!preview.isEmpty() && key == Qt::Key_Return
            && !check(f.dialog->grab().save(preview + QStringLiteral("-panel.png"))
                      && prompt->grab().save(preview + QStringLiteral("-confirmation.png")),
                      "optional review previews are saved")) { return 1; }
        QTest::keyClick(prompt, key);
        if (!check(f.mutations() == 0 && f.store->writes == 0 && !f.radio.aetherPDModel().ownerKeyBusy(),
                   "Return and Escape decline the change")) { return 1; }
    }
    {
        Fixture f;
        f.dialog->resize(560, 480);
        f.radio.requestAetherPD(f.radio.controlSession(), aetherpd::Operation::Status);
        f.network.last->complete(503, "{}");
        QCoreApplication::processEvents();
        auto* message = f.dialog->findChild<QLabel*>(QStringLiteral("pdMessage"));
        auto* content = f.dialog->findChild<QWidget*>(QStringLiteral("pdContent"));
        auto* scroll = f.dialog->findChild<QScrollArea*>(QStringLiteral("pdScroll"));
        const QString failure = message->text();
        if (!check(!failure.isEmpty(), "failed status is visible before the next poll")) { return 1; }
        scroll->verticalScrollBar()->setValue(80);
        const QSize contentSize = content->size();
        const QRect window = f.dialog->geometry();
        const int position = scroll->verticalScrollBar()->value();
        for (int i = 0; i < 4; ++i) {
            if (!check(f.radio.requestAetherPD(f.radio.controlSession(), aetherpd::Operation::Status),
                       "read-only status poll is admitted")) { return 1; }
            QCoreApplication::processEvents();
            if (!check(message->text() == failure && content->size() == contentSize
                       && f.dialog->geometry() == window && scroll->verticalScrollBar()->value() == position,
                       "pending status polls do not clear the error or bounce the panel contents")) { return 1; }
            f.network.last->complete(503, "{}");
            QCoreApplication::processEvents();
            if (!check(message->text() == failure && content->size() == contentSize
                       && scroll->verticalScrollBar()->value() == position,
                       "repeated failed replies retain stable content geometry and scroll position")) { return 1; }
        }
    }
    {
        Fixture f; f.button("pdOwnerKeyReplace")->click();
        const QPointer<CanonPrompt> prompt = f.prompt(); prompt->confirmButton()->click();
        if (!check(f.mutations() == 1 && f.radio.aetherPDModel().ownerKeyBusy()
                   && !f.button("pdOwnerKeyReplace")->isEnabled() && !f.button("pdMeasurement")->isEnabled()
                   && !f.radio.attachAetherPD(f.radio.controlSession(), kOwner),
                   "confirmed change blocks competing setup and attachment of the old credential")) { return 1; }
        f.confirm();
        if (!check(f.store->active().token == kCandidate && f.store->candidate().token.isEmpty()
                   && !f.radio.aetherPDModel().ownerKeyBusy()
                   && f.dialog->findChild<QLabel*>(QStringLiteral("pdOwnerKeyReceipt"))->text().contains("verified"),
                   "strict confirmation promotes the key and displays the durable outcome")) { return 1; }
        for (QLabel* label : f.dialog->findChildren<QLabel*>()) {
            if (!check(!label->text().contains(kOwner) && !label->text().contains(kCandidate),
                       "credential values never appear in the panel")) { return 1; }
        }
        for (const auto& request : f.network.sent) {
            if (request.method != QNetworkAccessManager::GetOperation
                && !check(request.request.url().path() == "/v1/owner-key", "key replacement sends no RF, start or arm operation")) { return 1; }
        }
    }
    {
        Fixture f; f.button("pdOwnerKeyReplace")->click(); f.prompt()->confirmButton()->click();
        f.dialog->reject(); f.dialog.reset(); f.confirm();
        if (!check(f.store->active().token == kCandidate && f.store->candidate().token.isEmpty() && !f.store->held,
                   "closing the observer does not abandon application-owned adoption")) { return 1; }
    }
    {
        Fixture f; f.button("pdOwnerKeyReplace")->click(); f.dialog->reject();
        if (!check(f.mutations() == 0 && f.store->writes == 0, "closing a pending confirmation declines it")) { return 1; }
    }
    {
        Fixture f; f.button("pdOwnerKeyReplace")->click();
        const QPointer<CanonPrompt> prompt = f.prompt(); f.radio.transmitModel().setTransmitting(true);
        if (!check(!prompt->confirmButton()->isEnabled(), "new transmission disables an open confirmation")) { return 1; }
        prompt->accept();
        if (!check(f.mutations() == 0 && f.store->writes == 0, "queued acceptance rechecks idle admission")) { return 1; }
    }
    {
        Fixture f; f.button("pdOwnerKeyReplace")->click();
        const QPointer<CanonPrompt> prompt = f.prompt();
        f.radio.refreshAetherPDOwnerKey(f.radio.controlSession()); f.support(1, QString(64, u'd'));
        if (!check(!prompt->confirmButton()->isEnabled(), "changed installation identity invalidates the original review")) { return 1; }
        prompt->accept();
        if (!check(f.mutations() == 0 && f.store->writes == 0, "old review cannot authorize another installation")) { return 1; }
    }
    {
        Fixture f; f.button("pdOwnerKeyReplace")->click(); Access::retire(f.radio);
        f.button("pdOwnerKeyReplace")->setEnabled(true); f.button("pdOwnerKeyReplace")->click();
        if (!check(f.mutations() == 0 && f.store->writes == 0, "retired-session click cannot act on a successor")) { return 1; }
    }
    {
        Fixture f(true);
        if (!check(f.loads.size() == 1, "old active-key reader is deliberately pending")) { return 1; }
        f.button("pdOwnerKeyReplace")->click(); f.prompt()->confirmButton()->click(); f.confirm();
        const size_t requests = f.network.sent.size(); f.loads.front()(kOwner);
        if (!check(f.network.sent.size() == requests && !f.radio.aetherPDModel().active(),
                   "pre-replacement credential callback cannot reattach the old key")) { return 1; }
        if (!check(f.loads.size() == 2, "verified completion requests a fresh credential read")) { return 1; }
        f.loads.back()(kCandidate);
        if (!check(f.radio.aetherPDModel().active()
                   && f.network.sent.back().request.rawHeader("Authorization") == "Bearer " + kCandidate.toLatin1(),
                   "fresh credential read attaches the adopted key without starting correction")) { return 1; }
    }
    {
        Fixture f; f.button("pdOwnerKeyReplace")->click();
        const QPointer<CanonPrompt> previous = f.prompt(); previous->confirmButton()->click();
        f.network.last->complete(0, {}, QNetworkReply::RemoteHostClosedError); f.support();
        if (!check(f.button("pdOwnerKeyResume")->isEnabled() && !f.button("pdOwnerKeyReplace")->isEnabled()
                   && f.mutations() == 1, "lost reply exposes explicit resume and sends no automatic retry")) { return 1; }
        f.button("pdOwnerKeyResume")->click();
        if (!check(f.prompt() && f.prompt()->cancelButton()->isDefault(), "resume requires its own confirmation")) { return 1; }
        previous->accept();
        if (!check(f.prompt() && f.prompt() != previous && f.mutations() == 1,
                   "a completed confirmation cannot act again or retire the new review")) { return 1; }
        f.prompt()->confirmButton()->click(); f.confirm();
        if (!check(f.store->generated == 1 && f.store->active().token == kCandidate && f.mutations() == 2,
                   "operator resume finishes the exact saved change")) { return 1; }
    }
    std::cout << "Owner-key dialog checks passed\n";
    return 0;
}
